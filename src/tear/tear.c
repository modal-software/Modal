// tear.c: see tear.h.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/tear.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/futex.h>
#include <sys/syscall.h>
#endif

#if defined(__x86_64__)
#define PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define PAUSE() __asm__ volatile("yield")
#else
#define PAUSE() ((void)0)
#endif

// How long a waiting thread looks before it sleeps: about the cost of a sleep and a wake, so a wait
// costs at most twice the best choice.
#define SPINS 2000

typedef struct
{
    _Alignas(TEAR_LINE) _Atomic uint64_t range; // the jobs it owns: the first in the low 32 bits, the end in the high
    uint64_t rng, jobs, splits; // (only its own worker writes these)
} Slot;

struct Tear
{
    // read by all, written between rounds
    _Alignas(TEAR_LINE) uint32_t workers;
    uint32_t grain, started;
    TearJob *job;
    void *ctx;
    uint64_t rounds, alone;
    int stop, jitter;
    // written during a round: one line each
    _Alignas(TEAR_LINE) _Atomic uint32_t epoch;   // a round starts: it goes up
    _Alignas(TEAR_LINE) _Atomic uint32_t running; // the others still in the round
    Slot slot[TEAR_MAX_WORKERS];
    pthread_t thread[TEAR_MAX_WORKERS];
};

typedef struct
{
    Tear *t;
    uint32_t id;
} Start;

static void sleep_while(_Atomic uint32_t *at, uint32_t seen)
{
#ifdef __linux__
    syscall(SYS_futex, at, FUTEX_WAIT_PRIVATE, seen, NULL, NULL, 0);
#else
    (void)at, (void)seen;
    sched_yield();
#endif
}

static void wake_all(_Atomic uint32_t *at)
{
#ifdef __linux__
    syscall(SYS_futex, at, FUTEX_WAKE_PRIVATE, INT32_MAX, NULL, NULL, 0);
#else
    (void)at;
#endif
}

#define RANGE(lo, hi) ((uint64_t)(hi) << 32 | (lo))
#define LO(r) ((uint32_t)(r))
#define HI(r) ((uint32_t)((r) >> 32))

static uint32_t draw(Slot *s)
{
    s->rng ^= s->rng << 13;
    s->rng ^= s->rng >> 7;
    s->rng ^= s->rng << 17;
    return (uint32_t)(s->rng >> 32);
}

// Takes up to `grain` jobs from the low end of a range this worker owns. 0: it is empty.
static uint32_t take(Slot *s, uint32_t grain, uint32_t *first)
{
    uint64_t r = atomic_load_explicit(&s->range, memory_order_relaxed);
    while (LO(r) < HI(r))
    {
        uint32_t n = HI(r) - LO(r) < grain ? HI(r) - LO(r) : grain;
        if (atomic_compare_exchange_weak_explicit(&s->range, &r, RANGE(LO(r) + n, HI(r)), memory_order_relaxed,
                                                  memory_order_relaxed))
        {
            *first = LO(r);
            return n;
        }
    }
    return 0;
}

// Takes the upper half of the longest range another worker owns. A range never comes back to a value
// it had (its first job was run), so the exchange cannot take a range that changed and changed back.
static int split(Tear *t, uint32_t id)
{
    for (;;)
    {
        uint32_t best = 0, from = 0;
        uint64_t r = 0;
        for (uint32_t i = 0; i < t->workers; i++)
        {
            uint64_t o = i == id ? 0 : atomic_load_explicit(&t->slot[i].range, memory_order_relaxed);
            if (LO(o) < HI(o) && HI(o) - LO(o) > best)
            {
                best = HI(o) - LO(o);
                from = i;
                r = o;
            }
        }
        if (!best)
        {
            return 0;
        }
        uint32_t k = LO(r) + best / 2;
        if (atomic_compare_exchange_strong_explicit(&t->slot[from].range, &r, RANGE(LO(r), k), memory_order_relaxed,
                                                    memory_order_relaxed))
        {
            atomic_store_explicit(&t->slot[id].range, RANGE(k, HI(r)), memory_order_relaxed);
            t->slot[id].splits++;
            return 1;
        }
    }
}

static void work(Tear *t, uint32_t id)
{
    Slot *s = &t->slot[id];
    do
    {
        uint32_t first, n;
        while ((n = take(s, t->grain, &first)))
        {
            if (t->jitter && draw(s) % 4 == 0) // (a test: the order the ranges end in changes)
            {
                for (uint32_t k = draw(s) % 20000; k; k--)
                {
                    PAUSE();
                }
            }
            for (uint32_t i = first; i < first + n; i++)
            {
                t->job(t->ctx, i, id);
            }
            s->jobs += n;
        }
    } while (split(t, id));
}

static void *worker(void *arg)
{
    Start s = *(Start *)arg;
    free(arg);
    Tear *t = s.t;
    for (uint32_t seen = 0;;)
    {
        uint32_t spins = SPINS, now;
        while ((now = atomic_load_explicit(&t->epoch, memory_order_acquire)) == seen)
        {
            if (spins)
            {
                spins--;
                PAUSE();
            }
            else
            {
                sleep_while(&t->epoch, seen);
            }
        }
        seen = now;
        if (t->stop)
        {
            return NULL;
        }
        work(t, s.id);
        // (release: what the jobs wrote is seen by the caller, who reads `running` with acquire)
        if (atomic_fetch_sub_explicit(&t->running, 1, memory_order_release) == 1)
        {
            wake_all(&t->running);
        }
    }
}

Tear *tear_open(uint32_t workers)
{
    Tear *t = aligned_alloc(TEAR_LINE, sizeof(Tear));
    if (!t)
    {
        return NULL;
    }
    *t = (Tear){.jitter = getenv("TEAR_JITTER") != NULL};
    if (!workers)
    {
        long n = 1;
#ifdef __linux__
        cpu_set_t set;
        n = sched_getaffinity(0, sizeof(set), &set) == 0 ? CPU_COUNT(&set) : 1;
#else
        n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
        workers = n > 0 ? (uint32_t)n : 1;
    }
    t->workers = workers < TEAR_MAX_WORKERS ? workers : TEAR_MAX_WORKERS;
    for (uint32_t i = 0; i < t->workers; i++)
    {
        const char *seed = getenv("TEAR_JITTER");
        t->slot[i].rng = 0x9E3779B97F4A7C15ull * (i + 1 + (seed ? strtoull(seed, NULL, 10) * 64 : 0));
    }
    return t;
}

uint32_t tear_workers(const Tear *t)
{
    return t->workers;
}

static void start_threads(Tear *t)
{
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, (size_t)64 << 20); // (address space: a page is given when touched)
    uint32_t n = 1;
    for (; n < t->workers; n++)
    {
        Start *s = malloc(sizeof(Start));
        if (!s)
        {
            break;
        }
        *s = (Start){t, n};
        if (pthread_create(&t->thread[n], &at, worker, s))
        {
            free(s);
            break; // (fewer workers than asked: the result is the same)
        }
    }
    pthread_attr_destroy(&at);
    t->workers = n;
    t->started = 1;
}

int tear_call(Tear *t, uint32_t n, uint32_t grain, TearJob *job, void *ctx)
{
    grain = grain && !t->jitter ? grain : 1; // (a test: even three jobs are split)
    if (n > grain && t->workers > 1 && !t->started)
    {
        start_threads(t);
    }
    if (n <= grain || t->workers < 2)
    {
        return 0;
    }
    t->job = job;
    t->ctx = ctx;
    t->grain = grain;
    t->rounds++;
    for (uint32_t i = 0; i < t->workers; i++)
    {
        uint32_t lo = (uint32_t)((uint64_t)n * i / t->workers), hi = (uint32_t)((uint64_t)n * (i + 1) / t->workers);
        atomic_store_explicit(&t->slot[i].range, RANGE(lo, hi), memory_order_relaxed);
    }
    atomic_store_explicit(&t->running, t->workers - 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&t->epoch, 1, memory_order_release);
    wake_all(&t->epoch);
    return 1;
}

void tear_join(Tear *t)
{
    work(t, 0);
    uint32_t spins = SPINS, left;
    while ((left = atomic_load_explicit(&t->running, memory_order_acquire)))
    {
        if (spins)
        {
            spins--;
            PAUSE();
        }
        else
        {
            sleep_while(&t->running, left);
        }
    }
}

void tear_run(Tear *t, uint32_t n, uint32_t grain, TearJob *job, void *ctx)
{
    if (tear_call(t, n, grain, job, ctx))
    {
        tear_join(t);
        return;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        job(ctx, i, 0);
    }
    t->alone += n;
}

TearStats tear_stats(const Tear *t)
{
    TearStats s = {t->rounds, t->alone, 0};
    for (uint32_t i = 0; i < t->workers; i++)
    {
        s.jobs += t->slot[i].jobs;
        s.splits += t->slot[i].splits;
    }
    return s;
}

void tear_close(Tear *t)
{
    if (t->started)
    {
        t->stop = 1;
        atomic_fetch_add_explicit(&t->epoch, 1, memory_order_release);
        wake_all(&t->epoch);
        for (uint32_t i = 1; i < t->workers; i++)
        {
            pthread_join(t->thread[i], NULL);
        }
    }
    free(t);
}
