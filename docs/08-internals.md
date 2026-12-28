# Internals

File formats, locking and crash recovery, for anyone reading the code.

## Files

```text
data/
  wal.ndb                 the log
  wal.ndb.flushing        the log of a memtable being written to disk, if any
  sstable_00000004.ndb    sorted files, a higher number is newer
  blob_data/              only if a C program uses BlobStore
```

## The log

`src/storage/wal.c`. Each write is a header and a payload:

| Field | Size | |
|-------|------|---|
| magic | 4 | `NDBW` |
| number | 8 | Goes up by one with every write |
| type | 1 | 1 for put, 2 for delete |
| length | 4 | Size of the payload |
| checksum | 4 | CRC32 of the payload |
| payload | | Key length, key, value length, value |

Replay stops at the first entry that is cut short or has a wrong checksum. That's what a crash in the middle of a write leaves behind.

## SSTables

`src/storage/sstable.c`. A file has four parts:

| Part | Content |
|------|---------|
| Data | Entries in key order: key length, value length, tombstone flag, key, value |
| Index | One entry per key: key length, offset into the data, key |
| Bloom filter | About 10 bits per key, 1% false positives |
| Footer | `NDBS`, version, number of entries, where the index and the filter start, CRC32 of the footer |

Files are memory-mapped. When one is opened, nDB notes where each index entry starts, 8 bytes per key, so a lookup can do a binary search. The data itself has no checksum, only the footer does.

## The memtable

`src/storage/memtable.c`. A skip list with up to 16 levels. Its nodes, keys and values come from an arena, a chain of memory blocks that is freed in one go. A tombstone is an entry with no value. An empty value is a value.

## Flushing

1. Under the write lock, set the log aside as `wal.ndb.flushing`, start an empty one, and swap in a new memtable.
2. Without the lock, write the old memtable to an SSTable and sync it.
3. Under the lock, add the new file to the list and drop the old memtable.
4. Delete the old log.

A crash at any point leaves either the old log or the finished file. On the next start both logs are replayed, oldest first, into a new SSTable.

## Merging

Read every file from oldest to newest into one memtable, so newer values replace older ones, and write that out. Because every older file is part of the merge, tombstones can go. The merged file is opened before the old ones are deleted.

## Locks

| Lock | Held for |
|------|----------|
| Read-write lock | Shared for a lookup, alone for a write or for swapping memtables and files |
| Maintenance mutex | A flush or a merge, so only one runs at a time. Always taken before the read-write lock |
| Compaction worker's mutex | Waking the background thread |

Threads, atomics and clocks go through `include/platform.h`, which has a pthreads and a Windows version of each.
