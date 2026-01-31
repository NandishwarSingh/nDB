/**
 * stress_breaker.c - NDB-C Ultimate Stress Test
 * 
 * Ramps up load until the server CRASHES
 * Measures p50, p95, p99, max latency at each level
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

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
#include <arpa/inet.h>
#include <unistd.h>
#include <pthread.h>
typedef int socket_t;
#define INVALID_SOCK -1
#define closesocket close
#endif

// Configuration
#define HOST "127.0.0.1"
#define PORT 5555
#define MAX_THREADS 500
#define REQUESTS_PER_ROUND 1000

// Protocol
#define MSG_PUT 3
#define MSG_GET 4

// Latency storage
static double* g_latencies = NULL;
static volatile LONG g_latency_count = 0;
static CRITICAL_SECTION g_latency_lock;

// Counters
static volatile LONG g_success = 0;
static volatile LONG g_failed = 0;
static volatile LONG g_done = 0;

static LARGE_INTEGER g_freq;

static double get_time_ms(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / g_freq.QuadPart;
}

static void add_latency(double lat) {
    EnterCriticalSection(&g_latency_lock);
    if (g_latency_count < 1000000) {
        g_latencies[g_latency_count++] = lat;
    }
    LeaveCriticalSection(&g_latency_lock);
}

static int cmp_double(const void* a, const void* b) {
    double da = *(const double*)a;
    double db = *(const double*)b;
    return (da > db) - (da < db);
}

static void calc_percentiles(double* p50, double* p95, double* p99, double* max) {
    if (g_latency_count == 0) {
        *p50 = *p95 = *p99 = *max = 0;
        return;
    }
    qsort(g_latencies, g_latency_count, sizeof(double), cmp_double);
    *p50 = g_latencies[g_latency_count * 50 / 100];
    *p95 = g_latencies[g_latency_count * 95 / 100];
    *p99 = g_latencies[g_latency_count * 99 / 100];
    *max = g_latencies[g_latency_count - 1];
}

static socket_t connect_to_server(void) {
    socket_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCK) return INVALID_SOCK;
    
    int flag = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (char*)&flag, sizeof(flag));
    
    // Set timeout
    DWORD timeout = 5000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (char*)&timeout, sizeof(timeout));
    
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = inet_addr(HOST);
    
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        closesocket(sock);
        return INVALID_SOCK;
    }
    return sock;
}

static bool is_server_alive(void) {
    socket_t sock = connect_to_server();
    if (sock == INVALID_SOCK) return false;
    closesocket(sock);
    return true;
}

static bool do_request(socket_t sock, bool is_put, int id) {
    char payload[256];
    int len;
    
    if (is_put) {
        len = snprintf(payload, sizeof(payload), 
                      "{\"key\":\"k%d\",\"value\":\"v%lld\"}", 
                      id, (long long)GetTickCount64());
    } else {
        len = snprintf(payload, sizeof(payload), "{\"key\":\"k%d\"}", id);
    }
    
    unsigned char header[5];
    header[0] = is_put ? MSG_PUT : MSG_GET;
    header[1] = (len >> 24) & 0xFF;
    header[2] = (len >> 16) & 0xFF;
    header[3] = (len >> 8) & 0xFF;
    header[4] = len & 0xFF;
    
    if (send(sock, (char*)header, 5, 0) != 5) return false;
    if (send(sock, payload, len, 0) != len) return false;
    
    // Recv response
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
    
    bool rejected = (strstr(buf, "503") != NULL);
    free(buf);
    return !rejected;
}

typedef struct {
    socket_t sock;
    int requests;
} WorkerArgs;

static unsigned __stdcall worker_thread(void* arg) {
    WorkerArgs* args = (WorkerArgs*)arg;
    
    for (int i = 0; i < args->requests; i++) {
        int id = rand() % 50000;
        bool is_put = (rand() % 10) >= 7;  // 30% writes
        
        double start = get_time_ms();
        bool ok = do_request(args->sock, is_put, id);
        double elapsed = get_time_ms() - start;
        
        if (ok) {
            InterlockedIncrement(&g_success);
            add_latency(elapsed);
        } else {
            InterlockedIncrement(&g_failed);
        }
        InterlockedIncrement(&g_done);
    }
    
    free(args);
    return 0;
}

static void run_round(int num_threads, int reqs_per_thread) {
    // Reset counters
    g_success = 0;
    g_failed = 0;
    g_done = 0;
    g_latency_count = 0;
    
    // Create connections
    socket_t* sockets = (socket_t*)malloc(num_threads * sizeof(socket_t));
    HANDLE* threads = (HANDLE*)malloc(num_threads * sizeof(HANDLE));
    int connected = 0;
    
    for (int i = 0; i < num_threads; i++) {
        sockets[i] = connect_to_server();
        if (sockets[i] != INVALID_SOCK) connected++;
    }
    
    if (connected == 0) {
        printf("   Cannot connect any threads!\n");
        free(sockets);
        free(threads);
        return;
    }
    
    double start = get_time_ms();
    
    // Start threads
    int started = 0;
    for (int i = 0; i < num_threads; i++) {
        if (sockets[i] == INVALID_SOCK) continue;
        
        WorkerArgs* args = (WorkerArgs*)malloc(sizeof(WorkerArgs));
        args->sock = sockets[i];
        args->requests = reqs_per_thread;
        
        threads[started] = (HANDLE)_beginthreadex(NULL, 0, worker_thread, args, 0, NULL);
        started++;
    }
    
    // Wait for completion
    int total_reqs = started * reqs_per_thread;
    while (g_done < total_reqs) {
        Sleep(50);
    }
    
    double elapsed = get_time_ms() - start;
    
    // Wait for all threads
    WaitForMultipleObjects(started, threads, TRUE, 5000);
    
    // Cleanup
    for (int i = 0; i < started; i++) {
        CloseHandle(threads[i]);
    }
    for (int i = 0; i < num_threads; i++) {
        if (sockets[i] != INVALID_SOCK) closesocket(sockets[i]);
    }
    free(threads);
    free(sockets);
    
    // Calculate results
    double p50, p95, p99, max;
    calc_percentiles(&p50, &p95, &p99, &max);
    double throughput = (double)g_success / (elapsed / 1000.0);
    double fail_rate = 100.0 * g_failed / (g_success + g_failed);
    
    printf("   Connections: %d | Requests: %ld ok, %ld fail (%.1f%%)\n", 
           connected, g_success, g_failed, fail_rate);
    printf("   Throughput: %.0f req/s | Time: %.0f ms\n", throughput, elapsed);
    printf("   Latency (ms): p50=%.2f p95=%.2f p99=%.2f max=%.2f\n", 
           p50, p95, p99, max);
}

int main(void) {
    printf("============================================\n");
    printf("   NDB-C STRESS BREAKER - CRASH TEST\n");
    printf("============================================\n");
    printf("Target: %s:%d\n", HOST, PORT);
    printf("Ramping up until server CRASHES\n\n");
    
    // Initialize
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        printf("WSAStartup failed\n");
        return 1;
    }
    
    QueryPerformanceFrequency(&g_freq);
    InitializeCriticalSection(&g_latency_lock);
    g_latencies = (double*)malloc(1000000 * sizeof(double));
    srand((unsigned)GetTickCount());
    
    // Check server
    if (!is_server_alive()) {
        printf("ERROR: Server not running!\n");
        printf("Start: .\\bin\\ndb_v2.exe -d ./stress_data -p 5555\n");
        return 1;
    }
    printf("Server is ALIVE. Let the destruction begin!\n\n");
    
    // Seed data
    printf("Seeding 10000 keys...\n");
    socket_t seed_sock = connect_to_server();
    if (seed_sock != INVALID_SOCK) {
        for (int i = 0; i < 10000; i++) {
            do_request(seed_sock, true, i);
        }
        closesocket(seed_sock);
    }
    printf("Done.\n\n");
    
    // Ramp up until crash
    int threads = 10;
    int round = 1;
    
    while (1) {
        printf("=== Round %d: %d threads x %d requests ===\n", 
               round, threads, REQUESTS_PER_ROUND);
        
        run_round(threads, REQUESTS_PER_ROUND);
        
        // Check if server is still alive
        if (!is_server_alive()) {
            printf("\n");
            printf("!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n");
            printf("   SERVER CRASHED at %d threads!\n", threads);
            printf("!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n");
            break;
        }
        
        printf("\n");
        
        // Increase load
        if (threads < 50) {
            threads += 10;
        } else if (threads < 200) {
            threads += 25;
        } else {
            threads += 50;
        }
        
        if (threads > MAX_THREADS) {
            printf("Reached max threads (%d) - server survived!\n", MAX_THREADS);
            break;
        }
        
        round++;
        Sleep(500);  // Brief pause between rounds
    }
    
    free(g_latencies);
    DeleteCriticalSection(&g_latency_lock);
    WSACleanup();
    
    return 0;
}
