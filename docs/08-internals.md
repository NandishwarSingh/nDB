# Storage Internals

Deep dive into Ndb-C's file formats and algorithms.

---

## WAL (Write-Ahead Log)

The WAL ensures durability by logging writes before applying them.

### File Location
```
data/wal.log
```

### Entry Format

```
┌────────────────────────────────────────────────────┐
│ WAL Entry                                          │
├──────────┬────────┬──────────┬──────────┬──────────┤
│ Magic    │ LSN    │ Type     │ Length   │ Checksum │
│ 4 bytes  │ 8 bytes│ 1 byte   │ 4 bytes  │ 4 bytes  │
│ "NDBW"   │        │          │          │ CRC32    │
├──────────┴────────┴──────────┴──────────┴──────────┤
│ Payload                                            │
│ key_len (4B) + key + value_len (4B) + value        │
└────────────────────────────────────────────────────┘
```

### Entry Types

| Type | Code | Description |
|------|------|-------------|
| PUT | 1 | Insert or update |
| DELETE | 2 | Tombstone marker |
| COMMIT | 3 | Batch commit marker |

### Recovery

On startup:
1. Open `wal.log`
2. Read entries sequentially
3. Verify magic and checksum
4. Apply to MemTable
5. Truncate WAL after flush to SSTable

---

## SSTable (Sorted String Table)

Immutable, sorted files for persistent storage.

### File Layout

```
┌─────────────────────────────────────────────────────┐
│ Data Blocks (sorted key-value entries)              │
│ ┌───────────────────────────────────────────────┐  │
│ │ Block 0: entries 0-99                         │  │
│ │ Block 1: entries 100-199                      │  │
│ │ ...                                            │  │
│ └───────────────────────────────────────────────┘  │
├─────────────────────────────────────────────────────┤
│ Index Block (first key of each block + offset)     │
├─────────────────────────────────────────────────────┤
│ Bloom Filter (serialized)                          │
├─────────────────────────────────────────────────────┤
│ Footer (20 bytes)                                   │
│ ┌─────────┬─────────┬─────────┬────────┬─────────┐ │
│ │ Magic   │ Version │ Entries │ Index  │ Bloom   │ │
│ │ 4B NDBS │ 4B      │ 8B      │ Offset │ Offset  │ │
│ └─────────┴─────────┴─────────┴────────┴─────────┘ │
└─────────────────────────────────────────────────────┘
```

### Entry Format

```c
#pragma pack(push, 1)
typedef struct {
    uint32_t key_len;
    uint32_t value_len;
    uint8_t is_tombstone;
    // followed by: key bytes, then value bytes
} SSTableEntry;
#pragma pack(pop)
```

### Lookup Algorithm

1. **Bloom filter** — Quick "might exist" check
2. **Index search** — Binary search for block
3. **Block scan** — Linear search within block

---

## MemTable (Skip List)

In-memory sorted structure for fast writes.

### Structure

```c
typedef struct SkipNode {
    char* key;
    uint32_t key_len;
    void* value;
    uint32_t value_len;
    bool is_tombstone;
    struct SkipNode* forward[];
} SkipNode;

typedef struct {
    SkipNode* head;
    int level;           // Current max level
    size_t count;        // Number of entries
    size_t size_bytes;   // Memory used
    Arena* arena;        // Memory allocator
} MemTable;
```

### Parameters

| Parameter | Value | Effect |
|-----------|-------|--------|
| MAX_LEVEL | 16 | Max skip list height |
| P | 0.25 | Promotion probability |

### Complexity

| Operation | Average | Worst |
|-----------|---------|-------|
| Insert | O(log n) | O(n) |
| Lookup | O(log n) | O(n) |
| Delete | O(log n) | O(n) |

---

## Bloom Filter

Probabilistic data structure for fast negative lookups.

### Parameters

```c
typedef struct {
    uint8_t* bits;
    size_t size;         // Bit array size
    int hash_count;      // Number of hash functions
} BloomFilter;
```

### Hash Functions

Uses murmur hash with different seeds:
```c
for (int i = 0; i < hash_count; i++) {
    uint64_t hash = murmur_hash(key, len, seed + i);
    bits[hash % size] = 1;
}
```

### False Positive Rate

| Bits per key | FP Rate |
|--------------|---------|
| 10 | ~1% |
| 15 | ~0.1% |
| 20 | ~0.01% |

---

## Compaction

Merges multiple SSTables into one.

### Algorithm

```
Input:  SST1[A=1, B=2], SST2[B=3, C=4], SST3[A=5, D=6]
Output: SST_new[A=5, B=3, C=4, D=6]
```

1. Open all input SSTables
2. Merge-sort by key
3. Keep newest value for duplicates
4. Skip tombstones (reclaim space)
5. Write new SSTable
6. Delete old SSTables

### Trigger Conditions

- MemTable flush creates new L0 SSTable
- L0 count exceeds `max_sstables`
- Manual `COMPACT` command

---

## CRC32 Checksum

Used for data integrity verification.

```c
uint32_t crc32_compute(const void* data, size_t len);
```

Locations checksummed:
- WAL entry payload
- SSTable blocks
- SSTable footer

---

## Thread Safety

| Component | Lock Type | Contention |
|-----------|-----------|------------|
| MemTable write | SRWLock exclusive | Low |
| MemTable read | SRWLock shared | None |
| SSTable | Lock-free | None |
| Compaction | Separate worker | None |

---

## Blob Storage

Large binary files stored directly to disk (bypassing memtable).

### Architecture

```
┌────────────────────┐     ┌─────────────────────┐
│  Small Values      │     │   Blob Chunks       │
│  (< 64KB)          │     │   (any size)        │
│                    │     │                     │
│  Memtable → SSTable│     │  blob_data/*.bin    │
│  (normal LSM flow) │     │  Metadata in LSM    │
└────────────────────┘     └─────────────────────┘
```

### Chunk Files

```
blob_data/
├── photo123_0.bin    # First chunk
├── photo123_1.bin    # Second chunk
└── video456_0.bin
```

### Crash Safety

Two-phase write:
1. Write to `{id}_{chunk}.tmp`
2. Rename to `{id}_{chunk}.bin`

On startup, orphaned `.tmp` files are deleted automatically.

### Metadata (in LSM)

```json
{
  "blob_id": "photo123",
  "content_type": "image/jpeg",
  "total_size": 5242880,
  "chunk_count": 5,
  "created_at": 1706616000
}
```

Key format: `blob:{id}:meta`

---

## File Naming

```
data/
├── wal.log          # Write-Ahead Log
├── 00001.sst        # SSTables
├── 00002.sst
├── 00003.sst
└── blob_data/       # Blob chunks
    ├── img1_0.bin
    ├── img1_1.bin
    └── video_0.bin
```

---

## Next Steps

- [Architecture](02-architecture.md) — High-level design
- [Configuration](04-configuration.md) — Tuning options
- [Blob Storage](09-blob-storage.md) — Blob API details

