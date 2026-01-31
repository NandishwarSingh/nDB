/**
 * Ndb-C Storage Engine Header
 * LSM Tree, WAL, SSTable, MemTable definitions
 */

#ifndef STORAGE_H
#define STORAGE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

// Branch prediction hints
#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)

// Cache line alignment for hot structures
#define CACHE_LINE_SIZE 64

// WAL Magic number
#define WAL_MAGIC "NDBW"
#define WAL_MAGIC_LEN 4

// WAL Entry types
typedef enum {
    WAL_TYPE_PUT = 1,
    WAL_TYPE_DELETE = 2,
    WAL_TYPE_COMMIT = 3
} WALEntryType;

// --- Durability Modes ---
typedef enum {
    SYNC_NONE = 0,       // No fsync (fastest, least durable - may lose data on crash)
    SYNC_BATCHED = 1,    // fsync on memtable flush (good balance)
    SYNC_PER_WRITE = 2   // fsync after every write (slowest, most durable)
} DurabilityMode;

// Forward declaration for compaction worker
struct CompactionWorker;

// WAL Header (packed for binary compatibility)
#pragma pack(push, 1)
typedef struct {
    char magic[4];       // "NDBW"
    uint64_t lsn;        // Log Sequence Number
    uint8_t type;        // WAL_TYPE_*
    uint32_t length;     // Payload length
    uint32_t checksum;   // CRC32 of payload
} WALHeader;
#pragma pack(pop)

// WAL Context
typedef struct {
    FILE* file;
    char* path;
    uint64_t current_lsn;
    size_t file_size;
} WALContext;

// --- Arena Allocator ---
typedef struct {
    char* buffer;
    size_t size;
    size_t offset;
} Arena;

Arena* arena_create(size_t size);
void* arena_alloc(Arena* arena, size_t size);
void arena_reset(Arena* arena);
void arena_destroy(Arena* arena);

// --- Skip List (MemTable) ---
#define MAX_SKIP_LEVEL 16
#define SKIP_LIST_P 0.25

typedef struct SkipNode {
    char* key;
    uint32_t key_len;
    void* value;
    uint32_t value_len;
    bool is_tombstone;
    struct SkipNode* forward[];  // Flexible array member
} SkipNode;

typedef struct {
    SkipNode* head;
    int level;
    size_t count;
    size_t size_bytes;
    Arena* arena;
} MemTable;

// MemTable operations
MemTable* memtable_create(size_t arena_size);
void memtable_destroy(MemTable* mt);
int memtable_put(MemTable* mt, const char* key, size_t key_len, 
                 const void* value, size_t value_len);
int memtable_delete(MemTable* mt, const char* key, size_t key_len);
void* memtable_get(MemTable* mt, const char* key, size_t key_len, 
                   size_t* value_len_out, bool* is_tombstone);

// Iterator for MemTable
typedef struct {
    MemTable* mt;
    SkipNode* current;
} MemTableIterator;

MemTableIterator* memtable_iterator_create(MemTable* mt);
bool memtable_iterator_valid(MemTableIterator* it);
void memtable_iterator_next(MemTableIterator* it);
const char* memtable_iterator_key(MemTableIterator* it, size_t* len);
const void* memtable_iterator_value(MemTableIterator* it, size_t* len, bool* is_tombstone);
void memtable_iterator_destroy(MemTableIterator* it);

// --- SSTable ---
#define SSTABLE_MAGIC "NDBS"
#define SSTABLE_BLOCK_SIZE 4096

#pragma pack(push, 1)
typedef struct {
    char magic[4];
    uint32_t version;
    uint64_t entry_count;
    uint64_t index_offset;
    uint64_t bloom_offset;
    uint32_t checksum;
} SSTableFooter;

typedef struct {
    uint32_t key_len;
    uint32_t value_len;
    uint8_t is_tombstone;
    // followed by key and value bytes
} SSTableEntry;
#pragma pack(pop)

typedef struct {
    char* path;
    int fd;
    void* map_base;
    size_t file_size;
    uint64_t entry_count;
    void* index_data;
    size_t index_size;
    void* bloom_filter;
    size_t bloom_size;
} SSTableReader;

// SSTable operations
SSTableReader* sstable_open(const char* path);
void sstable_close(SSTableReader* reader);
int sstable_get(SSTableReader* reader, const char* key, size_t key_len,
                void** value_out, size_t* value_len_out, bool* is_tombstone);
int sstable_write(const char* path, MemTable* mt);

// --- Bloom Filter ---
typedef struct {
    uint8_t* bits;
    size_t size;
    int hash_count;
} BloomFilter;

BloomFilter* bloom_create(size_t expected_items, double fp_rate);
void bloom_add(BloomFilter* bf, const char* key, size_t len);
bool bloom_may_contain(BloomFilter* bf, const char* key, size_t len);
void bloom_destroy(BloomFilter* bf);

// Bloom filter serialization
size_t bloom_serialize_size(BloomFilter* bf);
void bloom_serialize(BloomFilter* bf, void* buffer);
BloomFilter* bloom_deserialize(const void* buffer, size_t size);

// --- WAL Operations ---
WALContext* wal_create(const char* path);
WALContext* wal_open(const char* path);
void wal_close(WALContext* wal);
int wal_append(WALContext* wal, WALEntryType type, 
               const char* key, size_t key_len,
               const void* value, size_t value_len);
int wal_sync(WALContext* wal);
int wal_recover(WALContext* wal, MemTable* mt);
void wal_truncate(WALContext* wal);

// --- Stall Statistics (for monitoring write stalls) ---
typedef struct {
    uint64_t flush_stalls;        // Times blocked waiting for flush
    uint64_t compaction_stalls;   // Times blocked waiting for compaction
    uint64_t memtable_switches;   // Successful non-blocking switches
    uint64_t total_stall_us;      // Total microseconds spent stalled
    uint64_t last_stall_us;       // Duration of last stall
} StallStats;

// --- LSM Engine Options ---
typedef struct {
    const char* data_dir;
    size_t memtable_size;
    int max_sstables;
    DurabilityMode durability_mode;
    int background_compaction;    // 1 = enable background compaction worker
    float compaction_threshold;   // Trigger compaction at this fraction (default: 0.8)
} LSMOptions;

// Forward declaration for flush worker
struct FlushWorker;

// --- LSM Engine ---
typedef struct LSMEngine {
    char* data_dir;
    uint64_t current_lsn;
    
    // Dual memtable architecture for stall prevention
    MemTable* active_memtable;      // Currently accepting writes
    MemTable* immutable_memtable;   // Waiting for background flush
    MemTable* flushing_memtable;    // Legacy: being flushed (NULL when using async)
    
    // SSTables (sorted by age, newest first)
    SSTableReader** sstables;
    int sstable_count;
    int sstable_capacity;
    
    // WAL
    WALContext* wal;
    
    // Configuration
    size_t memtable_size_limit;
    int max_sstables;
    DurabilityMode durability_mode;
    float compaction_threshold;     // Preemptive compaction trigger (default: 0.8)
    
    // Background workers
    struct CompactionWorker* compaction_worker;
    struct FlushWorker* flush_worker;
    
    // Synchronization
#ifdef _WIN32
    CRITICAL_SECTION lock;
    SRWLOCK rwlock;
    CONDITION_VARIABLE flush_complete;  // Signal when flush done
#else
    pthread_mutex_t lock;
    pthread_rwlock_t rwlock;
    pthread_cond_t flush_complete;      // Signal when flush done
#endif

    // Statistics
    uint64_t keys_written;
    uint64_t keys_deleted;
    uint64_t bytes_written;
    
    // Stall tracking
    StallStats stall_stats;
} LSMEngine;

// LSM operations
LSMEngine* lsm_create(const char* data_dir, size_t memtable_size, int max_sstables);
LSMEngine* lsm_create_with_options(LSMOptions* opts);
void lsm_destroy(LSMEngine* lsm);
int lsm_put(LSMEngine* lsm, const char* key, size_t key_len,
            const void* value, size_t value_len);
int lsm_get(LSMEngine* lsm, const char* key, size_t key_len,
            void** value_out, size_t* value_len_out);
int lsm_delete(LSMEngine* lsm, const char* key, size_t key_len);
int lsm_flush(LSMEngine* lsm);
int lsm_compact(LSMEngine* lsm);
int lsm_recover(LSMEngine* lsm);

// Stall statistics
StallStats lsm_get_stall_stats(LSMEngine* lsm);
void lsm_reset_stall_stats(LSMEngine* lsm);

#endif // STORAGE_H
