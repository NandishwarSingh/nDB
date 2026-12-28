/**
 * Ndb-C WAL Tests
 */

#include "storage.h"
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

static void test_wal_create(void) {
    TEST(wal_create);
    
    const char* path = "./test_wal.ndb";
    
    WALContext* wal = wal_create(path);
    assert(wal != NULL);
    assert(wal->current_lsn == 0);
    
    wal_close(wal);
    
    // Cleanup
    remove(path);
    PASS();
}

static void test_wal_append(void) {
    TEST(wal_append);
    
    const char* path = "./test_wal_append.ndb";
    
    WALContext* wal = wal_create(path);
    assert(wal != NULL);
    
    // Append entries
    int rc = wal_append(wal, WAL_TYPE_PUT, "key1", 4, "value1", 6);
    assert(rc == 0);
    assert(wal->current_lsn == 1);
    
    rc = wal_append(wal, WAL_TYPE_PUT, "key2", 4, "value2", 6);
    assert(rc == 0);
    assert(wal->current_lsn == 2);
    
    rc = wal_append(wal, WAL_TYPE_DELETE, "key1", 4, NULL, 0);
    assert(rc == 0);
    assert(wal->current_lsn == 3);
    
    wal_sync(wal);
    wal_close(wal);
    
    // Verify file exists and has content
    assert(file_exists(path));
    assert(file_size(path) > 0);
    
    remove(path);
    PASS();
}

static void test_wal_recovery(void) {
    TEST(wal_recovery);
    
    const char* path = "./test_wal_recovery.ndb";
    
    // Write some entries
    WALContext* wal = wal_create(path);
    assert(wal != NULL);
    
    wal_append(wal, WAL_TYPE_PUT, "apple", 5, "red", 3);
    wal_append(wal, WAL_TYPE_PUT, "banana", 6, "yellow", 6);
    wal_append(wal, WAL_TYPE_PUT, "cherry", 6, "red", 3);
    wal_append(wal, WAL_TYPE_DELETE, "banana", 6, NULL, 0);
    
    wal_sync(wal);
    wal_close(wal);
    
    // Reopen and recover
    wal = wal_open(path);
    assert(wal != NULL);
    
    MemTable* mt = memtable_create(1024 * 1024);
    assert(mt != NULL);
    
    int recovered = wal_recover(wal, mt);
    assert(recovered == 4);
    
    // Verify memtable state
    size_t len;
    bool is_tombstone;
    
    void* val = memtable_get(mt, "apple", 5, &len, &is_tombstone);
    assert(val != NULL);
    assert(!is_tombstone);
    assert(memcmp(val, "red", 3) == 0);
    
    val = memtable_get(mt, "banana", 6, &len, &is_tombstone);
    assert(is_tombstone); // Was deleted
    
    val = memtable_get(mt, "cherry", 6, &len, &is_tombstone);
    assert(val != NULL);
    assert(!is_tombstone);
    
    memtable_destroy(mt);
    wal_close(wal);
    
    remove(path);
    PASS();
}

static void test_wal_truncate(void) {
    TEST(wal_truncate);
    
    const char* path = "./test_wal_truncate.ndb";
    
    WALContext* wal = wal_create(path);
    assert(wal != NULL);
    
    // Write some data
    wal_append(wal, WAL_TYPE_PUT, "key1", 4, "value1", 6);
    wal_append(wal, WAL_TYPE_PUT, "key2", 4, "value2", 6);
    wal_sync(wal);
    
    int64_t size_before = file_size(path);
    assert(size_before > 0);
    
    // Truncate
    wal_truncate(wal);
    wal_sync(wal);
    
    int64_t size_after = file_size(path);
    assert(size_after == 0);
    
    wal_close(wal);
    remove(path);
    PASS();
}

int main(void) {
    printf("=== WAL Tests ===\n\n");
    
    crc32_init();
    g_logger = logger_create(LOG_WARN, stderr);
    
    test_wal_create();
    test_wal_append();
    test_wal_recovery();
    test_wal_truncate();
    
    printf("\n=== All WAL tests passed! ===\n");
    
    logger_destroy(g_logger);
    return 0;
}
