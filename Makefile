# Ndb-C Makefile
#   make          build the server
#   make test     build and run every test
#   make bench    build the benchmarks
#   make clean    remove everything that was built

CC = gcc
CFLAGS = -Wall -Wextra -O2 -I./include -I./src
LDFLAGS = -lm

ifeq ($(OS),Windows_NT)
    LDFLAGS += -lws2_32
    EXE = .exe
    native = $(subst /,\,$(1))
    make_dir = @if not exist $(call native,$(1)) mkdir $(call native,$(1))
    remove_dir = @if exist $(1) rmdir /S /Q $(1)
else
    LDFLAGS += -lpthread
    EXE =
    native = $(1)
    make_dir = @mkdir -p $(1)
    remove_dir = @rm -rf $(1)
endif

SRC_DIR = src
BUILD_DIR = build
BIN_DIR = bin
TEST_DIR = tests

LIB_SRC = util/crc32.c util/buffer.c util/logger.c util/metrics.c util/json.c \
          storage/memtable.c storage/wal.c storage/bloom.c storage/sstable.c \
          storage/lsm.c storage/compaction.c storage/blob.c \
          sql/parser.c sql/executor.c \
          server/server.c

LIB_OBJ = $(LIB_SRC:%.c=$(BUILD_DIR)/%.o)
HEADERS = $(wildcard include/*.h)

TESTS = test_lsm test_wal test_sql test_crash_consistency test_blob test_server
BENCH = bench_realistic benchmark stress_test

all: $(BIN_DIR)/ndb$(EXE)

$(BIN_DIR)/ndb$(EXE): $(BUILD_DIR)/main.o $(LIB_OBJ)
	$(call make_dir,$(BIN_DIR))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	@echo Build complete: $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS)
	$(call make_dir,$(@D))
	$(CC) $(CFLAGS) -c -o $@ $<

# Tests and benchmarks are one file each, linked with everything but main.c
$(BIN_DIR)/%$(EXE): $(TEST_DIR)/%.c $(LIB_OBJ) $(HEADERS)
	$(call make_dir,$(BIN_DIR))
	$(CC) $(CFLAGS) -o $@ $< $(LIB_OBJ) $(LDFLAGS)

test: all $(TESTS)
	@echo All tests passed!

# make test_wal runs one of them
$(TESTS): %: $(BIN_DIR)/%$(EXE)
	@$(call native,$<)

# benchmark and stress_test need a server running on port 5555
bench: all $(BENCH:%=$(BIN_DIR)/%$(EXE))

clean:
	$(call remove_dir,$(BUILD_DIR))
	$(call remove_dir,$(BIN_DIR))

.PHONY: all test bench clean $(TESTS)
