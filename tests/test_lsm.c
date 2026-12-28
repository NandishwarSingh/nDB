/**
 * Ndb-C LSM Engine Tests
 */

#include "storage.h"
#include "util.h"
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// The tests are asserts, so keep them in optimized builds
#undef NDEBUG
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

// --- Regression tests ---

static void remove_test_dir(const char* dir) {
    char command[256];
#ifdef _WIN32
    snprintf(command, sizeof(command), "rmdir /S /Q %s 2>nul", dir);
#else
    snprintf(command, sizeof(command), "rm -rf %s", dir);
#endif
    if (system(command) != 0) { /* nothing to remove */ }
}

static bool has_value(LSMEngine* lsm, const char* key, const char* expected) {
    void* value = NULL;
    size_t len = 0;
    bool found = lsm_get(lsm, key, strlen(key), &value, &len) == 0;
    if (!expected) return !found;
    bool matches = found && len == strlen(expected) && memcmp(value, expected, len) == 0;
    free(value);
    return matches;
}

static void put(LSMEngine* lsm, const char* key, const char* value) {
    assert(lsm_put(lsm, key, strlen(key), value, strlen(value)) == 0);
}

// Writes used to fail for good once the memtable's arena was full
static void test_writes_past_memtable_limit(void) {
    TEST(writes_past_memtable_limit);
    const char* dir = "test_lsm_limit_data";
    remove_test_dir(dir);
    
    LSMEngine* lsm = lsm_create(dir, 16 * 1024, 4);
    assert(lsm != NULL);
    
    char key[32], value[256];
    memset(value, 'v', 200);
    for (int i = 0; i < 5000; i++) {
        snprintf(key, sizeof(key), "key%05d", i);
        snprintf(value + 200, sizeof(value) - 200, "%d", i);
        put(lsm, key, value);
    }
    for (int i = 0; i < 5000; i++) {
        snprintf(key, sizeof(key), "key%05d", i);
        snprintf(value + 200, sizeof(value) - 200, "%d", i);
        assert(has_value(lsm, key, value));
    }
    
    // Overwriting one key and only deleting have to flush too
    for (int i = 0; i < 5000; i++) put(lsm, "same", value);
    assert(lsm->active_memtable->arena->used < 64 * 1024);
    for (int i = 0; i < 5000; i++) {
        snprintf(key, sizeof(key), "key%05d", i);
        assert(lsm_delete(lsm, key, strlen(key)) == 0);
    }
    assert(lsm->active_memtable->arena->used < 64 * 1024);
    assert(has_value(lsm, "key00000", NULL));
    assert(has_value(lsm, "same", value));
    
    lsm_destroy(lsm);
    remove_test_dir(dir);
    PASS();
}

// Compaction used to bring deleted keys back
// Keys of different lengths, many of them the start of another one
static int make_mixed_key(char* key, int i) {
    static const char parts[][4] = { "a", "aa", "b", "\xff", "ab", "a\x01", "z" };
    int len = 0;
    for (int n = i + 1; n > 0; n /= 7) len += sprintf(key + len, "%s", parts[n % 7]);
    return len;
}

static void test_find_every_key_on_disk(void) {
    TEST(find_every_key_on_disk);
    const char* dir = "test_lsm_find_data";
    remove_test_dir(dir);
    
    // Only even keys are stored
    MemTable* expected = memtable_create(64 * 1024);
    LSMEngine* lsm = lsm_create(dir, 1024 * 1024, 4);
    assert(lsm != NULL && expected != NULL);
    char key[64];
    for (int i = 0; i < 4000; i += 2) {
        int len = make_mixed_key(key, i);
        assert(lsm_put(lsm, key, len, &i, sizeof(i)) == 0);
        assert(memtable_put(expected, key, len, &i, sizeof(i)) == 0);
    }
    assert(lsm_flush(lsm) == 0);
    assert(lsm_sstable_count(lsm) == 1);
    
    int found = 0, missing = 0;
    for (int i = 0; i < 4000; i++) {
        int len = make_mixed_key(key, i);
        void* value = NULL;
        size_t value_len = 0;
        bool deleted;
        int* want = (int*)memtable_get(expected, key, len, NULL, &deleted);
        int result = lsm_get(lsm, key, len, &value, &value_len);
        assert((result == 0) == (want != NULL));
        if (want) {
            assert(value_len == sizeof(int) && memcmp(value, want, sizeof(int)) == 0);
            found++;
        } else {
            missing++;
        }
        free(value);
    }
    assert(found >= 2000 && missing > 1000);
    
    memtable_destroy(expected);
    lsm_destroy(lsm);
    remove_test_dir(dir);
    PASS();
}

static void test_compaction_keeps_deletes(void) {
    TEST(compaction_keeps_deletes);
    const char* dir = "test_lsm_compact_data";
    remove_test_dir(dir);
    
    LSMEngine* lsm = lsm_create(dir, 1024 * 1024, 10);
    assert(lsm != NULL);
    
    put(lsm, "deleted", "old");
    put(lsm, "changed", "old");
    put(lsm, "untouched", "same");
    assert(lsm_flush(lsm) == 0);
    
    lsm_delete(lsm, "deleted", 7);
    put(lsm, "changed", "new");
    put(lsm, "empty", "");
    assert(lsm_flush(lsm) == 0);
    
    assert(lsm_sstable_count(lsm) == 2);
    assert(lsm_compact(lsm) == 0);
    assert(lsm_sstable_count(lsm) == 1);
    
    assert(has_value(lsm, "deleted", NULL));
    assert(has_value(lsm, "changed", "new"));
    assert(has_value(lsm, "untouched", "same"));
    assert(has_value(lsm, "empty", ""));
    
    lsm_destroy(lsm);
    remove_test_dir(dir);
    PASS();
}

// Flushed data used to be ignored after a restart, and then overwritten
static void test_restart_keeps_everything(void) {
    TEST(restart_keeps_everything);
    const char* dir = "test_lsm_restart_data";
    remove_test_dir(dir);
    
    char key[32], value[32];
    for (int session = 0; session < 6; session++) {
        LSMEngine* lsm = lsm_create(dir, 1024 * 1024, 4);
        assert(lsm != NULL);
        
        for (int old = 0; old < session; old++) {
            snprintf(key, sizeof(key), "session%d", old);
            assert(has_value(lsm, key, "here"));
        }
        if (session > 0) {
            snprintf(value, sizeof(value), "from %d", session - 1);
            assert(has_value(lsm, "latest", value));
        }
        
        snprintf(key, sizeof(key), "session%d", session);
        snprintf(value, sizeof(value), "from %d", session);
        put(lsm, key, "here");
        put(lsm, "latest", value);
        
        // Flush in some sessions and leave the data in the WAL in the others
        if (session % 2 == 0) assert(lsm_flush(lsm) == 0);
        lsm_destroy(lsm);
    }
    
    remove_test_dir(dir);
    PASS();
}

// Writers, readers and deleters together, with flushes and compactions going on
#define CONCURRENT_KEYS 3000

typedef struct {
    LSMEngine* lsm;
    int id;
    int errors;
} ConcurrentArgs;

static THREAD_FUNC concurrent_worker(void* arg) {
    ConcurrentArgs* args = (ConcurrentArgs*)arg;
    char key[32], value[64];
    for (int i = 0; i < CONCURRENT_KEYS; i++) {
        snprintf(key, sizeof(key), "t%d-%05d", args->id, i);
        snprintf(value, sizeof(value), "value-%d-%05d", args->id, i);
        if (lsm_put(args->lsm, key, strlen(key), value, strlen(value)) != 0) args->errors++;
        if (!has_value(args->lsm, key, value)) args->errors++;
        
        // Look back at an older key, which may be anywhere by now
        int old = i / 2;
        snprintf(key, sizeof(key), "t%d-%05d", args->id, old);
        snprintf(value, sizeof(value), "value-%d-%05d", args->id, old);
        if (!has_value(args->lsm, key, old % 10 == 0 && old * 3 < i ? NULL : value)) args->errors++;
        
        if (i % 3 == 0 && (i / 3) % 10 == 0) {
            snprintf(key, sizeof(key), "t%d-%05d", args->id, i / 3);
            if (lsm_delete(args->lsm, key, strlen(key)) != 0) args->errors++;
        }
    }
    return THREAD_RETURN;
}

static void test_concurrent_use(void) {
    TEST(concurrent_use);
    const char* dir = "test_lsm_concurrent_data";
    remove_test_dir(dir);
    
    LSMOptions opts = {
        .data_dir = dir,
        .memtable_size = 32 * 1024,
        .max_sstables = 3,
        .durability_mode = SYNC_NONE,
        .background_compaction = 1
    };
    LSMEngine* lsm = lsm_create_with_options(&opts);
    assert(lsm != NULL);
    
    Thread threads[4];
    ConcurrentArgs args[4];
    for (int t = 0; t < 4; t++) {
        args[t] = (ConcurrentArgs){ .lsm = lsm, .id = t, .errors = 0 };
        assert(thread_start(&threads[t], concurrent_worker, &args[t]) == 0);
    }
    for (int i = 0; i < 5; i++) {
        sleep_ms(20);
        assert(lsm_compact(lsm) == 0);
        MemTable* snapshot = lsm_snapshot(lsm);
        assert(snapshot != NULL);
        memtable_destroy(snapshot);
    }
    for (int t = 0; t < 4; t++) {
        thread_join(threads[t]);
        assert(args[t].errors == 0);
    }
    
    // Everything has to be there after a restart too
    lsm_destroy(lsm);
    lsm = lsm_create_with_options(&opts);
    assert(lsm != NULL);
    for (int t = 0; t < 4; t++) {
        for (int i = 0; i < CONCURRENT_KEYS; i++) {
            char key[32], value[64];
            snprintf(key, sizeof(key), "t%d-%05d", t, i);
            snprintf(value, sizeof(value), "value-%d-%05d", t, i);
            bool deleted = i % 10 == 0 && i * 3 < CONCURRENT_KEYS;
            assert(has_value(lsm, key, deleted ? NULL : value));
        }
    }
    
    lsm_destroy(lsm);
    remove_test_dir(dir);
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
    test_writes_past_memtable_limit();
    test_find_every_key_on_disk();
    test_compaction_keeps_deletes();
    test_restart_keeps_everything();
    test_concurrent_use();
    
    printf("\n=== All LSM tests passed! ===\n");
    
    logger_destroy(g_logger);
    return 0;
}
