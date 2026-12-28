# Quickstart

Build nDB, start the server and store a value.

## Build

You need `make` and GCC or Clang.

```sh
make
```

This leaves the server in `bin/ndb` (`bin\ndb.exe` on Windows). `make test` builds and runs the tests, which takes a few seconds.

`make` calls `gcc`. To use another compiler, name it: `make CC=clang`.

### Windows without make

With [Zig](https://ziglang.org/download/) installed, this one command in `cmd` builds the server:

```bat
mkdir bin
zig cc -O2 -o bin/ndb.exe ^
  src/util/crc32.c src/util/buffer.c src/util/logger.c src/util/metrics.c src/util/json.c ^
  src/storage/memtable.c src/storage/wal.c src/storage/bloom.c src/storage/sstable.c ^
  src/storage/lsm.c src/storage/compaction.c src/storage/blob.c ^
  src/sql/parser.c src/sql/executor.c src/server/server.c src/main.c ^
  -I./include -I./src -lws2_32
```

With MinGW it's `mingw32-make`. If Git for Windows is on your `PATH`, use `mingw32-make SHELL=cmd.exe`, because make would pick Git's shell otherwise.

## Start the server

```sh
./bin/ndb -d ./data -p 5555
```

```text
2026-12-29 00:16:35 INFO  [main.c:221] Starting server on port 5555 with 4 workers
2026-12-29 00:16:35 INFO  [server.c:1030] Server listening on port 5555 (multi-threaded)
```

The data folder is created if it doesn't exist. Ctrl+C stops the server and saves what's in memory.

## Store and read a value

```python
import json, socket, struct

db = socket.create_connection(("localhost", 5555))

def request(kind, text):
    data = text.encode()
    db.sendall(struct.pack(">BI", kind, len(data)) + data)
    reply = db.makefile("rb")
    _, length = struct.unpack(">BI", reply.read(5))
    return json.loads(reply.read(length))

print(request(3, json.dumps({"key": "hello", "value": "world"})))   # PUT
print(request(4, json.dumps({"key": "hello"})))                     # GET
```

```text
{'status': 'ok'}
{'status': 'ok', 'value': 'world'}
```

There are fuller Python and Node.js clients in the [protocol reference](03-api-reference.md#clients).

## Without the server

`-c` opens a prompt on a data folder. Stop the server first: only one process can use a folder at a time, and nDB doesn't check.

```console
$ ./bin/ndb -c -d ./data
ndb> GET 'hello'
Results (1 row):
1. world
```

## When it doesn't work

**Connection refused.** The server isn't running, or it's on another port.

**Failed to bind to port 5555.** Something else is using the port. Pick another with `-p 6666`, or find the other program with `lsof -i :5555` (`netstat -ano | findstr :5555` on Windows).

**Failed to create LSM engine.** nDB can't write to the data folder. Check who owns it, or point `-d` somewhere else.
