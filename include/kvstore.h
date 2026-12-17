#ifndef MINIREDIS_KVSTORE_H
#define MINIREDIS_KVSTORE_H

#include <stddef.h>

/* Return status codes for KV store operations */
#define KV_OK             0
#define KV_ERR_NOT_FOUND -1
#define KV_ERR_INVALID   -2
#define KV_ERR_NOMEM     -3
#define KV_ERR_BUF_SMALL -4

/* Callback type for iterating over all key-value entries without exposing internals */
typedef int (*kv_iter_cb)(const char *key, const char *value, void *ctx);

/*
 * Insert a new key-value pair or update an existing key's value.
 * Returns KV_OK on success, or a negative KV_ERR_* code on failure.
 */
int kv_set(const char *key, const char *value);

/*
 * Look up key and copy its value into caller-provided buffer `value` (up to `size` bytes,
 * always NUL-terminated when size > 0).
 * Returns KV_OK if found, KV_ERR_NOT_FOUND if absent, or another negative error code.
 */
int kv_get(const char *key, char *value, size_t size);

/*
 * Delete an existing key (Lab 1 optional).
 * Returns KV_OK if deleted, KV_ERR_NOT_FOUND if absent.
 */
int kv_delete(const char *key);

/* Return the current number of stored key-value pairs. */
size_t kv_count(void);

/*
 * Iterate over all stored entries and invoke `cb(key, value, ctx)`.
 * Stops early and returns cb's return value if cb returns non-zero.
 */
int kv_foreach(kv_iter_cb cb, void *ctx);

/* Free all dynamically allocated memory owned by the database. */
void kv_free(void);

#endif /* MINIREDIS_KVSTORE_H */
