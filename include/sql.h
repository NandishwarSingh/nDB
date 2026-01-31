/**
 * Ndb-C SQL Engine Header
 * Parser, AST, and Executor definitions
 */

#ifndef SQL_H
#define SQL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Forward declare LSMEngine from storage.h
typedef struct LSMEngine LSMEngine;

// Statement types
typedef enum {
    STMT_SELECT,
    STMT_INSERT,
    STMT_DELETE,
    STMT_CREATE_TABLE,
    STMT_DROP_TABLE,
    STMT_PUT,      // Key-Value PUT
    STMT_GET,      // Key-Value GET
    STMT_COMPACT,  // Maintenance command
    STMT_STATS     // Get statistics
} StmtType;

// Comparison operators for WHERE clauses
typedef enum {
    OP_EQ,    // =
    OP_NE,    // !=, <>
    OP_LT,    // <
    OP_LE,    // <=
    OP_GT,    // >
    OP_GE,    // >=
    OP_LIKE   // LIKE
} CompareOp;

// Expression types
typedef enum {
    EXPR_LITERAL,
    EXPR_COLUMN,
    EXPR_BINARY,
    EXPR_FUNCTION
} ExprType;

// Value types
typedef enum {
    VAL_NULL,
    VAL_INTEGER,
    VAL_FLOAT,
    VAL_STRING,
    VAL_BLOB
} ValueType;

// Value union
typedef struct {
    ValueType type;
    union {
        int64_t i64;
        double f64;
        struct {
            char* data;
            size_t len;
        } str;
    };
} SQLValue;

// Forward declarations
struct SQLExpr;
struct WhereClause;

// Expression node
typedef struct SQLExpr {
    ExprType type;
    union {
        SQLValue literal;
        char* column_name;
        struct {
            CompareOp op;
            struct SQLExpr* left;
            struct SQLExpr* right;
        } binary;
    };
} SQLExpr;

// WHERE clause
typedef struct WhereClause {
    char* column;
    CompareOp op;
    SQLValue value;
    struct WhereClause* next; // AND chains
} WhereClause;

// Column definition (for CREATE TABLE)
typedef struct {
    char* name;
    ValueType type;
    bool not_null;
    bool primary_key;
} ColumnDef;

// SELECT statement
typedef struct {
    char* table;
    char** columns;    // NULL means SELECT *
    int column_count;  // 0 means all columns
    WhereClause* where;
    char* order_by;
    bool order_desc;
    int limit;
    int offset;
} SelectStmt;

// INSERT statement
typedef struct {
    char* table;
    char** columns;
    int column_count;
    SQLValue* values;
    int value_count;
} InsertStmt;

// DELETE statement
typedef struct {
    char* table;
    WhereClause* where;
} DeleteStmt;

// PUT statement (key-value)
typedef struct {
    char* key;
    char* value;
} PutStmt;

// GET statement (key-value)
typedef struct {
    char* key;
} GetStmt;

// SQL Statement (unified AST node)
typedef struct {
    StmtType type;
    union {
        SelectStmt select;
        InsertStmt insert;
        DeleteStmt delete_stmt;
        PutStmt put;
        GetStmt get;
    };
} SQLStatement;

// Parser result
typedef struct {
    SQLStatement* stmt;
    int error_code;
    char* error_msg;
    int error_pos;
} ParseResult;

// Result row
typedef struct ResultRow {
    SQLValue* values;
    int count;
    struct ResultRow* next;
} ResultRow;

// Execution result
typedef struct {
    int status;          // 0 = success
    char* error_msg;
    ResultRow* rows;
    int row_count;
    int affected_rows;
} ExecResult;

// Parser API
ParseResult* sql_parse(const char* sql);
void sql_parse_result_free(ParseResult* result);

// Statement helpers
void sql_stmt_free(SQLStatement* stmt);
char* sql_stmt_to_string(SQLStatement* stmt);

// Executor API
ExecResult* sql_execute(LSMEngine* engine, SQLStatement* stmt);
void sql_exec_result_free(ExecResult* result);

// Value helpers
SQLValue sql_value_null(void);
SQLValue sql_value_int(int64_t val);
SQLValue sql_value_float(double val);
SQLValue sql_value_string(const char* str);
void sql_value_free(SQLValue* val);
char* sql_value_to_string(SQLValue* val);

#endif // SQL_H
