# Benchmarking Guide

How to run and interpret Ndb-C benchmarks.

---

## Quick Benchmark

```powershell
# Build benchmark
zig cc -O3 -o bin/bench_realistic.exe tests/bench_realistic.c ^
  src/util/crc32.c src/util/buffer.c src/util/logger.c src/util/metrics.c ^
  src/storage/memtable.c src/storage/wal.c src/storage/bloom.c ^
  src/storage/sstable.c src/storage/lsm.c src/storage/compaction.c ^
  src/sql/parser.c src/sql/executor.c src/server/server.c ^
  -I./include -I./src -lws2_32

# Run all benchmarks (60 seconds each)
.\bin\bench_realistic.exe --duration 60
```

---

## Benchmark Scenarios

### 1. Sustained Throughput (Decay Test)

Measures throughput stability over time.

```powershell
.\bin\bench_realistic.exe --sustained --duration 600
```

**What it proves:** LSM handles sustained writes without degradation.

**Interpretation:**
| Decay | Rating |
|-------|--------|
| < 10% | EXCELLENT |
| 10-20% | GOOD |
| > 20% | NEEDS WORK |

---

### 2. p99 Under Load

Measures tail latency at saturation.

```powershell
.\bin\bench_realistic.exe --p99 --duration 60
```

**Pass criteria:**
- p99 < 10ms
- p999 < 50ms

---

### 3. Crash Recovery Time

Measures recovery after simulated crash.

```powershell
.\bin\bench_realistic.exe --recovery --keys 1000000
```

**Interpretation:**
| Recovery Time | Rating |
|---------------|--------|
| < 500ms | EXCELLENT |
| 500-2000ms | GOOD |
| > 2000ms | SLOW |

---

### 4. fsync Throughput

Compares throughput at different durability levels.

```powershell
.\bin\bench_realistic.exe --fsync --duration 10
```

**Expected results:**
| Mode | Throughput | Notes |
|------|------------|-------|
| SYNC_NONE | 100% | Baseline |
| SYNC_BATCHED | 90-100% | Minimal overhead |
| SYNC_PER_WRITE | 1-5% | fsync per op |

---

## Command Line Options

| Option | Description |
|--------|-------------|
| `--all` | Run all benchmarks (default) |
| `--sustained` | Sustained throughput only |
| `--p99` | Tail latency only |
| `--recovery` | Crash recovery only |
| `--fsync` | Durability comparison only |
| `--duration <sec>` | Test duration (default: 60) |
| `--keys <num>` | Keys for recovery (default: 100000) |
| `--csv <file>` | Output CSV for graphing |

---

## CSV Output

```powershell
.\bin\bench_realistic.exe --csv results.csv
```

Format:
```csv
scenario,timestamp_ms,ops_sec,p50_us,p95_us,p99_us,p999_us
sustained,1706345000000,125000,15,45,120,500
sustained,1706345010000,123000,16,48,125,520
```

Graph with Python:
```python
import pandas as pd
import matplotlib.pyplot as plt

df = pd.read_csv('results.csv')
plt.plot(df['timestamp_ms'], df['ops_sec'])
plt.xlabel('Time')
plt.ylabel('ops/sec')
plt.savefig('throughput.png')
```

---

## Fair Comparisons

When comparing to Redis/MongoDB/SQLite, use equivalent durability:

| Ndb-C Mode | Redis | MongoDB | SQLite |
|------------|-------|---------|--------|
| `SYNC_NONE` | AOF off | `j:false` | `synchronous=OFF` |
| `SYNC_BATCHED` | `everysec` | `j:true` | `synchronous=NORMAL` |
| `SYNC_PER_WRITE` | `always` | `w:majority,j:true` | `synchronous=FULL` |

> **Don't compare Ndb-C SYNC_BATCHED with Redis AOF-off** — that's unfair.

---

## Sample Results

```
╔═══════════════════════════════════════════════════════════╗
║       Ndb-C Realistic Benchmark Suite                     ║
╚═══════════════════════════════════════════════════════════╝

[sustained_throughput] 60 second mixed workload
  Start:  956,000 ops/sec
  End:    948,000 ops/sec
  Decay:  0.8% (EXCELLENT)
  p99:    max 2.0 us

[p99_under_load] Tail latency at 80% saturation
  Sustained: 765,000 ops/sec
  p99:  1.0 us (PASS)
  p999: 8.0 us (PASS)

[crash_recovery_time] Recovery after simulated crash
  Recovery time: 1 ms (EXCELLENT)

[fsync_throughput] Durability cost
  SYNC_NONE:      956,568 ops/sec (baseline)
  SYNC_BATCHED:   897,700 ops/sec (94%)
  SYNC_PER_WRITE:   1,277 ops/sec (0.1%)
```

---

## Next Steps

- [Configuration](04-configuration.md) — Tune for your workload
- [Operations](05-operations.md) — Production monitoring
