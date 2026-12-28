/**
 * Ndb-C Realistic Benchmark Suite
 * 
 * Measures what production systems actually care about:
 * - Sustained throughput (decay over time)
 * - Tail latency under load (p99/p999)
 * - Crash recovery time
 * - Throughput at different durability levels
 * 
 * This benchmark exposes weaknesses that Redis-AOF, MongoDB, and SQLite cannot hide.
 */

#include "storage.h"
#include "metrics.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#else
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#endif

// ============================================================================
// Configuration
// ============================================================================

#define BENCH_DATA_DIR "./bench_data"
#define KEY_SIZE 17               // 16 characters and the terminator
#define VALUE_SIZE 100
#define MAX_SAMPLE_INTERVAL_MS 10000
#define SAMPLES_PER_RUN 6

typedef struct {
    int duration_seconds;      // Total test duration
    int warmup_seconds;        // Warmup period (not counted)
    int target_ops_per_sec;    // Target throughput (0 = max)
    int write_ratio;           // Percentage of writes (0-100)
    DurabilityMode sync_mode;
    int enable_csv;
    char csv_filename[256];
} BenchConfig;

typedef struct {
    uint64_t ops_completed;
    uint64_t bytes_written;
    double ops_per_sec;
    double p50_us;
    double p95_us;
    double p99_us;
    double p999_us;
    double avg_us;
    uint64_t timestamp_ms;
} BenchSample;

// ============================================================================
// Helpers
// ============================================================================

static void cleanup_bench_dir(void) {
#ifdef _WIN32
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "rmdir /S /Q %s 2>nul", BENCH_DATA_DIR);
    system(cmd);
#else
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "rm -rf %s 2>/dev/null", BENCH_DATA_DIR);
    system(cmd);
#endif
}

static uint64_t get_time_ms(void) {
    return get_time_us() / 1000;
}

static void generate_key(char* buf, int index) {
    snprintf(buf, KEY_SIZE, "k%015d", index);
}

static void generate_value(char* buf, int index) {
    memset(buf, 'v', VALUE_SIZE - 1);
    buf[VALUE_SIZE - 1] = '\0';
    // Add some variability
    snprintf(buf, 20, "val_%d_", index);
}

static int random_int(int max) {
    return rand() % max;
}

// Simple histogram for latency tracking
typedef struct {
    uint64_t buckets[64];  // log2 buckets
    uint64_t count;
    uint64_t sum;
    uint64_t min;
    uint64_t max;
} SimpleHistogram;

static void hist_init(SimpleHistogram* h) {
    memset(h, 0, sizeof(SimpleHistogram));
    h->min = UINT64_MAX;
}

static void hist_record(SimpleHistogram* h, uint64_t value) {
    h->count++;
    h->sum += value;
    if (value < h->min) h->min = value;
    if (value > h->max) h->max = value;
    
    int bucket = 0;
    uint64_t v = value;
    while (v >>= 1) bucket++;
    if (bucket >= 64) bucket = 63;
    h->buckets[bucket]++;
}

static double hist_percentile(SimpleHistogram* h, double pct) {
    if (h->count == 0) return 0;
    uint64_t threshold = (uint64_t)(h->count * pct / 100.0);
    uint64_t cumulative = 0;
    for (int i = 0; i < 64; i++) {
        cumulative += h->buckets[i];
        if (cumulative >= threshold) {
            return (double)(1ULL << i);
        }
    }
    return (double)h->max;
}

static void hist_reset(SimpleHistogram* h) {
    memset(h->buckets, 0, sizeof(h->buckets));
    h->count = 0;
    h->sum = 0;
    h->min = UINT64_MAX;
    h->max = 0;
}

// ============================================================================
// Scenario 1: Sustained Throughput (Decay Test)
// ============================================================================

static void bench_sustained_throughput(BenchConfig* config) {
    printf("\n[sustained_throughput] %d second mixed workload\n", config->duration_seconds);
    printf("  Workload: %d%% writes, %d%% reads\n", config->write_ratio, 100 - config->write_ratio);
    fflush(stdout);
    
    cleanup_bench_dir();
    
    LSMOptions opts = {
        .data_dir = BENCH_DATA_DIR,
        .memtable_size = 4 * 1024 * 1024,
        .max_sstables = 10,
        .durability_mode = config->sync_mode,
        .background_compaction = 1
    };
    
    LSMEngine* lsm = lsm_create_with_options(&opts);
    if (!lsm) {
        printf("  ERROR: Failed to create LSM engine\n");
        return;
    }
    
    FILE* csv = NULL;
    if (config->enable_csv) {
        csv = fopen(config->csv_filename, "a");
        if (csv) {
            fprintf(csv, "scenario,timestamp_ms,ops_sec,p50_us,p95_us,p99_us,p999_us\n");
        }
    }
    
    SimpleHistogram hist;
    hist_init(&hist);
    
    uint64_t sample_interval = (uint64_t)config->duration_seconds * 1000 / SAMPLES_PER_RUN;
    if (sample_interval > MAX_SAMPLE_INTERVAL_MS) sample_interval = MAX_SAMPLE_INTERVAL_MS;
    
    uint64_t start_time = get_time_ms();
    uint64_t last_sample_time = start_time;
    uint64_t ops_since_sample = 0;
    int key_counter = 0;
    int total_keys = 0;
    
    double first_ops_sec = 0;
    double last_ops_sec = 0;
    double max_p99 = 0;
    int sample_count = 0;
    
    char key[KEY_SIZE];
    char value[VALUE_SIZE];
    
    while (1) {
        uint64_t now = get_time_ms();
        uint64_t elapsed = now - start_time;
        
        if (elapsed >= (uint64_t)config->duration_seconds * 1000) break;
        
        // Perform operation
        uint64_t op_start = get_time_us();
        
        if (random_int(100) < config->write_ratio) {
            // Write
            generate_key(key, key_counter);
            generate_value(value, key_counter);
            lsm_put(lsm, key, strlen(key), value, strlen(value));
            key_counter++;
            if (key_counter > total_keys) total_keys = key_counter;
        } else {
            // Read (from existing keys)
            if (total_keys > 0) {
                generate_key(key, random_int(total_keys));
                void* val = NULL;
                size_t val_len = 0;
                lsm_get(lsm, key, strlen(key), &val, &val_len);
                if (val) free(val);
            }
        }
        
        uint64_t op_elapsed = get_time_us() - op_start;
        hist_record(&hist, op_elapsed);
        ops_since_sample++;
        
        // Sample every interval
        if (now - last_sample_time >= sample_interval) {
            double ops_sec = (double)ops_since_sample * 1000.0 / (now - last_sample_time);
            double p50 = hist_percentile(&hist, 50);
            double p95 = hist_percentile(&hist, 95);
            double p99 = hist_percentile(&hist, 99);
            double p999 = hist_percentile(&hist, 99.9);
            
            if (sample_count == 0) first_ops_sec = ops_sec;
            last_ops_sec = ops_sec;
            if (p99 > max_p99) max_p99 = p99;
            sample_count++;
            
            printf("  [%3llu s] %8.0f ops/sec  p99: %.1f us\n", 
                   (unsigned long long)(elapsed / 1000), ops_sec, p99);
            fflush(stdout);
            
            if (csv) {
                fprintf(csv, "sustained,%llu,%.0f,%.0f,%.0f,%.0f,%.0f\n",
                        (unsigned long long)now, ops_sec, p50, p95, p99, p999);
                fflush(csv);
            }
            
            hist_reset(&hist);
            ops_since_sample = 0;
            last_sample_time = now;
        }
    }
    
    // Final summary
    double decay = 0;
    if (first_ops_sec > 0) {
        decay = (1.0 - last_ops_sec / first_ops_sec) * 100.0;
    }
    
    const char* rating = decay < 10 ? "EXCELLENT" : decay < 20 ? "GOOD" : "NEEDS WORK";
    
    printf("  ────────────────────────────────────\n");
    printf("  Start:  %.0f ops/sec\n", first_ops_sec);
    printf("  End:    %.0f ops/sec\n", last_ops_sec);
    printf("  Decay:  %.1f%% (%s - <10%% is production-grade)\n", decay, rating);
    printf("  p99:    max %.1f us\n", max_p99);
    
    if (csv) fclose(csv);
    lsm_destroy(lsm);
    cleanup_bench_dir();
}

// ============================================================================
// Scenario 2: p99 Under Load (Tail Latency Test)
// ============================================================================

static void bench_p99_under_load(BenchConfig* config) {
    printf("\n[p99_under_load] Tail latency at high throughput\n");
    fflush(stdout);
    
    cleanup_bench_dir();
    
    LSMOptions opts = {
        .data_dir = BENCH_DATA_DIR,
        .memtable_size = 4 * 1024 * 1024,
        .max_sstables = 10,
        .durability_mode = config->sync_mode,
        .background_compaction = 1
    };
    
    LSMEngine* lsm = lsm_create_with_options(&opts);
    if (!lsm) {
        printf("  ERROR: Failed to create LSM engine\n");
        return;
    }
    
    char key[KEY_SIZE];
    char value[VALUE_SIZE];
    
    // Phase 1: Warmup and find max throughput
    printf("  Phase 1: Finding max throughput...\n");
    fflush(stdout);
    
    uint64_t start = get_time_ms();
    int warmup_ops = 0;
    while (get_time_ms() - start < 5000) {  // 5 second warmup
        generate_key(key, warmup_ops);
        generate_value(value, warmup_ops);
        lsm_put(lsm, key, strlen(key), value, strlen(value));
        warmup_ops++;
    }
    double max_ops_sec = warmup_ops / 5.0;
    printf("  Max throughput: %.0f ops/sec\n", max_ops_sec);
    
    // Phase 2: Sustain at 80% load
    printf("  Phase 2: Sustaining at 80%% load for %d seconds...\n", config->duration_seconds);
    fflush(stdout);
    
    double target_ops_sec = max_ops_sec * 0.8;
    uint64_t target_interval_us = (uint64_t)(1000000.0 / target_ops_sec);
    
    SimpleHistogram hist;
    hist_init(&hist);
    
    start = get_time_ms();
    int sustained_ops = warmup_ops;
    
    while (get_time_ms() - start < (uint64_t)config->duration_seconds * 1000) {
        uint64_t op_start = get_time_us();
        
        // Mixed workload
        if (random_int(100) < config->write_ratio) {
            generate_key(key, sustained_ops);
            generate_value(value, sustained_ops);
            lsm_put(lsm, key, strlen(key), value, strlen(value));
            sustained_ops++;
        } else {
            generate_key(key, random_int(sustained_ops));
            void* val = NULL;
            size_t val_len = 0;
            lsm_get(lsm, key, strlen(key), &val, &val_len);
            if (val) free(val);
        }
        
        uint64_t op_elapsed = get_time_us() - op_start;
        hist_record(&hist, op_elapsed);
        
        // Rate limit to target
        if (op_elapsed < target_interval_us) {
#ifdef _WIN32
            // Windows Sleep is in ms, so we just yield
            if (target_interval_us - op_elapsed > 1000) {
                Sleep(1);
            }
#else
            usleep(target_interval_us - op_elapsed);
#endif
        }
    }
    
    double p99 = hist_percentile(&hist, 99);
    double p999 = hist_percentile(&hist, 99.9);
    double avg = hist.count > 0 ? (double)hist.sum / hist.count : 0;
    
    const char* p99_result = p99 < 10000 ? "PASS" : "FAIL";  // 10ms
    const char* p999_result = p999 < 50000 ? "PASS" : "FAIL";  // 50ms
    
    printf("  ────────────────────────────────────\n");
    printf("  Sustained: %.0f ops/sec (80%% of max)\n", target_ops_sec);
    printf("  Avg:  %.1f us\n", avg);
    printf("  p99:  %.1f us (%s - <10ms)\n", p99, p99_result);
    printf("  p999: %.1f us (%s - <50ms)\n", p999, p999_result);
    
    lsm_destroy(lsm);
    cleanup_bench_dir();
}

// ============================================================================
// Scenario 3: Crash Recovery Time
// ============================================================================

static void bench_crash_recovery(int num_keys) {
    printf("\n[crash_recovery_time] Recovery after simulated crash\n");
    printf("  Keys to write: %d\n", num_keys);
    fflush(stdout);
    
    cleanup_bench_dir();
    
    // Phase 1: Write data with batched sync
    printf("  Phase 1: Writing data...\n");
    fflush(stdout);
    
    {
        LSMOptions opts = {
            .data_dir = BENCH_DATA_DIR,
            .memtable_size = 4 * 1024 * 1024,
            .max_sstables = 10,
            .durability_mode = SYNC_BATCHED,
            .background_compaction = 0
        };
        
        LSMEngine* lsm = lsm_create_with_options(&opts);
        if (!lsm) {
            printf("  ERROR: Failed to create LSM engine\n");
            return;
        }
        
        char key[KEY_SIZE];
        char value[VALUE_SIZE];
        
        uint64_t start = get_time_ms();
        for (int i = 0; i < num_keys; i++) {
            generate_key(key, i);
            generate_value(value, i);
            lsm_put(lsm, key, strlen(key), value, strlen(value));
            
            // Flush periodically
            if (i > 0 && i % 100000 == 0) {
                lsm_flush(lsm);
                printf("    %d keys written...\n", i);
                fflush(stdout);
            }
        }
        
        uint64_t write_time = get_time_ms() - start;
        printf("  Write time: %llu ms\n", (unsigned long long)write_time);
        
        // Close without a flush, so the newest writes are only in the log.
        // tests/test_crash_consistency.c kills a real process.
        lsm_destroy(lsm);
    }
    
    // Phase 2: Measure recovery time
    printf("  Phase 2: Simulating crash and recovery...\n");
    fflush(stdout);
    
    uint64_t recovery_start = get_time_ms();
    
    {
        LSMOptions opts = {
            .data_dir = BENCH_DATA_DIR,
            .memtable_size = 4 * 1024 * 1024,
            .max_sstables = 10,
            .durability_mode = SYNC_BATCHED,
            .background_compaction = 0
        };
        
        LSMEngine* lsm = lsm_create_with_options(&opts);
        uint64_t recovery_time = get_time_ms() - recovery_start;
        
        if (!lsm) {
            printf("  ERROR: Failed to recover LSM engine\n");
            return;
        }
        
        // Verify by reading the last key, which has to come from the log
        char key[KEY_SIZE];
        generate_key(key, num_keys - 1);
        void* val = NULL;
        size_t val_len = 0;
        lsm_get(lsm, key, strlen(key), &val, &val_len);
        int last_key_found = (val != NULL);
        if (val) free(val);
        
        const char* rating = recovery_time < 500 ? "EXCELLENT" : 
                             recovery_time < 2000 ? "GOOD" : "SLOW";
        
        printf("  ────────────────────────────────────\n");
        printf("  Recovery time: %llu ms (%s)\n", (unsigned long long)recovery_time, rating);
        printf("  Last key found: %s\n", last_key_found ? "YES" : "NO");
        
        lsm_destroy(lsm);
    }
    
    cleanup_bench_dir();
}

// ============================================================================
// Scenario 4: fsync Throughput (Durability Cost)
// ============================================================================

static double measure_throughput(DurabilityMode mode, int duration_sec) {
    cleanup_bench_dir();
    
    // Small delay between tests to let OS settle
#ifdef _WIN32
    Sleep(500);
#else
    usleep(500000);
#endif
    
    LSMOptions opts = {
        .data_dir = BENCH_DATA_DIR,
        .memtable_size = 4 * 1024 * 1024,
        .max_sstables = 10,
        .durability_mode = mode,
        .background_compaction = 1
    };
    
    LSMEngine* lsm = lsm_create_with_options(&opts);
    if (!lsm) return 0;
    
    char key[KEY_SIZE];
    char value[VALUE_SIZE];
    
    // Warmup: 2 seconds to eliminate cold-start effects
    uint64_t warmup_start = get_time_ms();
    int warmup_ops = 0;
    while (get_time_ms() - warmup_start < 2000) {
        generate_key(key, warmup_ops);
        generate_value(value, warmup_ops);
        lsm_put(lsm, key, strlen(key), value, strlen(value));
        warmup_ops++;
    }
    
    // Force flush after warmup to start measurement with clean state
    lsm_flush(lsm);
    
    // Now measure
    uint64_t start = get_time_ms();
    int ops = warmup_ops;
    
    while (get_time_ms() - start < (uint64_t)duration_sec * 1000) {
        generate_key(key, ops);
        generate_value(value, ops);
        lsm_put(lsm, key, strlen(key), value, strlen(value));
        ops++;
    }
    
    double ops_sec = (double)(ops - warmup_ops) / duration_sec;
    
    lsm_destroy(lsm);
    cleanup_bench_dir();
    
    return ops_sec;
}

static void bench_fsync_throughput(int duration_per_mode) {
    printf("\n[fsync_throughput] Durability cost comparison\n");
    printf("  Duration per mode: %d seconds\n", duration_per_mode);
    fflush(stdout);
    
    printf("  Testing SYNC_NONE (no fsync)...\n");
    fflush(stdout);
    double none_ops = measure_throughput(SYNC_NONE, duration_per_mode);
    
    printf("  Testing SYNC_BATCHED (fsync on flush)...\n");
    fflush(stdout);
    double batched_ops = measure_throughput(SYNC_BATCHED, duration_per_mode);
    
    printf("  Testing SYNC_PER_WRITE (fsync every op)...\n");
    fflush(stdout);
    double per_write_ops = measure_throughput(SYNC_PER_WRITE, duration_per_mode);
    
    double batched_pct = none_ops > 0 ? (batched_ops / none_ops) * 100 : 0;
    double per_write_pct = none_ops > 0 ? (per_write_ops / none_ops) * 100 : 0;
    
    printf("  ────────────────────────────────────\n");
    printf("  SYNC_NONE:      %8.0f ops/sec (baseline)\n", none_ops);
    printf("  SYNC_BATCHED:   %8.0f ops/sec (%.0f%% of baseline)\n", batched_ops, batched_pct);
    printf("  SYNC_PER_WRITE: %8.0f ops/sec (%.0f%% of baseline)\n", per_write_ops, per_write_pct);
    printf("\n");
    printf("  This shows the REAL cost of durability.\n");
    printf("  Compare fairly: Redis-AOF-everysec ≈ SYNC_BATCHED\n");
}

// ============================================================================
// Main
// ============================================================================

static void print_usage(void) {
    printf("Ndb-C Realistic Benchmark Suite\n");
    printf("================================\n");
    printf("Usage: bench_realistic [options]\n\n");
    printf("Options:\n");
    printf("  --all              Run all benchmarks (default)\n");
    printf("  --sustained        Run sustained throughput test\n");
    printf("  --p99              Run p99 under load test\n");
    printf("  --recovery         Run crash recovery test\n");
    printf("  --fsync            Run fsync throughput test\n");
    printf("  --duration <sec>   Test duration (default: 60)\n");
    printf("  --keys <num>       Keys for recovery test (default: 100000)\n");
    printf("  --csv <file>       Output CSV file\n");
    printf("  --help             Show this help\n");
}

int main(int argc, char** argv) {
    // Initialize
    crc32_init();
    srand((unsigned int)time(NULL));
    g_logger = logger_create(LOG_WARN, stderr);
    
    // Parse arguments
    int run_all = 1;
    int run_sustained = 0;
    int run_p99 = 0;
    int run_recovery = 0;
    int run_fsync = 0;
    int duration = 60;
    int num_keys = 100000;
    char csv_file[256] = "";
    
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--all") == 0) {
            run_all = 1;
        } else if (strcmp(argv[i], "--sustained") == 0) {
            run_sustained = 1; run_all = 0;
        } else if (strcmp(argv[i], "--p99") == 0) {
            run_p99 = 1; run_all = 0;
        } else if (strcmp(argv[i], "--recovery") == 0) {
            run_recovery = 1; run_all = 0;
        } else if (strcmp(argv[i], "--fsync") == 0) {
            run_fsync = 1; run_all = 0;
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            duration = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            num_keys = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            strncpy(csv_file, argv[++i], sizeof(csv_file) - 1);
        } else if (strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        }
    }
    
    printf("╔═══════════════════════════════════════════════════════════╗\n");
    printf("║       Ndb-C Realistic Benchmark Suite                     ║\n");
    printf("║  Measuring what Redis/Mongo/SQLite can't hide from        ║\n");
    printf("╚═══════════════════════════════════════════════════════════╝\n");
    
    BenchConfig config = {
        .duration_seconds = duration,
        .warmup_seconds = 5,
        .target_ops_per_sec = 0,
        .write_ratio = 50,
        .sync_mode = SYNC_BATCHED,
        .enable_csv = strlen(csv_file) > 0,
    };
    strncpy(config.csv_filename, csv_file, sizeof(config.csv_filename) - 1);
    
    if (run_all || run_sustained) {
        bench_sustained_throughput(&config);
    }
    
    if (run_all || run_p99) {
        bench_p99_under_load(&config);
    }
    
    if (run_all || run_recovery) {
        bench_crash_recovery(num_keys);
    }
    
    if (run_all || run_fsync) {
        bench_fsync_throughput(duration > 10 ? 10 : duration);
    }
    
    printf("\n═══════════════════════════════════════════════════════════════\n");
    printf("  Benchmark complete. Compare fairly against:\n");
    printf("  - Redis with AOF (appendfsync everysec) ≈ SYNC_BATCHED\n");
    printf("  - MongoDB with j:true ≈ SYNC_BATCHED\n");
    printf("  - SQLite with PRAGMA synchronous=NORMAL ≈ SYNC_BATCHED\n");
    printf("═══════════════════════════════════════════════════════════════\n\n");
    
    logger_destroy(g_logger);
    return 0;
}
