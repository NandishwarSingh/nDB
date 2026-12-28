/**
 * Ndb-C: High-Performance LSM-Based Database
 * Main Entry Point
 */

#include "server.h"
#include "ndb.h"
#include "storage.h"
#include "sql.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

// Global server context for signal handling
static ServerContext* g_server = NULL;
static LSMEngine* g_engine = NULL;

// Signal handler
#ifdef _WIN32
static BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_BREAK_EVENT) {
        LOG_INFO("Shutdown signal received");
        if (g_server) {
            server_stop(g_server);
        }
        return TRUE;
    }
    return FALSE;
}
#else
static void signal_handler(int sig) {
    (void)sig;
    LOG_INFO("Shutdown signal received");
    if (g_server) {
        server_stop(g_server);
    }
}
#endif

static void print_usage(const char* program) {
    printf("Ndb-C: High-Performance LSM-Based Database v%d.%d.%d\n\n",
           NDB_VERSION_MAJOR, NDB_VERSION_MINOR, NDB_VERSION_PATCH);
    printf("Usage: %s [OPTIONS]\n\n", program);
    printf("Options:\n");
    printf("  -d, --data-dir DIR    Data directory (default: ./ndb_data)\n");
    printf("  -p, --port PORT       Server port (default: 5555)\n");
    printf("  -w, --workers N       Worker threads (default: 4)\n");
    printf("  -m, --memtable SIZE   MemTable size in MB (default: 4)\n");
    printf("  -c, --cli             Run in CLI mode (interactive)\n");
    printf("  -h, --help            Show this help\n");
    printf("\n");
    printf("Examples:\n");
    printf("  %s -d ./data -p 5555     Start server on port 5555\n", program);
    printf("  %s -c                     Start interactive CLI\n", program);
}

// Interactive CLI mode
static void run_cli(LSMEngine* engine) {
    char line[4096];
    
    printf("Ndb-C Interactive Shell\n");
    printf("Type 'help' for commands, 'quit' to exit.\n\n");
    
    while (1) {
        printf("ndb> ");
        fflush(stdout);
        
        if (!fgets(line, sizeof(line), stdin)) {
            break;
        }
        
        // Trim newline
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }
        
        if (len == 0) continue;
        
        // Built-in commands
        if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
            printf("Goodbye!\n");
            break;
        }
        
        if (strcmp(line, "help") == 0) {
            printf("Commands:\n");
            printf("  PUT <key> <value>   - Store a key-value pair\n");
            printf("  GET <key>           - Retrieve a value by key\n");
            printf("  DELETE <key>        - Delete a key\n");
            printf("  STATS               - Show database statistics\n");
            printf("  COMPACT             - Trigger compaction\n");
            printf("  SELECT * FROM kv    - List keys and values, 1000 unless you add LIMIT\n");
            printf("  quit/exit           - Exit the shell\n\n");
            continue;
        }
        
        // Parse and execute
        ParseResult* parse = sql_parse(line);
        
        if (parse->error_code != 0) {
            printf("Error: %s (at position %d)\n", 
                   parse->error_msg ? parse->error_msg : "Parse error",
                   parse->error_pos);
            sql_parse_result_free(parse);
            continue;
        }
        
        ExecResult* result = sql_execute(engine, parse->stmt);
        
        if (result->status != 0) {
            printf("Error: %s\n", result->error_msg ? result->error_msg : "Execution error");
        } else if (result->row_count > 0) {
            // Print results
            printf("Results (%d row%s):\n", result->row_count, result->row_count > 1 ? "s" : "");
            
            ResultRow* row = result->rows;
            int row_num = 1;
            while (row) {
                printf("%d. ", row_num++);
                for (int i = 0; i < row->count; i++) {
                    char* val_str = sql_value_to_string(&row->values[i]);
                    printf("%s%s", val_str, i < row->count - 1 ? " | " : "");
                    free(val_str);
                }
                printf("\n");
                row = row->next;
            }
        } else if (result->affected_rows > 0) {
            printf("OK, %d row%s affected.\n", 
                   result->affected_rows, result->affected_rows > 1 ? "s" : "");
        } else {
            printf("OK\n");
        }
        
        sql_exec_result_free(result);
        sql_parse_result_free(parse);
    }
}

int main(int argc, char** argv) {
    // Default options
    const char* data_dir = "./ndb_data";
    int port = 5555;
    int workers = 4;
    size_t memtable_mb = 4;
    bool cli_mode = false;
    
    // Parse arguments
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        else if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--data-dir") == 0) {
            if (i + 1 < argc) data_dir = argv[++i];
        }
        else if (strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--port") == 0) {
            if (i + 1 < argc) port = atoi(argv[++i]);
        }
        else if (strcmp(argv[i], "-w") == 0 || strcmp(argv[i], "--workers") == 0) {
            if (i + 1 < argc) workers = atoi(argv[++i]);
        }
        else if (strcmp(argv[i], "-m") == 0 || strcmp(argv[i], "--memtable") == 0) {
            if (i + 1 < argc) memtable_mb = atoi(argv[++i]);
        }
        else if (strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--cli") == 0) {
            cli_mode = true;
        }
    }
    
    // Initialize logger
    g_logger = logger_create(LOG_INFO, stderr);
    crc32_init();
    
    LOG_INFO("Ndb-C v%d.%d.%d starting...", 
             NDB_VERSION_MAJOR, NDB_VERSION_MINOR, NDB_VERSION_PATCH);
    
    // Create LSM engine
    size_t memtable_size = memtable_mb * 1024 * 1024;
    g_engine = lsm_create(data_dir, memtable_size, 10);
    
    if (!g_engine) {
        LOG_FATAL("Failed to create LSM engine");
        return 1;
    }
    
    LOG_INFO("LSM engine initialized: dir=%s, memtable=%zuMB", data_dir, memtable_mb);
    
    if (cli_mode) {
        // Interactive CLI mode
        run_cli(g_engine);
    } else {
        // Server mode
#ifdef _WIN32
        SetConsoleCtrlHandler(console_handler, TRUE);
#else
        signal(SIGINT, signal_handler);
        signal(SIGTERM, signal_handler);
#endif
        
        // Create and start server
        ServerOptions opts = {
            .port = port,
            .worker_threads = workers,
            .max_clients = 100,
            .bind_address = "0.0.0.0"
        };
        
        g_server = server_create(&opts, g_engine);
        
        if (!g_server) {
            LOG_FATAL("Failed to create server");
            lsm_destroy(g_engine);
            return 1;
        }
        
        LOG_INFO("Starting server on port %d with %d workers", port, workers);
        
        // This blocks until server is stopped
        server_start(g_server);
        
        // Cleanup
        server_destroy(g_server);
    }
    
    // Flush any pending data
    LOG_INFO("Flushing database...");
    lsm_flush(g_engine);
    
    // Cleanup
    lsm_destroy(g_engine);
    
    LOG_INFO("Ndb-C shutdown complete");
    logger_destroy(g_logger);
    return 0;
}

// --- High-level API implementation ---

NdbOptions ndb_default_options(void) {
    NdbOptions opts = {
        .data_dir = "./ndb_data",
        .memtable_size = 4 * 1024 * 1024,
        .wal_sync_interval = 0,
        .max_sstables = 10,
        .enable_compression = false
    };
    return opts;
}

NdbContext* ndb_open(const NdbOptions* opts) {
    NdbOptions effective = opts ? *opts : ndb_default_options();
    
    LSMEngine* engine = lsm_create(effective.data_dir, 
                                    effective.memtable_size,
                                    effective.max_sstables);
    
    return (NdbContext*)engine;
}

void ndb_close(NdbContext* ctx) {
    if (ctx) {
        lsm_flush((LSMEngine*)ctx);
        lsm_destroy((LSMEngine*)ctx);
    }
}

NdbError ndb_put(NdbContext* ctx, const char* key, const char* value) {
    if (!ctx || !key || !value) return NDB_ERR_INVALID;
    
    int rc = lsm_put((LSMEngine*)ctx, key, strlen(key), value, strlen(value));
    return rc == 0 ? NDB_OK : NDB_ERR_IO;
}

NdbError ndb_get(NdbContext* ctx, const char* key, char** value_out, size_t* len_out) {
    if (!ctx || !key || !value_out) return NDB_ERR_INVALID;
    
    void* value = NULL;
    size_t len = 0;
    
    int rc = lsm_get((LSMEngine*)ctx, key, strlen(key), &value, &len);
    
    if (rc != 0) return NDB_ERR_NOTFOUND;
    
    *value_out = (char*)value;
    if (len_out) *len_out = len;
    
    return NDB_OK;
}

NdbError ndb_delete(NdbContext* ctx, const char* key) {
    if (!ctx || !key) return NDB_ERR_INVALID;
    
    int rc = lsm_delete((LSMEngine*)ctx, key, strlen(key));
    return rc == 0 ? NDB_OK : NDB_ERR_IO;
}

NdbResult* ndb_execute(NdbContext* ctx, const char* sql) {
    NdbResult* result = (NdbResult*)calloc(1, sizeof(NdbResult));
    if (!result) return NULL;
    
    if (!ctx || !sql) {
        result->error = NDB_ERR_INVALID;
        result->error_msg = str_dup("Invalid arguments");
        return result;
    }
    
    ParseResult* parse = sql_parse(sql);
    
    if (parse->error_code != 0) {
        result->error = NDB_ERR_PARSE;
        result->error_msg = parse->error_msg ? str_dup(parse->error_msg) : str_dup("Parse error");
        sql_parse_result_free(parse);
        return result;
    }
    
    ExecResult* exec = sql_execute((LSMEngine*)ctx, parse->stmt);
    
    if (exec->status != 0) {
        result->error = NDB_ERR_IO;
        result->error_msg = exec->error_msg ? str_dup(exec->error_msg) : str_dup("Execution error");
    } else {
        result->count = exec->row_count;
    }
    
    sql_exec_result_free(exec);
    sql_parse_result_free(parse);
    
    return result;
}

void ndb_result_free(NdbResult* result) {
    if (result) {
        free(result->data);
        free(result->error_msg);
        free(result);
    }
}

NdbError ndb_compact(NdbContext* ctx) {
    if (!ctx) return NDB_ERR_INVALID;
    int rc = lsm_compact((LSMEngine*)ctx);
    return rc == 0 ? NDB_OK : NDB_ERR_IO;
}

NdbError ndb_flush(NdbContext* ctx) {
    if (!ctx) return NDB_ERR_INVALID;
    int rc = lsm_flush((LSMEngine*)ctx);
    return rc == 0 ? NDB_OK : NDB_ERR_IO;
}

NdbStats ndb_get_stats(NdbContext* ctx) {
    NdbStats stats = {0};
    if (!ctx) return stats;
    
    LSMStats engine_stats = lsm_get_stats((LSMEngine*)ctx);
    stats.keys_written = engine_stats.keys_written;
    stats.keys_deleted = engine_stats.keys_deleted;
    stats.bytes_written = engine_stats.bytes_written;
    stats.sstable_count = engine_stats.sstable_count;
    stats.memtable_size = engine_stats.memtable_bytes;
    stats.lsn = engine_stats.current_lsn;
    
    return stats;
}
