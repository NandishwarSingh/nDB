/**
 * Ndb-C: High-Performance LSM-Based Database
 * Main Public API Header
 */

#ifndef NDB_H
#define NDB_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Version info
#define NDB_VERSION_MAJOR 1
#define NDB_VERSION_MINOR 0
#define NDB_VERSION_PATCH 0

// Error codes
typedef enum {
    NDB_OK = 0,
    NDB_ERR_IO = -1,
    NDB_ERR_CORRUPT = -2,
    NDB_ERR_NOMEM = -3,
    NDB_ERR_NOTFOUND = -4,
    NDB_ERR_EXISTS = -5,
    NDB_ERR_INVALID = -6,
    NDB_ERR_FULL = -7,
    NDB_ERR_PARSE = -8
} NdbError;

// Forward declarations
typedef struct NdbContext NdbContext;
typedef struct NdbOptions NdbOptions;
typedef struct NdbResult NdbResult;

// Database options
struct NdbOptions {
    const char* data_dir;
    size_t memtable_size;      // Max size before flush (default: 4MB)
    size_t wal_sync_interval;  // Sync interval in ms (0 = sync on every write)
    int max_sstables;          // Max SSTables before compaction
    bool enable_compression;
};

// Query result
struct NdbResult {
    char* data;
    size_t len;
    int count;
    NdbError error;
    char* error_msg;
};

// Default options
NdbOptions ndb_default_options(void);

// Core API
NdbContext* ndb_open(const NdbOptions* opts);
void ndb_close(NdbContext* ctx);

// Key-Value operations
NdbError ndb_put(NdbContext* ctx, const char* key, const char* value);
NdbError ndb_get(NdbContext* ctx, const char* key, char** value_out, size_t* len_out);
NdbError ndb_delete(NdbContext* ctx, const char* key);

// SQL operations
NdbResult* ndb_execute(NdbContext* ctx, const char* sql);
void ndb_result_free(NdbResult* result);

// Maintenance
NdbError ndb_compact(NdbContext* ctx);
NdbError ndb_flush(NdbContext* ctx);

// Statistics
typedef struct {
    uint64_t keys_written;
    uint64_t keys_deleted;
    uint64_t bytes_written;
    uint64_t sstable_count;
    uint64_t memtable_size;
    uint64_t lsn;
} NdbStats;

NdbStats ndb_get_stats(NdbContext* ctx);

#endif // NDB_H
