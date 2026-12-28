/**
 * Ndb-C Logger Implementation
 */

#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <errno.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#else
#include <pthread.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fnmatch.h>
#include <unistd.h>
#include <sys/time.h>
#endif

// Global logger instance
Logger* g_logger = NULL;

// Log level names
static const char* level_names[] = {
    "TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"
};

// ANSI color codes
static const char* level_colors[] = {
    "\x1b[94m",  // TRACE - bright blue
    "\x1b[36m",  // DEBUG - cyan
    "\x1b[32m",  // INFO  - green
    "\x1b[33m",  // WARN  - yellow
    "\x1b[31m",  // ERROR - red
    "\x1b[35m"   // FATAL - magenta
};

static const char* color_reset = "\x1b[0m";

Logger* logger_create(LogLevel level, FILE* output) {
    Logger* logger = (Logger*)malloc(sizeof(Logger));
    if (!logger) return NULL;
    
    logger->level = level;
    logger->output = output ? output : stderr;
    logger->use_colors = true;
    logger->show_timestamp = true;
    logger->show_file_line = true;
    
#ifdef _WIN32
    InitializeCriticalSection(&logger->lock);
    // Enable ANSI colors on Windows 10+
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD dwMode = 0;
    GetConsoleMode(hOut, &dwMode);
    SetConsoleMode(hOut, dwMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
    pthread_mutex_init(&logger->lock, NULL);
#endif
    
    return logger;
}

void logger_destroy(Logger* logger) {
    if (!logger) return;
    
#ifdef _WIN32
    DeleteCriticalSection(&logger->lock);
#else
    pthread_mutex_destroy(&logger->lock);
#endif
    
    free(logger);
}

void logger_set_level(Logger* logger, LogLevel level) {
    if (logger) {
        logger->level = level;
    }
}

void logger_log(Logger* logger, LogLevel level, const char* file, 
                int line, const char* fmt, ...) {
    if (!logger || level < logger->level) return;
    
#ifdef _WIN32
    EnterCriticalSection(&logger->lock);
#else
    pthread_mutex_lock(&logger->lock);
#endif
    
    // Timestamp
    if (logger->show_timestamp) {
        time_t now = time(NULL);
        struct tm* tm_info = localtime(&now);
        char time_buf[32];
        strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", tm_info);
        fprintf(logger->output, "%s ", time_buf);
    }
    
    // Level with color
    if (logger->use_colors) {
        fprintf(logger->output, "%s%-5s%s ", 
                level_colors[level], level_names[level], color_reset);
    } else {
        fprintf(logger->output, "%-5s ", level_names[level]);
    }
    
    // File and line
    if (logger->show_file_line) {
        // Extract just the filename
        const char* filename = file;
        const char* slash = strrchr(file, '/');
        const char* backslash = strrchr(file, '\\');
        if (slash && (!backslash || slash > backslash)) {
            filename = slash + 1;
        } else if (backslash) {
            filename = backslash + 1;
        }
        fprintf(logger->output, "[%s:%d] ", filename, line);
    }
    
    // Message
    va_list args;
    va_start(args, fmt);
    vfprintf(logger->output, fmt, args);
    va_end(args);
    
    fprintf(logger->output, "\n");
    fflush(logger->output);
    
#ifdef _WIN32
    LeaveCriticalSection(&logger->lock);
#else
    pthread_mutex_unlock(&logger->lock);
#endif
}

// --- File Utilities ---

bool file_exists(const char* path) {
    if (!path) return false;
#ifdef _WIN32
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    return access(path, F_OK) == 0;
#endif
}

int64_t file_size(const char* path) {
    if (!path) return -1;
    
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    
    fseek(f, 0, SEEK_END);
    int64_t size = ftell(f);
    fclose(f);
    
    return size;
}

char* file_read_all(const char* path, size_t* size_out) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    
    if (size < 0) {
        fclose(f);
        return NULL;
    }
    
    char* data = (char*)malloc(size + 1);
    if (!data) {
        fclose(f);
        return NULL;
    }
    
    size_t read = fread(data, 1, size, f);
    fclose(f);
    
    data[read] = '\0';
    if (size_out) *size_out = read;
    
    return data;
}

int file_write_all(const char* path, const void* data, size_t size) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    
    size_t written = fwrite(data, 1, size, f);
    fclose(f);
    
    return (written == size) ? 0 : -1;
}

int file_sync(FILE* file) {
    if (!file || fflush(file) != 0) return -1;
#ifdef _WIN32
    return _commit(_fileno(file));
#else
    return fsync(fileno(file));
#endif
}

int ensure_directory(const char* path) {
    if (!path) return -1;
    
    char* temp = str_dup(path);
    if (!temp) return -1;
    
    int result = 0;
    char* p = temp;
    
    // Handle Windows drive letters
#ifdef _WIN32
    if (p[0] && p[1] == ':') {
        p += 2;
    }
#endif
    
    // Skip leading slashes
    while (*p == '/' || *p == '\\') p++;
    
    // Create each directory component
    while (*p) {
        // Find next separator
        while (*p && *p != '/' && *p != '\\') p++;
        
        if (*p) {
            char sep = *p;
            *p = '\0';
            
            if (!file_exists(temp)) {
#ifdef _WIN32
                if (_mkdir(temp) != 0 && errno != EEXIST) {
                    result = -1;
                    break;
                }
#else
                if (mkdir(temp, 0755) != 0 && errno != EEXIST) {
                    result = -1;
                    break;
                }
#endif
            }
            
            *p = sep;
            p++;
        }
    }
    
    // Create final directory
    if (result == 0 && !file_exists(temp)) {
#ifdef _WIN32
        result = _mkdir(temp);
#else
        result = mkdir(temp, 0755);
#endif
    }
    
    free(temp);
    return result;
}

char** list_files(const char* dir, const char* pattern, int* count_out) {
    if (!dir || !count_out) return NULL;
    
    *count_out = 0;
    char** files = NULL;
    int capacity = 0;
    
#ifdef _WIN32
    char search_path[MAX_PATH];
    snprintf(search_path, sizeof(search_path), "%s\\%s", dir, pattern ? pattern : "*");
    
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(search_path, &fd);
    
    if (hFind == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            if (*count_out >= capacity) {
                capacity = capacity ? capacity * 2 : 16;
                files = (char**)realloc(files, capacity * sizeof(char*));
            }
            
            char full_path[MAX_PATH];
            snprintf(full_path, sizeof(full_path), "%s\\%s", dir, fd.cFileName);
            files[*count_out] = str_dup(full_path);
            (*count_out)++;
        }
    } while (FindNextFileA(hFind, &fd));
    
    FindClose(hFind);
#else
    DIR* d = opendir(dir);
    if (!d) return NULL;
    
    struct dirent* entry;
    while ((entry = readdir(d)) != NULL) {
        // Some filesystems don't report a type
        if (entry->d_type == DT_REG || entry->d_type == DT_UNKNOWN) {
            if (!pattern || fnmatch(pattern, entry->d_name, 0) == 0) {
                if (*count_out >= capacity) {
                    capacity = capacity ? capacity * 2 : 16;
                    files = (char**)realloc(files, capacity * sizeof(char*));
                }
                
                char full_path[1024];
                snprintf(full_path, sizeof(full_path), "%s/%s", dir, entry->d_name);
                files[*count_out] = str_dup(full_path);
                (*count_out)++;
            }
        }
    }
    
    closedir(d);
#endif
    
    return files;
}

void free_file_list(char** files, int count) {
    if (!files) return;
    for (int i = 0; i < count; i++) {
        free(files[i]);
    }
    free(files);
}

// --- Time Utilities ---

uint64_t time_now_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t time = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (time / 10000) - 11644473600000ULL; // Convert to Unix epoch ms
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}

uint64_t time_now_us(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t time = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (time / 10) - 11644473600000000ULL;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000 + tv.tv_usec;
#endif
}

void time_format_iso(time_t t, char* buf, size_t buf_size) {
    struct tm* tm_info = gmtime(&t);
    strftime(buf, buf_size, "%Y-%m-%dT%H:%M:%SZ", tm_info);
}

// --- Platform Utilities ---

int get_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO sysinfo;
    GetSystemInfo(&sysinfo);
    return sysinfo.dwNumberOfProcessors;
#else
    return sysconf(_SC_NPROCESSORS_ONLN);
#endif
}
