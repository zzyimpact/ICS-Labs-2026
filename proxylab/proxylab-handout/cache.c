/*
 * cache.c - Thread-safe in-memory HTTP object cache with LRU eviction
 *
 * Uses a pthread readers-writers lock (pthread_rwlock_t) so multiple threads
 * can read from the cache simultaneously without mutual exclusion, while
 * writers acquire an exclusive write lock. LRU timestamps are maintained with
 * atomic operations so readers can update recency without taking a write lock.
 *
 * name: <REDACTED>
 * student-id: <REDACTED>
 */
#include "cache.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CACHE_BUCKETS 257

typedef struct cache_entry {
    char *key;
    char *data;
    size_t size;
    uint64_t last_used; /* Accessed atomically for lock-free reader updates */
    struct cache_entry *hash_next;
    struct cache_entry *list_prev;
    struct cache_entry *list_next;
} cache_entry_t;

typedef struct {
    pthread_rwlock_t rwlock;
    cache_entry_t *buckets[CACHE_BUCKETS];
    cache_entry_t *head;
    cache_entry_t *tail;
    size_t total_size;
    uint64_t clock; /* Monotonic logical clock accessed atomically */
} proxy_cache_t;

static proxy_cache_t g_cache;

/* FNV-1a 64-bit hash */
static size_t hash_key(const char *key) {
    uint64_t h = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)key;
    while (*p) {
        h ^= (uint64_t)(*p++);
        h *= 1099511628211ULL;
    }
    return (size_t)(h % CACHE_BUCKETS);
}

static void free_entry(cache_entry_t *e) {
    if (!e) {
        return;
    }
    free(e->key);
    free(e->data);
    free(e);
}

/* Remove entry from hash bucket and doubly-linked list. Caller holds wrlock. */
static void unlink_entry_locked(cache_entry_t *e, size_t bucket_idx) {
    cache_entry_t **pp = &g_cache.buckets[bucket_idx];
    while (*pp) {
        if (*pp == e) {
            *pp = e->hash_next;
            break;
        }
        pp = &(*pp)->hash_next;
    }

    if (e->list_prev) {
        e->list_prev->list_next = e->list_next;
    } else {
        g_cache.head = e->list_next;
    }
    if (e->list_next) {
        e->list_next->list_prev = e->list_prev;
    } else {
        g_cache.tail = e->list_prev;
    }

    g_cache.total_size -= e->size;
    free_entry(e);
}

void cache_init(void) {
    memset(&g_cache, 0, sizeof(g_cache));
    pthread_rwlock_init(&g_cache.rwlock, NULL);
}

void cache_destroy(void) {
    pthread_rwlock_wrlock(&g_cache.rwlock);
    cache_entry_t *cur = g_cache.head;
    while (cur) {
        cache_entry_t *next = cur->list_next;
        free_entry(cur);
        cur = next;
    }
    memset(g_cache.buckets, 0, sizeof(g_cache.buckets));
    g_cache.head = NULL;
    g_cache.tail = NULL;
    g_cache.total_size = 0;
    pthread_rwlock_unlock(&g_cache.rwlock);
    pthread_rwlock_destroy(&g_cache.rwlock);
}

int cache_get(const char *key, char *buf, size_t buf_cap, size_t *out_size) {
    if (!key || !buf || !out_size) {
        return 0;
    }

    size_t idx = hash_key(key);
    pthread_rwlock_rdlock(&g_cache.rwlock);

    cache_entry_t *e = g_cache.buckets[idx];
    while (e) {
        if (strcmp(e->key, key) == 0) {
            if (e->size > buf_cap) {
                pthread_rwlock_unlock(&g_cache.rwlock);
                return 0;
            }
            uint64_t ts = __atomic_add_fetch(&g_cache.clock, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&e->last_used, ts, __ATOMIC_RELAXED);
            memcpy(buf, e->data, e->size);
            *out_size = e->size;
            pthread_rwlock_unlock(&g_cache.rwlock);
            return 1;
        }
        e = e->hash_next;
    }

    pthread_rwlock_unlock(&g_cache.rwlock);
    return 0;
}

void cache_put(const char *key, const char *data, size_t size) {
    if (!key || !data || size == 0 || size > MAX_OBJECT_SIZE) {
        return;
    }

    /* Allocate and copy outside the write lock to keep critical section short */
    cache_entry_t *new_entry = (cache_entry_t *)calloc(1, sizeof(cache_entry_t));
    if (!new_entry) {
        return;
    }
    size_t key_len = strlen(key);
    new_entry->key = (char *)malloc(key_len + 1);
    new_entry->data = (char *)malloc(size);
    if (!new_entry->key || !new_entry->data) {
        free_entry(new_entry);
        return;
    }
    memcpy(new_entry->key, key, key_len + 1);
    memcpy(new_entry->data, data, size);
    new_entry->size = size;

    size_t idx = hash_key(key);
    pthread_rwlock_wrlock(&g_cache.rwlock);

    /* If key already exists, remove the stale entry first */
    cache_entry_t *existing = g_cache.buckets[idx];
    while (existing) {
        if (strcmp(existing->key, key) == 0) {
            unlink_entry_locked(existing, idx);
            break;
        }
        existing = existing->hash_next;
    }

    /* Evict least-recently-used entries until there is room */
    while (g_cache.total_size + size > MAX_CACHE_SIZE && g_cache.head != NULL) {
        cache_entry_t *victim = g_cache.head;
        uint64_t min_ts = __atomic_load_n(&victim->last_used, __ATOMIC_RELAXED);
        for (cache_entry_t *cur = g_cache.head->list_next; cur != NULL; cur = cur->list_next) {
            uint64_t cur_ts = __atomic_load_n(&cur->last_used, __ATOMIC_RELAXED);
            if (cur_ts < min_ts) {
                min_ts = cur_ts;
                victim = cur;
            }
        }
        size_t victim_idx = hash_key(victim->key);
        unlink_entry_locked(victim, victim_idx);
    }

    /* Insert new entry */
    uint64_t ts = __atomic_add_fetch(&g_cache.clock, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&new_entry->last_used, ts, __ATOMIC_RELAXED);

    new_entry->hash_next = g_cache.buckets[idx];
    g_cache.buckets[idx] = new_entry;

    new_entry->list_prev = NULL;
    new_entry->list_next = g_cache.head;
    if (g_cache.head) {
        g_cache.head->list_prev = new_entry;
    } else {
        g_cache.tail = new_entry;
    }
    g_cache.head = new_entry;
    g_cache.total_size += size;

    pthread_rwlock_unlock(&g_cache.rwlock);
}
