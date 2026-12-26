#ifndef MINIREDIS_PROTOCOL_H
#define MINIREDIS_PROTOCOL_H

#include <stddef.h>

/* Result flags returned by protocol_execute_line */
#define PROTO_CONTINUE 0
#define PROTO_EXIT     1
#define PROTO_ERROR   -1

/* Optional callback to format server runtime statistics into a single line */
typedef void (*protocol_stats_cb)(char *buf, size_t size);

void protocol_set_stats_cb(protocol_stats_cb cb);

/*
 * Parse a single command line (with or without trailing \r\n), execute the
 * corresponding database / persistence command, and write the protocol response
 * (terminated with '\n') into `resp_buf`.
 *
 * Returns PROTO_CONTINUE, PROTO_ERROR, or PROTO_EXIT for a valid EXIT/QUIT.
 */
int protocol_execute_line(const char *line, char *resp_buf, size_t resp_size);

/* Network frame without LF. The caller provides a writable NUL at line[len]. */
int protocol_execute_request(char *line, size_t len, char *resp_buf, size_t resp_size);

#endif /* MINIREDIS_PROTOCOL_H */
