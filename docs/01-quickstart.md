# Quickstart Guide

Get Ndb-C running in 5 minutes.

---

## Prerequisites

- **Windows 10+** or **Linux**
- **Zig compiler** (0.11+) — [Download](https://ziglang.org/download/)
- **PowerShell** (Windows) or **Terminal** (Linux)

---

## 1. Build

```powershell
cd C:\path\to\Ndb-C

# Build release version
zig cc -O3 -o bin/ndb.exe ^
  src/util/crc32.c src/util/buffer.c src/util/logger.c src/util/metrics.c ^
  src/storage/memtable.c src/storage/wal.c src/storage/bloom.c ^
  src/storage/sstable.c src/storage/lsm.c src/storage/compaction.c ^
  src/sql/parser.c src/sql/executor.c src/server/server.c src/main.c ^
  -I./include -I./src -lws2_32
```

Verify:
```powershell
.\bin\ndb.exe --help
```

---

## 2. Start Server

```powershell
.\bin\ndb.exe -d ./data -p 5555
```

Output:
```
=== Ndb-C Database Server ===
Data directory: ./data
Listening on port 5555
Ready for connections...
```

---

## 3. First Commands

### Node.js Client

```javascript
const net = require('net');

const client = new net.Socket();
client.connect(5555, 'localhost', () => {
    // PUT request
    const payload = JSON.stringify({ key: 'hello', value: 'world' });
    const header = Buffer.alloc(5);
    header[0] = 3; // MSG_PUT
    header.writeUInt32BE(payload.length, 1);
    client.write(Buffer.concat([header, Buffer.from(payload)]));
});

client.on('data', (data) => {
    console.log('Response:', data.slice(5).toString());
    client.destroy();
});
```

### Python Client

```python
import socket, struct, json

sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
sock.connect(('localhost', 5555))

# PUT request
payload = json.dumps({'key': 'hello', 'value': 'world'}).encode()
header = struct.pack('>BI', 3, len(payload))  # MSG_PUT = 3
sock.send(header + payload)

# Response
resp = sock.recv(1024)
print('Response:', resp[5:].decode())
sock.close()
```

---

## 4. Command Line Options

| Option | Default | Description |
|--------|---------|-------------|
| `-d <path>` | `./data` | Data directory |
| `-p <port>` | `5555` | TCP port |
| `-h` | — | Show help |

---

## Troubleshooting

### "Connection refused"
Server not running. Start it first:
```powershell
.\bin\ndb.exe
```

### "Address already in use"
Port 5555 occupied:
```powershell
# Use different port
.\bin\ndb.exe -p 6666

# Or find/kill existing process
netstat -ano | findstr :5555
taskkill /PID <pid> /F
```

### "Permission denied"
Create data directory first:
```powershell
mkdir data
.\bin\ndb.exe -d ./data
```

---

## Next Steps

- [API Reference](03-api-reference.md) — Message types and protocol
- [Configuration](04-configuration.md) — Durability modes and tuning
- [Benchmarking](06-benchmarking.md) — Performance testing
