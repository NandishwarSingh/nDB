/**
 * Ndb-C Write-Ahead Log (WAL) Implementation
 * Ensures durability and crash recovery
 */

#include "storage.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

// WAL file header size
#define WAL_HEADER_SIZE sizeof(WALHeader)

// Maximum WAL entry size (16MB)
#define WAL_MAX_ENTRY_SIZE (16 * 1024 * 1024)

WALContext* wal_create(const char* path) {
    WALContext* wal = (WALContext*)malloc(sizeof(WALContext));
    if (!wal) return NULL;
    
    wal->path = str_dup(path);
    if (!wal->path) {
        free(wal);
        return NULL;
    }
    
    // Create new WAL file (truncate if exists)
    wal->file = fopen(path, "wb+");
    if (!wal->file) {
        free(wal->path);
        free(wal);
        return NULL;
    }
    
    wal->current_lsn = 0;
    wal->file_size = 0;
    
    return wal;
}

WALContext* wal_open(const char* path) {
    WALContext* wal = (WALContext*)malloc(sizeof(WALContext));
    if (!wal) return NULL;
    
    wal->path = str_dup(path);
    if (!wal->path) {
        free(wal);
        return NULL;
    }
    
    // Open existing WAL file for append
    wal->file = fopen(path, "ab+");
    if (!wal->file) {
        free(wal->path);
        free(wal);
        return NULL;
    }
    
    // Get file size
    fseek(wal->file, 0, SEEK_END);
    wal->file_size = ftell(wal->file);
    
    // Start with LSN 0, will be updated during recovery
    wal->current_lsn = 0;
    
    return wal;
}

void wal_close(WALContext* wal) {
    if (!wal) return;
    
    if (wal->file) {
        fflush(wal->file);
        fclose(wal->file);
    }
    
    free(wal->path);
    free(wal);
}

int wal_append(WALContext* wal, WALEntryType type,
               const char* key, size_t key_len,
               const void* value, size_t value_len) {
    if (!wal || !wal->file) return -1;
    
    // Calculate payload size
    // Format: [key_len (4B)] [key] [value_len (4B)] [value]
    size_t payload_size = 4 + key_len + 4 + value_len;
    
    if (payload_size > WAL_MAX_ENTRY_SIZE) {
        return -1;
    }
    
    // Build payload
    Buffer* buf = buffer_create(payload_size);
    if (!buf) return -1;
    
    buffer_append_u32(buf, (uint32_t)key_len);
    buffer_append(buf, key, key_len);
    buffer_append_u32(buf, (uint32_t)value_len);
    if (value && value_len > 0) {
        buffer_append(buf, value, value_len);
    }
    
    // Calculate checksum
    uint32_t checksum = crc32_compute(buf->data, buf->len);
    
    // Build header
    WALHeader header;
    memcpy(header.magic, WAL_MAGIC, WAL_MAGIC_LEN);
    header.lsn = ++wal->current_lsn;
    header.type = (uint8_t)type;
    header.length = (uint32_t)buf->len;
    header.checksum = checksum;
    
    // Write header
    size_t written = fwrite(&header, 1, WAL_HEADER_SIZE, wal->file);
    if (written != WAL_HEADER_SIZE) {
        buffer_destroy(buf);
        return -1;
    }
    
    // Write payload
    written = fwrite(buf->data, 1, buf->len, wal->file);
    if (written != buf->len) {
        buffer_destroy(buf);
        return -1;
    }
    
    wal->file_size += WAL_HEADER_SIZE + buf->len;
    
    buffer_destroy(buf);
    return 0;
}

int wal_sync(WALContext* wal) {
    if (!wal || !wal->file) return -1;
    
    return file_sync(wal->file);
}

int wal_recover(WALContext* wal, MemTable* mt) {
    if (!wal || !wal->file || !mt) return -1;
    
    // Seek to beginning
    fseek(wal->file, 0, SEEK_SET);
    
    int entries_recovered = 0;
    uint64_t max_lsn = 0;
    
    while (1) {
        WALHeader header;
        size_t read = fread(&header, 1, WAL_HEADER_SIZE, wal->file);
        
        if (read == 0) {
            // End of file
            break;
        }
        
        if (read != WAL_HEADER_SIZE) {
            // Partial header - truncated entry
            LOG_WARN("WAL recovery: partial header, truncating");
            break;
        }
        
        // Verify magic
        if (memcmp(header.magic, WAL_MAGIC, WAL_MAGIC_LEN) != 0) {
            LOG_ERROR("WAL recovery: invalid magic number");
            break;
        }
        
        // Verify length
        if (header.length > WAL_MAX_ENTRY_SIZE) {
            LOG_ERROR("WAL recovery: entry too large");
            break;
        }
        
        // Read payload
        char* payload = (char*)malloc(header.length);
        if (!payload) return -1;
        
        read = fread(payload, 1, header.length, wal->file);
        if (read != header.length) {
            free(payload);
            LOG_WARN("WAL recovery: partial payload, truncating");
            break;
        }
        
        // Verify checksum
        uint32_t checksum = crc32_compute(payload, header.length);
        if (checksum != header.checksum) {
            free(payload);
            LOG_ERROR("WAL recovery: checksum mismatch");
            break;
        }
        
        // Parse payload
        if (header.length < 8) {
            free(payload);
            continue;
        }
        
        // Read key length (big-endian)
        uint32_t key_len = ((uint8_t)payload[0] << 24) | 
                           ((uint8_t)payload[1] << 16) |
                           ((uint8_t)payload[2] << 8) | 
                           (uint8_t)payload[3];
        
        if (4 + key_len + 4 > header.length) {
            free(payload);
            continue;
        }
        
        char* key = payload + 4;
        
        // Read value length
        size_t value_offset = 4 + key_len;
        uint32_t value_len = ((uint8_t)payload[value_offset] << 24) | 
                             ((uint8_t)payload[value_offset + 1] << 16) |
                             ((uint8_t)payload[value_offset + 2] << 8) | 
                             (uint8_t)payload[value_offset + 3];
        
        char* value = payload + value_offset + 4;
        
        // Apply to memtable
        switch (header.type) {
            case WAL_TYPE_PUT:
                memtable_put(mt, key, key_len, value, value_len);
                break;
            case WAL_TYPE_DELETE:
                memtable_delete(mt, key, key_len);
                break;
            case WAL_TYPE_COMMIT:
                // Commit marker - no action needed
                break;
        }
        
        entries_recovered++;
        if (header.lsn > max_lsn) {
            max_lsn = header.lsn;
        }
        
        free(payload);
    }
    
    wal->current_lsn = max_lsn;
    
    // Seek to end for future appends
    fseek(wal->file, 0, SEEK_END);
    
    LOG_INFO("WAL recovery: recovered %d entries, max LSN = %llu", 
             entries_recovered, (unsigned long long)max_lsn);
    
    return entries_recovered;
}

void wal_truncate(WALContext* wal) {
    if (!wal || !wal->file) return;
    
    // Close and reopen with truncate
    fclose(wal->file);
    wal->file = fopen(wal->path, "wb+");
    wal->file_size = 0;
    // Keep current_lsn for monotonicity
}

// The log being flushed sits next to the current one: wal.ndb.flushing
static void rotated_path(const char* path, char* out, size_t out_size) {
    snprintf(out, out_size, "%s.flushing", path);
}

int wal_rotate(WALContext* wal) {
    if (!wal || !wal->file) return -1;
    
    char old_path[1100];
    rotated_path(wal->path, old_path, sizeof(old_path));
    
    fclose(wal->file);
    int result = rename(wal->path, old_path);
    if (result == 0) {
        wal->file = fopen(wal->path, "wb+");
        if (wal->file) {
            wal->file_size = 0;
            return 0;
        }
        rename(old_path, wal->path);
    }
    
    // Could not start a new log, so keep appending to the current one
    wal->file = fopen(wal->path, "ab+");
    return -1;
}

void wal_discard_rotated(WALContext* wal) {
    if (!wal) return;
    
    char old_path[1100];
    rotated_path(wal->path, old_path, sizeof(old_path));
    remove(old_path);
}

WALContext* wal_open_rotated(const char* path) {
    char old_path[1100];
    rotated_path(path, old_path, sizeof(old_path));
    return file_exists(old_path) ? wal_open(old_path) : NULL;
}
