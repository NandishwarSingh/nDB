/**
 * Ndb-C Server Header
 * Networking, Protocol, and Worker Thread Pool
 */

#ifndef SERVER_H
#define SERVER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef SOCKET socket_t;
#define INVALID_SOCK INVALID_SOCKET
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
typedef int socket_t;
#define INVALID_SOCK -1
#endif

#include "platform.h"

// Protocol constants
#define NDB_PROTOCOL_VERSION 1
#define NDB_DEFAULT_PORT 5555
#define NDB_MAX_PACKET_SIZE (16 * 1024 * 1024) // 16MB max

// Message types
typedef enum {
    MSG_QUERY = 1,
    MSG_QUERY_RESULT = 2,
    MSG_PUT = 3,
    MSG_GET = 4,
    MSG_DELETE = 5,
    MSG_OK = 6,
    MSG_ERROR = 7,
    MSG_PING = 8,
    MSG_PONG = 9,
    MSG_STATS = 10,          // Server-side latency metrics
    
    // Blob operations (binary)
    MSG_BLOB_PUT = 11,       // Upload blob chunk
    MSG_BLOB_GET = 12,       // Download blob chunk
    MSG_BLOB_DELETE = 13,    // Delete blob and all chunks
    MSG_BLOB_INFO = 14,      // Get blob metadata
    MSG_BLOB_STREAM = 15     // Stream all chunks
} MessageType;

// Protocol header (5 bytes)
#pragma pack(push, 1)
typedef struct {
    uint8_t type;       // MessageType
    uint32_t length;    // Payload length (big-endian)
} ProtocolHeader;
#pragma pack(pop)

// Client connection
typedef struct {
    socket_t socket;
    struct sockaddr_in addr;
    bool connected;
    char* read_buffer;
    size_t read_buffer_size;
    size_t read_buffer_used;
} ClientConnection;

// Worker thread task
typedef struct WorkerTask {
    ClientConnection* client;
    char* request_data;
    size_t request_len;
    MessageType type;
    struct WorkerTask* next;
} WorkerTask;

// Task queue
typedef struct {
    WorkerTask* head;
    WorkerTask* tail;
    int count;
#ifdef _WIN32
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE not_empty;
#else
    pthread_mutex_t lock;
    pthread_cond_t not_empty;
#endif
    bool shutdown;
} TaskQueue;

// Worker thread pool
typedef struct {
    int thread_count;
#ifdef _WIN32
    HANDLE* threads;
#else
    pthread_t* threads;
#endif
    TaskQueue* queue;
    void* engine; // LSMEngine*
} WorkerPool;

// Server context
typedef struct {
    socket_t listen_socket;
    int port;
    struct in_addr bind_address;
    AtomicCounter running;
    
    // Worker pool
    WorkerPool* workers;
    
    // Database engine
    void* engine; // LSMEngine*
    
    // Client connections
    ClientConnection** clients;
    int client_count;
    int client_capacity;
    
#ifdef _WIN32
    CRITICAL_SECTION clients_lock;
#else
    pthread_mutex_t clients_lock;
#endif
} ServerContext;

// Server options
typedef struct {
    int port;
    int worker_threads;
    int max_clients;            // Room made for clients up front, not a limit
    const char* bind_address;   // IPv4 address, or NULL for every interface
} ServerOptions;

// Server API
ServerContext* server_create(ServerOptions* opts, void* engine);
int server_start(ServerContext* server);
void server_stop(ServerContext* server);
void server_destroy(ServerContext* server);

// Client API
ClientConnection* client_connect(const char* host, int port);
void client_disconnect(ClientConnection* client);
int client_send(ClientConnection* client, MessageType type, 
                const char* data, size_t len);
int client_receive(ClientConnection* client, MessageType* type_out,
                   char** data_out, size_t* len_out);

// Protocol helpers
int protocol_write_header(char* buffer, MessageType type, uint32_t length);
int protocol_read_header(const char* buffer, MessageType* type, uint32_t* length);

// Worker pool API
WorkerPool* worker_pool_create(int thread_count, void* engine);
void worker_pool_destroy(WorkerPool* pool);
int worker_pool_submit(WorkerPool* pool, WorkerTask* task);

#endif // SERVER_H
