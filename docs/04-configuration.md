# Configuration

There is no configuration file and there are no environment variables. The server takes command line options, and the C API takes a struct.

## Command line

| Option | Default | Meaning |
|--------|---------|---------|
| `-d`, `--data-dir DIR` | `./ndb_data` | Where the files go |
| `-p`, `--port PORT` | `5555` | TCP port |
| `-m`, `--memtable SIZE` | `4` | Memtable limit in MB |
| `-c`, `--cli` | off | Open a prompt instead of starting the server |
| `-w`, `--workers N` | `4` | Accepted but has no effect, since every client gets its own thread |
| `-h`, `--help` | | Show this list |

The server always merges once it has more than 10 files, never syncs its log on each write, and listens on every interface. To change those, start it from C with your own options.

## Engine options in C

```c
#include "storage.h"

LSMOptions opts = {
    .data_dir = "./data",
    .memtable_size = 8 * 1024 * 1024,
    .max_sstables = 10,
    .durability_mode = SYNC_PER_WRITE,
    .background_compaction = 1
};
LSMEngine* engine = lsm_create_with_options(&opts);
```

| Field | Default | Meaning |
|-------|---------|---------|
| `data_dir` | required | Folder for the log and the SSTables |
| `memtable_size` | 4 MB | A bigger memtable means fewer, larger files and a longer log to replay after a crash |
| `max_sstables` | 10 | Merge when there are more files than this |
| `compaction_threshold` | 0.8 | With background merging, start at this fraction of `max_sstables` |
| `durability_mode` | `SYNC_NONE` | See below |
| `background_compaction` | 0 | 1 merges on a separate thread |

## Durability

| Mode | The log is synced | You can lose |
|------|-------------------|--------------|
| `SYNC_NONE` | never | nothing if the process dies, recent writes if the machine does |
| `SYNC_BATCHED` | when the memtable is flushed | the same |
| `SYNC_PER_WRITE` | before every write is confirmed | nothing |

SSTables are synced before the log they came from is deleted in every mode, so what can be lost is at most what was still in the log.

`SYNC_PER_WRITE` is expensive: about 790 writes a second on a laptop SSD on Linux, against 355,000 without it.

> [!NOTE]
> On macOS `fsync` hands the data to the drive but doesn't wait for the drive's own cache, so `SYNC_PER_WRITE` is faster there and protects less against a power cut.

## Server options in C

```c
#include "server.h"
#include "storage.h"

ServerOptions opts = {
    .port = 5555,
    .worker_threads = 4,
    .max_clients = 100,
    .bind_address = "127.0.0.1"
};
ServerContext* server = server_create(&opts, engine);
server_start(server);   // returns after server_stop(server)
```

`bind_address` is an IPv4 address, and `NULL` means every interface. `max_clients` is how many clients to make room for up front, not a limit.
