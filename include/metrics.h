/**
 * Ndb-C Metrics - Server-Side Latency Instrumentation
 * Fixed-bucket histogram for p50/p95/p99/p999 percentile tracking
 */

#ifndef METRICS_H
#define METRICS_H

#include <stdint.h>
#include <stdbool.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

// Number of histogram buckets (log2-based: 0-1us, 1-2us, 2-4us, ..., 32ms+)
#define HISTOGRAM_BUCKETS 32

// Latency histogram for tracking operation timing
typedef struct {
    uint64_t buckets[HISTOGRAM_BUCKETS];
    uint64_t count;
    uint64_t sum_us;
    uint64_t min_us;
    uint64_t max_us;
#ifdef _WIN32
    SRWLOCK lock;
#else
    pthread_rwlock_t lock;
#endif
} LatencyHistogram;

// Operation metrics
typedef struct {
    LatencyHistogram get_latency;
    LatencyHistogram put_latency;
    LatencyHistogram delete_latency;
    uint64_t total_gets;
    uint64_t total_puts;
    uint64_t total_deletes;
    uint64_t get_hits;
    uint64_t get_misses;
} ServerMetrics;

// Initialize a histogram
void histogram_init(LatencyHistogram* h);

// Record a latency sample (thread-safe)
void histogram_record(LatencyHistogram* h, uint64_t latency_us);

// Calculate percentile (returns microseconds)
double histogram_percentile(LatencyHistogram* h, double pct);

// Reset histogram
void histogram_reset(LatencyHistogram* h);

// Get histogram stats as JSON string (caller must free)
char* histogram_to_json(LatencyHistogram* h, const char* name);

// Initialize global server metrics
void metrics_init(ServerMetrics* m);

// Get all metrics as JSON string (caller must free)
char* metrics_to_json(ServerMetrics* m);

// High-resolution timer
uint64_t get_time_us(void);

#endif // METRICS_H
