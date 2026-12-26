#include "server.h"
#include "kvstore.h"
#include "persistence.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <fcntl.h>
#include <stdlib.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <stdint.h>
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

static int64_t monotonic_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

typedef struct Client {
    int fd, closing;
    int64_t activity;
    char in[SRV_LINE_BUF_SIZE], out[2 * SRV_RESP_BUF_SIZE];
    size_t used, sent, end;
    struct Client *prev, *next;
} Client;

typedef struct {
    int epfd, listener;
    uint32_t mode;
    Client *head;
} Loop;

/* The inherited epoll instance is shared: never EPOLL_CTL_DEL in the child. */
static void close_inherited_network(void *context) {
    Loop *loop = context;
    close(loop->epfd);
    close(loop->listener);
    while (loop->head) {
        Client *c = loop->head;
        loop->head = c->next;
        close(c->fd);
        free(c);
    }
}

static int nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void disconnect_client(Loop *loop, Client *c) {
    epoll_ctl(loop->epfd, EPOLL_CTL_DEL, c->fd, NULL);
    close(c->fd);
    if (c->next) c->next->prev = c->prev;
    if (c->prev) c->prev->next = c->next;
    else loop->head = c->next;
    free(c);
    g_stats.active_connections--;
    g_stats.total_disconnects++;
}

static int accept_clients(Loop *loop, int listener) {
    while (!g_stop_requested) {
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            perror("accept");
            return -1;
        }
        Client *c = calloc(1, sizeof(*c));
        struct epoll_event ev = {.events = EPOLLIN | loop->mode, .data.ptr = c};
        if (!c || nonblock(fd) < 0 || epoll_ctl(loop->epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
            perror("register client");
            close(fd);
            free(c);
            continue;
        }
        c->fd = fd;
        c->activity = monotonic_ms();
        c->next = loop->head;
        if (c->next) c->next->prev = c;
        loop->head = c;
        g_stats.active_connections++;
        g_stats.total_connections++;
    }
    return 0;
}

/* Leave space for a whole reply before executing any command. */
static int collect_requests(Client *c) {
    while (sizeof(c->out) - c->end >= SRV_RESP_BUF_SIZE && !c->closing) {
        char *nl = memchr(c->in, '\n', c->used);
        if (nl || c->used == sizeof(c->in)) {
            char *reply = c->out + c->end;
            int status;
            if (!nl) {
                strcpy(reply, "ERR request line too long\n");
                status = PROTO_ERROR;
                c->closing = 1;
            } else {
                size_t len = (size_t)(nl - c->in);
                *nl = '\0';
                status = protocol_execute_request(c->in, len, reply, SRV_RESP_BUF_SIZE);
                c->used -= len + 1;
                memmove(c->in, nl + 1, c->used);
                if (status == PROTO_EXIT) c->closing = 1;
            }
            c->end += strlen(reply);
            g_stats.total_requests++;
            if (status == PROTO_ERROR) g_stats.failed_requests++;
            else g_stats.success_requests++;
            continue;
        }
        ssize_t n = read(c->fd, c->in + c->used, sizeof(c->in) - c->used);
        if (n > 0) {
            c->used += (size_t)n;
            c->activity = monotonic_ms();
        } else if (n == 0) {
            c->closing = 1; /* FIN: send queued replies before close */
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static int service_client(Loop *loop, Client *c, uint32_t events) {
    if (events & EPOLLERR) return -1;
    if (events & EPOLLOUT) {
        while (c->sent < c->end) {
            ssize_t n = write(c->fd, c->out + c->sent, c->end - c->sent);
            if (n > 0) {
                c->sent += (size_t)n;
                c->activity = monotonic_ms();
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return 0; /* EPOLLOUT remains armed */
            } else {
                return -1;
            }
        }
        c->sent = c->end = 0;
    }
    /* Resume buffered input immediately: ET may have no further read edge.
       Pause reads during backpressure, rearm MOD even for consecutive writes. */
    if (collect_requests(c) < 0) return -1;
    if (!c->end && c->closing) return -1;
    struct epoll_event ev = {
        .events = loop->mode | (c->end ? EPOLLOUT : EPOLLIN), .data.ptr = c
    };
    return epoll_ctl(loop->epfd, EPOLL_CTL_MOD, c->fd, &ev);
}

static void expire_idle(Loop *loop, int seconds) {
    int64_t now = monotonic_ms();
    for (Client *c = loop->head, *next; c; c = next) {
        next = c->next;
        if (now - c->activity < (int64_t)seconds * 1000) continue;
        if (!c->end) {
            strcpy(c->out, "ERR connection idle timeout\n");
            c->end = strlen(c->out);
            c->closing = 1;
            c->activity = now;
            struct epoll_event ev = {.events = EPOLLOUT | loop->mode, .data.ptr = c};
            if (epoll_ctl(loop->epfd, EPOLL_CTL_MOD, c->fd, &ev) == 0) continue;
        }
        disconnect_client(loop, c);
    }
}

int server_run(int server_fd, const ServerConfig *cfg) {
    memset(&g_stats, 0, sizeof(g_stats));
    g_stop_requested = 0;
    install_signal_handlers();
    protocol_set_stats_cb(format_server_stats);
    time_t last_save = time(NULL);
    Loop loop = {.epfd = epoll_create1(EPOLL_CLOEXEC), .listener = server_fd,
                 .mode = cfg && cfg->use_edge_trigger ? EPOLLET : 0};
    struct epoll_event listener = {.events = EPOLLIN | loop.mode, .data.ptr = NULL};
    if (loop.epfd < 0 || nonblock(server_fd) < 0 ||
        epoll_ctl(loop.epfd, EPOLL_CTL_ADD, server_fd, &listener) < 0) {
        perror("epoll setup");
        if (loop.epfd >= 0) close(loop.epfd);
        return -1;
    }
    persistence_set_child_cleanup(close_inherited_network, &loop);
    struct epoll_event events[64];
    int result = 0;
    int64_t next_tick = monotonic_ms();
    while (!g_stop_requested && !result) {
        int n = epoll_wait(loop.epfd, events, 64, 100);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            result = -1;
            break;
        }
        for (int i = 0; i < n; ++i) {
            Client *c = events[i].data.ptr;
            if (!c) result = accept_clients(&loop, server_fd);
            else if (service_client(&loop, c, events[i].events) < 0)
                disconnect_client(&loop, c);
        }
        /* Expire only after dispatch: no stale pointers in this event batch. */
        if (monotonic_ms() >= next_tick) {
            maintain_background_tasks(cfg, &last_save);
            if (cfg && cfg->idle_timeout_sec > 0) expire_idle(&loop, cfg->idle_timeout_sec);
            next_tick = monotonic_ms() + 100;
        }
    }
    persistence_set_child_cleanup(NULL, NULL);
    while (loop.head) disconnect_client(&loop, loop.head);
    close(loop.epfd);
    return result;
}

void server_stop(int server_fd) {
    if (server_fd >= 0) close(server_fd);
}

const ServerStats *server_get_stats(void) {
    return &g_stats;
}
