/**
 * Ndb-C MemTable Implementation
 * Skip List with Arena Allocator for fast memory management
 */

#include "storage.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

// --- Arena Allocator Implementation ---

Arena* arena_create(size_t size) {
    Arena* arena = (Arena*)malloc(sizeof(Arena));
    if (!arena) return NULL;
    
    arena->buffer = (char*)malloc(size);
    if (!arena->buffer) {
        free(arena);
        return NULL;
    }
    
    arena->size = size;
    arena->offset = 0;
    return arena;
}

void* arena_alloc(Arena* arena, size_t size) {
    if (!arena) return NULL;
    
    // Align to 8 bytes for better performance
    size = (size + 7) & ~7;
    
    if (arena->offset + size > arena->size) {
        return NULL; // Out of memory
    }
    
    void* ptr = arena->buffer + arena->offset;
    arena->offset += size;
    return ptr;
}

void arena_reset(Arena* arena) {
    if (arena) {
        arena->offset = 0;
    }
}

void arena_destroy(Arena* arena) {
    if (arena) {
        free(arena->buffer);
        free(arena);
    }
}

// --- Skip List Implementation ---

// Random level generator for skip list
static int random_level(void) {
    static int seeded = 0;
    if (!seeded) {
        srand((unsigned int)time(NULL));
        seeded = 1;
    }
    
    int level = 1;
    while ((rand() & 0xFFFF) < (0xFFFF * SKIP_LIST_P) && level < MAX_SKIP_LEVEL) {
        level++;
    }
    return level;
}

// Create a new skip node
static SkipNode* create_node(Arena* arena, int level, 
                             const char* key, size_t key_len,
                             const void* value, size_t value_len) {
    // Calculate total size needed
    size_t node_size = sizeof(SkipNode) + level * sizeof(SkipNode*);
    
    SkipNode* node;
    if (arena) {
        node = (SkipNode*)arena_alloc(arena, node_size);
    } else {
        node = (SkipNode*)malloc(node_size);
    }
    
    if (!node) return NULL;
    
    // Allocate and copy key
    if (arena) {
        node->key = (char*)arena_alloc(arena, key_len + 1);
    } else {
        node->key = (char*)malloc(key_len + 1);
    }
    
    if (!node->key) {
        if (!arena) free(node);
        return NULL;
    }
    
    memcpy(node->key, key, key_len);
    node->key[key_len] = '\0';
    node->key_len = (uint32_t)key_len;
    
    // Allocate and copy value if not tombstone
    if (value && value_len > 0) {
        if (arena) {
            node->value = arena_alloc(arena, value_len);
        } else {
            node->value = malloc(value_len);
        }
        
        if (!node->value) {
            if (!arena) {
                free(node->key);
                free(node);
            }
            return NULL;
        }
        
        memcpy(node->value, value, value_len);
        node->value_len = (uint32_t)value_len;
        node->is_tombstone = false;
    } else {
        node->value = NULL;
        node->value_len = 0;
        node->is_tombstone = true;
    }
    
    // Initialize forward pointers
    for (int i = 0; i < level; i++) {
        node->forward[i] = NULL;
    }
    
    return node;
}

MemTable* memtable_create(size_t arena_size) {
    MemTable* mt = (MemTable*)malloc(sizeof(MemTable));
    if (!mt) return NULL;
    
    // Create arena for fast allocation
    mt->arena = arena_create(arena_size > 0 ? arena_size : 4 * 1024 * 1024); // 4MB default
    if (!mt->arena) {
        free(mt);
        return NULL;
    }
    
    // Create sentinel head node
    mt->head = create_node(mt->arena, MAX_SKIP_LEVEL, "", 0, NULL, 0);
    if (!mt->head) {
        arena_destroy(mt->arena);
        free(mt);
        return NULL;
    }
    
    mt->level = 1;
    mt->count = 0;
    mt->size_bytes = 0;
    
    return mt;
}

void memtable_destroy(MemTable* mt) {
    if (!mt) return;
    
    // Arena frees all nodes at once - no need to traverse
    arena_destroy(mt->arena);
    free(mt);
}

// Compare keys
static int key_compare(const char* a, size_t a_len, const char* b, size_t b_len) {
    size_t min_len = a_len < b_len ? a_len : b_len;
    int cmp = memcmp(a, b, min_len);
    if (cmp != 0) return cmp;
    if (a_len < b_len) return -1;
    if (a_len > b_len) return 1;
    return 0;
}

int memtable_put(MemTable* mt, const char* key, size_t key_len,
                 const void* value, size_t value_len) {
    if (!mt || !key) return -1;
    
    SkipNode* update[MAX_SKIP_LEVEL];
    SkipNode* current = mt->head;
    
    // Find position from top level down
    for (int i = mt->level - 1; i >= 0; i--) {
        while (current->forward[i] &&
               key_compare(current->forward[i]->key, current->forward[i]->key_len,
                          key, key_len) < 0) {
            current = current->forward[i];
        }
        update[i] = current;
    }
    
    current = current->forward[0];
    
    // Check if key exists
    if (current && key_compare(current->key, current->key_len, key, key_len) == 0) {
        // Update existing - need to reallocate value
        size_t old_size = current->value_len;
        
        if (value && value_len > 0) {
            void* new_value = arena_alloc(mt->arena, value_len);
            if (!new_value) return -1;
            
            memcpy(new_value, value, value_len);
            current->value = new_value;
            current->value_len = (uint32_t)value_len;
            current->is_tombstone = false;
            
            mt->size_bytes += value_len - old_size;
        } else {
            // Mark as tombstone (delete)
            current->value = NULL;
            current->value_len = 0;
            current->is_tombstone = true;
            mt->size_bytes -= old_size;
        }
        
        return 0;
    }
    
    // Insert new node
    int new_level = random_level();
    
    if (new_level > mt->level) {
        for (int i = mt->level; i < new_level; i++) {
            update[i] = mt->head;
        }
        mt->level = new_level;
    }
    
    SkipNode* new_node = create_node(mt->arena, new_level, key, key_len, value, value_len);
    if (!new_node) return -1;
    
    // Link the node
    for (int i = 0; i < new_level; i++) {
        new_node->forward[i] = update[i]->forward[i];
        update[i]->forward[i] = new_node;
    }
    
    mt->count++;
    mt->size_bytes += key_len + value_len + sizeof(SkipNode);
    
    return 0;
}

int memtable_delete(MemTable* mt, const char* key, size_t key_len) {
    // Delete is implemented as a tombstone insert
    return memtable_put(mt, key, key_len, NULL, 0);
}

void* memtable_get(MemTable* mt, const char* key, size_t key_len,
                   size_t* value_len_out, bool* is_tombstone) {
    if (!mt || !key) return NULL;
    
    SkipNode* current = mt->head;
    
    // Search from top level down
    for (int i = mt->level - 1; i >= 0; i--) {
        while (current->forward[i] &&
               key_compare(current->forward[i]->key, current->forward[i]->key_len,
                          key, key_len) < 0) {
            current = current->forward[i];
        }
    }
    
    current = current->forward[0];
    
    if (current && key_compare(current->key, current->key_len, key, key_len) == 0) {
        if (is_tombstone) *is_tombstone = current->is_tombstone;
        if (value_len_out) *value_len_out = current->value_len;
        return current->value;
    }
    
    return NULL;
}

// --- MemTable Iterator ---

MemTableIterator* memtable_iterator_create(MemTable* mt) {
    if (!mt) return NULL;
    
    MemTableIterator* it = (MemTableIterator*)malloc(sizeof(MemTableIterator));
    if (!it) return NULL;
    
    it->mt = mt;
    it->current = mt->head->forward[0]; // Start at first real node
    
    return it;
}

bool memtable_iterator_valid(MemTableIterator* it) {
    return it && it->current != NULL;
}

void memtable_iterator_next(MemTableIterator* it) {
    if (it && it->current) {
        it->current = it->current->forward[0];
    }
}

const char* memtable_iterator_key(MemTableIterator* it, size_t* len) {
    if (!it || !it->current) return NULL;
    if (len) *len = it->current->key_len;
    return it->current->key;
}

const void* memtable_iterator_value(MemTableIterator* it, size_t* len, bool* is_tombstone) {
    if (!it || !it->current) return NULL;
    if (len) *len = it->current->value_len;
    if (is_tombstone) *is_tombstone = it->current->is_tombstone;
    return it->current->value;
}

void memtable_iterator_destroy(MemTableIterator* it) {
    free(it);
}
