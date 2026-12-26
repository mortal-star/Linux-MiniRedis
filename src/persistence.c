#include "persistence.h"
#include "kvstore.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define RDB_MAGIC        "MINIRDB2"
#define RDB_MAGIC_LEN    8
#define RDB_VERSION      1U
#define RDB_WITH_AOF     2U
#define RDB_HEADER_LEN   16
#define RDB_FOOTER_LEN   8
#define RDB_MAX_KEY_LEN  (64U * 1024U)
#define RDB_MAX_VAL_LEN  (16U * 1024U * 1024U)

static char g_rdb_path[512] = MINIREDIS_DEFAULT_RDB;
static char g_aof_path[512] = MINIREDIS_DEFAULT_AOF;
static int g_aof_enabled = 0;
/* Captured by fork together with the keys. v1 snapshots have no checkpoint. */
static uint64_t aof_bytes, incomplete_bytes;
static uint32_t aof_crc;
static pid_t g_bgsave_pid = -1;
static unsigned long g_dirty_changes = 0;
static unsigned long g_snapshot_changes = 0;
static void (*child_cleanup)(void *);
static void *child_context;

void persistence_set_child_cleanup(void (*cleanup)(void *), void *ctx) {
    child_cleanup = cleanup;
    child_context = ctx;
}

void persistence_configure(const char *rdb_path, const char *aof_path, int aof_enabled) {
    if (rdb_path != NULL && rdb_path[0] != '\0') {
        snprintf(g_rdb_path, sizeof(g_rdb_path), "%s", rdb_path);
    }
    if (aof_path != NULL && aof_path[0] != '\0') {
        snprintf(g_aof_path, sizeof(g_aof_path), "%s", aof_path);
    }
    g_aof_enabled = aof_enabled ? 1 : 0;
}

const char *persistence_get_rdb_path(void) {
    return g_rdb_path;
}

const char *persistence_get_aof_path(void) {
    return g_aof_path;
}

int persistence_is_aof_enabled(void) {
    return g_aof_enabled;
}

void persistence_note_write(void) {
    g_dirty_changes++;
}

unsigned long persistence_get_dirty(void) {
    return g_dirty_changes;
}

/* Standard IEEE 802.3 CRC32 (polynomial 0xEDB88320) */
static uint32_t crc32_update(uint32_t crc, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static void put_u32_le(uint8_t *buf, uint32_t val) {
    buf[0] = (uint8_t)(val & 0xFFU);
    buf[1] = (uint8_t)((val >> 8) & 0xFFU);
    buf[2] = (uint8_t)((val >> 16) & 0xFFU);
    buf[3] = (uint8_t)((val >> 24) & 0xFFU);
}

static uint32_t get_u32_le(const uint8_t *buf) {
    return (uint32_t)buf[0] |
           ((uint32_t)buf[1] << 8) |
           ((uint32_t)buf[2] << 16) |
           ((uint32_t)buf[3] << 24);
}

/* Write exact `len` bytes handling short writes and EINTR */
static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, p + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

/* Read exact `len` bytes; returns 0 on success, 1 on clean EOF at offset 0, -1 on error/truncation */
static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return (got == 0) ? 1 : -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static int ensure_parent_dir(const char *filepath) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", filepath);
    char *slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir) {
        return 0;
    }
    *slash = '\0';
    for (char *p = dir + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(dir, 0755) < 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(dir, 0755) < 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

typedef struct {
    int fd;
    uint32_t crc;
    uint64_t bytes_written;
    uint32_t records_written;
} SaveCtx;

static int save_entry_cb(const char *key, const char *value, void *ctx_ptr) {
    SaveCtx *ctx = (SaveCtx *)ctx_ptr;
    size_t klen = strlen(key);
    size_t vlen = strlen(value);
    if (klen > UINT32_MAX || vlen > UINT32_MAX) {
        return -1;
    }

    uint8_t lens[8];
    put_u32_le(lens, (uint32_t)klen);
    put_u32_le(lens + 4, (uint32_t)vlen);

    if (write_all(ctx->fd, lens, sizeof(lens)) < 0 ||
        write_all(ctx->fd, key, klen) < 0 ||
        write_all(ctx->fd, value, vlen) < 0) {
        return -1;
    }

    ctx->crc = crc32_update(ctx->crc, lens, sizeof(lens));
    ctx->crc = crc32_update(ctx->crc, key, klen);
    ctx->crc = crc32_update(ctx->crc, value, vlen);
    ctx->bytes_written += sizeof(lens) + klen + vlen;
    ctx->records_written++;
    return 0;
}

int kv_save(const char *filename) {
    if (filename == NULL || filename[0] == '\0') {
        return PERSIST_ERR_IO;
    }

    if (ensure_parent_dir(filename) < 0) {
        fprintf(stderr, "[RDB] failed to create parent directory for %s: %s\n",
                filename, strerror(errno));
        return PERSIST_ERR_IO;
    }

    char tmp_path[600];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", filename);
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        return PERSIST_ERR_IO;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        fprintf(stderr, "[RDB] open temp file %s failed: %s\n", tmp_path, strerror(errno));
        return PERSIST_ERR_IO;
    }

    size_t total_count = kv_count();
    if (total_count > UINT32_MAX) {
        close(fd);
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    uint8_t header[RDB_HEADER_LEN];
    memcpy(header, RDB_MAGIC, RDB_MAGIC_LEN);
    put_u32_le(header + 8, g_aof_enabled ? RDB_WITH_AOF : RDB_VERSION);
    put_u32_le(header + 12, (uint32_t)total_count);

    if (write_all(fd, header, sizeof(header)) < 0) {
        fprintf(stderr, "[RDB] write header to %s failed: %s\n", tmp_path, strerror(errno));
        close(fd);
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    SaveCtx ctx;
    ctx.fd = fd;
    ctx.crc = crc32_update(0U, header, sizeof(header));
    ctx.bytes_written = sizeof(header);
    ctx.records_written = 0;
    if (g_aof_enabled) {
        uint8_t checkpoint[12];
        put_u32_le(checkpoint, (uint32_t)aof_bytes);
        put_u32_le(checkpoint + 4, (uint32_t)(aof_bytes >> 32));
        put_u32_le(checkpoint + 8, aof_crc);
        if (write_all(fd, checkpoint, sizeof(checkpoint)) < 0) {
            close(fd);
            unlink(tmp_path);
            return PERSIST_ERR_IO;
        }
        ctx.crc = crc32_update(ctx.crc, checkpoint, sizeof(checkpoint));
        ctx.bytes_written += sizeof(checkpoint);
    }

    if (kv_foreach(save_entry_cb, &ctx) != 0 || ctx.records_written != (uint32_t)total_count) {
        fprintf(stderr, "[RDB] write records to %s failed\n", tmp_path);
        close(fd);
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    if (ctx.bytes_written > UINT32_MAX - RDB_FOOTER_LEN) {
        close(fd);
        unlink(tmp_path);
        return PERSIST_ERR_FORMAT;
    }
    uint32_t total_file_bytes = (uint32_t)(ctx.bytes_written + RDB_FOOTER_LEN);
    uint8_t footer[RDB_FOOTER_LEN];
    put_u32_le(footer, ctx.crc);
    put_u32_le(footer + 4, total_file_bytes);

    if (write_all(fd, footer, sizeof(footer)) < 0) {
        fprintf(stderr, "[RDB] write footer to %s failed: %s\n", tmp_path, strerror(errno));
        close(fd);
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    if (fsync(fd) < 0 && errno != EINVAL && errno != ENOTSUP) {
        fprintf(stderr, "[RDB] fsync %s failed: %s\n", tmp_path, strerror(errno));
        close(fd);
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    if (close(fd) < 0) {
        fprintf(stderr, "[RDB] close %s failed: %s\n", tmp_path, strerror(errno));
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    if (rename(tmp_path, filename) < 0) {
        fprintf(stderr, "[RDB] rename %s -> %s failed: %s\n",
                tmp_path, filename, strerror(errno));
        unlink(tmp_path);
        return PERSIST_ERR_IO;
    }

    return PERSIST_OK;
}

int kv_load(const char *filename) {
    aof_bytes = incomplete_bytes = aof_crc = 0;
    if (filename == NULL || filename[0] == '\0') {
        return PERSIST_ERR_IO;
    }

    int fd = open(filename, O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) {
            /* Missing snapshot is normal on first startup */
            return PERSIST_OK;
        }
        fprintf(stderr, "[RDB] failed to open %s: %s\n", filename, strerror(errno));
        return PERSIST_ERR_IO;
    }

    uint8_t header[RDB_HEADER_LEN];
    int rc = read_exact(fd, header, sizeof(header));
    if (rc != 0) {
        fprintf(stderr, "[RDB] invalid or empty snapshot header in %s\n", filename);
        close(fd);
        return PERSIST_ERR_FORMAT;
    }

    if (memcmp(header, RDB_MAGIC, RDB_MAGIC_LEN) != 0) {
        fprintf(stderr, "[RDB] magic mismatch in %s (not a valid MiniRedis RDB)\n", filename);
        close(fd);
        return PERSIST_ERR_FORMAT;
    }

    uint32_t version = get_u32_le(header + 8);
    uint32_t count = get_u32_le(header + 12);
    if (version != RDB_VERSION && version != RDB_WITH_AOF) {
        fprintf(stderr, "[RDB] unsupported version %u in %s\n", version, filename);
        close(fd);
        return PERSIST_ERR_FORMAT;
    }

    uint32_t crc = crc32_update(0U, header, sizeof(header));
    uint64_t bytes_read = sizeof(header);
    int err = PERSIST_OK;
    uint8_t checkpoint[12] = {0};
    if (version == RDB_WITH_AOF) {
        if (read_exact(fd, checkpoint, sizeof(checkpoint)) != 0) {
            close(fd);
            return PERSIST_ERR_FORMAT;
        }
        crc = crc32_update(crc, checkpoint, sizeof(checkpoint));
        bytes_read += sizeof(checkpoint);
    }

    for (uint32_t i = 0; i < count; ++i) {
        uint8_t lens[8];
        if (read_exact(fd, lens, sizeof(lens)) != 0) {
            fprintf(stderr, "[RDB] truncated record header at index %u\n", i);
            err = PERSIST_ERR_FORMAT;
            break;
        }
        uint32_t klen = get_u32_le(lens);
        uint32_t vlen = get_u32_le(lens + 4);
        if (klen == 0 || klen > RDB_MAX_KEY_LEN || vlen == 0 || vlen > RDB_MAX_VAL_LEN) {
            fprintf(stderr, "[RDB] unreasonable key/value length (%u/%u) at index %u\n",
                    klen, vlen, i);
            err = PERSIST_ERR_FORMAT;
            break;
        }

        char *kbuf = (char *)malloc((size_t)klen + 1);
        char *vbuf = (char *)malloc((size_t)vlen + 1);
        if (kbuf == NULL || vbuf == NULL) {
            free(kbuf);
            free(vbuf);
            err = PERSIST_ERR_IO;
            break;
        }

        if (read_exact(fd, kbuf, klen) != 0 || read_exact(fd, vbuf, vlen) != 0) {
            fprintf(stderr, "[RDB] truncated key/value payload at index %u\n", i);
            free(kbuf);
            free(vbuf);
            err = PERSIST_ERR_FORMAT;
            break;
        }
        kbuf[klen] = '\0';
        vbuf[vlen] = '\0';

        crc = crc32_update(crc, lens, sizeof(lens));
        crc = crc32_update(crc, kbuf, klen);
        crc = crc32_update(crc, vbuf, vlen);
        bytes_read += sizeof(lens) + klen + vlen;

        int set_rc = kv_set(kbuf, vbuf);
        free(kbuf);
        free(vbuf);
        if (set_rc != KV_OK) {
            err = PERSIST_ERR_IO;
            break;
        }
    }

    if (err == PERSIST_OK) {
        uint8_t footer[RDB_FOOTER_LEN];
        if (read_exact(fd, footer, sizeof(footer)) != 0) {
            fprintf(stderr, "[RDB] missing checksum footer in %s\n", filename);
            err = PERSIST_ERR_FORMAT;
        } else {
            uint32_t expected_crc = get_u32_le(footer);
            uint32_t expected_size = get_u32_le(footer + 4);
            uint64_t actual_size = bytes_read + RDB_FOOTER_LEN;
            uint8_t extra;
            ssize_t tail = read(fd, &extra, 1);

            if (tail != 0 || actual_size != (uint64_t)expected_size) {
                fprintf(stderr, "[RDB] file size mismatch in %s (expected %u, got %llu)\n",
                        filename, expected_size, (unsigned long long)actual_size);
                err = PERSIST_ERR_FORMAT;
            } else if (crc != expected_crc) {
                fprintf(stderr, "[RDB] CRC32 checksum mismatch in %s (expected 0x%08x, got 0x%08x)\n",
                        filename, expected_crc, crc);
                err = PERSIST_ERR_CHECKSUM;
            }
        }
    }

    close(fd);
    if (err != PERSIST_OK) {
        kv_free();
    } else {
        aof_bytes = get_u32_le(checkpoint) | ((uint64_t)get_u32_le(checkpoint + 4) << 32);
        aof_crc = get_u32_le(checkpoint + 8);
    }
    return err;
}

int kv_bgsave_in_progress(void) {
    return g_bgsave_pid > 0;
}

int kv_bgsave(const char *filename, pid_t *out_pid) {
    if (filename == NULL || filename[0] == '\0') {
        return PERSIST_ERR_IO;
    }

    /* Reap any finished child before checking busy flag */
    kv_reap_bgsave(NULL);
    if (g_bgsave_pid > 0) {
        return PERSIST_ERR_BUSY;
    }

    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "[RDB] fork() failed: %s\n", strerror(errno));
        return PERSIST_ERR_IO;
    }

    if (pid == 0) {
        if (child_cleanup) child_cleanup(child_context);
        /* Child reads COW snapshot of memory; free before _exit for clean Valgrind */
        int rc = kv_save(filename);
        kv_free();
        _exit(rc == PERSIST_OK ? 0 : 1);
    }

    g_bgsave_pid = pid;
    /* A successful save covers only writes made before fork(). */
    g_snapshot_changes = g_dirty_changes;
    if (out_pid != NULL) {
        *out_pid = pid;
    }
    return PERSIST_OK;
}

int kv_reap_bgsave(int *out_exit_code) {
    if (g_bgsave_pid <= 0) {
        return 0;
    }

    int status = 0;
    pid_t r = waitpid(g_bgsave_pid, &status, WNOHANG);
    if (r == 0) {
        return 0;
    }
    if (r < 0) {
        if (errno == EINTR) {
            return 0;
        }
        g_bgsave_pid = -1;
        return -1;
    }

    g_bgsave_pid = -1;
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (exit_code == 0) {
        g_dirty_changes -= g_snapshot_changes;
    }
    if (out_exit_code != NULL) {
        *out_exit_code = exit_code;
    }
    return 1;
}

int kv_wait_bgsave(int *out_exit_code) {
    if (g_bgsave_pid <= 0) {
        return 0;
    }

    int status = 0;
    pid_t r;
    do {
        r = waitpid(g_bgsave_pid, &status, 0);
    } while (r < 0 && errno == EINTR);

    g_bgsave_pid = -1;
    if (r < 0) {
        return -1;
    }
    int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (exit_code == 0) {
        g_dirty_changes -= g_snapshot_changes;
    }
    if (out_exit_code != NULL) {
        *out_exit_code = exit_code;
    }
    return 1;
}

static int aof_append_line(const char *filename, const char *line, size_t len) {
    if (filename == NULL || filename[0] == '\0') {
        return PERSIST_ERR_IO;
    }
    if (ensure_parent_dir(filename) < 0) {
        return PERSIST_ERR_IO;
    }
    int fd = open(filename, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        fprintf(stderr, "[AOF] open %s failed: %s\n", filename, strerror(errno));
        return PERSIST_ERR_IO;
    }
    /* Only repair an observed crash tail when a new write actually arrives. */
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        (uint64_t)st.st_size != aof_bytes + incomplete_bytes ||
        (incomplete_bytes && ftruncate(fd, (off_t)aof_bytes) < 0)) {
        close(fd);
        return PERSIST_ERR_IO;
    }
    incomplete_bytes = 0;
    if (write_all(fd, line, len) < 0) {
        (void)ftruncate(fd, (off_t)aof_bytes);
        close(fd);
        return PERSIST_ERR_IO;
    }
    aof_bytes += len;
    aof_crc = crc32_update(aof_crc, line, len);
    return close(fd) == 0 ? PERSIST_OK : PERSIST_ERR_IO;
}

int aof_append_set(const char *filename, const char *key, const char *value) {
    if (key == NULL || value == NULL) {
        return PERSIST_ERR_IO;
    }
    size_t klen = strlen(key);
    size_t vlen = strlen(value);
    size_t total = 4 + klen + 1 + vlen + 1; /* "SET " + key + " " + value + "\n" */
    char *buf = (char *)malloc(total + 1);
    if (buf == NULL) {
        return PERSIST_ERR_IO;
    }
    int n = snprintf(buf, total + 1, "SET %s %s\n", key, value);
    int rc = (n > 0) ? aof_append_line(filename, buf, (size_t)n) : PERSIST_ERR_IO;
    free(buf);
    return rc;
}

int aof_append_del(const char *filename, const char *key) {
    if (key == NULL) {
        return PERSIST_ERR_IO;
    }
    size_t klen = strlen(key);
    size_t total = 4 + klen + 1; /* "DEL " + key + "\n" */
    char *buf = (char *)malloc(total + 1);
    if (buf == NULL) {
        return PERSIST_ERR_IO;
    }
    int n = snprintf(buf, total + 1, "DEL %s\n", key);
    int rc = (n > 0) ? aof_append_line(filename, buf, (size_t)n) : PERSIST_ERR_IO;
    free(buf);
    return rc;
}

static int aof_replay_line(char *line) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    char *p = line;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == '\0') {
        return 0;
    }

    if (strncmp(p, "SET ", 4) == 0) {
        char *key = p + 4;
        while (*key == ' ' || *key == '\t') {
            ++key;
        }
        char *sp = key;
        while (*sp != '\0' && *sp != ' ' && *sp != '\t') {
            ++sp;
        }
        if (*sp == '\0' || sp == key) {
            return -1;
        }
        *sp = '\0';
        char *val = sp + 1;
        while (*val == ' ' || *val == '\t') {
            ++val;
        }
        if (*val == '\0') {
            return -1;
        }
        return kv_set(key, val) == KV_OK ? 0 : -1;
    }

    if (strncmp(p, "DEL ", 4) == 0) {
        char *key = p + 4;
        while (*key == ' ' || *key == '\t') {
            ++key;
        }
        if (*key == '\0') {
            return -1;
        }
        int rc = kv_delete(key);
        return (rc == KV_OK || rc == KV_ERR_NOT_FOUND) ? 0 : -1;
    }

    return -1;
}

int aof_load(const char *filename) {
    if (!filename || !*filename) return PERSIST_ERR_IO;
    int fd = open(filename, O_RDONLY);
    if (fd < 0) return errno == ENOENT && !aof_bytes ? PERSIST_OK : PERSIST_ERR_IO;

    /* Verify the snapshot belongs to this log before skipping its prefix. */
    char buf[8192];
    uint32_t crc = 0;
    for (uint64_t left = aof_bytes; left; ) {
        size_t n = left < sizeof(buf) ? (size_t)left : sizeof(buf);
        if (read_exact(fd, buf, n) != 0) {
            close(fd);
            return PERSIST_ERR_FORMAT;
        }
        crc = crc32_update(crc, buf, n);
        left -= n;
    }
    if (crc != aof_crc) {
        fprintf(stderr, "[AOF] checkpoint mismatch in %s\n", filename);
        close(fd);
        return PERSIST_ERR_CHECKSUM;
    }

    size_t used = 0;
    int rc = PERSIST_OK;
    for (;;) {
        ssize_t n = read(fd, buf + used, sizeof(buf) - used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            rc = PERSIST_ERR_IO;
            break;
        }
        if (!n) {
            /* Only a prefix of a supported command can be a torn record. */
            size_t check = used < 4 ? used : 4;
            if (memchr(buf, '\0', used) ||
                (memcmp(buf, "SET ", check) && memcmp(buf, "DEL ", check))) {
                rc = PERSIST_ERR_FORMAT;
                break;
            }
            incomplete_bytes = used;
            if (used) fprintf(stderr, "[AOF] ignoring incomplete trailing record (%zu bytes)\n", used);
            break;
        }
        used += (size_t)n;
        size_t pos = 0;
        char *nl;
        while ((nl = memchr(buf + pos, '\n', used - pos))) {
            size_t len = (size_t)(nl - (buf + pos)) + 1;
            crc = crc32_update(crc, buf + pos, len);
            *nl = '\0';
            if (memchr(buf + pos, '\0', len - 1) || aof_replay_line(buf + pos) != 0) {
                rc = PERSIST_ERR_FORMAT;
                break;
            }
            aof_bytes += len;
            aof_crc = crc;
            pos += len;
        }
        if (rc != PERSIST_OK || (!pos && used == sizeof(buf))) {
            rc = PERSIST_ERR_FORMAT;
            break;
        }
        used -= pos;
        memmove(buf, buf + pos, used);
    }
    if (close(fd) < 0) return PERSIST_ERR_IO;
    return rc;
}
