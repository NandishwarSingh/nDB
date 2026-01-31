/**
 * Ndb-C Bloom Filter Implementation
 * Probabilistic data structure for fast negative lookups
 */

#include "storage.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

// Optimal parameters calculation
static void calculate_parameters(size_t n, double fp_rate, size_t* m, int* k) {
    // m = -n*ln(p) / (ln(2)^2)
    double ln2 = 0.693147180559945;
    double ln2_sq = ln2 * ln2;
    
    *m = (size_t)ceil(-((double)n * log(fp_rate)) / ln2_sq);
    
    // Round up to byte boundary
    *m = (*m + 7) & ~7;
    
    // k = m/n * ln(2)
    *k = (int)round(((double)*m / (double)n) * ln2);
    if (*k < 1) *k = 1;
    if (*k > 16) *k = 16;
}

BloomFilter* bloom_create(size_t expected_items, double fp_rate) {
    if (expected_items == 0 || fp_rate <= 0 || fp_rate >= 1) {
        return NULL;
    }
    
    BloomFilter* bf = (BloomFilter*)malloc(sizeof(BloomFilter));
    if (!bf) return NULL;
    
    size_t bits;
    int hash_count;
    calculate_parameters(expected_items, fp_rate, &bits, &hash_count);
    
    bf->size = bits / 8;
    bf->hash_count = hash_count;
    
    bf->bits = (uint8_t*)calloc(bf->size, 1);
    if (!bf->bits) {
        free(bf);
        return NULL;
    }
    
    return bf;
}

void bloom_destroy(BloomFilter* bf) {
    if (bf) {
        free(bf->bits);
        free(bf);
    }
}

// Generate k hash values using double hashing
static void get_hash_values(const char* key, size_t len, int count, 
                           size_t bit_count, size_t* hashes) {
    uint32_t h1 = murmurhash3_32(key, len, 0);
    uint32_t h2 = murmurhash3_32(key, len, h1);
    
    for (int i = 0; i < count; i++) {
        hashes[i] = (h1 + i * h2) % bit_count;
    }
}

void bloom_add(BloomFilter* bf, const char* key, size_t len) {
    if (!bf || !key) return;
    
    size_t bit_count = bf->size * 8;
    size_t hashes[16];
    
    get_hash_values(key, len, bf->hash_count, bit_count, hashes);
    
    for (int i = 0; i < bf->hash_count; i++) {
        size_t byte_idx = hashes[i] / 8;
        size_t bit_idx = hashes[i] % 8;
        bf->bits[byte_idx] |= (1 << bit_idx);
    }
}

bool bloom_may_contain(BloomFilter* bf, const char* key, size_t len) {
    if (!bf || !key) return false;
    
    size_t bit_count = bf->size * 8;
    size_t hashes[16];
    
    get_hash_values(key, len, bf->hash_count, bit_count, hashes);
    
    for (int i = 0; i < bf->hash_count; i++) {
        size_t byte_idx = hashes[i] / 8;
        size_t bit_idx = hashes[i] % 8;
        if (!(bf->bits[byte_idx] & (1 << bit_idx))) {
            return false; // Definitely not present
        }
    }
    
    return true; // Possibly present
}

size_t bloom_serialize_size(BloomFilter* bf) {
    if (!bf) return 0;
    // Format: [size (8B)] [hash_count (4B)] [bits...]
    return 8 + 4 + bf->size;
}

void bloom_serialize(BloomFilter* bf, void* buffer) {
    if (!bf || !buffer) return;
    
    uint8_t* ptr = (uint8_t*)buffer;
    
    // Size (big-endian 64-bit)
    uint64_t size = bf->size;
    ptr[0] = (size >> 56) & 0xFF;
    ptr[1] = (size >> 48) & 0xFF;
    ptr[2] = (size >> 40) & 0xFF;
    ptr[3] = (size >> 32) & 0xFF;
    ptr[4] = (size >> 24) & 0xFF;
    ptr[5] = (size >> 16) & 0xFF;
    ptr[6] = (size >> 8) & 0xFF;
    ptr[7] = size & 0xFF;
    ptr += 8;
    
    // Hash count (big-endian 32-bit)
    uint32_t hash_count = bf->hash_count;
    ptr[0] = (hash_count >> 24) & 0xFF;
    ptr[1] = (hash_count >> 16) & 0xFF;
    ptr[2] = (hash_count >> 8) & 0xFF;
    ptr[3] = hash_count & 0xFF;
    ptr += 4;
    
    // Bits
    memcpy(ptr, bf->bits, bf->size);
}

BloomFilter* bloom_deserialize(const void* buffer, size_t buf_size) {
    if (!buffer || buf_size < 12) return NULL;
    
    const uint8_t* ptr = (const uint8_t*)buffer;
    
    // Read size (big-endian 64-bit)
    uint64_t size = ((uint64_t)ptr[0] << 56) |
                    ((uint64_t)ptr[1] << 48) |
                    ((uint64_t)ptr[2] << 40) |
                    ((uint64_t)ptr[3] << 32) |
                    ((uint64_t)ptr[4] << 24) |
                    ((uint64_t)ptr[5] << 16) |
                    ((uint64_t)ptr[6] << 8) |
                    (uint64_t)ptr[7];
    ptr += 8;
    
    // Read hash count (big-endian 32-bit)
    uint32_t hash_count = ((uint32_t)ptr[0] << 24) |
                          ((uint32_t)ptr[1] << 16) |
                          ((uint32_t)ptr[2] << 8) |
                          (uint32_t)ptr[3];
    ptr += 4;
    
    // Validate
    if (12 + size > buf_size) return NULL;
    
    BloomFilter* bf = (BloomFilter*)malloc(sizeof(BloomFilter));
    if (!bf) return NULL;
    
    bf->size = (size_t)size;
    bf->hash_count = (int)hash_count;
    
    bf->bits = (uint8_t*)malloc(bf->size);
    if (!bf->bits) {
        free(bf);
        return NULL;
    }
    
    memcpy(bf->bits, ptr, bf->size);
    
    return bf;
}
