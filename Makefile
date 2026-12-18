CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Werror -O2 -pthread -Iinclude
LDFLAGS = -pthread -lm

CORE_SRCS = src/warehouse.c src/scheduler.c src/resource_mgr.c src/engine.c
CORE_OBJS = $(CORE_SRCS:.c=.o)

LIB_TARGET  = build/libwaresync.a
CLI_TARGET  = build/waresync_cli
TEST_TARGET = build/test_waresync

.PHONY: all clean test test-asan test-tsan test-cli run

all: $(LIB_TARGET) $(CLI_TARGET) $(TEST_TARGET)

build:
	mkdir -p build

$(LIB_TARGET): $(CORE_OBJS) | build
	ar rcs $@ $(CORE_OBJS)

$(CLI_TARGET): src/main_cli.o $(LIB_TARGET) | build
	$(CC) $(CFLAGS) -o $@ src/main_cli.o $(LIB_TARGET) $(LDFLAGS)

$(TEST_TARGET): tests/test_waresync.o $(LIB_TARGET) | build
	$(CC) $(CFLAGS) -o $@ tests/test_waresync.o $(LIB_TARGET) $(LDFLAGS)

%.o: %.c include/waresync.h include/ws_internal.h
	$(CC) $(CFLAGS) -c $< -o $@

test: $(TEST_TARGET)
	./$(TEST_TARGET)

test-asan: | build
	$(CC) $(CFLAGS) -g -fsanitize=address,undefined $(CORE_SRCS) tests/test_waresync.c -o build/test_waresync_asan $(LDFLAGS)
	./build/test_waresync_asan

test-tsan: | build
	$(CC) $(CFLAGS) -g -fsanitize=thread $(CORE_SRCS) tests/test_waresync.c -o build/test_waresync_tsan $(LDFLAGS)
	./build/test_waresync_tsan

test-cli: $(CLI_TARGET)
	@printf "2\ndata/sample_warehouse.txt\n2\nWhite Sugar\n5\n8\n4\n1\n0\n" | ./$(CLI_TARGET) > /tmp/waresync_cli_out.txt
	@grep -q "Loaded warehouse 'Lahore Central Warehouse'" /tmp/waresync_cli_out.txt
	@grep -q "IPC fork()+pipe() generator: OK" /tmp/waresync_cli_out.txt
	@grep -q "WareSync stopped cleanly." /tmp/waresync_cli_out.txt
	@echo "CLI END-TO-END SMOKE TEST PASSED!"

run: $(CLI_TARGET)
	./$(CLI_TARGET)

clean:
	rm -f $(CORE_OBJS) src/main_cli.o tests/test_waresync.o
	rm -rf build
