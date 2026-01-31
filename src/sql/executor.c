/**
 * Ndb-C SQL Executor Implementation
 * Executes parsed SQL statements against the LSM storage engine
 */

#include "sql.h"
#include "storage.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

// Execute a PUT statement
static ExecResult* exec_put(LSMEngine* engine, PutStmt* stmt) {
    ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
    if (!result) return NULL;
    
    if (!stmt->key || !stmt->value) {
        result->status = -1;
        result->error_msg = str_dup("PUT requires key and value");
        return result;
    }
    
    int rc = lsm_put(engine, stmt->key, strlen(stmt->key), 
                     stmt->value, strlen(stmt->value));
    
    if (rc != 0) {
        result->status = rc;
        result->error_msg = str_dup("Failed to put key-value");
    } else {
        result->affected_rows = 1;
    }
    
    return result;
}

// Execute a GET statement
static ExecResult* exec_get(LSMEngine* engine, GetStmt* stmt) {
    ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
    if (!result) return NULL;
    
    if (!stmt->key) {
        result->status = -1;
        result->error_msg = str_dup("GET requires key");
        return result;
    }
    
    void* value = NULL;
    size_t value_len = 0;
    
    int rc = lsm_get(engine, stmt->key, strlen(stmt->key), &value, &value_len);
    
    if (rc != 0) {
        result->status = 0; // Not found is not an error
        result->row_count = 0;
    } else {
        // Create result row
        ResultRow* row = (ResultRow*)calloc(1, sizeof(ResultRow));
        row->values = (SQLValue*)calloc(1, sizeof(SQLValue));
        row->count = 1;
        
        row->values[0].type = VAL_STRING;
        row->values[0].str.data = str_ndup((char*)value, value_len);
        row->values[0].str.len = value_len;
        
        result->rows = row;
        result->row_count = 1;
        
        free(value);
    }
    
    return result;
}

// Execute a DELETE statement
static ExecResult* exec_delete(LSMEngine* engine, DeleteStmt* stmt) {
    ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
    if (!result) return NULL;
    
    if (!stmt->table) {
        result->status = -1;
        result->error_msg = str_dup("DELETE requires key/table");
        return result;
    }
    
    // For simple key delete
    int rc = lsm_delete(engine, stmt->table, strlen(stmt->table));
    
    if (rc != 0) {
        result->status = rc;
        result->error_msg = str_dup("Failed to delete key");
    } else {
        result->affected_rows = 1;
    }
    
    return result;
}

// Execute COMPACT command
static ExecResult* exec_compact(LSMEngine* engine) {
    ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
    if (!result) return NULL;
    
    int rc = lsm_compact(engine);
    
    if (rc != 0) {
        result->status = rc;
        result->error_msg = str_dup("Compaction failed");
    }
    
    return result;
}

// Execute STATS command
static ExecResult* exec_stats(LSMEngine* engine) {
    ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
    if (!result) return NULL;
    
    // Build stats as key-value pairs
    ResultRow* row = (ResultRow*)calloc(1, sizeof(ResultRow));
    row->values = (SQLValue*)calloc(6, sizeof(SQLValue));
    row->count = 6;
    
    row->values[0] = sql_value_int((int64_t)engine->keys_written);
    row->values[1] = sql_value_int((int64_t)engine->keys_deleted);
    row->values[2] = sql_value_int((int64_t)engine->bytes_written);
    row->values[3] = sql_value_int((int64_t)engine->sstable_count);
    row->values[4] = sql_value_int((int64_t)engine->active_memtable->size_bytes);
    row->values[5] = sql_value_int((int64_t)engine->current_lsn);
    
    result->rows = row;
    result->row_count = 1;
    
    return result;
}

// Execute SELECT (scan all keys matching pattern)
static ExecResult* exec_select(LSMEngine* engine, SelectStmt* stmt) {
    ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
    if (!result) return NULL;
    
    // For now, just scan the active memtable
    // In a full implementation, we'd merge with SSTables
    
    MemTableIterator* it = memtable_iterator_create(engine->active_memtable);
    ResultRow* first_row = NULL;
    ResultRow* last_row = NULL;
    int count = 0;
    int offset = stmt->offset;
    int limit = stmt->limit > 0 ? stmt->limit : 1000; // Default limit
    
    while (memtable_iterator_valid(it)) {
        size_t key_len, value_len;
        bool is_tombstone;
        
        const char* key = memtable_iterator_key(it, &key_len);
        const void* value = memtable_iterator_value(it, &value_len, &is_tombstone);
        
        // Skip tombstones
        if (is_tombstone) {
            memtable_iterator_next(it);
            continue;
        }
        
        // Apply WHERE filter if present
        if (stmt->where) {
            bool match = false;
            
            // Check if the key matches (treating key as the "key" column)
            if (stmt->where->column && str_casecmp(stmt->where->column, "key") == 0) {
                if (stmt->where->value.type == VAL_STRING) {
                    int cmp = strcmp(key, stmt->where->value.str.data);
                    switch (stmt->where->op) {
                        case OP_EQ: match = (cmp == 0); break;
                        case OP_NE: match = (cmp != 0); break;
                        case OP_LT: match = (cmp < 0); break;
                        case OP_LE: match = (cmp <= 0); break;
                        case OP_GT: match = (cmp > 0); break;
                        case OP_GE: match = (cmp >= 0); break;
                        default: match = false;
                    }
                }
            }
            
            if (!match) {
                memtable_iterator_next(it);
                continue;
            }
        }
        
        // Handle offset
        if (offset > 0) {
            offset--;
            memtable_iterator_next(it);
            continue;
        }
        
        // Handle limit
        if (count >= limit) break;
        
        // Create result row with key and value
        ResultRow* row = (ResultRow*)calloc(1, sizeof(ResultRow));
        row->values = (SQLValue*)calloc(2, sizeof(SQLValue));
        row->count = 2;
        
        row->values[0].type = VAL_STRING;
        row->values[0].str.data = str_ndup(key, key_len);
        row->values[0].str.len = key_len;
        
        row->values[1].type = VAL_STRING;
        row->values[1].str.data = str_ndup((const char*)value, value_len);
        row->values[1].str.len = value_len;
        
        // Add to result list
        if (last_row) {
            last_row->next = row;
        } else {
            first_row = row;
        }
        last_row = row;
        count++;
        
        memtable_iterator_next(it);
    }
    
    memtable_iterator_destroy(it);
    
    result->rows = first_row;
    result->row_count = count;
    
    return result;
}

ExecResult* sql_execute(LSMEngine* engine, SQLStatement* stmt) {
    if (!engine || !stmt) {
        ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
        if (result) {
            result->status = -1;
            result->error_msg = str_dup("Invalid arguments");
        }
        return result;
    }
    
    switch (stmt->type) {
        case STMT_PUT:
            return exec_put(engine, &stmt->put);
        case STMT_GET:
            return exec_get(engine, &stmt->get);
        case STMT_DELETE:
            return exec_delete(engine, &stmt->delete_stmt);
        case STMT_SELECT:
            return exec_select(engine, &stmt->select);
        case STMT_COMPACT:
            return exec_compact(engine);
        case STMT_STATS:
            return exec_stats(engine);
        default: {
            ExecResult* result = (ExecResult*)calloc(1, sizeof(ExecResult));
            if (result) {
                result->status = -1;
                result->error_msg = str_dup("Unsupported statement type");
            }
            return result;
        }
    }
}

void sql_exec_result_free(ExecResult* result) {
    if (!result) return;
    
    free(result->error_msg);
    
    ResultRow* row = result->rows;
    while (row) {
        ResultRow* next = row->next;
        
        for (int i = 0; i < row->count; i++) {
            sql_value_free(&row->values[i]);
        }
        free(row->values);
        free(row);
        
        row = next;
    }
    
    free(result);
}
