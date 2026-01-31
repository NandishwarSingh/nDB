/**
 * Ndb-C Dynamic Buffer Implementation
 */

#include "util.h"
#include <stdlib.h>
#include <string.h>

#define BUFFER_INITIAL_SIZE 256
#define BUFFER_GROWTH_FACTOR 2

Buffer* buffer_create(size_t initial_capacity) {
    Buffer* buf = (Buffer*)malloc(sizeof(Buffer));
    if (!buf) return NULL;
    
    if (initial_capacity == 0) {
        initial_capacity = BUFFER_INITIAL_SIZE;
    }
    
    buf->data = (char*)malloc(initial_capacity);
    if (!buf->data) {
        free(buf);
        return NULL;
    }
    
    buf->len = 0;
    buf->capacity = initial_capacity;
    return buf;
}

void buffer_destroy(Buffer* buf) {
    if (buf) {
        free(buf->data);
        free(buf);
    }
}

static int buffer_ensure_capacity(Buffer* buf, size_t needed) {
    if (buf->capacity >= needed) return 0;
    
    size_t new_capacity = buf->capacity;
    while (new_capacity < needed) {
        new_capacity *= BUFFER_GROWTH_FACTOR;
    }
    
    char* new_data = (char*)realloc(buf->data, new_capacity);
    if (!new_data) return -1;
    
    buf->data = new_data;
    buf->capacity = new_capacity;
    return 0;
}

int buffer_append(Buffer* buf, const void* data, size_t len) {
    if (!buf || !data || len == 0) return 0;
    
    if (buffer_ensure_capacity(buf, buf->len + len) != 0) {
        return -1;
    }
    
    memcpy(buf->data + buf->len, data, len);
    buf->len += len;
    return 0;
}

int buffer_append_byte(Buffer* buf, uint8_t byte) {
    return buffer_append(buf, &byte, 1);
}

int buffer_append_u16(Buffer* buf, uint16_t val) {
    // Big-endian
    uint8_t bytes[2] = {
        (uint8_t)(val >> 8),
        (uint8_t)(val & 0xFF)
    };
    return buffer_append(buf, bytes, 2);
}

int buffer_append_u32(Buffer* buf, uint32_t val) {
    // Big-endian
    uint8_t bytes[4] = {
        (uint8_t)(val >> 24),
        (uint8_t)((val >> 16) & 0xFF),
        (uint8_t)((val >> 8) & 0xFF),
        (uint8_t)(val & 0xFF)
    };
    return buffer_append(buf, bytes, 4);
}

int buffer_append_u64(Buffer* buf, uint64_t val) {
    // Big-endian
    uint8_t bytes[8] = {
        (uint8_t)(val >> 56),
        (uint8_t)((val >> 48) & 0xFF),
        (uint8_t)((val >> 40) & 0xFF),
        (uint8_t)((val >> 32) & 0xFF),
        (uint8_t)((val >> 24) & 0xFF),
        (uint8_t)((val >> 16) & 0xFF),
        (uint8_t)((val >> 8) & 0xFF),
        (uint8_t)(val & 0xFF)
    };
    return buffer_append(buf, bytes, 8);
}

int buffer_append_string(Buffer* buf, const char* str) {
    if (!str) return 0;
    return buffer_append(buf, str, strlen(str));
}

void buffer_clear(Buffer* buf) {
    if (buf) {
        buf->len = 0;
    }
}

char* buffer_detach(Buffer* buf, size_t* len_out) {
    if (!buf) return NULL;
    
    char* data = buf->data;
    if (len_out) *len_out = buf->len;
    
    buf->data = NULL;
    buf->len = 0;
    buf->capacity = 0;
    
    return data;
}

// --- String Utilities ---

size_t str_copy(char* dst, const char* src, size_t dst_size) {
    if (!dst || !src || dst_size == 0) return 0;
    
    size_t src_len = strlen(src);
    size_t copy_len = (src_len < dst_size - 1) ? src_len : dst_size - 1;
    
    memcpy(dst, src, copy_len);
    dst[copy_len] = '\0';
    
    return copy_len;
}

char* str_dup(const char* str) {
    if (!str) return NULL;
    size_t len = strlen(str);
    char* dup = (char*)malloc(len + 1);
    if (dup) {
        memcpy(dup, str, len + 1);
    }
    return dup;
}

char* str_ndup(const char* str, size_t len) {
    if (!str) return NULL;
    char* dup = (char*)malloc(len + 1);
    if (dup) {
        memcpy(dup, str, len);
        dup[len] = '\0';
    }
    return dup;
}

int str_casecmp(const char* s1, const char* s2) {
    if (!s1 || !s2) return s1 ? 1 : (s2 ? -1 : 0);
    
    while (*s1 && *s2) {
        int c1 = (*s1 >= 'A' && *s1 <= 'Z') ? *s1 + 32 : *s1;
        int c2 = (*s2 >= 'A' && *s2 <= 'Z') ? *s2 + 32 : *s2;
        if (c1 != c2) return c1 - c2;
        s1++;
        s2++;
    }
    return *s1 - *s2;
}

int str_ncasecmp(const char* s1, const char* s2, size_t n) {
    if (!s1 || !s2 || n == 0) return 0;
    
    while (n-- && *s1 && *s2) {
        int c1 = (*s1 >= 'A' && *s1 <= 'Z') ? *s1 + 32 : *s1;
        int c2 = (*s2 >= 'A' && *s2 <= 'Z') ? *s2 + 32 : *s2;
        if (c1 != c2) return c1 - c2;
        s1++;
        s2++;
    }
    if (n == (size_t)-1) return 0;
    return *s1 - *s2;
}

char* str_trim(char* str) {
    if (!str) return NULL;
    
    // Trim leading whitespace
    while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\r') {
        str++;
    }
    
    if (*str == '\0') return str;
    
    // Trim trailing whitespace
    char* end = str + strlen(str) - 1;
    while (end > str && (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')) {
        end--;
    }
    end[1] = '\0';
    
    return str;
}

bool str_starts_with(const char* str, const char* prefix) {
    if (!str || !prefix) return false;
    size_t prefix_len = strlen(prefix);
    return strncmp(str, prefix, prefix_len) == 0;
}

bool str_ends_with(const char* str, const char* suffix) {
    if (!str || !suffix) return false;
    size_t str_len = strlen(str);
    size_t suffix_len = strlen(suffix);
    if (suffix_len > str_len) return false;
    return strcmp(str + str_len - suffix_len, suffix) == 0;
}

// --- Memory Utilities ---

void* safe_malloc(size_t size) {
    void* ptr = malloc(size);
    if (ptr) memset(ptr, 0, size);
    return ptr;
}

void* safe_calloc(size_t count, size_t size) {
    return calloc(count, size);
}

void* safe_realloc(void* ptr, size_t size) {
    return realloc(ptr, size);
}
