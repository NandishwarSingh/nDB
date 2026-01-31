/**
 * Ndb-C Background Compaction Worker Implementation
 * Isolates compaction from the write path with rate-limited background processing
 */

#include "compaction.h"
#include "metrics.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <process.h>
#endif

// Rate limit: sleep between compaction checks (ms)
#define COMPACTION_CHECK_INTERVAL_MS 100
#define COMPACTION_COOLDOWN_MS 1000

#ifdef _WIN32
static unsigned __stdcall compaction_thread_func(void* arg) {
#else
static void* compaction_thread_func(void* arg) {
#endif
    CompactionWorker* worker = (CompactionWorker*)arg;
    
    LOG_INFO("Background compaction worker started");
    
    while (!worker->shutdown) {
#ifdef _WIN32
        // Wait for signal or timeout
        DWORD result = WaitForSingleObject(worker->event, COMPACTION_CHECK_INTERVAL_MS);
        
        if (worker->shutdown) break;
        
        if (result == WAIT_OBJECT_0 || worker->state == COMPACTION_PENDING) {
            // Reset event
            ResetEvent(worker->event);
#else
        pthread_mutex_lock(&worker->mutex);
        
        // Wait with timeout
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += COMPACTION_CHECK_INTERVAL_MS * 1000000;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000;
        }
        
        pthread_cond_timedwait(&worker->cond, &worker->mutex, &ts);
        pthread_mutex_unlock(&worker->mutex);
        
        if (worker->shutdown) break;
        
        if (worker->state == COMPACTION_PENDING) {
#endif
            // Check if compaction is actually needed
            if (worker->lsm && 
                worker->lsm->sstable_count > worker->lsm->max_sstables) {
                
                // Update state
#ifdef _WIN32
                EnterCriticalSection(&worker->state_lock);
#else
                pthread_mutex_lock(&worker->mutex);
#endif
                worker->state = COMPACTION_RUNNING;
#ifdef _WIN32
                LeaveCriticalSection(&worker->state_lock);
#else
                pthread_mutex_unlock(&worker->mutex);
#endif
                
                LOG_INFO("Background compaction starting (%d SSTables)", 
                         worker->lsm->sstable_count);
                
                uint64_t start_time = get_time_us();
                
                // Perform compaction
                int result = lsm_compact(worker->lsm);
                
                uint64_t duration_ms = (get_time_us() - start_time) / 1000;
                worker->last_compaction_duration_ms = duration_ms;
                
                if (result == 0) {
                    worker->compactions_completed++;
                    LOG_INFO("Background compaction completed in %llu ms", 
                             (unsigned long long)duration_ms);
                } else {
                    LOG_ERROR("Background compaction failed with error %d", result);
                }
                
                // Cooldown to avoid back-to-back compactions
#ifdef _WIN32
                Sleep(COMPACTION_COOLDOWN_MS);
#else
                usleep(COMPACTION_COOLDOWN_MS * 1000);
#endif
            }
            
            // Back to idle
#ifdef _WIN32
            EnterCriticalSection(&worker->state_lock);
#else
            pthread_mutex_lock(&worker->mutex);
#endif
            worker->state = COMPACTION_IDLE;
#ifdef _WIN32
            LeaveCriticalSection(&worker->state_lock);
#else
            pthread_mutex_unlock(&worker->mutex);
#endif
        }
    }
    
    LOG_INFO("Background compaction worker stopped");
    
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

CompactionWorker* compaction_worker_create(struct LSMEngine* lsm) {
    CompactionWorker* worker = (CompactionWorker*)calloc(1, sizeof(CompactionWorker));
    if (!worker) return NULL;
    
    worker->lsm = lsm;
    worker->state = COMPACTION_IDLE;
    worker->shutdown = false;
    
#ifdef _WIN32
    InitializeCriticalSection(&worker->state_lock);
    worker->event = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!worker->event) {
        DeleteCriticalSection(&worker->state_lock);
        free(worker);
        return NULL;
    }
    
    worker->thread = (HANDLE)_beginthreadex(NULL, 0, compaction_thread_func, 
                                             worker, 0, NULL);
    if (!worker->thread) {
        CloseHandle(worker->event);
        DeleteCriticalSection(&worker->state_lock);
        free(worker);
        return NULL;
    }
#else
    pthread_mutex_init(&worker->mutex, NULL);
    pthread_cond_init(&worker->cond, NULL);
    
    if (pthread_create(&worker->thread, NULL, compaction_thread_func, worker) != 0) {
        pthread_mutex_destroy(&worker->mutex);
        pthread_cond_destroy(&worker->cond);
        free(worker);
        return NULL;
    }
#endif
    
    return worker;
}

void compaction_worker_signal(CompactionWorker* worker) {
    if (!worker || worker->shutdown) return;
    
#ifdef _WIN32
    EnterCriticalSection(&worker->state_lock);
    if (worker->state == COMPACTION_IDLE) {
        worker->state = COMPACTION_PENDING;
    }
    LeaveCriticalSection(&worker->state_lock);
    SetEvent(worker->event);
#else
    pthread_mutex_lock(&worker->mutex);
    if (worker->state == COMPACTION_IDLE) {
        worker->state = COMPACTION_PENDING;
    }
    pthread_cond_signal(&worker->cond);
    pthread_mutex_unlock(&worker->mutex);
#endif
}

void compaction_worker_destroy(CompactionWorker* worker) {
    if (!worker) return;
    
    worker->shutdown = true;
    
#ifdef _WIN32
    SetEvent(worker->event);
    WaitForSingleObject(worker->thread, 5000);
    CloseHandle(worker->thread);
    CloseHandle(worker->event);
    DeleteCriticalSection(&worker->state_lock);
#else
    pthread_cond_signal(&worker->cond);
    pthread_join(worker->thread, NULL);
    pthread_mutex_destroy(&worker->mutex);
    pthread_cond_destroy(&worker->cond);
#endif
    
    free(worker);
}

CompactionState compaction_worker_get_state(CompactionWorker* worker) {
    if (!worker) return COMPACTION_IDLE;
    
    CompactionState state;
    
#ifdef _WIN32
    EnterCriticalSection(&worker->state_lock);
    state = worker->state;
    LeaveCriticalSection(&worker->state_lock);
#else
    pthread_mutex_lock(&worker->mutex);
    state = worker->state;
    pthread_mutex_unlock(&worker->mutex);
#endif
    
    return state;
}
