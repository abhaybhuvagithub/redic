/* resp.c - implementation of the RESP reader/writer from resp.h. */
#include "resp.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>

void connInit(conn *c, int fd) {
    c->fd = fd;
    c->pos = 0;
    c->len = 0;
}

/* Return the next byte from the buffered stream, refilling from the
 * socket when the buffer is empty. Returns the byte (0-255), or -1 on
 * EOF, or -2 on read error. */
static int connReadByte(conn *c) {
    if (c->pos >= c->len) {                  /* buffer exhausted -> refill */
        ssize_t n = read(c->fd, c->buf, RESP_READ_BUF);
        if (n == 0)  return -1;              /* peer closed                */
        if (n < 0)   return -2;              /* error                      */
        c->len = (size_t)n;
        c->pos = 0;
    }
    return (unsigned char)c->buf[c->pos++];
}

/* Read a CRLF-terminated line into `out` (without the trailing \r\n).
 * Returns the line length, or -1 on EOF/error. A lone \n is tolerated. */
static int connReadLine(conn *c, char *out, size_t cap) {
    size_t i = 0;
    for (;;) {
        int ch = connReadByte(c);
        if (ch < 0) return -1;
        if (ch == '\r') {
            int next = connReadByte(c);      /* consume the \n */
            if (next < 0) return -1;
            break;
        }
        if (ch == '\n') break;               /* tolerate bare \n */
        if (i + 1 < cap) out[i++] = (char)ch;
    }
    out[i] = '\0';
    return (int)i;
}

/* Read exactly `n` bytes into a freshly allocated buffer, then the
 * trailing \r\n that follows a bulk string. Caller frees the result. */
static char *connReadBulk(conn *c, long n) {
    char *s = malloc((size_t)n + 1);
    if (!s) return NULL;
    for (long i = 0; i < n; i++) {
        int ch = connReadByte(c);
        if (ch < 0) { free(s); return NULL; }
        s[i] = (char)ch;
    }
    s[n] = '\0';
    connReadByte(c);                          /* \r */
    connReadByte(c);                          /* \n */
    return s;
}

/* Fallback parser for inline commands like:  SET foo bar
 * Splits the line on whitespace into argv. */
static int parseInline(char *line, char ***argv_out, int *argc_out) {
    int cap = 8, argc = 0;
    char **argv = malloc(sizeof(char *) * cap);
    if (!argv) return -1;

    char *tok = strtok(line, " \t");
    while (tok) {
        if (argc >= cap) {
            cap *= 2;
            char **tmp = realloc(argv, sizeof(char *) * cap);
            if (!tmp) { respFreeArgv(argv, argc); return -1; }
            argv = tmp;
        }
        argv[argc++] = strdup(tok);
        tok = strtok(NULL, " \t");
    }
    if (argc == 0) { free(argv); return 0; }  /* blank line: ignore */
    *argv_out = argv;
    *argc_out = argc;
    return 1;
}

int respReadCommand(conn *c, char ***argv_out, int *argc_out) {
    char line[1024];

    /* Read the first line, which tells us the framing. */
    int n = connReadLine(c, line, sizeof(line));
    if (n < 0) return 0;                       /* treat EOF as clean close */
    if (n == 0) return respReadCommand(c, argv_out, argc_out); /* skip blank */

    if (line[0] != '*') {                      /* inline command path      */
        return parseInline(line, argv_out, argc_out);
    }

    /* Multibulk path: *<count>, then <count> bulk strings. */
    long count = strtol(line + 1, NULL, 10);
    if (count <= 0) return -1;

    char **argv = malloc(sizeof(char *) * count);
    if (!argv) return -1;

    for (long i = 0; i < count; i++) {
        int hl = connReadLine(c, line, sizeof(line));   /* $<len> */
        if (hl < 0 || line[0] != '$') { respFreeArgv(argv, (int)i); return -1; }
        long blen = strtol(line + 1, NULL, 10);
        if (blen < 0) { respFreeArgv(argv, (int)i); return -1; }
        char *s = connReadBulk(c, blen);
        if (!s) { respFreeArgv(argv, (int)i); return -1; }
        argv[i] = s;
    }
    *argv_out = argv;
    *argc_out = (int)count;
    return 1;
}

void respFreeArgv(char **argv, int argc) {
    if (!argv) return;
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
}

/* ---- reply writers ---------------------------------------------------- */

static int writeAll(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

int writeSimpleString(int fd, const char *s) {
    char out[256];
    int n = snprintf(out, sizeof(out), "+%s\r\n", s);
    return writeAll(fd, out, (size_t)n);
}

int writeError(int fd, const char *msg) {
    char out[256];
    int n = snprintf(out, sizeof(out), "-%s\r\n", msg);
    return writeAll(fd, out, (size_t)n);
}

int writeInteger(int fd, long long v) {
    char out[64];
    int n = snprintf(out, sizeof(out), ":%lld\r\n", v);
    return writeAll(fd, out, (size_t)n);
}

int writeBulkStringLen(int fd, const char *s, size_t len) {
    char hdr[32];
    int hn = snprintf(hdr, sizeof(hdr), "$%zu\r\n", len);
    if (writeAll(fd, hdr, (size_t)hn) < 0) return -1;
    if (writeAll(fd, s, len) < 0) return -1;
    return writeAll(fd, "\r\n", 2);
}

int writeBulkString(int fd, const char *s) {
    return writeBulkStringLen(fd, s, strlen(s));
}

int writeNullBulk(int fd) { return writeAll(fd, "$-1\r\n", 5); }

int writeArrayHeader(int fd, long n) {
    char out[32];
    int len = snprintf(out, sizeof(out), "*%ld\r\n", n);
    return writeAll(fd, out, (size_t)len);
}
