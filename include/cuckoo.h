/**
 * Cuckoo Filter - Space-efficient probabilistic data structure
 * Supports: Insert, Lookup, Delete
 * Better than Bloom filter: 30% less memory, supports deletion
 */

#ifndef NDB_CUCKOO_H
#define NDB_CUCKOO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Cuckoo Filter configuration
#define CUCKOO_BUCKET_SIZE 4      // Slots per bucket
#define CUCKOO_MAX_KICKS 500      // Max relocations before failure
#define CUCKOO_FP_BITS 16         // Fingerprint bits (16 = 2 bytes)

typedef struct CuckooFilter {
    uint16_t* buckets;            // Array of fingerprints
    size_t num_buckets;           // Number of buckets (power of 2)
    size_t count;                 // Number of items inserted
    uint32_t seed;                // Hash seed
} CuckooFilter;

// Create a new Cuckoo filter with given capacity
// Actual capacity will be rounded up to power of 2
CuckooFilter* cuckoo_create(size_t capacity);

// Destroy and free the filter
void cuckoo_destroy(CuckooFilter* cf);

// Insert a key into the filter
// Returns false if filter is full (too many kicks)
bool cuckoo_insert(CuckooFilter* cf, const void* key, size_t key_len);

// Check if key might be in the filter
// Returns true if possibly present, false if definitely not present
bool cuckoo_lookup(const CuckooFilter* cf, const void* key, size_t key_len);

// Delete a key from the filter
// Returns true if found and deleted, false if not found
bool cuckoo_delete(CuckooFilter* cf, const void* key, size_t key_len);

// Get number of items in the filter
size_t cuckoo_count(const CuckooFilter* cf);

// Get memory usage in bytes
size_t cuckoo_size_bytes(const CuckooFilter* cf);

// Get load factor (0.0 to 1.0)
double cuckoo_load_factor(const CuckooFilter* cf);

// Serialization
size_t cuckoo_serialized_size(const CuckooFilter* cf);
size_t cuckoo_serialize(const CuckooFilter* cf, uint8_t* buf, size_t buf_size);
CuckooFilter* cuckoo_deserialize(const uint8_t* buf, size_t buf_size);

#endif // NDB_CUCKOO_H
