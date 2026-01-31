/**
 * Custom Memory Allocator
 * - Slab allocator for fixed-size objects (SkipListNode, etc.)
 * - Thread-local arena for temporary allocations
 */

#ifndef NDB_ALLOCATOR_H
#define NDB_ALLOCATOR_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

// ============ Slab Allocator ============
// For fixed-size objects that are frequently allocated/freed

typedef struct SlabAllocator SlabAllocator;

// Create slab allocator for objects of given size
// objects_per_slab: how many objects per 4KB page (0 = auto)
SlabAllocator* slab_create(size_t object_size, size_t objects_per_slab);

// Destroy slab allocator and all allocated memory
void slab_destroy(SlabAllocator* slab);

// Allocate one object (O(1) from free list)
void* slab_alloc(SlabAllocator* slab);

// Free one object (O(1) add to free list)
void slab_free(SlabAllocator* slab, void* ptr);

// Get stats
size_t slab_allocated_count(SlabAllocator* slab);
size_t slab_free_count(SlabAllocator* slab);
size_t slab_memory_usage(SlabAllocator* slab);


// ============ Thread-Local Arena ============
// For temporary allocations within a request

// Initialize thread-local arena (call once per thread)
void ndb_arena_thread_init(size_t size);

// Allocate from arena (fast bump pointer)
void* ndb_arena_alloc(size_t size);

// Allocate and zero-initialize
void* ndb_arena_calloc(size_t count, size_t size);

// Duplicate string into arena
char* ndb_arena_strdup(const char* str);

// Reset arena for next request (doesn't free memory)
void ndb_arena_reset(void);

// Destroy thread-local arena
void ndb_arena_thread_destroy(void);


// ============ Memory Pool ============
// Pre-allocated pool of fixed-size buffers

typedef struct MemPool MemPool;

MemPool* mempool_create(size_t buffer_size, size_t count);
void mempool_destroy(MemPool* pool);
void* mempool_get(MemPool* pool);
void mempool_put(MemPool* pool, void* buf);


// ============ Global Stats ============

typedef struct {
    size_t slab_pages_allocated;
    size_t slab_objects_in_use;
    size_t arena_bytes_allocated;
    size_t arena_bytes_used;
    size_t pool_buffers_in_use;
    size_t malloc_calls;
    size_t free_calls;
} MemoryStats;

MemoryStats mem_get_stats(void);
void mem_reset_stats(void);

#endif // NDB_ALLOCATOR_H
