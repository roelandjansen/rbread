CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -O2 -Iinclude
LDFLAGS = -lm

TARGET  = rbxread
SRCS    = src/pdb.c src/anlz.c src/setting.c src/rbxread.c
OBJS    = $(SRCS:src/%.c=build/%.o)
DEPS    = $(OBJS:.o=.d)

PREFIX  = /usr/local
BINDIR  = $(PREFIX)/bin

DIST_NAME  = rbxread.tar.gz
DIST_FILES = $(wildcard *.md) $(wildcard src/*.c) $(wildcard include/*.h) LICENSE Makefile

.PHONY: all clean dist install uninstall

all: build $(TARGET)

build:
	mkdir -p build

build/%.o: src/%.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@ $(LDFLAGS)

-include $(DEPS)

dist:
	tar -czf $(DIST_NAME) $(DIST_FILES)
	@printf 'created %s\n' $(DIST_NAME)

install: all
	install -d $(BINDIR)
	install -m 755 $(TARGET) $(BINDIR)/$(TARGET)
	@printf 'installed %s -> %s\n' $(TARGET) $(BINDIR)/$(TARGET)

uninstall:
	rm -f $(BINDIR)/$(TARGET)
	@printf 'removed %s\n' $(BINDIR)/$(TARGET)

clean:
	rm -rf build $(TARGET) $(DIST_NAME)
