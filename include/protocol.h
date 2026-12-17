#ifndef MINIREDIS_PROTOCOL_H
#define MINIREDIS_PROTOCOL_H

#include <stddef.h>

/* Result flags returned by protocol_execute_line */
#define PROTO_CONTINUE 0
#define PROTO_EXIT     1

/*
 * Parse a single command line (with or without trailing \r\n), execute the
 * corresponding database / persistence command, and write the protocol response
 * (terminated with '\n') into `resp_buf`.
 *
 * Returns PROTO_CONTINUE for normal commands, or PROTO_EXIT when EXIT/QUIT is requested.
 */
int protocol_execute_line(const char *line, char *resp_buf, size_t resp_size);

#endif /* MINIREDIS_PROTOCOL_H */
