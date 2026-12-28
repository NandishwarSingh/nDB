# Blob storage

For data that isn't text, or is too big for one message. A blob is split into chunks of 1 MB and has a content type.

There are two versions, and they don't share data:

- **Over the network**, chunks are stored in the engine like any other value. They go through the memtable and the merges, so they count towards the data that has to fit in RAM.
- **`BlobStore` in C** writes each chunk to its own file in `blob_data/`, and keeps only the metadata in the engine. Use this one for large files.

## Over the network

Numbers are big-endian. PUT, GET and STREAM take a binary body, INFO and DELETE take JSON.

| Type | Name | Body | Reply |
|------|------|------|-------|
| 11 | `MSG_BLOB_PUT` | ID length (4), ID, content type length (2), content type, total size (8), chunk number (4), chunk | `{"status":"ok","chunk":0}` |
| 12 | `MSG_BLOB_GET` | ID length (4), ID, chunk number (4) | Type 12, with the chunk as the body |
| 13 | `MSG_BLOB_DELETE` | `{"blob_id":"..."}` | `{"status":"deleted"}` |
| 14 | `MSG_BLOB_INFO` | `{"blob_id":"..."}` | The metadata, below |
| 15 | `MSG_BLOB_STREAM` | ID length (4), ID | Several messages, below |

Send chunks of exactly 1 MB (1,048,576 bytes) except the last, numbered from 0. Chunk 0 creates the metadata, so the blob is only listed once that one is stored. An ID can have up to 255 bytes and a content type up to 127.

```json
{"blob_id":"photo","content_type":"image/jpeg","total_size":5242880,"chunk_count":5,"created_at":1798502400,"modified_at":1798502400}
```

STREAM answers with a series of type 15 messages, then an empty `MSG_OK`:

1. Total size (8), chunk count (4), content type length (2), content type
2. For each chunk: its number (4) and its data

```python
import json, socket, struct

db = socket.create_connection(("localhost", 5555))
reader = db.makefile("rb")

def request(kind, body):
    db.sendall(struct.pack(">BI", kind, len(body)) + body)
    kind, length = struct.unpack(">BI", reader.read(5))
    return kind, reader.read(length)

CHUNK = 1024 * 1024

def put_blob(name, content_type, data):
    name, content_type = name.encode(), content_type.encode()
    for number in range(max(1, -(-len(data) // CHUNK))):
        chunk = data[number * CHUNK:(number + 1) * CHUNK]
        kind, reply = request(11, struct.pack(">I", len(name)) + name
                              + struct.pack(">H", len(content_type)) + content_type
                              + struct.pack(">QI", len(data), number) + chunk)
        if kind != 6:
            raise RuntimeError(reply.decode())

def get_blob(name):
    info = json.loads(request(14, json.dumps({"blob_id": name}).encode())[1])
    name = name.encode()
    return b"".join(request(12, struct.pack(">I", len(name)) + name + struct.pack(">I", number))[1]
                    for number in range(info["chunk_count"]))

photo = bytes(range(256)) * 10000
put_blob("photo", "image/jpeg", photo)
print(get_blob("photo") == photo)
```

## In C

```c
#include "blob.h"

BlobStore* store = blob_store_create("./data", engine);

blob_store_put_chunk(store, "photo", "image/jpeg", total_size, 0, chunk, chunk_len);

void* data;
size_t len;
if (blob_store_get_chunk(store, "photo", 0, &data, &len) == 0) {
    fwrite(data, 1, len, out);
    free(data);
}

blob_store_delete(store, "photo");
blob_store_destroy(store);
```

`blob_store_stream` calls a function of yours for each chunk, so a large blob never has to be in memory whole. IDs become file names, so they can't contain `/`, `\` or `:`.

A chunk is written to a `.tmp` file and then renamed. Leftover `.tmp` files are removed when the store is opened. Chunks aren't synced, so a power cut can still lose ones the operating system hadn't written yet.
