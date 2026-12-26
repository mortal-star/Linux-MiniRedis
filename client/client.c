#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define CLI_BUF_SIZE 8192

static int write_all_fd(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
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

typedef struct {
    int fd;
    char buf[CLI_BUF_SIZE];
    size_t len;
} LineReader;

/* Read one '\n'-terminated line from TCP stream, handling split reads */
static int read_resp_line(LineReader *lr, char *out, size_t out_size) {
    for (;;) {
        char *nl = (char *)memchr(lr->buf, '\n', lr->len);
        if (nl != NULL) {
            size_t line_len = (size_t)(nl - lr->buf);
            size_t copy_len = (line_len < out_size - 1) ? line_len : (out_size - 1);
            memcpy(out, lr->buf, copy_len);
            if (copy_len > 0 && out[copy_len - 1] == '\r') {
                copy_len--;
            }
            out[copy_len] = '\0';

            size_t consumed = line_len + 1;
            size_t rem = lr->len - consumed;
            if (rem > 0) {
                memmove(lr->buf, lr->buf + consumed, rem);
            }
            lr->len = rem;
            return 1;
        }

        if (lr->len >= sizeof(lr->buf)) {
            errno = EMSGSIZE;
            return -1;
        }

        ssize_t n = read(lr->fd, lr->buf + lr->len, sizeof(lr->buf) - lr->len);
        if (n > 0) {
            lr->len += (size_t)n;
            continue;
        }
        if (n == 0) {
            if (lr->len != 0) {
                errno = EPROTO;
                return -1;
            }
            return 0; /* Server closed connection */
        }
        if (errno == EINTR) {
            continue;
        }
        return -1;
    }
}

static void drain_stdin_line(void) {
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
    }
}

static int is_blank_line(const char *s) {
    while (*s != '\0') {
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') {
            return 0;
        }
        ++s;
    }
    return 1;
}

int main(int argc, char *argv[]) {
    const char *ip = "127.0.0.1";
    int port = 6379;

    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("Usage: %s [server_ip] [port]\n", argv[0]);
        return 0;
    }
    if (argc >= 2) {
        ip = argv[1];
    }
    if (argc >= 3) {
        char *end;
        long parsed = strtol(argv[2], &end, 10);
        if (*end != '\0' || parsed < 1 || parsed > 65535) {
            fprintf(stderr, "Invalid port: %s\n", argv[2]);
            return 1;
        }
        port = (int)parsed;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_in srv;
    memset(&srv, 0, sizeof(srv));
    srv.sin_family = AF_INET;
    srv.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &srv.sin_addr) != 1) {
        fprintf(stderr, "Invalid IP address: %s\n", ip);
        close(fd);
        return 1;
    }

    if (connect(fd, (struct sockaddr *)&srv, sizeof(srv)) < 0) {
        perror("connect");
        close(fd);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    int result = 0;
    int interactive = isatty(STDIN_FILENO);
    if (interactive) {
        printf("Connected to MiniRedis server %s:%d\n", ip, port);
    }

    LineReader lr;
    lr.fd = fd;
    lr.len = 0;

    char line[CLI_BUF_SIZE + 1]; /* allow an entire 8192-byte frame plus NUL */
    char resp[CLI_BUF_SIZE];
    while (1) {
        if (interactive) {
            fputs("MiniRedis> ", stdout);
            fflush(stdout);
        }

        if (fgets(line, sizeof(line), stdin) == NULL) {
            if (interactive) {
                putchar('\n');
            }
            break;
        }

        if (strchr(line, '\n') == NULL && !feof(stdin)) {
            drain_stdin_line();
            fprintf(stderr, "ERR input line too long\n");
            continue;
        }

        if (is_blank_line(line)) {
            continue;
        }

        /* Normalize trailing newline according to MiniRedis text protocol */
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len + 2 > sizeof(line)) {
            fprintf(stderr, "ERR request too long\n");
            continue;
        }
        line[len++] = '\n';
        line[len] = '\0';

        if (write_all_fd(fd, line, len) < 0) {
            perror("write");
            result = 1;
            break;
        }

        int rc = read_resp_line(&lr, resp, sizeof(resp));
        if (rc == 0) {
            fprintf(stderr, "Server closed connection.\n");
            result = 1;
            break;
        }
        if (rc < 0) {
            perror("read");
            result = 1;
            break;
        }

        printf("%s\n", resp);
        fflush(stdout);

        /* A GET may legitimately return the stored string "Bye!". */
        const char *cmd = line + strspn(line, " ");
        if (strcmp(resp, "Bye!") == 0 &&
            (strncasecmp(cmd, "EXIT", 4) == 0 || strncasecmp(cmd, "QUIT", 4) == 0)) {
            break;
        }
    }

    close(fd);
    return result;
}
