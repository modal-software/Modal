// A recursive fork without a frame: the second branch is offered to the other workers, the first runs
// here, on the same stack. If nobody took the second, it runs here too. If someone did, this worker
// takes work only from who took it (leapfrogging) until it is done.
//
// usage: joins WORKERS DEPTH GRAIN [skew]    a tree of 2^DEPTH leaves; below GRAIN levels, no fork
// skew: one branch has one level less, the other three less
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { MAX_WORKERS = 64, QUEUE = 1 << 12 };
typedef struct { uint32_t depth; uint64_t seed, sum; _Atomic int taker; _Atomic int done; } Job;
typedef struct
{
    _Atomic int64_t top, bottom;
    Job *_Atomic at[QUEUE];
    uintptr_t base, low; // the stack: where it began, how far it went
    uint64_t forks, stolen;
    char pad[128];
} Worker;
static Worker workers[MAX_WORKERS];
static __thread int me;
static int count, grain, skew;
static _Atomic int over;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
static int push(Worker *w, Job *j)
{
    int64_t b = atomic_load_explicit(&w->bottom, memory_order_relaxed);
    if (b - atomic_load_explicit(&w->top, memory_order_acquire) >= QUEUE)
        return 0; // full: the branch runs here, in its turn
    atomic_store_explicit(&w->at[b % QUEUE], j, memory_order_relaxed);
    atomic_store_explicit(&w->bottom, b + 1, memory_order_release);
    return 1;
}
static Job *pop(Worker *w)
{
    int64_t b = atomic_load_explicit(&w->bottom, memory_order_relaxed) - 1;
    atomic_store_explicit(&w->bottom, b, memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    int64_t t = atomic_load_explicit(&w->top, memory_order_relaxed);
    Job *j = NULL;
    if (t <= b)
    {
        j = atomic_load_explicit(&w->at[b % QUEUE], memory_order_relaxed);
        if (t != b)
            return j;
        if (!atomic_compare_exchange_strong(&w->top, &t, t + 1))
            j = NULL;
    }
    atomic_store_explicit(&w->bottom, b + 1, memory_order_relaxed);
    return j;
}
static Job *steal(Worker *w)
{
    int64_t t = atomic_load_explicit(&w->top, memory_order_acquire);
    atomic_thread_fence(memory_order_seq_cst);
    if (t >= atomic_load_explicit(&w->bottom, memory_order_acquire))
        return NULL;
    Job *j = atomic_load_explicit(&w->at[t % QUEUE], memory_order_relaxed);
    return atomic_compare_exchange_strong(&w->top, &t, t + 1) ? j : NULL;
}

static uint64_t leaf(uint64_t x)
{
    x ^= x >> 31, x *= 0x9e3779b97f4a7c15u, x ^= x >> 29;
    return x & 0xff;
}
static void left_right(uint32_t d, uint32_t *l, uint32_t *r)
{
    *l = d - 1;
    *r = !skew ? d - 1 : d > 3 ? d - 3 : 0;
}
__attribute__((noinline)) static uint64_t serial(uint32_t d, uint64_t seed)
{
    if (!d)
        return leaf(seed);
    uint32_t l, r;
    left_right(d, &l, &r);
    return serial(l, seed * 2) + serial(r, seed * 2 + 1);
}
static uint64_t forked(uint32_t d, uint64_t seed);
static void take(int from)
{
    Job *j = steal(&workers[from]);
    if (!j)
        return;
    atomic_store_explicit(&j->taker, me, memory_order_release);
    workers[me].stolen++;
    j->sum = forked(j->depth, j->seed);
    atomic_store_explicit(&j->done, 1, memory_order_release);
}
__attribute__((noinline)) static uint64_t forked(uint32_t d, uint64_t seed)
{
    Worker *w = &workers[me];
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    if (here < w->low)
        w->low = here;
    if (d <= (uint32_t)grain)
        return serial(d, seed);
    uint32_t l, r;
    left_right(d, &l, &r);
    Job j = {.depth = r, .seed = seed * 2 + 1, .taker = -1};
    w->forks++;
    int offered = push(w, &j);
    uint64_t a = forked(l, seed * 2);
    if (!offered || pop(w))
        return a + forked(r, seed * 2 + 1);
    while (!atomic_load_explicit(&j.done, memory_order_acquire))
    {
        int t = atomic_load_explicit(&j.taker, memory_order_acquire);
        if (t >= 0)
            take(t);
        else
            __builtin_ia32_pause();
    }
    return a + j.sum;
}
static void *work(void *arg)
{
    me = (int)(intptr_t)arg;
    Worker *w = &workers[me];
    w->base = w->low = (uintptr_t)__builtin_frame_address(0);
    for (uint32_t x = (uint32_t)me; !atomic_load_explicit(&over, memory_order_relaxed);)
    {
        x = x * 1664525 + 1013904223;
        int from = (int)((x >> 16) % (uint32_t)count);
        if (from != me)
            take(from);
    }
    return NULL;
}
int main(int argc, char **argv)
{
    if (argc < 4)
        return 2;
    count = atoi(argv[1]), grain = atoi(argv[3]), skew = argc > 4;
    uint32_t depth = (uint32_t)atoi(argv[2]);
    double t0 = now();
    uint64_t s = serial(depth, 1);
    double t1 = now();
    pthread_t th[MAX_WORKERS];
    workers[0].base = workers[0].low = (uintptr_t)__builtin_frame_address(0);
    for (int i = 1; i < count; i++)
        pthread_create(&th[i], NULL, work, (void *)(intptr_t)i);
    double t2 = now();
    uint64_t p = forked(depth, 1);
    double t3 = now();
    atomic_store(&over, 1);
    uint64_t forks = 0, stolen = 0, deepest = 0;
    for (int i = 0; i < count; i++)
    {
        if (i)
            pthread_join(th[i], NULL);
        forks += workers[i].forks, stolen += workers[i].stolen;
        uint64_t used = (uint64_t)(workers[i].base - workers[i].low);
        deepest = used > deepest ? used : deepest;
    }
    printf("workers=%d depth=%u grain=%d%s  serial %.1f ms  forked %.1f ms  forks %lu taken %lu  stack %lu B of one worker  %s\n",
           count, depth, grain, skew ? " skew" : "", t1 - t0, t3 - t2, forks, stolen, deepest, s == p ? "same" : "DIFFERENT");
    if (count == 1 && forks)
        printf("%.1f ns more per fork\n", (t3 - t2 - (t1 - t0)) * 1e6 / (double)forks);
    return s != p;
}
