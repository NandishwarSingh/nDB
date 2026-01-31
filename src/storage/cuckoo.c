/**
 * Cuckoo Filter Implementation
 * 
 * Algorithm:
 * - Uses 2 hash functions to compute 2 candidate buckets
 * - Each bucket has 4 slots for fingerprints
 * - Insert: Try both buckets, if full, kick existing and relocate
 * - Lookup: Check both buckets for fingerprint
 * - Delete: Remove fingerprint from bucket (not possible with Bloom)
 */

#include "cuckoo.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

// MurmurHash3 finalizer for fingerprinting
static uint32_t murmur_fmix32(uint32_t h) {
    h ^= h >> 16;
    h *= 0x85ebca6b;
    h ^= h >> 13;
    h *= 0xc2b2ae35;
    h ^= h >> 16;
    return h;
}

// Fast hash function
static uint32_t hash32(const void* key, size_t len, uint32_t seed) {
    const uint8_t* data = (const uint8_t*)key;
    uint32_t h = seed;
    
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 0x01000193; // FNV prime
    }
    
    return murmur_fmix32(h);
}

// Get fingerprint from key (non-zero)
static uint16_t fingerprint(const void* key, size_t len, uint32_t seed) {
    uint32_t h = hash32(key, len, seed + 0x12345678);
    uint16_t fp = (uint16_t)(h & 0xFFFF);
    // Ensure non-zero (0 means empty slot)
    return fp ? fp : 1;
}

// Get bucket index from key
static size_t get_index1(const void* key, size_t len, uint32_t seed, size_t num_buckets) {
    uint32_t h = hash32(key, len, seed);
    return h & (num_buckets - 1);
}

// Get alternative bucket index using fingerprint
static size_t get_index2(size_t i1, uint16_t fp, size_t num_buckets) {
    // XOR with hash of fingerprint gives alternative bucket
    uint32_t fp_hash = murmur_fmix32(fp);
    return (i1 ^ fp_hash) & (num_buckets - 1);
}

// Get bucket pointer
static uint16_t* get_bucket(CuckooFilter* cf, size_t index) {
    return cf->buckets + (index * CUCKOO_BUCKET_SIZE);
}

// Check if bucket has empty slot
static int find_empty_slot(const uint16_t* bucket) {
    for (int i = 0; i < CUCKOO_BUCKET_SIZE; i++) {
        if (bucket[i] == 0) return i;
    }
    return -1;
}

// Check if fingerprint exists in bucket
static int find_fingerprint(const uint16_t* bucket, uint16_t fp) {
    for (int i = 0; i < CUCKOO_BUCKET_SIZE; i++) {
        if (bucket[i] == fp) return i;
    }
    return -1;
}

// Round up to power of 2
static size_t next_power_of_2(size_t n) {
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    n |= n >> 32;
    return n + 1;
}

CuckooFilter* cuckoo_create(size_t capacity) {
    CuckooFilter* cf = (CuckooFilter*)calloc(1, sizeof(CuckooFilter));
    if (!cf) return NULL;
    
    // Calculate number of buckets needed
    // Each bucket holds CUCKOO_BUCKET_SIZE items
    // Load factor should be ~95% for good performance
    size_t num_buckets = (capacity + CUCKOO_BUCKET_SIZE - 1) / CUCKOO_BUCKET_SIZE;
    num_buckets = next_power_of_2(num_buckets);
    if (num_buckets < 4) num_buckets = 4;
    
    cf->num_buckets = num_buckets;
    cf->count = 0;
    cf->seed = (uint32_t)time(NULL) ^ 0xDEADBEEF;
    
    // Allocate bucket array
    size_t array_size = num_buckets * CUCKOO_BUCKET_SIZE * sizeof(uint16_t);
    cf->buckets = (uint16_t*)calloc(1, array_size);
    if (!cf->buckets) {
        free(cf);
        return NULL;
    }
    
    return cf;
}

void cuckoo_destroy(CuckooFilter* cf) {
    if (cf) {
        free(cf->buckets);
        free(cf);
    }
}

bool cuckoo_insert(CuckooFilter* cf, const void* key, size_t key_len) {
    if (!cf || !key) return false;
    
    uint16_t fp = fingerprint(key, key_len, cf->seed);
    size_t i1 = get_index1(key, key_len, cf->seed, cf->num_buckets);
    size_t i2 = get_index2(i1, fp, cf->num_buckets);
    
    // Try bucket 1
    uint16_t* b1 = get_bucket(cf, i1);
    int slot = find_empty_slot(b1);
    if (slot >= 0) {
        b1[slot] = fp;
        cf->count++;
        return true;
    }
    
    // Try bucket 2
    uint16_t* b2 = get_bucket(cf, i2);
    slot = find_empty_slot(b2);
    if (slot >= 0) {
        b2[slot] = fp;
        cf->count++;
        return true;
    }
    
    // Both full - need to kick and relocate
    size_t i = (rand() & 1) ? i1 : i2;
    
    for (int kick = 0; kick < CUCKOO_MAX_KICKS; kick++) {
        // Pick random slot to evict
        int slot_idx = rand() % CUCKOO_BUCKET_SIZE;
        uint16_t* bucket = get_bucket(cf, i);
        
        // Swap fingerprints
        uint16_t evicted = bucket[slot_idx];
        bucket[slot_idx] = fp;
        fp = evicted;
        
        // Find alternative bucket for evicted fingerprint
        i = get_index2(i, fp, cf->num_buckets);
        bucket = get_bucket(cf, i);
        
        slot = find_empty_slot(bucket);
        if (slot >= 0) {
            bucket[slot] = fp;
            cf->count++;
            return true;
        }
    }
    
    // Too many kicks - filter is full
    return false;
}

bool cuckoo_lookup(const CuckooFilter* cf, const void* key, size_t key_len) {
    if (!cf || !key) return false;
    
    uint16_t fp = fingerprint(key, key_len, cf->seed);
    size_t i1 = get_index1(key, key_len, cf->seed, cf->num_buckets);
    size_t i2 = get_index2(i1, fp, cf->num_buckets);
    
    const uint16_t* b1 = get_bucket((CuckooFilter*)cf, i1);
    if (find_fingerprint(b1, fp) >= 0) return true;
    
    const uint16_t* b2 = get_bucket((CuckooFilter*)cf, i2);
    if (find_fingerprint(b2, fp) >= 0) return true;
    
    return false;
}

bool cuckoo_delete(CuckooFilter* cf, const void* key, size_t key_len) {
    if (!cf || !key) return false;
    
    uint16_t fp = fingerprint(key, key_len, cf->seed);
    size_t i1 = get_index1(key, key_len, cf->seed, cf->num_buckets);
    size_t i2 = get_index2(i1, fp, cf->num_buckets);
    
    uint16_t* b1 = get_bucket(cf, i1);
    int slot = find_fingerprint(b1, fp);
    if (slot >= 0) {
        b1[slot] = 0;
        cf->count--;
        return true;
    }
    
    uint16_t* b2 = get_bucket(cf, i2);
    slot = find_fingerprint(b2, fp);
    if (slot >= 0) {
        b2[slot] = 0;
        cf->count--;
        return true;
    }
    
    return false;
}

size_t cuckoo_count(const CuckooFilter* cf) {
    return cf ? cf->count : 0;
}

size_t cuckoo_size_bytes(const CuckooFilter* cf) {
    if (!cf) return 0;
    return sizeof(CuckooFilter) + 
           cf->num_buckets * CUCKOO_BUCKET_SIZE * sizeof(uint16_t);
}

double cuckoo_load_factor(const CuckooFilter* cf) {
    if (!cf) return 0.0;
    size_t capacity = cf->num_buckets * CUCKOO_BUCKET_SIZE;
    return (double)cf->count / capacity;
}

size_t cuckoo_serialized_size(const CuckooFilter* cf) {
    if (!cf) return 0;
    // Header: magic(4) + seed(4) + num_buckets(8) + count(8) = 24
    // Data: num_buckets * BUCKET_SIZE * 2 bytes
    return 24 + cf->num_buckets * CUCKOO_BUCKET_SIZE * sizeof(uint16_t);
}

size_t cuckoo_serialize(const CuckooFilter* cf, uint8_t* buf, size_t buf_size) {
    if (!cf || !buf) return 0;
    
    size_t needed = cuckoo_serialized_size(cf);
    if (buf_size < needed) return 0;
    
    uint8_t* p = buf;
    
    // Magic: "CUCK"
    *p++ = 'C'; *p++ = 'U'; *p++ = 'C'; *p++ = 'K';
    
    // Seed
    memcpy(p, &cf->seed, 4); p += 4;
    
    // Num buckets
    memcpy(p, &cf->num_buckets, 8); p += 8;
    
    // Count
    memcpy(p, &cf->count, 8); p += 8;
    
    // Bucket data
    size_t data_size = cf->num_buckets * CUCKOO_BUCKET_SIZE * sizeof(uint16_t);
    memcpy(p, cf->buckets, data_size);
    
    return needed;
}

CuckooFilter* cuckoo_deserialize(const uint8_t* buf, size_t buf_size) {
    if (!buf || buf_size < 24) return NULL;
    
    const uint8_t* p = buf;
    
    // Check magic
    if (p[0] != 'C' || p[1] != 'U' || p[2] != 'C' || p[3] != 'K') {
        return NULL;
    }
    p += 4;
    
    CuckooFilter* cf = (CuckooFilter*)calloc(1, sizeof(CuckooFilter));
    if (!cf) return NULL;
    
    memcpy(&cf->seed, p, 4); p += 4;
    memcpy(&cf->num_buckets, p, 8); p += 8;
    memcpy(&cf->count, p, 8); p += 8;
    
    size_t data_size = cf->num_buckets * CUCKOO_BUCKET_SIZE * sizeof(uint16_t);
    if (buf_size < 24 + data_size) {
        free(cf);
        return NULL;
    }
    
    cf->buckets = (uint16_t*)malloc(data_size);
    if (!cf->buckets) {
        free(cf);
        return NULL;
    }
    
    memcpy(cf->buckets, p, data_size);
    return cf;
}
