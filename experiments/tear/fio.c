// fio.c: what one message between two workers costs, by channel. Two pinned threads.
//   cc -O2 -std=gnu17 -pthread fio.c -o fio && ./fio
// Latency = half a ping-pong round trip. Throughput = one-way stream of 32-byte messages.
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct { uint64_t w[4]; } Msg;
#define CAP 1024u
typedef struct {
    _Alignas(128) _Atomic uint32_t tail; uint32_t t_local, h_cache;
    _Alignas(128) _Atomic uint32_t head; uint32_t h_local, t_cache;
    _Alignas(128) Msg cell[CAP];
} Ring;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static void pin(int c) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(c, &s); pthread_setaffinity_np(pthread_self(), sizeof s, &s); }
static inline void relax(void) { __builtin_ia32_pause(); }

static inline void ring_put(Ring *r, const Msg *m, uint32_t batch)
{
    while (r->t_local - r->h_cache == CAP) {
        atomic_store_explicit(&r->tail, r->t_local, memory_order_release);
        r->h_cache = atomic_load_explicit(&r->head, memory_order_acquire);
    }
    r->cell[r->t_local++ & (CAP - 1)] = *m;
    if (r->t_local % batch == 0) atomic_store_explicit(&r->tail, r->t_local, memory_order_release);
}
static inline void ring_flush(Ring *r) { atomic_store_explicit(&r->tail, r->t_local, memory_order_release); }
static inline void ring_get(Ring *r, Msg *m)
{
    while (r->h_local == r->t_cache) {
        atomic_store_explicit(&r->head, r->h_local, memory_order_release);
        r->t_cache = atomic_load_explicit(&r->tail, memory_order_acquire);
        if (r->h_local == r->t_cache) relax();
    }
    *m = r->cell[r->h_local++ & (CAP - 1)];
}

// mutex + condition variable queue
typedef struct { pthread_mutex_t m; pthread_cond_t ne, nf; uint32_t h, t; Msg cell[CAP]; } MQ;
static void mq_init(MQ *q) { pthread_mutex_init(&q->m, 0); pthread_cond_init(&q->ne, 0); pthread_cond_init(&q->nf, 0); q->h = q->t = 0; }
static void mq_put(MQ *q, const Msg *m)
{
    pthread_mutex_lock(&q->m);
    while (q->t - q->h == CAP) pthread_cond_wait(&q->nf, &q->m);
    q->cell[q->t++ & (CAP - 1)] = *m;
    pthread_cond_signal(&q->ne);
    pthread_mutex_unlock(&q->m);
}
static void mq_get(MQ *q, Msg *m)
{
    pthread_mutex_lock(&q->m);
    while (q->t == q->h) pthread_cond_wait(&q->ne, &q->m);
    *m = q->cell[q->h++ & (CAP - 1)];
    pthread_cond_signal(&q->nf);
    pthread_mutex_unlock(&q->m);
}

static Ring R1, R2;
static MQ Q1, Q2;
static int P1[2], P2[2];
static pthread_t main_thread;
static int mode, pp, sm;
static uint32_t batch;
static volatile uint64_t sink;

static void *peer(void *arg)
{
    (void)arg; pin(1);
    Msg m; uint64_t s = 0;
    switch (mode) {
    case 0: for (int i = 0; i < pp; i++) { ring_get(&R1, &m); ring_put(&R2, &m, 1); } ring_flush(&R2); break;
    case 1: for (int i = 0; i < sm; i++) { ring_get(&R1, &m); s += m.w[0]; } atomic_store(&R1.head, R1.h_local); break;
    case 2: for (int i = 0; i < pp; i++) { mq_get(&Q1, &m); mq_put(&Q2, &m); } break;
    case 3: for (int i = 0; i < sm; i++) { mq_get(&Q1, &m); s += m.w[0]; } break;
    case 4: for (int i = 0; i < pp; i++) { if (read(P1[0], &m, sizeof m) < 0 || write(P2[1], &m, sizeof m) < 0) abort(); } break;
    case 5: for (int i = 0; i < sm; i++) { if (read(P1[0], &m, sizeof m) < 0) abort(); s += m.w[0]; } break;
    case 6: { sigset_t st; sigemptyset(&st); sigaddset(&st, SIGRTMIN); siginfo_t si;
              for (int i = 0; i < pp; i++) { sigwaitinfo(&st, &si); union sigval v = { .sival_int = i }; pthread_sigqueue(main_thread, SIGRTMIN + 1, v); } } break;
    }
    sink = s;
    return 0;
}

static double run(int md, int n)
{
    mode = md; pthread_t t; Msg m = { { 1, 2, 3, 4 } };
    memset(&R1, 0, sizeof R1); memset(&R2, 0, sizeof R2); mq_init(&Q1); mq_init(&Q2);
    if (pipe(P1) || pipe(P2)) abort();
    pthread_create(&t, 0, peer, 0);
    usleep(2000);
    double a = now();
    switch (md) {
    case 0: for (int i = 0; i < n; i++) { ring_put(&R1, &m, 1); ring_get(&R2, &m); } break;
    case 1: for (int i = 0; i < n; i++) ring_put(&R1, &m, batch); ring_flush(&R1); break;
    case 2: for (int i = 0; i < n; i++) { mq_put(&Q1, &m); mq_get(&Q2, &m); } break;
    case 3: for (int i = 0; i < n; i++) mq_put(&Q1, &m); break;
    case 4: for (int i = 0; i < n; i++) { if (write(P1[1], &m, sizeof m) < 0 || read(P2[0], &m, sizeof m) < 0) abort(); } break;
    case 5: for (int i = 0; i < n; i++) if (write(P1[1], &m, sizeof m) < 0) abort(); break;
    case 6: { sigset_t st; sigemptyset(&st); sigaddset(&st, SIGRTMIN + 1); siginfo_t si;
              for (int i = 0; i < n; i++) { union sigval v = { .sival_int = i }; pthread_sigqueue(t, SIGRTMIN, v); sigwaitinfo(&st, &si); } } break;
    }
    pthread_join(t, 0);
    double b = now();
    close(P1[0]); close(P1[1]); close(P2[0]); close(P2[1]);
    return (b - a) / n;
}

static int cmp(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }
static void report(const char *name, int md, int n, double scale)
{
    double v[11];
    for (int i = 0; i < 11; i++) v[i] = run(md, n) * scale;
    qsort(v, 11, sizeof *v, cmp);
    printf("%-44s min %9.1f ns   median %9.1f ns   max %9.1f ns\n", name, v[0], v[5], v[10]);
}

int main(void)
{
    sigset_t st; sigemptyset(&st); sigaddset(&st, SIGRTMIN); sigaddset(&st, SIGRTMIN + 1);
    pthread_sigmask(SIG_BLOCK, &st, 0);
    main_thread = pthread_self(); pin(0);
    pp = 200000; report("latency   own wire (spsc ring)", 0, pp, 0.5);
    pp = 50000;  report("latency   mutex + condvar queue", 2, pp, 0.5);
    pp = 50000;  report("latency   pipe", 4, pp, 0.5);
    pp = 50000;  report("latency   real-time signal (sigqueue)", 6, pp, 0.5);
    sm = 4000000; batch = 1;  report("per msg   own wire, publish every message", 1, sm, 1);
    batch = 32;               report("per msg   own wire, publish every 32", 1, sm, 1);
    sm = 1000000;             report("per msg   mutex + condvar queue", 3, sm, 1);
    sm = 500000;              report("per msg   pipe", 5, sm, 1);
    return 0;
}
