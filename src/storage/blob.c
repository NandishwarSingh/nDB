/**
 * Ndb-C Blob Storage Implementation
 * Direct-to-disk chunked storage for large files with streaming support
 * 
 * Chunks stored as files in blob_data/ directory (bypasses memtable)
 * Metadata stored in LSM (small JSON values)
 * Crash-safe with two-phase writes (.tmp -> .bin)
 */

#include "blob.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define PATH_SEP "\\"
#else
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#define PATH_SEP "/"
#endif

// ============== Helper Functions ==============

// Generate LSM key for blob metadata
void blob_make_key(char* buffer, size_t buf_size, 
                   const char* blob_id, int chunk_index) {
    if (chunk_index < 0) {
        snprintf(buffer, buf_size, "blob:%s:meta", blob_id);
    } else {
        snprintf(buffer, buf_size, "blob:%s:%d", blob_id, chunk_index);
    }
}

// Generate file path for a chunk
void blob_chunk_path(char* buffer, size_t buf_size,
                     const char* blob_dir, const char* blob_id, uint32_t chunk_index) {
    snprintf(buffer, buf_size, "%s" PATH_SEP "%s_%u.bin", 
             blob_dir, blob_id, chunk_index);
}

// Generate temp file path for crash-safe writes
static void blob_chunk_tmp_path(char* buffer, size_t buf_size,
                                const char* blob_dir, const char* blob_id, 
                                uint32_t chunk_index) {
    snprintf(buffer, buf_size, "%s" PATH_SEP "%s_%u.tmp", 
             blob_dir, blob_id, chunk_index);
}

// A blob ID becomes part of a file name, so it can't hold a path
static bool is_file_name(const char* blob_id) {
    return *blob_id && !strpbrk(blob_id, "/\\:");
}

Buffer* blob_metadata_to_json(const BlobMetadata* meta) {
    Buffer* json = buffer_create(512);
    if (!json) return NULL;
    
    char numbers[192];
    snprintf(numbers, sizeof(numbers),
        ",\"total_size\":%llu,\"chunk_count\":%u,"
        "\"created_at\":%llu,\"modified_at\":%llu}",
        (unsigned long long)meta->total_size,
        meta->chunk_count,
        (unsigned long long)meta->created_at,
        (unsigned long long)meta->modified_at);
    
    if (buffer_append_string(json, "{\"blob_id\":") != 0 ||
        buffer_append_json(json, meta->blob_id, strlen(meta->blob_id)) != 0 ||
        buffer_append_string(json, ",\"content_type\":") != 0 ||
        buffer_append_json(json, meta->content_type, strlen(meta->content_type)) != 0 ||
        buffer_append_string(json, numbers) != 0) {
        buffer_destroy(json);
        return NULL;
    }
    return json;
}

static uint64_t json_number(const char* json, const char* name) {
    const char* p = strstr(json, name);
    return p ? strtoull(p + strlen(name), NULL, 10) : 0;
}

// Parse JSON to metadata
static int json_to_metadata(const char* json, size_t len, BlobMetadata* meta) {
    if (!json || !meta) return -1;
    
    memset(meta, 0, sizeof(BlobMetadata));
    
    // Stored values have no terminator, and the number search needs one
    char* text = str_ndup(json, len);
    char* blob_id = json_get_string(json, len, "blob_id", NULL);
    char* content_type = json_get_string(json, len, "content_type", NULL);
    int result = -1;
    
    if (text && blob_id && content_type) {
        str_copy(meta->blob_id, blob_id, BLOB_MAX_ID_LEN);
        str_copy(meta->content_type, content_type, BLOB_MAX_CONTENT_TYPE_LEN);
        meta->total_size = json_number(text, "\"total_size\":");
        meta->chunk_count = (uint32_t)json_number(text, "\"chunk_count\":");
        meta->created_at = json_number(text, "\"created_at\":");
        meta->modified_at = json_number(text, "\"modified_at\":");
        result = 0;
    }
    
    free(text);
    free(blob_id);
    free(content_type);
    return result;
}

// Write data to file atomically (two-phase: tmp -> rename)
static int write_file_atomic(const char* final_path, const char* tmp_path,
                             const void* data, size_t len) {
    // Write to temp file
    FILE* f = fopen(tmp_path, "wb");
    if (!f) {
        LOG_ERROR("Failed to create temp file: %s (errno=%d)", tmp_path, errno);
        return -1;
    }
    
    size_t written = fwrite(data, 1, len, f);
    fflush(f);
    fclose(f);
    
    if (written != len) {
        remove(tmp_path);
        LOG_ERROR("Failed to write temp file: %s (wrote %zu of %zu)", tmp_path, written, len);
        return -1;
    }
    
    // Remove old file if exists
    remove(final_path);
    
    // Rename temp to final (atomic on most filesystems)
    if (rename(tmp_path, final_path) != 0) {
        LOG_ERROR("Failed to rename %s -> %s (errno=%d)", tmp_path, final_path, errno);
        remove(tmp_path);
        return -1;
    }
    
    return 0;
}

// Read entire file into memory
static int read_file(const char* path, void** data_out, size_t* len_out) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    
    if (size < 0) {
        fclose(f);
        return -1;
    }
    
    void* data = malloc((size_t)size);
    if (!data) {
        fclose(f);
        return -1;
    }
    
    size_t read = fread(data, 1, (size_t)size, f);
    fclose(f);
    
    if (read != (size_t)size) {
        free(data);
        return -1;
    }
    
    *data_out = data;
    *len_out = (size_t)size;
    return 0;
}

// ============== BlobStore Implementation ==============

BlobStore* blob_store_create(const char* data_dir, LSMEngine* lsm) {
    if (!data_dir || !lsm) return NULL;
    
    BlobStore* store = (BlobStore*)malloc(sizeof(BlobStore));
    if (!store) return NULL;
    
    // Store data_dir
    store->data_dir = str_dup(data_dir);
    if (!store->data_dir) {
        free(store);
        return NULL;
    }
    
    // Create blob_data subdirectory path
    size_t path_len = strlen(data_dir) + strlen(BLOB_DIR_NAME) + 2;
    store->blob_dir = (char*)malloc(path_len);
    if (!store->blob_dir) {
        free(store->data_dir);
        free(store);
        return NULL;
    }
    snprintf(store->blob_dir, path_len, "%s" PATH_SEP "%s", data_dir, BLOB_DIR_NAME);
    
    // Create blob_data directory
    if (ensure_directory(store->blob_dir) != 0) {
        LOG_ERROR("Failed to create blob directory: %s", store->blob_dir);
        free(store->blob_dir);
        free(store->data_dir);
        free(store);
        return NULL;
    }
    
    store->lsm = lsm;
    
    // Recover from any incomplete writes
    blob_store_recover(store);
    
    LOG_INFO("BlobStore initialized: %s", store->blob_dir);
    return store;
}

void blob_store_destroy(BlobStore* store) {
    if (!store) return;
    free(store->blob_dir);
    free(store->data_dir);
    free(store);
}

int blob_store_recover(BlobStore* store) {
    if (!store || !store->blob_dir) return -1;
    
    int cleaned = 0;
    
#ifdef _WIN32
    // Windows: Find and delete .tmp files
    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s\\*.tmp", store->blob_dir);
    
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char path[512];
            snprintf(path, sizeof(path), "%s\\%s", store->blob_dir, fd.cFileName);
            if (remove(path) == 0) {
                LOG_WARN("Cleaned up incomplete blob: %s", fd.cFileName);
                cleaned++;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    // POSIX: Find and delete .tmp files
    DIR* dir = opendir(store->blob_dir);
    if (dir) {
        struct dirent* ent;
        while ((ent = readdir(dir)) != NULL) {
            if (str_ends_with(ent->d_name, ".tmp")) {
                char path[512];
                snprintf(path, sizeof(path), "%s/%s", store->blob_dir, ent->d_name);
                if (remove(path) == 0) {
                    LOG_WARN("Cleaned up incomplete blob: %s", ent->d_name);
                    cleaned++;
                }
            }
        }
        closedir(dir);
    }
#endif
    
    if (cleaned > 0) {
        LOG_INFO("Blob recovery: deleted %d incomplete files", cleaned);
    }
    return cleaned;
}

int blob_store_put_chunk(BlobStore* store, const char* blob_id,
                         const char* content_type, uint64_t total_size,
                         uint32_t chunk_index, const void* chunk_data, size_t chunk_len) {
    if (!store || !blob_id || !chunk_data) return -1;
    if (!is_file_name(blob_id)) {
        LOG_ERROR("Invalid blob ID: %s", blob_id);
        return -1;
    }
    
    // Build file paths
    char final_path[512], tmp_path[512];
    blob_chunk_path(final_path, sizeof(final_path), store->blob_dir, blob_id, chunk_index);
    blob_chunk_tmp_path(tmp_path, sizeof(tmp_path), store->blob_dir, blob_id, chunk_index);
    
    // Write chunk to file (two-phase for crash safety)
    int result = write_file_atomic(final_path, tmp_path, chunk_data, chunk_len);
    if (result != 0) return -1;
    
    // Update metadata in LSM (on first chunk)
    if (chunk_index == 0) {
        BlobMetadata meta = {0};
        strncpy(meta.blob_id, blob_id, BLOB_MAX_ID_LEN - 1);
        if (content_type) {
            strncpy(meta.content_type, content_type, BLOB_MAX_CONTENT_TYPE_LEN - 1);
        }
        meta.total_size = total_size;
        meta.chunk_count = blob_calc_chunk_count(total_size);
        meta.created_at = (uint64_t)time(NULL);
        meta.modified_at = meta.created_at;
        
        Buffer* json = blob_metadata_to_json(&meta);
        if (!json) return -1;
        
        char key[BLOB_MAX_ID_LEN + 32];
        blob_make_key(key, sizeof(key), blob_id, -1);
        result = lsm_put(store->lsm, key, strlen(key), json->data, json->len);
        buffer_destroy(json);
        
        if (result != 0) return -1;
    }
    
    LOG_DEBUG("Stored blob chunk: %s[%u] (%zu bytes) -> %s", 
              blob_id, chunk_index, chunk_len, final_path);
    return 0;
}

int blob_store_get_chunk(BlobStore* store, const char* blob_id,
                         uint32_t chunk_index, void** data_out, size_t* len_out) {
    if (!store || !blob_id || !data_out || !is_file_name(blob_id)) return -1;
    
    char path[512];
    blob_chunk_path(path, sizeof(path), store->blob_dir, blob_id, chunk_index);
    
    int result = read_file(path, data_out, len_out);
    if (result != 0) {
        return 1;  // Not found
    }
    
    return 0;
}

int blob_store_get_info(BlobStore* store, const char* blob_id, BlobMetadata* meta_out) {
    if (!store || !blob_id || !meta_out) return -1;
    
    char key[BLOB_MAX_ID_LEN + 32];
    blob_make_key(key, sizeof(key), blob_id, -1);
    
    void* data = NULL;
    size_t len = 0;
    int result = lsm_get(store->lsm, key, strlen(key), &data, &len);
    if (result != 0) {
        return (result == 1) ? 1 : -1;
    }
    
    result = json_to_metadata((const char*)data, len, meta_out);
    free(data);
    
    return result;
}

int blob_store_delete(BlobStore* store, const char* blob_id) {
    if (!store || !blob_id || !is_file_name(blob_id)) return -1;
    
    // Get metadata to know chunk count
    BlobMetadata meta;
    int result = blob_store_get_info(store, blob_id, &meta);
    if (result != 0) return result;
    
    // Delete all chunk files
    char path[512];
    for (uint32_t i = 0; i < meta.chunk_count; i++) {
        blob_chunk_path(path, sizeof(path), store->blob_dir, blob_id, i);
        remove(path);
    }
    
    // Delete metadata from LSM
    char key[BLOB_MAX_ID_LEN + 32];
    blob_make_key(key, sizeof(key), blob_id, -1);
    lsm_delete(store->lsm, key, strlen(key));
    
    LOG_INFO("Deleted blob: %s (%u chunks)", blob_id, meta.chunk_count);
    return 0;
}

int blob_store_stream(BlobStore* store, const char* blob_id,
                      BlobStreamCallback callback, void* ctx) {
    if (!store || !blob_id || !callback) return -1;
    
    // Get metadata
    BlobMetadata meta;
    int result = blob_store_get_info(store, blob_id, &meta);
    if (result != 0) return result;
    
    // Stream each chunk
    for (uint32_t i = 0; i < meta.chunk_count; i++) {
        void* chunk_data = NULL;
        size_t chunk_len = 0;
        
        result = blob_store_get_chunk(store, blob_id, i, &chunk_data, &chunk_len);
        if (result != 0) {
            return -1;  // Chunk missing
        }
        
        int cb_result = callback(ctx, i, chunk_data, chunk_len);
        free(chunk_data);
        
        if (cb_result != 0) {
            return cb_result;  // Callback stopped
        }
    }
    
    return 0;
}

// ============== Legacy API (uses LSM directly) ==============
// Kept for backwards compatibility and small values

int blob_put_chunk(LSMEngine* lsm, const char* blob_id,
                   const char* content_type, uint64_t total_size,
                   uint32_t chunk_index, const void* chunk_data, size_t chunk_len) {
    if (!lsm || !blob_id || !chunk_data) return -1;
    
    char key[BLOB_MAX_ID_LEN + 32];
    
    // Store the chunk in LSM
    blob_make_key(key, sizeof(key), blob_id, (int)chunk_index);
    int result = lsm_put(lsm, key, strlen(key), chunk_data, chunk_len);
    if (result != 0) {
        LOG_ERROR("blob_put_chunk: lsm_put failed for key=%s, chunk_len=%zu", 
                  key, chunk_len);
        return -1;
    }
    
    // Update metadata on first chunk
    if (chunk_index == 0) {
        BlobMetadata meta = {0};
        strncpy(meta.blob_id, blob_id, BLOB_MAX_ID_LEN - 1);
        if (content_type) {
            strncpy(meta.content_type, content_type, BLOB_MAX_CONTENT_TYPE_LEN - 1);
        }
        meta.total_size = total_size;
        meta.chunk_count = blob_calc_chunk_count(total_size);
        meta.created_at = (uint64_t)time(NULL);
        meta.modified_at = meta.created_at;
        
        Buffer* json = blob_metadata_to_json(&meta);
        if (!json) return -1;
        
        blob_make_key(key, sizeof(key), blob_id, -1);
        result = lsm_put(lsm, key, strlen(key), json->data, json->len);
        buffer_destroy(json);
        
        if (result != 0) return -1;
    }
    
    return 0;
}

int blob_get_chunk(LSMEngine* lsm, const char* blob_id,
                   uint32_t chunk_index, void** data_out, size_t* len_out) {
    if (!lsm || !blob_id || !data_out) return -1;
    
    char key[BLOB_MAX_ID_LEN + 32];
    blob_make_key(key, sizeof(key), blob_id, (int)chunk_index);
    
    int result = lsm_get(lsm, key, strlen(key), data_out, len_out);
    return (result != 0) ? ((result == 1) ? 1 : -1) : 0;
}

int blob_get_info(LSMEngine* lsm, const char* blob_id, BlobMetadata* meta_out) {
    if (!lsm || !blob_id || !meta_out) return -1;
    
    char key[BLOB_MAX_ID_LEN + 32];
    blob_make_key(key, sizeof(key), blob_id, -1);
    
    void* data = NULL;
    size_t len = 0;
    int result = lsm_get(lsm, key, strlen(key), &data, &len);
    if (result != 0) return (result == 1) ? 1 : -1;
    
    result = json_to_metadata((const char*)data, len, meta_out);
    free(data);
    return result;
}

int blob_delete(LSMEngine* lsm, const char* blob_id) {
    if (!lsm || !blob_id) return -1;
    
    BlobMetadata meta;
    int result = blob_get_info(lsm, blob_id, &meta);
    if (result != 0) return result;
    
    char key[BLOB_MAX_ID_LEN + 32];
    
    // Delete all chunks from LSM
    for (uint32_t i = 0; i < meta.chunk_count; i++) {
        blob_make_key(key, sizeof(key), blob_id, (int)i);
        lsm_delete(lsm, key, strlen(key));
    }
    
    // Delete metadata
    blob_make_key(key, sizeof(key), blob_id, -1);
    lsm_delete(lsm, key, strlen(key));
    
    return 0;
}

int blob_stream(LSMEngine* lsm, const char* blob_id,
                BlobStreamCallback callback, void* ctx) {
    if (!lsm || !blob_id || !callback) return -1;
    
    BlobMetadata meta;
    int result = blob_get_info(lsm, blob_id, &meta);
    if (result != 0) return result;
    
    for (uint32_t i = 0; i < meta.chunk_count; i++) {
        void* chunk_data = NULL;
        size_t chunk_len = 0;
        
        result = blob_get_chunk(lsm, blob_id, i, &chunk_data, &chunk_len);
        if (result != 0) return -1;
        
        int cb_result = callback(ctx, i, chunk_data, chunk_len);
        free(chunk_data);
        
        if (cb_result != 0) return cb_result;
    }
    
    return 0;
}
