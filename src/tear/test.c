// test.c: the engine alone. Every job runs once, with any number of workers and any size of grain, and
// a round that needs nobody else makes no thread.
#include "tear/tear.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    uint32_t *ran; // written by the job's number, with no atomic: a job that ran twice is a race
    uint64_t *out;
    uint32_t skew;
} Ctx;

static void job(void *ctx, uint32_t i, uint32_t worker)
{
    Ctx *c = ctx;
    (void)worker;
    uint64_t h = i;
    for (uint32_t k = i % 97 == 0 ? c->skew : 8; k; k--)
    {
        h = (h ^ h >> 29) * 0xBF58476D1CE4E5B9ull;
    }
    c->ran[i]++;
    c->out[i] = h;
}

int main(void)
{
    enum { N = 20000 };
    Ctx c = {malloc(N * sizeof(uint32_t)), malloc(N * sizeof(uint64_t)), 2000};
    static const uint32_t sizes[] = {0, 1, 2, 3, 63, 64, 65, 1000, N}, grains[] = {0, 1, 7, 64, 5000};
    int bad = 0, runs = 0;
    uint64_t want[sizeof(sizes) / sizeof(*sizes)] = {0};
    for (uint32_t w = 1; w <= 9; w++)
    {
        Tear *t = tear_open(w);
        for (uint32_t s = 0; s < sizeof(sizes) / sizeof(*sizes); s++)
        {
            for (uint32_t g = 0; g < sizeof(grains) / sizeof(*grains); g++, runs++)
            {
                memset(c.ran, 0, N * sizeof(uint32_t));
                tear_run(t, sizes[s], grains[g], job, &c);
                uint64_t h = 1;
                for (uint32_t i = 0; i < N; i++)
                {
                    bad += c.ran[i] != (i < sizes[s]);
                    h = i < sizes[s] ? (h ^ c.out[i]) * 0x100000001B3ull : h;
                }
                want[s] = want[s] ? want[s] : h;
                bad += h != want[s];
            }
        }
        tear_close(t);
    }
    Tear *t = tear_open(4);
    tear_run(t, 64, 64, job, &c);
    bad += tear_stats(t).rounds != 0;
    tear_close(t);
    printf("tear: %d rounds, %d wrong\n", runs, bad);
    free(c.ran);
    free(c.out);
    return bad != 0;
}
