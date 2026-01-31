# Operations Guide

Production deployment, monitoring, and maintenance.

---

## Server-Side Metrics

Ndb-C exposes latency metrics via the `MSG_STATS` endpoint.

### Requesting Metrics

```javascript
// MSG_STATS = 10
const header = Buffer.alloc(5);
header[0] = 10;
header.writeUInt32BE(0, 1);  // Empty payload
client.write(header);
```

### Response Format

```json
{
  "get": {
    "count": 50000,
    "sum_us": 750000,
    "min_us": 5,
    "max_us": 2500,
    "p50_us": 15,
    "p95_us": 45,
    "p99_us": 120,
    "p999_us": 500
  },
  "put": {
    "count": 50000,
    "sum_us": 1250000,
    "min_us": 10,
    "max_us": 5000,
    "p50_us": 25,
    "p95_us": 80,
    "p99_us": 200,
    "p999_us": 800
  },
  "delete": {
    "count": 1000,
    "sum_us": 20000,
    "min_us": 8,
    "max_us": 300,
    "p50_us": 20,
    "p95_us": 60,
    "p99_us": 150,
    "p999_us": 400
  }
}
```

---

## Key Metrics to Monitor

| Metric | Healthy Range | Action if Exceeded |
|--------|---------------|-------------------|
| GET p99 | < 10ms | Check disk I/O, compact |
| PUT p99 | < 20ms | Check WAL, reduce durability |
| p999 | < 100ms | Investigate outliers |
| Throughput decay | < 10% | Tune compaction |

---

## Health Check

Use `MSG_PING` (8) for health checks:

```javascript
const header = Buffer.alloc(5);
header[0] = 8;  // MSG_PING
header.writeUInt32BE(0, 1);
client.write(header);

// Expect MSG_PONG (9) response
```

---

## Graceful Shutdown

1. Stop accepting new connections
2. Drain pending requests
3. Flush MemTable to SSTable
4. Sync WAL
5. Close files

Press **Ctrl+C** for graceful shutdown.

---

## Backup and Recovery

### Backup

1. **Hot backup** — Copy data directory while running
   ```powershell
   xcopy /E /I data\ backup\data_20260127\
   ```

2. **Cold backup** — Stop server, copy files
   ```powershell
   .\bin\ndb.exe --stop
   xcopy /E /I data\ backup\
   ```

### Recovery

1. Restore data directory
2. Start server — WAL replay happens automatically

```powershell
xcopy /E /I backup\data_20260127\ data\
.\bin\ndb.exe -d ./data
```

---

## Performance Tips

### Connection Pooling

```javascript
// Create pool on startup
const pool = [];
for (let i = 0; i < 10; i++) {
    const client = new NdbClient();
    await client.connect();
    pool.push(client);
}

// Reuse connections
function getClient() {
    return pool[Math.floor(Math.random() * pool.length)];
}
```

### Batch Writes

```javascript
// Avoid: 1000 round trips
for (const item of items) await db.put(item.key, item.value);

// Better: Pipeline writes
const promises = items.map(i => db.put(i.key, i.value));
await Promise.all(promises);
```

### Key Design

```javascript
// Good: Structured keys
db.put('user:123:profile', {...});
db.put('user:123:settings', {...});
db.put('order:456:items', {...});

// Bad: Giant nested objects
db.put('all_data', {users: [...], orders: [...]});
```

---

## Monitoring Checklist

- [ ] p99 latency < 10ms
- [ ] Throughput stable over time
- [ ] Disk usage not growing unbounded
- [ ] Connection count within limits
- [ ] No error responses in logs

---

## Next Steps

- [Benchmarking](06-benchmarking.md) — Performance testing
- [Configuration](04-configuration.md) — Tuning options
