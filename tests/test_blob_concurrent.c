/**
 * Concurrent Blob Streaming Test
 * 100 concurrent 100MB blob streams (10GB total)
 * Tests thread safety and parallel I/O performance
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#endif

#include "blob.h"
#include "storage.h"
#include "util.h"
#include "metrics.h"

#define TEST_DATA_DIR "blob_concurrent_test"
#define NUM_BLOBS 100
#define BLOB_SIZE (100ULL * 1024 * 1024)  // 100MB each
#define NUM_WRITE_THREADS 10
#define NUM_READ_THREADS 10

// Thread-safe counters
static volatile long write_complete = 0;
static volatile long read_complete = 0;
static volatile long verify_errors = 0;
static BlobStore* g_store = NULL;

// Generate deterministic chunk data
static void fill_chunk(uint8_t* data, size_t len, uint32_t blob_idx, uint32_t chunk_idx) {
    uint32_t seed = (blob_idx * 1000) + chunk_idx;
    for (size_t i = 0; i < len; i++) {
        seed = seed * 1103515245 + 12345;
        data[i] = (uint8_t)((seed >> 16) & 0xFF);
    }
}

// Verify chunk data
static int verify_chunk(const uint8_t* data, size_t len, uint32_t blob_idx, uint32_t chunk_idx) {
    uint32_t seed = (blob_idx * 1000) + chunk_idx;
    for (size_t i = 0; i < len; i++) {
        seed = seed * 1103515245 + 12345;
        uint8_t expected = (uint8_t)((seed >> 16) & 0xFF);
        if (data[i] != expected) return 0;
    }
    return 1;
}

// Write worker argument
typedef struct {
    int start_idx;
    int end_idx;
} WorkerArg;

// Write worker thread
#ifdef _WIN32
unsigned __stdcall write_worker(void* arg) {
#else
void* write_worker(void* arg) {
#endif
    WorkerArg* wa = (WorkerArg*)arg;
    uint8_t* chunk_buffer = (uint8_t*)malloc(BLOB_CHUNK_SIZE);
    
    for (int blob_idx = wa->start_idx; blob_idx < wa->end_idx; blob_idx++) {
        char blob_id[32];
        snprintf(blob_id, sizeof(blob_id), "concurrent_%03d", blob_idx);
        
        uint32_t chunks = blob_calc_chunk_count(BLOB_SIZE);
        size_t bytes_written = 0;
        
        for (uint32_t i = 0; i < chunks; i++) {
            size_t chunk_len = (i == chunks - 1) 
                ? (BLOB_SIZE - bytes_written)
                : BLOB_CHUNK_SIZE;
            
            fill_chunk(chunk_buffer, chunk_len, blob_idx, i);
            
            int rc = blob_store_put_chunk(g_store, blob_id, "application/octet-stream",
                                          BLOB_SIZE, i, chunk_buffer, chunk_len);
            if (rc != 0) {
                printf("    ERROR: Write failed blob=%s chunk=%u\n", blob_id, i);
                InterlockedIncrement(&verify_errors);
            }
            bytes_written += chunk_len;
        }
        
        InterlockedIncrement(&write_complete);
        printf("    [W] Blob %d/%d complete\n", (int)write_complete, NUM_BLOBS);
        fflush(stdout);
    }
    
    free(chunk_buffer);
    free(wa);
    return 0;
}

// Streaming verify context
typedef struct {
    uint32_t blob_idx;
    uint32_t chunks_received;
    int valid;
} VerifyCtx;

static int verify_callback(void* ctx, uint32_t chunk_idx, const void* data, size_t len) {
    VerifyCtx* v = (VerifyCtx*)ctx;
    v->chunks_received++;
    if (!verify_chunk((const uint8_t*)data, len, v->blob_idx, chunk_idx)) {
        v->valid = 0;
    }
    return 0;
}

// Read/verify worker thread
#ifdef _WIN32
unsigned __stdcall read_worker(void* arg) {
#else
void* read_worker(void* arg) {
#endif
    WorkerArg* wa = (WorkerArg*)arg;
    
    for (int blob_idx = wa->start_idx; blob_idx < wa->end_idx; blob_idx++) {
        char blob_id[32];
        snprintf(blob_id, sizeof(blob_id), "concurrent_%03d", blob_idx);
        
        VerifyCtx ctx = { .blob_idx = blob_idx, .chunks_received = 0, .valid = 1 };
        int rc = blob_store_stream(g_store, blob_id, verify_callback, &ctx);
        
        if (rc != 0 || !ctx.valid) {
            printf("    ERROR: Verify failed blob=%s\n", blob_id);
            InterlockedIncrement(&verify_errors);
        }
        
        InterlockedIncrement(&read_complete);
        printf("    [R] Blob %d/%d verified\n", (int)read_complete, NUM_BLOBS);
        fflush(stdout);
    }
    
    free(wa);
    return 0;
}

int main(int argc, char* argv[]) {
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);
    
    printf("\n");
    printf("=============================================================\n");
    printf("     Concurrent Blob Streaming Test                          \n");
    printf("     100 blobs x 100MB = 10GB total                          \n");
    printf("=============================================================\n\n");
    
    uint64_t total_size = (uint64_t)NUM_BLOBS * BLOB_SIZE;
    printf("Configuration:\n");
    printf("  - Blobs: %d x 100MB = %.1f GB\n", NUM_BLOBS, total_size / 1024.0 / 1024.0 / 1024.0);
    printf("  - Write threads: %d\n", NUM_WRITE_THREADS);
    printf("  - Read threads: %d\n\n", NUM_READ_THREADS);
    fflush(stdout);
    
    // Create test directory
    if (ensure_directory(TEST_DATA_DIR) != 0) {
        printf("ERROR: Failed to create test directory\n");
        return 1;
    }
    
    // Initialize LSM (4MB memtable)
    LSMOptions opts = {
        .data_dir = TEST_DATA_DIR,
        .memtable_size = 4 * 1024 * 1024,
        .max_sstables = 20,
        .durability_mode = SYNC_BATCHED,
        .background_compaction = 0
    };
    
    LSMEngine* lsm = lsm_create_with_options(&opts);
    if (!lsm) {
        printf("ERROR: Failed to create LSM engine\n");
        return 1;
    }
    
    g_store = blob_store_create(TEST_DATA_DIR, lsm);
    if (!g_store) {
        printf("ERROR: Failed to create BlobStore\n");
        lsm_destroy(lsm);
        return 1;
    }
    
    printf("Initialized BlobStore\n\n");
    
    // ========== CONCURRENT WRITE ==========
    printf("[WRITE] Writing 100 blobs concurrently with %d threads...\n", NUM_WRITE_THREADS);
    fflush(stdout);
    
    HANDLE write_threads[NUM_WRITE_THREADS];
    int blobs_per_thread = NUM_BLOBS / NUM_WRITE_THREADS;
    
    uint64_t write_start = get_time_us();
    
    for (int t = 0; t < NUM_WRITE_THREADS; t++) {
        WorkerArg* wa = (WorkerArg*)malloc(sizeof(WorkerArg));
        wa->start_idx = t * blobs_per_thread;
        wa->end_idx = (t == NUM_WRITE_THREADS - 1) ? NUM_BLOBS : (t + 1) * blobs_per_thread;
        
        write_threads[t] = (HANDLE)_beginthreadex(NULL, 0, write_worker, wa, 0, NULL);
    }
    
    // Wait for all writes
    WaitForMultipleObjects(NUM_WRITE_THREADS, write_threads, TRUE, INFINITE);
    for (int t = 0; t < NUM_WRITE_THREADS; t++) CloseHandle(write_threads[t]);
    
    uint64_t write_time = get_time_us() - write_start;
    double write_secs = write_time / 1000000.0;
    double write_speed = (total_size / 1024.0 / 1024.0) / write_secs;
    
    printf("\n[WRITE COMPLETE]\n");
    printf("    Total: %.1f GB\n", total_size / 1024.0 / 1024.0 / 1024.0);
    printf("    Time: %.2f seconds\n", write_secs);
    printf("    Speed: %.2f MB/s\n\n", write_speed);
    fflush(stdout);
    
    // ========== CONCURRENT READ/VERIFY ==========
    printf("[READ] Streaming and verifying with %d threads...\n", NUM_READ_THREADS);
    fflush(stdout);
    
    read_complete = 0;
    HANDLE read_threads[NUM_READ_THREADS];
    blobs_per_thread = NUM_BLOBS / NUM_READ_THREADS;
    
    uint64_t read_start = get_time_us();
    
    for (int t = 0; t < NUM_READ_THREADS; t++) {
        WorkerArg* wa = (WorkerArg*)malloc(sizeof(WorkerArg));
        wa->start_idx = t * blobs_per_thread;
        wa->end_idx = (t == NUM_READ_THREADS - 1) ? NUM_BLOBS : (t + 1) * blobs_per_thread;
        
        read_threads[t] = (HANDLE)_beginthreadex(NULL, 0, read_worker, wa, 0, NULL);
    }
    
    // Wait for all reads
    WaitForMultipleObjects(NUM_READ_THREADS, read_threads, TRUE, INFINITE);
    for (int t = 0; t < NUM_READ_THREADS; t++) CloseHandle(read_threads[t]);
    
    uint64_t read_time = get_time_us() - read_start;
    double read_secs = read_time / 1000000.0;
    double read_speed = (total_size / 1024.0 / 1024.0) / read_secs;
    
    printf("\n[READ COMPLETE]\n");
    printf("    Time: %.2f seconds\n", read_secs);
    printf("    Speed: %.2f MB/s\n\n", read_speed);
    fflush(stdout);
    
    // ========== CLEANUP ==========
    printf("[CLEANUP] Deleting %d blobs...\n", NUM_BLOBS);
    uint64_t delete_start = get_time_us();
    for (int i = 0; i < NUM_BLOBS; i++) {
        char blob_id[32];
        snprintf(blob_id, sizeof(blob_id), "concurrent_%03d", i);
        blob_store_delete(g_store, blob_id);
    }
    uint64_t delete_time = get_time_us() - delete_start;
    printf("    Delete time: %.2f seconds\n\n", delete_time / 1000000.0);
    
    // ========== SUMMARY ==========
    printf("=============================================================\n");
    printf("                     RESULTS                                 \n");
    printf("=============================================================\n");
    printf("  Blobs:        %d x 100MB = %.1f GB\n", NUM_BLOBS, total_size / 1024.0 / 1024.0 / 1024.0);
    printf("  Write Threads: %d\n", NUM_WRITE_THREADS);
    printf("  Read Threads:  %d\n", NUM_READ_THREADS);
    printf("  Write Speed:   %.2f MB/s (%.2f sec)\n", write_speed, write_secs);
    printf("  Read Speed:    %.2f MB/s (%.2f sec)\n", read_speed, read_secs);
    printf("  Errors:        %ld\n", verify_errors);
    printf("  Result:        %s\n", verify_errors == 0 ? "PASSED" : "FAILED");
    printf("=============================================================\n\n");
    
    blob_store_destroy(g_store);
    lsm_destroy(lsm);
    
    return verify_errors == 0 ? 0 : 1;
}
