/**
 * Compression API - Wrapper for Zstandard (zstd)
 * Used for SSTable block compression
 */

#ifndef NDB_COMPRESSION_H
#define NDB_COMPRESSION_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Compression levels
#define COMPRESS_LEVEL_FAST   1    // Fastest, least compression
#define COMPRESS_LEVEL_DEFAULT 3   // Good balance
#define COMPRESS_LEVEL_BEST   9    // Best compression, slower

// Compression context (reusable for performance)
typedef struct CompressionCtx CompressionCtx;

// Create compression context
CompressionCtx* compression_create(int level);

// Destroy context
void compression_destroy(CompressionCtx* ctx);

// Get maximum compressed size for given input size
size_t compression_max_size(size_t src_size);

// Compress data
// Returns: compressed size, or 0 on error
size_t compression_compress(CompressionCtx* ctx,
                           const void* src, size_t src_size,
                           void* dst, size_t dst_capacity);

// Decompress data
// Returns: decompressed size, or 0 on error
size_t compression_decompress(CompressionCtx* ctx,
                             const void* src, size_t src_size,
                             void* dst, size_t dst_capacity);

// Get decompressed size from compressed data (if stored in frame)
// Returns: expected decompressed size, or 0 if unknown
size_t compression_get_decompressed_size(const void* src, size_t src_size);

// Compressed block header (for SSTable)
typedef struct {
    uint32_t magic;              // 0x5A535444 "ZSTD"
    uint32_t uncompressed_size;
    uint32_t compressed_size;
    uint32_t checksum;           // CRC32 of compressed data
} CompressedBlockHeader;

#define COMPRESSION_MAGIC 0x5A535444

// Write compressed block with header
// Returns total bytes written (header + data), or 0 on error
size_t compression_write_block(CompressionCtx* ctx,
                               const void* src, size_t src_size,
                               void* dst, size_t dst_capacity);

// Read and decompress block with header
// Returns decompressed size, or 0 on error
size_t compression_read_block(CompressionCtx* ctx,
                              const void* src, size_t src_size,
                              void* dst, size_t dst_capacity);

#endif // NDB_COMPRESSION_H
