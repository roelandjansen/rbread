CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -O2 -Iinclude
LDFLAGS = -lm

TARGET  = rbxread
SRCS    = src/pdb.c src/anlz.c src/rbxread.c
OBJS    = $(SRCS:src/%.c=build/%.o)

DIST_NAME = rbxread.tar.gz
DIST_FILES = $(wildcard *.md) $(wildcard src/*.c) $(wildcard include/*.h) LICENSE Makefile

.PHONY: all clean dist

all: build $(TARGET)

build:
	mkdir -p build

build/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@ $(LDFLAGS)

dist:
	tar -czf $(DIST_NAME) $(DIST_FILES)
	@printf 'created %s\n' $(DIST_NAME)

clean:
	rm -rf build $(TARGET) $(DIST_NAME) 
