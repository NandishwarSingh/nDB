/**
 * Ndb-C Benchmark Suite
 * 
 * Comprehensive performance testing:
 * - Sequential writes
 * - Random writes
 * - Sequential reads
 * - Random reads
 * - Mixed workloads
 * - Latency percentiles
 * - Throughput measurement
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>
#pragma comment(lib, "ws2_32.lib")
typedef SOCKET socket_t;
#define INVALID_SOCK INVALID_SOCKET
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <pthread.h>
typedef int socket_t;
#define INVALID_SOCK -1
#define closesocket close
#endif

#include "platform.h"

// ============ Configuration ============
#define HOST "127.0.0.1"
#define PORT 5555

#define VALUE_SIZES_COUNT 5
static const int VALUE_SIZES[] = {64, 256, 1024, 4096, 16384};

#define MSG_PUT 3
#define MSG_GET 4
#define MSG_DELETE 5

// ============ Timing ============
static double get_time_us(void) {
    return monotonic_us();
}

// ============ Statistics ============
typedef struct {
    double* samples;
    int count;
    int capacity;
} LatencyCollector;

static void lc_init(LatencyCollector* lc, int capacity) {
    lc->samples = (double*)malloc(capacity * sizeof(double));
    lc->count = 0;
    lc->capacity = capacity;
}

static void lc_add(LatencyCollector* lc, double val) {
    if (lc->count < lc->capacity) {
        lc->samples[lc->count++] = val;
    }
}

static int cmp_double(const void* a, const void* b) {
    double da = *(const double*)a;
    double db = *(const double*)b;
    return (da > db) - (da < db);
}

typedef struct {
    double min, max, avg, stddev;
    double p50, p75, p90, p95, p99, p999;
} LatencyStats;

static LatencyStats lc_calc(LatencyCollector* lc) {
    LatencyStats s = {0};
    if (lc->count == 0) return s;
    
    qsort(lc->samples, lc->count, sizeof(double), cmp_double);
    
    s.min = lc->samples[0];
    s.max = lc->samples[lc->count - 1];
    s.p50 = lc->samples[lc->count * 50 / 100];
    s.p75 = lc->samples[lc->count * 75 / 100];
    s.p90 = lc->samples[lc->count * 90 / 100];
    s.p95 = lc->samples[lc->count * 95 / 100];
    s.p99 = lc->samples[lc->count * 99 / 100];
    s.p999 = lc->samples[(int)(lc->count * 99.9 / 100)];
    
    double sum = 0;
    for (int i = 0; i < lc->count; i++) sum += lc->samples[i];
    s.avg = sum / lc->count;
    
    double var = 0;
    for (int i = 0; i < lc->count; i++) {
        double diff = lc->samples[i] - s.avg;
        var += diff * diff;
    }
    s.stddev = sqrt(var / lc->count);
    
    return s;
}

static void lc_free(LatencyCollector* lc) {
    free(lc->samples);
}

// ============ Network ============
static socket_t connect_to_server(void) {
    socket_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCK) return INVALID_SOCK;
    
    int flag = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (char*)&flag, sizeof(flag));
    
#ifdef _WIN32
    DWORD timeout = 10000;
#else
    struct timeval timeout = { 10, 0 };
#endif
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (char*)&timeout, sizeof(timeout));
    
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = inet_addr(HOST);
    
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        closesocket(sock);
        return INVALID_SOCK;
    }
    return sock;
}

static bool send_request(socket_t sock, int type, const char* key, const char* value, int value_len) {
    char payload[32768];
    int len;
    
    if (type == MSG_PUT) {
        // Build JSON manually to handle binary values
        len = snprintf(payload, sizeof(payload), "{\"key\":\"%s\",\"value\":\"", key);
        memset(payload + len, 'x', value_len);
        len += value_len;
        payload[len++] = '"';
        payload[len++] = '}';
    } else {
        len = snprintf(payload, sizeof(payload), "{\"key\":\"%s\"}", key);
    }
    
    unsigned char header[5];
    header[0] = (unsigned char)type;
    header[1] = (len >> 24) & 0xFF;
    header[2] = (len >> 16) & 0xFF;
    header[3] = (len >> 8) & 0xFF;
    header[4] = len & 0xFF;
    
    if (send(sock, (char*)header, 5, 0) != 5) return false;
    if (send(sock, payload, len, 0) != len) return false;
    
    // Receive response
    char resp_hdr[5];
    if (recv(sock, resp_hdr, 5, 0) != 5) return false;
    
    uint32_t resp_len = ((uint32_t)(uint8_t)resp_hdr[1] << 24) |
                        ((uint32_t)(uint8_t)resp_hdr[2] << 16) |
                        ((uint32_t)(uint8_t)resp_hdr[3] << 8) |
                        (uint32_t)(uint8_t)resp_hdr[4];
    
    if (resp_len > 65536) return false;
    
    char* buf = (char*)malloc(resp_len + 1);
    size_t total = 0;
    while (total < resp_len) {
        int r = recv(sock, buf + total, (int)(resp_len - total), 0);
        if (r <= 0) { free(buf); return false; }
        total += r;
    }
    free(buf);
    
    return true;
}

// ============ Benchmark Tests ============

typedef struct {
    const char* name;
    int operations;
    double duration_sec;
    double ops_per_sec;
    double mb_per_sec;
    LatencyStats latency;
} BenchResult;

static void print_result(BenchResult* r) {
    printf("\n┌────────────────────────────────────────────────────────────────┐\n");
    printf("│ %-62s │\n", r->name);
    printf("├────────────────────────────────────────────────────────────────┤\n");
    printf("│ Operations: %-10d  Duration: %-10.2f sec              │\n", r->operations, r->duration_sec);
    printf("│ Throughput: %-10.0f ops/sec  %-10.2f MB/sec            │\n", r->ops_per_sec, r->mb_per_sec);
    printf("├────────────────────────────────────────────────────────────────┤\n");
    printf("│ Latency (microseconds):                                        │\n");
    printf("│   min: %8.0f    avg: %8.0f    max: %8.0f            │\n", r->latency.min, r->latency.avg, r->latency.max);
    printf("│   p50: %8.0f    p75: %8.0f    p90: %8.0f            │\n", r->latency.p50, r->latency.p75, r->latency.p90);
    printf("│   p95: %8.0f    p99: %8.0f    p99.9: %8.0f          │\n", r->latency.p95, r->latency.p99, r->latency.p999);
    printf("│   stddev: %8.0f                                           │\n", r->latency.stddev);
    printf("└────────────────────────────────────────────────────────────────┘\n");
}

static BenchResult bench_sequential_write(socket_t sock, int count, int value_size) {
    BenchResult result = {0};
    result.name = "Sequential Write";
    result.operations = count;
    
    LatencyCollector lc;
    lc_init(&lc, count);
    
    char key[64];
    
    double start = get_time_us();
    
    for (int i = 0; i < count; i++) {
        snprintf(key, sizeof(key), "seq_write_%08d", i);
        
        double op_start = get_time_us();
        bool ok = send_request(sock, MSG_PUT, key, NULL, value_size);
        double op_end = get_time_us();
        
        if (ok) {
            lc_add(&lc, op_end - op_start);
        }
    }
    
    double end = get_time_us();
    
    result.duration_sec = (end - start) / 1000000.0;
    result.ops_per_sec = count / result.duration_sec;
    result.mb_per_sec = (count * value_size) / 1024.0 / 1024.0 / result.duration_sec;
    result.latency = lc_calc(&lc);
    
    lc_free(&lc);
    return result;
}

static BenchResult bench_random_write(socket_t sock, int count, int value_size, int key_space) {
    BenchResult result = {0};
    result.name = "Random Write";
    result.operations = count;
    
    LatencyCollector lc;
    lc_init(&lc, count);
    
    char key[64];
    
    double start = get_time_us();
    
    for (int i = 0; i < count; i++) {
        int key_id = rand() % key_space;
        snprintf(key, sizeof(key), "rand_key_%08d", key_id);
        
        double op_start = get_time_us();
        bool ok = send_request(sock, MSG_PUT, key, NULL, value_size);
        double op_end = get_time_us();
        
        if (ok) {
            lc_add(&lc, op_end - op_start);
        }
    }
    
    double end = get_time_us();
    
    result.duration_sec = (end - start) / 1000000.0;
    result.ops_per_sec = count / result.duration_sec;
    result.mb_per_sec = (count * value_size) / 1024.0 / 1024.0 / result.duration_sec;
    result.latency = lc_calc(&lc);
    
    lc_free(&lc);
    return result;
}

static BenchResult bench_sequential_read(socket_t sock, int count) {
    BenchResult result = {0};
    result.name = "Sequential Read";
    result.operations = count;
    
    LatencyCollector lc;
    lc_init(&lc, count);
    
    char key[64];
    
    double start = get_time_us();
    
    for (int i = 0; i < count; i++) {
        snprintf(key, sizeof(key), "seq_write_%08d", i);
        
        double op_start = get_time_us();
        bool ok = send_request(sock, MSG_GET, key, NULL, 0);
        double op_end = get_time_us();
        
        if (ok) {
            lc_add(&lc, op_end - op_start);
        }
    }
    
    double end = get_time_us();
    
    result.duration_sec = (end - start) / 1000000.0;
    result.ops_per_sec = count / result.duration_sec;
    result.latency = lc_calc(&lc);
    
    lc_free(&lc);
    return result;
}

static BenchResult bench_random_read(socket_t sock, int count, int key_space) {
    BenchResult result = {0};
    result.name = "Random Read";
    result.operations = count;
    
    LatencyCollector lc;
    lc_init(&lc, count);
    
    char key[64];
    
    double start = get_time_us();
    
    for (int i = 0; i < count; i++) {
        int key_id = rand() % key_space;
        snprintf(key, sizeof(key), "rand_key_%08d", key_id);
        
        double op_start = get_time_us();
        bool ok = send_request(sock, MSG_GET, key, NULL, 0);
        double op_end = get_time_us();
        
        if (ok) {
            lc_add(&lc, op_end - op_start);
        }
    }
    
    double end = get_time_us();
    
    result.duration_sec = (end - start) / 1000000.0;
    result.ops_per_sec = count / result.duration_sec;
    result.latency = lc_calc(&lc);
    
    lc_free(&lc);
    return result;
}

static BenchResult bench_mixed_workload(socket_t sock, int count, int value_size, int read_pct) {
    BenchResult result = {0};
    char name[64];
    snprintf(name, sizeof(name), "Mixed (%d%% Read, %d%% Write)", read_pct, 100 - read_pct);
    result.name = name;
    result.operations = count;
    
    LatencyCollector lc;
    lc_init(&lc, count);
    
    char key[64];
    int reads = 0, writes = 0;
    
    double start = get_time_us();
    
    for (int i = 0; i < count; i++) {
        int key_id = rand() % 50000;
        snprintf(key, sizeof(key), "mixed_key_%08d", key_id);
        
        bool is_read = (rand() % 100) < read_pct;
        
        double op_start = get_time_us();
        bool ok;
        if (is_read) {
            ok = send_request(sock, MSG_GET, key, NULL, 0);
            reads++;
        } else {
            ok = send_request(sock, MSG_PUT, key, NULL, value_size);
            writes++;
        }
        double op_end = get_time_us();
        
        if (ok) {
            lc_add(&lc, op_end - op_start);
        }
    }
    
    double end = get_time_us();
    
    result.duration_sec = (end - start) / 1000000.0;
    result.ops_per_sec = count / result.duration_sec;
    result.mb_per_sec = (writes * value_size) / 1024.0 / 1024.0 / result.duration_sec;
    result.latency = lc_calc(&lc);
    
    lc_free(&lc);
    return result;
}

// ============ Multi-threaded Benchmark ============

typedef struct {
    int thread_id;
    socket_t sock;
    int operations;
    int value_size;
    int read_pct;
    double duration_sec;
    int success;
    int failed;
} ThreadArgs;

static THREAD_FUNC worker_thread(void* arg) {
    ThreadArgs* args = (ThreadArgs*)arg;
    char key[64];
    
    double start = get_time_us();
    
    for (int i = 0; i < args->operations; i++) {
        int key_id = rand() % 100000;
        snprintf(key, sizeof(key), "mt_key_%d_%08d", args->thread_id, key_id);
        
        bool is_read = (rand() % 100) < args->read_pct;
        bool ok;
        
        if (is_read) {
            ok = send_request(args->sock, MSG_GET, key, NULL, 0);
        } else {
            ok = send_request(args->sock, MSG_PUT, key, NULL, args->value_size);
        }
        
        if (ok) args->success++;
        else args->failed++;
    }
    
    double end = get_time_us();
    args->duration_sec = (end - start) / 1000000.0;
    
    return THREAD_RETURN;
}

static void bench_multithreaded(int num_threads, int ops_per_thread, int value_size, int read_pct) {
    printf("\n╔════════════════════════════════════════════════════════════════╗\n");
    printf("║  MULTI-THREADED BENCHMARK: %d threads x %d ops                ║\n", num_threads, ops_per_thread);
    printf("╚════════════════════════════════════════════════════════════════╝\n");
    
    Thread* threads = (Thread*)malloc(num_threads * sizeof(Thread));
    bool* started = (bool*)calloc(num_threads, sizeof(bool));
    ThreadArgs* args = (ThreadArgs*)malloc(num_threads * sizeof(ThreadArgs));
    
    // Create connections and threads
    for (int i = 0; i < num_threads; i++) {
        args[i].thread_id = i;
        args[i].sock = connect_to_server();
        args[i].operations = ops_per_thread;
        args[i].value_size = value_size;
        args[i].read_pct = read_pct;
        args[i].success = 0;
        args[i].failed = 0;
        
        if (args[i].sock == INVALID_SOCK) {
            printf("Failed to connect thread %d\n", i);
            continue;
        }
        
        started[i] = thread_start(&threads[i], worker_thread, &args[i]) == 0;
    }
    
    // Wait for all threads
    for (int i = 0; i < num_threads; i++) {
        if (started[i]) thread_join(threads[i]);
    }
    
    // Aggregate results
    int total_success = 0, total_failed = 0;
    double max_duration = 0;
    
    for (int i = 0; i < num_threads; i++) {
        if (args[i].sock == INVALID_SOCK) continue;
        closesocket(args[i].sock);
        if (!started[i]) continue;
        
        total_success += args[i].success;
        total_failed += args[i].failed;
        if (args[i].duration_sec > max_duration) {
            max_duration = args[i].duration_sec;
        }
    }
    
    double total_ops = num_threads * ops_per_thread;
    double throughput = total_ops / max_duration;
    
    printf("\n┌────────────────────────────────────────────────────────────────┐\n");
    printf("│ Results:                                                       │\n");
    printf("│   Total Operations: %-10d (success: %d, failed: %d)       │\n", 
           (int)total_ops, total_success, total_failed);
    printf("│   Duration: %.2f seconds                                     │\n", max_duration);
    printf("│   Throughput: %.0f ops/sec                                   │\n", throughput);
    printf("│   Per-thread: %.0f ops/sec                                   │\n", throughput / num_threads);
    printf("└────────────────────────────────────────────────────────────────┘\n");
    
    free(threads);
    free(started);
    free(args);
}

// ============ Value Size Comparison ============

static void bench_value_sizes(socket_t sock, int count) {
    printf("\n╔════════════════════════════════════════════════════════════════╗\n");
    printf("║  VALUE SIZE COMPARISON                                          ║\n");
    printf("╚════════════════════════════════════════════════════════════════╝\n");
    
    printf("\n%-12s %12s %12s %12s %12s\n", "Value Size", "Ops/sec", "MB/sec", "Avg Lat(us)", "p99 Lat(us)");
    printf("────────────────────────────────────────────────────────────────────\n");
    
    for (int i = 0; i < VALUE_SIZES_COUNT; i++) {
        int size = VALUE_SIZES[i];
        BenchResult r = bench_sequential_write(sock, count, size);
        
        printf("%-12d %12.0f %12.2f %12.0f %12.0f\n",
               size, r.ops_per_sec, r.mb_per_sec, r.latency.avg, r.latency.p99);
    }
}

// ============ Main ============

int main(void) {
    printf("\n");
    printf("╔══════════════════════════════════════════════════════════════════╗\n");
    printf("║                                                                  ║\n");
    printf("║              NDB-C COMPREHENSIVE BENCHMARK SUITE                 ║\n");
    printf("║                                                                  ║\n");
    printf("╠══════════════════════════════════════════════════════════════════╣\n");
    printf("║  Target: %s:%-5d                                            ║\n", HOST, PORT);
    printf("╚══════════════════════════════════════════════════════════════════╝\n");
    
    // Initialize
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        printf("WSAStartup failed\n");
        return 1;
    }
#endif
    
    srand((unsigned)time(NULL));
    
    // Connect
    printf("\nConnecting to server...\n");
    socket_t sock = connect_to_server();
    if (sock == INVALID_SOCK) {
        printf("ERROR: Cannot connect to server!\n");
        printf("Start the server: .\\bin\\ndb_v3.exe -d ./bench_data -p 5555\n");
        return 1;
    }
    printf("Connected!\n");
    
    BenchResult results[10];
    int result_count = 0;
    
    // Run benchmarks
    printf("\n═══════════════════════════════════════════════════════════════════\n");
    printf("  RUNNING SINGLE-THREADED BENCHMARKS (10,000 operations each)\n");
    printf("═══════════════════════════════════════════════════════════════════\n");
    
    results[result_count] = bench_sequential_write(sock, 10000, 256);
    print_result(&results[result_count++]);
    
    results[result_count] = bench_random_write(sock, 10000, 256, 50000);
    print_result(&results[result_count++]);
    
    results[result_count] = bench_sequential_read(sock, 10000);
    print_result(&results[result_count++]);
    
    results[result_count] = bench_random_read(sock, 10000, 50000);
    print_result(&results[result_count++]);
    
    results[result_count] = bench_mixed_workload(sock, 10000, 256, 70);
    print_result(&results[result_count++]);
    
    results[result_count] = bench_mixed_workload(sock, 10000, 256, 50);
    print_result(&results[result_count++]);
    
    // Value size comparison
    bench_value_sizes(sock, 5000);
    
    closesocket(sock);
    
    // Multi-threaded benchmarks
    printf("\n═══════════════════════════════════════════════════════════════════\n");
    printf("  RUNNING MULTI-THREADED BENCHMARKS\n");
    printf("═══════════════════════════════════════════════════════════════════\n");
    
    bench_multithreaded(4, 5000, 256, 70);
    bench_multithreaded(8, 5000, 256, 70);
    bench_multithreaded(16, 2500, 256, 70);
    
    // Summary
    printf("\n╔══════════════════════════════════════════════════════════════════╗\n");
    printf("║                        BENCHMARK SUMMARY                         ║\n");
    printf("╠══════════════════════════════════════════════════════════════════╣\n");
    printf("║ %-30s %12s %12s %12s ║\n", "Test", "Ops/sec", "p99(us)", "Avg(us)");
    printf("╠══════════════════════════════════════════════════════════════════╣\n");
    
    for (int i = 0; i < result_count; i++) {
        printf("║ %-30s %12.0f %12.0f %12.0f ║\n",
               results[i].name, results[i].ops_per_sec,
               results[i].latency.p99, results[i].latency.avg);
    }
    
    printf("╚══════════════════════════════════════════════════════════════════╝\n");
    
    printf("\nBenchmark complete!\n");
    
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
