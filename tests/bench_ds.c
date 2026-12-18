#define _POSIX_C_SOURCE 200809L

#include "kvstore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct ListNode {
    char *key;
    char *value;
    struct ListNode *next;
} ListNode;

static ListNode *g_list_head = NULL;

static char *bench_strdup(const char *s) {
    size_t len = strlen(s);
    char *p = (char *)malloc(len + 1);
    if (p) {
        memcpy(p, s, len + 1);
    }
    return p;
}

static int list_set(const char *key, const char *value) {
    for (ListNode *cur = g_list_head; cur != NULL; cur = cur->next) {
        if (strcmp(cur->key, key) == 0) {
            char *nv = bench_strdup(value);
            if (!nv) return -1;
            free(cur->value);
            cur->value = nv;
            return 0;
        }
    }
    ListNode *node = (ListNode *)malloc(sizeof(ListNode));
    char *nk = bench_strdup(key);
    char *nv = bench_strdup(value);
    if (!node || !nk || !nv) {
        free(node);
        free(nk);
        free(nv);
        return -1;
    }
    node->key = nk;
    node->value = nv;
    node->next = g_list_head;
    g_list_head = node;
    return 0;
}

static int list_get(const char *key, char *buf, size_t size) {
    for (ListNode *cur = g_list_head; cur != NULL; cur = cur->next) {
        if (strcmp(cur->key, key) == 0) {
            size_t len = strlen(cur->value);
            if (len >= size) return -1;
            memcpy(buf, cur->value, len + 1);
            return 0;
        }
    }
    return -1;
}

static void list_free(void) {
    ListNode *cur = g_list_head;
    while (cur != NULL) {
        ListNode *next = cur->next;
        free(cur->key);
        free(cur->value);
        free(cur);
        cur = next;
    }
    g_list_head = NULL;
}

static double elapsed_ms(struct timespec start, struct timespec end) {
    return (double)(end.tv_sec - start.tv_sec) * 1000.0 +
           (double)(end.tv_nsec - start.tv_nsec) / 1e6;
}

static void run_case(size_t n) {
    char key[64];
    char val[64];
    char out[64];
    struct timespec t0, t1;

    /* 1. Linked List benchmark */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (size_t i = 0; i < n; ++i) {
        snprintf(key, sizeof(key), "key_%06zu", i);
        snprintf(val, sizeof(val), "val_%06zu", i);
        list_set(key, val);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double list_insert_ms = elapsed_ms(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (size_t i = 0; i < n; ++i) {
        snprintf(key, sizeof(key), "key_%06zu", (i * 2654435761UL) % n);
        if (list_get(key, out, sizeof(out)) != 0) {
            fprintf(stderr, "list_get mismatch on %s\n", key);
            exit(1);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double list_lookup_ms = elapsed_ms(t0, t1);
    list_free();

    /* 2. Dynamic Hash Table (kvstore.c) benchmark */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (size_t i = 0; i < n; ++i) {
        snprintf(key, sizeof(key), "key_%06zu", i);
        snprintf(val, sizeof(val), "val_%06zu", i);
        if (kv_set(key, val) != KV_OK) {
            fprintf(stderr, "kv_set failed on %s\n", key);
            exit(1);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double hash_insert_ms = elapsed_ms(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (size_t i = 0; i < n; ++i) {
        snprintf(key, sizeof(key), "key_%06zu", (i * 2654435761UL) % n);
        if (kv_get(key, out, sizeof(out)) != KV_OK) {
            fprintf(stderr, "kv_get mismatch on %s\n", key);
            exit(1);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double hash_lookup_ms = elapsed_ms(t0, t1);
    kv_free();

    double speedup = hash_lookup_ms > 0.0001 ? list_lookup_ms / hash_lookup_ms : 0.0;
    printf("| %7zu | %14.3f | %14.3f | %14.3f | %14.3f | %8.1fx |\n",
           n, list_insert_ms, hash_insert_ms, list_lookup_ms, hash_lookup_ms, speedup);
}

int main(void) {
    const size_t sizes[] = {500, 2000, 10000, 30000};
    printf("MiniRedis Lab 1 Benchmark: Singly Linked List O(n) vs Dynamic Hash Table O(1)\n\n");
    printf("|    N    | List Insert ms | Hash Insert ms | List Lookup ms | Hash Lookup ms |  Speedup  |\n");
    printf("|---------|----------------|----------------|----------------|----------------|-----------|\n");
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        run_case(sizes[i]);
    }
    return 0;
}
