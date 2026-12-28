/**
 * Ndb-C Platform Header
 * The few OS calls that differ between Windows and POSIX: atomic counters,
 * threads, sleeping and a monotonic clock.
 */

#ifndef PLATFORM_H
#define PLATFORM_H

#ifdef _WIN32
// A file that also uses sockets has to include winsock2.h before this
#include <windows.h>
#include <process.h>
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
#endif
#include <stdint.h>

// --- Atomic counters ---

typedef volatile long AtomicCounter;

// Both return the new value
static inline long atomic_counter_inc(AtomicCounter* counter) {
#ifdef _WIN32
    return InterlockedIncrement(counter);
#else
    return __atomic_add_fetch(counter, 1, __ATOMIC_SEQ_CST);
#endif
}

static inline long atomic_counter_dec(AtomicCounter* counter) {
#ifdef _WIN32
    return InterlockedDecrement(counter);
#else
    return __atomic_sub_fetch(counter, 1, __ATOMIC_SEQ_CST);
#endif
}

static inline long atomic_counter_get(AtomicCounter* counter) {
#ifdef _WIN32
    return InterlockedCompareExchange(counter, 0, 0);
#else
    return __atomic_load_n(counter, __ATOMIC_SEQ_CST);
#endif
}

static inline void atomic_counter_set(AtomicCounter* counter, long value) {
#ifdef _WIN32
    InterlockedExchange(counter, value);
#else
    __atomic_store_n(counter, value, __ATOMIC_SEQ_CST);
#endif
}

// For the server's metrics, which outgrow a long on Windows
static inline void atomic_u64_inc(uint64_t* counter) {
#ifdef _WIN32
    InterlockedIncrement64((volatile LONG64*)counter);
#else
    __atomic_add_fetch(counter, 1, __ATOMIC_RELAXED);
#endif
}

static inline uint64_t atomic_u64_get(uint64_t* counter) {
#ifdef _WIN32
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64*)counter, 0, 0);
#else
    return __atomic_load_n(counter, __ATOMIC_RELAXED);
#endif
}

// --- Threads ---

#ifdef _WIN32
typedef HANDLE Thread;
#define THREAD_FUNC unsigned __stdcall
#define THREAD_RETURN 0
typedef unsigned (__stdcall *ThreadFunc)(void*);
#else
typedef pthread_t Thread;
#define THREAD_FUNC void*
#define THREAD_RETURN NULL
typedef void* (*ThreadFunc)(void*);
#endif

// Returns 0 on success
static inline int thread_start(Thread* thread, ThreadFunc func, void* arg) {
#ifdef _WIN32
    *thread = (HANDLE)_beginthreadex(NULL, 0, func, arg, 0, NULL);
    return *thread ? 0 : -1;
#else
    return pthread_create(thread, NULL, func, arg);
#endif
}

static inline void thread_join(Thread thread) {
#ifdef _WIN32
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
}

// --- Time ---

static inline void sleep_ms(unsigned int ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec left = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&left, &left) != 0 && errno == EINTR) { }
#endif
}

// Microseconds from a clock that never goes backwards, for measuring durations
static inline double monotonic_us(void) {
#ifdef _WIN32
    LARGE_INTEGER now, freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000000.0 / (double)freq.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1000000.0 + (double)now.tv_nsec / 1000.0;
#endif
}

#endif // PLATFORM_H
