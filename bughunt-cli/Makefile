CC      := gcc
CFLAGS  := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -Iinclude
ASAN_FLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

SRCS    := src/main.c src/findings.c src/git_clone.c src/fs_walk.c src/lexer.c src/analyzer.c src/android_analyzer.c
OBJS    := $(SRCS:.c=.o)
TARGET  := bughunt
PREFIX  ?= $(HOME)/.local
BINDIR  := $(PREFIX)/bin

.PHONY: all clean test asan install uninstall

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^

%.o: %.c include/bughunt.h
	$(CC) $(CFLAGS) -c -o $@ $<

asan:
	$(CC) $(CFLAGS) $(ASAN_FLAGS) -o $(TARGET) $(SRCS)

test: asan
	./tests/run_tests.sh

install: $(TARGET)
	mkdir -p $(BINDIR)
	install -m 755 $(TARGET) $(BINDIR)/$(TARGET)

uninstall:
	rm -f $(BINDIR)/$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET)
