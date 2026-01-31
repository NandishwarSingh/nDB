# Blob Storage

Ndb-C supports efficient storage of large binary files (images, videos, audio) using **direct-to-disk chunk storage**.

---

## Architecture

```
┌───────────────────┬────────────────────────┐
│  Normal KV Ops    │    Blob Storage        │
│  (< 64KB values)  │    (any size)          │
├───────────────────┼────────────────────────┤
│  Memtable (4MB)   │  blob_data/ directory  │
│  → WAL → SSTable  │  → chunk files (.bin)  │
│                   │  Metadata in LSM       │
└───────────────────┴────────────────────────┘
```

**Key benefit:** Blobs bypass the memtable, so storing a 100MB video doesn't affect normal key-value performance.

---

## Configuration

```c
// Chunk size (default: 1MB)
#define BLOB_CHUNK_SIZE (1 * 1024 * 1024)
```

Files stored in: `data_dir/blob_data/`

---

## C API

### Create BlobStore

```c
#include "blob.h"

LSMEngine* lsm = lsm_create_with_options(&opts);
BlobStore* store = blob_store_create("data", lsm);
```

### Store a Blob

```c
// Read file
FILE* f = fopen("photo.jpg", "rb");
fseek(f, 0, SEEK_END);
size_t size = ftell(f);
fseek(f, 0, SEEK_SET);
void* data = malloc(size);
fread(data, 1, size, f);
fclose(f);

// Store in chunks
uint32_t chunks = blob_calc_chunk_count(size);
size_t offset = 0;
for (uint32_t i = 0; i < chunks; i++) {
    size_t chunk_len = (i == chunks - 1) 
        ? (size - offset) 
        : BLOB_CHUNK_SIZE;
    
    blob_store_put_chunk(store, "photo123", "image/jpeg", size, i,
                        (uint8_t*)data + offset, chunk_len);
    offset += chunk_len;
}
free(data);
```

### Retrieve a Blob

```c
BlobMetadata meta;
blob_store_get_info(store, "photo123", &meta);

// Read all chunks
uint8_t* buffer = malloc(meta.total_size);
size_t offset = 0;
for (uint32_t i = 0; i < meta.chunk_count; i++) {
    void* chunk;
    size_t len;
    blob_store_get_chunk(store, "photo123", i, &chunk, &len);
    memcpy(buffer + offset, chunk, len);
    offset += len;
    free(chunk);
}
```

### Stream (Low Memory)

```c
int save_chunk(void* ctx, uint32_t idx, const void* data, size_t len) {
    FILE* f = (FILE*)ctx;
    fwrite(data, 1, len, f);
    return 0;  // Continue
}

FILE* out = fopen("output.jpg", "wb");
blob_store_stream(store, "photo123", save_chunk, out);
fclose(out);
```

### Delete

```c
blob_store_delete(store, "photo123");
```

---

## Wire Protocol

| Code | Name | Description |
|------|------|-------------|
| 11 | `MSG_BLOB_PUT` | Upload chunk |
| 12 | `MSG_BLOB_GET` | Download chunk |
| 13 | `MSG_BLOB_DELETE` | Delete blob |
| 14 | `MSG_BLOB_INFO` | Get metadata |
| 15 | `MSG_BLOB_STREAM` | Stream all chunks |

### MSG_BLOB_PUT (11)

```json
{
  "blob_id": "photo123",
  "content_type": "image/jpeg",
  "total_size": 5242880,
  "chunk_index": 0,
  "data": "<base64 or binary>"
}
```

### MSG_BLOB_GET (12)

```json
{
  "blob_id": "photo123",
  "chunk_index": 0
}
```

### MSG_BLOB_INFO (14)

**Response:**
```json
{
  "blob_id": "photo123",
  "content_type": "image/jpeg",
  "total_size": 5242880,
  "chunk_count": 5,
  "created_at": 1706616000,
  "modified_at": 1706616000
}
```

---

## Performance

| Operation | 10MB File | Speed |
|-----------|-----------|-------|
| Write | 53 ms | 186 MB/s |
| Read | 27 ms | 369 MB/s |
| Stream | 19 ms | 154 MB/s |

---

## Crash Recovery

Chunks are written using two-phase commits:

1. Write to `{id}_{chunk}.tmp`
2. Rename to `{id}_{chunk}.bin`

On startup, incomplete `.tmp` files are automatically deleted.

---

## Best Practices

1. **Use streaming** for files > 10MB to minimize memory usage
2. **Set content_type** for proper MIME handling
3. **Generate unique blob_ids** (UUID recommended)
4. **Don't store small values** (< 1KB) as blobs - use regular KV

---

## See Also

- [API Reference](03-api-reference.md) — Wire protocol
- [Configuration](04-configuration.md) — Memtable sizing
- [Internals](08-internals.md) — Storage architecture
