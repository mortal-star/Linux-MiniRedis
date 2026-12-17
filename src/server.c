#include "server.h"

static ServerStats g_stats;

/*
 * TODO(Lab 3): Implement sequential TCP server with line-buffered framing.
 * TODO(Lab 4): Upgrade to non-blocking epoll event loop (LT + optional ET),
 * per-client read/write buffers, idle timeout, and stats tracking.
 */

int server_start(const char *ip, int port) {
    (void)ip;
    (void)port;
    return -1;
}

int server_run(int server_fd, const ServerConfig *cfg) {
    (void)server_fd;
    (void)cfg;
    return -1;
}

void server_stop(int server_fd) {
    (void)server_fd;
}

const ServerStats *server_get_stats(void) {
    return &g_stats;
}
