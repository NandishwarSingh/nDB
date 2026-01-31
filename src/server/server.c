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
static volatile LONG g_in_flight = 0;
static volatile LONG g_rejected = 0;
static volatile LONG g_total = 0;

// Global server metrics
static ServerMetrics g_metrics;
static bool g_metrics_initialized = false;

static bool try_acquire_slot(void) {
    LONG current = InterlockedIncrement(&g_in_flight);
    InterlockedIncrement(&g_total);
    if (current > MAX_IN_FLIGHT) {
        InterlockedDecrement(&g_in_flight);
        InterlockedIncrement(&g_rejected);
        return false;  // Reject - overloaded
    }
    return true;
}

static void release_slot(void) {
    InterlockedDecrement(&g_in_flight);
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
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response),
                                       "{\"error\":\"%s\"}", 
                                       parse_result->error_msg ? parse_result->error_msg : "Parse error");
            } else {
                ExecResult* exec_result = sql_execute(engine, parse_result->stmt);
                
                if (exec_result->status != 0) {
                    response_type = MSG_ERROR;
                    response_len = snprintf(response, sizeof(response),
                                           "{\"error\":\"%s\"}",
                                           exec_result->error_msg ? exec_result->error_msg : "Execution error");
                } else {
                    // Build JSON response
                    response_len = snprintf(response, sizeof(response),
                                           "{\"status\":\"ok\",\"rows\":%d,\"affected\":%d}",
                                           exec_result->row_count, exec_result->affected_rows);
                }
                
                sql_exec_result_free(exec_result);
            }
            
            sql_parse_result_free(parse_result);
            free(sql);
            break;
        }
        
        case MSG_PUT: {
            // Parse JSON: {"key":"...", "value":"..."}
            // Simple parsing for demo
            const char* key_start = strstr(data, "\"key\":\"");
            const char* val_start = strstr(data, "\"value\":\"");
            
            if (key_start && val_start) {
                key_start += 7;
                val_start += 9;
                
                const char* key_end = strchr(key_start, '"');
                const char* val_end = strchr(val_start, '"');
                
                if (key_end && val_end) {
                    size_t key_len_parsed = key_end - key_start;
                    size_t val_len = val_end - val_start;
                    
                    char* key = str_ndup(key_start, key_len_parsed);
                    char* value = str_ndup(val_start, val_len);
                    
                    uint64_t op_start = get_time_us();
                    int rc = lsm_put(engine, key, key_len_parsed, value, val_len);
                    uint64_t op_elapsed = get_time_us() - op_start;
                    
                    // Record latency
                    histogram_record(&g_metrics.put_latency, op_elapsed);
                    g_metrics.total_puts++;
                    
                    if (rc == 0) {
                        response_len = snprintf(response, sizeof(response),
                                               "{\"status\":\"ok\"}");
                    } else {
                        response_type = MSG_ERROR;
                        response_len = snprintf(response, sizeof(response),
                                               "{\"error\":\"Put failed\"}");
                    }
                    
                    free(key);
                    free(value);
                } else {
                    response_type = MSG_ERROR;
                    response_len = snprintf(response, sizeof(response),
                                           "{\"error\":\"Invalid JSON\"}");
                }
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response),
                                       "{\"error\":\"Missing key or value\"}");
            }
            break;
        }
        
        case MSG_GET: {
            // Parse JSON: {"key":"..."}
            const char* key_start = strstr(data, "\"key\":\"");
            
            if (key_start) {
                key_start += 7;
                const char* key_end = strchr(key_start, '"');
                
                if (key_end) {
                    size_t key_len_parsed = key_end - key_start;
                    char* key = str_ndup(key_start, key_len_parsed);
                    
                    void* value = NULL;
                    size_t value_len = 0;
                    
                    uint64_t op_start = get_time_us();
                    int rc = lsm_get(engine, key, key_len_parsed, &value, &value_len);
                    uint64_t op_elapsed = get_time_us() - op_start;
                    
                    // Record latency and hit/miss
                    histogram_record(&g_metrics.get_latency, op_elapsed);
                    g_metrics.total_gets++;
                    
                    if (rc == 0 && value) {
                        g_metrics.get_hits++;
                        // Escape value for JSON
                        response_len = snprintf(response, sizeof(response),
                                               "{\"status\":\"ok\",\"value\":\"%.*s\"}",
                                               (int)value_len, (char*)value);
                        free(value);
                    } else {
                        g_metrics.get_misses++;
                        response_len = snprintf(response, sizeof(response),
                                               "{\"status\":\"not_found\"}");
                    }
                    
                    free(key);
                }
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response),
                                       "{\"error\":\"Missing key\"}");
            }
            break;
        }
        
        case MSG_DELETE: {
            const char* key_start = strstr(data, "\"key\":\"");
            
            if (key_start) {
                key_start += 7;
                const char* key_end = strchr(key_start, '"');
                
                if (key_end) {
                    size_t key_len_parsed = key_end - key_start;
                    char* key = str_ndup(key_start, key_len_parsed);
                    
                    uint64_t op_start = get_time_us();
                    int rc = lsm_delete(engine, key, key_len_parsed);
                    uint64_t op_elapsed = get_time_us() - op_start;
                    
                    // Record latency
                    histogram_record(&g_metrics.delete_latency, op_elapsed);
                    g_metrics.total_deletes++;
                    
                    if (rc == 0) {
                        response_len = snprintf(response, sizeof(response),
                                               "{\"status\":\"ok\"}");
                    } else {
                        response_type = MSG_ERROR;
                        response_len = snprintf(response, sizeof(response),
                                               "{\"error\":\"Delete failed\"}");
                    }
                    
                    free(key);
                }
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
            
            // Parse blob_id
            uint32_t blob_id_len = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            p += 4;
            if (blob_id_len > BLOB_MAX_ID_LEN || (size_t)(p - (const uint8_t*)data) + blob_id_len > len) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid blob ID\"}");
                break;
            }
            char blob_id[BLOB_MAX_ID_LEN] = {0};
            memcpy(blob_id, p, blob_id_len);
            p += blob_id_len;
            
            // Parse content_type
            uint16_t ct_len = (p[0] << 8) | p[1];
            p += 2;
            char content_type[BLOB_MAX_CONTENT_TYPE_LEN] = {0};
            if (ct_len > 0 && ct_len < BLOB_MAX_CONTENT_TYPE_LEN) {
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
            uint32_t blob_id_len = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            p += 4;
            
            char blob_id[BLOB_MAX_ID_LEN] = {0};
            if (blob_id_len < BLOB_MAX_ID_LEN) {
                memcpy(blob_id, p, blob_id_len);
            }
            p += blob_id_len;
            
            uint32_t chunk_index = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            
            void* chunk_data = NULL;
            size_t chunk_len = 0;
            int rc = blob_get_chunk(engine, blob_id, chunk_index, &chunk_data, &chunk_len);
            
            if (rc == 0 && chunk_data) {
                // Send binary chunk response
                char header[5];
                protocol_write_header(header, MSG_BLOB_GET, (uint32_t)chunk_len);
                send(client->socket, header, 5, 0);
                send(client->socket, (const char*)chunk_data, (int)chunk_len, 0);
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
            const char* id_start = strstr(data, "\"blob_id\":\"");
            if (id_start) {
                id_start += 11;
                const char* id_end = strchr(id_start, '"');
                if (id_end) {
                    char blob_id[BLOB_MAX_ID_LEN] = {0};
                    size_t id_len = id_end - id_start;
                    if (id_len < BLOB_MAX_ID_LEN) {
                        strncpy(blob_id, id_start, id_len);
                    }
                    
                    int rc = blob_delete(engine, blob_id);
                    if (rc == 0) {
                        response_len = snprintf(response, sizeof(response), "{\"status\":\"deleted\"}");
                    } else {
                        response_type = MSG_ERROR;
                        response_len = snprintf(response, sizeof(response), "{\"error\":\"Blob not found\"}");
                    }
                }
            } else {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Missing blob_id\"}");
            }
            break;
        }
        
        case MSG_BLOB_INFO: {
            // JSON format: {"blob_id":"..."}
            const char* id_start = strstr(data, "\"blob_id\":\"");
            if (id_start) {
                id_start += 11;
                const char* id_end = strchr(id_start, '"');
                if (id_end) {
                    char blob_id[BLOB_MAX_ID_LEN] = {0};
                    size_t id_len = id_end - id_start;
                    if (id_len < BLOB_MAX_ID_LEN) {
                        strncpy(blob_id, id_start, id_len);
                    }
                    
                    BlobMetadata meta;
                    int rc = blob_get_info(engine, blob_id, &meta);
                    if (rc == 0) {
                        response_len = snprintf(response, sizeof(response),
                            "{\"blob_id\":\"%s\",\"content_type\":\"%s\","
                            "\"total_size\":%llu,\"chunk_count\":%u}",
                            meta.blob_id, meta.content_type,
                            (unsigned long long)meta.total_size, meta.chunk_count);
                    } else {
                        response_type = MSG_ERROR;
                        response_len = snprintf(response, sizeof(response), "{\"error\":\"Blob not found\"}");
                    }
                }
            }
            break;
        }
        
        case MSG_BLOB_STREAM: {
            // Binary format: [blob_id_len:4][blob_id]
            if (len < 4) {
                response_type = MSG_ERROR;
                response_len = snprintf(response, sizeof(response), "{\"error\":\"Invalid stream request\"}");
                break;
            }
            
            const uint8_t* p = (const uint8_t*)data;
            uint32_t blob_id_len = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            p += 4;
            
            char blob_id[BLOB_MAX_ID_LEN] = {0};
            if (blob_id_len < BLOB_MAX_ID_LEN) {
                memcpy(blob_id, p, blob_id_len);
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
            send(client->socket, proto_header, 5, 0);
            send(client->socket, header_packet, (int)header_len, 0);
            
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
                    send(client->socket, proto_header, 5, 0);
                    send(client->socket, (const char*)index_bytes, 4, 0);
                    send(client->socket, (const char*)chunk_data, (int)chunk_len, 0);
                    
                    free(chunk_data);  // Free immediately after sending
                }
            }
            
            // Send end-of-stream marker
            protocol_write_header(proto_header, MSG_OK, 0);
            send(client->socket, proto_header, 5, 0);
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
    send(client->socket, header, 5, 0);
    send(client->socket, response, (int)response_len, 0);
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
    pool->queue->shutdown = true;
    
#ifdef _WIN32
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
    
    int worker_count = opts ? opts->worker_threads : DEFAULT_WORKERS;
    if (worker_count <= 0) worker_count = DEFAULT_WORKERS;
    
    int max_clients = opts ? opts->max_clients : DEFAULT_MAX_CLIENTS;
    if (max_clients <= 0) max_clients = DEFAULT_MAX_CLIENTS;
    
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
    ClientConnection* client;
    LSMEngine* engine;
} ClientHandlerData;

// Send rejection response when overloaded
static void send_rejection(ClientConnection* client) {
    const char* reject_msg = "{\"error\":\"Server overloaded\",\"code\":503}";
    size_t len = strlen(reject_msg);
    char header[5];
    protocol_write_header(header, MSG_ERROR, (uint32_t)len);
    send(client->socket, header, 5, 0);
    send(client->socket, reject_msg, (int)len, 0);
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
        int received = recv(client->socket, header, 5, 0);
        
        if (received <= 0) {
            client->connected = false;
            break;
        }
        
        if (received < 5) continue;
        
        MessageType type;
        uint32_t length;
        protocol_read_header(header, &type, &length);
        
        if (length > NDB_MAX_PACKET_SIZE) {
            LOG_ERROR("Packet too large: %u", length);
            client->connected = false;
            break;
        }
        
        // Read body
        char* body = (char*)malloc(length + 1);
        size_t body_received = 0;
        while (body_received < length) {
            received = recv(client->socket, body + body_received, 
                           (int)(length - body_received), 0);
            if (received <= 0) break;
            body_received += received;
        }
        body[body_received] = '\0';
        
        if (body_received < length) {
            free(body);
            client->connected = false;
            break;
        }
        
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
#ifdef _WIN32
    closesocket(client->socket);
#else
    close(client->socket);
#endif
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
    server->listen_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server->listen_socket == INVALID_SOCK) {
        LOG_ERROR("Failed to create socket");
        return -1;
    }
    
    // Set socket options
    int opt = 1;
    setsockopt(server->listen_socket, SOL_SOCKET, SO_REUSEADDR, 
               (const char*)&opt, sizeof(opt));
    
    // Bind
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(server->port);
    
    if (bind(server->listen_socket, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        LOG_ERROR("Failed to bind to port %d", server->port);
#ifdef _WIN32
        closesocket(server->listen_socket);
#else
        close(server->listen_socket);
#endif
        return -1;
    }
    
    // Listen
    if (listen(server->listen_socket, SOMAXCONN) < 0) {
        LOG_ERROR("Failed to listen");
        return -1;
    }
    
    server->running = true;
    LOG_INFO("Server listening on port %d (multi-threaded)", server->port);
    
    // Accept loop - spawn thread per client
    while (server->running) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        
        socket_t client_socket = accept(server->listen_socket,
                                        (struct sockaddr*)&client_addr, &addr_len);
        
        if (client_socket == INVALID_SOCK) {
            if (server->running) {
                LOG_ERROR("Accept failed");
            }
            continue;
        }
        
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
        handler_data->client = client;
        handler_data->engine = (LSMEngine*)server->engine;
        
        // Spawn client handler thread
#ifdef _WIN32
        HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, client_handler_thread, handler_data, 0, NULL);
        if (thread) CloseHandle(thread); // Detach
#else
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_create(&thread, &attr, client_handler_thread, handler_data);
        pthread_attr_destroy(&attr);
#endif
    }
    
    return 0;
}

void server_stop(ServerContext* server) {
    if (!server) return;
    
    server->running = false;
    
#ifdef _WIN32
    closesocket(server->listen_socket);
#else
    close(server->listen_socket);
#endif
}

void server_destroy(ServerContext* server) {
    if (!server) return;
    
    server_stop(server);
    
    if (server->workers) {
        worker_pool_destroy(server->workers);
    }
    
    // Close all client connections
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
    
    if (send(client->socket, header, 5, 0) != 5) return -1;
    if (len > 0 && send(client->socket, data, (int)len, 0) != (int)len) return -1;
    
    return 0;
}

int client_receive(ClientConnection* client, MessageType* type_out,
                   char** data_out, size_t* len_out) {
    if (!client || !client->connected) return -1;
    
    char header[5];
    int received = recv(client->socket, header, 5, 0);
    if (received != 5) return -1;
    
    uint32_t length;
    protocol_read_header(header, type_out, &length);
    
    *data_out = (char*)malloc(length + 1);
    if (!*data_out) return -1;
    
    size_t total = 0;
    while (total < length) {
        received = recv(client->socket, *data_out + total, (int)(length - total), 0);
        if (received <= 0) {
            free(*data_out);
            *data_out = NULL;
            return -1;
        }
        total += received;
    }
    (*data_out)[length] = '\0';
    *len_out = length;
    
    return 0;
}
