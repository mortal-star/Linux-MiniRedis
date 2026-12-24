#include "server.h"
#include "kvstore.h"
#include "persistence.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define SRV_LINE_BUF_SIZE 8192
#define SRV_RESP_BUF_SIZE 8192

static ServerStats g_stats;
static volatile sig_atomic_t g_stop_requested = 0;

static void handle_stop_signal(int sig) {
    (void)sig;
    g_stop_requested = 1;
}

static void install_signal_handlers(void) {
    signal(SIGPIPE, SIG_IGN);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_stop_signal;
    sigemptyset(&sa.sa_mask);
    /* Do NOT set SA_RESTART so blocking accept/read wake up immediately on SIGINT/SIGTERM */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

static void format_server_stats(char *buf, size_t size) {
    snprintf(buf, size,
             "active_conns=%zu total_conns=%zu total_disconnects=%zu "
             "total_reqs=%zu success_reqs=%zu failed_reqs=%zu keys=%zu\n",
             g_stats.active_connections,
             g_stats.total_connections,
             g_stats.total_disconnects,
             g_stats.total_requests,
             g_stats.success_requests,
             g_stats.failed_requests,
             kv_count());
}

/* Write all `len` bytes to socket, handling partial writes and EINTR */
static int sock_write_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                if (g_stop_requested) {
                    return -1;
                }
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

static void maintain_background_tasks(const ServerConfig *cfg, time_t *last_save) {
    int code = 0;
    int reaped = kv_reap_bgsave(&code);
    if (reaped > 0) {
        if (code == 0) {
            *last_save = time(NULL);
            printf("[Server] Background saving completed successfully.\n");
        } else {
            fprintf(stderr, "[Server] Background saving failed (exit=%d).\n", code);
        }
        fflush(stdout);
    }

    if (cfg != NULL && cfg->autosave_sec > 0 &&
        !kv_bgsave_in_progress() && persistence_get_dirty() > 0) {
        time_t now = time(NULL);
        if ((now - *last_save) >= cfg->autosave_sec) {
            pid_t pid = -1;
            const char *rdb = (cfg->rdb_path != NULL) ? cfg->rdb_path : persistence_get_rdb_path();
            if (kv_bgsave(rdb, &pid) == PERSIST_OK) {
                *last_save = now;
                printf("[Server] Auto-save started (pid=%ld).\n", (long)pid);
                fflush(stdout);
            }
        }
    }
}

int server_start(const char *ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("[Server] socket");
        return -1;
    }

    int opt = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("[Server] setsockopt(SO_REUSEADDR)");
        close(fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (ip == NULL || ip[0] == '\0' || strcmp(ip, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "[Server] invalid bind IP: %s\n", ip);
        close(fd);
        return -1;
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("[Server] bind");
        close(fd);
        return -1;
    }

    if (listen(fd, 128) < 0) {
        perror("[Server] listen");
        close(fd);
        return -1;
    }

    return fd;
}

static void handle_client_sequential(int client_fd, const ServerConfig *cfg, time_t *last_save) {
    if (cfg != NULL && cfg->idle_timeout_sec > 0) {
        struct timeval tv;
        tv.tv_sec = cfg->idle_timeout_sec;
        tv.tv_usec = 0;
        if (setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
            perror("[Server] setsockopt(SO_RCVTIMEO)");
        }
    }

    char rbuf[SRV_LINE_BUF_SIZE];
    char line[SRV_LINE_BUF_SIZE];
    char resp[SRV_RESP_BUF_SIZE];
    size_t rlen = 0;

    while (!g_stop_requested) {
        maintain_background_tasks(cfg, last_save);

        /* Process all complete '\n'-delimited frames currently in rbuf */
        int should_close = 0;
        for (;;) {
            char *nl = (char *)memchr(rbuf, '\n', rlen);
            if (nl == NULL) {
                break;
            }
            size_t frame_len = (size_t)(nl - rbuf);
            memcpy(line, rbuf, frame_len);
            line[frame_len] = '\0';

            size_t consumed = frame_len + 1;
            size_t remaining = rlen - consumed;
            if (remaining > 0) {
                memmove(rbuf, rbuf + consumed, remaining);
            }
            rlen = remaining;

            int status = protocol_execute_line(line, resp, sizeof(resp));
            if (resp[0] != '\0') {
                g_stats.total_requests++;
                if (strncmp(resp, "ERR ", 4) == 0) {
                    g_stats.failed_requests++;
                } else {
                    g_stats.success_requests++;
                }
                if (sock_write_all(client_fd, resp, strlen(resp)) < 0) {
                    should_close = 1;
                    break;
                }
            }
            if (status == PROTO_EXIT) {
                should_close = 1;
                break;
            }
        }
        if (should_close) {
            break;
        }

        if (rlen >= sizeof(rbuf)) {
            const char *err = "ERR request line too long\n";
            g_stats.total_requests++;
            g_stats.failed_requests++;
            sock_write_all(client_fd, err, strlen(err));
            break;
        }

        ssize_t n = read(client_fd, rbuf + rlen, sizeof(rbuf) - rlen);
        if (n > 0) {
            rlen += (size_t)n;
            continue;
        }
        if (n == 0) {
            /* Clean peer shutdown */
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            const char *msg = "ERR connection idle timeout\n";
            sock_write_all(client_fd, msg, strlen(msg));
            fprintf(stderr, "[Server] client fd=%d timed out after %ds idle.\n",
                    client_fd, cfg ? cfg->idle_timeout_sec : 0);
            break;
        }
        perror("[Server] read");
        break;
    }
}

int server_run(int server_fd, const ServerConfig *cfg) {
    if (server_fd < 0) {
        return -1;
    }

    memset(&g_stats, 0, sizeof(g_stats));
    g_stop_requested = 0;
    install_signal_handlers();
    protocol_set_stats_cb(format_server_stats);

    time_t last_save = time(NULL);

    while (!g_stop_requested) {
        maintain_background_tasks(cfg, &last_save);

        struct pollfd pfd;
        pfd.fd = server_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int pr = poll(&pfd, 1, 500);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("[Server] poll");
            return -1;
        }
        if (pr == 0) {
            continue;
        }

        struct sockaddr_in cli_addr;
        socklen_t cli_len = sizeof(cli_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&cli_addr, &cli_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("[Server] accept");
            continue;
        }

        char cli_ip[INET_ADDRSTRLEN] = "unknown";
        inet_ntop(AF_INET, &cli_addr.sin_addr, cli_ip, sizeof(cli_ip));
        printf("[Server] Client connected: %s:%u (fd=%d)\n",
               cli_ip, ntohs(cli_addr.sin_port), client_fd);
        fflush(stdout);

        g_stats.total_connections++;
        g_stats.active_connections++;

        handle_client_sequential(client_fd, cfg, &last_save);

        close(client_fd);
        g_stats.active_connections--;
        g_stats.total_disconnects++;
        printf("[Server] Client disconnected: %s:%u (fd=%d)\n",
               cli_ip, ntohs(cli_addr.sin_port), client_fd);
        fflush(stdout);

        maintain_background_tasks(cfg, &last_save);
    }

    return 0;
}

void server_stop(int server_fd) {
    if (server_fd >= 0) {
        close(server_fd);
    }
}

const ServerStats *server_get_stats(void) {
    return &g_stats;
}
