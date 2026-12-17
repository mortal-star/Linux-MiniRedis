#include "protocol.h"
#include "kvstore.h"
#include "persistence.h"

#include <stdio.h>

/*
 * TODO(Lab 1 / Lab 3): Implement command parsing (SET, GET, DEL, SAVE, STATS, EXIT)
 * including optional space-containing values and protocol response formatting.
 */

int protocol_execute_line(const char *line, char *resp_buf, size_t resp_size) {
    (void)line;
    if (resp_buf != NULL && resp_size > 0) {
        snprintf(resp_buf, resp_size, "ERR not implemented yet\n");
    }
    return PROTO_CONTINUE;
}
