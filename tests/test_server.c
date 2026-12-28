/**
 * Ndb-C Server Tests
 * Runs the server in this process and talks to it over a real socket
 */

#include "server.h"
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

#define TEST_PORT 35571
#define TEST_DIR "test_server_data"

static LSMEngine* g_lsm;
static ServerContext* g_server;
static Thread g_server_thread;

static void remove_test_dir(void) {
#ifdef _WIN32
    if (system("rmdir /S /Q " TEST_DIR " 2>nul") != 0) { /* nothing to remove */ }
#else
    if (system("rm -rf " TEST_DIR) != 0) { /* nothing to remove */ }
#endif
}

static THREAD_FUNC run_server(void* arg) {
    server_start((ServerContext*)arg);
    return THREAD_RETURN;
}

static ClientConnection* connect_client(void) {
    for (int i = 0; i < 200; i++) {
        ClientConnection* client = client_connect("127.0.0.1", TEST_PORT);
        if (client) return client;
        sleep_ms(10);
    }
    assert(!"could not connect to the server");
    return NULL;
}

static void start_server(void) {
    g_lsm = lsm_create(TEST_DIR, 64 * 1024, 4);
    assert(g_lsm != NULL);
    ServerOptions opts = {
        .port = TEST_PORT,
        .worker_threads = 1,
        .max_clients = 2,
        .bind_address = "127.0.0.1"
    };
    g_server = server_create(&opts, g_lsm);
    assert(g_server != NULL);
    assert(thread_start(&g_server_thread, run_server, g_server) == 0);
    client_disconnect(connect_client());
}

static void stop_server(void) {
    server_stop(g_server);
    thread_join(g_server_thread);
    server_destroy(g_server);
    lsm_flush(g_lsm);
    lsm_destroy(g_lsm);
}

// Send one request and compare the reply with what is expected
static bool request(ClientConnection* client, MessageType type, const void* data, size_t len,
                    MessageType expected_type, const char* expected) {
    if (client_send(client, type, (const char*)data, len) != 0) return false;
    
    MessageType reply_type;
    char* reply = NULL;
    size_t reply_len = 0;
    if (client_receive(client, &reply_type, &reply, &reply_len) != 0) return false;
    
    bool matches = reply_type == expected_type &&
                   (!expected || (reply_len == strlen(expected) && memcmp(reply, expected, reply_len) == 0));
    free(reply);
    return matches;
}

static bool request_text(ClientConnection* client, MessageType type, const char* text, const char* expected) {
    return request(client, type, text, strlen(text), MSG_OK, expected);
}

static void test_put_get_delete(void) {
    TEST(put_get_delete);
    ClientConnection* client = connect_client();
    
    assert(request_text(client, MSG_PUT, "{\"key\":\"a\",\"value\":\"1\"}", "{\"status\":\"ok\"}"));
    assert(request_text(client, MSG_GET, "{\"key\":\"a\"}", "{\"status\":\"ok\",\"value\":\"1\"}"));
    assert(request_text(client, MSG_DELETE, "{\"key\":\"a\"}", "{\"status\":\"ok\"}"));
    assert(request_text(client, MSG_GET, "{\"key\":\"a\"}", "{\"status\":\"not_found\"}"));
    
    // SELECT has to see flushed keys as well as new ones
    assert(request_text(client, MSG_PUT, "{\"key\":\"b\",\"value\":\"2\"}", NULL));
    assert(lsm_flush(g_lsm) == 0);
    assert(request_text(client, MSG_PUT, "{\"key\":\"c\",\"value\":\"3\"}", NULL));
    assert(request_text(client, MSG_QUERY, "SELECT * FROM keys", "{\"status\":\"ok\",\"rows\":[[\"b\",\"2\"],[\"c\",\"3\"]],\"affected\":0}"));
    
    client_disconnect(client);
    PASS();
}

// Values are JSON strings, so quotes and line breaks have to survive the trip.
// They used to be cut off at the first quote.
static void test_json_values(void) {
    TEST(json_values);
    static const char* const cases[][2] = {
        // The document from the user guide
        { "{\"key\":\"j\",\"value\":\"{\\\"name\\\":\\\"Alice\\\"}\"}", "{\\\"name\\\":\\\"Alice\\\"}" },
        // Spaces, and the fields in another order
        { "{ \"value\" : \"a b\" ,\n \"key\" : \"j\" }", "a b" },
        // Fields inside the value and before the key
        { "{\"value\":\"\\\"key\\\":\\\"x\\\"\",\"n\":[1,{\"key\":\"no\"}],\"key\":\"j\"}", "\\\"key\\\":\\\"x\\\"" },
        { "{\"key\":\"j\",\"value\":\"a\\\\b\\nc\\td\\u0001\"}", "a\\\\b\\nc\\td\\u0001" },
        { "{\"key\":\"j\",\"value\":\"\\u00e9 \\u0928 \\ud83d\\ude00\"}", "\xc3\xa9 \xe0\xa4\xa8 \xf0\x9f\x98\x80" },
        { "{\"key\":\"j\",\"value\":\"\"}", "" }
    };
    static const char* const broken[] = {
        "", "{", "[]", "{\"key\":\"j\"}", "{\"key\":\"j\",\"value\":5}", "{\"key\":\"j\",\"value\":\"open",
        "{\"key\":\"j\",\"value\":\"\\q\"}", "{\"key\":\"j\",\"value\":\"\\ud83d\"}", "{\"key\":\"j\",\"value\":\"\\u12\"}",
        "{\"a\":]}", "{\"a\":[1,\"key\":\"j\""
    };
    
    ClientConnection* client = connect_client();
    char expected[256];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert(request_text(client, MSG_PUT, cases[i][0], "{\"status\":\"ok\"}"));
        snprintf(expected, sizeof(expected), "{\"status\":\"ok\",\"value\":\"%s\"}", cases[i][1]);
        assert(request_text(client, MSG_GET, "{\"key\": \"j\"}", expected));
    }
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        assert(request(client, MSG_PUT, broken[i], strlen(broken[i]), MSG_ERROR, NULL));
    }
    assert(request(client, MSG_GET, "{}", 2, MSG_ERROR, NULL));
    assert(request(client, MSG_DELETE, "{}", 2, MSG_ERROR, NULL));
    assert(request_text(client, MSG_DELETE, "{\"key\":\"j\"}", "{\"status\":\"ok\"}"));
    client_disconnect(client);
    PASS();
}

static void test_sql_queries(void) {
    TEST(sql_queries);
    ClientConnection* client = connect_client();
    const char* one_changed = "{\"status\":\"ok\",\"rows\":[],\"affected\":1}";
    
    // Deleting a row used to delete the key named like the table instead
    assert(request_text(client, MSG_QUERY, "PUT kv 'table name'", one_changed));
    assert(request_text(client, MSG_QUERY, "INSERT INTO kv (key, value) VALUES ('u:1', '{\"n\":\"Al\"}')", one_changed));
    assert(request_text(client, MSG_QUERY, "INSERT INTO kv (key, value) VALUES ('u:2', 'Bo')", one_changed));
    assert(request_text(client, MSG_QUERY, "DELETE FROM kv WHERE key = 'u:2'", one_changed));
    assert(request_text(client, MSG_QUERY, "GET 'u:2'", "{\"status\":\"ok\",\"rows\":[],\"affected\":0}"));
    assert(request_text(client, MSG_QUERY, "SELECT * FROM kv WHERE key >= 'kv' ORDER BY key LIMIT 2",
                        "{\"status\":\"ok\",\"rows\":[[\"kv\",\"table name\"],[\"u:1\",\"{\\\"n\\\":\\\"Al\\\"}\"]],\"affected\":0}"));
    
    static const char* const refused[] = {
        "DELETE FROM kv", "DELETE FROM kv WHERE key > 'a'", "DELETE FROM kv WHERE value = 'Bo'",
        "SELECT * FROM kv WHERE value = 'Bo'", "SELECT * FROM kv ORDER BY key DESC", "GET 'a' 'b'"
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        assert(request(client, MSG_QUERY, refused[i], strlen(refused[i]), MSG_ERROR, NULL));
    }
    assert(request_text(client, MSG_QUERY, "DELETE kv", one_changed));
    assert(request_text(client, MSG_QUERY, "DELETE 'u:1'", one_changed));
    client_disconnect(client);
    PASS();
}

static void test_blob_info(void) {
    TEST(blob_info);
    ClientConnection* client = connect_client();
    
    // The longest ID and type, which didn't fit the old metadata buffer
    char put[4 + 255 + 2 + 127 + 12 + 5];
    char id[256], type[128], info[64 + 255], expected[600];
    memset(id, 'i', 255); id[255] = '\0';
    memset(type, 't', 127); type[127] = '\0';
    char* p = put;
    memcpy(p, "\0\0\0\xff", 4); p += 4;
    memcpy(p, id, 255); p += 255;
    memcpy(p, "\0\x7f", 2); p += 2;
    memcpy(p, type, 127); p += 127;
    memcpy(p, "\0\0\0\0\0\0\0\5\0\0\0\0hello", 17);
    assert(request(client, MSG_BLOB_PUT, put, sizeof(put), MSG_OK, "{\"status\":\"ok\",\"chunk\":0}"));
    
    int info_len = snprintf(info, sizeof(info), "{\"blob_id\": \"%s\"}", id);
    snprintf(expected, sizeof(expected), "{\"blob_id\":\"%s\",\"content_type\":\"%s\",\"total_size\":5,\"chunk_count\":1,", id, type);
    assert(client_send(client, MSG_BLOB_INFO, info, (size_t)info_len) == 0);
    MessageType reply_type;
    char* reply = NULL;
    size_t reply_len = 0;
    assert(client_receive(client, &reply_type, &reply, &reply_len) == 0);
    assert(reply_type == MSG_OK && reply_len > strlen(expected));
    assert(memcmp(reply, expected, strlen(expected)) == 0);
    free(reply);
    assert(request_text(client, MSG_BLOB_DELETE, info, "{\"status\":\"deleted\"}"));
    assert(request(client, MSG_BLOB_INFO, info, (size_t)info_len, MSG_ERROR, NULL));
    
    // Metadata that isn't metadata
    assert(request_text(client, MSG_PUT, "{\"key\":\"blob:x:meta\",\"value\":\"abc\"}", NULL));
    assert(request(client, MSG_BLOB_INFO, "{\"blob_id\":\"x\"}", 15, MSG_ERROR, NULL));
    assert(request_text(client, MSG_DELETE, "{\"key\":\"blob:x:meta\"}", NULL));
    client_disconnect(client);
    PASS();
}

// The reply buffer is 64 KB. Bigger values used to send whatever came after it in memory.
static void test_large_value(void) {
    TEST(large_value);
    ClientConnection* client = connect_client();
    
    size_t value_len = 300000;
    char* put = (char*)malloc(value_len + 64);
    char* expected = (char*)malloc(value_len + 64);
    assert(put && expected);
    
    int start = sprintf(put, "{\"key\":\"big\",\"value\":\"");
    for (size_t i = 0; i < value_len; i++) put[start + i] = (char)('a' + i % 26);
    strcpy(put + start + value_len, "\"}");
    sprintf(expected, "{\"status\":\"ok\",\"value\":\"%s", put + start);
    
    assert(request_text(client, MSG_PUT, put, "{\"status\":\"ok\"}"));
    assert(request_text(client, MSG_GET, "{\"key\":\"big\"}", expected));
    
    free(put);
    free(expected);
    client_disconnect(client);
    PASS();
}

// Lengths that don't fit the request used to crash the server
static void test_malformed_blob_requests(void) {
    TEST(malformed_blob_requests);
    
    static const uint8_t huge_id[] = { 0x7f, 0xff, 0xff, 0xff, 'a', 'b', 'c', 'd' };
    static const uint8_t no_chunk_index[] = { 0, 0, 0, 4, 'a', 'b', 'c', 'd' };
    static const uint8_t huge_content_type[] = { 0, 0, 0, 1, 'x', 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t longest_id[4 + 256 + 16] = { 0, 0, 1, 0 };
    
    ClientConnection* client = connect_client();
    assert(request(client, MSG_BLOB_GET, huge_id, sizeof(huge_id), MSG_ERROR, NULL));
    assert(request(client, MSG_BLOB_GET, no_chunk_index, sizeof(no_chunk_index), MSG_ERROR, NULL));
    assert(request(client, MSG_BLOB_STREAM, huge_id, sizeof(huge_id), MSG_ERROR, NULL));
    assert(request(client, MSG_BLOB_PUT, huge_content_type, sizeof(huge_content_type), MSG_ERROR, NULL));
    assert(request(client, MSG_BLOB_PUT, longest_id, sizeof(longest_id), MSG_ERROR, NULL));
    assert(request(client, MSG_PING, NULL, 0, MSG_PONG, "{}"));
    client_disconnect(client);
    PASS();
}

static void test_header_in_two_parts(void) {
    TEST(header_in_two_parts);
    ClientConnection* client = connect_client();
    
    char header[5];
    protocol_write_header(header, MSG_PING, 0);
    assert(send(client->socket, header, 2, 0) == 2);
    sleep_ms(50);
    assert(send(client->socket, header + 2, 3, 0) == 3);
    
    MessageType type;
    char* reply = NULL;
    size_t len;
    assert(client_receive(client, &type, &reply, &len) == 0);
    assert(type == MSG_PONG);
    
    free(reply);
    client_disconnect(client);
    PASS();
}

static void test_client_hangs_up(void) {
    TEST(client_hangs_up);
    for (int i = 0; i < 20; i++) {
        ClientConnection* client = connect_client();
        
        // Drop the connection at once instead of closing it politely
        struct linger hard_close = { 1, 0 };
        setsockopt(client->socket, SOL_SOCKET, SO_LINGER, (const char*)&hard_close, sizeof(hard_close));
        for (int r = 0; r < 100; r++) {
            if (client_send(client, MSG_GET, "{\"key\":\"big\"}", 13) != 0) break;
        }
        client_disconnect(client);
    }
    
    ClientConnection* client = connect_client();
    assert(request(client, MSG_PING, NULL, 0, MSG_PONG, "{}"));
    client_disconnect(client);
    PASS();
}

// Clients keep writing while the server stops. Whatever got an ok has to be kept.
#define BUSY_CLIENTS 6

typedef struct {
    int id;
    int written;
} BusyArgs;

static THREAD_FUNC busy_client(void* arg) {
    BusyArgs* args = (BusyArgs*)arg;
    ClientConnection* client = connect_client();
    char message[128];
    do {
        snprintf(message, sizeof(message), "{\"key\":\"busy%d-%d\",\"value\":\"%d\"}",
                 args->id, args->written, args->written);
    } while (request_text(client, MSG_PUT, message, "{\"status\":\"ok\"}") && ++args->written);
    client_disconnect(client);
    return THREAD_RETURN;
}

static void test_stop_with_busy_clients(void) {
    TEST(stop_with_busy_clients);
    Thread threads[BUSY_CLIENTS];
    BusyArgs args[BUSY_CLIENTS];
    for (int i = 0; i < BUSY_CLIENTS; i++) {
        args[i] = (BusyArgs){ i, 0 };
        assert(thread_start(&threads[i], busy_client, &args[i]) == 0);
    }
    
    sleep_ms(300);
    stop_server();
    int total = 0;
    for (int i = 0; i < BUSY_CLIENTS; i++) {
        thread_join(threads[i]);
        assert(args[i].written > 0);
        total += args[i].written;
    }
    
    start_server();
    ClientConnection* client = connect_client();
    char message[64], expected[64];
    for (int i = 0; i < BUSY_CLIENTS; i++) {
        for (int n = 0; n < args[i].written; n++) {
            snprintf(message, sizeof(message), "{\"key\":\"busy%d-%d\"}", i, n);
            snprintf(expected, sizeof(expected), "{\"status\":\"ok\",\"value\":\"%d\"}", n);
            assert(request_text(client, MSG_GET, message, expected));
        }
    }
    client_disconnect(client);
    printf("(%d writes kept) ", total);
    PASS();
}

int main(void) {
    printf("=== Server Tests ===\n\n");
    
    crc32_init();
    g_logger = logger_create(LOG_FATAL, stderr);
    remove_test_dir();
    start_server();
    
    test_put_get_delete();
    test_json_values();
    test_sql_queries();
    test_blob_info();
    test_large_value();
    test_malformed_blob_requests();
    test_header_in_two_parts();
    test_client_hangs_up();
    test_stop_with_busy_clients();
    
    stop_server();
    remove_test_dir();
    logger_destroy(g_logger);
    
    printf("\n=== All server tests passed! ===\n");
    return 0;
}
