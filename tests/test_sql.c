/**
 * Ndb-C SQL Parser Tests
 */

#include "sql.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// The tests are asserts, so keep them in optimized builds
#undef NDEBUG
#include <assert.h>

#define TEST(name) printf("Running test: %s... ", #name); fflush(stdout)
#define PASS() printf("PASSED\n")
#define FAIL(msg) do { printf("FAILED: %s\n", msg); exit(1); } while(0)

static void test_parse_put(void) {
    TEST(parse_put);
    
    ParseResult* result = sql_parse("PUT 'mykey' 'myvalue'");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_PUT);
    assert(strcmp(result->stmt->put.key, "mykey") == 0);
    assert(strcmp(result->stmt->put.value, "myvalue") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_get(void) {
    TEST(parse_get);
    
    ParseResult* result = sql_parse("GET 'testkey'");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_GET);
    assert(strcmp(result->stmt->get.key, "testkey") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_delete(void) {
    TEST(parse_delete);
    
    ParseResult* result = sql_parse("DELETE mykey");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_DELETE);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_select_star(void) {
    TEST(parse_select_star);
    
    ParseResult* result = sql_parse("SELECT * FROM users");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_SELECT);
    assert(result->stmt->select.columns == NULL);
    assert(result->stmt->select.column_count == 0);
    assert(strcmp(result->stmt->select.table, "users") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_select_columns(void) {
    TEST(parse_select_columns);
    
    ParseResult* result = sql_parse("SELECT id, name, email FROM users");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_SELECT);
    assert(result->stmt->select.column_count == 3);
    assert(strcmp(result->stmt->select.columns[0], "id") == 0);
    assert(strcmp(result->stmt->select.columns[1], "name") == 0);
    assert(strcmp(result->stmt->select.columns[2], "email") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_select_where(void) {
    TEST(parse_select_where);
    
    ParseResult* result = sql_parse("SELECT * FROM users WHERE key = 'test'");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_SELECT);
    assert(result->stmt->select.where != NULL);
    assert(strcmp(result->stmt->select.where->column, "key") == 0);
    assert(result->stmt->select.where->op == OP_EQ);
    assert(result->stmt->select.where->value.type == VAL_STRING);
    assert(strcmp(result->stmt->select.where->value.str.data, "test") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_select_limit(void) {
    TEST(parse_select_limit);
    
    ParseResult* result = sql_parse("SELECT * FROM data LIMIT 10");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->select.limit == 10);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_select_order(void) {
    TEST(parse_select_order);
    
    ParseResult* result = sql_parse("SELECT * FROM data ORDER BY key DESC");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(strcmp(result->stmt->select.order_by, "key") == 0);
    assert(result->stmt->select.order_desc == true);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_compact(void) {
    TEST(parse_compact);
    
    ParseResult* result = sql_parse("COMPACT");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_COMPACT);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_stats(void) {
    TEST(parse_stats);
    
    ParseResult* result = sql_parse("STATS");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt != NULL);
    assert(result->stmt->type == STMT_STATS);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_insert(void) {
    TEST(parse_insert);
    
    static const char* const statements[] = {
        "INSERT INTO kv (key, value) VALUES ('k1', 'v1')",
        "insert into kv (value, key) values ('v1', 'k1');",
        "INSERT INTO kv VALUES ('k1', 'v1')"
    };
    for (size_t i = 0; i < sizeof(statements) / sizeof(statements[0]); i++) {
        ParseResult* result = sql_parse(statements[i]);
        assert(result != NULL);
        assert(result->error_code == 0);
        assert(result->stmt->type == STMT_PUT);
        assert(strcmp(result->stmt->put.key, "k1") == 0);
        assert(strcmp(result->stmt->put.value, "v1") == 0);
        sql_parse_result_free(result);
    }
    PASS();
}

static void test_parse_delete_where(void) {
    TEST(parse_delete_where);
    
    ParseResult* result = sql_parse("DELETE FROM kv WHERE key = 'k1'");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(result->stmt->type == STMT_DELETE);
    assert(result->stmt->delete_stmt.where != NULL);
    assert(strcmp(result->stmt->delete_stmt.where->value.str.data, "k1") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_unquoted_key(void) {
    TEST(parse_unquoted_key);
    
    ParseResult* result = sql_parse("PUT mykey 42");
    assert(result != NULL);
    assert(result->error_code == 0);
    assert(strcmp(result->stmt->put.key, "mykey") == 0);
    assert(strcmp(result->stmt->put.value, "42") == 0);
    
    sql_parse_result_free(result);
    PASS();
}

static void test_parse_error(void) {
    TEST(parse_error);
    
    static const char* const statements[] = {
        "INVALID SYNTAX HERE",
        "",
        "PUT 'only a key'",
        "DELETE FROM kv",
        "DELETE FROM kv WHERE",
        "DELETE FROM kv WHERE key = 'a' OR key = 'b'",
        "SELECT * FROM kv WHERE key = 'a' AND key = 'b'",
        "SELECT * FROM kv WHERE key LIKE 'a%'",
        "INSERT INTO kv (key, value) VALUES ('a')",
        "INSERT INTO kv (id, name) VALUES ('a', 'b')",
        "GET 'a' 'b'",
        "GET 'a' #"
    };
    for (size_t i = 0; i < sizeof(statements) / sizeof(statements[0]); i++) {
        ParseResult* result = sql_parse(statements[i]);
        assert(result != NULL);
        assert(result->error_code != 0);
        assert(result->error_msg != NULL);
        assert(result->stmt == NULL);
        sql_parse_result_free(result);
    }
    PASS();
}

static void test_value_helpers(void) {
    TEST(value_helpers);
    
    SQLValue v1 = sql_value_null();
    assert(v1.type == VAL_NULL);
    
    SQLValue v2 = sql_value_int(42);
    assert(v2.type == VAL_INTEGER);
    assert(v2.i64 == 42);
    
    SQLValue v3 = sql_value_float(3.14);
    assert(v3.type == VAL_FLOAT);
    
    SQLValue v4 = sql_value_string("hello");
    assert(v4.type == VAL_STRING);
    assert(strcmp(v4.str.data, "hello") == 0);
    
    char* str = sql_value_to_string(&v2);
    assert(strcmp(str, "42") == 0);
    free(str);
    
    sql_value_free(&v4);
    
    PASS();
}

int main(void) {
    printf("=== SQL Parser Tests ===\n\n");
    
    test_parse_put();
    test_parse_get();
    test_parse_delete();
    test_parse_insert();
    test_parse_delete_where();
    test_parse_unquoted_key();
    test_parse_select_star();
    test_parse_select_columns();
    test_parse_select_where();
    test_parse_select_limit();
    test_parse_select_order();
    test_parse_compact();
    test_parse_stats();
    test_parse_error();
    test_value_helpers();
    
    printf("\n=== All SQL parser tests passed! ===\n");
    
    return 0;
}
