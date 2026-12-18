#include "kvstore.h"
#include "persistence.h"
#include "protocol.h"
#ifdef MINIREDIS_MODE_SERVER
#include "server.h"
#endif

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CLI_LINE_MAX 8192
#define CLI_RESP_MAX 8192

#ifndef MINIREDIS_MODE_SERVER
static void drain_stdin_line(void) {
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
    }
}

static int run_cli(void) {
    char line[CLI_LINE_MAX];
    char resp[CLI_RESP_MAX];
    int interactive = isatty(STDIN_FILENO);

    while (1) {
        if (interactive) {
            fputs("MiniRedis> ", stdout);
            fflush(stdout);
        }

        if (fgets(line, sizeof(line), stdin) == NULL) {
            if (interactive) {
                fputs("\nBye!\n", stdout);
            }
            break;
        }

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

    return 0;
}
#endif

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

#ifdef MINIREDIS_MODE_SERVER
    printf("MiniRedis server scaffold ready. (TODO: Lab 3 & Lab 4)\n");
#else
    run_cli();
#endif

    kv_free();
    return 0;
}
