#ifndef MINIREDIS_PERSISTENCE_H
#define MINIREDIS_PERSISTENCE_H

#include <sys/types.h>

/* Default persistence file paths */
#define MINIREDIS_DEFAULT_RDB "data/dump.rdb"
#define MINIREDIS_DEFAULT_AOF "data/appendonly.aof"

/* Return codes */
#define PERSIST_OK            0
#define PERSIST_ERR_IO       -1
#define PERSIST_ERR_FORMAT   -2
#define PERSIST_ERR_CHECKSUM -3
#define PERSIST_ERR_BUSY     -4

/* Save current database snapshot atomically (write .tmp then rename). */
int kv_save(const char *filename);

/* Load database snapshot from `filename`. Missing file is treated as empty DB (returns 0). */
int kv_load(const char *filename);

/* Trigger background snapshot using fork() + COW. Stores child PID if out_pid != NULL. */
int kv_bgsave(const char *filename, pid_t *out_pid);

/* Non-blocking reap of finished background snapshot child process (waitpid WNOHANG). */
int kv_reap_bgsave(int *out_exit_code);

/* Lab 2 optional: AOF append & replay */
int aof_append_set(const char *filename, const char *key, const char *value);
int aof_append_del(const char *filename, const char *key);
int aof_load(const char *filename);

#endif /* MINIREDIS_PERSISTENCE_H */
