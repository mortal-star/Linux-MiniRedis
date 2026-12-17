#include "kvstore.h"
#include "persistence.h"
#include "protocol.h"
#ifdef MINIREDIS_MODE_SERVER
#include "server.h"
#endif

#include <stdio.h>

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

#ifdef MINIREDIS_MODE_SERVER
    printf("MiniRedis server scaffold ready. (TODO: Lab 3 & Lab 4)\n");
#else
    printf("MiniRedis CLI scaffold ready. (TODO: Lab 1 & Lab 2)\n");
#endif

    kv_free();
    return 0;
}
