# Benchmarking

Three programs measure nDB. `make bench` builds them into `bin/`.

| Program | What it measures | Needs a server |
|---------|------------------|----------------|
| `bench_realistic` | The storage engine alone, one thread, no network | no |
| `benchmark` | One client sending one request at a time | yes, on port 5555 |
| `stress_test` | 10 to 500 clients at once, 1,000 requests each | yes, on port 5555 |

Start the server on an empty folder for the last two, because they write into it.

## Results

Measured on 29 December 2026 on two laptops, one run each: a MacBook Air (Apple M5, macOS) and a Ryzen 5 4600H with a Samsung NVMe SSD (Ubuntu 24.04, GCC 13).

The engine, with 16-byte keys and 100-byte values:

| | M5 | Ryzen 5 4600H |
|---|---|---|
| Half reads, half writes, first 2 seconds | 1,890,000 ops/s | 733,000 ops/s |
| The same after 8 seconds | 820,000 ops/s | 387,000 ops/s |
| 99th percentile latency | 2 µs | 4 µs |
| Writes, log never synced | 1,217,000/s | 355,000/s |
| Writes, log synced every time | 53,000/s | 790/s |
| Opening 1,000,000 keys and replaying the log | 12 ms | 40 ms |

Throughput halves within ten seconds. Every merge rewrites the whole database, so it costs more as the data grows. That's the price of having a single level of files.

Synced writes look far cheaper on macOS because `fsync` there doesn't wait for the drive's own cache.

Through the server, from the same machine:

| | M5 | Ryzen 5 4600H |
|---|---|---|
| One client, reads and writes | 48,000 to 62,000 requests/s | 18,000 to 20,000 requests/s |
| 500 clients | 105,000 requests/s, 5% turned away | 25,000 requests/s, 80% turned away |

"Turned away" is the overload reply, which the server sends when more than 256 requests are running. The stress test counts these as failures and doesn't retry them.

## Running it

```sh
make bench
./bin/bench_realistic --duration 10 --keys 1000000
```

| Option | Meaning |
|--------|---------|
| `--sustained`, `--p99`, `--recovery`, `--fsync` | Run only that part |
| `--duration SECONDS` | How long each part runs, 60 by default |
| `--keys N` | Keys for the recovery part, 100,000 by default |
| `--csv FILE` | Also write the samples of the sustained part to a file |

For the other two:

```sh
./bin/ndb -d ./bench-data -p 5555 &
./bin/benchmark
./bin/stress_test
```

Percentiles from `bench_realistic` are rounded up to a power of two. If you compare nDB with another database, match the durability: Redis without its append-only file is like `SYNC_NONE`, and `appendfsync always` is like `SYNC_PER_WRITE`.
