# Makefile for Redic - a minimal Redis-compatible server.
CC      = gcc
CFLAGS  = -O2 -Wall -Wextra -std=c11 -pthread -D_DEFAULT_SOURCE
SRC     = src/redic.c src/dict.c src/resp.c
TARGET  = redic

$(TARGET): $(SRC) src/dict.h src/resp.h
	$(CC) $(CFLAGS) -o $(TARGET) $(SRC)

clean:
	rm -f $(TARGET)

.PHONY: clean
