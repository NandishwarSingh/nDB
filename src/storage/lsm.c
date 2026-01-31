/**
 * Ndb-C LSM Engine Implementation
 * Integrates MemTable, WAL, and SSTables into a cohesive storage engine
 */

#include "storage.h"
#include "compaction.h"
#include "util.h"
#include "metrics.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <dirent.h>
#endif

// Default configuration
#define DEFAULT_MEMTABLE_SIZE (4 * 1024 * 1024)  // 4MB
#define DEFAULT_MAX_SSTABLES 10
#define SSTABLE_INITIAL_CAPACITY 16

// Generate SSTable filename
static char* generate_sstable_path(const char* data_dir, uint64_t lsn) {
    char* path = (char*)malloc(1024);
    if (path) {
        snprintf(path, 1024, "%s/sstable_%08llu.ndb", data_dir, 
                 (unsigned long long)lsn);
    }
    return path;
}

// Load existing SSTables from data directory
static int load_existing_sstables(LSMEngine* lsm) {
    int count = 0;
    char** files = list_files(lsm->data_dir, "*.ndb", &count);
    
    if (!files || count == 0) {
        if (files) free_file_list(files, count);
        return 0;
    }
    
    // Sort files by name (which includes LSN, so oldest first)
    // Simple bubble sort for small number of files
    for (int i = 0; i < count - 1; i++) {
        for (int j = 0; j < count - i - 1; j++) {
            if (strcmp(files[j], files[j + 1]) > 0) {
                char* temp = files[j];
                files[j] = files[j + 1];
                files[j + 1] = temp;
            }
        }
    }
    
    // Open each SSTable (newest first in array)
    for (int i = count - 1; i >= 0; i--) {
        SSTableReader* reader = sstable_open(files[i]);
        if (reader) {
            if (lsm->sstable_count >= lsm->sstable_capacity) {
                int new_cap = lsm->sstable_capacity * 2;
                SSTableReader** new_tables = (SSTableReader**)realloc(
                    lsm->sstables, new_cap * sizeof(SSTableReader*));
                if (!new_tables) {
                    sstable_close(reader);
                    continue;
                }
                lsm->sstables = new_tables;
                lsm->sstable_capacity = new_cap;
            }
            
            lsm->sstables[lsm->sstable_count++] = reader;
            LOG_INFO("Loaded SSTable: %s (%llu entries)", 
                     files[i], (unsigned long long)reader->entry_count);
        }
    }
    
    free_file_list(files, count);
    return lsm->sstable_count;
}

// Legacy API - uses default settings (SYNC_NONE, no background compaction)
LSMEngine* lsm_create(const char* data_dir, size_t memtable_size, int max_sstables) {
    LSMOptions opts = {
        .data_dir = data_dir,
        .memtable_size = memtable_size,
        .max_sstables = max_sstables,
        .durability_mode = SYNC_NONE,
        .background_compaction = 0
    };
    return lsm_create_with_options(&opts);
}

// New API with full configuration options
LSMEngine* lsm_create_with_options(LSMOptions* opts) {
    if (!opts || !opts->data_dir) return NULL;
    
    LSMEngine* lsm = (LSMEngine*)calloc(1, sizeof(LSMEngine));
    if (!lsm) return NULL;
    
    lsm->data_dir = str_dup(opts->data_dir);
    if (!lsm->data_dir) {
        free(lsm);
        return NULL;
    }
    
    // Ensure data directory exists
    if (ensure_directory(opts->data_dir) != 0) {
        free(lsm->data_dir);
        free(lsm);
        return NULL;
    }
    
    // Set configuration
    lsm->memtable_size_limit = opts->memtable_size > 0 ? opts->memtable_size : DEFAULT_MEMTABLE_SIZE;
    lsm->max_sstables = opts->max_sstables > 0 ? opts->max_sstables : DEFAULT_MAX_SSTABLES;
    lsm->durability_mode = opts->durability_mode;
    lsm->compaction_threshold = opts->compaction_threshold > 0 ? opts->compaction_threshold : 0.8f;
    
    // Initialize stall stats
    memset(&lsm->stall_stats, 0, sizeof(StallStats));
    
    // Initialize synchronization primitives
#ifdef _WIN32
    InitializeCriticalSection(&lsm->lock);
    InitializeSRWLock(&lsm->rwlock);
    InitializeConditionVariable(&lsm->flush_complete);
#else
    pthread_mutex_init(&lsm->lock, NULL);
    pthread_rwlock_init(&lsm->rwlock, NULL);
    pthread_cond_init(&lsm->flush_complete, NULL);
#endif
    
    // Create WAL
    char wal_path[1024];
    snprintf(wal_path, sizeof(wal_path), "%s/wal.ndb", opts->data_dir);
    
    if (file_exists(wal_path)) {
        lsm->wal = wal_open(wal_path);
    } else {
        lsm->wal = wal_create(wal_path);
    }
    
    if (!lsm->wal) {
        LOG_ERROR("Failed to create/open WAL");
        lsm_destroy(lsm);
        return NULL;
    }
    
    // Create active MemTable
    lsm->active_memtable = memtable_create(lsm->memtable_size_limit);
    if (!lsm->active_memtable) {
        LOG_ERROR("Failed to create MemTable");
        lsm_destroy(lsm);
        return NULL;
    }
    
    // Initialize SSTable array
    lsm->sstable_capacity = SSTABLE_INITIAL_CAPACITY;
    lsm->sstables = (SSTableReader**)calloc(lsm->sstable_capacity, sizeof(SSTableReader*));
    if (!lsm->sstables) {
        lsm_destroy(lsm);
        return NULL;
    }
    
    // Load existing SSTables
    load_existing_sstables(lsm);
    
    // Recover from WAL
    int recovered = wal_recover(lsm->wal, lsm->active_memtable);
    if (recovered > 0) {
        LOG_INFO("Recovered %d entries from WAL", recovered);
        lsm->current_lsn = lsm->wal->current_lsn;
    }
    
    // Start background compaction worker if enabled
    if (opts->background_compaction) {
        lsm->compaction_worker = compaction_worker_create(lsm);
        if (!lsm->compaction_worker) {
            LOG_WARN("Failed to create background compaction worker");
        } else {
            LOG_INFO("Background compaction worker started");
        }
    }
    
    const char* sync_mode_str = lsm->durability_mode == SYNC_PER_WRITE ? "per-write" :
                                 lsm->durability_mode == SYNC_BATCHED ? "batched" : "none";
    LOG_INFO("LSM Engine initialized: dir=%s, memtable_limit=%zu, max_sstables=%d, sync=%s, bg_compact=%d",
             opts->data_dir, lsm->memtable_size_limit, lsm->max_sstables, sync_mode_str,
             opts->background_compaction);
    
    return lsm;
}

void lsm_destroy(LSMEngine* lsm) {
    if (!lsm) return;
    
    // Stop background compaction worker first
    if (lsm->compaction_worker) {
        compaction_worker_destroy(lsm->compaction_worker);
        lsm->compaction_worker = NULL;
    }
    
    // Close WAL
    if (lsm->wal) {
        wal_close(lsm->wal);
    }
    
    // Destroy memtables
    if (lsm->active_memtable) {
        memtable_destroy(lsm->active_memtable);
    }
    if (lsm->immutable_memtable) {
        memtable_destroy(lsm->immutable_memtable);
    }
    if (lsm->flushing_memtable) {
        memtable_destroy(lsm->flushing_memtable);
    }
    
    // Close SSTables
    for (int i = 0; i < lsm->sstable_count; i++) {
        if (lsm->sstables[i]) {
            sstable_close(lsm->sstables[i]);
        }
    }
    free(lsm->sstables);
    
    // Destroy synchronization primitives
#ifdef _WIN32
    DeleteCriticalSection(&lsm->lock);
    // Note: CONDITION_VARIABLE doesn't need cleanup on Windows
#else
    pthread_mutex_destroy(&lsm->lock);
    pthread_rwlock_destroy(&lsm->rwlock);
    pthread_cond_destroy(&lsm->flush_complete);
#endif
    
    free(lsm->data_dir);
    free(lsm);
}

int lsm_put(LSMEngine* lsm, const char* key, size_t key_len,
            const void* value, size_t value_len) {
    if (!lsm || !key) return -1;
    
    uint64_t stall_start = 0;
    bool did_stall = false;
    
#ifdef _WIN32
    EnterCriticalSection(&lsm->lock);
    
    // Check if we need to stall: active memtable full AND immutable still pending
    while (lsm->active_memtable->size_bytes >= lsm->memtable_size_limit &&
           lsm->immutable_memtable != NULL) {
        // Stall: must wait for background flush to complete
        if (!did_stall) {
            stall_start = get_time_us();
            did_stall = true;
            lsm->stall_stats.flush_stalls++;
        }
        // Wait for flush to complete
        SleepConditionVariableCS(&lsm->flush_complete, &lsm->lock, 10);
    }
    
    LeaveCriticalSection(&lsm->lock);
    AcquireSRWLockExclusive(&lsm->rwlock);
#else
    pthread_mutex_lock(&lsm->lock);
    
    // Check if we need to stall: active memtable full AND immutable still pending
    struct timespec ts;
    while (lsm->active_memtable->size_bytes >= lsm->memtable_size_limit &&
           lsm->immutable_memtable != NULL) {
        // Stall: must wait for background flush to complete
        if (!did_stall) {
            stall_start = get_time_us();
            did_stall = true;
            lsm->stall_stats.flush_stalls++;
        }
        // Wait with timeout
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 10000000; // 10ms
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000;
        }
        pthread_cond_timedwait(&lsm->flush_complete, &lsm->lock, &ts);
    }
    
    pthread_mutex_unlock(&lsm->lock);
    pthread_rwlock_wrlock(&lsm->rwlock);
#endif
    
    // Track stall duration
    if (did_stall) {
        uint64_t stall_end = get_time_us();
        uint64_t stall_us = stall_end - stall_start;
        lsm->stall_stats.total_stall_us += stall_us;
        lsm->stall_stats.last_stall_us = stall_us;
    }
    
    // Write to WAL first for durability
    int result = wal_append(lsm->wal, WAL_TYPE_PUT, key, key_len, value, value_len);
    if (result != 0) {
#ifdef _WIN32
        ReleaseSRWLockExclusive(&lsm->rwlock);
#else
        pthread_rwlock_unlock(&lsm->rwlock);
#endif
        return result;
    }
    
    // Sync WAL if per-write durability is enabled
    if (lsm->durability_mode == SYNC_PER_WRITE) {
        wal_sync(lsm->wal);
    }
    
    // Write to MemTable
    result = memtable_put(lsm->active_memtable, key, key_len, value, value_len);
    
    lsm->current_lsn++;
    lsm->keys_written++;
    lsm->bytes_written += key_len + value_len;
    
    // Check if we need to rotate memtables (non-blocking if immutable is empty)
    bool needs_flush = false;
    if (lsm->active_memtable->size_bytes >= lsm->memtable_size_limit) {
        if (lsm->immutable_memtable == NULL) {
            // Non-blocking rotation: swap active to immutable
            lsm->immutable_memtable = lsm->active_memtable;
            lsm->active_memtable = memtable_create(lsm->memtable_size_limit);
            lsm->stall_stats.memtable_switches++;
            needs_flush = true;
        }
        // else: immutable still pending, will stall on next write if still full
    }
    
#ifdef _WIN32
    ReleaseSRWLockExclusive(&lsm->rwlock);
#else
    pthread_rwlock_unlock(&lsm->rwlock);
#endif
    
    // Trigger flush (synchronous for now, TODO: background flush worker)
    if (needs_flush) {
        lsm_flush(lsm);
    }
    
    return result;
}

int lsm_get(LSMEngine* lsm, const char* key, size_t key_len,
            void** value_out, size_t* value_len_out) {
    if (!lsm || !key || !value_out) return -1;
    
    *value_out = NULL;
    if (value_len_out) *value_len_out = 0;
    
#ifdef _WIN32
    AcquireSRWLockShared(&lsm->rwlock);
#else
    pthread_rwlock_rdlock(&lsm->rwlock);
#endif
    
    // Check active MemTable first
    bool is_tombstone = false;
    size_t val_len = 0;
    void* val = memtable_get(lsm->active_memtable, key, key_len, &val_len, &is_tombstone);
    
    if (val || is_tombstone) {
        if (is_tombstone) {
#ifdef _WIN32
            ReleaseSRWLockShared(&lsm->rwlock);
#else
            pthread_rwlock_unlock(&lsm->rwlock);
#endif
            return 1; // Deleted
        }
        
        // Copy value
        *value_out = malloc(val_len);
        if (*value_out) {
            memcpy(*value_out, val, val_len);
            if (value_len_out) *value_len_out = val_len;
        }
        
#ifdef _WIN32
        ReleaseSRWLockShared(&lsm->rwlock);
#else
        pthread_rwlock_unlock(&lsm->rwlock);
#endif
        return 0;
    }
    
    // Check immutable MemTable (if exists - dual memtable architecture)
    if (lsm->immutable_memtable) {
        val = memtable_get(lsm->immutable_memtable, key, key_len, &val_len, &is_tombstone);
        
        if (val || is_tombstone) {
            if (is_tombstone) {
#ifdef _WIN32
                ReleaseSRWLockShared(&lsm->rwlock);
#else
                pthread_rwlock_unlock(&lsm->rwlock);
#endif
                return 1; // Deleted
            }
            
            *value_out = malloc(val_len);
            if (*value_out) {
                memcpy(*value_out, val, val_len);
                if (value_len_out) *value_len_out = val_len;
            }
            
#ifdef _WIN32
            ReleaseSRWLockShared(&lsm->rwlock);
#else
            pthread_rwlock_unlock(&lsm->rwlock);
#endif
            return 0;
        }
    }
    
    // Check flushing MemTable if exists (legacy path)
    if (lsm->flushing_memtable) {
        val = memtable_get(lsm->flushing_memtable, key, key_len, &val_len, &is_tombstone);
        
        if (val || is_tombstone) {
            if (is_tombstone) {
#ifdef _WIN32
                ReleaseSRWLockShared(&lsm->rwlock);
#else
                pthread_rwlock_unlock(&lsm->rwlock);
#endif
                return 1; // Deleted
            }
            
            *value_out = malloc(val_len);
            if (*value_out) {
                memcpy(*value_out, val, val_len);
                if (value_len_out) *value_len_out = val_len;
            }
            
#ifdef _WIN32
            ReleaseSRWLockShared(&lsm->rwlock);
#else
            pthread_rwlock_unlock(&lsm->rwlock);
#endif
            return 0;
        }
    }
    
    // Check SSTables (newest to oldest)
    for (int i = 0; i < lsm->sstable_count; i++) {
        int result = sstable_get(lsm->sstables[i], key, key_len, 
                                 value_out, value_len_out, &is_tombstone);
        
        if (result == 0) {
            if (is_tombstone) {
#ifdef _WIN32
                ReleaseSRWLockShared(&lsm->rwlock);
#else
                pthread_rwlock_unlock(&lsm->rwlock);
#endif
                return 1; // Deleted
            }
            
#ifdef _WIN32
            ReleaseSRWLockShared(&lsm->rwlock);
#else
            pthread_rwlock_unlock(&lsm->rwlock);
#endif
            return 0; // Found
        }
    }
    
#ifdef _WIN32
    ReleaseSRWLockShared(&lsm->rwlock);
#else
    pthread_rwlock_unlock(&lsm->rwlock);
#endif
    
    return 1; // Not found
}

int lsm_delete(LSMEngine* lsm, const char* key, size_t key_len) {
    if (!lsm || !key) return -1;
    
#ifdef _WIN32
    AcquireSRWLockExclusive(&lsm->rwlock);
#else
    pthread_rwlock_wrlock(&lsm->rwlock);
#endif
    
    // Write tombstone to WAL
    int result = wal_append(lsm->wal, WAL_TYPE_DELETE, key, key_len, NULL, 0);
    if (result != 0) {
#ifdef _WIN32
        ReleaseSRWLockExclusive(&lsm->rwlock);
#else
        pthread_rwlock_unlock(&lsm->rwlock);
#endif
        return result;
    }
    
    // Sync WAL if per-write durability is enabled
    if (lsm->durability_mode == SYNC_PER_WRITE) {
        wal_sync(lsm->wal);
    }
    
    // Write tombstone to MemTable
    result = memtable_delete(lsm->active_memtable, key, key_len);
    
    lsm->current_lsn++;
    lsm->keys_deleted++;
    
#ifdef _WIN32
    ReleaseSRWLockExclusive(&lsm->rwlock);
#else
    pthread_rwlock_unlock(&lsm->rwlock);
#endif
    
    return result;
}

int lsm_flush(LSMEngine* lsm) {
    if (!lsm) return -1;
    
#ifdef _WIN32
    EnterCriticalSection(&lsm->lock);
#else
    pthread_mutex_lock(&lsm->lock);
#endif
    
    // Use immutable memtable for dual memtable architecture
    MemTable* to_flush = lsm->immutable_memtable;
    
    // Fallback: if no immutable, check active (legacy path / direct flush call)
    if (!to_flush && lsm->active_memtable->count == 0) {
#ifdef _WIN32
        LeaveCriticalSection(&lsm->lock);
#else
        pthread_mutex_unlock(&lsm->lock);
#endif
        return 0;
    }
    
    // If no immutable memtable, swap active to flushing (legacy behavior)
    if (!to_flush) {
#ifdef _WIN32
        AcquireSRWLockExclusive(&lsm->rwlock);
#else
        pthread_rwlock_wrlock(&lsm->rwlock);
#endif
        
        lsm->flushing_memtable = lsm->active_memtable;
        lsm->active_memtable = memtable_create(lsm->memtable_size_limit);
        to_flush = lsm->flushing_memtable;
        
#ifdef _WIN32
        ReleaseSRWLockExclusive(&lsm->rwlock);
#else
        pthread_rwlock_unlock(&lsm->rwlock);
#endif
        
        if (!lsm->active_memtable) {
            // Rollback
            lsm->active_memtable = lsm->flushing_memtable;
            lsm->flushing_memtable = NULL;
#ifdef _WIN32
            LeaveCriticalSection(&lsm->lock);
#else
            pthread_mutex_unlock(&lsm->lock);
#endif
            return -1;
        }
    }
    
    // Generate SSTable path
    char* sstable_path = generate_sstable_path(lsm->data_dir, lsm->current_lsn);
    if (!sstable_path) {
#ifdef _WIN32
        LeaveCriticalSection(&lsm->lock);
#else
        pthread_mutex_unlock(&lsm->lock);
#endif
        return -1;
    }
    
    // Write SSTable
    int result = sstable_write(sstable_path, to_flush);
    
    if (result == 0) {
        // Open the new SSTable
        SSTableReader* reader = sstable_open(sstable_path);
        if (reader) {
            // Add to front of SSTable list (newest first)
#ifdef _WIN32
            AcquireSRWLockExclusive(&lsm->rwlock);
#else
            pthread_rwlock_wrlock(&lsm->rwlock);
#endif
            
            if (lsm->sstable_count >= lsm->sstable_capacity) {
                int new_cap = lsm->sstable_capacity * 2;
                SSTableReader** new_tables = (SSTableReader**)realloc(
                    lsm->sstables, new_cap * sizeof(SSTableReader*));
                if (new_tables) {
                    lsm->sstables = new_tables;
                    lsm->sstable_capacity = new_cap;
                }
            }
            
            // Shift existing SSTables
            for (int i = lsm->sstable_count; i > 0; i--) {
                lsm->sstables[i] = lsm->sstables[i - 1];
            }
            lsm->sstables[0] = reader;
            lsm->sstable_count++;
            
#ifdef _WIN32
            ReleaseSRWLockExclusive(&lsm->rwlock);
#else
            pthread_rwlock_unlock(&lsm->rwlock);
#endif
            
            LOG_INFO("Flushed MemTable to SSTable: %s (%zu entries)",
                     sstable_path, to_flush->count);
        }
        
        // Sync WAL if batched durability is enabled (before truncate)
        if (lsm->durability_mode == SYNC_BATCHED) {
            wal_sync(lsm->wal);
        }
        
        // Truncate WAL after successful flush
        wal_truncate(lsm->wal);
    }
    
    // Clean up the flushed memtable
    memtable_destroy(to_flush);
    
    // Clear the appropriate pointer
    if (lsm->immutable_memtable == to_flush) {
        lsm->immutable_memtable = NULL;
    } else {
        lsm->flushing_memtable = NULL;
    }
    
    free(sstable_path);
    
    // Signal that flush is complete (wake up any stalled writers)
#ifdef _WIN32
    WakeAllConditionVariable(&lsm->flush_complete);
    LeaveCriticalSection(&lsm->lock);
#else
    pthread_cond_broadcast(&lsm->flush_complete);
    pthread_mutex_unlock(&lsm->lock);
#endif
    
    // Preemptive compaction: trigger at threshold (e.g., 80%) instead of 100%
    float compaction_trigger = (float)lsm->sstable_count / (float)lsm->max_sstables;
    if (compaction_trigger >= lsm->compaction_threshold) {
        if (lsm->compaction_worker) {
            // Signal background compaction worker (non-blocking)
            compaction_worker_signal(lsm->compaction_worker);
        } else if (lsm->sstable_count > lsm->max_sstables) {
            // Fallback to synchronous compaction only when over hard limit
            lsm->stall_stats.compaction_stalls++;
            lsm_compact(lsm);
        }
    }
    
    return result;
}

int lsm_compact(LSMEngine* lsm) {
    if (!lsm || lsm->sstable_count < 2) return 0;
    
    LOG_INFO("Starting compaction of %d SSTables", lsm->sstable_count);
    
#ifdef _WIN32
    EnterCriticalSection(&lsm->lock);
#else
    pthread_mutex_lock(&lsm->lock);
#endif
    
    // Create a new MemTable to hold merged data
    MemTable* merged = memtable_create(0); // Unlimited size for compaction
    if (!merged) {
#ifdef _WIN32
        LeaveCriticalSection(&lsm->lock);
#else
        pthread_mutex_unlock(&lsm->lock);
#endif
        return -1;
    }
    
    // Merge all SSTables (oldest to newest, so newer values overwrite)
    for (int i = lsm->sstable_count - 1; i >= 0; i--) {
        SSTableReader* reader = lsm->sstables[i];
        
        // Iterate through SSTable entries
        uint8_t* ptr = (uint8_t*)reader->map_base;
        uint8_t* end = (uint8_t*)reader->map_base + 
                       ((uint8_t*)reader->index_data - (uint8_t*)reader->map_base);
        
        while (ptr < end) {
            SSTableEntry* entry = (SSTableEntry*)ptr;
            char* key = (char*)(entry + 1);
            void* value = key + entry->key_len;
            
            if (entry->is_tombstone) {
                // Skip tombstones during compaction
            } else {
                memtable_put(merged, key, entry->key_len, value, entry->value_len);
            }
            
            ptr += sizeof(SSTableEntry) + entry->key_len + 
                   (entry->is_tombstone ? 0 : entry->value_len);
        }
    }
    
    // Write merged SSTable
    lsm->current_lsn++;
    char* new_path = generate_sstable_path(lsm->data_dir, lsm->current_lsn);
    
    int result = sstable_write(new_path, merged);
    
    if (result == 0) {
        // Close old SSTables and collect their paths
        char** old_paths = (char**)malloc(lsm->sstable_count * sizeof(char*));
        for (int i = 0; i < lsm->sstable_count; i++) {
            old_paths[i] = str_dup(lsm->sstables[i]->path);
            sstable_close(lsm->sstables[i]);
        }
        
        // Delete old SSTable files
        for (int i = 0; i < lsm->sstable_count; i++) {
            if (old_paths[i]) {
                remove(old_paths[i]);
                free(old_paths[i]);
            }
        }
        free(old_paths);
        
        // Open new SSTable
        SSTableReader* new_reader = sstable_open(new_path);
        
#ifdef _WIN32
        AcquireSRWLockExclusive(&lsm->rwlock);
#else
        pthread_rwlock_wrlock(&lsm->rwlock);
#endif
        
        lsm->sstables[0] = new_reader;
        lsm->sstable_count = 1;
        
#ifdef _WIN32
        ReleaseSRWLockExclusive(&lsm->rwlock);
#else
        pthread_rwlock_unlock(&lsm->rwlock);
#endif
        
        LOG_INFO("Compaction complete: merged into %s (%llu entries)",
                 new_path, (unsigned long long)new_reader->entry_count);
    }
    
    memtable_destroy(merged);
    free(new_path);
    
#ifdef _WIN32
    LeaveCriticalSection(&lsm->lock);
#else
    pthread_mutex_unlock(&lsm->lock);
#endif
    
    return result;
}

int lsm_recover(LSMEngine* lsm) {
    if (!lsm) return -1;
    
    // Already done in lsm_create
    return 0;
}

// Get stall statistics for monitoring
StallStats lsm_get_stall_stats(LSMEngine* lsm) {
    StallStats empty = {0};
    if (!lsm) return empty;
    
#ifdef _WIN32
    EnterCriticalSection(&lsm->lock);
#else
    pthread_mutex_lock(&lsm->lock);
#endif
    
    StallStats stats = lsm->stall_stats;
    
#ifdef _WIN32
    LeaveCriticalSection(&lsm->lock);
#else
    pthread_mutex_unlock(&lsm->lock);
#endif
    
    return stats;
}

// Reset stall statistics
void lsm_reset_stall_stats(LSMEngine* lsm) {
    if (!lsm) return;
    
#ifdef _WIN32
    EnterCriticalSection(&lsm->lock);
#else
    pthread_mutex_lock(&lsm->lock);
#endif
    
    memset(&lsm->stall_stats, 0, sizeof(StallStats));
    
#ifdef _WIN32
    LeaveCriticalSection(&lsm->lock);
#else
    pthread_mutex_unlock(&lsm->lock);
#endif
}
