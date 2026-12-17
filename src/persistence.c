#include "persistence.h"
#include "kvstore.h"

/*
 * TODO(Lab 2): Implement Linux file I/O (open/read/write/close with short I/O loops),
 * binary RDB snapshot format with CRC32 checksum, atomic temp-file + rename(),
 * fork() + COW background save + waitpid() reaping, and AOF append/replay.
 */

int kv_save(const char *filename) {
    (void)filename;
    return PERSIST_ERR_IO;
}

int kv_load(const char *filename) {
    (void)filename;
    return PERSIST_OK;
}

int kv_bgsave(const char *filename, pid_t *out_pid) {
    (void)filename;
    (void)out_pid;
    return PERSIST_ERR_IO;
}

int kv_reap_bgsave(int *out_exit_code) {
    (void)out_exit_code;
    return 0;
}

int aof_append_set(const char *filename, const char *key, const char *value) {
    (void)filename;
    (void)key;
    (void)value;
    return PERSIST_OK;
}

int aof_append_del(const char *filename, const char *key) {
    (void)filename;
    (void)key;
    return PERSIST_OK;
}

int aof_load(const char *filename) {
    (void)filename;
    return PERSIST_OK;
}
