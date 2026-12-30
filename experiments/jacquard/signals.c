// Is the closing (what a function does, with all it calls) better as signals than as a serial walk?
//
// Each function has a card: its own bits, and how many of those it calls are not settled. When that
// count is zero the card is settled, and a signal goes to who calls it: the count of each goes down.
// What is left when no signal is in flight are the cycles, closed after, by one worker.
// Against it: the walk by one worker (Tarjan, iterative) that a compiler does once all is checked.
//
// usage: signals FUNCTIONS CALLS SHAPE(tree|chain|far) WORKERS CYCLES_PER_1000
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t n, m, nw;
static uint32_t *to_at, *to, *from_at, *from; // whom each calls; who calls each
static uint8_t *own;
static _Atomic uint8_t *bits;
static _Atomic uint32_t *left;
static uint64_t rng = 88172645463325252ull;
static uint32_t rnd(uint32_t k)
{
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (uint32_t)(rng % k);
}
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

// one worker: components, callees first
static void serial(uint8_t *out)
{
    uint32_t *index = calloc(n, 4), *low = malloc(4 * n), *stack = malloc(4 * n), *path = malloc(4 * n), *edge = malloc(4 * n);
    uint8_t *on = calloc(n, 1);
    uint32_t next = 1, top = 0;
    memcpy(out, own, n);
    for (uint32_t r = 0; r < n; r++)
    {
        if (index[r])
            continue;
        uint32_t depth = 0;
        path[0] = r, edge[0] = to_at[r], index[r] = low[r] = next++, stack[top++] = r, on[r] = 1;
        for (;;)
        {
            uint32_t f = path[depth];
            if (edge[depth] < to_at[f + 1])
            {
                uint32_t g = to[edge[depth]++];
                if (!index[g])
                {
                    depth++, path[depth] = g, edge[depth] = to_at[g];
                    index[g] = low[g] = next++, stack[top++] = g, on[g] = 1;
                }
                else
                {
                    if (on[g] && index[g] < low[f])
                        low[f] = index[g];
                    out[f] |= out[g];
                }
                continue;
            }
            if (low[f] == index[f])
            {
                uint32_t t = top;
                uint8_t all = 0;
                do
                    all |= out[stack[--t]];
                while (stack[t] != f);
                while (top > t)
                    out[stack[--top]] = all, on[stack[top]] = 0;
            }
            if (!depth)
                break;
            uint32_t g = f;
            f = path[--depth];
            if (low[g] < low[f])
                low[f] = low[g];
            out[f] |= out[g];
        }
    }
    free(index), free(low), free(stack), free(path), free(edge), free(on);
}

static pthread_barrier_t gate;
static _Atomic uint32_t settled;
typedef struct { uint32_t *list, len; char pad[48]; } Worker;
static Worker *ws;

static void settle(uint32_t f, uint32_t *list, uint32_t *len)
{
    // what it calls is settled: read, not raced for
    uint8_t b = own[f];
    for (uint32_t e = to_at[f]; e < to_at[f + 1]; e++)
        b |= atomic_load_explicit(&bits[to[e]], memory_order_relaxed);
    atomic_store_explicit(&bits[f], b, memory_order_relaxed);
    for (uint32_t e = from_at[f]; e < from_at[f + 1]; e++)
        if (atomic_fetch_sub_explicit(&left[from[e]], 1, memory_order_acq_rel) == 1)
            list[(*len)++] = from[e];
}
static void *work(void *p)
{
    uint32_t w = (uint32_t)(uintptr_t)p, done = 0;
    pthread_barrier_wait(&gate);
    uint32_t a = (uint64_t)n * w / nw, b = (uint64_t)n * (w + 1) / nw;
    for (uint32_t f = a; f < b; f++)
        if (to_at[f] == to_at[f + 1]) // calls nobody: where the signals start
        {
            settle(f, ws[w].list, &ws[w].len), done++;
            while (ws[w].len)
            {
                uint32_t g = ws[w].list[--ws[w].len];
                settle(g, ws[w].list, &ws[w].len), done++;
            }
        }
    atomic_fetch_add(&settled, done);
    pthread_barrier_wait(&gate);
    return 0;
}

int main(int c, char **v)
{
    n = c > 1 ? atoi(v[1]) : 54000;
    uint32_t k = c > 2 ? atoi(v[2]) : 3;
    const char *shape = c > 3 ? v[3] : "tree";
    nw = c > 4 ? atoi(v[4]) : 4;
    uint32_t cyc = c > 5 ? atoi(v[5]) : 0;
    to_at = calloc(n + 1, 4), to = malloc(4ull * n * (k + 1)), own = malloc(n);
    for (uint32_t f = 0; f < n; f++)
    {
        own[f] = rnd(100) < 3 ? 1u << rnd(7) : 0;
        to_at[f] = m;
        uint32_t calls = shape[0] != 'c' && rnd(100) < 40 ? 0 : k; // many functions call nobody
        for (uint32_t i = 0; i < calls && f; i++)
            to[m++] = shape[0] == 'c' ? f - 1 : shape[0] == 'f' ? rnd(f) : f - 1 - rnd(f < 200 ? f : 200);
        if (rnd(1000) < cyc && f + 1 < n)
            to[m++] = f + 1 + rnd(n - f - 1 < 50 ? n - f - 1 : 50);
    }
    to_at[n] = m;
    from_at = calloc(n + 2, 4), from = malloc(4ull * m);
    for (uint32_t e = 0; e < m; e++)
        from_at[to[e] + 2]++;
    for (uint32_t f = 0; f < n; f++)
        from_at[f + 2] += from_at[f + 1];
    for (uint32_t f = 0; f < n; f++)
        for (uint32_t e = to_at[f]; e < to_at[f + 1]; e++)
            from[from_at[to[e] + 1]++] = f;
    uint8_t *want = malloc(n);
    bits = malloc(n), left = malloc(4ull * n), ws = calloc(nw, sizeof *ws);
    for (uint32_t w = 0; w < nw; w++)
        ws[w].list = malloc(4ull * n);
    double best_s = 1e9, best_p = 1e9;
    uint32_t in_cycles = 0;
    for (int r = 0; r < 15; r++)
    {
        double t = now();
        serial(want);
        if ((t = now() - t) < best_s)
            best_s = t;
        for (uint32_t f = 0; f < n; f++)
            {
            left[f] = to_at[f + 1] - to_at[f];
            bits[f] = own[f];
        }
        settled = 0;
        pthread_t th[64];
        pthread_barrier_init(&gate, 0, nw);
        for (uint32_t w = 1; w < nw; w++)
            pthread_create(&th[w], 0, work, (void *)(uintptr_t)w);
        struct timespec nap = {0, 300000};
        nanosleep(&nap, 0); // threads made: their birth is not what is measured
        t = now();
        work(0);
        in_cycles = n - settled;
        // the cycles and who waits for them: rounds until nothing changes
        for (int moved = in_cycles != 0; moved;)
        {
            moved = 0;
            for (uint32_t f = 0; f < n; f++)
                if (left[f])
                {
                    uint8_t b = bits[f];
                    for (uint32_t e = to_at[f]; e < to_at[f + 1]; e++)
                        b |= bits[to[e]];
                    if (b != bits[f])
                    {
                        bits[f] = b;
                        moved = 1;
                    }
                }
        }
        if ((t = now() - t) < best_p)
            best_p = t;
        for (uint32_t w = 1; w < nw; w++)
            pthread_join(th[w], 0);
        for (uint32_t f = 0; f < n; f++)
            if (bits[f] != want[f])
                return printf("DIFFERENT at %u\n", f), 1;
    }
    printf("%-6s n=%u calls=%u workers=%u  walk %.2f ms  signals %.2f ms  (%u left to the cycles)\n", shape, n, m, nw, best_s, best_p, in_cycles);
}
