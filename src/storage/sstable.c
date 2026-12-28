/**
 * Ndb-C SSTable (Sorted String Table) Implementation
 * Immutable on-disk sorted key-value store
 */

#include "storage.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

// SSTable version
#define SSTABLE_VERSION 1

// Index entry format
#pragma pack(push, 1)
typedef struct {
    uint32_t key_len;
    uint64_t offset;
    // followed by key bytes
} IndexEntry;
#pragma pack(pop)

// Write SSTable from MemTable
int sstable_write(const char* path, MemTable* mt, bool keep_tombstones) {
    if (!path || !mt) return -1;
    
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    
    Buffer* data_buf = buffer_create(64 * 1024);
    Buffer* index_buf = buffer_create(16 * 1024);
    
    if (!data_buf || !index_buf) {
        if (data_buf) buffer_destroy(data_buf);
        if (index_buf) buffer_destroy(index_buf);
        fclose(f);
        return -1;
    }
    
    // Create bloom filter for efficient lookups
    BloomFilter* bloom = bloom_create(mt->count > 0 ? mt->count : 1, 0.01);
    if (!bloom) {
        buffer_destroy(data_buf);
        buffer_destroy(index_buf);
        fclose(f);
        return -1;
    }
    
    uint64_t entry_count = 0;
    uint64_t current_offset = 0;
    
    // Iterate through MemTable and write entries
    MemTableIterator* it = memtable_iterator_create(mt);
    while (memtable_iterator_valid(it)) {
        size_t key_len, value_len;
        bool is_tombstone;
        
        const char* key = memtable_iterator_key(it, &key_len);
        const void* value = memtable_iterator_value(it, &value_len, &is_tombstone);
        
        if (!key || (is_tombstone && !keep_tombstones)) {
            memtable_iterator_next(it);
            continue;
        }
        
        // Add to bloom filter
        bloom_add(bloom, key, key_len);
        
        // Write index entry (key -> offset)
        buffer_append_u32(index_buf, (uint32_t)key_len);
        buffer_append_u64(index_buf, current_offset);
        buffer_append(index_buf, key, key_len);
        
        // Write data entry
        SSTableEntry entry;
        entry.key_len = (uint32_t)key_len;
        entry.value_len = is_tombstone ? 0 : (uint32_t)value_len;
        entry.is_tombstone = is_tombstone ? 1 : 0;
        
        buffer_append(data_buf, &entry, sizeof(SSTableEntry));
        buffer_append(data_buf, key, key_len);
        if (!is_tombstone && value && value_len > 0) {
            buffer_append(data_buf, value, value_len);
        }
        
        current_offset += sizeof(SSTableEntry) + key_len + (is_tombstone ? 0 : value_len);
        entry_count++;
        
        memtable_iterator_next(it);
    }
    memtable_iterator_destroy(it);
    
    // Calculate offsets
    uint64_t data_size = data_buf->len;
    uint64_t index_offset = data_size;
    uint64_t index_size = index_buf->len;
    uint64_t bloom_offset = index_offset + index_size;
    
    // Serialize bloom filter
    size_t bloom_size = bloom_serialize_size(bloom);
    void* bloom_data = malloc(bloom_size);
    if (bloom_data) {
        bloom_serialize(bloom, bloom_data);
    }
    
    // Write data section
    bool ok = data_buf->len == current_offset &&
              fwrite(data_buf->data, 1, data_buf->len, f) == data_buf->len;
    
    // Write index section
    ok = ok && fwrite(index_buf->data, 1, index_buf->len, f) == index_buf->len;
    
    // Write bloom filter
    if (bloom_data) {
        ok = ok && fwrite(bloom_data, 1, bloom_size, f) == bloom_size;
        free(bloom_data);
    } else {
        ok = false;
    }
    
    // Write footer
    SSTableFooter footer;
    memcpy(footer.magic, SSTABLE_MAGIC, 4);
    footer.version = SSTABLE_VERSION;
    footer.entry_count = entry_count;
    footer.index_offset = index_offset;
    footer.bloom_offset = bloom_offset;
    
    // Calculate checksum of footer (excluding checksum field)
    footer.checksum = crc32_compute(&footer, sizeof(SSTableFooter) - 4);
    
    ok = ok && fwrite(&footer, 1, sizeof(SSTableFooter), f) == sizeof(SSTableFooter);
    
    // The log or the older SSTables are deleted next, so this has to be on disk
    ok = ok && file_sync(f) == 0;
    
    // Cleanup
    buffer_destroy(data_buf);
    buffer_destroy(index_buf);
    bloom_destroy(bloom);
    if (fclose(f) != 0) ok = false;
    
    if (!ok) remove(path);
    return ok ? 0 : -1;
}

// Open and memory-map SSTable
// An index entry is [key_len (4B)] [offset (8B)] [key bytes...], big-endian
#define INDEX_ENTRY_HEADER 12

static uint32_t read_u32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// Entries have different sizes, so a binary search needs to know where each starts
static bool find_index_entries(SSTableReader* reader) {
    if (reader->entry_count > reader->index_size / INDEX_ENTRY_HEADER) return false;
    
    reader->index_entries = malloc((reader->entry_count + 1) * sizeof(uint8_t*));
    if (!reader->index_entries) return false;
    
    const uint8_t* p = (const uint8_t*)reader->index_data;
    const uint8_t* end = p + reader->index_size;
    for (uint64_t i = 0; i < reader->entry_count; i++) {
        if (end - p < INDEX_ENTRY_HEADER) return false;
        uint32_t key_len = read_u32(p);
        if ((uint64_t)(end - p) - INDEX_ENTRY_HEADER < key_len) return false;
        reader->index_entries[i] = p;
        p += INDEX_ENTRY_HEADER + key_len;
    }
    return p == end;
}

SSTableReader* sstable_open(const char* path) {
    if (!path) return NULL;
    
    SSTableReader* reader = (SSTableReader*)calloc(1, sizeof(SSTableReader));
    if (!reader) return NULL;
    
    reader->path = str_dup(path);
    if (!reader->path) {
        free(reader);
        return NULL;
    }
    
#ifdef _WIN32
    // Windows implementation
    HANDLE hFile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        free(reader->path);
        free(reader);
        return NULL;
    }
    
    LARGE_INTEGER file_size;
    GetFileSizeEx(hFile, &file_size);
    reader->file_size = (size_t)file_size.QuadPart;
    
    HANDLE hMapping = CreateFileMappingA(hFile, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!hMapping) {
        CloseHandle(hFile);
        free(reader->path);
        free(reader);
        return NULL;
    }
    
    reader->map_base = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(hMapping);
    CloseHandle(hFile);
    
    if (!reader->map_base) {
        free(reader->path);
        free(reader);
        return NULL;
    }
    
    reader->fd = -1; // Not used on Windows
#else
    // Unix implementation with mmap
    reader->fd = open(path, O_RDONLY);
    if (reader->fd < 0) {
        free(reader->path);
        free(reader);
        return NULL;
    }
    
    // Get file size
    reader->file_size = lseek(reader->fd, 0, SEEK_END);
    lseek(reader->fd, 0, SEEK_SET);
    
    // Memory map the file
    reader->map_base = mmap(NULL, reader->file_size, PROT_READ, MAP_PRIVATE, 
                            reader->fd, 0);
    if (reader->map_base == MAP_FAILED) {
        close(reader->fd);
        free(reader->path);
        free(reader);
        return NULL;
    }
#endif
    
    // Verify and read footer
    if (reader->file_size < sizeof(SSTableFooter)) {
        sstable_close(reader);
        return NULL;
    }
    
    SSTableFooter* footer = (SSTableFooter*)((uint8_t*)reader->map_base + 
                            reader->file_size - sizeof(SSTableFooter));
    
    // Verify magic
    if (memcmp(footer->magic, SSTABLE_MAGIC, 4) != 0) {
        sstable_close(reader);
        return NULL;
    }
    
    // Verify checksum
    uint32_t expected_checksum = crc32_compute(footer, sizeof(SSTableFooter) - 4);
    if (footer->checksum != expected_checksum) {
        sstable_close(reader);
        return NULL;
    }
    
    reader->entry_count = footer->entry_count;
    
    if (footer->index_offset > footer->bloom_offset ||
        footer->bloom_offset > reader->file_size - sizeof(SSTableFooter)) {
        sstable_close(reader);
        return NULL;
    }
    
    // Setup index and bloom filter pointers
    reader->index_data = (uint8_t*)reader->map_base + footer->index_offset;
    reader->index_size = footer->bloom_offset - footer->index_offset;
    if (!find_index_entries(reader)) {
        sstable_close(reader);
        return NULL;
    }
    
    // Deserialize bloom filter
    size_t bloom_size = (reader->file_size - sizeof(SSTableFooter)) - footer->bloom_offset;
    if (bloom_size > 0) {
        reader->bloom_filter = bloom_deserialize(
            (uint8_t*)reader->map_base + footer->bloom_offset, bloom_size);
    }
    reader->bloom_size = bloom_size;
    
    return reader;
}

void sstable_close(SSTableReader* reader) {
    if (!reader) return;
    
#ifdef _WIN32
    if (reader->map_base) {
        UnmapViewOfFile(reader->map_base);
    }
#else
    if (reader->map_base && reader->map_base != MAP_FAILED) {
        munmap(reader->map_base, reader->file_size);
    }
    if (reader->fd >= 0) {
        close(reader->fd);
    }
#endif
    
    if (reader->bloom_filter) {
        bloom_destroy((BloomFilter*)reader->bloom_filter);
    }
    
    free(reader->index_entries);
    free(reader->path);
    free(reader);
}

// Binary search in SSTable index
int sstable_get(SSTableReader* reader, const char* key, size_t key_len,
                void** value_out, size_t* value_len_out, bool* is_tombstone) {
    if (!reader || !key || !value_out) return -1;
    
    *value_out = NULL;
    if (value_len_out) *value_len_out = 0;
    if (is_tombstone) *is_tombstone = false;
    
    // Check bloom filter first
    if (reader->bloom_filter) {
        BloomFilter* bloom = (BloomFilter*)reader->bloom_filter;
        if (!bloom_may_contain(bloom, key, key_len)) {
            return 1; // Not found (definitive)
        }
    }
    
    size_t low = 0;
    size_t high = reader->entry_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        const uint8_t* index_entry = reader->index_entries[middle];
        uint32_t index_key_len = read_u32(index_entry);
        
        size_t shorter = index_key_len < key_len ? index_key_len : key_len;
        int cmp = memcmp(index_entry + INDEX_ENTRY_HEADER, key, shorter);
        if (cmp == 0) cmp = (index_key_len > key_len) - (index_key_len < key_len);
        
        if (cmp < 0) {
            low = middle + 1;
        } else if (cmp > 0) {
            high = middle;
        } else {
            // Found the key, read the data entry
            uint64_t offset = ((uint64_t)read_u32(index_entry + 4) << 32) | read_u32(index_entry + 8);
            uint64_t data_size = (uint64_t)((uint8_t*)reader->index_data - (uint8_t*)reader->map_base);
            if (offset > data_size || data_size - offset < sizeof(SSTableEntry)) return -1;
            
            SSTableEntry* entry = (SSTableEntry*)((uint8_t*)reader->map_base + offset);
            uint64_t left = data_size - offset - sizeof(SSTableEntry);
            if (entry->key_len != key_len || (uint64_t)entry->key_len + entry->value_len > left) return -1;
            
            if (is_tombstone) *is_tombstone = entry->is_tombstone;
            if (entry->is_tombstone) {
                return 0; // Found but deleted
            }
            
            // Copy value
            uint8_t* value_ptr = (uint8_t*)(entry + 1) + entry->key_len;
            *value_out = malloc(entry->value_len ? entry->value_len : 1);
            if (*value_out) {
                memcpy(*value_out, value_ptr, entry->value_len);
                if (value_len_out) *value_len_out = entry->value_len;
            }
            return 0; // Found
        }
    }
    
    return 1; // Not found
}
