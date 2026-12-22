// test.c: the engine alone. Every job runs once, with any number of workers and any size of grain,
// and a round that needs nobody else makes no thread.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/tear.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

// ---- green tasks: a graph found on the way ------------------------------------------------------
//
// Node i needs i/2 and i/3: it makes them if nobody did, waits, and gives its value; some read "the
// disk" first. The first task asks for them in order.
enum
{
    NODES = 3000
};
typedef struct
{
    TearCell cell;
    _Atomic uint32_t asked;
    uint32_t i, runs, moved, crooked;
    uint64_t value;
    double keep;
} Dep;

static Dep dep[NODES];
static uint32_t dep_block; // one in so many makes a call that blocks

static void slow(void *arg)
{
    usleep(20);
    ((Dep *)arg)->value += 1;
}

static void dep_task(TearGreen *g, void *ctx);

static Dep *need(TearGreen *g, uint32_t i)
{
    if (!atomic_exchange(&dep[i].asked, 1))
    {
        tear_spawn(g, dep_task, &dep[i], 100);
    }
    return &dep[i];
}

static void dep_task(TearGreen *g, void *ctx)
{
    Dep *d = ctx;
    uint32_t w = tear_worker(g);
    double x = (double)d->i * 1.5; // (a value in a register over the waits)
    d->runs++;
    d->crooked = (uintptr_t)__builtin_frame_address(0) % 16 != 0; // (a stack that starts wrong)
    if (dep_block && d->i % dep_block == 0)
    {
        tear_block(g, slow, d);
    }
    if (d->i > 1)
    {
        Dep *a = need(g, d->i / 2), *b = need(g, d->i / 3);
        tear_wait(g, &a->cell);
        tear_wait(g, &b->cell);
        d->value += a->value * 31 + b->value * 17;
    }
    d->value += d->i;
    d->keep = x;
    d->moved = w != tear_worker(g);
    tear_fill(g, &d->cell);
}

static void in_order(TearGreen *g, void *ctx)
{
    uint64_t *h = ctx;
    for (uint32_t i = NODES; i-- > NODES / 2;)
    {
        need(g, i);
    }
    for (uint32_t i = NODES / 2; i < NODES; i++)
    {
        tear_wait(g, &dep[i].cell);
        *h = (*h ^ dep[i].value) * 0x100000001B3ull;
    }
    *h += tear_worker(g) != 0;
}

static void forever(TearGreen *g, void *ctx)
{
    tear_wait(g, ctx);
}

static void two_forever(TearGreen *g, void *ctx)
{
    tear_spawn(g, forever, ctx, 1);
    tear_spawn(g, forever, ctx, 1);
}

// Tasks that went ahead of what is over: one that began ends, one that did not never runs, and the
// graph goes on after them.
static Dep after;

static void ahead(TearGreen *g, void *ctx)
{
    Dep *d = ctx;
    if (dep_block && d->i % dep_block == 0)
    {
        tear_block(g, slow, d);
    }
    tear_fill(g, &d->cell);
    d->runs++;
}

static void drops(TearGreen *g, void *ctx)
{
    (void)ctx;
    for (uint32_t i = 0; i < NODES; i++)
    {
        tear_spawn(g, ahead, &dep[i], 100);
    }
    tear_wait(g, &dep[NODES / 10].cell);
    tear_drop(g);
    tear_spawn(g, ahead, &after, 100);
    tear_wait(g, &after.cell);
}

static void dep_clear(void)
{
    memset(dep, 0, sizeof dep);
    for (uint32_t i = 0; i < NODES; i++)
    {
        dep[i].i = i;
    }
}

static int dropped(Tear *t, uint32_t workers)
{
    dep_clear();
    after = (Dep){0};
    TearGreenStats st;
    int bad = tear_green(t, drops, NULL, 1000, &st) != 0;
    uint32_t ran = 0;
    for (uint32_t i = 0; i < NODES; i++)
    {
        ran += dep[i].runs;
        bad += dep[i].runs > 1 || dep[i].runs != dep[i].cell.full;
    }
    bad += st.tasks != ran + 2 || after.runs != 1; // (and the first task, and the one after)
    // one worker makes them in the order they were asked for, up to the one waited for
    bad += workers == 1 && !dep_block && !getenv("TEAR_JITTER") && ran != NODES / 10 + 1;
    return bad;
}

static int green(int *runs)
{
    int bad = 0;
    for (dep_block = 0; dep_block < 60; dep_block += 25)
    {
        uint64_t want = 0;
        for (uint32_t w = 1; w <= 9; w++, ++*runs)
        {
            Tear *t = tear_open(w);
            uint64_t h = 1;
            dep_clear();
            TearGreenStats st;
            bad += tear_green(t, in_order, &h, 1000, &st) != 0;
            bad += st.tasks < NODES / 2 || st.waits == 0 || (dep_block != 0) != (st.blocks != 0);
            for (uint32_t i = 0; i < NODES; i++)
            {
                bad += dep[i].runs != dep[i].asked || dep[i].moved || dep[i].crooked ||
                       (dep[i].runs && dep[i].keep != i * 1.5);
            }
            want = want ? want : h;
            bad += h != want;
            // a cell nobody fills is said, not waited for; and the engine goes on after it
            TearCell never = {0};
            bad += tear_green(t, two_forever, &never, 0, NULL) != 2;
            bad += dropped(t, w);
            tear_run(t, 0, 1, job, NULL);
            tear_close(t);
        }
    }
    return bad;
}

int main(void)
{
    enum
    {
        N = 20000
    };
    Ctx c = {malloc(N * sizeof(uint32_t)), malloc(N * sizeof(uint64_t)), 2000};
    static const uint32_t sizes[] = {0, 1, 2, 3, 63, 64, 65, 1000, N},
                          grains[] = {0, 1, 7, 64, 5000};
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
    bad += !getenv("TEAR_JITTER") && tear_stats(t).rounds != 0; // (jitter splits even these)
    tear_close(t);
    int graphs = 0, green_bad = green(&graphs);
    printf("tear: %d rounds, %d wrong; %d graphs of green tasks, %d wrong\n", runs, bad, graphs,
           green_bad);
    bad += green_bad;
    free(c.ran);
    free(c.out);
    return bad != 0;
}
