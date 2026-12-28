# Operations

Running the server day to day: checking on it, backing it up, and what it doesn't protect you from.

## Before you expose it

nDB has no login and no encryption, and the server listens on every interface. Anyone who can reach the port can read, change and delete everything. Keep the port behind a firewall, or reach it through an SSH tunnel:

```sh
ssh -L 5555:localhost:5555 you@server
```

## Checking on it

Send `MSG_PING` (8) with an empty body. A healthy server answers `MSG_PONG` (9).

`MSG_STATS` (10) returns request counts and latencies, described in the [protocol reference](03-api-reference.md#stats). The SQL statement `STATS` returns six numbers about the engine: keys written, keys deleted, bytes written, SSTables, memtable bytes, and the number of the last write.

The server logs to stderr. Look for `ERROR`: a failed flush, for example a full disk, is logged and tried again on the next write, and the data stays in the log until it works.

## Stopping it

Ctrl+C or `SIGTERM` stops it cleanly. It closes the client connections, waits for requests that are running, and writes the memtable to disk. If it's killed instead, the next start replays the log.

## Backups

Stop the server and copy the data folder. Copying it while the server runs isn't safe, because a merge can delete files halfway through the copy.

```sh
cp -r data backup-$(date +%Y%m%d)
```

To restore, put the folder back and start the server.

## Limits to plan for

- The data has to fit in RAM, since merges and `SELECT` build their result in memory.
- One process per data folder. nDB doesn't lock it, and two servers on the same folder will damage it.
- 16 MB per message, so that's also the largest value over the network.
- 256 requests at once. More get an "overloaded" reply.
