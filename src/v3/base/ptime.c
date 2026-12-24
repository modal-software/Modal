// ptime.c: see ptime.h.
#include "v3/base/ptime.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int ptime_on;
static struct timespec last;
static Tear *engine;
static TearWatch before;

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

void ptime_workers(Tear *t)
{
    if (ptime_on && t != engine)
    {
        engine = t;
        tear_watch(t);
        before = tear_watched(t);
    }
}

void ptime_report(const char *name)
{
    struct timespec t;
    now(&t);
    double us =
        (double)(t.tv_sec - last.tv_sec) * 1e6 + (double)(t.tv_nsec - last.tv_nsec) / 1e3;
    fprintf(stderr, "ptime %-22s %8.1f us", name, us);
    if (engine)
    {
        TearWatch w = tear_watched(engine);
        double busy = 0, alone = us - (double)(w.inside - before.inside) / 1e3;
        for (uint32_t i = 0; i < tear_workers(engine); i++)
        {
            busy += (double)(w.busy[i] - before.busy[i]) / 1e3;
        }
        alone = alone > 0 ? alone : 0;
        fprintf(stderr, "  cores %4.2f  alone %8.1f us", us > 0 ? (busy + alone) / us : 0, alone);
        const struct
        {
            const char *what;
            uint64_t n;
        } counts[] = {{"jobs", w.jobs - before.jobs},
                      {"moved", w.moved - before.moved},
                      {"tasks", w.tasks - before.tasks},
                      {"waits", w.waits - before.waits},
                      {"blocks", w.blocks - before.blocks}};
        for (size_t i = 0; i < sizeof(counts) / sizeof(*counts); i++)
        {
            if (counts[i].n)
            {
                fprintf(stderr, "  %s %llu", counts[i].what, (unsigned long long)counts[i].n);
            }
        }
        before = w;
    }
    fputc('\n', stderr);
    now(&last);
}
