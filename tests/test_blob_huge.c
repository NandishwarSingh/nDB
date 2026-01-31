/**
 * 1.5GB Blob Streaming Stress Test
 * Tests massive file storage and streaming with BlobStore
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#endif

#include "blob.h"
#include "storage.h"
#include "util.h"
#include "metrics.h"

#define TEST_DATA_DIR "blob_stress_test"
#define BLOB_SIZE (1536ULL * 1024 * 1024)  // 1.5GB = 1536 MB

// Generate deterministic chunk data
static void fill_chunk(uint8_t* data, size_t len, uint32_t chunk_idx) {
    uint32_t seed = chunk_idx * 12345;
    for (size_t i = 0; i < len; i++) {
        seed = seed * 1103515245 + 12345;
        data[i] = (uint8_t)((seed >> 16) & 0xFF);
    }
}

// Verify chunk data
static int verify_chunk(const uint8_t* data, size_t len, uint32_t chunk_idx) {
    uint32_t seed = chunk_idx * 12345;
    for (size_t i = 0; i < len; i++) {
        seed = seed * 1103515245 + 12345;
        uint8_t expected = (uint8_t)((seed >> 16) & 0xFF);
        if (data[i] != expected) return 0;
    }
    return 1;
}

// Streaming callback for verification
typedef struct {
    uint32_t chunks_received;
    uint64_t bytes_received;
    int all_valid;
} StreamVerifyCtx;

static int verify_stream_callback(void* ctx, uint32_t chunk_idx, 
                                   const void* data, size_t len) {
    StreamVerifyCtx* v = (StreamVerifyCtx*)ctx;
    v->chunks_received++;
    v->bytes_received += len;
    
    if (!verify_chunk((const uint8_t*)data, len, chunk_idx)) {
        v->all_valid = 0;
        printf("    Chunk %u CORRUPTED!\n", chunk_idx);
        return -1;
    }
    
    // Progress indicator every 100 chunks (100MB)
    if (chunk_idx % 100 == 0) {
        printf("    Verified chunk %u (%.1f GB)\n", 
               chunk_idx, v->bytes_received / 1024.0 / 1024.0 / 1024.0);
        fflush(stdout);
    }
    
    return 0;
}

int main(int argc, char* argv[]) {
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);
    
    printf("\n");
    printf("=============================================================\n");
    printf("       1.5 GB Blob Streaming Stress Test                     \n");
    printf("       BlobStore Direct-to-Disk Performance                  \n");
    printf("=============================================================\n\n");
    
    uint64_t total_size = BLOB_SIZE;
    uint32_t total_chunks = blob_calc_chunk_count(total_size);
    
    printf("Configuration:\n");
    printf("  - Total size: %.2f GB (%llu bytes)\n", 
           total_size / 1024.0 / 1024.0 / 1024.0, 
           (unsigned long long)total_size);
    printf("  - Chunk size: 1 MB\n");
    printf("  - Total chunks: %u\n\n", total_chunks);
    fflush(stdout);
    
    // Create test directory
    if (ensure_directory(TEST_DATA_DIR) != 0) {
        printf("ERROR: Failed to create test directory\n");
        return 1;
    }
    
    // Initialize LSM (4MB memtable - blobs bypass it)
    LSMOptions opts = {
        .data_dir = TEST_DATA_DIR,
        .memtable_size = 4 * 1024 * 1024,
        .max_sstables = 10,
        .durability_mode = SYNC_BATCHED,
        .background_compaction = 0
    };
    
    LSMEngine* lsm = lsm_create_with_options(&opts);
    if (!lsm) {
        printf("ERROR: Failed to create LSM engine\n");
        return 1;
    }
    
    BlobStore* store = blob_store_create(TEST_DATA_DIR, lsm);
    if (!store) {
        printf("ERROR: Failed to create BlobStore\n");
        lsm_destroy(lsm);
        return 1;
    }
    
    printf("Initialized BlobStore: %s/blob_data/\n\n", TEST_DATA_DIR);
    
    // ========== WRITE TEST ==========
    printf("[WRITE] Storing 1.5GB blob...\n");
    fflush(stdout);
    
    const char* blob_id = "huge_1.5gb_test";
    uint8_t* chunk_buffer = (uint8_t*)malloc(BLOB_CHUNK_SIZE);
    if (!chunk_buffer) {
        printf("ERROR: Failed to allocate chunk buffer\n");
        blob_store_destroy(store);
        lsm_destroy(lsm);
        return 1;
    }
    
    uint64_t write_start = get_time_us();
    size_t bytes_written = 0;
    
    for (uint32_t i = 0; i < total_chunks; i++) {
        size_t chunk_len = (i == total_chunks - 1) 
            ? (total_size - bytes_written)
            : BLOB_CHUNK_SIZE;
        
        // Generate deterministic data
        fill_chunk(chunk_buffer, chunk_len, i);
        
        int rc = blob_store_put_chunk(store, blob_id, "application/octet-stream",
                                      total_size, i, chunk_buffer, chunk_len);
        if (rc != 0) {
            printf("ERROR: Failed to store chunk %u\n", i);
            free(chunk_buffer);
            blob_store_destroy(store);
            lsm_destroy(lsm);
            return 1;
        }
        
        bytes_written += chunk_len;
        
        // Progress every 100 chunks (100MB)
        if (i % 100 == 0) {
            printf("    Wrote chunk %u (%.1f GB written)\n", 
                   i, bytes_written / 1024.0 / 1024.0 / 1024.0);
            fflush(stdout);
        }
    }
    
    uint64_t write_time = get_time_us() - write_start;
    double write_secs = write_time / 1000000.0;
    double write_speed = (total_size / 1024.0 / 1024.0) / write_secs;
    
    printf("\n[WRITE COMPLETE]\n");
    printf("    Time: %.2f seconds\n", write_secs);
    printf("    Speed: %.2f MB/s\n\n", write_speed);
    fflush(stdout);
    
    // ========== METADATA CHECK ==========
    BlobMetadata meta;
    if (blob_store_get_info(store, blob_id, &meta) != 0) {
        printf("ERROR: Failed to get metadata\n");
        free(chunk_buffer);
        blob_store_destroy(store);
        lsm_destroy(lsm);
        return 1;
    }
    
    printf("[METADATA]\n");
    printf("    Total size: %llu bytes\n", (unsigned long long)meta.total_size);
    printf("    Chunk count: %u\n", meta.chunk_count);
    printf("    Content type: %s\n\n", meta.content_type);
    
    if (meta.total_size != total_size || meta.chunk_count != total_chunks) {
        printf("ERROR: Metadata mismatch!\n");
        free(chunk_buffer);
        blob_store_destroy(store);
        lsm_destroy(lsm);
        return 1;
    }
    
    // ========== STREAM/VERIFY TEST ==========
    printf("[STREAM] Streaming and verifying 1.5GB blob...\n");
    fflush(stdout);
    
    StreamVerifyCtx ctx = { .chunks_received = 0, .bytes_received = 0, .all_valid = 1 };
    
    uint64_t stream_start = get_time_us();
    int rc = blob_store_stream(store, blob_id, verify_stream_callback, &ctx);
    uint64_t stream_time = get_time_us() - stream_start;
    
    double stream_secs = stream_time / 1000000.0;
    double stream_speed = (total_size / 1024.0 / 1024.0) / stream_secs;
    
    printf("\n[STREAM COMPLETE]\n");
    printf("    Chunks received: %u\n", ctx.chunks_received);
    printf("    Bytes received: %llu\n", (unsigned long long)ctx.bytes_received);
    printf("    Integrity: %s\n", ctx.all_valid ? "VERIFIED" : "CORRUPTED");
    printf("    Time: %.2f seconds\n", stream_secs);
    printf("    Speed: %.2f MB/s\n\n", stream_speed);
    fflush(stdout);
    
    // ========== CLEANUP ==========
    printf("[CLEANUP] Deleting blob...\n");
    uint64_t delete_start = get_time_us();
    blob_store_delete(store, blob_id);
    uint64_t delete_time = get_time_us() - delete_start;
    printf("    Delete time: %.2f seconds\n\n", delete_time / 1000000.0);
    
    // ========== SUMMARY ==========
    printf("=============================================================\n");
    printf("                     RESULTS                                 \n");
    printf("=============================================================\n");
    printf("  Blob Size:    1.5 GB (%u chunks)\n", total_chunks);
    printf("  Write Speed:  %.2f MB/s (%.2f sec)\n", write_speed, write_secs);
    printf("  Stream Speed: %.2f MB/s (%.2f sec)\n", stream_speed, stream_secs);
    printf("  Integrity:    %s\n", ctx.all_valid && rc == 0 ? "PASSED" : "FAILED");
    printf("=============================================================\n\n");
    
    free(chunk_buffer);
    blob_store_destroy(store);
    lsm_destroy(lsm);
    
    return (ctx.all_valid && rc == 0) ? 0 : 1;
}
