/**
 * Async I/O Implementation - Windows IOCP
 * 
 * I/O Completion Ports provide the most efficient async I/O on Windows.
 * Each file must be opened with FILE_FLAG_OVERLAPPED.
 */

#include "async_io.h"

#ifdef AIO_PLATFORM_WINDOWS

#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

// Extended OVERLAPPED structure to carry our context
typedef struct {
    OVERLAPPED overlapped;
    AioRequest req;
    AsyncIO* aio;
} IocpOverlapped;

struct AsyncIO {
    HANDLE iocp;               // I/O Completion Port handle
    int queue_depth;
    volatile long pending;
    volatile long completed;
};

const char* aio_platform_name(void) {
    return "Windows IOCP";
}

AsyncIO* aio_create(int queue_depth) {
    AsyncIO* aio = (AsyncIO*)calloc(1, sizeof(AsyncIO));
    if (!aio) return NULL;
    
    aio->queue_depth = queue_depth;
    
    // Create IOCP with no initial file associations
    aio->iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
    if (!aio->iocp) {
        free(aio);
        return NULL;
    }
    
    return aio;
}

void aio_destroy(AsyncIO* aio) {
    if (!aio) return;
    
    if (aio->iocp) {
        CloseHandle(aio->iocp);
    }
    
    free(aio);
}

// Associate a file handle with the IOCP
static int associate_handle(AsyncIO* aio, HANDLE hFile) {
    HANDLE result = CreateIoCompletionPort(hFile, aio->iocp, (ULONG_PTR)hFile, 0);
    return (result != NULL) ? 0 : -1;
}

int aio_submit(AsyncIO* aio, AioRequest* req) {
    if (!aio || !req) return -1;
    
    // Allocate overlapped structure
    IocpOverlapped* ov = (IocpOverlapped*)calloc(1, sizeof(IocpOverlapped));
    if (!ov) return -1;
    
    ov->req = *req;
    ov->aio = aio;
    
    // Set file offset in OVERLAPPED
    ov->overlapped.Offset = (DWORD)(req->offset & 0xFFFFFFFF);
    ov->overlapped.OffsetHigh = (DWORD)(req->offset >> 32);
    
    // Get Windows HANDLE from fd
    HANDLE hFile = (HANDLE)_get_osfhandle(req->fd);
    if (hFile == INVALID_HANDLE_VALUE) {
        free(ov);
        return -1;
    }
    
    // Associate with IOCP (safe to call multiple times)
    associate_handle(aio, hFile);
    
    BOOL ok = FALSE;
    DWORD bytes = 0;
    
    switch (req->type) {
        case AIO_OP_READ:
            ok = ReadFile(hFile, req->buffer, (DWORD)req->length, &bytes, &ov->overlapped);
            break;
            
        case AIO_OP_WRITE:
            ok = WriteFile(hFile, req->buffer, (DWORD)req->length, &bytes, &ov->overlapped);
            break;
            
        case AIO_OP_FSYNC:
            ok = FlushFileBuffers(hFile);
            // FlushFileBuffers is synchronous, post completion manually
            if (ok) {
                PostQueuedCompletionStatus(aio->iocp, 0, (ULONG_PTR)hFile, &ov->overlapped);
            }
            break;
            
        case AIO_OP_CLOSE:
            // Close is synchronous
            CloseHandle(hFile);
            if (req->callback) {
                req->callback(req->user_data, 0, 0);
            }
            free(ov);
            return 0;
    }
    
    DWORD err = GetLastError();
    
    if (!ok && err != ERROR_IO_PENDING) {
        // Real error
        free(ov);
        return -1;
    }
    
    InterlockedIncrement(&aio->pending);
    return 0;
}

int aio_submit_batch(AsyncIO* aio, AioRequest* reqs, int count) {
    int success = 0;
    for (int i = 0; i < count; i++) {
        if (aio_submit(aio, &reqs[i]) == 0) {
            success++;
        }
    }
    return success;
}

int aio_poll(AsyncIO* aio, int timeout_ms) {
    if (!aio) return -1;
    
    DWORD bytes;
    ULONG_PTR key;
    OVERLAPPED* ov;
    
    // Convert timeout
    DWORD timeout = (timeout_ms < 0) ? INFINITE : (DWORD)timeout_ms;
    
    int completed = 0;
    
    // Process completions
    while (1) {
        BOOL ok = GetQueuedCompletionStatus(aio->iocp, &bytes, &key, &ov, 
                                            completed > 0 ? 0 : timeout);
        
        if (!ok && ov == NULL) {
            // Timeout or error with no packet
            break;
        }
        
        if (ov) {
            IocpOverlapped* iov = (IocpOverlapped*)ov;
            
            int result = ok ? 0 : -(int)GetLastError();
            
            // Call user callback
            if (iov->req.callback) {
                iov->req.callback(iov->req.user_data, result, bytes);
            }
            
            InterlockedDecrement(&aio->pending);
            InterlockedIncrement(&aio->completed);
            free(iov);
            completed++;
        }
        
        // After first completion, don't wait for more
        timeout = 0;
    }
    
    return completed;
}

int aio_pending_count(AsyncIO* aio) {
    return aio ? aio->pending : 0;
}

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

// Open file with overlapped flag for async I/O
int aio_open(const char* path, int flags) {
    DWORD access = 0;
    DWORD creation = 0;
    
    if (flags & _O_RDONLY) access = GENERIC_READ;
    else if (flags & _O_WRONLY) access = GENERIC_WRITE;
    else access = GENERIC_READ | GENERIC_WRITE;
    
    if (flags & _O_CREAT) {
        creation = (flags & _O_EXCL) ? CREATE_NEW : OPEN_ALWAYS;
    } else {
        creation = OPEN_EXISTING;
    }
    
    if (flags & _O_TRUNC) creation = CREATE_ALWAYS;
    
    HANDLE hFile = CreateFileA(
        path,
        access,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        creation,
        FILE_FLAG_OVERLAPPED | FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    
    if (hFile == INVALID_HANDLE_VALUE) {
        return -1;
    }
    
    // Convert to C runtime file descriptor
    int fd = _open_osfhandle((intptr_t)hFile, flags);
    return fd;
}

int aio_handle_to_fd(void* handle) {
    return _open_osfhandle((intptr_t)handle, 0);
}

#endif // AIO_PLATFORM_WINDOWS
