CC      := gcc
CFLAGS  := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g -O0 -Iinclude
LDFLAGS :=

BUILD_DIR := build
BIN_DIR   := bin

# Common core objects
CORE_OBJS   := $(BUILD_DIR)/kvstore.o $(BUILD_DIR)/persistence.o $(BUILD_DIR)/protocol.o
SERVER_OBJS := $(CORE_OBJS) $(BUILD_DIR)/server.o

CLI_BIN    := $(BIN_DIR)/miniredis
SERVER_BIN := $(BIN_DIR)/miniredis-server
CLIENT_BIN := $(BIN_DIR)/miniredis-client
BENCH_BIN  := $(BIN_DIR)/bench_ds
COW_BIN    := $(BIN_DIR)/test_cow

.PHONY: all cli server client bench test-lab1 test-lab2 test-lab3 clean dirs help

all: cli server client

dirs:
	@mkdir -p $(BUILD_DIR) $(BIN_DIR) data

cli: dirs $(CORE_OBJS) $(BUILD_DIR)/main_cli.o
	$(CC) $(CFLAGS) $(CORE_OBJS) $(BUILD_DIR)/main_cli.o -o $(CLI_BIN) $(LDFLAGS)

server: dirs $(SERVER_OBJS) $(BUILD_DIR)/main_server.o
	$(CC) $(CFLAGS) $(SERVER_OBJS) $(BUILD_DIR)/main_server.o -o $(SERVER_BIN) $(LDFLAGS)

client: dirs $(BUILD_DIR)/client.o
	$(CC) $(CFLAGS) $(BUILD_DIR)/client.o -o $(CLIENT_BIN) $(LDFLAGS)

bench: dirs $(BUILD_DIR)/kvstore.o $(BUILD_DIR)/bench_ds.o
	$(CC) $(CFLAGS) $(BUILD_DIR)/kvstore.o $(BUILD_DIR)/bench_ds.o -o $(BENCH_BIN) $(LDFLAGS)
	./$(BENCH_BIN)

test-lab1: cli
	bash tests/test_lab1.sh $(CLI_BIN)

test-lab2: cli dirs $(CORE_OBJS) $(BUILD_DIR)/test_cow.o
	$(CC) $(CFLAGS) $(CORE_OBJS) $(BUILD_DIR)/test_cow.o -o $(COW_BIN) $(LDFLAGS)
	bash tests/test_lab2.sh $(CLI_BIN) $(COW_BIN)

.PHONY: test-lab4
test-lab4: server client
	python3 tests/test_lab4.py $(SERVER_BIN)

test-lab3: server client $(BUILD_DIR)/short_server $(BUILD_DIR)/short_client
	bash tests/test_lab3.sh $(SERVER_BIN) $(CLIENT_BIN) $(BUILD_DIR)/short_server $(BUILD_DIR)/short_client

# Test-only binaries exercise both endpoints with deterministic short I/O.
$(BUILD_DIR)/short_server: $(SERVER_OBJS) $(BUILD_DIR)/main_server.o tests/short_io.c
	$(CC) $(CFLAGS) $^ -Wl,--wrap=read,--wrap=write -o $@ $(LDFLAGS)

$(BUILD_DIR)/short_client: $(BUILD_DIR)/client.o tests/short_io.c
	$(CC) $(CFLAGS) $^ -Wl,--wrap=read,--wrap=write -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: src/%.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/main_cli.o: src/main.c | dirs
	$(CC) $(CFLAGS) -DMINIREDIS_MODE_CLI -c $< -o $@

$(BUILD_DIR)/main_server.o: src/main.c | dirs
	$(CC) $(CFLAGS) -DMINIREDIS_MODE_SERVER -c $< -o $@

$(BUILD_DIR)/client.o: client/client.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bench_ds.o: tests/bench_ds.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/test_cow.o: tests/test_cow.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)

help:
	@echo "Targets:"
	@echo "  make cli     - Build local CLI program (Lab 1 & Lab 2) -> $(CLI_BIN)"
	@echo "  make server  - Build epoll TCP server -> $(SERVER_BIN)"
	@echo "  make test-lab4 - Run concurrent LT and ET tests"
	@echo "  make test-lab3 - Run TCP, persistence, short I/O and Valgrind tests"
	@echo "  make client  - Build TCP client        (Lab 3 & Lab 4) -> $(CLIENT_BIN)"
	@echo "  make all     - Build cli, server, and client"
	@echo "  make clean   - Remove build/ and bin/"
