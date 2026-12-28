/**
 * Ndb-C Utilities Header
 * CRC32, Buffer, Logger, and common utilities
 */

#ifndef UTIL_H
#define UTIL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>

// Platform-specific includes for synchronization primitives
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

// --- CRC32 ---

// Initialize CRC32 lookup table (call once at startup)
void crc32_init(void);

// Compute CRC32 checksum
uint32_t crc32_compute(const void* data, size_t len);

// Incremental CRC32
uint32_t crc32_update(uint32_t crc, const void* data, size_t len);
uint32_t crc32_finalize(uint32_t crc);

// --- Dynamic Buffer ---

typedef struct {
    char* data;
    size_t len;
    size_t capacity;
} Buffer;

Buffer* buffer_create(size_t initial_capacity);
void buffer_destroy(Buffer* buf);
int buffer_append(Buffer* buf, const void* data, size_t len);
int buffer_append_byte(Buffer* buf, uint8_t byte);
int buffer_append_u16(Buffer* buf, uint16_t val);
int buffer_append_u32(Buffer* buf, uint32_t val);
int buffer_append_u64(Buffer* buf, uint64_t val);
int buffer_append_string(Buffer* buf, const char* str);
void buffer_clear(Buffer* buf);
char* buffer_detach(Buffer* buf, size_t* len_out);

// --- JSON ---

// Get a string field of a JSON object, with its escapes decoded. The result is
// null-terminated and the caller frees it. NULL if the field is missing, isn't
// a string, or the JSON before it is broken.
char* json_get_string(const char* json, size_t len, const char* field, size_t* len_out);

// Append text as a JSON string, with quotes around it and escapes where needed
int buffer_append_json(Buffer* buf, const char* text, size_t len);

// --- Logger ---

typedef enum {
    LOG_TRACE = 0,
    LOG_DEBUG = 1,
    LOG_INFO = 2,
    LOG_WARN = 3,
    LOG_ERROR = 4,
    LOG_FATAL = 5
} LogLevel;

typedef struct {
    LogLevel level;
    FILE* output;
    bool use_colors;
    bool show_timestamp;
    bool show_file_line;
#ifdef _WIN32
    CRITICAL_SECTION lock;
#else
    pthread_mutex_t lock;
#endif
} Logger;

// Global logger
extern Logger* g_logger;

// Logger API
Logger* logger_create(LogLevel level, FILE* output);
void logger_destroy(Logger* logger);
void logger_set_level(Logger* logger, LogLevel level);

// Logging macros
#define LOG_TRACE(...) logger_log(g_logger, LOG_TRACE, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_DEBUG(...) logger_log(g_logger, LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_INFO(...)  logger_log(g_logger, LOG_INFO, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_WARN(...)  logger_log(g_logger, LOG_WARN, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_ERROR(...) logger_log(g_logger, LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_FATAL(...) logger_log(g_logger, LOG_FATAL, __FILE__, __LINE__, __VA_ARGS__)

void logger_log(Logger* logger, LogLevel level, const char* file, 
                int line, const char* fmt, ...);

// --- String Utilities ---

// Safe string copy (always null-terminates)
size_t str_copy(char* dst, const char* src, size_t dst_size);

// String duplicate with length
char* str_dup(const char* str);
char* str_ndup(const char* str, size_t len);

// Case-insensitive string compare
int str_casecmp(const char* s1, const char* s2);
int str_ncasecmp(const char* s1, const char* s2, size_t n);

// String trim (modifies in place)
char* str_trim(char* str);

// String starts/ends with
bool str_starts_with(const char* str, const char* prefix);
bool str_ends_with(const char* str, const char* suffix);

// --- Memory Utilities ---

// Safe malloc with zero-initialization
void* safe_malloc(size_t size);
void* safe_calloc(size_t count, size_t size);
void* safe_realloc(void* ptr, size_t size);

// --- File Utilities ---

// Check if file exists
bool file_exists(const char* path);

// Get file size
int64_t file_size(const char* path);

// Read entire file into memory (caller frees)
char* file_read_all(const char* path, size_t* size_out);

// Write buffer to file
int file_write_all(const char* path, const void* data, size_t size);

// Flush a file's buffered data and wait until it is on disk
int file_sync(FILE* file);

// Ensure directory exists (creates if needed)
int ensure_directory(const char* path);

// List files in directory
char** list_files(const char* dir, const char* pattern, int* count_out);
void free_file_list(char** files, int count);

// --- Time Utilities ---

// Get current timestamp in milliseconds
uint64_t time_now_ms(void);

// Get current timestamp in microseconds
uint64_t time_now_us(void);

// Format timestamp as ISO 8601 string
void time_format_iso(time_t t, char* buf, size_t buf_size);

// --- Platform Utilities ---

// Get number of CPU cores
int get_cpu_count(void);

// --- Hash Functions ---

// MurmurHash3 (for bloom filter and hash tables)
uint32_t murmurhash3_32(const void* key, size_t len, uint32_t seed);
uint64_t murmurhash3_64(const void* key, size_t len, uint64_t seed);

#endif // UTIL_H
