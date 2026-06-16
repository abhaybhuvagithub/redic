/* redic.c - a minimal Redis-compatible server.
 *
 * Architecture
 * ------------
 *   - One listening TCP socket; one POSIX thread per connected client.
 *   - A single shared `dict` (the keyspace) guarded by one global mutex.
 *     Real Redis is single-threaded for command execution; we get the
 *     same correctness guarantee here by holding the lock for the whole
 *     duration of each command.
 *   - Commands are looked up in a dispatch table that maps a name to a
 *     handler plus an arity check. Adding a new command (lists, hashes,
 *     sets, ...) is just one more table row + handler - this is how the
 *     command set grows past 40.
 *
 * Build:   make           Run:   ./redic [port]      (default 6380)
 * Test:    redis-cli -p 6380 PING     ->  PONG
 */
#include "dict.h"
#include "resp.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define DEFAULT_PORT 6380

static dict *store;                                   /* the keyspace */
static pthread_mutex_t store_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- helpers ---------------------------------------------------------- */

/* Current time in milliseconds since the Unix epoch. */
static long long now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* Look up a key, transparently expiring it if its TTL has passed
 * ("lazy expiration", exactly like Redis). Returns a live entry or NULL. */
static dictEntry *lookupLive(const char *key) {
    dictEntry *e = dictFind(store, key);
    if (!e) return NULL;
    if (e->expire_at != 0 && now_ms() >= e->expire_at) {
        dictDelete(store, key);
        return NULL;
    }
    return e;
}

static void toUpper(char *s) { for (; *s; s++) *s = (char)toupper((unsigned char)*s); }

/* Glob-style pattern match used by KEYS (supports * ? [..]). */
static int globMatch(const char *p, const char *s) {
    while (*p) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return 1;                        /* trailing * matches rest */
            while (*s) { if (globMatch(p, s)) return 1; s++; }
            return 0;
        } else if (*p == '?') {
            if (!*s) return 0;
            p++; s++;
        } else if (*p == '[') {                       /* character class */
            p++;
            int neg = (*p == '^');
            if (neg) p++;
            int matched = 0;
            while (*p && *p != ']') {
                if (p[1] == '-' && p[2] && p[2] != ']') {        /* range a-z */
                    if ((unsigned char)*s >= (unsigned char)p[0] &&
                        (unsigned char)*s <= (unsigned char)p[2]) matched = 1;
                    p += 3;
                } else {
                    if (*p == *s) matched = 1;
                    p++;
                }
            }
            if (*p == ']') p++;
            if (matched == neg || !*s) return 0;
            s++;
        } else {
            if (*p != *s) return 0;
            p++; s++;
        }
    }
    return *s == '\0';
}

/* ---- command handler signature --------------------------------------- *
 * Handlers run with store_lock already held. argv[0] is the (original
 * case) command name. They write the full reply to the client fd.        */
typedef void (*cmdHandler)(int fd, int argc, char **argv);

/* ===================== string / generic commands ====================== */

static void cmdPing(int fd, int argc, char **argv) {
    if (argc >= 2) writeBulkString(fd, argv[1]);      /* PING msg -> echo */
    else writeSimpleString(fd, "PONG");
}

static void cmdEcho(int fd, int argc, char **argv) {
    (void)argc;
    writeBulkString(fd, argv[1]);
}

static void cmdSet(int fd, int argc, char **argv) {
    /* SET key value [EX s | PX ms] [NX | XX] */
    long long expire_at = 0;
    int nx = 0, xx = 0;
    for (int i = 3; i < argc; i++) {
        char opt[8]; snprintf(opt, sizeof(opt), "%s", argv[i]); toUpper(opt);
        if (strcmp(opt, "EX") == 0 && i + 1 < argc)
            expire_at = now_ms() + strtoll(argv[++i], NULL, 10) * 1000;
        else if (strcmp(opt, "PX") == 0 && i + 1 < argc)
            expire_at = now_ms() + strtoll(argv[++i], NULL, 10);
        else if (strcmp(opt, "NX") == 0) nx = 1;
        else if (strcmp(opt, "XX") == 0) xx = 1;
        else { writeError(fd, "ERR syntax error"); return; }
    }
    int exists = lookupLive(argv[1]) != NULL;
    if ((nx && exists) || (xx && !exists)) { writeNullBulk(fd); return; }

    dictSet(store, argv[1], argv[2]);                 /* clears old TTL */
    if (expire_at) dictFind(store, argv[1])->expire_at = expire_at;
    writeSimpleString(fd, "OK");
}

static void cmdGet(int fd, int argc, char **argv) {
    (void)argc;
    dictEntry *e = lookupLive(argv[1]);
    if (e) writeBulkString(fd, e->val);
    else writeNullBulk(fd);
}

static void cmdGetSet(int fd, int argc, char **argv) {
    (void)argc;
    dictEntry *e = lookupLive(argv[1]);
    char *old = e ? strdup(e->val) : NULL;
    dictSet(store, argv[1], argv[2]);
    if (old) { writeBulkString(fd, old); free(old); }
    else writeNullBulk(fd);
}

static void cmdSetNx(int fd, int argc, char **argv) {
    (void)argc;
    if (lookupLive(argv[1])) { writeInteger(fd, 0); return; }
    dictSet(store, argv[1], argv[2]);
    writeInteger(fd, 1);
}

static void cmdAppend(int fd, int argc, char **argv) {
    (void)argc;
    dictEntry *e = lookupLive(argv[1]);
    if (!e) {
        dictSet(store, argv[1], argv[2]);
        writeInteger(fd, (long long)strlen(argv[2]));
        return;
    }
    size_t newLen = strlen(e->val) + strlen(argv[2]);
    char *merged = malloc(newLen + 1);
    strcpy(merged, e->val);
    strcat(merged, argv[2]);
    free(e->val);
    e->val = merged;                                  /* TTL preserved */
    writeInteger(fd, (long long)newLen);
}

static void cmdStrlen(int fd, int argc, char **argv) {
    (void)argc;
    dictEntry *e = lookupLive(argv[1]);
    writeInteger(fd, e ? (long long)strlen(e->val) : 0);
}

/* Shared INCR/DECR core: applies +delta to a key holding an integer. */
static void incrBy(int fd, const char *key, long long delta) {
    dictEntry *e = lookupLive(key);
    long long cur = 0;
    if (e) {
        char *end;
        cur = strtoll(e->val, &end, 10);
        if (*end != '\0') { writeError(fd, "ERR value is not an integer or out of range"); return; }
    }
    cur += delta;
    char buf[32];
    snprintf(buf, sizeof(buf), "%lld", cur);
    if (e) { free(e->val); e->val = strdup(buf); }    /* preserve TTL */
    else dictSet(store, key, buf);
    writeInteger(fd, cur);
}
static void cmdIncr(int fd, int argc, char **argv)   { (void)argc; incrBy(fd, argv[1], 1); }
static void cmdDecr(int fd, int argc, char **argv)   { (void)argc; incrBy(fd, argv[1], -1); }
static void cmdIncrBy(int fd, int argc, char **argv) { (void)argc; incrBy(fd, argv[1], strtoll(argv[2], NULL, 10)); }
static void cmdDecrBy(int fd, int argc, char **argv) { (void)argc; incrBy(fd, argv[1], -strtoll(argv[2], NULL, 10)); }

static void cmdMSet(int fd, int argc, char **argv) {
    if (argc < 3 || argc % 2 == 0) { writeError(fd, "ERR wrong number of arguments for 'mset'"); return; }
    for (int i = 1; i + 1 < argc; i += 2) dictSet(store, argv[i], argv[i + 1]);
    writeSimpleString(fd, "OK");
}

static void cmdMGet(int fd, int argc, char **argv) {
    writeArrayHeader(fd, argc - 1);
    for (int i = 1; i < argc; i++) {
        dictEntry *e = lookupLive(argv[i]);
        if (e) writeBulkString(fd, e->val);
        else writeNullBulk(fd);
    }
}

static void cmdDel(int fd, int argc, char **argv) {
    long long removed = 0;
    for (int i = 1; i < argc; i++)
        if (lookupLive(argv[i]) && dictDelete(store, argv[i])) removed++;
    writeInteger(fd, removed);
}

static void cmdExists(int fd, int argc, char **argv) {
    long long n = 0;
    for (int i = 1; i < argc; i++) if (lookupLive(argv[i])) n++;
    writeInteger(fd, n);
}

/* EXPIRE/PEXPIRE share a body; `mult` scales the argument to milliseconds. */
static void expireGeneric(int fd, char **argv, long long mult) {
    dictEntry *e = lookupLive(argv[1]);
    if (!e) { writeInteger(fd, 0); return; }
    e->expire_at = now_ms() + strtoll(argv[2], NULL, 10) * mult;
    writeInteger(fd, 1);
}
static void cmdExpire(int fd, int argc, char **argv)  { (void)argc; expireGeneric(fd, argv, 1000); }
static void cmdPExpire(int fd, int argc, char **argv) { (void)argc; expireGeneric(fd, argv, 1); }

/* TTL/PTTL: -2 = no such key, -1 = key has no expiry, else remaining time. */
static void ttlGeneric(int fd, char **argv, long long div) {
    dictEntry *e = lookupLive(argv[1]);
    if (!e) { writeInteger(fd, -2); return; }
    if (e->expire_at == 0) { writeInteger(fd, -1); return; }
    long long remaining = e->expire_at - now_ms();
    writeInteger(fd, (remaining + div - 1) / div);     /* round up */
}
static void cmdTtl(int fd, int argc, char **argv)  { (void)argc; ttlGeneric(fd, argv, 1000); }
static void cmdPTtl(int fd, int argc, char **argv) { (void)argc; ttlGeneric(fd, argv, 1); }

static void cmdPersist(int fd, int argc, char **argv) {
    (void)argc;
    dictEntry *e = lookupLive(argv[1]);
    if (e && e->expire_at != 0) { e->expire_at = 0; writeInteger(fd, 1); }
    else writeInteger(fd, 0);
}

static void cmdRename(int fd, int argc, char **argv) {
    (void)argc;
    dictEntry *e = lookupLive(argv[1]);
    if (!e) { writeError(fd, "ERR no such key"); return; }
    long long ttl = e->expire_at;
    dictSet(store, argv[2], e->val);
    dictFind(store, argv[2])->expire_at = ttl;
    dictDelete(store, argv[1]);
    writeSimpleString(fd, "OK");
}

static void cmdType(int fd, int argc, char **argv) {
    (void)argc;
    writeSimpleString(fd, lookupLive(argv[1]) ? "string" : "none");
}

static void cmdKeys(int fd, int argc, char **argv) {
    (void)argc;
    /* Two passes: count matches, then emit them (so we can size the array). */
    long matches = 0;
    for (size_t i = 0; i < store->size; i++)
        for (dictEntry *e = store->buckets[i]; e; e = e->next)
            if ((e->expire_at == 0 || now_ms() < e->expire_at) && globMatch(argv[1], e->key))
                matches++;
    writeArrayHeader(fd, matches);
    for (size_t i = 0; i < store->size; i++)
        for (dictEntry *e = store->buckets[i]; e; e = e->next)
            if ((e->expire_at == 0 || now_ms() < e->expire_at) && globMatch(argv[1], e->key))
                writeBulkString(fd, e->key);
}

static void cmdDbSize(int fd, int argc, char **argv) {
    (void)argc; (void)argv;
    writeInteger(fd, (long long)dictCount(store));
}

static void cmdFlushDb(int fd, int argc, char **argv) {
    (void)argc; (void)argv;
    dictClear(store);
    writeSimpleString(fd, "OK");
}

static void cmdCommand(int fd, int argc, char **argv) {
    (void)argc; (void)argv;
    writeSimpleString(fd, "OK");                       /* minimal stub */
}

/* ---- dispatch table --------------------------------------------------- *
 * arity is the minimum argc (including the command name). -1 means "any". */
typedef struct {
    const char *name;
    cmdHandler  fn;
    int         arity;
} cmdSpec;

static const cmdSpec commands[] = {
    {"PING",    cmdPing,    1},
    {"ECHO",    cmdEcho,    2},
    {"SET",     cmdSet,     3},
    {"GET",     cmdGet,     2},
    {"GETSET",  cmdGetSet,  3},
    {"SETNX",   cmdSetNx,   3},
    {"APPEND",  cmdAppend,  3},
    {"STRLEN",  cmdStrlen,  2},
    {"INCR",    cmdIncr,    2},
    {"DECR",    cmdDecr,    2},
    {"INCRBY",  cmdIncrBy,  3},
    {"DECRBY",  cmdDecrBy,  3},
    {"MSET",    cmdMSet,    3},
    {"MGET",    cmdMGet,    2},
    {"DEL",     cmdDel,     2},
    {"EXISTS",  cmdExists,  2},
    {"EXPIRE",  cmdExpire,  3},
    {"PEXPIRE", cmdPExpire, 3},
    {"TTL",     cmdTtl,     2},
    {"PTTL",    cmdPTtl,    2},
    {"PERSIST", cmdPersist, 2},
    {"RENAME",  cmdRename,  3},
    {"TYPE",    cmdType,    2},
    {"KEYS",    cmdKeys,    2},
    {"DBSIZE",  cmdDbSize,  1},
    {"FLUSHDB", cmdFlushDb, 1},
    {"COMMAND", cmdCommand, 1},
    {NULL, NULL, 0}
};

/* Find and run the handler for argv[0]. Validates arity and locks the
 * keyspace so each command executes atomically. */
static void dispatch(int fd, int argc, char **argv) {
    char name[64];
    snprintf(name, sizeof(name), "%s", argv[0]);
    toUpper(name);

    for (const cmdSpec *c = commands; c->name; c++) {
        if (strcmp(c->name, name) == 0) {
            if (c->arity != -1 && argc < c->arity) {
                char err[96];
                snprintf(err, sizeof(err), "ERR wrong number of arguments for '%s'", c->name);
                writeError(fd, err);
                return;
            }
            pthread_mutex_lock(&store_lock);
            c->fn(fd, argc, argv);
            pthread_mutex_unlock(&store_lock);
            return;
        }
    }
    char err[96];
    snprintf(err, sizeof(err), "ERR unknown command '%s'", argv[0]);
    writeError(fd, err);
}

/* ---- per-client thread ------------------------------------------------ */

static void *clientThread(void *arg) {
    int fd = (int)(long)arg;
    conn c;
    connInit(&c, fd);

    for (;;) {
        char **argv = NULL;
        int argc = 0;
        int r = respReadCommand(&c, &argv, &argc);
        if (r <= 0) break;                            /* disconnect/error */
        dispatch(fd, argc, argv);
        respFreeArgv(argv, argc);
    }
    close(fd);
    return NULL;
}

int main(int argc, char **argv) {
    int port = (argc > 1) ? atoi(argv[1]) : DEFAULT_PORT;

    store = dictCreate();
    if (!store) { fprintf(stderr, "out of memory\n"); return 1; }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    if (listen(srv, 64) < 0) { perror("listen"); return 1; }

    printf("Redic listening on port %d\n", port);

    for (;;) {
        int client = accept(srv, NULL, NULL);
        if (client < 0) continue;
        pthread_t tid;
        /* Detach so the OS reclaims the thread automatically on exit. */
        if (pthread_create(&tid, NULL, clientThread, (void *)(long)client) == 0)
            pthread_detach(tid);
        else
            close(client);
    }
}
