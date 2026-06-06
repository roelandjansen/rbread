CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -O2 -Iinclude
LDFLAGS = -lm

TARGET  = rbxread
SRCS    = src/pdb.c src/anlz.c src/rbxread.c
OBJS    = $(SRCS:src/%.c=build/%.o)

.PHONY: all clean

all: build $(TARGET)

build:
	mkdir -p build

build/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@ $(LDFLAGS)

clean:
	rm -rf build $(TARGET)
