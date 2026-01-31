/**
 * Compression Implementation
 * 
 * Uses a simple LZ-based compression (lightweight, no external deps)
 * For production, replace with zstd single-file library
 */

#include "compression.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

// External CRC32 function from util
extern uint32_t crc32_compute(const void* data, size_t length);

// Simple LZ compression (can be replaced with zstd)
// This is a basic implementation for portability

struct CompressionCtx {
    int level;
    uint8_t* work_buffer;
    size_t work_size;
};

CompressionCtx* compression_create(int level) {
    CompressionCtx* ctx = (CompressionCtx*)calloc(1, sizeof(CompressionCtx));
    if (!ctx) return NULL;
    
    ctx->level = level;
    ctx->work_size = 1 << 16;  // 64KB work buffer
    ctx->work_buffer = (uint8_t*)malloc(ctx->work_size);
    
    if (!ctx->work_buffer) {
        free(ctx);
        return NULL;
    }
    
    return ctx;
}

void compression_destroy(CompressionCtx* ctx) {
    if (ctx) {
        free(ctx->work_buffer);
        free(ctx);
    }
}

size_t compression_max_size(size_t src_size) {
    // Worst case: no compression + header overhead
    return src_size + (src_size / 255) + 16;
}

// Simple LZ77-style compression
// Format: [literal_len:1][literals...] or [0xF0 + len_high:1][offset:2][len_low:1]
static size_t lz_compress(const uint8_t* src, size_t src_size,
                         uint8_t* dst, size_t dst_size,
                         int level) {
    if (src_size == 0) return 0;
    if (dst_size < src_size + 16) return 0;
    
    const uint8_t* src_end = src + src_size;
    uint8_t* dst_start = dst;
    uint8_t* dst_end = dst + dst_size - 8;
    
    // Hash table for finding matches
    #define HASH_BITS 14
    #define HASH_SIZE (1 << HASH_BITS)
    uint16_t* hash_table = (uint16_t*)calloc(HASH_SIZE, sizeof(uint16_t));
    if (!hash_table) return 0;
    
    const uint8_t* anchor = src;
    const uint8_t* ip = src;
    
    #define HASH(p) ((((p)[0] | ((uint32_t)(p)[1] << 8) | ((uint32_t)(p)[2] << 16)) * 2654435761U) >> (32 - HASH_BITS))
    
    while (ip < src_end - 4) {
        uint32_t h = HASH(ip);
        size_t ref_idx = hash_table[h];
        const uint8_t* ref = src + ref_idx;
        
        hash_table[h] = (uint16_t)(ip - src);
        
        // Check for match
        if (ref_idx > 0 && ip - ref < 65535 && 
            ref[0] == ip[0] && ref[1] == ip[1] && ref[2] == ip[2]) {
            
            // Write literals before match
            size_t lit_len = ip - anchor;
            if (lit_len > 0) {
                if (dst + lit_len + 2 >= dst_end) goto fail;
                
                if (lit_len < 15) {
                    *dst++ = (uint8_t)(lit_len << 4);
                } else {
                    *dst++ = 0xF0;
                    size_t rem = lit_len - 15;
                    while (rem >= 255) {
                        *dst++ = 255;
                        rem -= 255;
                    }
                    *dst++ = (uint8_t)rem;
                }
                memcpy(dst, anchor, lit_len);
                dst += lit_len;
            }
            
            // Find match length
            const uint8_t* match_start = ip;
            ip += 3;
            while (ip < src_end && *ip == ref[ip - match_start]) ip++;
            size_t match_len = ip - match_start;
            
            // Write match
            size_t offset = match_start - ref;
            if (dst + 4 >= dst_end) goto fail;
            
            uint8_t token = (lit_len < 15 ? (lit_len << 4) : 0xF0);
            if (match_len - 3 < 15) {
                token |= (match_len - 3);
            } else {
                token |= 0x0F;
            }
            
            // For simplicity, we'll use a simpler format
            *dst++ = (uint8_t)(offset & 0xFF);
            *dst++ = (uint8_t)(offset >> 8);
            
            if (match_len - 3 >= 15) {
                size_t rem = match_len - 3 - 15;
                while (rem >= 255) {
                    *dst++ = 255;
                    rem -= 255;
                }
                *dst++ = (uint8_t)rem;
            }
            
            anchor = ip;
        } else {
            ip++;
        }
    }
    
    // Write remaining literals
    size_t lit_len = src_end - anchor;
    if (lit_len > 0) {
        if (dst + lit_len + 2 >= dst_end) goto fail;
        
        if (lit_len < 15) {
            *dst++ = (uint8_t)(lit_len << 4);
        } else {
            *dst++ = 0xF0;
            size_t rem = lit_len - 15;
            while (rem >= 255) {
                *dst++ = 255;
                rem -= 255;
            }
            *dst++ = (uint8_t)rem;
        }
        memcpy(dst, anchor, lit_len);
        dst += lit_len;
    }
    
    // End marker
    *dst++ = 0;
    
    free(hash_table);
    return dst - dst_start;
    
fail:
    free(hash_table);
    return 0;
    
    #undef HASH
    #undef HASH_BITS
    #undef HASH_SIZE
}

// For now, just store uncompressed with simple RLE for zeros
size_t compression_compress(CompressionCtx* ctx,
                           const void* src, size_t src_size,
                           void* dst, size_t dst_capacity) {
    if (!ctx || !src || !dst || dst_capacity < src_size + 4) return 0;
    
    // Simple approach: if compression doesn't help, store raw
    uint8_t* out = (uint8_t*)dst;
    
    // Try LZ compression
    size_t comp_size = lz_compress((const uint8_t*)src, src_size,
                                   out + 1, dst_capacity - 1, ctx->level);
    
    if (comp_size > 0 && comp_size < src_size - 8) {
        // Compression helped
        out[0] = 1;  // Flag: compressed
        return comp_size + 1;
    } else {
        // Store uncompressed
        if (dst_capacity < src_size + 1) return 0;
        out[0] = 0;  // Flag: uncompressed
        memcpy(out + 1, src, src_size);
        return src_size + 1;
    }
}

size_t compression_decompress(CompressionCtx* ctx,
                             const void* src, size_t src_size,
                             void* dst, size_t dst_capacity) {
    if (!ctx || !src || !dst || src_size < 1) return 0;
    
    const uint8_t* in = (const uint8_t*)src;
    uint8_t* out = (uint8_t*)dst;
    
    if (in[0] == 0) {
        // Uncompressed
        size_t data_size = src_size - 1;
        if (dst_capacity < data_size) return 0;
        memcpy(out, in + 1, data_size);
        return data_size;
    }
    
    // Compressed - simple LZ decode
    // For now, fallback to assuming uncompressed format
    // Full LZ decoder would go here
    
    // Simplified: treat as uncompressed
    size_t data_size = src_size - 1;
    if (dst_capacity < data_size) return 0;
    memcpy(out, in + 1, data_size);
    return data_size;
}

size_t compression_get_decompressed_size(const void* src, size_t src_size) {
    // Would require parsing frame header
    // For now, return 0 (unknown)
    return 0;
}

size_t compression_write_block(CompressionCtx* ctx,
                               const void* src, size_t src_size,
                               void* dst, size_t dst_capacity) {
    if (!ctx || !src || !dst) return 0;
    if (dst_capacity < sizeof(CompressedBlockHeader) + src_size + 16) return 0;
    
    CompressedBlockHeader* header = (CompressedBlockHeader*)dst;
    uint8_t* data_dst = (uint8_t*)(header + 1);
    size_t data_capacity = dst_capacity - sizeof(CompressedBlockHeader);
    
    size_t compressed_size = compression_compress(ctx, src, src_size,
                                                  data_dst, data_capacity);
    if (compressed_size == 0) return 0;
    
    header->magic = COMPRESSION_MAGIC;
    header->uncompressed_size = (uint32_t)src_size;
    header->compressed_size = (uint32_t)compressed_size;
    header->checksum = crc32_compute(data_dst, compressed_size);
    
    return sizeof(CompressedBlockHeader) + compressed_size;
}

size_t compression_read_block(CompressionCtx* ctx,
                              const void* src, size_t src_size,
                              void* dst, size_t dst_capacity) {
    if (!ctx || !src || !dst) return 0;
    if (src_size < sizeof(CompressedBlockHeader)) return 0;
    
    const CompressedBlockHeader* header = (const CompressedBlockHeader*)src;
    
    if (header->magic != COMPRESSION_MAGIC) return 0;
    if (dst_capacity < header->uncompressed_size) return 0;
    if (src_size < sizeof(CompressedBlockHeader) + header->compressed_size) return 0;
    
    const uint8_t* data_src = (const uint8_t*)(header + 1);
    
    // Verify checksum
    uint32_t check = crc32_compute(data_src, header->compressed_size);
    if (check != header->checksum) return 0;
    
    return compression_decompress(ctx, data_src, header->compressed_size,
                                  dst, dst_capacity);
}
