/**
 * Ndb-C LSM Engine Tests
 */

#include "storage.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#define TEST(name) printf("Running test: %s... ", #name); fflush(stdout)
#define PASS() printf("PASSED\n")
#define FAIL(msg) do { printf("FAILED: %s\n", msg); exit(1); } while(0)

static void test_memtable_basic(void) {
    TEST(memtable_basic);
    
    MemTable* mt = memtable_create(1024 * 1024);
    assert(mt != NULL);
    
    // Put
    int rc = memtable_put(mt, "key1", 4, "value1", 6);
    assert(rc == 0);
    
    // Get
    size_t len;
    bool is_tombstone;
    void* val = memtable_get(mt, "key1", 4, &len, &is_tombstone);
    assert(val != NULL);
    assert(len == 6);
    assert(!is_tombstone);
    assert(memcmp(val, "value1", 6) == 0);
    
    // Update
    rc = memtable_put(mt, "key1", 4, "updated", 7);
    assert(rc == 0);
    
    val = memtable_get(mt, "key1", 4, &len, &is_tombstone);
    assert(val != NULL);
    assert(len == 7);
    assert(memcmp(val, "updated", 7) == 0);
    
    // Delete
    rc = memtable_delete(mt, "key1", 4);
    assert(rc == 0);
    
    val = memtable_get(mt, "key1", 4, &len, &is_tombstone);
    assert(is_tombstone);
    
    // Non-existent key
    val = memtable_get(mt, "nonexistent", 11, &len, &is_tombstone);
    assert(val == NULL);
    
    memtable_destroy(mt);
    PASS();
}

static void test_memtable_iterator(void) {
    TEST(memtable_iterator);
    
    MemTable* mt = memtable_create(1024 * 1024);
    assert(mt != NULL);
    
    // Insert multiple keys
    memtable_put(mt, "apple", 5, "red", 3);
    memtable_put(mt, "banana", 6, "yellow", 6);
    memtable_put(mt, "cherry", 6, "red", 3);
    
    // Iterate
    MemTableIterator* it = memtable_iterator_create(mt);
    int count = 0;
    
    while (memtable_iterator_valid(it)) {
        size_t key_len;
        const char* key = memtable_iterator_key(it, &key_len);
        assert(key != NULL);
        count++;
        memtable_iterator_next(it);
    }
    
    assert(count == 3);
    
    memtable_iterator_destroy(it);
    memtable_destroy(mt);
    PASS();
}

static void test_bloom_filter(void) {
    TEST(bloom_filter);
    
    BloomFilter* bf = bloom_create(1000, 0.01);
    assert(bf != NULL);
    
    // Add keys
    bloom_add(bf, "key1", 4);
    bloom_add(bf, "key2", 4);
    bloom_add(bf, "key3", 4);
    
    // Check present keys
    assert(bloom_may_contain(bf, "key1", 4) == true);
    assert(bloom_may_contain(bf, "key2", 4) == true);
    assert(bloom_may_contain(bf, "key3", 4) == true);
    
    // Check absent keys (may have false positives, but should be rare)
    int false_positives = 0;
    for (int i = 0; i < 100; i++) {
        char key[32];
        snprintf(key, sizeof(key), "absent%d", i);
        if (bloom_may_contain(bf, key, strlen(key))) {
            false_positives++;
        }
    }
    // With 1% FP rate, expect ~1 out of 100
    assert(false_positives < 10);
    
    // Serialization
    size_t size = bloom_serialize_size(bf);
    void* buf = malloc(size);
    bloom_serialize(bf, buf);
    
    BloomFilter* bf2 = bloom_deserialize(buf, size);
    assert(bf2 != NULL);
    assert(bloom_may_contain(bf2, "key1", 4) == true);
    
    free(buf);
    bloom_destroy(bf);
    bloom_destroy(bf2);
    PASS();
}

static void test_lsm_basic(void) {
    TEST(lsm_basic);
    
    // Create a temporary directory
    const char* test_dir = "./test_lsm_data";
    ensure_directory(test_dir);
    
    LSMEngine* lsm = lsm_create(test_dir, 1024 * 1024, 10);
    assert(lsm != NULL);
    
    // Put
    int rc = lsm_put(lsm, "testkey", 7, "testvalue", 9);
    assert(rc == 0);
    
    // Get
    void* value = NULL;
    size_t len;
    rc = lsm_get(lsm, "testkey", 7, &value, &len);
    assert(rc == 0);
    assert(value != NULL);
    assert(len == 9);
    assert(memcmp(value, "testvalue", 9) == 0);
    free(value);
    
    // Delete
    rc = lsm_delete(lsm, "testkey", 7);
    assert(rc == 0);
    
    // Get deleted key
    rc = lsm_get(lsm, "testkey", 7, &value, &len);
    assert(rc != 0); // Not found
    
    lsm_destroy(lsm);
    
    // Cleanup
#ifdef _WIN32
    system("rmdir /S /Q test_lsm_data 2>nul");
#else
    system("rm -rf test_lsm_data");
#endif
    
    PASS();
}

static void test_lsm_flush(void) {
    TEST(lsm_flush);
    
    const char* test_dir = "./test_lsm_flush_data";
    ensure_directory(test_dir);
    
    // Use small memtable to trigger flush
    LSMEngine* lsm = lsm_create(test_dir, 1024, 10);
    assert(lsm != NULL);
    
    // Insert enough data to trigger flush
    for (int i = 0; i < 50; i++) {
        char key[32], value[64];
        snprintf(key, sizeof(key), "key%03d", i);
        snprintf(value, sizeof(value), "value%03d-with-some-extra-data-to-fill-up", i);
        lsm_put(lsm, key, strlen(key), value, strlen(value));
    }
    
    // Force flush
    lsm_flush(lsm);
    assert(lsm->sstable_count >= 1);
    
    // Verify data
    void* value = NULL;
    size_t len;
    int rc = lsm_get(lsm, "key025", 6, &value, &len);
    assert(rc == 0);
    assert(value != NULL);
    free(value);
    
    lsm_destroy(lsm);
    
#ifdef _WIN32
    system("rmdir /S /Q test_lsm_flush_data 2>nul");
#else
    system("rm -rf test_lsm_flush_data");
#endif
    
    PASS();
}

int main(void) {
    printf("=== LSM Engine Tests ===\n\n");
    
    crc32_init();
    g_logger = logger_create(LOG_WARN, stderr);
    
    test_memtable_basic();
    test_memtable_iterator();
    test_bloom_filter();
    test_lsm_basic();
    test_lsm_flush();
    
    printf("\n=== All LSM tests passed! ===\n");
    
    logger_destroy(g_logger);
    return 0;
}
