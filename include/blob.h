/**
 * Ndb-C Blob Storage Header
 * Direct-to-disk chunked storage for large files with streaming support
 * 
 * Architecture:
 * - Chunks stored as files in blob_data/ directory (bypasses memtable)
 * - Metadata stored in LSM (small values)
 * - Crash-safe with temp file writes
 */

#ifndef BLOB_H
#define BLOB_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "storage.h"
#include "util.h"

// Blob configuration
#define BLOB_CHUNK_SIZE (1 * 1024 * 1024)     // 1MB per chunk
#define BLOB_MAX_ID_LEN 256
#define BLOB_MAX_CONTENT_TYPE_LEN 128
#define BLOB_DIR_NAME "blob_data"

// Blob metadata (stored as JSON in LSM under blob:{id}:meta)
typedef struct {
    char blob_id[BLOB_MAX_ID_LEN];
    char content_type[BLOB_MAX_CONTENT_TYPE_LEN];
    uint64_t total_size;
    uint32_t chunk_count;
    uint64_t created_at;      // Unix timestamp
    uint64_t modified_at;     // Unix timestamp
} BlobMetadata;

// Metadata as a JSON object. The caller destroys the buffer.
Buffer* blob_metadata_to_json(const BlobMetadata* meta);

// Blob chunk info (for streaming)
typedef struct {
    uint32_t index;
    void* data;
    size_t size;
} BlobChunk;

// Streaming callback type
typedef int (*BlobStreamCallback)(void* ctx, uint32_t chunk_index, 
                                   const void* data, size_t len);

// === BlobStore - Direct-to-Disk Storage ===

typedef struct BlobStore {
    char* blob_dir;      // Path to blob_data/ directory
    char* data_dir;      // Parent data directory
    LSMEngine* lsm;      // For metadata only (not chunk data)
} BlobStore;

/**
 * Create a new BlobStore
 * Creates blob_data/ directory if it doesn't exist
 */
BlobStore* blob_store_create(const char* data_dir, LSMEngine* lsm);

/**
 * Destroy a BlobStore (does not delete files)
 */
void blob_store_destroy(BlobStore* store);

/**
 * Recover from incomplete writes (delete .tmp files)
 */
int blob_store_recover(BlobStore* store);

// === Blob Store API (file-based) ===

/**
 * Store a chunk of a blob to disk
 * Uses two-phase write: .tmp -> .bin for crash safety
 */
int blob_store_put_chunk(BlobStore* store, const char* blob_id,
                         const char* content_type, uint64_t total_size,
                         uint32_t chunk_index, const void* chunk_data, size_t chunk_len);

/**
 * Retrieve a single chunk of a blob from disk
 * @param data_out  Output: chunk data (caller must free)
 */
int blob_store_get_chunk(BlobStore* store, const char* blob_id,
                         uint32_t chunk_index, void** data_out, size_t* len_out);

/**
 * Get blob metadata from LSM
 */
int blob_store_get_info(BlobStore* store, const char* blob_id, BlobMetadata* meta_out);

/**
 * Delete a blob and all its chunk files
 */
int blob_store_delete(BlobStore* store, const char* blob_id);

/**
 * Stream all chunks of a blob (never loads entire blob in memory)
 */
int blob_store_stream(BlobStore* store, const char* blob_id,
                      BlobStreamCallback callback, void* ctx);

// === Legacy API (uses LSM directly - for small values or backwards compat) ===

int blob_put_chunk(LSMEngine* lsm, const char* blob_id,
                   const char* content_type, uint64_t total_size,
                   uint32_t chunk_index, const void* chunk_data, size_t chunk_len);

int blob_get_chunk(LSMEngine* lsm, const char* blob_id,
                   uint32_t chunk_index, void** data_out, size_t* len_out);

int blob_get_info(LSMEngine* lsm, const char* blob_id, BlobMetadata* meta_out);

int blob_delete(LSMEngine* lsm, const char* blob_id);

int blob_stream(LSMEngine* lsm, const char* blob_id,
                BlobStreamCallback callback, void* ctx);

// === Helper functions ===

/**
 * Calculate number of chunks needed for a given size
 */
static inline uint32_t blob_calc_chunk_count(uint64_t total_size) {
    if (total_size == 0) return 1;  // Empty blob still has 1 chunk
    return (uint32_t)((total_size + BLOB_CHUNK_SIZE - 1) / BLOB_CHUNK_SIZE);
}

/**
 * Generate key for blob metadata in LSM
 */
void blob_make_key(char* buffer, size_t buf_size, 
                   const char* blob_id, int chunk_index);

/**
 * Generate file path for a chunk
 */
void blob_chunk_path(char* buffer, size_t buf_size,
                     const char* blob_dir, const char* blob_id, uint32_t chunk_index);

#endif // BLOB_H

