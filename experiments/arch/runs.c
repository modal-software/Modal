// runs.c: runs N CMD ARGS...: least and median wall time (us) of a command, by posix_spawn
#define _GNU_SOURCE
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
extern char **environ;
static int by(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }
int main(int argc, char **argv) {
    int n = atoi(argv[1]), st = 0;
    if (argc < 3) return 2;
    double *t = malloc(sizeof(double) * (size_t)n);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    for (int i = 0; i < n; i++) {
        struct timespec a, b; pid_t p;
        clock_gettime(CLOCK_MONOTONIC, &a);
        if (posix_spawnp(&p, argv[2], &fa, 0, argv + 2, environ)) return 1;
        waitpid(p, &st, 0);
        clock_gettime(CLOCK_MONOTONIC, &b);
        t[i] = (double)(b.tv_sec - a.tv_sec) * 1e6 + (double)(b.tv_nsec - a.tv_nsec) / 1e3;
        if (st) { printf("status %d\n", st); return 1; }
    }
    qsort(t, (size_t)n, sizeof *t, by);
    printf("least %8.0f us  median %8.0f us\n", t[0], t[n / 2]);
}
