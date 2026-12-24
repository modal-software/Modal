// test.c: the engine alone. Every job runs once, with any number of workers and any size of grain,
// and a round that needs nobody else makes no thread.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/tear.h"

#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

// ---- jobs that find jobs ------------------------------------------------------------------------
//
// Node i leads to some others, and many lead to the same one: each that the first leads to runs
// once, and no other does.
enum
{
    FOUND = 20000,
    MEET = 0, // branches that meet again
    CHAIN,    // each leads to the next
    STAR,     // the first leads to all, and ends after them: a long job, that keeps nobody waiting
    LINE      // each leads to the next, and some end after that one began: another has to run it
};

typedef struct
{
    _Atomic uint32_t asked, began;
    uint32_t i, runs, reached; // (reached: by a walk of one thread)
    uint64_t value;
} Found;

static Found found[FOUND];
static uint32_t found_n, found_shape;
static _Atomic uint32_t found_ran;
static int found_others;        // others run too
static _Atomic int found_wrong; // the first waited for them in vain; or many jobs came together

static uint32_t leads_to(uint32_t i, uint32_t *to)
{
    uint32_t n = 0;
    if (found_shape == MEET)
    {
        to[n++] = 2 * i + 1;
        to[n++] = 2 * i + 2;
        to[n++] = i % 3 ? i / 2 : i * 5 + 7;
        to[n++] = i % 11 ? i : (i * 31 + 5) % found_n;
    }
    else if (found_shape != STAR)
    {
        to[n++] = i % 13 == 11 ? i + 2 : i + 1;
    }
    for (uint32_t k = 1; found_shape == STAR && i == 0 && k < found_n; k++)
    {
        to[n++] = k;
    }
    uint32_t in = 0;
    for (uint32_t k = 0; k < n; k++)
    {
        to[in] = to[k];
        in += to[k] < found_n && to[k] % 13 != 12; // (some are never led to)
    }
    return in;
}

// A job waits for the others, that must do their part while it runs.
static void wait_for(const _Atomic uint32_t *count, uint32_t want)
{
    time_t end = time(NULL) + 8;
    while (found_others && atomic_load(count) < want && !found_wrong)
    {
        sched_yield();
        if (time(NULL) > end)
        {
            found_wrong = 1;
        }
    }
}

// The first job of a STAR gives the others these, and goes on when they are done.
static void give_and_wait(TearGrow *g, uint32_t worker, void **jobs, uint32_t n)
{
    uint32_t want = atomic_load(&found_ran) + n;
    tear_found(g, worker, jobs, n);
    wait_for(&found_ran, want);
}

static void found_one(TearGrow *g, Found *f, uint32_t worker)
{
    uint32_t few[4], *to = found_shape == STAR && !f->i ? malloc(found_n * sizeof(uint32_t)) : few;
    uint32_t n = leads_to(f->i, to), fresh = 0;
    atomic_store(&f->began, 1);
    void **jobs = calloc(n + 1, sizeof(void *));
    for (uint32_t k = 0; k < n; k++)
    {
        if (!atomic_exchange(&found[to[k]].asked, 1))
        {
            jobs[fresh++] = &found[to[k]];
        }
    }
    if (to == few)
    {
        int is_long = found_shape == LINE && f->i % 16 == 0 && fresh;
        usleep(is_long && found_others && f->i % 512 == 0 ? 2000 : 0); // (the others sleep)
        tear_found(g, worker, jobs, fresh);
        if (is_long)
        {
            tear_help(g, worker);
            wait_for(&((Found *)jobs[0])->began, 1);
        }
    }
    else
    {
        free(to);
        give_and_wait(g, worker, jobs, fresh / 2);
        usleep(found_others ? 2000 : 0); // (they have nothing to do, and sleep)
        give_and_wait(g, worker, jobs + fresh / 2, fresh - fresh / 2);
    }
    free(jobs);
    uint64_t h = f->i;
    for (uint32_t k = f->i % 97 == 0 ? 2000 : 8; k; k--)
    {
        h = (h ^ h >> 29) * 0xBF58476D1CE4E5B9ull;
    }
    f->runs++;
    f->value = h;
    atomic_fetch_add(&found_ran, 1);
}

static void found_job(TearGrow *g, void *ctx, void *const *jobs, uint32_t n, uint32_t worker)
{
    const uint32_t *grain = ctx;
    if (n > *grain)
    {
        found_wrong = 1;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        found_one(g, jobs[i], worker);
    }
}

static uint32_t walk_found(void)
{
    static uint32_t line[FOUND], to[FOUND];
    uint32_t end = 1;
    line[0] = 0;
    found[0].reached = 1;
    for (uint32_t at = 0; at < end; at++)
    {
        for (uint32_t k = 0, n = leads_to(line[at], to); k < n; k++)
        {
            if (!found[to[k]].reached)
            {
                found[to[k]].reached = 1;
                line[end++] = to[k];
            }
        }
    }
    return end;
}

static int grow(int *runs)
{
    static const uint32_t sizes[] = {1, 2, 3, 40, 1000, FOUND};
    int bad = 0;
    for (uint32_t w = 1; w <= 9; w++)
    {
        Tear *t = tear_open(w);
        for (found_shape = MEET; found_shape <= LINE; found_shape++)
        {
            for (uint32_t s = 0; s < sizeof(sizes) / sizeof(*sizes); s++, ++*runs)
            {
                found_n = sizes[s];
                memset(found, 0, sizeof found);
                for (uint32_t i = 0; i < FOUND; i++)
                {
                    found[i].i = i;
                }
                found[0].asked = 1;
                found_ran = 0;
                found_others = w > 1 && found_n > 40;
                uint32_t want = walk_found();
                TearGrowStats st;
                uint32_t grain = w % 3 == 0 ? 1 : w % 3 == 1 ? 16 : TEAR_MAX_GRAIN;
                tear_grow(t, &found[0], grain, 32, found_job, &grain, &st);
                bad += st.jobs != want || found_ran != want || st.workers > w || found_wrong;
                for (uint32_t i = 0; i < FOUND; i++)
                {
                    bad += found[i].runs != found[i].reached;
                }
            }
        }
        tear_close(t);
    }
    Tear *t = tear_open(4); // what is not worth it makes no thread
    found_shape = CHAIN;
    memset(found, 0, sizeof found);
    uint32_t grain = 16;
    tear_grow(t, &found[0], grain, 32, found_job, &grain, NULL);
    bad += !getenv("TEAR_JITTER") && tear_stats(t).rounds != 0;
    tear_close(t);
    return bad;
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

// Tasks that went ahead of what is over: one that began ends, with what it asked for; one that did
// not never runs; and the graph goes on after them.
static Dep after, part[NODES];

static void one_part(TearGreen *g, void *ctx)
{
    Dep *d = ctx;
    d->runs++;
    tear_fill(g, &d->cell);
}

static void ahead(TearGreen *g, void *ctx)
{
    Dep *d = ctx;
    if (dep_block && d->i % dep_block == 0)
    {
        tear_block(g, slow, d);
    }
    if (d->i % 7 == 0)
    {
        tear_spawn(g, one_part, &part[d->i], 100);
        tear_wait(g, &part[d->i].cell);
    }
    tear_fill(g, &d->cell);
    d->runs++;
}

static void drops(TearGreen *g, void *ctx)
{
    (void)ctx;
    for (uint32_t i = 0; i < NODES; i++)
    {
        tear_ahead(g, ahead, &dep[i], 100);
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
    memset(part, 0, sizeof part);
    after = (Dep){.i = 25}; // (one that makes a call, when some do, and asks for no part)
    TearGreenStats st;
    int bad = tear_green(t, drops, NULL, 1000, &st) != 0;
    uint32_t ran = 0, parts = 0;
    for (uint32_t i = 0; i < NODES; i++)
    {
        ran += dep[i].runs;
        parts += part[i].runs;
        bad += dep[i].runs > 1 || dep[i].runs != dep[i].cell.full;
        bad += part[i].runs != (i % 7 == 0 ? dep[i].runs : 0);
    }
    bad += st.tasks != ran + parts + 2 || after.runs != 1; // (2: the first task, and `after`)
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
    int grown = 0, grow_bad = grow(&grown), graphs = 0, green_bad = green(&graphs);
    printf("tear: %d rounds, %d wrong; %d graphs of jobs, %d wrong; "
           "%d graphs of green tasks, %d wrong\n",
           runs, bad, grown, grow_bad, graphs, green_bad);
    bad += grow_bad + green_bad;
    free(c.ran);
    free(c.out);
    return bad != 0;
}
