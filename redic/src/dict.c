/* dict.c - implementation of the chaining hash table declared in dict.h. */
#include "dict.h"
#include <stdlib.h>
#include <string.h>

#define DICT_INITIAL_BUCKETS 16

/* FNV-1a: a small, fast, well-distributed string hash. */
static unsigned long fnv1a(const char *s) {
    unsigned long h = 1469598103934665603UL;   /* FNV offset basis */
    while (*s) {
        h ^= (unsigned char)(*s++);
        h *= 1099511628211UL;                   /* FNV prime        */
    }
    return h;
}

dict *dictCreate(void) {
    dict *d = malloc(sizeof(*d));
    if (!d) return NULL;
    d->size = DICT_INITIAL_BUCKETS;
    d->count = 0;
    d->buckets = calloc(d->size, sizeof(dictEntry *));
    if (!d->buckets) { free(d); return NULL; }
    return d;
}

static void freeEntry(dictEntry *e) {
    free(e->key);
    free(e->val);
    free(e);
}

void dictClear(dict *d) {
    for (size_t i = 0; i < d->size; i++) {
        dictEntry *e = d->buckets[i];
        while (e) {
            dictEntry *next = e->next;
            freeEntry(e);
            e = next;
        }
        d->buckets[i] = NULL;
    }
    d->count = 0;
}

void dictFree(dict *d) {
    if (!d) return;
    dictClear(d);
    free(d->buckets);
    free(d);
}

dictEntry *dictFind(dict *d, const char *key) {
    size_t idx = fnv1a(key) % d->size;
    for (dictEntry *e = d->buckets[idx]; e; e = e->next)
        if (strcmp(e->key, key) == 0) return e;
    return NULL;
}

/* Double the bucket array and re-link every entry into its new slot.
 * Called when the load factor crosses 1.0. */
static void dictGrow(dict *d) {
    size_t newSize = d->size * 2;
    dictEntry **newBuckets = calloc(newSize, sizeof(dictEntry *));
    if (!newBuckets) return;                 /* grow is best-effort */

    for (size_t i = 0; i < d->size; i++) {
        dictEntry *e = d->buckets[i];
        while (e) {
            dictEntry *next = e->next;       /* save: we relink e   */
            size_t idx = fnv1a(e->key) % newSize;
            e->next = newBuckets[idx];       /* push onto new chain */
            newBuckets[idx] = e;
            e = next;
        }
    }
    free(d->buckets);
    d->buckets = newBuckets;
    d->size = newSize;
}

int dictSet(dict *d, const char *key, const char *val) {
    dictEntry *e = dictFind(d, key);
    if (e) {                                 /* overwrite existing  */
        char *copy = strdup(val);
        if (!copy) return 0;
        free(e->val);
        e->val = copy;
        e->expire_at = 0;                    /* SET clears any TTL  */
        return 0;
    }

    if ((double)(d->count + 1) / d->size > 1.0) dictGrow(d);

    e = malloc(sizeof(*e));
    if (!e) return 0;
    e->key = strdup(key);
    e->val = strdup(val);
    e->expire_at = 0;
    if (!e->key || !e->val) { freeEntry(e); return 0; }

    size_t idx = fnv1a(key) % d->size;
    e->next = d->buckets[idx];
    d->buckets[idx] = e;
    d->count++;
    return 1;
}

int dictDelete(dict *d, const char *key) {
    size_t idx = fnv1a(key) % d->size;
    dictEntry *prev = NULL, *e = d->buckets[idx];
    while (e) {
        if (strcmp(e->key, key) == 0) {
            if (prev) prev->next = e->next;
            else d->buckets[idx] = e->next;
            freeEntry(e);
            d->count--;
            return 1;
        }
        prev = e;
        e = e->next;
    }
    return 0;
}

size_t dictCount(dict *d) { return d->count; }
