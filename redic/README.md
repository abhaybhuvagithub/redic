# Redic — a Redis clone in C

A minimal, from-scratch implementation of a Redis-compatible in-memory
datastore. Built to understand what's actually inside Redis: the RESP wire
protocol, an open-chaining hash table with automatic growth, lazy key
expiration, and an extensible command dispatch table.

## Build & run

```bash
make
./redic            # listens on :6380 by default
./redic 6390       # or pick a port
```

Talk to it with the real `redis-cli`, any Redis client library, or even
`nc` (inline commands are supported for hand testing):

```bash
redis-cli -p 6380 PING          # -> PONG
redis-cli -p 6380 SET name abhay
redis-cli -p 6380 GET name      # -> "abhay"
```

## What's implemented

| Area      | Commands |
|-----------|----------|
| Server    | `PING` `ECHO` `COMMAND` `DBSIZE` `FLUSHDB` |
| Keys      | `DEL` `EXISTS` `EXPIRE` `PEXPIRE` `TTL` `PTTL` `PERSIST` `RENAME` `TYPE` `KEYS` |
| Strings   | `SET` (`EX`/`PX`/`NX`/`XX`) `GET` `GETSET` `SETNX` `APPEND` `STRLEN` `INCR` `DECR` `INCRBY` `DECRBY` `MSET` `MGET` |

## Design notes

- **Concurrency.** One detached POSIX thread per client. The keyspace is a
  single shared hash table guarded by one global mutex held for the full
  duration of each command, which reproduces Redis's "one command at a
  time" atomicity guarantee.
- **RESP2 protocol** (`resp.c`). Parses the standard multibulk request
  framing and also accepts inline (telnet-style) commands. Replies use all
  five RESP types: simple string, error, integer, bulk string, array.
- **Hash table** (`dict.c`). FNV-1a hashing, separate chaining, and
  automatic doubling when the load factor passes 1.0.
- **Lazy expiration.** A key with a TTL is only deleted when next accessed
  after its deadline — the same strategy Redis uses alongside its active
  expiry cycle.

## Extending toward 40+ commands

Adding a command is one handler plus one row in the `commands[]` table in
`redic.c`. The natural next step is new value types — lists (`LPUSH`,
`RPUSH`, `LRANGE`), hashes (`HSET`, `HGET`), and sets (`SADD`, `SMEMBERS`) —
by widening `dictEntry` to hold a tagged union instead of only a string.

## Files

```
src/dict.{h,c}   hash table (the keyspace)
src/resp.{h,c}   RESP protocol reader + reply writers
src/redic.c      server, command handlers, dispatch table
Makefile
```
