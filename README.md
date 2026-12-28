# nDB

A key-value database written from scratch in C: an LSM-tree storage engine, a TCP server and a small SQL dialect, with no dependencies beyond libc.

[![tests](https://github.com/NandishwarSingh/nDB/actions/workflows/tests.yml/badge.svg)](https://github.com/NandishwarSingh/nDB/actions/workflows/tests.yml)

```console
$ ./bin/ndb -c
ndb> INSERT INTO kv (key, value) VALUES ('user:1', 'Asha')
OK, 1 row affected.
ndb> PUT 'user:2' 'Ravi'
OK, 1 row affected.
ndb> SELECT * FROM kv WHERE key >= 'user:'
Results (2 rows):
1. user:1 | Asha
2. user:2 | Ravi
```

## Try it

You need `make` and a C compiler (GCC or Clang). It builds and passes its tests on Linux, macOS and Windows.

```sh
git clone https://github.com/NandishwarSingh/nDB.git
cd nDB
make
./bin/ndb -d ./data -p 5555
```

On Windows, run `mingw32-make` from a MinGW shell, or build it with one [`zig cc` command](docs/01-quickstart.md#windows-without-make).

Then talk to it from any language. A request is one type byte, a 4-byte length and some JSON:

```python
import json, socket, struct

db = socket.create_connection(("localhost", 5555))

def request(kind, text):
    data = text.encode()
    db.sendall(struct.pack(">BI", kind, len(data)) + data)
    reply = db.makefile("rb")
    _, length = struct.unpack(">BI", reply.read(5))
    return json.loads(reply.read(length))

request(3, json.dumps({"key": "user:1", "value": "Asha"}))   # PUT
print(request(4, json.dumps({"key": "user:1"})))             # GET
# {'status': 'ok', 'value': 'Asha'}
```

## How it works

```mermaid
flowchart LR
    W[write] --> L[write-ahead log]
    L --> M[memtable]
    M -- full --> S[SSTables]
    S -- too many --> C[one merged SSTable]
    R[read] --> M
    R --> B[Bloom filters] --> S
```

A write goes to the log and then into a skip list in memory. When the skip list is full it becomes a sorted file with an index and a Bloom filter, and when there are too many files they are merged into one. Reads check memory first, then the files from newest to oldest. [Architecture](docs/02-architecture.md) and [internals](docs/08-internals.md) have the details.

## How it's tested

- `make test` runs six suites: storage engine, log, SQL, blobs, server and crashes.
- The crash suite starts a process that writes from four threads, kills it with `SIGKILL` five times, and checks that every confirmed write is still there.
- CI runs everything on Linux, macOS and Windows, and again on Linux under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer.

## Speed

On an M5 MacBook Air the engine does 0.8 to 1.9 million mixed reads and writes a second with 100-byte values, and slows down over that range as the data grows. Through the server, one client gets 48,000 to 62,000 requests a second. [Benchmarking](docs/06-benchmarking.md) has the numbers for a Linux laptop too, and how to run it yourself.

## Limits

It's a learning project. Before you put anything in it:

- There is no login and no encryption, and the server listens on every network interface. Keep it on a machine or network you trust.
- The server doesn't force its log to disk on every write. A killed process loses nothing, but a power cut can lose the most recent writes. The C API has a [mode that syncs every write](docs/04-configuration.md#durability).
- Merging files and `SELECT` build their result in memory, so the data has to fit in RAM.
- There is one key space. No tables, transactions, joins or secondary indexes.

## Docs

[Quickstart](docs/01-quickstart.md), [protocol](docs/03-api-reference.md), [SQL](docs/07-sql-reference.md), [configuration](docs/04-configuration.md), [operations](docs/05-operations.md), [blobs](docs/09-blob-storage.md), and a [beginner's guide](docs/USER_GUIDE.md) if databases are new to you.

## License

[MIT](LICENSE)
