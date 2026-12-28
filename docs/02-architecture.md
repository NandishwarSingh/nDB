# Architecture

nDB is a log-structured merge tree. Writes are collected in memory and written out as sorted files, so the disk only ever sees sequential writes.

## Writing

```mermaid
sequenceDiagram
    participant Client
    participant Server
    participant Log
    participant Memtable
    participant SSTable
    Client->>Server: PUT
    Server->>Log: append
    Server->>Memtable: insert
    Server->>Client: ok
    Note over Memtable,SSTable: when the memtable is full
    Memtable->>SSTable: write a sorted file, then drop the log
```

1. The write is appended to the log, so it can be replayed after a crash.
2. It goes into the memtable, a skip list sorted by key.
3. The client gets its reply.

When the memtable reaches its limit (4 MB by default) a new one takes over, and the full one is written to disk as an SSTable. The write that filled it waits for this. Other threads keep reading and writing meanwhile.

A delete is a write too: it stores a marker called a tombstone, because an older file may still have the key.

## Reading

1. Look in the memtable, then in the one being written to disk, if there is one.
2. Go through the SSTables from newest to oldest. Each has a Bloom filter that rules out most files that don't have the key.
3. In a file that might have it, do a binary search over the index.

The first match wins, and a tombstone counts as "not found".

## Merging files

Every SSTable makes reads a little slower, so when there are more than `max_sstables` (10 by default) they are all merged into one. The newest value of each key is kept. Overwritten values and tombstones are dropped.

There is a single level, so each merge rewrites all the data. That's simple and keeps reads fast, but the cost of a merge grows with the size of the database. The merge also happens in memory. Both are why nDB suits data that fits in RAM.

The write that triggers a merge waits for it. With `background_compaction` on, a separate thread does it instead, and starts at 80% of the limit so it stays ahead. The server leaves this off.

## Threads

- The main thread accepts connections.
- Each client gets a thread, which reads a request, runs it and replies.
- At most 256 requests run at once. Past that the server answers `{"error":"Server overloaded","code":503}` straight away rather than letting them queue.

Reads share a lock and writes take it alone. The slow parts, writing a file and merging, happen outside it. [Internals](08-internals.md#locks) has the details.
