# Configuration Guide

Comprehensive guide to tuning Ndb-C for your workload.

---

## LSMOptions

Configure the storage engine when creating it:

```c
typedef struct {
    const char* data_dir;        // Data directory path
    size_t memtable_size;        // MemTable size before flush
    int max_sstables;            // Max SSTables before compaction
    DurabilityMode durability_mode;
    int background_compaction;   // 1 = enable background worker
} LSMOptions;
```

### Example

```c
LSMOptions opts = {
    .data_dir = "./data",
    .memtable_size = 4 * 1024 * 1024,  // 4 MB
    .max_sstables = 10,
    .durability_mode = SYNC_BATCHED,
    .background_compaction = 1
};

LSMEngine* engine = lsm_create_with_options(&opts);
```

---

## Durability Modes

| Mode | Code | fsync Behavior | Throughput | Durability |
|------|------|----------------|------------|------------|
| `SYNC_NONE` | 0 | Never | **Highest** | May lose recent writes |
| `SYNC_BATCHED` | 1 | On memtable flush | High | Lose at most 1 batch |
| `SYNC_PER_WRITE` | 2 | After every write | Lowest | **No data loss** |

### Choosing a Mode

| Use Case | Recommended Mode |
|----------|------------------|
| Caching (loss OK) | `SYNC_NONE` |
| Production (balanced) | `SYNC_BATCHED` |
| Financial transactions | `SYNC_PER_WRITE` |

### Comparison to Redis/MongoDB

| Ndb-C Mode | Redis Equivalent | MongoDB Equivalent |
|------------|------------------|-------------------|
| `SYNC_NONE` | AOF disabled | `{w:1, j:false}` |
| `SYNC_BATCHED` | `appendfsync everysec` | `{w:1, j:true}` |
| `SYNC_PER_WRITE` | `appendfsync always` | `{w:"majority", j:true}` |

---

## ServerOptions

Configure the TCP server:

```c
typedef struct {
    int port;              // TCP port (default: 5555)
    int worker_threads;    // Worker pool size (default: 4)
    int max_clients;       // Max connections (default: 100)
    const char* bind_address;  // Bind IP (default: 0.0.0.0)
} ServerOptions;
```

---

## Memory Settings

| Setting | Default | Description |
|---------|---------|-------------|
| `memtable_size` | 4 MB | Size before flushing to SSTable |
| Block size | 4 KB | SSTable block size |
| Bloom filter | 10 bits/key | False positive rate ~1% |

### Tuning Tips

**High write throughput:**
```c
.memtable_size = 16 * 1024 * 1024,  // 16 MB - fewer flushes
.background_compaction = 1           // Non-blocking
```

**Low memory usage:**
```c
.memtable_size = 1 * 1024 * 1024,   // 1 MB
.max_sstables = 5                    // Frequent compaction
```

**Low latency:**
```c
.memtable_size = 2 * 1024 * 1024,   // 2 MB - small, fast
.durability_mode = SYNC_NONE         // No fsync overhead
```

---

## Data Directory Structure

```
data/
├── wal.log           # Write-Ahead Log
├── 00001.sst         # SSTable files
├── 00002.sst
└── 00003.sst
```

---

## Environment Variables

| Variable | Default | Description |
|----------|---------|-------------|
| `NDB_DATA_DIR` | `./data` | Data directory |
| `NDB_PORT` | `5555` | TCP port |
| `NDB_WORKERS` | `4` | Worker threads |
| `NDB_MAX_CLIENTS` | `100` | Max connections |

---

## Recommended Configurations

### Development
```c
LSMOptions opts = {
    .data_dir = "./dev_data",
    .memtable_size = 1 * 1024 * 1024,
    .max_sstables = 5,
    .durability_mode = SYNC_NONE,
    .background_compaction = 0
};
```

### Production (Balanced)
```c
LSMOptions opts = {
    .data_dir = "/var/lib/ndb",
    .memtable_size = 8 * 1024 * 1024,
    .max_sstables = 10,
    .durability_mode = SYNC_BATCHED,
    .background_compaction = 1
};
```

### Production (High Durability)
```c
LSMOptions opts = {
    .data_dir = "/var/lib/ndb",
    .memtable_size = 4 * 1024 * 1024,
    .max_sstables = 10,
    .durability_mode = SYNC_PER_WRITE,
    .background_compaction = 1
};
```

---

## Next Steps

- [Operations](05-operations.md) — Monitoring and metrics
- [Benchmarking](06-benchmarking.md) — Performance testing
