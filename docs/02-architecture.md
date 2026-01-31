# Architecture Overview

Ndb-C is a **Log-Structured Merge Tree (LSM-Tree)** storage engine optimized for write-heavy workloads.

---

## High-Level Design

```mermaid
flowchart TB
    subgraph Client
        A[TCP Client]
    end
    
    subgraph Server["Ndb-C Server"]
        B[Worker Pool]
        C[LSM Engine]
        D[MemTable]
        E[WAL]
        F[SSTable L0]
        G[SSTable L1]
    end
    
    A -->|Binary Protocol| B
    B --> C
    C --> D
    C --> E
    D -.->|Flush| F
    F -.->|Compact| G
```

---

## Write Path

```mermaid
sequenceDiagram
    participant Client
    participant Server
    participant WAL
    participant MemTable
    participant SSTable
    
    Client->>Server: PUT(key, value)
    Server->>WAL: Append entry
    WAL-->>Server: OK
    Server->>MemTable: Insert
    MemTable-->>Server: OK
    Server->>Client: Success
    
    Note over MemTable,SSTable: When MemTable full...
    MemTable->>SSTable: Flush to disk
```

### Write Flow

1. **WAL Append** — Write logged for crash recovery
2. **MemTable Insert** — Skip list for fast in-memory lookup
3. **Response** — Client gets success immediately
4. **Background Flush** — MemTable → SSTable when full

---

## Read Path

```mermaid
sequenceDiagram
    participant Client
    participant Server
    participant MemTable
    participant BloomFilter
    participant SSTable
    
    Client->>Server: GET(key)
    Server->>MemTable: Lookup
    alt Key found
        MemTable-->>Server: Value
    else Key not found
        Server->>BloomFilter: May contain?
        alt Bloom says NO
            BloomFilter-->>Server: Definitely missing
        else Bloom says MAYBE
            Server->>SSTable: Binary search
            SSTable-->>Server: Value or miss
        end
    end
    Server->>Client: Response
```

### Read Flow

1. **MemTable** — Check in-memory data first
2. **Bloom Filter** — Quick negative lookup (avoids disk I/O)
3. **SSTable Search** — Binary search in sorted files

---

## Data Structures

### MemTable (Skip List)

Fast O(log n) insert/lookup with probabilistic balancing.

```
Level 3: ─────────────────────────────────▶
Level 2: ────────────▶ ───────────────────▶
Level 1: ────▶ ──────▶ ──────▶ ───────────▶
Level 0: ──▶──▶──▶──▶──▶──▶──▶──▶──▶──▶──▶
Keys:     A   B   C   D   E   F   G   H   I
```

### SSTable

Immutable sorted file with index and bloom filter.

```
┌─────────────────────────────────────────┐
│ Data Blocks                             │
│ ┌─────────┬─────────┬─────────┐        │
│ │ Block 0 │ Block 1 │ Block 2 │ ...    │
│ │ K1:V1   │ K50:V50 │ K100... │        │
│ └─────────┴─────────┴─────────┘        │
├─────────────────────────────────────────┤
│ Index (key → block offset)              │
├─────────────────────────────────────────┤
│ Bloom Filter (serialized)               │
├─────────────────────────────────────────┤
│ Footer (magic, offsets, checksum)       │
└─────────────────────────────────────────┘
```

---

## Background Compaction

Compaction merges SSTables to:
- Remove duplicate keys (keep newest)
- Reclaim space from deleted keys (tombstones)
- Reduce read amplification

```mermaid
flowchart LR
    subgraph "Before Compaction"
        A[SST 1: A=1, B=2]
        B[SST 2: B=3, C=4]
        C[SST 3: A=5, D=6]
    end
    
    subgraph "After Compaction"
        D[SST New: A=5, B=3, C=4, D=6]
    end
    
    A --> D
    B --> D
    C --> D
```

When `background_compaction = 1`, compaction runs in a separate thread.

---

## Durability Modes

| Mode | fsync Behavior | Throughput | Durability |
|------|----------------|------------|------------|
| `SYNC_NONE` | Never | Highest | May lose recent writes |
| `SYNC_BATCHED` | On flush | High | Lose at most 1 batch |
| `SYNC_PER_WRITE` | Every write | Lowest | No data loss |

---

## Thread Model

```mermaid
flowchart TB
    subgraph "Main Thread"
        A[Accept Connections]
    end
    
    subgraph "Worker Pool"
        W1[Worker 1]
        W2[Worker 2]
        W3[Worker 3]
        W4[Worker 4]
    end
    
    subgraph "Background"
        C[Compaction Worker]
    end
    
    A --> W1
    A --> W2
    A --> W3
    A --> W4
    
    W1 --> C
    W2 --> C
    W3 --> C
    W4 --> C
```

- **Main thread** — Accepts TCP connections
- **Worker pool** — Processes requests in parallel
- **Compaction worker** — Background SSTable merging

---

## Next Steps

- [API Reference](03-api-reference.md) — Protocol details
- [Internals](08-internals.md) — File formats and algorithms
