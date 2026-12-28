/**
 * Intensive Blob Storage Test - File-Based Storage
 * Tests direct-to-disk chunked storage with 4MB memtable
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
// The tests are asserts, so keep them in optimized builds
#undef NDEBUG
#include <assert.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

#include "blob.h"
#include "storage.h"
#include "server.h"
#include "util.h"
#include "metrics.h"

// Force unbuffered output on Windows
#ifdef _WIN32
#define FLUSH_OUTPUT() fflush(stdout)
#else
#define FLUSH_OUTPUT() 
#endif

// Test configuration
#define TEST_DATA_DIR "blob_test_data"
#define SMALL_BLOB_SIZE (100 * 1024)           // 100KB - single chunk
#define MEDIUM_BLOB_SIZE (3 * 1024 * 1024)     // 3MB - 3 chunks
#define LARGE_BLOB_SIZE (10 * 1024 * 1024)     // 10MB - 10 chunks
#define HUGE_BLOB_SIZE (50 * 1024 * 1024)      // 50MB - 50 chunks

// Test counters
static int tests_run = 0;
static int tests_passed = 0;
static int tests_failed = 0;

#define TEST_ASSERT(cond, msg) do { \
    tests_run++; \
    if (!(cond)) { \
        printf("  X FAIL: %s\n", msg); \
        tests_failed++; \
    } else { \
        printf("  * PASS: %s\n", msg); \
        tests_passed++; \
    } \
} while(0)

// Generate random binary data (simulates image/video/audio)
static void* generate_random_data(size_t size, uint32_t seed) {
    uint8_t* data = (uint8_t*)malloc(size);
    if (!data) return NULL;
    
    srand(seed);
    for (size_t i = 0; i < size; i++) {
        data[i] = (uint8_t)(rand() & 0xFF);
    }
    return data;
}

// Verify data integrity
static int verify_data(const void* original, const void* retrieved, size_t size) {
    return memcmp(original, retrieved, size) == 0;
}

// ============== BlobStore Tests (File-Based) ==============

static void test_single_chunk_file(BlobStore* store) {
    printf("\n[TEST] Single Chunk Blob - File Storage (100KB)\n");
    
    const char* blob_id = "file_single_chunk";
    const char* content_type = "application/octet-stream";
    size_t size = SMALL_BLOB_SIZE;
    
    void* data = generate_random_data(size, 12345);
    TEST_ASSERT(data != NULL, "Generated test data");
    
    int rc = blob_store_put_chunk(store, blob_id, content_type, size, 0, data, size);
    TEST_ASSERT(rc == 0, "Stored chunk to file");
    
    BlobMetadata meta;
    rc = blob_store_get_info(store, blob_id, &meta);
    TEST_ASSERT(rc == 0, "Retrieved metadata from LSM");
    TEST_ASSERT(meta.total_size == size, "Metadata size correct");
    TEST_ASSERT(meta.chunk_count == 1, "Chunk count correct");
    
    void* retrieved = NULL;
    size_t retrieved_len = 0;
    rc = blob_store_get_chunk(store, blob_id, 0, &retrieved, &retrieved_len);
    TEST_ASSERT(rc == 0, "Retrieved chunk from file");
    TEST_ASSERT(retrieved_len == size, "Size matches");
    TEST_ASSERT(verify_data(data, retrieved, size), "Data integrity verified");
    
    free(retrieved);
    free(data);
    
    rc = blob_store_delete(store, blob_id);
    TEST_ASSERT(rc == 0, "Deleted blob files");
    
    rc = blob_store_get_info(store, blob_id, &meta);
    TEST_ASSERT(rc != 0, "Blob no longer exists");
}

static void test_multi_chunk_file(BlobStore* store) {
    printf("\n[TEST] Multi-Chunk Blob - File Storage (3MB video)\n");
    
    const char* blob_id = "file_video_3mb";
    const char* content_type = "video/mp4";
    size_t size = MEDIUM_BLOB_SIZE;
    uint32_t expected_chunks = blob_calc_chunk_count(size);
    
    printf("  Size: %zu bytes, Expected chunks: %u\n", size, expected_chunks);
    
    void* data = generate_random_data(size, 54321);
    TEST_ASSERT(data != NULL, "Generated 3MB test data");
    
    // Store in chunks
    uint64_t start = get_time_us();
    size_t offset = 0;
    int all_stored = 1;
    for (uint32_t i = 0; i < expected_chunks; i++) {
        size_t chunk_size = (i == expected_chunks - 1) 
            ? (size - offset) 
            : BLOB_CHUNK_SIZE;
        
        int rc = blob_store_put_chunk(store, blob_id, content_type, size, i,
                                     (uint8_t*)data + offset, chunk_size);
        if (rc != 0) all_stored = 0;
        offset += chunk_size;
    }
    uint64_t write_time = get_time_us() - start;
    TEST_ASSERT(all_stored, "All chunks stored to files");
    printf("  Write time: %.2f ms (%.2f MB/s)\n",
           write_time / 1000.0, (size / 1024.0 / 1024.0) / (write_time / 1000000.0));
    
    // Verify metadata
    BlobMetadata meta;
    int rc = blob_store_get_info(store, blob_id, &meta);
    TEST_ASSERT(rc == 0, "Retrieved metadata");
    TEST_ASSERT(meta.chunk_count == expected_chunks, "Chunk count matches");
    
    // Read and verify all chunks
    start = get_time_us();
    uint8_t* reassembled = (uint8_t*)malloc(size);
    offset = 0;
    for (uint32_t i = 0; i < expected_chunks; i++) {
        void* chunk = NULL;
        size_t chunk_len = 0;
        blob_store_get_chunk(store, blob_id, i, &chunk, &chunk_len);
        if (chunk) {
            memcpy(reassembled + offset, chunk, chunk_len);
            offset += chunk_len;
            free(chunk);
        }
    }
    uint64_t read_time = get_time_us() - start;
    TEST_ASSERT(offset == size, "Retrieved all bytes");
    TEST_ASSERT(verify_data(data, reassembled, size), "Data integrity verified");
    printf("  Read time: %.2f ms (%.2f MB/s)\n",
           read_time / 1000.0, (size / 1024.0 / 1024.0) / (read_time / 1000000.0));
    
    free(reassembled);
    free(data);
    blob_store_delete(store, blob_id);
}

static void test_large_blob_file(BlobStore* store) {
    printf("\n[TEST] Large Blob - File Storage (10MB audio)\n");
    
    const char* blob_id = "file_audio_10mb";
    const char* content_type = "audio/wav";
    size_t size = LARGE_BLOB_SIZE;
    uint32_t expected_chunks = blob_calc_chunk_count(size);
    
    printf("  Size: %zu bytes, Expected chunks: %u\n", size, expected_chunks);
    
    void* data = generate_random_data(size, 99999);
    TEST_ASSERT(data != NULL, "Generated 10MB test data");
    
    uint64_t start = get_time_us();
    size_t offset = 0;
    for (uint32_t i = 0; i < expected_chunks; i++) {
        size_t chunk_size = (i == expected_chunks - 1) 
            ? (size - offset) 
            : BLOB_CHUNK_SIZE;
        blob_store_put_chunk(store, blob_id, content_type, size, i,
                            (uint8_t*)data + offset, chunk_size);
        offset += chunk_size;
    }
    uint64_t write_time = get_time_us() - start;
    printf("  Write: %.2f ms (%.2f MB/s)\n",
           write_time / 1000.0, (size / 1024.0 / 1024.0) / (write_time / 1000000.0));
    
    // Read back
    start = get_time_us();
    uint8_t* reassembled = (uint8_t*)malloc(size);
    offset = 0;
    for (uint32_t i = 0; i < expected_chunks; i++) {
        void* chunk = NULL;
        size_t chunk_len = 0;
        blob_store_get_chunk(store, blob_id, i, &chunk, &chunk_len);
        if (chunk) {
            memcpy(reassembled + offset, chunk, chunk_len);
            offset += chunk_len;
            free(chunk);
        }
    }
    uint64_t read_time = get_time_us() - start;
    printf("  Read: %.2f ms (%.2f MB/s)\n",
           read_time / 1000.0, (size / 1024.0 / 1024.0) / (read_time / 1000000.0));
    
    TEST_ASSERT(offset == size, "Retrieved all bytes");
    TEST_ASSERT(verify_data(data, reassembled, size), "Data integrity verified");
    
    free(reassembled);
    free(data);
    blob_store_delete(store, blob_id);
}

// Streaming callback
typedef struct {
    uint8_t* buffer;
    size_t offset;
    size_t capacity;
    int chunk_count;
} StreamContext;

static int stream_callback(void* ctx, uint32_t chunk_index, 
                           const void* data, size_t len) {
    StreamContext* sc = (StreamContext*)ctx;
    if (sc->offset + len > sc->capacity) return -1;
    memcpy(sc->buffer + sc->offset, data, len);
    sc->offset += len;
    sc->chunk_count++;
    return 0;
}

static void test_streaming_file(BlobStore* store) {
    printf("\n[TEST] Streaming API - File Storage\n");
    
    const char* blob_id = "file_stream_test";
    size_t size = MEDIUM_BLOB_SIZE;
    uint32_t expected_chunks = blob_calc_chunk_count(size);
    
    void* data = generate_random_data(size, 77777);
    TEST_ASSERT(data != NULL, "Generated streaming test data");
    
    // Store blob
    size_t offset = 0;
    for (uint32_t i = 0; i < expected_chunks; i++) {
        size_t chunk_size = (i == expected_chunks - 1) 
            ? (size - offset) 
            : BLOB_CHUNK_SIZE;
        blob_store_put_chunk(store, blob_id, "application/octet-stream", size, i,
                            (uint8_t*)data + offset, chunk_size);
        offset += chunk_size;
    }
    
    // Stream back
    StreamContext ctx = {
        .buffer = (uint8_t*)malloc(size),
        .offset = 0,
        .capacity = size,
        .chunk_count = 0
    };
    
    uint64_t start = get_time_us();
    int rc = blob_store_stream(store, blob_id, stream_callback, &ctx);
    uint64_t elapsed = get_time_us() - start;
    
    TEST_ASSERT(rc == 0, "Streaming completed");
    TEST_ASSERT(ctx.chunk_count == (int)expected_chunks, "Received all chunks");
    TEST_ASSERT(ctx.offset == size, "Received all bytes");
    TEST_ASSERT(verify_data(data, ctx.buffer, size), "Stream data integrity");
    
    printf("  Stream: %.2f ms (%.2f MB/s)\n",
           elapsed / 1000.0, (size / 1024.0 / 1024.0) / (elapsed / 1000000.0));
    
    free(ctx.buffer);
    free(data);
    blob_store_delete(store, blob_id);
}

static void test_multiple_blobs_file(BlobStore* store) {
    printf("\n[TEST] Multiple Concurrent Blobs - File Storage\n");
    
    const int NUM_BLOBS = 10;
    const size_t BLOB_SIZE = 500 * 1024;  // 500KB each
    
    void* blobs[10];
    char blob_ids[10][32];
    
    for (int i = 0; i < NUM_BLOBS; i++) {
        snprintf(blob_ids[i], sizeof(blob_ids[i]), "file_multi_%d", i);
        blobs[i] = generate_random_data(BLOB_SIZE, 1000 + i);
        blob_store_put_chunk(store, blob_ids[i], "image/jpeg", BLOB_SIZE, 0,
                            blobs[i], BLOB_SIZE);
    }
    
    // Verify all exist
    int all_exist = 1;
    for (int i = 0; i < NUM_BLOBS; i++) {
        BlobMetadata meta;
        if (blob_store_get_info(store, blob_ids[i], &meta) != 0) {
            all_exist = 0;
            break;
        }
    }
    TEST_ASSERT(all_exist, "All 10 blobs exist");
    
    // Verify data
    int all_valid = 1;
    for (int i = 0; i < NUM_BLOBS; i++) {
        void* retrieved = NULL;
        size_t len = 0;
        if (blob_store_get_chunk(store, blob_ids[i], 0, &retrieved, &len) != 0 ||
            !verify_data(blobs[i], retrieved, BLOB_SIZE)) {
            all_valid = 0;
            if (retrieved) free(retrieved);
            break;
        }
        free(retrieved);
    }
    TEST_ASSERT(all_valid, "All 10 blobs verified");
    
    for (int i = 0; i < NUM_BLOBS; i++) {
        blob_store_delete(store, blob_ids[i]);
        free(blobs[i]);
    }
}

static void test_edge_cases_file(BlobStore* store) {
    printf("\n[TEST] Edge Cases - File Storage\n");
    
    // Empty blob (0 bytes, 1 chunk)
    uint8_t empty = 0;
    int rc = blob_store_put_chunk(store, "file_empty", "text/plain", 0, 0, &empty, 0);
    BlobMetadata meta;
    rc = blob_store_get_info(store, "file_empty", &meta);
    TEST_ASSERT(rc == 0 && meta.total_size == 0, "Empty blob handled");
    blob_store_delete(store, "file_empty");
    
    // 1-byte blob
    uint8_t one_byte = 0x42;
    rc = blob_store_put_chunk(store, "file_tiny", "text/plain", 1, 0, &one_byte, 1);
    TEST_ASSERT(rc == 0, "1-byte blob stored");
    
    void* ret = NULL;
    size_t len = 0;
    rc = blob_store_get_chunk(store, "file_tiny", 0, &ret, &len);
    TEST_ASSERT(rc == 0 && len == 1 && *(uint8_t*)ret == 0x42, "1-byte blob correct");
    free(ret);
    blob_store_delete(store, "file_tiny");
    
    // Non-existent blob
    rc = blob_store_get_info(store, "nonexistent", &meta);
    TEST_ASSERT(rc != 0, "Non-existent returns error");
    
    // Special characters
    rc = blob_store_put_chunk(store, "file_special_123", "text/plain", 4, 0, "test", 4);
    TEST_ASSERT(rc == 0, "Special chars allowed");
    blob_store_delete(store, "file_special_123");
}

// IDs become file names, so one with a path in it could write anywhere
static void test_ids_with_paths(BlobStore* store) {
    printf("\nTest: IDs with paths\n");
    static const char* const ids[] = { "../escaped", "a/b", "a\\b", "c:x", "" };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        void* data = NULL;
        size_t len = 0;
        TEST_ASSERT(blob_store_put_chunk(store, ids[i], "text/plain", 5, 0, "hello", 5) != 0, "Refused to store");
        TEST_ASSERT(blob_store_get_chunk(store, ids[i], 0, &data, &len) != 0, "Refused to read");
    }
    TEST_ASSERT(!file_exists(TEST_DATA_DIR "/escaped_0.bin"), "Nothing written outside");
}

static void test_binary_patterns_file(BlobStore* store) {
    printf("\n[TEST] Binary Pattern Integrity - File Storage\n");
    
    const size_t size = 256 * 1024;
    uint8_t* pattern = (uint8_t*)malloc(size);
    
    // All zeros
    memset(pattern, 0x00, size);
    blob_store_put_chunk(store, "pattern_zero", "application/octet-stream", size, 0, pattern, size);
    void* ret = NULL; size_t ret_len = 0;
    blob_store_get_chunk(store, "pattern_zero", 0, &ret, &ret_len);
    TEST_ASSERT(verify_data(pattern, ret, size), "Zero pattern preserved");
    free(ret); blob_store_delete(store, "pattern_zero");
    
    // All 0xFF
    memset(pattern, 0xFF, size);
    blob_store_put_chunk(store, "pattern_ff", "application/octet-stream", size, 0, pattern, size);
    blob_store_get_chunk(store, "pattern_ff", 0, &ret, &ret_len);
    TEST_ASSERT(verify_data(pattern, ret, size), "0xFF pattern preserved");
    free(ret); blob_store_delete(store, "pattern_ff");
    
    // Alternating
    for (size_t i = 0; i < size; i++) pattern[i] = (uint8_t)(i & 0xFF);
    blob_store_put_chunk(store, "pattern_alt", "application/octet-stream", size, 0, pattern, size);
    blob_store_get_chunk(store, "pattern_alt", 0, &ret, &ret_len);
    TEST_ASSERT(verify_data(pattern, ret, size), "Alternating pattern preserved");
    free(ret); blob_store_delete(store, "pattern_alt");
    
    // Scattered nulls
    memset(pattern, 'A', size);
    for (size_t i = 0; i < size; i += 100) pattern[i] = 0x00;
    blob_store_put_chunk(store, "pattern_null", "application/octet-stream", size, 0, pattern, size);
    blob_store_get_chunk(store, "pattern_null", 0, &ret, &ret_len);
    TEST_ASSERT(verify_data(pattern, ret, size), "Scattered nulls preserved");
    free(ret); blob_store_delete(store, "pattern_null");
    
    free(pattern);
}

// ============== Main ==============

static void remove_test_dir(void) {
#ifdef _WIN32
    if (system("rmdir /S /Q " TEST_DATA_DIR " 2>nul") != 0) { /* nothing to remove */ }
#else
    if (system("rm -rf " TEST_DATA_DIR) != 0) { /* nothing to remove */ }
#endif
}

int main(int argc, char* argv[]) {
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);
    remove_test_dir();
    
    printf("\n");
    printf("=============================================================\n");
    printf("   Ndb-C Blob Storage Test - Direct-to-Disk (BlobStore)     \n");
    printf("        Using 4MB memtable (normal configuration)           \n");
    printf("=============================================================\n");
    fflush(stdout);
    
    // Create data directory
    printf("Creating test directory: %s\n", TEST_DATA_DIR);
    if (ensure_directory(TEST_DATA_DIR) != 0) {
        printf("Failed to create test directory\n");
        return 1;
    }
    
    // Initialize LSM with 4MB memtable (normal size)
    LSMOptions opts = {
        .data_dir = TEST_DATA_DIR,
        .memtable_size = 4 * 1024 * 1024,  // 4MB - normal size!
        .max_sstables = 10,
        .durability_mode = SYNC_BATCHED,
        .background_compaction = 0
    };
    
    printf("Initializing LSM engine (4MB memtable)...\n");
    LSMEngine* lsm = lsm_create_with_options(&opts);
    if (!lsm) {
        printf("Failed to create LSM engine\n");
        return 1;
    }
    
    // Create BlobStore
    printf("Creating BlobStore (direct-to-disk)...\n");
    BlobStore* store = blob_store_create(TEST_DATA_DIR, lsm);
    if (!store) {
        printf("Failed to create BlobStore\n");
        lsm_destroy(lsm);
        return 1;
    }
    
    printf("\nConfiguration:\n");
    printf("  - Memtable: 4MB (normal size)\n");
    printf("  - Blob storage: Direct-to-disk (%s/blob_data/)\n", TEST_DATA_DIR);
    printf("  - Chunk size: %d MB\n\n", BLOB_CHUNK_SIZE / (1024 * 1024));
    
    // Run file-based tests
    test_single_chunk_file(store);
    test_multi_chunk_file(store);
    test_large_blob_file(store);
    test_streaming_file(store);
    test_multiple_blobs_file(store);
    test_edge_cases_file(store);
    test_ids_with_paths(store);
    test_binary_patterns_file(store);
    
    // Summary
    printf("\n");
    printf("=============================================================\n");
    printf("                      TEST RESULTS\n");
    printf("=============================================================\n");
    printf("  Total:  %d\n", tests_run);
    printf("  Passed: %d\n", tests_passed);
    printf("  Failed: %d\n", tests_failed);
    printf("=============================================================\n");
    
    if (tests_failed == 0) {
        printf("\n  SUCCESS: All tests passed with 4MB memtable!\n");
        printf("  Blob chunks stored as files, not in memtable.\n\n");
    }
    
    // Cleanup
    blob_store_destroy(store);
    lsm_destroy(lsm);
    remove_test_dir();
    
    return tests_failed > 0 ? 1 : 0;
}
