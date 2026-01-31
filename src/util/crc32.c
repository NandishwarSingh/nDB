/**
 * Ndb-C CRC32 Implementation
 * Uses lookup table for efficient checksum computation
 */

#include "util.h"
#include <string.h>

// CRC32 lookup table
static uint32_t crc32_table[256];
static bool crc32_initialized = false;

// Initialize CRC32 lookup table using polynomial 0xEDB88320
void crc32_init(void) {
    if (crc32_initialized) return;
    
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320;
            } else {
                crc >>= 1;
            }
        }
        crc32_table[i] = crc;
    }
    crc32_initialized = true;
}

uint32_t crc32_update(uint32_t crc, const void* data, size_t len) {
    const uint8_t* buf = (const uint8_t*)data;
    crc = ~crc;
    
    while (len--) {
        crc = crc32_table[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
    }
    
    return ~crc;
}

uint32_t crc32_finalize(uint32_t crc) {
    return crc;
}

uint32_t crc32_compute(const void* data, size_t len) {
    if (!crc32_initialized) {
        crc32_init();
    }
    return crc32_update(0xFFFFFFFF, data, len);
}

// MurmurHash3 implementation for bloom filter
uint32_t murmurhash3_32(const void* key, size_t len, uint32_t seed) {
    const uint8_t* data = (const uint8_t*)key;
    const int nblocks = (int)(len / 4);
    
    uint32_t h1 = seed;
    
    const uint32_t c1 = 0xcc9e2d51;
    const uint32_t c2 = 0x1b873593;
    
    // Body
    const uint32_t* blocks = (const uint32_t*)(data + nblocks * 4);
    
    for (int i = -nblocks; i; i++) {
        uint32_t k1 = blocks[i];
        
        k1 *= c1;
        k1 = (k1 << 15) | (k1 >> 17);
        k1 *= c2;
        
        h1 ^= k1;
        h1 = (h1 << 13) | (h1 >> 19);
        h1 = h1 * 5 + 0xe6546b64;
    }
    
    // Tail
    const uint8_t* tail = (const uint8_t*)(data + nblocks * 4);
    uint32_t k1 = 0;
    
    switch (len & 3) {
        case 3: k1 ^= tail[2] << 16; // fallthrough
        case 2: k1 ^= tail[1] << 8;  // fallthrough
        case 1: k1 ^= tail[0];
                k1 *= c1;
                k1 = (k1 << 15) | (k1 >> 17);
                k1 *= c2;
                h1 ^= k1;
    }
    
    // Finalization
    h1 ^= (uint32_t)len;
    
    // fmix32
    h1 ^= h1 >> 16;
    h1 *= 0x85ebca6b;
    h1 ^= h1 >> 13;
    h1 *= 0xc2b2ae35;
    h1 ^= h1 >> 16;
    
    return h1;
}

uint64_t murmurhash3_64(const void* key, size_t len, uint64_t seed) {
    // Simplified 64-bit hash using two 32-bit hashes
    uint32_t h1 = murmurhash3_32(key, len, (uint32_t)seed);
    uint32_t h2 = murmurhash3_32(key, len, (uint32_t)(seed >> 32) ^ h1);
    return ((uint64_t)h2 << 32) | h1;
}
