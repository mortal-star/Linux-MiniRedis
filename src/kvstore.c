#include "kvstore.h"

/*
 * TODO(Lab 1): Implement dynamic hash table (separate chaining + auto-rehash)
 * supporting kv_set, kv_get, kv_delete, kv_count, kv_foreach, and kv_free.
 */

int kv_set(const char *key, const char *value) {
    (void)key;
    (void)value;
    return KV_ERR_INVALID;
}

int kv_get(const char *key, char *value, size_t size) {
    (void)key;
    (void)value;
    (void)size;
    return KV_ERR_NOT_FOUND;
}

int kv_delete(const char *key) {
    (void)key;
    return KV_ERR_NOT_FOUND;
}

size_t kv_count(void) {
    return 0;
}

int kv_foreach(kv_iter_cb cb, void *ctx) {
    (void)cb;
    (void)ctx;
    return KV_OK;
}

void kv_free(void) {
}
