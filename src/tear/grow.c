// grow.c: jobs that find jobs; see tear.h.
//
// Each worker has a list of what it found, and runs it from its beginning. One with nothing left
// takes the upper half of the longest of the others' lists, whatever its owner is doing: a long job
// keeps nobody waiting for what it found before. A list has a lock; others ask for it at a theft.
//
// Who finds nothing to take is hungry. Only its owner adds to a list, and the hungry have theirs
// empty: when all who came are hungry, no job is left and none runs that could find one: the end.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/tear.h"
#include "tear/watch.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__)
#define PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define PAUSE() __asm__ volatile("yield")
#else
#define PAUSE() ((void)0)
#endif

#define SPINS 1000 // how long a hungry worker looks at the lists before it sleeps

typedef struct
{
    _Alignas(TEAR_LINE) pthread_mutex_t lock;
    void **job; // those not run yet are [at, end)
    uint32_t at, end, cap;
    _Atomic uint32_t left;      // end - at, for who looks from outside
    uint64_t rng, jobs, thefts; // (only its owner's)
} List;

struct TearGrow
{
    Tear *t;
    TearGrowJob *run;
    void *ctx;
    uint32_t workers, grain, worth;
    int jitter;
    TearWatch *watch;
    int called; // the others were called (only the caller, worker 0, asks)
    // written when a list ends
    _Alignas(TEAR_LINE) _Atomic uint32_t hungry;
    _Atomic uint32_t over;
    uint32_t came, held; // (under the lock)
    pthread_mutex_t lock;
    pthread_cond_t change;
    List w[TEAR_MAX_WORKERS + 1]; // (the last is nobody's: jobs that tear_let brought back)
};

static _Noreturn void no_memory(void)
{
    fprintf(stderr, "tear: no memory for a list of jobs\n");
    exit(70);
}

static uint32_t draw(List *l, uint32_t n)
{
    l->rng = l->rng * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)(l->rng >> 33) % n;
}

// A wider array, for n jobs or more: the ones not run yet come first in it.
static void widen(List *l, uint32_t n)
{
    uint32_t cap = n < 32 ? 64 : 2 * n, left = l->end - l->at;
    void **job = malloc(cap * sizeof(void *));
    if (!job)
    {
        no_memory();
    }
    if (left)
    {
        memcpy(job, l->job + l->at, left * sizeof(void *));
    }
    free(l->job);
    l->job = job;
    l->cap = cap;
}

// Room for n more after the last. (When what is left moves down, at least as many were run.)
static void room(List *l, uint32_t n)
{
    uint32_t left = l->end - l->at;
    if (l->end + n <= l->cap)
    {
        return;
    }
    if (left + n <= l->cap / 2)
    {
        memmove(l->job, l->job + l->at, left * sizeof(void *));
    }
    else
    {
        widen(l, left + n);
    }
    l->at = 0;
    l->end = left;
}

static void wake(TearGrow *g)
{
    pthread_mutex_lock(&g->lock);
    pthread_cond_broadcast(&g->change);
    pthread_mutex_unlock(&g->lock);
}

// Jobs are in the worker's list: who sleeps hungry may take some, but not the only one, which its
// owner is about to run. Either the hungry one sees them (it counted itself, then looked), or it is
// seen here (`left` is written, then the count read).
static void tell(TearGrow *g, const List *l)
{
    if (atomic_load(&g->hungry) && atomic_load(&l->left) > 1)
    {
        wake(g);
    }
}

static void loop_job(void *ctx, uint32_t job, uint32_t worker);

void tear_help(TearGrow *g, uint32_t worker)
{
    if (worker == 0 && !g->called) // (another one is here because they were called)
    {
        g->called = g->workers > 1 && tear_call(g->t, g->workers, 1, loop_job, g);
    }
    else if (atomic_load(&g->hungry))
    {
        wake(g);
    }
}

void tear_found(TearGrow *g, uint32_t worker, void *const *jobs, uint32_t n)
{
    if (!n)
    {
        return;
    }
    List *l = &g->w[worker];
    pthread_mutex_lock(&l->lock);
    room(l, n);
    memcpy(l->job + l->end, jobs, n * sizeof(void *));
    l->end += n;
    uint32_t left = l->end - l->at;
    atomic_store(&l->left, left);
    pthread_mutex_unlock(&l->lock);
    if (worker == 0 && !g->called)
    {
        if (left > g->worth)
        {
            tear_help(g, 0);
        }
        return;
    }
    tell(g, l);
}

// Is it over? Asked, with the lock held, by who changes one of the three: all are hungry, no job is
// held, and none that was held is waiting to be taken.
static void end(TearGrow *g)
{
    if (atomic_load(&g->hungry) == g->came && !g->held &&
        !atomic_load(&g->w[TEAR_MAX_WORKERS].left))
    {
        atomic_store(&g->over, 1);
        pthread_cond_broadcast(&g->change);
    }
}

void tear_hold(TearGrow *g)
{
    pthread_mutex_lock(&g->lock);
    g->held++;
    pthread_mutex_unlock(&g->lock);
}

void tear_let(TearGrow *g, void *job)
{
    List *l = &g->w[TEAR_MAX_WORKERS];
    pthread_mutex_lock(&l->lock);
    room(l, 1);
    l->job[l->end++] = job;
    atomic_store(&l->left, l->end - l->at);
    pthread_mutex_unlock(&l->lock);
    // (It is in the list before it is held no more: the end is not seen between.)
    pthread_mutex_lock(&g->lock);
    g->held--;
    end(g); // (it may have been taken and run already, and all be hungry again)
    pthread_cond_broadcast(&g->change);
    pthread_mutex_unlock(&g->lock);
}

// The next jobs of the worker's list, into `job`: `grain` of them, or half of what is left when
// that is less, for the others may have nothing to do. Returns how many.
static uint32_t take(TearGrow *g, List *l, void **job)
{
    pthread_mutex_lock(&l->lock);
    uint32_t left = l->end - l->at, n = left / 2 < g->grain ? (left + 1) / 2 : g->grain;
    if (g->jitter && n) // (a test: any may be the next, and any number of them)
    {
        n = 1 + draw(l, n);
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t k = l->at + i + draw(l, left - i);
            void *other = l->job[k];
            l->job[k] = l->job[l->at + i];
            l->job[l->at + i] = other;
        }
    }
    if (n)
    {
        memcpy(job, l->job + l->at, n * sizeof(void *));
        l->at += n;
        atomic_store_explicit(&l->left, left - n, memory_order_relaxed);
    }
    pthread_mutex_unlock(&l->lock);
    return n;
}

static uint32_t longest(TearGrow *g, uint32_t *from)
{
    uint32_t best = 0;
    for (uint32_t i = 0; i <= g->workers; i++)
    {
        uint32_t of = i < g->workers ? i : TEAR_MAX_WORKERS, n = atomic_load(&g->w[of].left);
        if (n > best)
        {
            best = n;
            *from = of;
        }
    }
    return best;
}

// The worker's list is empty: it takes the upper half of the longest. 0: there is none.
static int steal(TearGrow *g, uint32_t id)
{
    List *l = &g->w[id];
    uint32_t from = 0, n = 0;
    while (!n)
    {
        if (!longest(g, &from))
        {
            return 0;
        }
        List *v = &g->w[from];
        pthread_mutex_lock(&v->lock);
        n = (v->end - v->at + 1) / 2;
        if (n)
        {
            if (n > l->cap)
            {
                widen(l, n); // (of an empty list others read `at` and `end`, not the jobs)
            }
            v->end -= n;
            memcpy(l->job, v->job + v->end, n * sizeof(void *));
            atomic_store_explicit(&v->left, v->end - v->at, memory_order_relaxed);
        }
        pthread_mutex_unlock(&v->lock);
    }
    pthread_mutex_lock(&l->lock);
    l->at = 0;
    l->end = n;
    atomic_store(&l->left, n);
    pthread_mutex_unlock(&l->lock);
    l->thefts++;
    if (id == 0 && !g->called)
    {
        if (n > g->worth) // (many came back together)
        {
            tear_help(g, 0);
        }
        return 1;
    }
    tell(g, l);
    return 1;
}

// The worker has nothing left. Comes back with 1 when it has again, with 0 when it is over.
static int eat(TearGrow *g, uint32_t id)
{
    uint32_t from;
    while (!steal(g, id))
    {
        pthread_mutex_lock(&g->lock);
        uint32_t hungry = atomic_load_explicit(&g->hungry, memory_order_relaxed) + 1;
        atomic_store(&g->hungry, hungry);
        end(g);
        for (uint32_t spins = SPINS; !atomic_load(&g->over) && !longest(g, &from);)
        {
            if (!spins)
            {
                pthread_cond_wait(&g->change, &g->lock);
                continue;
            }
            pthread_mutex_unlock(&g->lock);
            for (; spins && !atomic_load(&g->over) && !longest(g, &from); spins--)
            {
                PAUSE();
            }
            pthread_mutex_lock(&g->lock);
        }
        int over = (int)atomic_load(&g->over);
        if (!over)
        {
            atomic_store(&g->hungry, atomic_load_explicit(&g->hungry, memory_order_relaxed) - 1);
        }
        pthread_mutex_unlock(&g->lock);
        if (over)
        {
            return 0;
        }
    }
    return 1;
}

static void loop(TearGrow *g, uint32_t id)
{
    List *l = &g->w[id];
    void *job[TEAR_MAX_GRAIN];
    do
    {
        for (uint32_t n; (n = take(g, l, job)); l->jobs += n)
        {
            for (uint32_t k = g->jitter && draw(l, 4) == 0 ? draw(l, 20000) : 0; k; k--)
            {
                PAUSE(); // (a test: the order things end in changes)
            }
            const uint64_t from = g->watch ? tear_now() : 0;
            g->run(g, g->ctx, job, n, id);
            if (from)
            {
                g->watch->busy[id] += tear_now() - from;
            }
        }
    } while (eat(g, id));
}

// What the others were called to: each has one loop, and stays in it until it is over.
static void loop_job(void *ctx, uint32_t job, uint32_t worker)
{
    (void)job;
    TearGrow *g = ctx;
    pthread_mutex_lock(&g->lock);
    int over = (int)atomic_load(&g->over);
    g->came += !over;
    pthread_mutex_unlock(&g->lock);
    if (!over)
    {
        loop(g, worker);
    }
}

void tear_grow(Tear *t, void *first, uint32_t grain, uint32_t worth, TearGrowJob *run, void *ctx,
               TearGrowStats *stats)
{
    TearGrow *g = aligned_alloc(TEAR_LINE, sizeof(TearGrow));
    if (!g)
    {
        no_memory();
    }
    const char *seed = getenv("TEAR_JITTER");
    *g = (TearGrow){.t = t,
                    .run = run,
                    .ctx = ctx,
                    .workers = tear_workers(t),
                    .grain = grain < TEAR_MAX_GRAIN ? grain : TEAR_MAX_GRAIN,
                    .worth = seed ? 0 : worth,
                    .jitter = seed != NULL,
                    .came = 1}; // (the caller)
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->change, NULL);
    pthread_mutex_init(&g->w[TEAR_MAX_WORKERS].lock, NULL);
    for (uint32_t i = 0; i < g->workers; i++)
    {
        pthread_mutex_init(&g->w[i].lock, NULL);
        g->w[i].rng = (seed ? strtoull(seed, NULL, 10) : 0) * 1000003 + i;
    }
    tear_watch_in(t);
    tear_watch_in(t); // (the round of the loops)
    g->watch = tear_watch_of(t);
    tear_found(g, 0, &first, 1);
    loop(g, 0);
    if (g->called)
    {
        tear_join(t);
    }
    tear_watch_out(t);
    tear_watch_out(t);
    TearGrowStats st = {0};
    for (uint32_t i = 0; i < g->workers; i++)
    {
        st.jobs += g->w[i].jobs;
        st.thefts += g->w[i].thefts;
        st.workers += g->w[i].jobs != 0;
        free(g->w[i].job);
        pthread_mutex_destroy(&g->w[i].lock);
    }
    if (g->watch)
    {
        g->watch->jobs += st.jobs - (g->called ? g->workers : 0); // (the loops were counted as jobs)
        g->watch->moved += st.thefts;
    }
    free(g->w[TEAR_MAX_WORKERS].job);
    pthread_mutex_destroy(&g->w[TEAR_MAX_WORKERS].lock);
    if (stats)
    {
        *stats = st;
    }
    pthread_cond_destroy(&g->change);
    pthread_mutex_destroy(&g->lock);
    free(g);
}
