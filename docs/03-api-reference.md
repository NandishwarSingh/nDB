# API Reference

Complete reference for Ndb-C's binary protocol and message types.

---

## Protocol Overview

Ndb-C uses a simple **binary protocol** over TCP:

```
┌──────────────┬────────────────────┬─────────────────────┐
│ Type (1 byte)│ Length (4 bytes BE)│ Payload (JSON/SQL)  │
└──────────────┴────────────────────┴─────────────────────┘
```

- **Type**: Message type code (1-10)
- **Length**: Payload length in bytes (big-endian)
- **Payload**: JSON or raw SQL string

---

## Message Types

| Code | Name | Direction | Description |
|------|------|-----------|-------------|
| 1 | `MSG_QUERY` | Request | Execute SQL query |
| 2 | `MSG_QUERY_RESULT` | Response | SQL query result |
| 3 | `MSG_PUT` | Request | Store key-value pair |
| 4 | `MSG_GET` | Request | Retrieve value by key |
| 5 | `MSG_DELETE` | Request | Delete key |
| 6 | `MSG_OK` | Response | Success response |
| 7 | `MSG_ERROR` | Response | Error response |
| 8 | `MSG_PING` | Request | Health check |
| 9 | `MSG_PONG` | Response | Health check response |
| 10 | `MSG_STATS` | Request | Get server metrics |
| 11 | `MSG_BLOB_PUT` | Request | Upload blob chunk |
| 12 | `MSG_BLOB_GET` | Request | Download blob chunk |
| 13 | `MSG_BLOB_DELETE` | Request | Delete blob |
| 14 | `MSG_BLOB_INFO` | Request | Get blob metadata |
| 15 | `MSG_BLOB_STREAM` | Request | Stream all chunks |

> See [Blob Storage](09-blob-storage.md) for detailed blob API documentation.

---

## MSG_PUT (3)

Store a key-value pair.

### Request
```json
{
  "key": "user:123",
  "value": "{\"name\":\"Alice\",\"age\":30}"
}
```

### Response (MSG_OK)
```json
{
  "success": true
}
```

### Example (Node.js)
```javascript
const payload = JSON.stringify({ key: 'hello', value: 'world' });
const header = Buffer.alloc(5);
header[0] = 3; // MSG_PUT
header.writeUInt32BE(payload.length, 1);
socket.write(Buffer.concat([header, Buffer.from(payload)]));
```

---

## MSG_GET (4)

Retrieve a value by key.

### Request
```json
{
  "key": "user:123"
}
```

### Response (MSG_OK)
```json
{
  "value": "{\"name\":\"Alice\",\"age\":30}",
  "found": true
}
```

If key not found:
```json
{
  "value": null,
  "found": false
}
```

---

## MSG_DELETE (5)

Delete a key.

### Request
```json
{
  "key": "user:123"
}
```

### Response (MSG_OK)
```json
{
  "success": true
}
```

---

## MSG_QUERY (1)

Execute an SQL query.

### Request
Raw SQL string (not JSON):
```sql
SELECT * FROM kv WHERE key = 'user:123'
```

### Response (MSG_QUERY_RESULT)
```json
{
  "rows": [
    {"key": "user:123", "value": "{\"name\":\"Alice\"}"}
  ],
  "affected": 1
}
```

---

## MSG_PING (8)

Health check / keep-alive.

### Request
Empty payload (length = 0)

### Response (MSG_PONG = 9)
Empty payload

---

## MSG_STATS (10)

Get server-side latency metrics.

### Request
Empty payload (length = 0)

### Response
```json
{
  "get": {
    "count": 50000,
    "p50_us": 15,
    "p95_us": 45,
    "p99_us": 120,
    "p999_us": 500
  },
  "put": {
    "count": 50000,
    "p50_us": 25,
    "p95_us": 80,
    "p99_us": 200,
    "p999_us": 800
  },
  "delete": {
    "count": 1000,
    "p50_us": 20,
    "p95_us": 60,
    "p99_us": 150,
    "p999_us": 400
  }
}
```

---

## Error Responses

### MSG_ERROR (7)
```json
{
  "error": "Key not found",
  "code": 404
}
```

### Common Error Codes

| Code | Description |
|------|-------------|
| 400 | Bad request (malformed JSON) |
| 404 | Key not found |
| 500 | Internal server error |

---

## Example Clients

### Node.js

```javascript
class NdbClient {
    constructor(host = 'localhost', port = 5555) {
        this.socket = new net.Socket();
        this.pending = [];
    }

    connect() {
        return new Promise((resolve) => {
            this.socket.connect(5555, 'localhost', resolve);
            this.socket.on('data', (data) => this.handleResponse(data));
        });
    }

    send(type, payload) {
        return new Promise((resolve) => {
            const data = Buffer.from(JSON.stringify(payload));
            const header = Buffer.alloc(5);
            header[0] = type;
            header.writeUInt32BE(data.length, 1);
            this.pending.push(resolve);
            this.socket.write(Buffer.concat([header, data]));
        });
    }

    put(key, value) { return this.send(3, { key, value }); }
    get(key) { return this.send(4, { key }); }
    delete(key) { return this.send(5, { key }); }
}
```

### Python

```python
import socket, struct, json

class NdbClient:
    def __init__(self, host='localhost', port=5555):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.connect((host, port))
    
    def _send(self, msg_type, data):
        payload = json.dumps(data).encode('utf-8')
        header = struct.pack('>BI', msg_type, len(payload))
        self.sock.send(header + payload)
        
        resp_header = self.sock.recv(5)
        _, resp_len = struct.unpack('>BI', resp_header)
        return json.loads(self.sock.recv(resp_len))
    
    def put(self, key, value): return self._send(3, {'key': key, 'value': value})
    def get(self, key): return self._send(4, {'key': key})
    def delete(self, key): return self._send(5, {'key': key})
```

---

## Next Steps

- [Configuration](04-configuration.md) — Durability modes
- [SQL Reference](07-sql-reference.md) — SQL syntax
- [Blob Storage](09-blob-storage.md) — Large file storage
