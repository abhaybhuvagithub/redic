/* resp.h - RESP (REdis Serialization Protocol) reader and writer.
 *
 * Redic speaks RESP2, the wire protocol used by real Redis clients
 * (redis-cli, library drivers, etc.). A client request is normally an
 * array of bulk strings, e.g. SET foo bar arrives as:
 *
 *     *3\r\n $3\r\n SET\r\n $3\r\n foo\r\n $3\r\n bar\r\n
 *
 * For convenience we also accept "inline" commands (a plain line of
 * space-separated words) so you can test by hand with telnet/nc.
 *
 * Replies are written back using the five RESP types:
 *     +OK\r\n              simple string
 *     -ERR message\r\n     error
 *     :42\r\n              integer
 *     $3\r\nbar\r\n        bulk string   ($-1\r\n = nil)
 *     *2\r\n...            array
 */
#ifndef REDIC_RESP_H
#define REDIC_RESP_H

#include <stddef.h>

#define RESP_READ_BUF 4096

/* A buffered reader wrapped around a client socket fd. Buffering lets us
 * parse the protocol without one read() syscall per byte. */
typedef struct conn {
    int fd;
    char buf[RESP_READ_BUF];
    size_t pos;   /* next unread byte in buf */
    size_t len;   /* bytes currently in buf  */
} conn;

void connInit(conn *c, int fd);

/* Parse one full command into argv/argc. Each argv[i] is heap-allocated
 * and must be freed with respFreeArgv. Returns:
 *    1  success (a command was read)
 *    0  client closed the connection cleanly
 *   -1  protocol or I/O error
 */
int respReadCommand(conn *c, char ***argv_out, int *argc_out);
void respFreeArgv(char **argv, int argc);

/* Reply writers - each returns 0 on success, -1 on write error. */
int writeSimpleString(int fd, const char *s);
int writeError(int fd, const char *msg);
int writeInteger(int fd, long long n);
int writeBulkString(int fd, const char *s);          /* counted, binary-safe-ish */
int writeBulkStringLen(int fd, const char *s, size_t len);
int writeNullBulk(int fd);                            /* $-1\r\n  */
int writeArrayHeader(int fd, long n);                 /* *n\r\n   */

#endif /* REDIC_RESP_H */
