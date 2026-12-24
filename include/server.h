#ifndef MINIREDIS_SERVER_H
#define MINIREDIS_SERVER_H

#include <stddef.h>

typedef struct {
    const char *bind_ip;
    int port;
    int use_edge_trigger;   /* 0: LT (default), 1: ET (Lab 4 optional) */
    int idle_timeout_sec;   /* 0: disabled, >0: disconnect idle clients */
    int autosave_sec;       /* 0: disabled, >0: periodic background snapshot */
    const char *rdb_path;
    const char *aof_path;
} ServerConfig;

typedef struct {
    size_t active_connections;
    size_t total_connections;
    size_t total_disconnects;
    size_t total_requests;
    size_t success_requests;
    size_t failed_requests;
} ServerStats;

int  server_start(const char *ip, int port);
int  server_run(int server_fd, const ServerConfig *cfg);
void server_stop(int server_fd);
const ServerStats *server_get_stats(void);

#endif /* MINIREDIS_SERVER_H */
