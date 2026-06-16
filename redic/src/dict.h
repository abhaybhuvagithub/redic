/* dict.h - A from-scratch chaining hash table for Redic.
 *
 * This is the core key-value store. Keys and string values are owned
 * (heap-allocated) copies. Each entry can carry an optional expiry
 * timestamp (milliseconds since the Unix epoch); 0 means "no expiry".
 *
 * The table grows automatically (doubling the bucket count) once the
 * load factor exceeds 1.0, keeping average lookups O(1).
 */
#ifndef REDIC_DICT_H
#define REDIC_DICT_H

#include <stddef.h>

/* A single key/value pair, linked into a bucket's chain. */
typedef struct dictEntry {
    char *key;                 /* owned copy of the key string            */
    char *val;                 /* owned copy of the value string          */
    long long expire_at;       /* ms since epoch; 0 = persistent          */
    struct dictEntry *next;    /* next entry in the same bucket           */
} dictEntry;

/* The hash table itself. */
typedef struct dict {
    dictEntry **buckets;       /* array of bucket-chain heads             */
    size_t size;               /* number of buckets                       */
    size_t count;              /* number of stored entries                */
} dict;

dict *dictCreate(void);
void  dictFree(dict *d);

/* Look up an entry by key. Returns NULL if absent. Does NOT consider
 * expiry - the caller decides how to treat an expired entry. */
dictEntry *dictFind(dict *d, const char *key);

/* Insert or replace a key with a fresh value. Replacing a key resets
 * its expiry to 0 (matching Redis SET semantics). Returns 1 on a brand
 * new key, 0 when an existing key was overwritten. */
int dictSet(dict *d, const char *key, const char *val);

/* Delete a key. Returns 1 if a key was removed, 0 if it was absent. */
int dictDelete(dict *d, const char *key);

/* Remove every entry but keep the table allocated (FLUSHDB). */
void dictClear(dict *d);

size_t dictCount(dict *d);

#endif /* REDIC_DICT_H */
