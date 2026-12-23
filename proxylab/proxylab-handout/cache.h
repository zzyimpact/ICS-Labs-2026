/*
 * cache.h - Thread-safe in-memory HTTP object cache with LRU eviction
 *
 * name: <REDACTED>
 * student-id: <REDACTED>
 */
#ifndef __PROXY_CACHE_H__
#define __PROXY_CACHE_H__

#include <stddef.h>

/* Recommended max cache and object sizes */
#define MAX_CACHE_SIZE 1049000
#define MAX_OBJECT_SIZE 102400

/*
 * Initialize the global proxy cache. Must be called once before use.
 */
void cache_init(void);

/*
 * Destroy the global proxy cache and release all allocated memory.
 */
void cache_destroy(void);

/*
 * Look up an object by canonical key in the cache.
 * Supports concurrent readers via pthread_rwlock_rdlock.
 *
 * Returns 1 on hit (copying up to buf_cap bytes into buf and setting *out_size),
 * or 0 on miss (or if the cached object exceeds buf_cap).
 */
int cache_get(const char *key, char *buf, size_t buf_cap, size_t *out_size);

/*
 * Insert or update an object in the cache, evicting least-recently-used entries
 * as necessary to stay within MAX_CACHE_SIZE. Objects with size == 0 or
 * size > MAX_OBJECT_SIZE are ignored.
 */
void cache_put(const char *key, const char *data, size_t size);

#endif /* __PROXY_CACHE_H__ */
