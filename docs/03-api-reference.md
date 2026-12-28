# Protocol

The server speaks a small binary protocol over TCP. Requests on one connection are answered in order.

## Messages

Every message, in both directions, is a 5-byte header and a body:

| Bytes | Content |
|-------|---------|
| 0 | Message type |
| 1 to 4 | Length of the body, big-endian |
| 5 onwards | Body, usually JSON |

A body can be up to 16 MB. The server closes the connection if the length is bigger than that.

| Type | Name | Direction | Body |
|------|------|-----------|------|
| 1 | `MSG_QUERY` | request | SQL text |
| 3 | `MSG_PUT` | request | `{"key":"...","value":"..."}` |
| 4 | `MSG_GET` | request | `{"key":"..."}` |
| 5 | `MSG_DELETE` | request | `{"key":"..."}` |
| 6 | `MSG_OK` | reply | JSON |
| 7 | `MSG_ERROR` | reply | `{"error":"..."}` |
| 8 | `MSG_PING` | request | empty |
| 9 | `MSG_PONG` | reply | `{}` |
| 10 | `MSG_STATS` | request | empty |
| 11 to 15 | `MSG_BLOB_*` | request | see [Blob storage](09-blob-storage.md#over-the-network) |

## PUT, GET and DELETE

Keys and values are JSON strings. To store a document, encode it as a string first, the way the clients below do. Binary data that isn't valid text belongs in a [blob](09-blob-storage.md).

| Request | Reply |
|---------|-------|
| PUT `{"key":"user:1","value":"Asha"}` | `{"status":"ok"}` |
| GET `{"key":"user:1"}` | `{"status":"ok","value":"Asha"}` |
| GET `{"key":"nobody"}` | `{"status":"not_found"}` |
| DELETE `{"key":"user:1"}` | `{"status":"ok"}`, whether or not the key existed |

A missing key is a `MSG_OK`, not an error.

## QUERY

The body is one [SQL statement](07-sql-reference.md) as plain text. Each row in the reply is an array of its values:

```json
{"status":"ok","rows":[["user:1","Asha"],["user:2","Ravi"]],"affected":0}
```

`affected` is the number of keys a statement wrote or deleted.

## STATS

Latency is measured inside the server and counted since it started. The keys are `get_latency`, `put_latency`, `delete_latency` and `counters`:

```json
{
  "get_latency": {"count": 2, "avg_us": 0.50, "min_us": 0, "max_us": 1, "p50_us": 1, "p95_us": 1, "p99_us": 1, "p999_us": 1},
  "counters": {"total_gets": 2, "total_puts": 1, "total_deletes": 0, "get_hits": 2, "get_misses": 0}
}
```

Percentiles are rounded up to a power of two, so read a `p99_us` of 64 as "between 32 and 64 microseconds".

## Errors

`MSG_ERROR` carries a message for a person to read, such as `{"error":"Unknown command"}`. The connection stays open. Only the overload reply has a code, `{"error":"Server overloaded","code":503}`. It means more than 256 requests were running, so wait a moment and send it again.

## Clients

Both keep one connection and store any value JSON can hold.

### Python

```python
import json, socket, struct

class NdbClient:
    def __init__(self, host="localhost", port=5555):
        self.sock = socket.create_connection((host, port))
        self.reader = self.sock.makefile("rb")

    def request(self, kind, body=""):
        data = body.encode()
        self.sock.sendall(struct.pack(">BI", kind, len(data)) + data)
        kind, length = struct.unpack(">BI", self.reader.read(5))
        reply = json.loads(self.reader.read(length))
        if kind == 7:
            raise RuntimeError(reply["error"])
        return reply

    def put(self, key, value):
        self.request(3, json.dumps({"key": key, "value": json.dumps(value)}))

    def get(self, key):
        reply = self.request(4, json.dumps({"key": key}))
        return json.loads(reply["value"]) if "value" in reply else None

    def delete(self, key):
        self.request(5, json.dumps({"key": key}))

    def query(self, sql):
        return self.request(1, sql)["rows"]

db = NdbClient()
db.put("user:1", {"name": "Asha", "age": 30})
print(db.get("user:1")["name"])
print(db.query("SELECT * FROM kv WHERE key = 'user:1'"))
```

### Node.js

A `data` event can hold half a reply or several, so the client collects bytes until it has a whole one.

```javascript
const net = require('net');

class NdbClient {
  constructor(host = 'localhost', port = 5555) {
    this.waiting = [];
    this.received = Buffer.alloc(0);
    this.socket = net.connect(port, host);
    this.socket.setNoDelay(true);
    this.socket.on('data', (data) => this.receive(data));
    this.socket.on('error', (error) => this.waiting.splice(0).forEach((w) => w.reject(error)));
  }

  receive(data) {
    this.received = Buffer.concat([this.received, data]);
    while (this.received.length >= 5) {
      const end = 5 + this.received.readUInt32BE(1);
      if (this.received.length < end) return;
      const reply = JSON.parse(this.received.subarray(5, end).toString());
      const { resolve, reject } = this.waiting.shift();
      if (this.received[0] === 7) reject(new Error(reply.error));
      else resolve(reply);
      this.received = this.received.subarray(end);
    }
  }

  request(kind, body = '') {
    const data = Buffer.from(body);
    const header = Buffer.alloc(5);
    header[0] = kind;
    header.writeUInt32BE(data.length, 1);
    this.socket.write(Buffer.concat([header, data]));
    return new Promise((resolve, reject) => this.waiting.push({ resolve, reject }));
  }

  async put(key, value) {
    await this.request(3, JSON.stringify({ key, value: JSON.stringify(value) }));
  }

  async get(key) {
    const reply = await this.request(4, JSON.stringify({ key }));
    return 'value' in reply ? JSON.parse(reply.value) : null;
  }

  async delete(key) {
    await this.request(5, JSON.stringify({ key }));
  }

  close() {
    this.socket.end();
  }
}

async function main() {
  const db = new NdbClient();
  await db.put('user:1', { name: 'Asha', age: 30 });
  console.log((await db.get('user:1')).name);
  db.close();
}

main();
```
