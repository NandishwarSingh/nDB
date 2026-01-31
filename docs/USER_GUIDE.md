# Ndb-C Database - Complete Beginner's Guide

## Table of Contents

1. [What is a Database?](#what-is-a-database)
2. [What is Ndb-C?](#what-is-ndb-c)
3. [Installation](#installation)
4. [Starting the Server](#starting-the-server)
5. [Connecting to the Database](#connecting-to-the-database)
6. [Basic Concepts](#basic-concepts)
7. [Storing Data (PUT/INSERT)](#storing-data)
8. [Retrieving Data (GET/SELECT)](#retrieving-data)
9. [Deleting Data](#deleting-data)
10. [Using SQL Commands](#using-sql-commands)
11. [Using the Binary Protocol](#using-the-binary-protocol)
12. [Building Client Applications](#building-client-applications)
13. [Configuration Options](#configuration-options)
14. [Troubleshooting](#troubleshooting)
15. [Performance Tips](#performance-tips)
16. [Architecture Overview](#architecture-overview)

---

## What is a Database?

A **database** is like a digital filing cabinet that stores information so you can:
- **Save** data for later
- **Find** data quickly when you need it
- **Update** data when it changes
- **Delete** data you no longer need

### Real-World Examples

| What You Want to Store | Without Database | With Database |
|------------------------|------------------|---------------|
| User logins | Text file (slow, unsecure) | Fast lookup by username |
| Product catalog | Spreadsheet (crashes with lots of data) | Handles millions of products |
| Game high scores | Hard-coded in game | Survives game restarts |

### Types of Databases

1. **Key-Value Stores** (like Ndb-C) - Simple: store a value with a key
   - Example: `user_123 → {name: "John", age: 25}`
   
2. **Relational Databases** (like MySQL, PostgreSQL) - Tables with rows and columns
   
3. **Document Databases** (like MongoDB) - Store JSON documents

**Ndb-C is a Key-Value database** - the simplest and fastest type!

---

## What is Ndb-C?

Ndb-C is a **high-performance database** written in C that:

- Stores data as **key-value pairs** (like a dictionary)
- Uses an **LSM-Tree** for fast writes
- Runs as a **server** that clients connect to
- Supports both **SQL** and **binary protocols**

### Key Features

| Feature | What It Means |
|---------|---------------|
| LSM-Tree | Very fast writes (100k+ per second) |
| WAL (Write-Ahead Log) | Data is safe even if power goes out |
| Bloom/Cuckoo Filter | Fast "does key exist?" checks |
| TCP Server | Connect from any programming language |

---

## Installation

### Prerequisites

You need:
- **Windows 10/11** or **Linux**
- **Zig compiler** (for building from source)
- **Command Prompt** or **PowerShell** (Windows) / **Terminal** (Linux)

### Step 1: Download or Clone the Code

```powershell
# If you have Git installed:
git clone <repository-url>
cd Ndb-C

# Or download and extract the ZIP file
```

### Step 2: Build the Database

Open PowerShell and run:

```powershell
# Navigate to the project folder
cd C:\Users\YourName\Desktop\cDB\Ndb-C

# Build the database server (release version)
zig cc -O3 -o bin/ndb.exe src/util/crc32.c src/util/buffer.c src/util/logger.c src/util/slab.c src/storage/memtable.c src/storage/wal.c src/storage/bloom.c src/storage/cuckoo.c src/storage/compression.c src/storage/sstable.c src/storage/lsm.c src/sql/parser.c src/sql/executor.c src/server/server.c src/io/aio_windows.c src/main.c -I./include -I./src -lws2_32
```

### Step 3: Verify the Build

```powershell
# Check if the executable was created
dir bin\ndb.exe
```

You should see:
```
Mode                 LastWriteTime         Length Name
----                 -------------         ------ ----
-a----         1/26/2026   3:00 AM         150000 ndb.exe
```

---

## Starting the Server

The database runs as a **server** - a program that waits for connections and processes requests.

### Basic Start Command

```powershell
cd C:\Users\YourName\Desktop\cDB\Ndb-C
.\bin\ndb.exe
```

### With Options

```powershell
.\bin\ndb.exe -d ./mydata -p 5555
```

### Command Line Options

| Option | Meaning | Default | Example |
|--------|---------|---------|---------|
| `-d` | Data directory (where files are stored) | `./data` | `-d ./mydata` |
| `-p` | Port number (network address) | `5555` | `-p 6666` |
| `-h` | Show help | - | `-h` |

### What You'll See

```
=== Ndb-C Database Server ===
Data directory: ./mydata
Listening on port 5555
Ready for connections...
```

### Running in Background (Windows)

```powershell
# Start in a new window
Start-Process -FilePath ".\bin\ndb.exe" -ArgumentList "-d ./data -p 5555"

# Or use the batch file
.\start_server.bat
```

### Stopping the Server

- Press **Ctrl+C** in the terminal window
- Or close the terminal window

---

## Connecting to the Database

Once the server is running, you can connect using:
1. **Node.js client** (included)
2. **Any TCP client** (telnet, netcat)
3. **Your own program** (Python, Java, C, etc.)

### Using the Node.js Client

```powershell
# Make sure Node.js is installed
node --version

# Run the test client
node stress_test.js
```

### Using Telnet (for testing)

```powershell
# Connect to the server
telnet localhost 5555
```

---

## Basic Concepts

### Key-Value Pairs

A **key-value pair** is like a labeled box:
- **Key** = the label (unique identifier)
- **Value** = what's inside the box

```
┌─────────────────────────────────────┐
│  Key: "user_001"                    │
│  Value: {"name":"Alice","age":30}   │
└─────────────────────────────────────┘
```

### Examples of Keys and Values

| Key | Value | Use Case |
|-----|-------|----------|
| `"user_123"` | `{"name":"John","email":"john@example.com"}` | User profile |
| `"product_456"` | `{"name":"Laptop","price":999}` | Product info |
| `"session_abc123"` | `{"user_id":123,"expires":"2026-01-27"}` | Login session |
| `"counter_visits"` | `"1000000"` | Page visit counter |

### Data Types

Ndb-C stores everything as **bytes**. You typically store:
- **JSON strings** (most common)
- **Plain text**
- **Numbers as strings**
- **Binary data** (images, files)

---

## Storing Data

### Method 1: Binary Protocol (PUT)

The binary protocol uses **message types**:

| Type | Code | Description |
|------|------|-------------|
| `MSG_PUT` | `3` | Store a key-value pair |
| `MSG_GET` | `4` | Retrieve a value by key |
| `MSG_DELETE` | `5` | Delete a key |

### Message Format

```
┌──────────────┬────────────────────┬─────────────────────┐
│ Type (1 byte)│ Length (4 bytes)   │ Payload (JSON)      │
│     0x03     │   0x00 0x00 0x00 20│ {"key":"...","val"} │
└──────────────┴────────────────────┴─────────────────────┘
```

### Example: Storing Data with Node.js

```javascript
const net = require('net');

// Connect to database
const client = new net.Socket();
client.connect(5555, 'localhost', () => {
    console.log('Connected to Ndb-C!');
    
    // Create PUT message
    const payload = JSON.stringify({
        key: "user_001",
        value: JSON.stringify({name: "Alice", age: 30})
    });
    
    // Build header
    const header = Buffer.alloc(5);
    header[0] = 3;  // MSG_PUT
    header.writeUInt32BE(payload.length, 1);
    
    // Send
    client.write(Buffer.concat([header, Buffer.from(payload)]));
});

// Receive response
client.on('data', (data) => {
    const type = data[0];
    const length = data.readUInt32BE(1);
    const response = data.slice(5, 5 + length).toString();
    console.log('Response:', response);
});
```

### Method 2: SQL Protocol (INSERT)

```sql
INSERT INTO kv (key, value) VALUES ('user_001', '{"name":"Alice","age":30}');
```

---

## Retrieving Data

### Method 1: Binary Protocol (GET)

```javascript
const payload = JSON.stringify({ key: "user_001" });

const header = Buffer.alloc(5);
header[0] = 4;  // MSG_GET
header.writeUInt32BE(payload.length, 1);

client.write(Buffer.concat([header, Buffer.from(payload)]));
```

### Response

```json
{
    "value": "{\"name\":\"Alice\",\"age\":30}",
    "found": true
}
```

### Method 2: SQL Protocol (SELECT)

```sql
SELECT * FROM kv WHERE key = 'user_001';
```

---

## Deleting Data

### Binary Protocol (DELETE)

```javascript
const payload = JSON.stringify({ key: "user_001" });

const header = Buffer.alloc(5);
header[0] = 5;  // MSG_DELETE
header.writeUInt32BE(payload.length, 1);

client.write(Buffer.concat([header, Buffer.from(payload)]));
```

### SQL Protocol

```sql
DELETE FROM kv WHERE key = 'user_001';
```

---

## Using SQL Commands

Ndb-C supports a subset of SQL for familiar syntax.

### Supported Commands

| Command | Example | Description |
|---------|---------|-------------|
| `INSERT` | `INSERT INTO kv (key, value) VALUES ('k1', 'v1')` | Store data |
| `SELECT` | `SELECT * FROM kv WHERE key = 'k1'` | Get data |
| `DELETE` | `DELETE FROM kv WHERE key = 'k1'` | Remove data |

### Sending SQL via Binary Protocol

```javascript
const sql = "INSERT INTO kv (key, value) VALUES ('hello', 'world')";

const header = Buffer.alloc(5);
header[0] = 1;  // MSG_QUERY (SQL)
header.writeUInt32BE(sql.length, 1);

client.write(Buffer.concat([header, Buffer.from(sql)]));
```

---

## Using the Binary Protocol

### Message Types Reference

| Type | Code | Request Format | Response Format |
|------|------|----------------|-----------------|
| `MSG_QUERY` | `1` | SQL string | Result JSON |
| `MSG_OK` | `2` | - | Success response |
| `MSG_PUT` | `3` | `{"key":"...","value":"..."}` | `{"success":true}` |
| `MSG_GET` | `4` | `{"key":"..."}` | `{"value":"...","found":true/false}` |
| `MSG_DELETE` | `5` | `{"key":"..."}` | `{"success":true}` |
| `MSG_PING` | `6` | `{}` | `{}` (PONG) |
| `MSG_ERROR` | `7` | - | `{"error":"..."}` |

### Protocol Flow

```
Client                          Server
  |                               |
  |-- [Header + Payload] -------->|
  |                               | (process request)
  |<-- [Header + Response] -------|
  |                               |
```

### Header Format

```
Byte 0:     Message Type (1 byte)
Bytes 1-4:  Payload Length (4 bytes, big-endian)
Bytes 5+:   Payload (JSON or SQL)
```

### Code Example: Complete Client

```javascript
const net = require('net');

class NdbClient {
    constructor(host = 'localhost', port = 5555) {
        this.host = host;
        this.port = port;
        this.socket = null;
        this.callbacks = [];
    }

    connect() {
        return new Promise((resolve, reject) => {
            this.socket = new net.Socket();
            this.socket.connect(this.port, this.host, resolve);
            this.socket.on('error', reject);
            this.socket.on('data', (data) => this.handleData(data));
        });
    }

    handleData(data) {
        const length = data.readUInt32BE(1);
        const payload = data.slice(5, 5 + length).toString();
        const callback = this.callbacks.shift();
        if (callback) callback(JSON.parse(payload));
    }

    send(type, data) {
        return new Promise((resolve) => {
            const payload = Buffer.from(JSON.stringify(data));
            const header = Buffer.alloc(5);
            header[0] = type;
            header.writeUInt32BE(payload.length, 1);
            this.callbacks.push(resolve);
            this.socket.write(Buffer.concat([header, payload]));
        });
    }

    put(key, value) {
        return this.send(3, { key, value });
    }

    get(key) {
        return this.send(4, { key });
    }

    delete(key) {
        return this.send(5, { key });
    }

    close() {
        this.socket.destroy();
    }
}

// Usage
async function main() {
    const db = new NdbClient();
    await db.connect();
    
    // Store data
    await db.put('greeting', 'Hello, World!');
    console.log('Stored greeting');
    
    // Get data
    const result = await db.get('greeting');
    console.log('Retrieved:', result.value);
    
    // Delete data
    await db.delete('greeting');
    console.log('Deleted greeting');
    
    db.close();
}

main();
```

---

## Building Client Applications

### Python Client

```python
import socket
import struct
import json

class NdbClient:
    MSG_PUT = 3
    MSG_GET = 4
    MSG_DELETE = 5
    
    def __init__(self, host='localhost', port=5555):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.connect((host, port))
    
    def _send(self, msg_type, data):
        payload = json.dumps(data).encode('utf-8')
        header = struct.pack('>BI', msg_type, len(payload))
        self.sock.send(header + payload)
        
        # Receive response
        resp_header = self.sock.recv(5)
        resp_type, resp_len = struct.unpack('>BI', resp_header)
        resp_data = self.sock.recv(resp_len)
        return json.loads(resp_data.decode('utf-8'))
    
    def put(self, key, value):
        return self._send(self.MSG_PUT, {'key': key, 'value': value})
    
    def get(self, key):
        return self._send(self.MSG_GET, {'key': key})
    
    def delete(self, key):
        return self._send(self.MSG_DELETE, {'key': key})
    
    def close(self):
        self.sock.close()

# Usage
db = NdbClient()
db.put('user:1', json.dumps({'name': 'Alice', 'age': 30}))
result = db.get('user:1')
print(f"Retrieved: {result}")
db.close()
```

### C Client

```c
#include <stdio.h>
#include <string.h>
#include <winsock2.h>

#pragma comment(lib, "ws2_32.lib")

#define MSG_PUT 3
#define MSG_GET 4

int main() {
    WSADATA wsa;
    SOCKET sock;
    struct sockaddr_in server;
    
    WSAStartup(MAKEWORD(2,2), &wsa);
    
    // Create socket
    sock = socket(AF_INET, SOCK_STREAM, 0);
    
    // Connect
    server.sin_addr.s_addr = inet_addr("127.0.0.1");
    server.sin_family = AF_INET;
    server.sin_port = htons(5555);
    connect(sock, (struct sockaddr*)&server, sizeof(server));
    
    // Send PUT request
    char* payload = "{\"key\":\"test\",\"value\":\"hello\"}";
    int len = strlen(payload);
    
    unsigned char header[5];
    header[0] = MSG_PUT;
    header[1] = (len >> 24) & 0xFF;
    header[2] = (len >> 16) & 0xFF;
    header[3] = (len >> 8) & 0xFF;
    header[4] = len & 0xFF;
    
    send(sock, header, 5, 0);
    send(sock, payload, len, 0);
    
    // Receive response
    char buffer[1024];
    recv(sock, buffer, 1024, 0);
    printf("Response received!\n");
    
    closesocket(sock);
    WSACleanup();
    return 0;
}
```

---

## Configuration Options

### Server Configuration

| Option | Environment Variable | Default | Description |
|--------|---------------------|---------|-------------|
| Data directory | `NDB_DATA_DIR` | `./data` | Where database files are stored |
| Port | `NDB_PORT` | `5555` | TCP port to listen on |
| Max clients | `NDB_MAX_CLIENTS` | `100` | Maximum simultaneous connections |
| Workers | `NDB_WORKERS` | `4` | Number of worker threads |

### Memory Settings

| Setting | Default | Description |
|---------|---------|-------------|
| Memtable size | 4 MB | Size before flushing to disk |
| Block size | 4 KB | SSTable block size |
| Bloom filter bits | 10 | Bits per key for bloom filter |

### Data Files

The database creates these files in the data directory:

```
data/
├── wal/              # Write-Ahead Log (crash recovery)
│   ├── 000001.wal
│   └── 000002.wal
├── sst/              # SSTables (sorted data files)
│   ├── L0_00001.sst
│   └── L1_00001.sst
└── MANIFEST          # Database metadata
```

---

## Troubleshooting

### Problem: "Connection refused"

**Cause:** Server is not running

**Solution:**
```powershell
# Start the server first
.\bin\ndb.exe -d ./data -p 5555
```

### Problem: "Address already in use"

**Cause:** Another process is using port 5555

**Solution:**
```powershell
# Use a different port
.\bin\ndb.exe -p 6666

# Or find and kill the existing process
netstat -ano | findstr :5555
taskkill /PID <pid> /F
```

### Problem: "Permission denied" on data directory

**Cause:** No write permission

**Solution:**
```powershell
# Create the directory first
mkdir data

# Or use a directory you have access to
.\bin\ndb.exe -d C:\Users\YourName\ndb_data
```

### Problem: Data not persisting after restart

**Cause:** Using in-memory mode or data directory deleted

**Solution:**
```powershell
# Verify the data directory exists
dir data\

# Use the same data directory each time
.\bin\ndb.exe -d ./my_permanent_data
```

### Problem: Slow performance

**Causes and Solutions:**

| Cause | Solution |
|-------|----------|
| Too many small writes | Batch writes together |
| Disk is slow | Use SSD |
| Network latency | Use connection pooling |
| Memory pressure | Increase memtable size |

---

## Performance Tips

### 1. Use Connection Pooling

Don't create a new connection for each request:

```javascript
// BAD - creates new connection each time
async function getUser(id) {
    const client = new NdbClient();
    await client.connect();
    const result = await client.get(`user:${id}`);
    client.close();
    return result;
}

// GOOD - reuse connection
const pool = [];
for (let i = 0; i < 10; i++) {
    const client = new NdbClient();
    await client.connect();
    pool.push(client);
}

function getClient() {
    return pool[Math.floor(Math.random() * pool.length)];
}

async function getUser(id) {
    return getClient().get(`user:${id}`);
}
```

### 2. Batch Writes

```javascript
// BAD - 1000 network round trips
for (let i = 0; i < 1000; i++) {
    await db.put(`key${i}`, `value${i}`);
}

// GOOD - send multiple at once (if supported)
const batch = [];
for (let i = 0; i < 1000; i++) {
    batch.push({ key: `key${i}`, value: `value${i}` });
}
await db.putBatch(batch);
```

### 3. Use Good Key Design

```javascript
// BAD - hard to query
db.put('data', JSON.stringify({users: [...], products: [...]}));

// GOOD - structured keys
db.put('user:123', JSON.stringify({name: 'Alice'}));
db.put('user:124', JSON.stringify({name: 'Bob'}));
db.put('product:456', JSON.stringify({name: 'Laptop'}));
```

### 4. Compress Large Values

```javascript
const zlib = require('zlib');

// Store compressed
const compressed = zlib.gzipSync(JSON.stringify(largeObject));
await db.put('large_data', compressed.toString('base64'));

// Retrieve and decompress
const result = await db.get('large_data');
const original = JSON.parse(zlib.gunzipSync(Buffer.from(result.value, 'base64')));
```

---

## Production-Grade Features

Ndb-C includes production-grade capabilities for durability, observability, and stability.

### Durability Modes

| Mode | Description | Use Case |
|------|-------------|----------|
| `SYNC_NONE` | No explicit fsync (default) | Maximum throughput |
| `SYNC_BATCHED` | fsync on memtable flush | Balance of durability and speed |
| `SYNC_PER_WRITE` | fsync after each write | Maximum durability |

### Server-Side Metrics (MSG_STATS)

Request latency percentiles from the server:

```javascript
// MSG_STATS = 10
const header = Buffer.alloc(5);
header[0] = 10;
header.writeUInt32BE(0, 1);
client.write(header);
```

Response includes p50/p95/p99/p999 latencies for GET/PUT/DELETE operations in microseconds.

### Background Compaction

When enabled, compaction runs in a separate thread without blocking writes. Configure via `LSMOptions.background_compaction = 1`.

---

## Architecture Overview

### How Ndb-C Works Internally

```
┌─────────────────────────────────────────────────────────────┐
│                        CLIENT                                │
│                    (Your Application)                        │
└──────────────────────────┬──────────────────────────────────┘
                           │ TCP Connection (Port 5555)
                           ▼
┌─────────────────────────────────────────────────────────────┐
│                        SERVER                                │
│  ┌─────────────────────────────────────────────────────┐    │
│  │                   Accept Loop                        │    │
│  │  • Accepts new connections                           │    │
│  │  • Spawns a thread per client                        │    │
│  └─────────────────────────────────────────────────────┘    │
│                           │                                  │
│                           ▼                                  │
│  ┌─────────────────────────────────────────────────────┐    │
│  │                  Worker Threads                      │    │
│  │  • Parse requests                                    │    │
│  │  • Execute SQL or binary commands                    │    │
│  │  • Send responses                                    │    │
│  └─────────────────────────────────────────────────────┘    │
└──────────────────────────┬──────────────────────────────────┘
                           │
                           ▼
┌─────────────────────────────────────────────────────────────┐
│                      LSM ENGINE                              │
│                                                              │
│  ┌────────────┐    ┌────────────┐    ┌────────────┐         │
│  │  MemTable  │───▶│    WAL     │    │   Bloom    │         │
│  │ (In Memory)│    │  (On Disk) │    │  Filter    │         │
│  └────────────┘    └────────────┘    └────────────┘         │
│        │                                                     │
│        │ Flush (when full)                                   │
│        ▼                                                     │
│  ┌─────────────────────────────────────────────────────┐    │
│  │                    SSTables                          │    │
│  │  Level 0: [SST] [SST] [SST]                         │    │
│  │  Level 1: [SST] [SST]                               │    │
│  │  Level 2: [SST]                                     │    │
│  └─────────────────────────────────────────────────────┘    │
└─────────────────────────────────────────────────────────────┘
```

### Write Path

1. **Client sends PUT** → Server receives request
2. **Write to WAL** → Ensures durability (survives crash)
3. **Write to MemTable** → Fast in-memory sorted structure
4. **MemTable full?** → Flush to SSTable on disk
5. **Background compaction** → Merge SSTables to reduce files

### Read Path

1. **Client sends GET** → Server receives request
2. **Check MemTable** → Fastest (data might be here)
3. **Check Bloom Filter** → Quick "definitely not here" test
4. **Search SSTables** → Level 0 → Level 1 → Level 2...
5. **Return value** → Send response to client

### Key Components

| Component | Purpose | Location |
|-----------|---------|----------|
| **MemTable** | In-memory sorted data (skip list) | `src/storage/memtable.c` |
| **WAL** | Write-ahead log for crash recovery | `src/storage/wal.c` |
| **SSTable** | Sorted String Table (on-disk format) | `src/storage/sstable.c` |
| **LSM** | Log-Structured Merge-Tree coordinator | `src/storage/lsm.c` |
| **Bloom Filter** | Fast "key exists?" probabilistic check | `src/storage/bloom.c` |
| **Cuckoo Filter** | Better bloom filter with deletion | `src/storage/cuckoo.c` |
| **Server** | TCP server, handles connections | `src/server/server.c` |
| **Parser** | SQL parsing | `src/sql/parser.c` |
| **Executor** | SQL execution | `src/sql/executor.c` |

---

## Quick Reference Card

### Starting the Server

```powershell
.\bin\ndb.exe -d ./data -p 5555
```

### Message Types

| Operation | Code | Payload |
|-----------|------|---------|
| PUT | `3` | `{"key":"k","value":"v"}` |
| GET | `4` | `{"key":"k"}` |
| DELETE | `5` | `{"key":"k"}` |
| SQL | `1` | SQL string |
| PING | `6` | `{}` |

### Header Format

```
[Type:1 byte][Length:4 bytes BE][Payload]
```

### SQL Syntax

```sql
INSERT INTO kv (key, value) VALUES ('key', 'value');
SELECT * FROM kv WHERE key = 'key';
DELETE FROM kv WHERE key = 'key';
```

### Common Ports

| Service | Port |
|---------|------|
| Ndb-C (default) | `5555` |
| Redis | `6379` |
| MySQL | `3306` |
| PostgreSQL | `5432` |

---

## Glossary

| Term | Definition |
|------|------------|
| **Key** | Unique identifier for a piece of data |
| **Value** | The actual data stored |
| **LSM-Tree** | Log-Structured Merge-Tree, a data structure optimized for writes |
| **MemTable** | In-memory table that holds recent writes |
| **SSTable** | Sorted String Table, an immutable file on disk |
| **WAL** | Write-Ahead Log, ensures data survives crashes |
| **Bloom Filter** | Probabilistic data structure for fast "exists?" checks |
| **Compaction** | Process of merging SSTables to reclaim space |
| **TCP** | Network protocol used for client-server communication |
| **Port** | A number identifying a network service (like 5555) |

---

## Getting Help

### Log Files

Check the server output for errors:

```powershell
.\bin\ndb.exe 2>&1 | Tee-Object -FilePath ndb.log
```

### Debug Mode

```powershell
# Build with debug symbols
zig cc -g -o bin/ndb_debug.exe ...

# Run with verbose output
.\bin\ndb_debug.exe -v
```

### Contact

- **Issues**: Report bugs on GitHub
- **Documentation**: Check the `/docs` folder
- **Examples**: See `/examples` folder

---

*This guide was generated for Ndb-C database. Last updated: January 2026*
