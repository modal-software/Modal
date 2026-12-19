// ptime.c: see ptime.h.
#include "v3/base/ptime.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int ptime_on;
static struct timespec last;

static void now(struct timespec *t)
{
    clock_gettime(CLOCK_MONOTONIC, t);
}

void ptime_init(void)
{
    ptime_on = getenv("MODAL3_PTIME") != NULL;
    if (ptime_on)
    {
        now(&last);
    }
}

void ptime_report(const char *name)
{
    struct timespec t;
    now(&t);
    fprintf(stderr, "ptime %-14s %8.1f us\n", name,
            (double)(t.tv_sec - last.tv_sec) * 1e6 + (double)(t.tv_nsec - last.tv_nsec) / 1e3);
    now(&last);
}
