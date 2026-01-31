/**
 * Async I/O Implementation - Linux io_uring / fallback
 * 
 * io_uring is the most efficient async I/O on Linux (kernel 5.1+)
 * Falls back to synchronous I/O wrapped with thread pool on older systems
 */

#include "async_io.h"

#ifdef AIO_PLATFORM_LINUX

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>

#if AIO_USE_IOURING
#include <liburing.h>
#endif

// ============ io_uring Implementation ============
#if AIO_USE_IOURING

struct AsyncIO {
    struct io_uring ring;
    int queue_depth;
    volatile int pending;
};

const char* aio_platform_name(void) {
    return "Linux io_uring";
}

AsyncIO* aio_create(int queue_depth) {
    AsyncIO* aio = (AsyncIO*)calloc(1, sizeof(AsyncIO));
    if (!aio) return NULL;
    
    aio->queue_depth = queue_depth;
    
    int ret = io_uring_queue_init(queue_depth, &aio->ring, 0);
    if (ret < 0) {
        free(aio);
        return NULL;
    }
    
    return aio;
}

void aio_destroy(AsyncIO* aio) {
    if (!aio) return;
    io_uring_queue_exit(&aio->ring);
    free(aio);
}

int aio_submit(AsyncIO* aio, AioRequest* req) {
    if (!aio || !req) return -1;
    
    struct io_uring_sqe* sqe = io_uring_get_sqe(&aio->ring);
    if (!sqe) return -1;
    
    // Allocate request copy for completion handling
    AioRequest* req_copy = (AioRequest*)malloc(sizeof(AioRequest));
    if (!req_copy) return -1;
    *req_copy = *req;
    
    switch (req->type) {
        case AIO_OP_READ:
            io_uring_prep_read(sqe, req->fd, req->buffer, req->length, req->offset);
            break;
            
        case AIO_OP_WRITE:
            io_uring_prep_write(sqe, req->fd, req->buffer, req->length, req->offset);
            break;
            
        case AIO_OP_FSYNC:
            io_uring_prep_fsync(sqe, req->fd, 0);
            break;
            
        case AIO_OP_CLOSE:
            io_uring_prep_close(sqe, req->fd);
            break;
    }
    
    io_uring_sqe_set_data(sqe, req_copy);
    __sync_fetch_and_add(&aio->pending, 1);
    
    return io_uring_submit(&aio->ring);
}

int aio_submit_batch(AsyncIO* aio, AioRequest* reqs, int count) {
    for (int i = 0; i < count; i++) {
        struct io_uring_sqe* sqe = io_uring_get_sqe(&aio->ring);
        if (!sqe) break;
        
        AioRequest* req_copy = (AioRequest*)malloc(sizeof(AioRequest));
        if (!req_copy) continue;
        *req_copy = reqs[i];
        
        AioRequest* req = &reqs[i];
        switch (req->type) {
            case AIO_OP_READ:
                io_uring_prep_read(sqe, req->fd, req->buffer, req->length, req->offset);
                break;
            case AIO_OP_WRITE:
                io_uring_prep_write(sqe, req->fd, req->buffer, req->length, req->offset);
                break;
            case AIO_OP_FSYNC:
                io_uring_prep_fsync(sqe, req->fd, 0);
                break;
            case AIO_OP_CLOSE:
                io_uring_prep_close(sqe, req->fd);
                break;
        }
        
        io_uring_sqe_set_data(sqe, req_copy);
        __sync_fetch_and_add(&aio->pending, 1);
    }
    
    return io_uring_submit(&aio->ring);
}

int aio_poll(AsyncIO* aio, int timeout_ms) {
    if (!aio) return -1;
    
    struct io_uring_cqe* cqe;
    int completed = 0;
    
    // Set timeout
    struct __kernel_timespec ts;
    struct __kernel_timespec* pts = NULL;
    if (timeout_ms >= 0) {
        ts.tv_sec = timeout_ms / 1000;
        ts.tv_nsec = (timeout_ms % 1000) * 1000000;
        pts = &ts;
    }
    
    // Wait for first completion
    int ret = io_uring_wait_cqe_timeout(&aio->ring, &cqe, pts);
    if (ret < 0) return completed;
    
    // Process all available completions
    do {
        AioRequest* req = (AioRequest*)io_uring_cqe_get_data(cqe);
        
        if (req && req->callback) {
            int result = cqe->res < 0 ? cqe->res : 0;
            size_t bytes = cqe->res > 0 ? (size_t)cqe->res : 0;
            req->callback(req->user_data, result, bytes);
        }
        
        free(req);
        io_uring_cqe_seen(&aio->ring, cqe);
        __sync_fetch_and_sub(&aio->pending, 1);
        completed++;
        
    } while (io_uring_peek_cqe(&aio->ring, &cqe) == 0);
    
    return completed;
}

int aio_pending_count(AsyncIO* aio) {
    return aio ? aio->pending : 0;
}

#else // Fallback: Thread pool with synchronous I/O

// ============ Fallback Implementation (thread pool) ============

#include <pthread.h>

struct AsyncIO {
    pthread_t* workers;
    int num_workers;
    
    // Simple queue
    AioRequest* queue;
    int queue_head;
    int queue_tail;
    int queue_size;
    
    pthread_mutex_t lock;
    pthread_cond_t not_empty;
    volatile int shutdown;
    volatile int pending;
};

const char* aio_platform_name(void) {
    return "Linux ThreadPool (fallback)";
}

static void* worker_func(void* arg) {
    AsyncIO* aio = (AsyncIO*)arg;
    
    while (1) {
        pthread_mutex_lock(&aio->lock);
        
        while (aio->queue_head == aio->queue_tail && !aio->shutdown) {
            pthread_cond_wait(&aio->not_empty, &aio->lock);
        }
        
        if (aio->shutdown && aio->queue_head == aio->queue_tail) {
            pthread_mutex_unlock(&aio->lock);
            break;
        }
        
        // Get request from queue
        AioRequest req = aio->queue[aio->queue_head];
        aio->queue_head = (aio->queue_head + 1) % aio->queue_size;
        
        pthread_mutex_unlock(&aio->lock);
        
        // Execute synchronously
        ssize_t result = 0;
        
        switch (req.type) {
            case AIO_OP_READ:
                result = pread(req.fd, req.buffer, req.length, req.offset);
                break;
            case AIO_OP_WRITE:
                result = pwrite(req.fd, req.buffer, req.length, req.offset);
                break;
            case AIO_OP_FSYNC:
                result = fsync(req.fd);
                break;
            case AIO_OP_CLOSE:
                result = close(req.fd);
                break;
        }
        
        // Callback
        if (req.callback) {
            int err = (result < 0) ? -errno : 0;
            size_t bytes = (result > 0) ? (size_t)result : 0;
            req.callback(req.user_data, err, bytes);
        }
        
        __sync_fetch_and_sub(&aio->pending, 1);
    }
    
    return NULL;
}

AsyncIO* aio_create(int queue_depth) {
    AsyncIO* aio = (AsyncIO*)calloc(1, sizeof(AsyncIO));
    if (!aio) return NULL;
    
    aio->queue_size = queue_depth;
    aio->queue = (AioRequest*)calloc(queue_depth, sizeof(AioRequest));
    
    pthread_mutex_init(&aio->lock, NULL);
    pthread_cond_init(&aio->not_empty, NULL);
    
    // Create worker threads
    aio->num_workers = 4;
    aio->workers = (pthread_t*)malloc(aio->num_workers * sizeof(pthread_t));
    
    for (int i = 0; i < aio->num_workers; i++) {
        pthread_create(&aio->workers[i], NULL, worker_func, aio);
    }
    
    return aio;
}

void aio_destroy(AsyncIO* aio) {
    if (!aio) return;
    
    aio->shutdown = 1;
    pthread_cond_broadcast(&aio->not_empty);
    
    for (int i = 0; i < aio->num_workers; i++) {
        pthread_join(aio->workers[i], NULL);
    }
    
    free(aio->workers);
    free(aio->queue);
    pthread_mutex_destroy(&aio->lock);
    pthread_cond_destroy(&aio->not_empty);
    free(aio);
}

int aio_submit(AsyncIO* aio, AioRequest* req) {
    if (!aio || !req) return -1;
    
    pthread_mutex_lock(&aio->lock);
    
    int next_tail = (aio->queue_tail + 1) % aio->queue_size;
    if (next_tail == aio->queue_head) {
        // Queue full
        pthread_mutex_unlock(&aio->lock);
        return -1;
    }
    
    aio->queue[aio->queue_tail] = *req;
    aio->queue_tail = next_tail;
    __sync_fetch_and_add(&aio->pending, 1);
    
    pthread_cond_signal(&aio->not_empty);
    pthread_mutex_unlock(&aio->lock);
    
    return 0;
}

int aio_submit_batch(AsyncIO* aio, AioRequest* reqs, int count) {
    int success = 0;
    for (int i = 0; i < count; i++) {
        if (aio_submit(aio, &reqs[i]) == 0) success++;
    }
    return success;
}

int aio_poll(AsyncIO* aio, int timeout_ms) {
    // Thread pool handles completions asynchronously
    // Just sleep if caller wants to wait
    if (timeout_ms > 0) {
        usleep(timeout_ms * 1000);
    }
    return 0;
}

int aio_pending_count(AsyncIO* aio) {
    return aio ? aio->pending : 0;
}

#endif // AIO_USE_IOURING

// ============ Convenience Wrappers ============

int aio_read(AsyncIO* aio, int fd, void* buf, size_t len, size_t offset,
             AioCallback cb, void* user_data) {
    AioRequest req = {
        .type = AIO_OP_READ,
        .fd = fd,
        .buffer = buf,
        .offset = offset,
        .length = len,
        .user_data = user_data,
        .callback = cb
    };
    return aio_submit(aio, &req);
}

int aio_write(AsyncIO* aio, int fd, const void* buf, size_t len, size_t offset,
              AioCallback cb, void* user_data) {
    AioRequest req = {
        .type = AIO_OP_WRITE,
        .fd = fd,
        .buffer = (void*)buf,
        .offset = offset,
        .length = len,
        .user_data = user_data,
        .callback = cb
    };
    return aio_submit(aio, &req);
}

int aio_fsync(AsyncIO* aio, int fd, AioCallback cb, void* user_data) {
    AioRequest req = {
        .type = AIO_OP_FSYNC,
        .fd = fd,
        .buffer = NULL,
        .offset = 0,
        .length = 0,
        .user_data = user_data,
        .callback = cb
    };
    return aio_submit(aio, &req);
}

#endif // AIO_PLATFORM_LINUX
