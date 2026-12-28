# Beginner's guide

You don't need to know anything about databases for this page. By the end you'll have nDB running and a small program that saves and reads data with it.

## What a database is

A program keeps its data in memory, and memory is empty again when the program stops. A database is a program whose job is to keep data safely on disk and find it again fast.

You could write to a text file instead, and for a few settings that's fine. It stops being fine when the file gets big, when two programs write to it at once, or when the power fails halfway through a write. A database takes care of all three.

There are several kinds:

- A **key-value** database stores a value under a name, like a dictionary. nDB is one, and so is Redis.
- A **relational** database stores tables with rows and columns, and can combine them. PostgreSQL, MySQL and SQLite are relational.
- A **document** database stores JSON documents and can search inside them. MongoDB is one.

## Keys and values

A key is the name, a value is what's stored under it. Both are text.

| Key | Value |
|-----|-------|
| `user:1` | `{"name": "Asha", "age": 30}` |
| `user:1:theme` | `dark` |
| `visits` | `1042` |

Storing a value under a key that exists replaces the old value.

Keys are kept in alphabetical order, so give related keys the same beginning. With `user:1`, `user:2` and `user:3` you can list all the users by asking for the keys from `user:` onwards.

## Install it

You need Git, `make` and a C compiler.

- On a Mac, run `xcode-select --install`.
- On Ubuntu or Debian, run `sudo apt install git build-essential`.
- On Windows, follow [Windows without make](01-quickstart.md#windows-without-make).

Then:

```sh
git clone https://github.com/NandishwarSingh/nDB.git
cd nDB
make
```

## Try it at the prompt

The quickest way to play with it is the built-in prompt. This makes a folder called `playground` for the data:

```sh
./bin/ndb -c -d ./playground
```

```console
ndb> PUT 'user:1' 'Asha'
OK, 1 row affected.
ndb> PUT 'user:2' 'Ravi'
OK, 1 row affected.
ndb> GET 'user:1'
Results (1 row):
1. Asha
ndb> SELECT * FROM kv WHERE key >= 'user:'
Results (2 rows):
1. user:1 | Asha
2. user:2 | Ravi
ndb> DELETE 'user:2'
OK, 1 row affected.
ndb> quit
Goodbye!
```

Start it again with the same command and `GET 'user:1'` still answers `Asha`. It was on disk all along.

The [SQL reference](07-sql-reference.md) lists every statement.

## Use it from a program

Programs talk to nDB over the network, so it has to run as a server. Leave this running in one terminal:

```sh
./bin/ndb -d ./playground
```

Copy the Python or Node.js client from the [protocol reference](03-api-reference.md#clients) into a file in another terminal and run it. The part that uses it looks like this:

```text
db = NdbClient()
db.put("user:1", {"name": "Asha", "age": 30})
print(db.get("user:1")["name"])
```

Two habits help:

- Open one connection when your program starts and keep it. Opening a new one for every request is much slower.
- Store one thing per key. `user:1` and `user:2` are better than one `users` key with everybody in it, because changing one person would mean writing everybody again.

## What happens to your data

When you store a value, nDB writes it to a log file and puts it in a sorted list in memory. When the list is full, it's saved as a file on disk. If nDB is killed, the next start reads the log and rebuilds the list.

A sudden power cut can lose the last few writes, because the operating system may not have put them on the disk yet. [Durability](04-configuration.md#durability) explains why, and how a C program can avoid it.

[Architecture](02-architecture.md) tells the whole story with diagrams.

## Is it safe to use?

For learning and experiments, yes. For data you'd be sad to lose, or anything on the open internet, use PostgreSQL or SQLite. nDB has no passwords, and it hasn't had the years of use that make a database trustworthy.

## Words you'll meet

| Word | Meaning |
|------|---------|
| Memtable | The sorted list in memory that holds the newest writes |
| Log, or WAL | The file every write goes to first, so it can be replayed after a crash |
| SSTable | A sorted file on disk that never changes once it's written |
| Merge, or compaction | Combining several SSTables into one and dropping what's out of date |
| Tombstone | The marker a delete leaves until the next merge |
| Bloom filter | A small summary of a file that can say "this key isn't in here" without reading it |
| Port | The number that tells programs on one computer apart on the network. nDB uses 5555 |
