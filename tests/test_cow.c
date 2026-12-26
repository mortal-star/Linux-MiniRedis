#define _POSIX_C_SOURCE 200809L

#include "kvstore.h"
#include "persistence.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void print_proc_smaps_summary(const char *label, pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/smaps_rollup", (long)pid);
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        printf("[%s pid=%ld] (smaps_rollup unavailable)\n", label, (long)pid);
        return;
    }

    printf("[%s pid=%ld]\n", label, (long)pid);
    char line[256];
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, "Rss:", 4) == 0 ||
            strncmp(line, "Pss:", 4) == 0 ||
            strncmp(line, "Shared_Clean:", 13) == 0 ||
            strncmp(line, "Shared_Dirty:", 13) == 0 ||
            strncmp(line, "Private_Clean:", 14) == 0 ||
            strncmp(line, "Private_Dirty:", 14) == 0) {
            printf("  %s", line);
        }
    }
    fclose(fp);
}

int main(int argc, char *argv[]) {
    const char *rdb_path = (argc > 1) ? argv[1] : "/tmp/miniredis_cow_test.rdb";
    unlink(rdb_path);

    /* Populate ~15,000 entries (~2+ MB heap) to make COW page metrics clearly observable */
    const int N = 15000;
    kv_set("name", "Alice");
    char kbuf[64], vbuf[128];
    for (int i = 0; i < N; ++i) {
        snprintf(kbuf, sizeof(kbuf), "cow_key_%05d", i);
        snprintf(vbuf, sizeof(vbuf), "initial_payload_%05d_padding_for_cow_pages", i);
        assert(kv_set(kbuf, vbuf) == KV_OK);
    }

    puts("=== Before fork ===");
    print_proc_smaps_summary("Parent", getpid());
    int p2c[2]; /* parent -> child: tell child when parent has finished mutating */
    int c2p[2]; /* child -> parent: tell parent child has started and paused before kv_save */
    assert(pipe(p2c) == 0);
    assert(pipe(c2p) == 0);

    fflush(NULL);
    pid_t pid = fork();
    assert(pid >= 0);

    if (pid == 0) {
        close(p2c[1]);
        close(c2p[0]);

        char sig = 'R';
        assert(write(c2p[1], &sig, 1) == 1);
        close(c2p[1]);

        /* Wait until parent has modified its memory and measured /proc */
        assert(read(p2c[0], &sig, 1) == 1);
        close(p2c[0]);

        int rc = kv_save(rdb_path);
        _exit(rc == PERSIST_OK ? 0 : 1);
    }

    close(p2c[0]);
    close(c2p[1]);

    char sig = 0;
    assert(read(c2p[0], &sig, 1) == 1);
    close(c2p[0]);

    printf("=== Before Parent Mutation (right after fork) ===\n");
    print_proc_smaps_summary("Parent", getpid());
    print_proc_smaps_summary("Child ", pid);

    /* Mutate parent's memory while child is still alive and holding pre-fork snapshot */
    assert(kv_set("name", "Bob") == KV_OK);
    for (int i = 0; i < N; ++i) {
        snprintf(kbuf, sizeof(kbuf), "cow_key_%05d", i);
        snprintf(vbuf, sizeof(vbuf), "mutated_payload_%05d_after_fork_triggered_cow", i);
        assert(kv_set(kbuf, vbuf) == KV_OK);
    }

    printf("\n=== After Parent Mutated %d Keys (Copy-on-Write triggered) ===\n", N + 1);
    print_proc_smaps_summary("Parent", getpid());
    print_proc_smaps_summary("Child ", pid);

    /* Let child proceed with kv_save(rdb_path) */
    sig = 'G';
    assert(write(p2c[1], &sig, 1) == 1);
    close(p2c[1]);

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* Verify parent memory still has Bob, while RDB snapshot saved Alice */
    char out[256];
    assert(kv_get("name", out, sizeof(out)) == KV_OK);
    assert(strcmp(out, "Bob") == 0);

    kv_free();
    assert(kv_load(rdb_path) == PERSIST_OK);
    assert(kv_get("name", out, sizeof(out)) == KV_OK);
    assert(strcmp(out, "Alice") == 0);
    assert(kv_count() == (size_t)N + 1);
    for (int i = 0; i < N; ++i) {
        snprintf(kbuf, sizeof(kbuf), "cow_key_%05d", i);
        snprintf(vbuf, sizeof(vbuf), "initial_payload_%05d_padding_for_cow_pages", i);
        assert(kv_get(kbuf, out, sizeof(out)) == KV_OK);
        assert(strcmp(out, vbuf) == 0);
    }

    kv_free();
    unlink(rdb_path);
    printf("\nPASS: COW isolation verified (Parent='Bob', Snapshot='Alice', %d keys intact)!\n", N + 1);
    return 0;
}
