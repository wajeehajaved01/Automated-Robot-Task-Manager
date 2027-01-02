CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 -pthread -Iinclude -Isrc
LDFLAGS := -pthread -lm

GTK_CFLAGS := $(patsubst -I%,-isystem%,$(shell pkg-config --cflags gtk4 2>/dev/null))
GTK_LIBS := $(shell pkg-config --libs gtk4 2>/dev/null)

CORE_SRCS := src/warehouse.c src/scheduler.c src/resource_mgr.c src/engine.c
CORE_OBJS := $(patsubst src/%.c,build/%.o,$(CORE_SRCS))

GUI_SRCS := src/main.c $(wildcard src/ui/*.c)
GUI_OBJS := $(patsubst src/%.c,build/gui/%.o,$(GUI_SRCS))

CLI_TARGET := build/waresync_cli
TEST_TARGET := build/test_waresync
LIB_TARGET := build/libwaresync.a
GUI_TARGET := waresync

.PHONY: all clean run run-cli check-deps test test-asan test-tsan test-cli

all: check-deps $(LIB_TARGET) $(CLI_TARGET) $(TEST_TARGET) $(GUI_TARGET)

$(LIB_TARGET): $(CORE_OBJS) | build
	ar rcs $@ $^

$(CLI_TARGET): build/main_cli.o $(LIB_TARGET) | build
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TEST_TARGET): build/test_waresync.o $(LIB_TARGET) | build
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(GUI_TARGET): $(GUI_OBJS) $(LIB_TARGET)
	$(CC) $(CFLAGS) -o $@ $(GUI_OBJS) $(LIB_TARGET) $(LDFLAGS) $(GTK_LIBS)

build/%.o: src/%.c include/waresync.h include/ws_internal.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/test_waresync.o: tests/test_waresync.c include/waresync.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/gui/%.o: src/%.c include/waresync.h $(wildcard src/ui/*.h) | build
	mkdir -p $(@D)
	$(CC) $(CFLAGS) $(GTK_CFLAGS) -c $< -o $@

build:
	mkdir -p $@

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

run: $(GUI_TARGET)
	GSK_RENDERER=cairo ./$(GUI_TARGET)

run-cli: $(CLI_TARGET)
	./$(CLI_TARGET)

clean:
	rm -rf build $(GUI_TARGET)

check-deps:
	@command -v pkg-config >/dev/null 2>&1 || { echo "Missing pkg-config. Install: sudo apt install pkg-config libgtk-4-dev"; exit 1; }
	@pkg-config --exists gtk4 || { echo "Missing GTK4 dev libs. Install: sudo apt install libgtk-4-dev"; exit 1; }
	@echo "Dependencies OK (GTK4 $$(pkg-config --modversion gtk4))"
