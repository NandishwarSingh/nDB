/**
 * Ndb-C Server Implementation
 * TCP server with worker thread pool for handling client connections
 */

#include "server.h"
#include "storage.h"
#include "metrics.h"
#include "sql.h"
#include "util.h"
#include "blob.h"
#include "platform.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <netinet/tcp.h>
#endif

// Default configuration
#define DEFAULT_PORT 5555
#define DEFAULT_WORKERS 4
#define DEFAULT_MAX_CLIENTS 100
#define READ_BUFFER_SIZE 65536

// === ADMISSION CONTROL ===
// Hard limit on in-flight requests to prevent unbounded queueing
#define MAX_IN_FLIGHT 256
// Request timeout in milliseconds (shed requests older than this)
#define REQUEST_TIMEOUT_MS 50

// Global admission control semaphore
static AtomicCounter g_in_flight = 0;
static AtomicCounter g_rejected = 0;
static AtomicCounter g_total = 0;

// Global server metrics
static ServerMetrics g_metrics;
static bool g_metrics_initialized = false;

static bool try_acquire_slot(void) {
    long current = atomic_counter_inc(&g_in_flight);
    atomic_counter_inc(&g_total);
    if (current > MAX_IN_FLIGHT) {
        atomic_counter_dec(&g_in_flight);
        atomic_counter_inc(&g_rejected);
        return false;  // Reject - overloaded
    }
    return true;
}

static void release_slot(void) {
    atomic_counter_dec(&g_in_flight);
}

// --- Protocol Helpers ---

int protocol_write_header(char* buffer, MessageType type, uint32_t length) {
    buffer[0] = (char)type;
    buffer[1] = (length >> 24) & 0xFF;
    buffer[2] = (length >> 16) & 0xFF;
    buffer[3] = (length >> 8) & 0xFF;
    buffer[4] = length & 0xFF;
    return 5;
}

int protocol_read_header(const char* buffer, MessageType* type, uint32_t* length) {
    *type = (MessageType)buffer[0];
    *length = ((uint32_t)(uint8_t)buffer[1] << 24) |
              ((uint32_t)(uint8_t)buffer[2] << 16) |
              ((uint32_t)(uint8_t)buffer[3] << 8) |
              (uint32_t)(uint8_t)buffer[4];
    return 5;
}

// --- Socket Helpers ---

static void close_socket(socket_t sock) {
#ifdef _WIN32
    closesocket(sock);
#else
    close(sock);
#endif
}

// Wake up any thread blocked on the socket
static void shutdown_socket(socket_t sock) {
#ifdef _WIN32
    shutdown(sock, SD_BOTH);
#else
    shutdown(sock, SHUT_RDWR);
#endif
}

// Replies go out in small pieces. Without this the kernel holds each one back
// until the client acknowledges the last, which takes 40 ms on Linux.
static void send_immediately(socket_t sock) {
    int on = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
}

// server_stop can run on another thread or in a signal handler, so the
// listening socket is always swapped atomically
static socket_t swap_listen_socket(ServerContext* server, socket_t sock) {
#ifdef _WIN32
    return (socket_t)InterlockedExchangePointer((PVOID volatile*)&server->listen_socket, (PVOID)sock);
#else
    return __atomic_exchange_n(&server->listen_socket, sock, __ATOMIC_SEQ_CST);
#endif
}

// TCP may take or deliver part of a buffer at a time. Both return 0 once all
// of it went through.
static int send_all(socket_t sock, const char* data, size_t len) {
    while (len > 0) {
        int sent = (int)send(sock, data, len, 0);
        if (sent <= 0) return -1;
        data += sent;
        len -= (size_t)sent;
    }
    return 0;
}

static int recv_all(socket_t sock, char* data, size_t len) {
    while (len > 0) {
        int received = (int)recv(sock, data, len, 0);
        if (received <= 0) return -1;
        data += received;
        len -= (size_t)received;
    }
    return 0;
}

// Read the length-prefixed blob ID at the start of a binary request.
// Returns the bytes it took up, or 0 if it doesn't fit.
static size_t read_blob_id(const uint8_t* data, size_t len, char id_out[BLOB_MAX_ID_LEN]) {
    if (len < 4) return 0;
    
    uint32_t id_len = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                      ((uint32_t)data[2] << 8) | (uint32_t)data[3];
    if (id_len == 0 || id_len >= BLOB_MAX_ID_LEN || id_len > len - 4) return 0;
    
    memcpy(id_out, data + 4, id_len);
    id_out[id_len] = '\0';
    return 4 + (size_t)id_len;
}

// --- Task Queue ---

static TaskQueue* task_queue_create(void) {
    TaskQueue* q = (TaskQueue*)calloc(1, sizeof(TaskQueue));
    if (!q) return NULL;
    
#ifdef _WIN32
    InitializeCriticalSection(&q->lock);
    InitializeConditionVariable(&q->not_empty);
#else
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->not_empty, NULL);
#endif
    
    return q;
}

static void task_queue_destroy(TaskQueue* q) {
    if (!q) return;
    
    // Free remaining tasks
    WorkerTask* task = q->head;
    while (task) {
        WorkerTask* next = task->next;
        free(task->request_data);
        free(task);
        task = next;
    }
    
#ifdef _WIN32
    DeleteCriticalSection(&q->lock);
#else
    pthread_mutex_destroy(&q->lock);
    pthread_cond_destroy(&q->not_empty);
#endif
    
    free(q);
}

static void task_queue_push(TaskQueue* q, WorkerTask* task) {
#ifdef _WIN32
    EnterCriticalSection(&q->lock);
#else
    pthread_mutex_lock(&q->lock);
#endif
    
    task->next = NULL;
    if (q->tail) {
        q->tail->next = task;
    } else {
        q->head = task;
    }
    q->tail = task;
    q->count++;
    
#ifdef _WIN32
    WakeConditionVariable(&q->not_empty);
    LeaveCriticalSection(&q->lock);
#else
    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->lock);
#endif
}

static WorkerTask* task_queue_pop(TaskQueue* q) {
#ifdef _WIN32
    EnterCriticalSection(&q->lock);
    
    while (q->count == 0 && !q->shutdown) {
        SleepConditionVariableCS(&q->not_empty, &q->lock, INFINITE);
    }
#else
    pthread_mutex_lock(&q->lock);
    
    while (q->count == 0 && !q->shutdown) {
        pthread_cond_wait(&q->not_empty, &q->lock);
    }
#endif
    
    if (q->shutdown && q->count == 0) {
#ifdef _WIN32
        LeaveCriticalSection(&q->lock);
#else
        pthread_mutex_unlock(&q->lock);
#endif
        return NULL;
    }
    
    WorkerTask* task = q->head;
    if (task) {
        q->head = task->next;
        if (!q->head) q->tail = NULL;
        q->count--;
    }
    
#ifdef _WIN32
    LeaveCriticalSection(&q->lock);
#else
    pthread_mutex_unlock(&q->lock);
#endif
    
    return task;
}

// --- Replies ---

static Buffer* error_reply(const char* message) {
    Buffer* reply = buffer_create(128);
    if (reply) {
        buffer_append_string(reply, "{\"error\":");
        buffer_append_json(reply, message, strlen(message));
        buffer_append_string(reply, "}");
    }
    return reply;
}

static Buffer* value_reply(const void* value, size_t len) {
    Buffer* reply = buffer_create(len + 64);
    if (reply) {
        buffer_append_string(reply, "{\"status\":\"ok\",\"value\":");
        buffer_append_json(reply, (const char*)value, len);
        buffer_append_string(reply, "}");
    }
    return reply;
}

// Each row is an array of its values
static Buffer* query_reply(const ExecResult* result) {
    Buffer* reply = buffer_create(1024);
    if (!reply) return NULL;
    
    buffer_append_string(reply, "{\"status\":\"ok\",\"rows\":[");
    for (const ResultRow* row = result->rows; row; row = row->next) {
        buffer_append_string(reply, row == result->rows ? "[" : ",[");
        for (int i = 0; i < row->count; i++) {
            const SQLValue* value = &row->values[i];
            if (i > 0) buffer_append_string(reply, ",");
            if (value->type == VAL_STRING) {
                buffer_append_json(reply, value->str.data, value->str.len);
            } else {
                char number[32];
                snprintf(number, sizeof(number), "%lld", (long long)value->i64);
                buffer_append_string(reply, number);
            }
        }
        buffer_append_string(reply, "]");
    }
    
    char end[48];
    snprintf(end, sizeof(end), "],\"affected\":%d}", result->affected_rows);
    buffer_append_string(reply, end);
    return reply;
}

// Sends the reply and frees it
static void send_reply(ClientConnection* client, MessageType type, Buffer* reply) {
    static const char no_memory[] = "{\"error\":\"Out of memory\"}";
    const char* data = reply ? reply->data : no_memory;
    size_t len = reply ? reply->len : sizeof(no_memory) - 1;
    
    char header[5];
    protocol_write_header(header, reply ? type : MSG_ERROR, (uint32_t)len);
    send_all(client->socket, header, 5);
    send_all(client->socket, data, len);
    buffer_destroy(reply);
}

// --- Worker Thread ---

static void process_request(LSMEngine* engine, ClientConnection* client,
                           MessageType type, const char* data, size_t len) {
    char response[65536];
    size_t response_len = 0;
    MessageType response_type = MSG_OK;
    
    switch (type) {
        case MSG_QUERY: {
            // Parse and execute SQL
            char* sql = str_ndup(data, len);
            ParseResult* parse_result = sql_parse(sql);
            
            if (parse_result->error_code != 0) {
                send_reply(client, MSG_ERROR, error_reply(
                    parse_result->error_msg ? parse_result->error_msg : "Parse error"));
            } else {
                ExecResult* exec_result = sql_execute(engine, parse_result->stmt);
                
                if (exec_result->status != 0) {
                    send_reply(client, MSG_ERROR, error_reply(
                        exec_result->error_msg ? exec_result->error_msg : "Execution error"));
                } else {
                    send_reply(client, MSG_OK, query_reply(exec_result));
                }
                
                sql_exec_result_free(exec_result);
            }
            
            sql_parse_result_free(parse_result);
            free(sql);
            return;  // Already sent response
        }
        
        case MSG_PUT: {
            // JSON format: {"key":"...","value":"..."}
            size_t key_len = 0, value_len = 0;
            char* key = json_get_string(data, len, "key", &key_len);
            char* value = json_get_string(data, len, "value", &value_len);
            
            if (key && value) {
                uint64_t op_start = get_time_us();
                int rc = lsm_put(engine, key, key_len, value, value_len);
                histogram_record(&g_metrics.put_latency, get_time_us() - op_start);
                atomic_u64_inc(&g_metrics.total_puts);
                
                if (rc == 0) {
                    response_len = snprintf(response, sizeof(response), "{\"status\":\"ok\"}");
                } else {
                    response_type = MSG_ERROR;
                    response_len = snprintf(response, sizeof(response), "{\"error\":\"Put failed\"}");
                }
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response),
                                       "{\"error\":\"Expected a JSON object with a key and a value, both strings\"}");
            }
            
            free(key);
            free(value);
            break;
        }
        
        case MSG_GET: {
            // JSON format: {"key":"..."}
            size_t key_len = 0;
            char* key = json_get_string(data, len, "key", &key_len);
            if (!key) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response),
                                       "{\"error\":\"Expected a JSON object with a key, as a string\"}");
                break;
            }
            
            void* value = NULL;
            size_t value_len = 0;
            uint64_t op_start = get_time_us();
            int rc = lsm_get(engine, key, key_len, &value, &value_len);
            histogram_record(&g_metrics.get_latency, get_time_us() - op_start);
            atomic_u64_inc(&g_metrics.total_gets);
            free(key);
            
            if (rc == 0 && value) {
                atomic_u64_inc(&g_metrics.get_hits);
                send_reply(client, MSG_OK, value_reply(value, value_len));
                free(value);
                return;  // Already sent response
            }
            
            atomic_u64_inc(&g_metrics.get_misses);
            response_len = snprintf(response, sizeof(response), "{\"status\":\"not_found\"}");
            break;
        }
        
        case MSG_DELETE: {
            // JSON format: {"key":"..."}
            size_t key_len = 0;
            char* key = json_get_string(data, len, "key", &key_len);
            if (!key) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response),
                                       "{\"error\":\"Expected a JSON object with a key, as a string\"}");
                break;
            }
            
            uint64_t op_start = get_time_us();
            int rc = lsm_delete(engine, key, key_len);
            histogram_record(&g_metrics.delete_latency, get_time_us() - op_start);
            atomic_u64_inc(&g_metrics.total_deletes);
            free(key);
            
            if (rc == 0) {
                response_len = snprintf(response, sizeof(response), "{\"status\":\"ok\"}");
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Delete failed\"}");
            }
            break;
        }
        
        case MSG_PING:
            response_type = MSG_PONG;
            response_len = snprintf(response, sizeof(response), "{}");
            break;
            
        case MSG_STATS: {
            // Return server-side latency metrics
            char* metrics_json = metrics_to_json(&g_metrics);
            if (metrics_json) {
                response_len = snprintf(response, sizeof(response), "%s", metrics_json);
                free(metrics_json);
            } else {
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Failed to generate metrics\"}");
            }
            break;
        }
        
        // === Blob Operations ===
        
        case MSG_BLOB_PUT: {
            // Binary format: [blob_id_len:4][blob_id][content_type_len:2][content_type][total_size:8][chunk_index:4][chunk_data]
            if (len < 18) {  // Minimum: 4 + 2 + 8 + 4 = 18
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid blob put request\"}");
                break;
            }
            
            const uint8_t* p = (const uint8_t*)data;
            const uint8_t* end = p + len;
            
            // Parse blob_id
            char blob_id[BLOB_MAX_ID_LEN];
            size_t id_size = read_blob_id(p, len, blob_id);
            p += id_size;
            
            // Parse content_type. total_size and chunk_index (12 bytes) come after it.
            size_t ct_len = id_size > 0 && end - p >= 2 ? (size_t)((p[0] << 8) | p[1]) : 0;
            if (id_size == 0 || (size_t)(end - p) < 2 + ct_len + 12) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid blob put request\"}");
                break;
            }
            p += 2;
            char content_type[BLOB_MAX_CONTENT_TYPE_LEN] = {0};
            if (ct_len < BLOB_MAX_CONTENT_TYPE_LEN) {
                memcpy(content_type, p, ct_len);
            }
            p += ct_len;
            
            // Parse total_size (8 bytes big-endian)
            uint64_t total_size = 0;
            for (int i = 0; i < 8; i++) {
                total_size = (total_size << 8) | p[i];
            }
            p += 8;
            
            // Parse chunk_index (4 bytes big-endian)
            uint32_t chunk_index = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            p += 4;
            
            // Remaining is chunk data
            size_t chunk_len = len - (p - (const uint8_t*)data);
            
            int rc = blob_put_chunk(engine, blob_id, content_type, total_size, chunk_index, p, chunk_len);
            
            if (rc == 0) {
                response_type = MSG_OK;
                response_len = snprintf(response, sizeof(response), "{\"status\":\"ok\",\"chunk\":%u}", chunk_index);
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Blob put failed\"}");
            }
            break;
        }
        
        case MSG_BLOB_GET: {
            // Binary format: [blob_id_len:4][blob_id][chunk_index:4]
            if (len < 8) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid blob get request\"}");
                break;
            }
            
            const uint8_t* p = (const uint8_t*)data;
            char blob_id[BLOB_MAX_ID_LEN];
            size_t id_size = read_blob_id(p, len, blob_id);
            if (id_size == 0 || len - id_size < 4) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid blob get request\"}");
                break;
            }
            p += id_size;
            
            uint32_t chunk_index = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            
            void* chunk_data = NULL;
            size_t chunk_len = 0;
            int rc = blob_get_chunk(engine, blob_id, chunk_index, &chunk_data, &chunk_len);
            
            if (rc == 0 && chunk_data) {
                // Send binary chunk response
                char header[5];
                protocol_write_header(header, MSG_BLOB_GET, (uint32_t)chunk_len);
                send_all(client->socket, header, 5);
                send_all(client->socket, (const char*)chunk_data, chunk_len);
                free(chunk_data);
                return;  // Already sent response
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Chunk not found\"}");
            }
            break;
        }
        
        case MSG_BLOB_DELETE: {
            // JSON format: {"blob_id":"..."}
            char* blob_id = json_get_string(data, len, "blob_id", NULL);
            if (!blob_id) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Missing blob_id\"}");
            } else if (blob_delete(engine, blob_id) == 0) {
                response_len = snprintf(response, sizeof(response), "{\"status\":\"deleted\"}");
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Blob not found\"}");
            }
            free(blob_id);
            break;
        }
        
        case MSG_BLOB_INFO: {
            // JSON format: {"blob_id":"..."}
            char* blob_id = json_get_string(data, len, "blob_id", NULL);
            BlobMetadata meta;
            if (!blob_id) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Missing blob_id\"}");
            } else if (blob_get_info(engine, blob_id, &meta) == 0) {
                send_reply(client, MSG_OK, blob_metadata_to_json(&meta));
                free(blob_id);
                return;  // Already sent response
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Blob not found\"}");
            }
            free(blob_id);
            break;
        }
        
        case MSG_BLOB_STREAM: {
            // Binary format: [blob_id_len:4][blob_id]
            char blob_id[BLOB_MAX_ID_LEN];
            if (read_blob_id((const uint8_t*)data, len, blob_id) == 0) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid stream request\"}");
                break;
            }
            
            // Get metadata first
            BlobMetadata meta;
            if (blob_get_info(engine, blob_id, &meta) != 0) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Blob not found\"}");
                break;
            }
            
            // Send header packet with metadata
            char header_packet[256];
            size_t ct_len = strlen(meta.content_type);
            size_t header_len = 8 + 4 + 2 + ct_len;  // total_size + chunk_count + ct_len + content_type
            
            uint8_t* hp = (uint8_t*)header_packet;
            // total_size (8 bytes BE)
            for (int i = 7; i >= 0; i--) {
                *hp++ = (meta.total_size >> (i * 8)) & 0xFF;
            }
            // chunk_count (4 bytes BE)
            *hp++ = (meta.chunk_count >> 24) & 0xFF;
            *hp++ = (meta.chunk_count >> 16) & 0xFF;
            *hp++ = (meta.chunk_count >> 8) & 0xFF;
            *hp++ = meta.chunk_count & 0xFF;
            // content_type_len (2 bytes BE)
            *hp++ = (ct_len >> 8) & 0xFF;
            *hp++ = ct_len & 0xFF;
            // content_type
            memcpy(hp, meta.content_type, ct_len);
            
            char proto_header[5];
            protocol_write_header(proto_header, MSG_BLOB_STREAM, (uint32_t)header_len);
            send_all(client->socket, proto_header, 5);
            send_all(client->socket, header_packet, header_len);
            
            // Stream each chunk
            for (uint32_t i = 0; i < meta.chunk_count; i++) {
                void* chunk_data = NULL;
                size_t chunk_len = 0;
                
                if (blob_get_chunk(engine, blob_id, i, &chunk_data, &chunk_len) == 0 && chunk_data) {
                    // Send chunk: [4 bytes index][chunk data]
                    size_t packet_len = 4 + chunk_len;
                    uint8_t index_bytes[4] = {
                        (i >> 24) & 0xFF, (i >> 16) & 0xFF,
                        (i >> 8) & 0xFF, i & 0xFF
                    };
                    
                    protocol_write_header(proto_header, MSG_BLOB_STREAM, (uint32_t)packet_len);
                    send_all(client->socket, proto_header, 5);
                    send_all(client->socket, (const char*)index_bytes, 4);
                    send_all(client->socket, (const char*)chunk_data, chunk_len);
                    
                    free(chunk_data);  // Free immediately after sending
                }
            }
            
            // Send end-of-stream marker
            protocol_write_header(proto_header, MSG_OK, 0);
            send_all(client->socket, proto_header, 5);
            return;  // Already sent full response
        }
            
        default:
            response_type = MSG_ERROR;
            response_len = snprintf(response, sizeof(response),
                                   "{\"error\":\"Unknown message type\"}");
    }
    
    // Send response
    char header[5];
    protocol_write_header(header, response_type, (uint32_t)response_len);
    send_all(client->socket, header, 5);
    send_all(client->socket, response, response_len);
}

#ifdef _WIN32
static unsigned __stdcall worker_thread(void* arg) {
#else
static void* worker_thread(void* arg) {
#endif
    WorkerPool* pool = (WorkerPool*)arg;
    
    while (1) {
        WorkerTask* task = task_queue_pop(pool->queue);
        if (!task) break; // Shutdown
        
        process_request((LSMEngine*)pool->engine, task->client,
                       task->type, task->request_data, task->request_len);
        
        free(task->request_data);
        free(task);
    }
    
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

// --- Worker Pool ---

WorkerPool* worker_pool_create(int thread_count, void* engine) {
    WorkerPool* pool = (WorkerPool*)calloc(1, sizeof(WorkerPool));
    if (!pool) return NULL;
    
    pool->thread_count = thread_count;
    pool->engine = engine;
    
    pool->queue = task_queue_create();
    if (!pool->queue) {
        free(pool);
        return NULL;
    }
    
#ifdef _WIN32
    pool->threads = (HANDLE*)malloc(thread_count * sizeof(HANDLE));
    for (int i = 0; i < thread_count; i++) {
        pool->threads[i] = (HANDLE)_beginthreadex(NULL, 0, worker_thread, pool, 0, NULL);
    }
#else
    pool->threads = (pthread_t*)malloc(thread_count * sizeof(pthread_t));
    for (int i = 0; i < thread_count; i++) {
        pthread_create(&pool->threads[i], NULL, worker_thread, pool);
    }
#endif
    
    return pool;
}

void worker_pool_destroy(WorkerPool* pool) {
    if (!pool) return;
    
    // Signal shutdown
#ifdef _WIN32
    EnterCriticalSection(&pool->queue->lock);
    pool->queue->shutdown = true;
    LeaveCriticalSection(&pool->queue->lock);
    
    // Wake all workers
    for (int i = 0; i < pool->thread_count; i++) {
        WakeAllConditionVariable(&pool->queue->not_empty);
    }
    
    // Wait for threads
    WaitForMultipleObjects(pool->thread_count, pool->threads, TRUE, INFINITE);
    
    for (int i = 0; i < pool->thread_count; i++) {
        CloseHandle(pool->threads[i]);
    }
#else
    pthread_mutex_lock(&pool->queue->lock);
    pool->queue->shutdown = true;
    pthread_mutex_unlock(&pool->queue->lock);
    pthread_cond_broadcast(&pool->queue->not_empty);
    
    for (int i = 0; i < pool->thread_count; i++) {
        pthread_join(pool->threads[i], NULL);
    }
#endif
    
    free(pool->threads);
    task_queue_destroy(pool->queue);
    free(pool);
}

int worker_pool_submit(WorkerPool* pool, WorkerTask* task) {
    if (!pool || !task) return -1;
    task_queue_push(pool->queue, task);
    return 0;
}

// --- Server ---

ServerContext* server_create(ServerOptions* opts, void* engine) {
    ServerContext* server = (ServerContext*)calloc(1, sizeof(ServerContext));
    if (!server) return NULL;
    
    server->engine = engine;
    server->port = opts ? opts->port : DEFAULT_PORT;
    server->listen_socket = INVALID_SOCK;
    server->running = 1;
    
    server->bind_address.s_addr = INADDR_ANY;
    if (opts && opts->bind_address && strcmp(opts->bind_address, "0.0.0.0") != 0) {
        server->bind_address.s_addr = inet_addr(opts->bind_address);
        if (server->bind_address.s_addr == INADDR_NONE) {
            LOG_ERROR("Invalid bind address: %s", opts->bind_address);
            free(server);
            return NULL;
        }
    }
    
    int worker_count = opts ? opts->worker_threads : DEFAULT_WORKERS;
    if (worker_count <= 0) worker_count = DEFAULT_WORKERS;
    
    int max_clients = opts ? opts->max_clients : DEFAULT_MAX_CLIENTS;
    if (max_clients <= 0) max_clients = DEFAULT_MAX_CLIENTS;
    
    if (!g_metrics_initialized) {
        metrics_init(&g_metrics);
        g_metrics_initialized = true;
    }
    
#ifdef _WIN32
    // Initialize Winsock
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        free(server);
        return NULL;
    }
    
    InitializeCriticalSection(&server->clients_lock);
#else
    pthread_mutex_init(&server->clients_lock, NULL);
    
    // A client that hangs up early makes send() fail instead of killing the process
    signal(SIGPIPE, SIG_IGN);
#endif
    
    // Create worker pool
    server->workers = worker_pool_create(worker_count, engine);
    if (!server->workers) {
        free(server);
        return NULL;
    }
    
    // Allocate client array
    server->client_capacity = max_clients;
    server->clients = (ClientConnection**)calloc(max_clients, sizeof(ClientConnection*));
    
    return server;
}

// Client handler thread data
typedef struct {
    ServerContext* server;
    ClientConnection* client;
    LSMEngine* engine;
} ClientHandlerData;

// --- Connected clients, so that shutdown can wait for them ---

static void clients_lock(ServerContext* server) {
#ifdef _WIN32
    EnterCriticalSection(&server->clients_lock);
#else
    pthread_mutex_lock(&server->clients_lock);
#endif
}

static void clients_unlock(ServerContext* server) {
#ifdef _WIN32
    LeaveCriticalSection(&server->clients_lock);
#else
    pthread_mutex_unlock(&server->clients_lock);
#endif
}

static int add_client(ServerContext* server, ClientConnection* client) {
    int result = 0;
    clients_lock(server);
    
    if (server->client_count >= server->client_capacity) {
        int new_cap = server->client_capacity * 2;
        ClientConnection** grown = (ClientConnection**)realloc(
            server->clients, new_cap * sizeof(ClientConnection*));
        if (grown) {
            server->clients = grown;
            server->client_capacity = new_cap;
        } else {
            result = -1;
        }
    }
    if (result == 0) {
        server->clients[server->client_count++] = client;
    }
    
    clients_unlock(server);
    return result;
}

// Closes the socket too. That has to happen under the lock, or shutdown could
// reach a new connection that was given the same number.
static void remove_client(ServerContext* server, ClientConnection* client) {
    clients_lock(server);
    for (int i = 0; i < server->client_count; i++) {
        if (server->clients[i] == client) {
            server->clients[i] = server->clients[--server->client_count];
            break;
        }
    }
    close_socket(client->socket);
    clients_unlock(server);
}

static void disconnect_clients(ServerContext* server) {
    clients_lock(server);
    for (int i = 0; i < server->client_count; i++) {
        shutdown_socket(server->clients[i]->socket);
    }
    clients_unlock(server);
    
    // Each thread finishes its request, then removes itself
    int remaining;
    do {
        clients_lock(server);
        remaining = server->client_count;
        clients_unlock(server);
        if (remaining > 0) sleep_ms(5);
    } while (remaining > 0);
}

// Send rejection response when overloaded
static void send_rejection(ClientConnection* client) {
    const char* reject_msg = "{\"error\":\"Server overloaded\",\"code\":503}";
    size_t len = strlen(reject_msg);
    char header[5];
    protocol_write_header(header, MSG_ERROR, (uint32_t)len);
    send_all(client->socket, header, 5);
    send_all(client->socket, reject_msg, len);
}

#ifdef _WIN32
static unsigned __stdcall client_handler_thread(void* arg) {
#else
static void* client_handler_thread(void* arg) {
#endif
    ClientHandlerData* data = (ClientHandlerData*)arg;
    ClientConnection* client = data->client;
    LSMEngine* engine = data->engine;
    
    while (client->connected) {
        // Read header
        char header[5];
        if (recv_all(client->socket, header, 5) != 0) {
            client->connected = false;
            break;
        }
        
        MessageType type;
        uint32_t length;
        protocol_read_header(header, &type, &length);
        
        if (length > NDB_MAX_PACKET_SIZE) {
            LOG_ERROR("Packet too large: %u", length);
            client->connected = false;
            break;
        }
        
        // Read body
        char* body = (char*)malloc((size_t)length + 1);
        if (!body || recv_all(client->socket, body, length) != 0) {
            free(body);
            client->connected = false;
            break;
        }
        body[length] = '\0';
        
        // === ADMISSION CONTROL ===
        // Try to acquire a processing slot
        if (!try_acquire_slot()) {
            // Overloaded - reject request immediately
            send_rejection(client);
            free(body);
            continue;  // Stay connected, just reject this request
        }
        
        // Process request (slot acquired)
        process_request(engine, client, type, body, length);
        
        // Release the processing slot
        release_slot();
        
        free(body);
    }
    
    // Cleanup
    LOG_DEBUG("Client disconnected");
    remove_client(data->server, client);
    free(client->read_buffer);
    free(client);
    free(data);
    
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

int server_start(ServerContext* server) {
    if (!server) return -1;
    
    // Create socket
    socket_t listen_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_socket == INVALID_SOCK) {
        LOG_ERROR("Failed to create socket");
        return -1;
    }
    
    // Set socket options
    int opt = 1;
    setsockopt(listen_socket, SOL_SOCKET, SO_REUSEADDR, 
               (const char*)&opt, sizeof(opt));
    
    // Bind
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr = server->bind_address;
    addr.sin_port = htons(server->port);
    
    if (bind(listen_socket, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        LOG_ERROR("Failed to bind to port %d", server->port);
        close_socket(listen_socket);
        return -1;
    }
    
    // Listen
    if (listen(listen_socket, SOMAXCONN) < 0) {
        LOG_ERROR("Failed to listen");
        close_socket(listen_socket);
        return -1;
    }
    
    swap_listen_socket(server, listen_socket);
    LOG_INFO("Server listening on port %d (multi-threaded)", server->port);
    
    // Accept loop - spawn thread per client
    while (atomic_counter_get(&server->running)) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        
        socket_t client_socket = accept(listen_socket,
                                        (struct sockaddr*)&client_addr, &addr_len);
        
        if (client_socket == INVALID_SOCK) {
            if (atomic_counter_get(&server->running)) {
                LOG_ERROR("Accept failed");
                sleep_ms(10);
            }
            continue;
        }
        send_immediately(client_socket);
        
        LOG_DEBUG("Client connected from %s:%d",
                 inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));
        
        // Create client connection
        ClientConnection* client = (ClientConnection*)calloc(1, sizeof(ClientConnection));
        client->socket = client_socket;
        client->addr = client_addr;
        client->connected = true;
        client->read_buffer = (char*)malloc(READ_BUFFER_SIZE);
        client->read_buffer_size = READ_BUFFER_SIZE;
        
        // Create thread data
        ClientHandlerData* handler_data = (ClientHandlerData*)malloc(sizeof(ClientHandlerData));
        handler_data->server = server;
        handler_data->client = client;
        handler_data->engine = (LSMEngine*)server->engine;
        
        if (add_client(server, client) != 0) {
            LOG_ERROR("Out of memory, dropping a client");
            close_socket(client_socket);
            free(client->read_buffer);
            free(client);
            free(handler_data);
            continue;
        }
        
        // Spawn client handler thread
        bool started;
#ifdef _WIN32
        HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, client_handler_thread, handler_data, 0, NULL);
        started = thread != NULL;
        if (started) CloseHandle(thread); // Detach
#else
        pthread_t thread;
        started = pthread_create(&thread, NULL, client_handler_thread, handler_data) == 0;
        if (started) pthread_detach(thread);
#endif
        
        if (!started) {
            LOG_ERROR("Failed to start a client thread");
            remove_client(server, client);
            free(client->read_buffer);
            free(client);
            free(handler_data);
        }
    }
    
    return 0;
}

void server_stop(ServerContext* server) {
    if (!server) return;
    
    atomic_counter_set(&server->running, 0);
    
    socket_t sock = swap_listen_socket(server, INVALID_SOCK);
    if (sock != INVALID_SOCK) {
        shutdown_socket(sock);
        close_socket(sock);
    }
}

void server_destroy(ServerContext* server) {
    if (!server) return;
    
    server_stop(server);
    disconnect_clients(server);
    
    if (server->workers) {
        worker_pool_destroy(server->workers);
    }
    
#ifdef _WIN32
    DeleteCriticalSection(&server->clients_lock);
    WSACleanup();
#else
    pthread_mutex_destroy(&server->clients_lock);
#endif
    
    free(server->clients);
    free(server);
}

// --- Client API ---

ClientConnection* client_connect(const char* host, int port) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return NULL;
    }
#endif
    
    ClientConnection* client = (ClientConnection*)calloc(1, sizeof(ClientConnection));
    if (!client) return NULL;
    
    client->socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client->socket == INVALID_SOCK) {
        free(client);
        return NULL;
    }
    
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    
#ifdef _WIN32
    addr.sin_addr.s_addr = inet_addr(host);
#else
    inet_pton(AF_INET, host, &addr.sin_addr);
#endif
    
    if (connect(client->socket, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
#ifdef _WIN32
        closesocket(client->socket);
#else
        close(client->socket);
#endif
        free(client);
        return NULL;
    }
    
    send_immediately(client->socket);
    client->connected = true;
    client->read_buffer = (char*)malloc(READ_BUFFER_SIZE);
    client->read_buffer_size = READ_BUFFER_SIZE;
    
    return client;
}

void client_disconnect(ClientConnection* client) {
    if (!client) return;
    
#ifdef _WIN32
    closesocket(client->socket);
#else
    close(client->socket);
#endif
    
    free(client->read_buffer);
    free(client);
}

int client_send(ClientConnection* client, MessageType type,
                const char* data, size_t len) {
    if (!client || !client->connected) return -1;
    
    char header[5];
    protocol_write_header(header, type, (uint32_t)len);
    
    if (send_all(client->socket, header, 5) != 0) return -1;
    return send_all(client->socket, data, len);
}

int client_receive(ClientConnection* client, MessageType* type_out,
                   char** data_out, size_t* len_out) {
    if (!client || !client->connected) return -1;
    
    char header[5];
    if (recv_all(client->socket, header, 5) != 0) return -1;
    
    uint32_t length;
    protocol_read_header(header, type_out, &length);
    
    *data_out = (char*)malloc((size_t)length + 1);
    if (!*data_out) return -1;
    
    if (recv_all(client->socket, *data_out, length) != 0) {
        free(*data_out);
        *data_out = NULL;
        return -1;
    }
    (*data_out)[length] = '\0';
    *len_out = length;
    
    return 0;
}
