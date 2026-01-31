/**
 * Async I/O Abstraction Layer
 * 
 * Platform-specific implementations:
 * - Windows: IOCP (I/O Completion Ports)
 * - Linux: io_uring (if available) or epoll fallback
 * 
 * Provides unified API for non-blocking disk I/O
 */

#ifndef NDB_ASYNC_IO_H
#define NDB_ASYNC_IO_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

// Platform detection
#if defined(__linux__)
    #define AIO_PLATFORM_LINUX
    #if __has_include(<liburing.h>)
        #define AIO_USE_IOURING 1
    #else
        #define AIO_USE_IOURING 0
    #endif
#elif defined(_WIN32)
    #define AIO_PLATFORM_WINDOWS
#else
    #define AIO_PLATFORM_FALLBACK
#endif

// Opaque async I/O context
typedef struct AsyncIO AsyncIO;

// Operation types
typedef enum {
    AIO_OP_READ,
    AIO_OP_WRITE,
    AIO_OP_FSYNC,
    AIO_OP_CLOSE
} AioOpType;

// Completion callback
typedef void (*AioCallback)(void* user_data, int result, size_t bytes_transferred);

// I/O Request
typedef struct {
    AioOpType type;
    int fd;                     // File descriptor (or HANDLE cast to int on Windows)
    void* buffer;
    size_t offset;              // File offset
    size_t length;
    void* user_data;
    AioCallback callback;
} AioRequest;

// Completion event (returned by poll)
typedef struct {
    void* user_data;
    int result;                 // 0 = success, negative = error
    size_t bytes_transferred;
} AioCompletion;

// ============ API ============

// Create async I/O context
// queue_depth: max pending requests (typically 64-256)
AsyncIO* aio_create(int queue_depth);

// Destroy context and cancel pending operations
void aio_destroy(AsyncIO* aio);

// Submit a single request (non-blocking)
// Returns 0 on success, -1 on error
int aio_submit(AsyncIO* aio, AioRequest* req);

// Submit multiple requests at once (batch)
int aio_submit_batch(AsyncIO* aio, AioRequest* reqs, int count);

// Wait for and process completions
// Returns number of completions processed
// timeout_ms: -1 = block forever, 0 = non-blocking, >0 = timeout
int aio_poll(AsyncIO* aio, int timeout_ms);

// Get number of pending requests
int aio_pending_count(AsyncIO* aio);


// ============ Convenience Wrappers ============

// Async file read
int aio_read(AsyncIO* aio, int fd, void* buf, size_t len, size_t offset,
             AioCallback cb, void* user_data);

// Async file write
int aio_write(AsyncIO* aio, int fd, const void* buf, size_t len, size_t offset,
              AioCallback cb, void* user_data);

// Async fsync
int aio_fsync(AsyncIO* aio, int fd, AioCallback cb, void* user_data);


// ============ Platform-specific file handling ============

#ifdef AIO_PLATFORM_WINDOWS
// Open file with overlapped flag for async I/O
int aio_open(const char* path, int flags);

// Convert Windows HANDLE to int for unified API
int aio_handle_to_fd(void* handle);
#endif

// Get platform name
const char* aio_platform_name(void);

#endif // NDB_ASYNC_IO_H
