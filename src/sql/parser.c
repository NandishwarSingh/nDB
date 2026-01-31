/**
 * Ndb-C SQL Parser Implementation
 * Simple recursive descent parser for basic SQL and key-value commands
 */

#include "sql.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

// Token types (prefixed to avoid collision with Windows TokenType in winnt.h)
typedef enum {
    SQLTOK_EOF,
    SQLTOK_IDENT,
    SQLTOK_STRING,
    SQLTOK_NUMBER,
    SQLTOK_COMMA,
    SQLTOK_LPAREN,
    SQLTOK_RPAREN,
    SQLTOK_STAR,
    SQLTOK_EQ,
    SQLTOK_NE,
    SQLTOK_LT,
    SQLTOK_LE,
    SQLTOK_GT,
    SQLTOK_GE,
    SQLTOK_SEMICOLON,
    // Keywords
    SQLTOK_SELECT,
    SQLTOK_INSERT,
    SQLTOK_DELETE,
    SQLTOK_FROM,
    SQLTOK_INTO,
    SQLTOK_VALUES,
    SQLTOK_WHERE,
    SQLTOK_AND,
    SQLTOK_OR,
    SQLTOK_ORDER,
    SQLTOK_BY,
    SQLTOK_ASC,
    SQLTOK_DESC,
    SQLTOK_LIMIT,
    SQLTOK_OFFSET,
    SQLTOK_PUT,
    SQLTOK_GET,
    SQLTOK_COMPACT,
    SQLTOK_STATS,
    SQLTOK_NULL
} SqlTokType;

typedef struct {
    SqlTokType type;
    char* value;
    size_t len;
    int pos;
} Token;

typedef struct {
    const char* sql;
    size_t len;
    size_t pos;
    Token current;
    int error_code;
    char* error_msg;
} Parser;

// Keyword lookup table
static struct { const char* kw; SqlTokType type; } keywords[] = {
    {"SELECT", SQLTOK_SELECT},
    {"INSERT", SQLTOK_INSERT},
    {"DELETE", SQLTOK_DELETE},
    {"FROM", SQLTOK_FROM},
    {"INTO", SQLTOK_INTO},
    {"VALUES", SQLTOK_VALUES},
    {"WHERE", SQLTOK_WHERE},
    {"AND", SQLTOK_AND},
    {"OR", SQLTOK_OR},
    {"ORDER", SQLTOK_ORDER},
    {"BY", SQLTOK_BY},
    {"ASC", SQLTOK_ASC},
    {"DESC", SQLTOK_DESC},
    {"LIMIT", SQLTOK_LIMIT},
    {"OFFSET", SQLTOK_OFFSET},
    {"PUT", SQLTOK_PUT},
    {"GET", SQLTOK_GET},
    {"COMPACT", SQLTOK_COMPACT},
    {"STATS", SQLTOK_STATS},
    {"NULL", SQLTOK_NULL},
    {NULL, SQLTOK_EOF}
};

static SqlTokType lookup_keyword(const char* ident, size_t len) {
    for (int i = 0; keywords[i].kw != NULL; i++) {
        if (strlen(keywords[i].kw) == len && 
            str_ncasecmp(ident, keywords[i].kw, len) == 0) {
            return keywords[i].type;
        }
    }
    return SQLTOK_IDENT;
}

static void skip_whitespace(Parser* p) {
    while (p->pos < p->len && isspace((unsigned char)p->sql[p->pos])) {
        p->pos++;
    }
}

static void next_token(Parser* p) {
    skip_whitespace(p);
    
    if (p->current.value) {
        free(p->current.value);
        p->current.value = NULL;
    }
    
    if (p->pos >= p->len) {
        p->current.type = SQLTOK_EOF;
        p->current.pos = (int)p->pos;
        return;
    }
    
    char c = p->sql[p->pos];
    p->current.pos = (int)p->pos;
    
    switch (c) {
        case ',': p->current.type = SQLTOK_COMMA; p->pos++; return;
        case '(': p->current.type = SQLTOK_LPAREN; p->pos++; return;
        case ')': p->current.type = SQLTOK_RPAREN; p->pos++; return;
        case '*': p->current.type = SQLTOK_STAR; p->pos++; return;
        case ';': p->current.type = SQLTOK_SEMICOLON; p->pos++; return;
        case '=': p->current.type = SQLTOK_EQ; p->pos++; return;
        case '<':
            if (p->pos + 1 < p->len && p->sql[p->pos + 1] == '=') {
                p->current.type = SQLTOK_LE; p->pos += 2;
            } else if (p->pos + 1 < p->len && p->sql[p->pos + 1] == '>') {
                p->current.type = SQLTOK_NE; p->pos += 2;
            } else {
                p->current.type = SQLTOK_LT; p->pos++;
            }
            return;
        case '>':
            if (p->pos + 1 < p->len && p->sql[p->pos + 1] == '=') {
                p->current.type = SQLTOK_GE; p->pos += 2;
            } else {
                p->current.type = SQLTOK_GT; p->pos++;
            }
            return;
        case '!':
            if (p->pos + 1 < p->len && p->sql[p->pos + 1] == '=') {
                p->current.type = SQLTOK_NE; p->pos += 2;
            } else {
                p->error_code = 1;
                p->error_msg = str_dup("Unexpected character '!'");
            }
            return;
    }
    
    if (c == '\'' || c == '"') {
        char quote = c;
        p->pos++;
        size_t start = p->pos;
        
        while (p->pos < p->len && p->sql[p->pos] != quote) {
            if (p->sql[p->pos] == '\\' && p->pos + 1 < p->len) {
                p->pos++;
            }
            p->pos++;
        }
        
        p->current.type = SQLTOK_STRING;
        p->current.len = p->pos - start;
        p->current.value = str_ndup(p->sql + start, p->current.len);
        
        if (p->pos < p->len) p->pos++;
        return;
    }
    
    if (isdigit((unsigned char)c) || (c == '-' && p->pos + 1 < p->len && 
                                       isdigit((unsigned char)p->sql[p->pos + 1]))) {
        size_t start = p->pos;
        if (c == '-') p->pos++;
        
        while (p->pos < p->len && (isdigit((unsigned char)p->sql[p->pos]) || 
                                    p->sql[p->pos] == '.')) {
            p->pos++;
        }
        
        p->current.type = SQLTOK_NUMBER;
        p->current.len = p->pos - start;
        p->current.value = str_ndup(p->sql + start, p->current.len);
        return;
    }
    
    if (isalpha((unsigned char)c) || c == '_') {
        size_t start = p->pos;
        
        while (p->pos < p->len && (isalnum((unsigned char)p->sql[p->pos]) || 
                                    p->sql[p->pos] == '_')) {
            p->pos++;
        }
        
        p->current.len = p->pos - start;
        p->current.type = lookup_keyword(p->sql + start, p->current.len);
        p->current.value = str_ndup(p->sql + start, p->current.len);
        return;
    }
    
    p->error_code = 1;
    p->error_msg = (char*)malloc(64);
    snprintf(p->error_msg, 64, "Unexpected character '%c' at position %zu", c, p->pos);
    p->pos++;
}

static bool expect(Parser* p, SqlTokType type) {
    if (p->current.type != type) {
        p->error_code = 1;
        p->error_msg = (char*)malloc(128);
        snprintf(p->error_msg, 128, "Expected token type %d but got %d at position %d",
                 type, p->current.type, p->current.pos);
        return false;
    }
    return true;
}

static SQLStatement* parse_put(Parser* p) {
    SQLStatement* stmt = (SQLStatement*)calloc(1, sizeof(SQLStatement));
    stmt->type = STMT_PUT;
    
    next_token(p);
    if (!expect(p, SQLTOK_STRING) && !expect(p, SQLTOK_IDENT)) {
        free(stmt);
        return NULL;
    }
    stmt->put.key = p->current.value ? str_dup(p->current.value) : NULL;
    
    next_token(p);
    if (p->current.type != SQLTOK_STRING && p->current.type != SQLTOK_IDENT && 
        p->current.type != SQLTOK_NUMBER) {
        p->error_code = 1;
        p->error_msg = str_dup("Expected value after key");
        free(stmt->put.key);
        free(stmt);
        return NULL;
    }
    stmt->put.value = p->current.value ? str_dup(p->current.value) : NULL;
    
    return stmt;
}

static SQLStatement* parse_get(Parser* p) {
    SQLStatement* stmt = (SQLStatement*)calloc(1, sizeof(SQLStatement));
    stmt->type = STMT_GET;
    
    next_token(p);
    if (p->current.type != SQLTOK_STRING && p->current.type != SQLTOK_IDENT) {
        p->error_code = 1;
        p->error_msg = str_dup("Expected key after GET");
        free(stmt);
        return NULL;
    }
    stmt->get.key = p->current.value ? str_dup(p->current.value) : NULL;
    
    return stmt;
}

static SQLStatement* parse_delete(Parser* p) {
    SQLStatement* stmt = (SQLStatement*)calloc(1, sizeof(SQLStatement));
    stmt->type = STMT_DELETE;
    
    next_token(p);
    
    if (p->current.type == SQLTOK_STRING || p->current.type == SQLTOK_IDENT) {
        stmt->type = STMT_DELETE;
        stmt->delete_stmt.table = p->current.value ? str_dup(p->current.value) : NULL;
        stmt->delete_stmt.where = NULL;
        return stmt;
    }
    
    if (p->current.type == SQLTOK_FROM) {
        next_token(p);
        if (!expect(p, SQLTOK_IDENT)) {
            free(stmt);
            return NULL;
        }
        stmt->delete_stmt.table = p->current.value ? str_dup(p->current.value) : NULL;
        
        next_token(p);
        if (p->current.type == SQLTOK_WHERE) {
            // TODO: Parse WHERE clause
        }
        
        return stmt;
    }
    
    p->error_code = 1;
    p->error_msg = str_dup("Expected key or FROM after DELETE");
    free(stmt);
    return NULL;
}

static SQLStatement* parse_select(Parser* p) {
    SQLStatement* stmt = (SQLStatement*)calloc(1, sizeof(SQLStatement));
    stmt->type = STMT_SELECT;
    
    next_token(p);
    
    if (p->current.type == SQLTOK_STAR) {
        stmt->select.columns = NULL;
        stmt->select.column_count = 0;
        next_token(p);
    } else {
        int capacity = 8;
        stmt->select.columns = (char**)malloc(capacity * sizeof(char*));
        stmt->select.column_count = 0;
        
        while (p->current.type == SQLTOK_IDENT) {
            if (stmt->select.column_count >= capacity) {
                capacity *= 2;
                stmt->select.columns = (char**)realloc(stmt->select.columns, 
                                                       capacity * sizeof(char*));
            }
            stmt->select.columns[stmt->select.column_count++] = 
                p->current.value ? str_dup(p->current.value) : NULL;
            
            next_token(p);
            if (p->current.type == SQLTOK_COMMA) {
                next_token(p);
            } else {
                break;
            }
        }
    }
    
    if (!expect(p, SQLTOK_FROM)) {
        sql_stmt_free(stmt);
        return NULL;
    }
    
    next_token(p);
    if (!expect(p, SQLTOK_IDENT)) {
        sql_stmt_free(stmt);
        return NULL;
    }
    stmt->select.table = p->current.value ? str_dup(p->current.value) : NULL;
    
    next_token(p);
    
    if (p->current.type == SQLTOK_WHERE) {
        next_token(p);
        if (p->current.type == SQLTOK_IDENT) {
            WhereClause* where = (WhereClause*)calloc(1, sizeof(WhereClause));
            where->column = p->current.value ? str_dup(p->current.value) : NULL;
            
            next_token(p);
            switch (p->current.type) {
                case SQLTOK_EQ: where->op = OP_EQ; break;
                case SQLTOK_NE: where->op = OP_NE; break;
                case SQLTOK_LT: where->op = OP_LT; break;
                case SQLTOK_LE: where->op = OP_LE; break;
                case SQLTOK_GT: where->op = OP_GT; break;
                case SQLTOK_GE: where->op = OP_GE; break;
                default:
                    free(where->column);
                    free(where);
                    p->error_code = 1;
                    p->error_msg = str_dup("Expected comparison operator");
                    sql_stmt_free(stmt);
                    return NULL;
            }
            
            next_token(p);
            if (p->current.type == SQLTOK_STRING) {
                where->value.type = VAL_STRING;
                where->value.str.data = p->current.value ? str_dup(p->current.value) : NULL;
                where->value.str.len = p->current.len;
            } else if (p->current.type == SQLTOK_NUMBER) {
                where->value.type = VAL_INTEGER;
                where->value.i64 = p->current.value ? atoll(p->current.value) : 0;
            } else if (p->current.type == SQLTOK_NULL) {
                where->value.type = VAL_NULL;
            } else {
                free(where->column);
                free(where);
                p->error_code = 1;
                p->error_msg = str_dup("Expected value in WHERE clause");
                sql_stmt_free(stmt);
                return NULL;
            }
            
            stmt->select.where = where;
            next_token(p);
        }
    }
    
    if (p->current.type == SQLTOK_ORDER) {
        next_token(p);
        if (!expect(p, SQLTOK_BY)) {
            sql_stmt_free(stmt);
            return NULL;
        }
        
        next_token(p);
        if (!expect(p, SQLTOK_IDENT)) {
            sql_stmt_free(stmt);
            return NULL;
        }
        stmt->select.order_by = p->current.value ? str_dup(p->current.value) : NULL;
        
        next_token(p);
        if (p->current.type == SQLTOK_DESC) {
            stmt->select.order_desc = true;
            next_token(p);
        } else if (p->current.type == SQLTOK_ASC) {
            stmt->select.order_desc = false;
            next_token(p);
        }
    }
    
    if (p->current.type == SQLTOK_LIMIT) {
        next_token(p);
        if (!expect(p, SQLTOK_NUMBER)) {
            sql_stmt_free(stmt);
            return NULL;
        }
        stmt->select.limit = p->current.value ? atoi(p->current.value) : 0;
        next_token(p);
    }
    
    if (p->current.type == SQLTOK_OFFSET) {
        next_token(p);
        if (!expect(p, SQLTOK_NUMBER)) {
            sql_stmt_free(stmt);
            return NULL;
        }
        stmt->select.offset = p->current.value ? atoi(p->current.value) : 0;
        next_token(p);
    }
    
    return stmt;
}

ParseResult* sql_parse(const char* sql) {
    ParseResult* result = (ParseResult*)calloc(1, sizeof(ParseResult));
    if (!result || !sql) {
        if (result) {
            result->error_code = 1;
            result->error_msg = str_dup("Invalid input");
        }
        return result;
    }
    
    Parser p = {0};
    p.sql = sql;
    p.len = strlen(sql);
    p.pos = 0;
    
    next_token(&p);
    
    SQLStatement* stmt = NULL;
    
    switch (p.current.type) {
        case SQLTOK_PUT:
            stmt = parse_put(&p);
            break;
        case SQLTOK_GET:
            stmt = parse_get(&p);
            break;
        case SQLTOK_DELETE:
            stmt = parse_delete(&p);
            break;
        case SQLTOK_SELECT:
            stmt = parse_select(&p);
            break;
        case SQLTOK_COMPACT:
            stmt = (SQLStatement*)calloc(1, sizeof(SQLStatement));
            stmt->type = STMT_COMPACT;
            break;
        case SQLTOK_STATS:
            stmt = (SQLStatement*)calloc(1, sizeof(SQLStatement));
            stmt->type = STMT_STATS;
            break;
        default:
            p.error_code = 1;
            p.error_msg = str_dup("Unknown command");
    }
    
    result->stmt = stmt;
    result->error_code = p.error_code;
    result->error_msg = p.error_msg;
    result->error_pos = p.current.pos;
    
    if (p.current.value) free(p.current.value);
    
    return result;
}

void sql_parse_result_free(ParseResult* result) {
    if (!result) return;
    
    if (result->stmt) {
        sql_stmt_free(result->stmt);
    }
    free(result->error_msg);
    free(result);
}

void sql_stmt_free(SQLStatement* stmt) {
    if (!stmt) return;
    
    switch (stmt->type) {
        case STMT_SELECT:
            free(stmt->select.table);
            if (stmt->select.columns) {
                for (int i = 0; i < stmt->select.column_count; i++) {
                    free(stmt->select.columns[i]);
                }
                free(stmt->select.columns);
            }
            if (stmt->select.where) {
                free(stmt->select.where->column);
                if (stmt->select.where->value.type == VAL_STRING) {
                    free(stmt->select.where->value.str.data);
                }
                free(stmt->select.where);
            }
            free(stmt->select.order_by);
            break;
        case STMT_INSERT:
            free(stmt->insert.table);
            if (stmt->insert.columns) {
                for (int i = 0; i < stmt->insert.column_count; i++) {
                    free(stmt->insert.columns[i]);
                }
                free(stmt->insert.columns);
            }
            if (stmt->insert.values) {
                for (int i = 0; i < stmt->insert.value_count; i++) {
                    sql_value_free(&stmt->insert.values[i]);
                }
                free(stmt->insert.values);
            }
            break;
        case STMT_DELETE:
            free(stmt->delete_stmt.table);
            if (stmt->delete_stmt.where) {
                free(stmt->delete_stmt.where->column);
                if (stmt->delete_stmt.where->value.type == VAL_STRING) {
                    free(stmt->delete_stmt.where->value.str.data);
                }
                free(stmt->delete_stmt.where);
            }
            break;
        case STMT_PUT:
            free(stmt->put.key);
            free(stmt->put.value);
            break;
        case STMT_GET:
            free(stmt->get.key);
            break;
        default:
            break;
    }
    
    free(stmt);
}

SQLValue sql_value_null(void) {
    SQLValue v = {0};
    v.type = VAL_NULL;
    return v;
}

SQLValue sql_value_int(int64_t val) {
    SQLValue v = {0};
    v.type = VAL_INTEGER;
    v.i64 = val;
    return v;
}

SQLValue sql_value_float(double val) {
    SQLValue v = {0};
    v.type = VAL_FLOAT;
    v.f64 = val;
    return v;
}

SQLValue sql_value_string(const char* str) {
    SQLValue v = {0};
    v.type = VAL_STRING;
    v.str.data = str_dup(str);
    v.str.len = str ? strlen(str) : 0;
    return v;
}

void sql_value_free(SQLValue* val) {
    if (!val) return;
    if (val->type == VAL_STRING && val->str.data) {
        free(val->str.data);
        val->str.data = NULL;
    }
}

char* sql_value_to_string(SQLValue* val) {
    if (!val) return str_dup("NULL");
    
    char buf[64];
    switch (val->type) {
        case VAL_NULL:
            return str_dup("NULL");
        case VAL_INTEGER:
            snprintf(buf, sizeof(buf), "%lld", (long long)val->i64);
            return str_dup(buf);
        case VAL_FLOAT:
            snprintf(buf, sizeof(buf), "%g", val->f64);
            return str_dup(buf);
        case VAL_STRING:
            return val->str.data ? str_dup(val->str.data) : str_dup("");
        default:
            return str_dup("?");
    }
}
