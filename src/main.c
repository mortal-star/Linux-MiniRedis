#include "kvstore.h"
#include "persistence.h"
#include "protocol.h"
#ifdef MINIREDIS_MODE_SERVER
#include "server.h"
#endif

#include <errno.h>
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
            fprintf(stderr, "Warning: failed to replay AOF %s (code=%d).\n",
                    persistence_get_aof_path(), aof_rc);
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

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rdb") == 0 && i + 1 < argc) {
            rdb_path = argv[++i];
        } else if (strcmp(argv[i], "--aof") == 0) {
            aof_enabled = 1;
        } else if (strcmp(argv[i], "--aof-file") == 0 && i + 1 < argc) {
            aof_path = argv[++i];
            aof_enabled = 1;
        } else if (strcmp(argv[i], "--autosave") == 0 && i + 1 < argc) {
            autosave_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    persistence_configure(rdb_path, aof_path, aof_enabled);

#ifdef MINIREDIS_MODE_SERVER
    (void)autosave_sec;
    printf("MiniRedis server scaffold ready. (TODO: Lab 3 & Lab 4)\n");
#else
    run_cli(autosave_sec);
#endif

    kv_free();
    return 0;
}
