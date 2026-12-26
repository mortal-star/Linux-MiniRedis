#include "protocol.h"
#include "kvstore.h"
#include "persistence.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PROTO_MAX_KEY 1024
#define PROTO_STACK_VAL 4096

static protocol_stats_cb g_stats_cb = NULL;

void protocol_set_stats_cb(protocol_stats_cb cb) {
    g_stats_cb = cb;
}

static const char *skip_ws(const char *p) {
    while (*p != '\0' && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        ++p;
    }
    return p;
}

static const char *read_token(const char *p, char *out, size_t out_size, int *truncated) {
    size_t n = 0;
    *truncated = 0;
    p = skip_ws(p);
    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (n + 1 < out_size) {
            out[n++] = *p;
        } else {
            *truncated = 1;
        }
        ++p;
    }
    out[n] = '\0';
    return p;
}

static int execute_line(const char *line, char *resp_buf, size_t resp_size, int network) {
    if (resp_buf == NULL || resp_size == 0) {
        return PROTO_ERROR;
    }
    resp_buf[0] = '\0';

    if (line == NULL) {
        snprintf(resp_buf, resp_size, "ERR invalid input\n");
        return PROTO_ERROR;
    }

    const char *p = skip_ws(line);
    if (*p == '\0') {
        if (network) {
            snprintf(resp_buf, resp_size, "ERR empty request\n");
            return PROTO_ERROR;
        }
        return PROTO_CONTINUE;
    }

    char cmd[32];
    int cmd_trunc = 0;
    p = read_token(p, cmd, sizeof(cmd), &cmd_trunc);
    if (cmd_trunc) {
        snprintf(resp_buf, resp_size, "ERR unknown command\n");
        return PROTO_ERROR;
    }

    if (strcasecmp(cmd, "SET") == 0) {
        char key[PROTO_MAX_KEY];
        int key_trunc = 0;
        p = read_token(p, key, sizeof(key), &key_trunc);
        if (key[0] == '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for 'SET' command\n");
            return PROTO_ERROR;
        }
        if (key_trunc) {
            snprintf(resp_buf, resp_size, "ERR key too long\n");
            return PROTO_ERROR;
        }

        /* Only the local CLI accepts a multi-word value (Lab 1 extension). */
        const char *val_start = skip_ws(p);
        if (*val_start == '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for 'SET' command\n");
            return PROTO_ERROR;
        }

        const char *val_end = val_start + strlen(val_start);
        while (val_end > val_start &&
               (val_end[-1] == ' ' || val_end[-1] == '\t' ||
                val_end[-1] == '\r' || val_end[-1] == '\n')) {
            --val_end;
        }

        size_t val_len = (size_t)(val_end - val_start);
        if (val_len == 0 || (network && memchr(val_start, ' ', val_len))) {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for 'SET' command\n");
            return PROTO_ERROR;
        }

        char stack_val[PROTO_STACK_VAL];
        char *val = stack_val;
        if (val_len >= sizeof(stack_val)) {
            val = (char *)malloc(val_len + 1);
            if (val == NULL) {
                snprintf(resp_buf, resp_size, "ERR out of memory\n");
                return PROTO_ERROR;
            }
        }
        memcpy(val, val_start, val_len);
        val[val_len] = '\0';

        int rc = kv_set(key, val);
        if (rc == KV_OK) {
            persistence_note_write();
            if (persistence_is_aof_enabled()) {
                if (aof_append_set(persistence_get_aof_path(), key, val) != PERSIST_OK) {
                    if (val != stack_val) free(val);
                    snprintf(resp_buf, resp_size, "ERR SET applied in memory but AOF append failed\n");
                    return PROTO_ERROR;
                }
            }
        }
        if (val != stack_val) {
            free(val);
        }

        if (rc == KV_OK) {
            snprintf(resp_buf, resp_size, "OK\n");
        } else if (rc == KV_ERR_NOMEM) {
            snprintf(resp_buf, resp_size, "ERR out of memory\n");
        } else {
            snprintf(resp_buf, resp_size, "ERR set failed\n");
        }
        return rc == KV_OK ? PROTO_CONTINUE : PROTO_ERROR;
    }

    if (strcasecmp(cmd, "GET") == 0) {
        char key[PROTO_MAX_KEY];
        int key_trunc = 0;
        p = read_token(p, key, sizeof(key), &key_trunc);
        if (key[0] == '\0' || *skip_ws(p) != '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for 'GET' command\n");
            return PROTO_ERROR;
        }
        if (key_trunc) {
            snprintf(resp_buf, resp_size, "ERR key too long\n");
            return PROTO_ERROR;
        }

        char val_buf[8192];
        int rc = kv_get(key, val_buf, sizeof(val_buf));
        if (rc == KV_OK) {
            int written = snprintf(resp_buf, resp_size, "%s\n", val_buf);
            if (written < 0 || (size_t)written >= resp_size) {
                snprintf(resp_buf, resp_size, "ERR value too large for response\n");
                return PROTO_ERROR;
            }
        } else if (rc == KV_ERR_NOT_FOUND) {
            snprintf(resp_buf, resp_size, "(nil)\n");
        } else if (rc == KV_ERR_BUF_SMALL) {
            snprintf(resp_buf, resp_size, "ERR value too large\n");
        } else {
            snprintf(resp_buf, resp_size, "ERR get failed\n");
        }
        return rc == KV_OK || rc == KV_ERR_NOT_FOUND ? PROTO_CONTINUE : PROTO_ERROR;
    }

    if (strcasecmp(cmd, "DEL") == 0) {
        char key[PROTO_MAX_KEY];
        int key_trunc = 0;
        p = read_token(p, key, sizeof(key), &key_trunc);
        if (key[0] == '\0' || *skip_ws(p) != '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for 'DEL' command\n");
            return PROTO_ERROR;
        }
        if (key_trunc) {
            snprintf(resp_buf, resp_size, "ERR key too long\n");
            return PROTO_ERROR;
        }

        int rc = kv_delete(key);
        if (rc == KV_OK) {
            persistence_note_write();
            if (persistence_is_aof_enabled()) {
                if (aof_append_del(persistence_get_aof_path(), key) != PERSIST_OK) {
                    snprintf(resp_buf, resp_size, "ERR DEL applied in memory but AOF append failed\n");
                    return PROTO_ERROR;
                }
            }
            snprintf(resp_buf, resp_size, "OK\n");
        } else if (rc == KV_ERR_NOT_FOUND) {
            snprintf(resp_buf, resp_size, "(nil)\n");
        } else {
            snprintf(resp_buf, resp_size, "ERR delete failed\n");
        }
        return rc == KV_OK || rc == KV_ERR_NOT_FOUND ? PROTO_CONTINUE : PROTO_ERROR;
    }

    if (strcasecmp(cmd, "SAVE") == 0 || strcasecmp(cmd, "BGSAVE") == 0) {
        if (*skip_ws(p) != '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for '%s' command\n", cmd);
            return PROTO_ERROR;
        }
        pid_t child_pid = -1;
        int rc = kv_bgsave(persistence_get_rdb_path(), &child_pid);
        if (rc == PERSIST_OK) {
            snprintf(resp_buf, resp_size, "Background saving started (pid=%ld)\n", (long)child_pid);
        } else if (rc == PERSIST_ERR_BUSY) {
            snprintf(resp_buf, resp_size, "ERR background save already in progress\n");
        } else {
            snprintf(resp_buf, resp_size, "ERR background save failed\n");
        }
        return rc == PERSIST_OK ? PROTO_CONTINUE : PROTO_ERROR;
    }

    if (strcasecmp(cmd, "STATS") == 0) {
        if (*skip_ws(p) != '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for 'STATS' command\n");
            return PROTO_ERROR;
        }
        if (g_stats_cb != NULL) {
            g_stats_cb(resp_buf, resp_size);
        } else {
            snprintf(resp_buf, resp_size, "keys=%zu\n", kv_count());
        }
        return PROTO_CONTINUE;
    }

    if (strcasecmp(cmd, "EXIT") == 0 || strcasecmp(cmd, "QUIT") == 0) {
        if (*skip_ws(p) != '\0') {
            snprintf(resp_buf, resp_size, "ERR wrong number of arguments for '%s' command\n", cmd);
            return PROTO_ERROR;
        }
        snprintf(resp_buf, resp_size, "Bye!\n");
        return PROTO_EXIT;
    }

    snprintf(resp_buf, resp_size, "ERR unknown command\n");
    return PROTO_ERROR;
}

int protocol_execute_line(const char *line, char *resp_buf, size_t resp_size) {
    return execute_line(line, resp_buf, resp_size, 0);
}

int protocol_execute_request(char *line, size_t len, char *resp_buf, size_t resp_size) {
    if (len && line[len - 1] == '\r') {
        line[--len] = '\0';
    }
    /* Check raw bytes before C string parsing can hide part of a frame. */
    if (memchr(line, '\0', len) || strpbrk(line, "\t\r\n")) {
        snprintf(resp_buf, resp_size, "ERR invalid request\n");
        return PROTO_ERROR;
    }
    return execute_line(line, resp_buf, resp_size, 1);
}
