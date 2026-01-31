/**
 * Custom Memory Allocator Implementation
 * 
 * Slab Allocator:
 * - Pre-allocates pages of fixed-size slots
 * - O(1) alloc/free from free list
 * - No fragmentation for same-size objects
 *
 * Thread-Local Arena:
 * - Bump-pointer allocation (fastest)
 * - Reset all at once (no individual free)
 * - Perfect for request processing
 */

#include "allocator.h"
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

// ============ Statistics ============

static volatile long g_slab_pages = 0;
static volatile long g_slab_objects = 0;
static volatile long g_arena_allocated = 0;
static volatile long g_arena_used = 0;
static volatile long g_malloc_calls = 0;
static volatile long g_free_calls = 0;

#ifdef _WIN32
#define ATOMIC_INC(x) InterlockedIncrement(&(x))
#define ATOMIC_DEC(x) InterlockedDecrement(&(x))
#define ATOMIC_ADD(x, v) InterlockedAdd(&(x), (v))
#else
#define ATOMIC_INC(x) __sync_fetch_and_add(&(x), 1)
#define ATOMIC_DEC(x) __sync_fetch_and_sub(&(x), 1)
#define ATOMIC_ADD(x, v) __sync_fetch_and_add(&(x), (v))
#endif

// ============ Slab Allocator ============

#define SLAB_PAGE_SIZE 4096

typedef struct SlabPage {
    struct SlabPage* next;
    uint8_t data[];
} SlabPage;

typedef struct FreeNode {
    struct FreeNode* next;
} FreeNode;

struct SlabAllocator {
    size_t object_size;         // Size of each object
    size_t slot_size;           // Size including alignment
    size_t objects_per_page;    // Objects per 4KB page
    SlabPage* pages;            // All allocated pages
    FreeNode* free_list;        // Free slots
    size_t allocated_count;     // Objects in use
    size_t total_slots;         // Total slots available
    
#ifdef _WIN32
    CRITICAL_SECTION lock;
#else
    pthread_mutex_t lock;
#endif
};

SlabAllocator* slab_create(size_t object_size, size_t objects_per_slab) {
    if (object_size < sizeof(FreeNode)) {
        object_size = sizeof(FreeNode);
    }
    
    // Align to 8 bytes
    size_t slot_size = (object_size + 7) & ~7;
    
    SlabAllocator* slab = (SlabAllocator*)calloc(1, sizeof(SlabAllocator));
    if (!slab) return NULL;
    
    slab->object_size = object_size;
    slab->slot_size = slot_size;
    
    if (objects_per_slab == 0) {
        // Auto-calculate: fit in 4KB page
        slab->objects_per_page = (SLAB_PAGE_SIZE - sizeof(SlabPage)) / slot_size;
        if (slab->objects_per_page < 1) slab->objects_per_page = 1;
    } else {
        slab->objects_per_page = objects_per_slab;
    }
    
#ifdef _WIN32
    InitializeCriticalSection(&slab->lock);
#else
    pthread_mutex_init(&slab->lock, NULL);
#endif
    
    return slab;
}

static void slab_grow(SlabAllocator* slab) {
    size_t page_size = sizeof(SlabPage) + slab->objects_per_page * slab->slot_size;
    SlabPage* page = (SlabPage*)malloc(page_size);
    if (!page) return;
    
    ATOMIC_INC(g_slab_pages);
    ATOMIC_INC(g_malloc_calls);
    
    page->next = slab->pages;
    slab->pages = page;
    
    // Add all slots to free list
    for (size_t i = 0; i < slab->objects_per_page; i++) {
        FreeNode* node = (FreeNode*)(page->data + i * slab->slot_size);
        node->next = slab->free_list;
        slab->free_list = node;
    }
    
    slab->total_slots += slab->objects_per_page;
}

void slab_destroy(SlabAllocator* slab) {
    if (!slab) return;
    
    SlabPage* page = slab->pages;
    while (page) {
        SlabPage* next = page->next;
        free(page);
        ATOMIC_INC(g_free_calls);
        page = next;
    }
    
#ifdef _WIN32
    DeleteCriticalSection(&slab->lock);
#else
    pthread_mutex_destroy(&slab->lock);
#endif
    
    free(slab);
}

void* slab_alloc(SlabAllocator* slab) {
    if (!slab) return NULL;
    
#ifdef _WIN32
    EnterCriticalSection(&slab->lock);
#else
    pthread_mutex_lock(&slab->lock);
#endif
    
    // Grow if needed
    if (!slab->free_list) {
        slab_grow(slab);
    }
    
    void* result = NULL;
    if (slab->free_list) {
        FreeNode* node = slab->free_list;
        slab->free_list = node->next;
        slab->allocated_count++;
        ATOMIC_INC(g_slab_objects);
        result = node;
    }
    
#ifdef _WIN32
    LeaveCriticalSection(&slab->lock);
#else
    pthread_mutex_unlock(&slab->lock);
#endif
    
    return result;
}

void slab_free(SlabAllocator* slab, void* ptr) {
    if (!slab || !ptr) return;
    
#ifdef _WIN32
    EnterCriticalSection(&slab->lock);
#else
    pthread_mutex_lock(&slab->lock);
#endif
    
    FreeNode* node = (FreeNode*)ptr;
    node->next = slab->free_list;
    slab->free_list = node;
    slab->allocated_count--;
    ATOMIC_DEC(g_slab_objects);
    
#ifdef _WIN32
    LeaveCriticalSection(&slab->lock);
#else
    pthread_mutex_unlock(&slab->lock);
#endif
}

size_t slab_allocated_count(SlabAllocator* slab) {
    return slab ? slab->allocated_count : 0;
}

size_t slab_free_count(SlabAllocator* slab) {
    return slab ? (slab->total_slots - slab->allocated_count) : 0;
}

size_t slab_memory_usage(SlabAllocator* slab) {
    if (!slab) return 0;
    size_t page_size = sizeof(SlabPage) + slab->objects_per_page * slab->slot_size;
    size_t num_pages = 0;
    for (SlabPage* p = slab->pages; p; p = p->next) num_pages++;
    return num_pages * page_size;
}


// ============ Thread-Local Arena ============

typedef struct {
    uint8_t* base;
    size_t size;
    size_t offset;
    size_t high_water;
} ThreadArena;

// Thread-local storage (cross-compiler compatible)
#if defined(_MSC_VER)
static __declspec(thread) ThreadArena* tls_arena = NULL;
#else
static __thread ThreadArena* tls_arena = NULL;
#endif

void ndb_arena_thread_init(size_t size) {
    if (tls_arena) return;  // Already initialized
    
    tls_arena = (ThreadArena*)malloc(sizeof(ThreadArena));
    if (!tls_arena) return;
    
    tls_arena->size = size;
    tls_arena->base = (uint8_t*)malloc(size);
    tls_arena->offset = 0;
    tls_arena->high_water = 0;
    
    if (!tls_arena->base) {
        free(tls_arena);
        tls_arena = NULL;
        return;
    }
    
    ATOMIC_ADD(g_arena_allocated, (long)size);
    ATOMIC_INC(g_malloc_calls);
}

void* ndb_arena_alloc(size_t size) {
    if (!tls_arena || !tls_arena->base) return malloc(size);
    
    // Align to 8 bytes
    size = (size + 7) & ~7;
    
    if (tls_arena->offset + size > tls_arena->size) {
        // Arena full, fall back to malloc
        ATOMIC_INC(g_malloc_calls);
        return malloc(size);
    }
    
    void* ptr = tls_arena->base + tls_arena->offset;
    tls_arena->offset += size;
    
    if (tls_arena->offset > tls_arena->high_water) {
        tls_arena->high_water = tls_arena->offset;
    }
    
    return ptr;
}

void* ndb_arena_calloc(size_t count, size_t size) {
    size_t total = count * size;
    void* ptr = ndb_arena_alloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

char* ndb_arena_strdup(const char* str) {
    if (!str) return NULL;
    size_t len = strlen(str) + 1;
    char* dup = (char*)ndb_arena_alloc(len);
    if (dup) memcpy(dup, str, len);
    return dup;
}

void ndb_arena_reset(void) {
    if (tls_arena) {
        tls_arena->offset = 0;
    }
}

void ndb_arena_thread_destroy(void) {
    if (tls_arena) {
        ATOMIC_INC(g_free_calls);
        free(tls_arena->base);
        free(tls_arena);
        tls_arena = NULL;
    }
}


// ============ Memory Pool ============

struct MemPool {
    size_t buffer_size;
    size_t count;
    void** buffers;
    size_t free_count;
    
#ifdef _WIN32
    CRITICAL_SECTION lock;
#else
    pthread_mutex_t lock;
#endif
};

MemPool* mempool_create(size_t buffer_size, size_t count) {
    MemPool* pool = (MemPool*)calloc(1, sizeof(MemPool));
    if (!pool) return NULL;
    
    pool->buffer_size = buffer_size;
    pool->count = count;
    pool->buffers = (void**)malloc(count * sizeof(void*));
    
    if (!pool->buffers) {
        free(pool);
        return NULL;
    }
    
    // Pre-allocate buffers
    for (size_t i = 0; i < count; i++) {
        pool->buffers[i] = malloc(buffer_size);
        if (pool->buffers[i]) {
            pool->free_count++;
        }
    }
    
#ifdef _WIN32
    InitializeCriticalSection(&pool->lock);
#else
    pthread_mutex_init(&pool->lock, NULL);
#endif
    
    return pool;
}

void mempool_destroy(MemPool* pool) {
    if (!pool) return;
    
    for (size_t i = 0; i < pool->count; i++) {
        free(pool->buffers[i]);
    }
    free(pool->buffers);
    
#ifdef _WIN32
    DeleteCriticalSection(&pool->lock);
#else
    pthread_mutex_destroy(&pool->lock);
#endif
    
    free(pool);
}

void* mempool_get(MemPool* pool) {
    if (!pool) return NULL;
    
    void* buf = NULL;
    
#ifdef _WIN32
    EnterCriticalSection(&pool->lock);
#else
    pthread_mutex_lock(&pool->lock);
#endif
    
    if (pool->free_count > 0) {
        buf = pool->buffers[--pool->free_count];
        pool->buffers[pool->free_count] = NULL;
    }
    
#ifdef _WIN32
    LeaveCriticalSection(&pool->lock);
#else
    pthread_mutex_unlock(&pool->lock);
#endif
    
    // If pool empty, allocate new
    if (!buf) {
        buf = malloc(pool->buffer_size);
    }
    
    return buf;
}

void mempool_put(MemPool* pool, void* buf) {
    if (!pool || !buf) return;
    
#ifdef _WIN32
    EnterCriticalSection(&pool->lock);
#else
    pthread_mutex_lock(&pool->lock);
#endif
    
    if (pool->free_count < pool->count) {
        pool->buffers[pool->free_count++] = buf;
        buf = NULL;
    }
    
#ifdef _WIN32
    LeaveCriticalSection(&pool->lock);
#else
    pthread_mutex_unlock(&pool->lock);
#endif
    
    // If pool full, free the buffer
    if (buf) {
        free(buf);
    }
}


// ============ Global Stats ============

MemoryStats mem_get_stats(void) {
    MemoryStats stats;
    stats.slab_pages_allocated = g_slab_pages;
    stats.slab_objects_in_use = g_slab_objects;
    stats.arena_bytes_allocated = g_arena_allocated;
    stats.arena_bytes_used = g_arena_used;
    stats.pool_buffers_in_use = 0;  // Would need to track
    stats.malloc_calls = g_malloc_calls;
    stats.free_calls = g_free_calls;
    return stats;
}

void mem_reset_stats(void) {
    g_malloc_calls = 0;
    g_free_calls = 0;
}
