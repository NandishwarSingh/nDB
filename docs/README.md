# Ndb-C Documentation

> **High-performance LSM-Tree storage engine in C**

## Quick Links

| Document | Description |
|----------|-------------|
| [Quickstart](01-quickstart.md) | Build and run in 5 minutes |
| [Architecture](02-architecture.md) | LSM-Tree design and data flow |
| [API Reference](03-api-reference.md) | Wire protocol and message types |
| [Configuration](04-configuration.md) | Tuning options and durability modes |
| [Operations](05-operations.md) | Monitoring, metrics, and production tips |
| [Benchmarking](06-benchmarking.md) | Performance testing guide |
| [SQL Reference](07-sql-reference.md) | Supported SQL syntax |
| [Internals](08-internals.md) | WAL, SSTable, and compaction details |
| [Blob Storage](09-blob-storage.md) | Large file storage (images, videos) |

---

## Feature Matrix

| Feature | Status | Description |
|---------|--------|-------------|
| LSM-Tree storage | ✅ | Fast writes via memtable + SSTable |
| Write-Ahead Log | ✅ | Crash recovery with durability modes |
| Bloom filter | ✅ | Fast negative lookups |
| Background compaction | ✅ | Non-blocking SSTable merging |
| TCP server | ✅ | Multi-threaded worker pool |
| Binary protocol | ✅ | Low-overhead message format |
| SQL interface | ✅ | SELECT, INSERT, DELETE |
| Server-side metrics | ✅ | p50/p95/p99/p999 latency |
| **Blob storage** | ✅ | Direct-to-disk chunked files |
| **Stall prevention** | ✅ | Dual memtable + preemptive compaction |

---

## Requirements

- **OS**: Windows 10+ or Linux
- **Compiler**: Zig 0.11+ (or MSVC on Windows)
- **Runtime**: No external dependencies

---

## Getting Help

- Check [Troubleshooting](01-quickstart.md#troubleshooting) for common issues
- Review [Configuration](04-configuration.md) for tuning
- Run [Benchmarks](06-benchmarking.md) to verify performance
