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

// Default configuration
#define DEFAULT_MEMTABLE_SIZE (4 * 1024 * 1024)  // 4MB
#define DEFAULT_MAX_SSTABLES 10
#define SSTABLE_INITIAL_CAPACITY 16

// --- Locking (see LSMEngine in storage.h for what each lock covers) ---

static void maintenance_lock(LSMEngine* lsm) {
#ifdef _WIN32
    EnterCriticalSection(&lsm->lock);
#else
    pthread_mutex_lock(&lsm->lock);
#endif
}

static void maintenance_unlock(LSMEngine* lsm) {
#ifdef _WIN32
    LeaveCriticalSection(&lsm->lock);
#else
    pthread_mutex_unlock(&lsm->lock);
#endif
}

static void read_lock(LSMEngine* lsm) {
#ifdef _WIN32
    AcquireSRWLockShared(&lsm->rwlock);
#else
    pthread_rwlock_rdlock(&lsm->rwlock);
#endif
}

static void read_unlock(LSMEngine* lsm) {
#ifdef _WIN32
    ReleaseSRWLockShared(&lsm->rwlock);
#else
    pthread_rwlock_unlock(&lsm->rwlock);
#endif
}

static void write_lock(LSMEngine* lsm) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&lsm->rwlock);
#else
    pthread_rwlock_wrlock(&lsm->rwlock);
#endif
}

static void write_unlock(LSMEngine* lsm) {
#ifdef _WIN32
    ReleaseSRWLockExclusive(&lsm->rwlock);
#else
    pthread_rwlock_unlock(&lsm->rwlock);
#endif
}

// --- SSTable files ---

// Generate SSTable filename
static char* generate_sstable_path(const char* data_dir, uint64_t lsn) {
    char* path = (char*)malloc(1024);
    if (path) {
        snprintf(path, 1024, "%s/sstable_%08llu.ndb", data_dir, 
                 (unsigned long long)lsn);
    }
    return path;
}

// Read the LSN back out of an SSTable filename
static uint64_t sstable_path_lsn(const char* path) {
    const char* name = strstr(path, "sstable_");
    for (const char* next = name; next; next = strstr(next + 1, "sstable_")) {
        name = next;
    }
    return name ? strtoull(name + strlen("sstable_"), NULL, 10) : 0;
}

static int compare_newest_first(const void* a, const void* b) {
    uint64_t lsn_a = sstable_path_lsn(*(char* const*)a);
    uint64_t lsn_b = sstable_path_lsn(*(char* const*)b);
    return (lsn_a < lsn_b) - (lsn_a > lsn_b);
}

// Add an SSTable that is newer than all the others. Needs the write lock.
static int add_newest_sstable(LSMEngine* lsm, SSTableReader* reader) {
    if (lsm->sstable_count >= lsm->sstable_capacity) {
        int new_cap = lsm->sstable_capacity * 2;
        SSTableReader** new_tables = (SSTableReader**)realloc(
            lsm->sstables, new_cap * sizeof(SSTableReader*));
        if (!new_tables) return -1;
        lsm->sstables = new_tables;
        lsm->sstable_capacity = new_cap;
    }
    
    memmove(&lsm->sstables[1], &lsm->sstables[0], 
            lsm->sstable_count * sizeof(SSTableReader*));
    lsm->sstables[0] = reader;
    lsm->sstable_count++;
    return 0;
}

// Load existing SSTables from data directory
static int load_existing_sstables(LSMEngine* lsm) {
    int count = 0;
    char** files = list_files(lsm->data_dir, "sstable_*.ndb", &count);
    if (!files) return 0;
    
    qsort(files, count, sizeof(char*), compare_newest_first);
    
    // New files have to be numbered after every file already there
    if (count > 0) {
        lsm->current_lsn = sstable_path_lsn(files[0]);
    }
    
    // Oldest first, so the newest ends up at the front
    int result = 0;
    for (int i = count - 1; i >= 0 && result == 0; i--) {
        SSTableReader* reader = sstable_open(files[i]);
        if (!reader) {
            // A crash while writing leaves a partial file. Its data is still in the WAL.
            LOG_WARN("Skipping unreadable SSTable: %s", files[i]);
            continue;
        }
        
        LOG_INFO("Loaded SSTable: %s (%llu entries)", 
                 files[i], (unsigned long long)reader->entry_count);
        result = add_newest_sstable(lsm, reader);
        if (result != 0) sstable_close(reader);
    }
    
    free_file_list(files, count);
    return result;
}

// --- Flushing ---

// Make the active memtable immutable and start a new one with its own log.
// Needs the write lock, and no other immutable memtable.
static int rotate_memtable(LSMEngine* lsm) {
    MemTable* fresh = memtable_create(lsm->memtable_size_limit);
    if (!fresh) return -1;
    
    // Sync before the log is set aside if batched durability is enabled
    if (lsm->durability_mode == SYNC_BATCHED) {
        wal_sync(lsm->wal);
    }
    
    if (wal_rotate(lsm->wal) != 0) {
        LOG_ERROR("Failed to rotate WAL");
        memtable_destroy(fresh);
        return -1;
    }
    
    lsm->immutable_memtable = lsm->active_memtable;
    lsm->active_memtable = fresh;
    lsm->stall_stats.memtable_switches++;
    return 0;
}

// Write the immutable memtable to an SSTable. Needs the maintenance lock.
// On failure the memtable and its log stay, and the next flush tries again.
static int flush_immutable(LSMEngine* lsm) {
    write_lock(lsm);
    MemTable* to_flush = lsm->immutable_memtable;
    uint64_t file_lsn = ++lsm->current_lsn;
    write_unlock(lsm);
    
    char* path = generate_sstable_path(lsm->data_dir, file_lsn);
    if (!path) return -1;
    
    SSTableReader* reader = NULL;
    if (sstable_write(path, to_flush, true) == 0) {
        reader = sstable_open(path);
    }
    
    int result = -1;
    if (reader) {
        write_lock(lsm);
        result = add_newest_sstable(lsm, reader);
        if (result == 0) lsm->immutable_memtable = NULL;
        write_unlock(lsm);
    }
    
    if (result == 0) {
        LOG_INFO("Flushed MemTable to SSTable: %s (%zu entries)", path, to_flush->count);
        memtable_destroy(to_flush);
        wal_discard_rotated(lsm->wal);
    } else {
        LOG_ERROR("Failed to flush MemTable to %s", path);
        if (reader) sstable_close(reader);
        remove(path);
    }
    
    free(path);
    return result;
}

static void compact_if_needed(LSMEngine* lsm) {
    int count = lsm_sstable_count(lsm);
    
    // Preemptive compaction: trigger at threshold (e.g., 80%) instead of 100%
    float compaction_trigger = (float)count / (float)lsm->max_sstables;
    if (compaction_trigger < lsm->compaction_threshold) return;
    
    if (lsm->compaction_worker) {
        // Signal background compaction worker (non-blocking)
        compaction_worker_signal(lsm->compaction_worker);
    } else if (count > lsm->max_sstables) {
        // Fallback to synchronous compaction only when over hard limit
        write_lock(lsm);
        lsm->stall_stats.compaction_stalls++;
        write_unlock(lsm);
        lsm_compact(lsm);
    }
}

// Flush the immutable memtable. If there is none, the active one is flushed
// when it is full, or always with force.
static int flush_memtable(LSMEngine* lsm, bool force) {
    maintenance_lock(lsm);
    
    int result = 0;
    write_lock(lsm);
    if (!lsm->immutable_memtable && lsm->active_memtable->count > 0 &&
        (force || memtable_is_full(lsm->active_memtable, lsm->memtable_size_limit))) {
        result = rotate_memtable(lsm);
    }
    bool has_work = lsm->immutable_memtable != NULL;
    write_unlock(lsm);
    
    if (has_work) {
        result = flush_immutable(lsm);
    }
    
    maintenance_unlock(lsm);
    
    if (has_work) compact_if_needed(lsm);
    return result;
}

// --- Create and destroy ---

// Replay what a previous run left in its logs. The entries go straight to an
// SSTable, so the new log starts empty and never follows a damaged tail.
static int recover_from_wal(LSMEngine* lsm, const char* wal_path) {
    int recovered = 0;
    uint64_t max_lsn = lsm->current_lsn;
    
    // Older log first: it was being flushed when the last run stopped
    WALContext* rotated = wal_open_rotated(wal_path);
    if (rotated) {
        int entries = wal_recover(rotated, lsm->active_memtable);
        if (entries > 0) recovered += entries;
        if (rotated->current_lsn > max_lsn) max_lsn = rotated->current_lsn;
        wal_close(rotated);
    }
    
    int entries = wal_recover(lsm->wal, lsm->active_memtable);
    if (entries > 0) recovered += entries;
    if (lsm->wal->current_lsn > max_lsn) max_lsn = lsm->wal->current_lsn;
    
    lsm->current_lsn = max_lsn;
    lsm->wal->current_lsn = max_lsn;
    
    if (recovered > 0) {
        LOG_INFO("Recovered %d entries from WAL", recovered);
        
        MemTable* fresh = memtable_create(lsm->memtable_size_limit);
        if (!fresh) return -1;
        lsm->immutable_memtable = lsm->active_memtable;
        lsm->active_memtable = fresh;
        
        maintenance_lock(lsm);
        int result = flush_immutable(lsm);
        maintenance_unlock(lsm);
        if (result != 0) return -1;
    } else {
        wal_discard_rotated(lsm->wal);
    }
    
    wal_truncate(lsm->wal);
    return lsm->wal->file ? 0 : -1;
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
    
    // Initialize synchronization primitives
#ifdef _WIN32
    InitializeCriticalSection(&lsm->lock);
    InitializeSRWLock(&lsm->rwlock);
#else
    pthread_mutex_init(&lsm->lock, NULL);
    pthread_rwlock_init(&lsm->rwlock, NULL);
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
    
    if (load_existing_sstables(lsm) != 0 || recover_from_wal(lsm, wal_path) != 0) {
        LOG_ERROR("Failed to load existing data");
        lsm_destroy(lsm);
        return NULL;
    }
    
    // Start background compaction worker if enabled
    if (opts->background_compaction) {
        lsm->compaction_worker = compaction_worker_create(lsm);
        if (!lsm->compaction_worker) {
            LOG_WARN("Failed to create background compaction worker");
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
    
    // Close SSTables
    for (int i = 0; i < lsm->sstable_count; i++) {
        sstable_close(lsm->sstables[i]);
    }
    free(lsm->sstables);
    
    // Destroy synchronization primitives
#ifdef _WIN32
    DeleteCriticalSection(&lsm->lock);
#else
    pthread_mutex_destroy(&lsm->lock);
    pthread_rwlock_destroy(&lsm->rwlock);
#endif
    
    free(lsm->data_dir);
    free(lsm);
}

// --- Reads and writes ---

// Log a write, apply it to the active memtable, and flush if that filled it.
// A NULL value is a delete.
static int apply_write(LSMEngine* lsm, WALEntryType type, const char* key, size_t key_len,
                       const void* value, size_t value_len) {
    write_lock(lsm);
    
    // Write to WAL first for durability
    int result = wal_append(lsm->wal, type, key, key_len, value, value_len);
    
    // Sync WAL if per-write durability is enabled
    if (result == 0 && lsm->durability_mode == SYNC_PER_WRITE) {
        result = wal_sync(lsm->wal);
    }
    
    if (result == 0) {
        result = memtable_put(lsm->active_memtable, key, key_len, value, value_len);
    }
    
    if (result != 0) {
        write_unlock(lsm);
        return result;
    }
    
    lsm->current_lsn++;
    if (type == WAL_TYPE_PUT) {
        lsm->keys_written++;
        lsm->bytes_written += key_len + value_len;
    } else {
        lsm->keys_deleted++;
    }
    
    bool is_full = memtable_is_full(lsm->active_memtable, lsm->memtable_size_limit);
    
    // Both memtables are full, so this writer has to wait for the flush
    bool is_stalled = is_full && lsm->immutable_memtable != NULL;
    
    // Swap right away, so other writers carry on in the new memtable
    if (is_full && !is_stalled) {
        rotate_memtable(lsm);
    }
    
    write_unlock(lsm);
    
    if (is_full) {
        uint64_t start = get_time_us();
        flush_memtable(lsm, false);
        
        if (is_stalled) {
            uint64_t stall_us = get_time_us() - start;
            write_lock(lsm);
            lsm->stall_stats.flush_stalls++;
            lsm->stall_stats.total_stall_us += stall_us;
            lsm->stall_stats.last_stall_us = stall_us;
            write_unlock(lsm);
        }
    }
    
    // A failed flush is logged and retried. The write itself is in the WAL.
    return 0;
}

int lsm_put(LSMEngine* lsm, const char* key, size_t key_len,
            const void* value, size_t value_len) {
    if (!lsm || !key || (!value && value_len > 0)) return -1;
    return apply_write(lsm, WAL_TYPE_PUT, key, key_len, value ? value : "", value_len);
}

int lsm_delete(LSMEngine* lsm, const char* key, size_t key_len) {
    if (!lsm || !key) return -1;
    return apply_write(lsm, WAL_TYPE_DELETE, key, key_len, NULL, 0);
}

// Returns 0 when found, 1 when missing or deleted, -1 on error
int lsm_get(LSMEngine* lsm, const char* key, size_t key_len,
            void** value_out, size_t* value_len_out) {
    if (!lsm || !key || !value_out) return -1;
    
    *value_out = NULL;
    if (value_len_out) *value_len_out = 0;
    
    int result = 1;
    bool is_tombstone = false;
    read_lock(lsm);
    
    // MemTables first, newest to oldest
    MemTable* memtables[] = { lsm->active_memtable, lsm->immutable_memtable };
    for (int i = 0; i < 2; i++) {
        size_t val_len = 0;
        void* val = memtable_get(memtables[i], key, key_len, &val_len, &is_tombstone);
        if (is_tombstone) goto done;
        if (!val) continue;
        
        // Copy value
        *value_out = malloc(val_len > 0 ? val_len : 1);
        if (!*value_out) {
            result = -1;
            goto done;
        }
        memcpy(*value_out, val, val_len);
        if (value_len_out) *value_len_out = val_len;
        result = 0;
        goto done;
    }
    
    // Check SSTables (newest to oldest)
    for (int i = 0; i < lsm->sstable_count; i++) {
        if (sstable_get(lsm->sstables[i], key, key_len, 
                        value_out, value_len_out, &is_tombstone) == 0) {
            if (!is_tombstone) result = *value_out ? 0 : -1;
            goto done;
        }
    }
    
done:
    read_unlock(lsm);
    return result;
}

int lsm_flush(LSMEngine* lsm) {
    if (!lsm) return -1;
    return flush_memtable(lsm, true);
}

// --- Compaction ---

// Merge every SSTable into one memtable, oldest to newest so newer entries win.
// Tombstones are kept here to hide the older values they delete.
static MemTable* merge_sstables(LSMEngine* lsm) {
    MemTable* merged = memtable_create(0);
    if (!merged) return NULL;
    
    for (int i = lsm->sstable_count - 1; i >= 0; i--) {
        SSTableReader* reader = lsm->sstables[i];
        uint8_t* ptr = (uint8_t*)reader->map_base;
        uint8_t* end = (uint8_t*)reader->index_data;
        
        while (ptr < end) {
            SSTableEntry* entry = (SSTableEntry*)ptr;
            char* key = (char*)(entry + 1);
            void* value = entry->is_tombstone ? NULL : key + entry->key_len;
            
            if (memtable_put(merged, key, entry->key_len, value, entry->value_len) != 0) {
                memtable_destroy(merged);
                return NULL;
            }
            
            ptr += sizeof(SSTableEntry) + entry->key_len + entry->value_len;
        }
    }
    
    return merged;
}

int lsm_compact(LSMEngine* lsm) {
    if (!lsm) return -1;
    
    // Only flushes and compactions change the SSTable list, and they all hold
    // this lock, so the list can be read here while other threads keep working.
    maintenance_lock(lsm);
    
    int old_count = lsm->sstable_count;
    if (old_count < 2) {
        maintenance_unlock(lsm);
        return 0;
    }
    
    LOG_INFO("Starting compaction of %d SSTables", old_count);
    
    write_lock(lsm);
    uint64_t file_lsn = ++lsm->current_lsn;
    write_unlock(lsm);
    
    char* new_path = generate_sstable_path(lsm->data_dir, file_lsn);
    SSTableReader** old_tables = (SSTableReader**)malloc(old_count * sizeof(SSTableReader*));
    MemTable* merged = merge_sstables(lsm);
    SSTableReader* new_reader = NULL;
    
    // Every SSTable is in the merge, so nothing older is left for a tombstone to hide
    if (new_path && old_tables && merged && sstable_write(new_path, merged, false) == 0) {
        new_reader = sstable_open(new_path);
        if (!new_reader) remove(new_path);
    }
    
    if (new_reader) {
        // Once the write lock is held no reader is using the old tables
        write_lock(lsm);
        memcpy(old_tables, lsm->sstables, old_count * sizeof(SSTableReader*));
        lsm->sstables[0] = new_reader;
        lsm->sstable_count = 1;
        write_unlock(lsm);
        
        // Delete oldest first: if this is cut short, the files that are left
        // still have the tombstones for anything older
        for (int i = old_count - 1; i >= 0; i--) {
            char* old_path = str_dup(old_tables[i]->path);
            sstable_close(old_tables[i]);
            if (old_path) remove(old_path);
            free(old_path);
        }
        
        LOG_INFO("Compaction complete: merged into %s (%llu entries)",
                 new_path, (unsigned long long)new_reader->entry_count);
    } else {
        LOG_ERROR("Compaction failed, keeping the existing SSTables");
    }
    
    memtable_destroy(merged);
    free(old_tables);
    free(new_path);
    maintenance_unlock(lsm);
    
    return new_reader ? 0 : -1;
}

int lsm_recover(LSMEngine* lsm) {
    if (!lsm) return -1;
    
    // Already done in lsm_create
    return 0;
}

int lsm_sstable_count(LSMEngine* lsm) {
    if (!lsm) return 0;
    
    read_lock(lsm);
    int count = lsm->sstable_count;
    read_unlock(lsm);
    return count;
}

MemTable* lsm_snapshot(LSMEngine* lsm) {
    if (!lsm) return NULL;
    read_lock(lsm);
    
    MemTable* snapshot = merge_sstables(lsm);
    
    // Then the memtables, older first
    MemTable* memtables[] = { lsm->immutable_memtable, lsm->active_memtable };
    for (int i = 0; i < 2 && snapshot; i++) {
        SkipNode* node = memtables[i] ? memtables[i]->head->forward[0] : NULL;
        for (; node; node = node->forward[0]) {
            if (memtable_put(snapshot, node->key, node->key_len, node->value, node->value_len) != 0) {
                memtable_destroy(snapshot);
                snapshot = NULL;
                break;
            }
        }
    }
    
    read_unlock(lsm);
    return snapshot;
}

LSMStats lsm_get_stats(LSMEngine* lsm) {
    LSMStats stats = {0};
    if (!lsm) return stats;
    
    read_lock(lsm);
    stats.keys_written = lsm->keys_written;
    stats.keys_deleted = lsm->keys_deleted;
    stats.bytes_written = lsm->bytes_written;
    stats.current_lsn = lsm->current_lsn;
    stats.sstable_count = lsm->sstable_count;
    stats.memtable_bytes = lsm->active_memtable->size_bytes;
    read_unlock(lsm);
    return stats;
}

// Get stall statistics for monitoring
StallStats lsm_get_stall_stats(LSMEngine* lsm) {
    StallStats stats = {0};
    if (!lsm) return stats;
    
    read_lock(lsm);
    stats = lsm->stall_stats;
    read_unlock(lsm);
    return stats;
}

// Reset stall statistics
void lsm_reset_stall_stats(LSMEngine* lsm) {
    if (!lsm) return;
    
    write_lock(lsm);
    memset(&lsm->stall_stats, 0, sizeof(StallStats));
    write_unlock(lsm);
}
