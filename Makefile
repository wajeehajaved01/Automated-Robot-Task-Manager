CC := gcc
CFLAGS := -Wall -Wextra -Wpedantic -std=c11 -Isrc
LDFLAGS :=

GTK_CFLAGS := $(patsubst -I%,-isystem%,$(shell pkg-config --cflags gtk4 2>/dev/null))
GTK_LIBS := $(shell pkg-config --libs gtk4 2>/dev/null)

SRCS := $(wildcard src/*.c src/ui/*.c)
OBJS := $(SRCS:.c=.o)
TARGET := waresync

.PHONY: all clean run check-deps

all: check-deps $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(GTK_LIBS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) $(GTK_CFLAGS) -c $< -o $@

src/ui/%.o: src/ui/%.c
	$(CC) $(CFLAGS) $(GTK_CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

run: $(TARGET)
	./$(TARGET)

check-deps:
	@command -v pkg-config >/dev/null 2>&1 || { echo "Missing pkg-config. Install: sudo apt install pkg-config libgtk-4-dev"; exit 1; }
	@pkg-config --exists gtk4 || { echo "Missing GTK4 dev libs. Install: sudo apt install libgtk-4-dev"; exit 1; }
	@echo "Dependencies OK (GTK4 $$(pkg-config --modversion gtk4))"
