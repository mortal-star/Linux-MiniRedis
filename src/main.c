#include "kvstore.h"
#include "persistence.h"
#include "protocol.h"
#ifdef MINIREDIS_MODE_SERVER
#include "server.h"
#endif

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CLI_LINE_MAX 8192
#define CLI_RESP_MAX 8192

#ifndef MINIREDIS_MODE_SERVER
static void drain_stdin_line(void) {
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
    }
}

static void check_bg_tasks(int interactive, int autosave_sec, time_t *last_save,
                           int *prompt_visible) {
    int exit_code = 0;
    int reaped = kv_reap_bgsave(&exit_code);
    if (reaped > 0) {
        if (exit_code == 0) {
            *last_save = time(NULL);
            if (interactive) {
                printf("%s[MiniRedis] Background saving completed successfully.\n",
                       *prompt_visible ? "\n" : "");
                *prompt_visible = 0;
            }
        } else {
            fprintf(stderr, "%s[MiniRedis] Background saving failed (exit=%d).\n",
                    (*prompt_visible && interactive) ? "\n" : "", exit_code);
            if (interactive) {
                *prompt_visible = 0;
            }
        }
    }

    if (autosave_sec > 0 && !kv_bgsave_in_progress() && persistence_get_dirty() > 0) {
        time_t now = time(NULL);
        if ((now - *last_save) >= autosave_sec) {
            pid_t pid = -1;
            if (kv_bgsave(persistence_get_rdb_path(), &pid) == PERSIST_OK) {
                *last_save = now;
                if (interactive) {
                    printf("%s[MiniRedis] Auto-save started (pid=%ld).\n",
                           *prompt_visible ? "\n" : "", (long)pid);
                    *prompt_visible = 0;
                }
            }
        }
    }
}

static int run_cli(int autosave_sec) {
    char line[CLI_LINE_MAX];
    char resp[CLI_RESP_MAX];
    int interactive = isatty(STDIN_FILENO);
    time_t last_save = time(NULL);
    int prompt_visible = 0;

    if (interactive) {
        printf("MiniRedis 正在启动...\n");
        printf("正在加载数据库快照 (%s)...\n", persistence_get_rdb_path());
    }

    int load_rc = kv_load(persistence_get_rdb_path());
    if (load_rc != PERSIST_OK) {
        fprintf(stderr, "Warning: failed to load snapshot %s (code=%d), starting with empty DB.\n",
                persistence_get_rdb_path(), load_rc);
    }

    if (persistence_is_aof_enabled()) {
        int aof_rc = aof_load(persistence_get_aof_path());
        if (aof_rc != PERSIST_OK) {
            fprintf(stderr, "Failed to replay AOF %s (code=%d).\n",
                    persistence_get_aof_path(), aof_rc);
            return 1;
        }
    }

    if (interactive) {
        printf("数据库加载完成，当前共有 %zu 条记录。\n", kv_count());
        fflush(stdout);
    }

    while (1) {
        check_bg_tasks(interactive, autosave_sec, &last_save, &prompt_visible);

        if (interactive && !prompt_visible) {
            fputs("MiniRedis> ", stdout);
            fflush(stdout);
            prompt_visible = 1;
        }

        if (interactive || autosave_sec > 0) {
            struct pollfd pfd;
            pfd.fd = STDIN_FILENO;
            pfd.events = POLLIN;
            pfd.revents = 0;

            int pr = poll(&pfd, 1, 200);
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (pr == 0) {
                continue;
            }
        }

        if (fgets(line, sizeof(line), stdin) == NULL) {
            if (interactive) {
                fputs("\nBye!\n", stdout);
            }
            break;
        }
        prompt_visible = 0;

        if (strchr(line, '\n') == NULL && !feof(stdin)) {
            drain_stdin_line();
            fputs("ERR input line too long\n", stdout);
            fflush(stdout);
            continue;
        }

        int status = protocol_execute_line(line, resp, sizeof(resp));
        if (resp[0] != '\0') {
            fputs(resp, stdout);
            fflush(stdout);
        }
        if (status == PROTO_EXIT) {
            break;
        }
    }

    if (kv_bgsave_in_progress()) {
        int code = 0;
        if (kv_wait_bgsave(&code) > 0 && interactive) {
            printf("[MiniRedis] Background saving finished (exit=%d).\n", code);
        }
    }
    return 0;
}
#endif

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n"
#ifdef MINIREDIS_MODE_SERVER
           "  --ip <addr>        Bind IP address (default: 0.0.0.0)\n"
           "  --port <port>      Listen TCP port (default: 6379)\n"
           "  --timeout <sec>    Idle client timeout in seconds (default: 0, disabled)\n"
           "  --et               Use edge-triggered epoll (default: level-triggered)\n"
#endif
           "  --rdb <path>       Snapshot file path (default: %s)\n"
           "  --aof              Enable AOF incremental logging & hybrid recovery\n"
           "  --aof-file <path>  AOF file path (default: %s)\n"
           "  --autosave <sec>   Auto-trigger background snapshot every <sec> seconds\n"
           "  --help             Show this help message\n",
           prog, MINIREDIS_DEFAULT_RDB, MINIREDIS_DEFAULT_AOF);
}

int main(int argc, char *argv[]) {
    const char *rdb_path = MINIREDIS_DEFAULT_RDB;
    const char *aof_path = MINIREDIS_DEFAULT_AOF;
    int aof_enabled = 0;
    int autosave_sec = 0;
#ifdef MINIREDIS_MODE_SERVER
    const char *bind_ip = "0.0.0.0";
    int port = 6379;
    int idle_timeout_sec = 0;
    int use_et = 0;
#endif

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rdb") == 0 && i + 1 < argc) {
            rdb_path = argv[++i];
        } else if (strcmp(argv[i], "--aof") == 0) {
            aof_enabled = 1;
        } else if (strcmp(argv[i], "--aof-file") == 0 && i + 1 < argc) {
            aof_path = argv[++i];
            aof_enabled = 1;
        } else if (strcmp(argv[i], "--autosave") == 0 && i + 1 < argc) {
            char *end;
            errno = 0;
            long parsed = strtol(argv[++i], &end, 10);
            if (errno || end == argv[i] || *end != '\0' || parsed < 0 || parsed > INT_MAX) {
                fprintf(stderr, "Invalid autosave interval: %s\n", argv[i]);
                return 1;
            }
            autosave_sec = (int)parsed;
#ifdef MINIREDIS_MODE_SERVER
        } else if (strcmp(argv[i], "--ip") == 0 && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            char *end;
            long parsed = strtol(argv[++i], &end, 10);
            if (*end != '\0' || parsed < 1 || parsed > 65535) {
                fprintf(stderr, "Invalid port: %s\n", argv[i]);
                return 1;
            }
            port = (int)parsed;
        } else if (strcmp(argv[i], "--et") == 0) {
            use_et = 1;
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            char *end;
            errno = 0;
            long parsed = strtol(argv[++i], &end, 10);
            if (errno || end == argv[i] || *end != '\0' || parsed < 0 || parsed > INT_MAX) {
                fprintf(stderr, "Invalid timeout: %s\n", argv[i]);
                return 1;
            }
            idle_timeout_sec = (int)parsed;
#endif
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    char temp_path[512 + sizeof(".tmp")];
    snprintf(temp_path, sizeof(temp_path), "%s.tmp", rdb_path);
    if (!*rdb_path || strlen(rdb_path) >= 512 ||
        (aof_enabled && (!*aof_path || strlen(aof_path) >= 512 ||
                         strcmp(rdb_path, aof_path) == 0 || strcmp(temp_path, aof_path) == 0))) {
        fprintf(stderr, "Invalid or conflicting persistence paths\n");
        return 1;
    }
    persistence_configure(rdb_path, aof_path, aof_enabled);

#ifdef MINIREDIS_MODE_SERVER
    printf("MiniRedis server starting...\n");
    int load_rc = kv_load(rdb_path);
    if (load_rc != PERSIST_OK) {
        fprintf(stderr, "Warning: failed to load snapshot %s (code=%d), starting with empty DB.\n",
                rdb_path, load_rc);
    }
    if (aof_enabled) {
        int aof_rc = aof_load(aof_path);
        if (aof_rc != PERSIST_OK) {
            fprintf(stderr, "Failed to replay AOF %s (code=%d).\n", aof_path, aof_rc);
            kv_free();
            return 1;
        }
    }
    printf("Database loaded (%zu records).\n", kv_count());

    int server_fd = server_start(bind_ip, port);
    if (server_fd < 0) {
        kv_free();
        return 1;
    }

    printf("MiniRedis server started (epoll %s).\n", use_et ? "ET" : "LT");
    printf("Listening on %s:%d.\n", bind_ip, port);
    printf("Waiting for client connections...\n");
    fflush(stdout);

    ServerConfig cfg;
    cfg.bind_ip = bind_ip;
    cfg.port = port;
    cfg.use_edge_trigger = use_et;
    cfg.idle_timeout_sec = idle_timeout_sec;
    cfg.autosave_sec = autosave_sec;
    cfg.rdb_path = rdb_path;
    cfg.aof_path = aof_path;

    int rc = server_run(server_fd, &cfg);
    server_stop(server_fd);
    kv_wait_bgsave(NULL);
    if (rc < 0) {
        kv_free();
        return 1;
    }
    printf("MiniRedis server stopped cleanly.\n");
#else
    /* poll must not miss complete lines already prefetched by stdio. */
    if (autosave_sec > 0) setvbuf(stdin, NULL, _IONBF, 0);
    if (run_cli(autosave_sec) != 0) {
        kv_free();
        return 1;
    }
#endif

    kv_free();
    return 0;
}
