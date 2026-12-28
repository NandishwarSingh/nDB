/**
 * Ndb-C Metrics Implementation
 * Server-side latency instrumentation with histogram-based percentiles
 */

#include "metrics.h"
#include "platform.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
static LARGE_INTEGER g_freq;
static bool g_freq_init = false;
#else
#include <sys/time.h>
#endif

// Get high-resolution time in microseconds
uint64_t get_time_us(void) {
#ifdef _WIN32
    if (!g_freq_init) {
        QueryPerformanceFrequency(&g_freq);
        g_freq_init = true;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)(now.QuadPart * 1000000 / g_freq.QuadPart);
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000 + tv.tv_usec;
#endif
}

// Initialize histogram
void histogram_init(LatencyHistogram* h) {
    memset(h, 0, sizeof(LatencyHistogram));
    h->min_us = UINT64_MAX;
#ifdef _WIN32
    InitializeSRWLock(&h->lock);
#else
    pthread_rwlock_init(&h->lock, NULL);
#endif
}

// Get bucket index for a latency value (log2-based)
static int get_bucket_index(uint64_t latency_us) {
    if (latency_us == 0) return 0;
    
    // Find highest set bit (log2)
    int index = 0;
    uint64_t v = latency_us;
    while (v >>= 1) index++;
    
    // Cap at max bucket
    if (index >= HISTOGRAM_BUCKETS) {
        index = HISTOGRAM_BUCKETS - 1;
    }
    return index;
}

// Record a latency sample (thread-safe)
void histogram_record(LatencyHistogram* h, uint64_t latency_us) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&h->lock);
#else
    pthread_rwlock_wrlock(&h->lock);
#endif

    int bucket = get_bucket_index(latency_us);
    h->buckets[bucket]++;
    h->count++;
    h->sum_us += latency_us;
    
    if (latency_us < h->min_us) h->min_us = latency_us;
    if (latency_us > h->max_us) h->max_us = latency_us;

#ifdef _WIN32
    ReleaseSRWLockExclusive(&h->lock);
#else
    pthread_rwlock_unlock(&h->lock);
#endif
}

// Calculate percentile (returns microseconds)
double histogram_percentile(LatencyHistogram* h, double pct) {
    if (h->count == 0) return 0.0;

#ifdef _WIN32
    AcquireSRWLockShared(&h->lock);
#else
    pthread_rwlock_rdlock(&h->lock);
#endif

    uint64_t threshold = (uint64_t)(h->count * pct / 100.0);
    uint64_t cumulative = 0;
    double result = 0.0;
    
    for (int i = 0; i < HISTOGRAM_BUCKETS; i++) {
        cumulative += h->buckets[i];
        if (cumulative >= threshold) {
            // Return the upper bound of this bucket
            // Bucket i represents values from 2^(i-1) to 2^i microseconds
            result = (double)(1ULL << i);
            break;
        }
    }

#ifdef _WIN32
    ReleaseSRWLockShared(&h->lock);
#else
    pthread_rwlock_unlock(&h->lock);
#endif

    return result;
}

// Reset histogram
void histogram_reset(LatencyHistogram* h) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&h->lock);
#else
    pthread_rwlock_wrlock(&h->lock);
#endif

    memset(h->buckets, 0, sizeof(h->buckets));
    h->count = 0;
    h->sum_us = 0;
    h->min_us = UINT64_MAX;
    h->max_us = 0;

#ifdef _WIN32
    ReleaseSRWLockExclusive(&h->lock);
#else
    pthread_rwlock_unlock(&h->lock);
#endif
}

// Get histogram stats as JSON string
char* histogram_to_json(LatencyHistogram* h, const char* name) {
    char* buf = (char*)malloc(1024);
    if (!buf) return NULL;

#ifdef _WIN32
    AcquireSRWLockShared(&h->lock);
#else
    pthread_rwlock_rdlock(&h->lock);
#endif

    double avg = h->count > 0 ? (double)h->sum_us / h->count : 0;
    double p50 = histogram_percentile(h, 50);
    double p95 = histogram_percentile(h, 95);
    double p99 = histogram_percentile(h, 99);
    double p999 = histogram_percentile(h, 99.9);

#ifdef _WIN32
    ReleaseSRWLockShared(&h->lock);
#else
    pthread_rwlock_unlock(&h->lock);
#endif
    
    snprintf(buf, 1024,
        "\"%s\": {"
        "\"count\": %llu, "
        "\"avg_us\": %.2f, "
        "\"min_us\": %llu, "
        "\"max_us\": %llu, "
        "\"p50_us\": %.0f, "
        "\"p95_us\": %.0f, "
        "\"p99_us\": %.0f, "
        "\"p999_us\": %.0f"
        "}",
        name,
        (unsigned long long)h->count,
        avg,
        h->min_us == UINT64_MAX ? 0ULL : (unsigned long long)h->min_us,
        (unsigned long long)h->max_us,
        p50, p95, p99, p999);
    
    return buf;
}

// Initialize server metrics
void metrics_init(ServerMetrics* m) {
    memset(m, 0, sizeof(ServerMetrics));
    histogram_init(&m->get_latency);
    histogram_init(&m->put_latency);
    histogram_init(&m->delete_latency);
}

// Get all metrics as JSON string
char* metrics_to_json(ServerMetrics* m) {
    char* buf = (char*)malloc(4096);
    if (!buf) return NULL;
    
    char* get_json = histogram_to_json(&m->get_latency, "get_latency");
    char* put_json = histogram_to_json(&m->put_latency, "put_latency");
    char* del_json = histogram_to_json(&m->delete_latency, "delete_latency");
    
    snprintf(buf, 4096,
        "{"
        "%s, "
        "%s, "
        "%s, "
        "\"counters\": {"
        "\"total_gets\": %llu, "
        "\"total_puts\": %llu, "
        "\"total_deletes\": %llu, "
        "\"get_hits\": %llu, "
        "\"get_misses\": %llu"
        "}"
        "}",
        get_json ? get_json : "",
        put_json ? put_json : "",
        del_json ? del_json : "",
        (unsigned long long)atomic_u64_get(&m->total_gets),
        (unsigned long long)atomic_u64_get(&m->total_puts),
        (unsigned long long)atomic_u64_get(&m->total_deletes),
        (unsigned long long)atomic_u64_get(&m->get_hits),
        (unsigned long long)atomic_u64_get(&m->get_misses));
    
    free(get_json);
    free(put_json);
    free(del_json);
    
    return buf;
}
