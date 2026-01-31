/**
 * Ndb-C Compaction Worker Header
 * Background compaction with rate limiting
 */

#ifndef COMPACTION_H
#define COMPACTION_H

#include "storage.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

// Compaction state
typedef enum {
    COMPACTION_IDLE = 0,
    COMPACTION_PENDING = 1,
    COMPACTION_RUNNING = 2
} CompactionState;

// Compaction worker context
typedef struct CompactionWorker {
    struct LSMEngine* lsm;
    volatile CompactionState state;
    volatile bool shutdown;
    
#ifdef _WIN32
    HANDLE thread;
    HANDLE event;        // Signaled when compaction needed
    CRITICAL_SECTION state_lock;
#else
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
#endif

    // Statistics
    uint64_t compactions_completed;
    uint64_t bytes_compacted;
    uint64_t last_compaction_duration_ms;
} CompactionWorker;

// Create and start background compaction worker
CompactionWorker* compaction_worker_create(struct LSMEngine* lsm);

// Signal that compaction may be needed
void compaction_worker_signal(CompactionWorker* worker);

// Shutdown and destroy compaction worker
void compaction_worker_destroy(CompactionWorker* worker);

// Get current compaction state
CompactionState compaction_worker_get_state(CompactionWorker* worker);

#endif // COMPACTION_H
