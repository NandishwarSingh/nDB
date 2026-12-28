# Ndb-C Makefile
# High-Performance LSM-Based Database in C

# Compiler settings
CC = gcc
CFLAGS = -Wall -Wextra -O2 -I./include -I./src
LDFLAGS = -lm

# Platform-specific settings
ifeq ($(OS),Windows_NT)
    LDFLAGS += -lws2_32
    EXE = ndb.exe
    RM = del /Q
    RMDIR = rmdir /S /Q
    MKDIR = mkdir
    SEP = \\
else
    LDFLAGS += -lpthread
    EXE = ndb
    RM = rm -f
    RMDIR = rm -rf
    MKDIR = mkdir -p
    SEP = /
endif

# Directories
SRC_DIR = src
BUILD_DIR = build
BIN_DIR = bin
TEST_DIR = tests

# Source files
UTIL_SRC = $(SRC_DIR)/util/crc32.c $(SRC_DIR)/util/buffer.c $(SRC_DIR)/util/logger.c $(SRC_DIR)/util/metrics.c \
           $(SRC_DIR)/util/json.c
STORAGE_SRC = $(SRC_DIR)/storage/memtable.c $(SRC_DIR)/storage/wal.c \
              $(SRC_DIR)/storage/bloom.c $(SRC_DIR)/storage/sstable.c \
              $(SRC_DIR)/storage/lsm.c $(SRC_DIR)/storage/compaction.c \
              $(SRC_DIR)/storage/blob.c
SQL_SRC = $(SRC_DIR)/sql/parser.c $(SRC_DIR)/sql/executor.c
SERVER_SRC = $(SRC_DIR)/server/server.c
MAIN_SRC = $(SRC_DIR)/main.c

ALL_SRC = $(UTIL_SRC) $(STORAGE_SRC) $(SQL_SRC) $(SERVER_SRC) $(MAIN_SRC)

# Object files
ifeq ($(OS),Windows_NT)
    OBJ = $(subst /,\,$(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.obj,$(ALL_SRC)))
else
    OBJ = $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(ALL_SRC))
endif

# Test source files
TEST_SRC = $(TEST_DIR)/test_lsm.c $(TEST_DIR)/test_wal.c $(TEST_DIR)/test_sql.c $(TEST_DIR)/test_crash_consistency.c \
           $(TEST_DIR)/test_blob.c $(TEST_DIR)/test_server.c

# Default target
all: dirs $(BIN_DIR)/$(EXE)

# Create directories
dirs:
ifeq ($(OS),Windows_NT)
	@if not exist $(BUILD_DIR) mkdir $(BUILD_DIR)
	@if not exist $(BUILD_DIR)\util mkdir $(BUILD_DIR)\util
	@if not exist $(BUILD_DIR)\storage mkdir $(BUILD_DIR)\storage
	@if not exist $(BUILD_DIR)\sql mkdir $(BUILD_DIR)\sql
	@if not exist $(BUILD_DIR)\server mkdir $(BUILD_DIR)\server
	@if not exist $(BIN_DIR) mkdir $(BIN_DIR)
else
	@$(MKDIR) $(BUILD_DIR)/util
	@$(MKDIR) $(BUILD_DIR)/storage
	@$(MKDIR) $(BUILD_DIR)/sql
	@$(MKDIR) $(BUILD_DIR)/server
	@$(MKDIR) $(BIN_DIR)
endif

# Link executable
$(BIN_DIR)/$(EXE): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	@echo Build complete: $@

# Compile source files (Windows)
ifeq ($(OS),Windows_NT)
$(BUILD_DIR)/util/crc32.obj: $(SRC_DIR)/util/crc32.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/util/buffer.obj: $(SRC_DIR)/util/buffer.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/util/logger.obj: $(SRC_DIR)/util/logger.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/util/metrics.obj: $(SRC_DIR)/util/metrics.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/util/json.obj: $(SRC_DIR)/util/json.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/memtable.obj: $(SRC_DIR)/storage/memtable.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/wal.obj: $(SRC_DIR)/storage/wal.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/bloom.obj: $(SRC_DIR)/storage/bloom.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/sstable.obj: $(SRC_DIR)/storage/sstable.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/lsm.obj: $(SRC_DIR)/storage/lsm.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/compaction.obj: $(SRC_DIR)/storage/compaction.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/storage/blob.obj: $(SRC_DIR)/storage/blob.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/sql/parser.obj: $(SRC_DIR)/sql/parser.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/sql/executor.obj: $(SRC_DIR)/sql/executor.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/server/server.obj: $(SRC_DIR)/server/server.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/main.obj: $(SRC_DIR)/main.c
	$(CC) $(CFLAGS) -c -o $@ $<

else
# Compile source files (Unix)
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	$(CC) $(CFLAGS) -c -o $@ $<
endif

# Run tests
test: all test_lsm test_wal test_sql test_crash test_blob test_server
	@echo All tests passed!

test_lsm: $(BIN_DIR)/test_lsm
	@$(BIN_DIR)/test_lsm

test_wal: $(BIN_DIR)/test_wal
	@$(BIN_DIR)/test_wal

test_sql: $(BIN_DIR)/test_sql
	@$(BIN_DIR)/test_sql

# Build test executables
$(BIN_DIR)/test_lsm: $(TEST_DIR)/test_lsm.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BIN_DIR)/test_wal: $(TEST_DIR)/test_wal.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BIN_DIR)/test_sql: $(TEST_DIR)/test_sql.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

test_crash: $(BIN_DIR)/test_crash
	@$(BIN_DIR)/test_crash

$(BIN_DIR)/test_crash: $(TEST_DIR)/test_crash_consistency.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

test_blob: $(BIN_DIR)/test_blob
	@$(BIN_DIR)/test_blob

$(BIN_DIR)/test_blob: $(TEST_DIR)/test_blob.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

test_server: $(BIN_DIR)/test_server
	@$(BIN_DIR)/test_server

$(BIN_DIR)/test_server: $(TEST_DIR)/test_server.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# Benchmarks. benchmark and stress_test need a running server on port 5555.
BENCH = bench_realistic benchmark stress_test

bench: all $(addprefix $(BIN_DIR)/,$(BENCH))

$(addprefix $(BIN_DIR)/,$(BENCH)): $(BIN_DIR)/%: $(TEST_DIR)/%.c $(filter-out $(BUILD_DIR)/main.o $(BUILD_DIR)/main.obj,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# Clean build artifacts
clean:
ifeq ($(OS),Windows_NT)
	@if exist $(BUILD_DIR) $(RMDIR) $(BUILD_DIR) 2>nul
	@if exist $(BIN_DIR) $(RMDIR) $(BIN_DIR) 2>nul
else
	$(RMDIR) $(BUILD_DIR) $(BIN_DIR)
endif
	@echo Cleaned build artifacts

# Install (Unix only)
install: all
ifneq ($(OS),Windows_NT)
	install -d /usr/local/bin
	install -m 755 $(BIN_DIR)/$(EXE) /usr/local/bin/
	@echo Installed to /usr/local/bin/$(EXE)
endif

# Debug build
debug: CFLAGS += -g -DDEBUG -O0
debug: all

# Release build with optimizations
release: CFLAGS += -O3 -DNDEBUG -march=native -flto
release: LDFLAGS += -flto
release: all

# Show help
help:
	@echo Ndb-C Build System
	@echo ==================
	@echo Targets:
	@echo   all      - Build the application (default)
	@echo   debug    - Build with debug symbols
	@echo   release  - Build with full optimizations
	@echo   test     - Run all tests
	@echo   bench    - Build the benchmarks into $(BIN_DIR)
	@echo   clean    - Remove build artifacts
	@echo   install  - Install to /usr/local/bin (Unix only)
	@echo   help     - Show this help

.PHONY: all dirs test test_lsm test_wal test_sql test_crash test_blob test_server bench clean install debug release help
