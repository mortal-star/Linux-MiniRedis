#include "kvstore.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define KV_INIT_CAPACITY 16

typedef struct KVNode {
    char *key;
    char *value;
    struct KVNode *next;
} KVNode;

typedef struct {
    KVNode **buckets;
    size_t capacity;
    size_t count;
} KVTable;

static KVTable g_db = {NULL, 0, 0};

/* FNV-1a 64-bit hash for string keys */
static uint64_t hash_key(const char *key) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)key; *p != '\0'; ++p) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    return h;
}

/* Portable C11 string duplication helper */
static char *dup_cstr(const char *s) {
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len + 1);
    return copy;
}

static int kv_init_if_needed(void) {
    if (g_db.buckets != NULL) {
        return KV_OK;
    }
    g_db.buckets = (KVNode **)calloc(KV_INIT_CAPACITY, sizeof(KVNode *));
    if (g_db.buckets == NULL) {
        return KV_ERR_NOMEM;
    }
    g_db.capacity = KV_INIT_CAPACITY;
    g_db.count = 0;
    return KV_OK;
}

static int kv_rehash(size_t new_capacity) {
    KVNode **new_buckets = (KVNode **)calloc(new_capacity, sizeof(KVNode *));
    if (new_buckets == NULL) {
        return KV_ERR_NOMEM;
    }

    for (size_t i = 0; i < g_db.capacity; ++i) {
        KVNode *node = g_db.buckets[i];
        while (node != NULL) {
            KVNode *next = node->next;
            size_t idx = (size_t)(hash_key(node->key) % new_capacity);
            node->next = new_buckets[idx];
            new_buckets[idx] = node;
            node = next;
        }
    }

    free(g_db.buckets);
    g_db.buckets = new_buckets;
    g_db.capacity = new_capacity;
    return KV_OK;
}

int kv_set(const char *key, const char *value) {
    if (key == NULL || value == NULL || key[0] == '\0' || value[0] == '\0') {
        return KV_ERR_INVALID;
    }

    if (kv_init_if_needed() != KV_OK) {
        return KV_ERR_NOMEM;
    }

    size_t idx = (size_t)(hash_key(key) % g_db.capacity);
    for (KVNode *cur = g_db.buckets[idx]; cur != NULL; cur = cur->next) {
        if (strcmp(cur->key, key) == 0) {
            /* Allocate replacement first so old value survives on OOM */
            char *new_val = dup_cstr(value);
            if (new_val == NULL) {
                return KV_ERR_NOMEM;
            }
            free(cur->value);
            cur->value = new_val;
            return KV_OK;
        }
    }

    /* Expand when load factor exceeds 0.75 */
    if ((g_db.count + 1) * 4 > g_db.capacity * 3) {
        if (kv_rehash(g_db.capacity * 2) == KV_OK) {
            idx = (size_t)(hash_key(key) % g_db.capacity);
        }
    }

    KVNode *node = (KVNode *)malloc(sizeof(KVNode));
    char *kcopy = dup_cstr(key);
    char *vcopy = dup_cstr(value);
    if (node == NULL || kcopy == NULL || vcopy == NULL) {
        free(node);
        free(kcopy);
        free(vcopy);
        return KV_ERR_NOMEM;
    }

    node->key = kcopy;
    node->value = vcopy;
    node->next = g_db.buckets[idx];
    g_db.buckets[idx] = node;
    g_db.count++;
    return KV_OK;
}

int kv_get(const char *key, char *value, size_t size) {
    if (key == NULL || key[0] == '\0' || value == NULL || size == 0) {
        return KV_ERR_INVALID;
    }

    if (g_db.buckets == NULL || g_db.count == 0) {
        value[0] = '\0';
        return KV_ERR_NOT_FOUND;
    }

    size_t idx = (size_t)(hash_key(key) % g_db.capacity);
    for (KVNode *cur = g_db.buckets[idx]; cur != NULL; cur = cur->next) {
        if (strcmp(cur->key, key) == 0) {
            size_t len = strlen(cur->value);
            if (len >= size) {
                memcpy(value, cur->value, size - 1);
                value[size - 1] = '\0';
                return KV_ERR_BUF_SMALL;
            }
            memcpy(value, cur->value, len + 1);
            return KV_OK;
        }
    }

    value[0] = '\0';
    return KV_ERR_NOT_FOUND;
}

int kv_delete(const char *key) {
    if (key == NULL || key[0] == '\0') {
        return KV_ERR_INVALID;
    }

    if (g_db.buckets == NULL || g_db.count == 0) {
        return KV_ERR_NOT_FOUND;
    }

    size_t idx = (size_t)(hash_key(key) % g_db.capacity);
    KVNode *prev = NULL;
    KVNode *cur = g_db.buckets[idx];
    while (cur != NULL) {
        if (strcmp(cur->key, key) == 0) {
            if (prev == NULL) {
                g_db.buckets[idx] = cur->next;
            } else {
                prev->next = cur->next;
            }
            free(cur->key);
            free(cur->value);
            free(cur);
            g_db.count--;
            return KV_OK;
        }
        prev = cur;
        cur = cur->next;
    }

    return KV_ERR_NOT_FOUND;
}

size_t kv_count(void) {
    return g_db.count;
}

int kv_foreach(kv_iter_cb cb, void *ctx) {
    if (cb == NULL) {
        return KV_ERR_INVALID;
    }

    for (size_t i = 0; i < g_db.capacity; ++i) {
        KVNode *cur = g_db.buckets[i];
        while (cur != NULL) {
            KVNode *next = cur->next;
            int rc = cb(cur->key, cur->value, ctx);
            if (rc != 0) {
                return rc;
            }
            cur = next;
        }
    }
    return KV_OK;
}

void kv_free(void) {
    if (g_db.buckets == NULL) {
        return;
    }

    for (size_t i = 0; i < g_db.capacity; ++i) {
        KVNode *cur = g_db.buckets[i];
        while (cur != NULL) {
            KVNode *next = cur->next;
            free(cur->key);
            free(cur->value);
            free(cur);
            cur = next;
        }
    }

    free(g_db.buckets);
    g_db.buckets = NULL;
    g_db.capacity = 0;
    g_db.count = 0;
}
