// What a task that waits costs, three ways: a frame of the size of what is alive at the wait (what
// the backward pass knows), a stack of its own (ucontext without its signal calls: a switch by hand),
// and a thread of the system. Each task waits ROUNDS times; all are woken in turn.
//
// usage: frames frame|stack|thread TASKS ROUNDS
#define _GNU_SOURCE
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}
static uint32_t rounds;
static uint64_t in; // what comes with each wake

// serve(id): sum, last = 0; ROUNDS times: x = wait; sum += x * id; last = x. Alive at the wait: 4 words.
typedef struct { uint32_t state, i; uint64_t id, sum, last; } Frame;
__attribute__((noinline)) static int step(Frame *f)
{
    switch (f->state)
    {
    case 0:
        f->sum = f->last = 0, f->i = 0, f->state = 1;
        return 1;
    case 1:
        f->sum += in * f->id + f->last, f->last = in;
        if (++f->i < rounds)
            return 1;
        f->state = 2;
    }
    return 0;
}

void swap(void **save, void *to);
__asm__("swap: push %rbp; push %rbx; push %r12; push %r13; push %r14; push %r15; mov %rsp,(%rdi); mov %rsi,%rsp;"
        "pop %r15; pop %r14; pop %r13; pop %r12; pop %rbx; pop %rbp; ret");
typedef struct { void *sp; uint64_t id, sum; int done; } Task;
static void *home;
static Task *cur;
static void body(void)
{
    Task *t = cur;
    uint64_t sum = 0, last = 0;
    for (uint32_t i = 0; i < rounds; i++)
    {
        swap(&t->sp, home);
        sum += in * t->id + last, last = in;
    }
    t->sum = sum, t->done = 1;
    swap(&t->sp, home);
}

static sem_t *wake, back;
static uint64_t *sums;
static void *thread(void *p)
{
    uint64_t id = (uintptr_t)p, sum = 0, last = 0;
    for (uint32_t i = 0; i < rounds; i++)
    {
        sem_wait(&wake[id]);
        sum += in * id + last, last = in;
        sem_post(&back);
    }
    sums[id] = sum;
    return 0;
}
static long rss(void)
{
    long a, b;
    FILE *f = fopen("/proc/self/statm", "r");
    if (fscanf(f, "%ld %ld", &a, &b) != 2)
        b = 0;
    fclose(f);
    return b * 4096;
}

int main(int c, char **v)
{
    if (c < 4)
        return 2;
    uint32_t n = atoi(v[2]);
    rounds = atoi(v[3]);
    uint64_t total = 0;
    long before = rss();
    double t0 = now(), t1;
    if (v[1][0] == 'f')
    {
        Frame *fs = malloc(sizeof *fs * n);
        for (uint32_t i = 0; i < n; i++)
            fs[i].state = 0, fs[i].id = i, step(&fs[i]);
        t1 = now();
        for (uint32_t r = 0; r < rounds; r++)
        {
            in = r + 1;
            for (uint32_t i = 0; i < n; i++)
                step(&fs[i]);
        }
        for (uint32_t i = 0; i < n; i++)
            total += fs[i].sum;
    }
    else if (v[1][0] == 's')
    {
        size_t size = 8192; // the smallest that holds a call into the system, by pages
        char *mem = mmap(0, size * n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        madvise(mem, size * n, MADV_NOHUGEPAGE);
        Task *ts = calloc(n, sizeof *ts);
        for (uint32_t i = 0; i < n; i++)
        {
            void **sp = (void **)(mem + size * (i + 1) - 64 * (i % 48)); // not all on the same cache sets
            *--sp = 0, *--sp = (void *)body, sp -= 6;
            ts[i].sp = sp, ts[i].id = i, cur = &ts[i];
            swap(&home, ts[i].sp);
        }
        t1 = now();
        for (uint32_t r = 0; r < rounds; r++)
        {
            in = r + 1;
            for (uint32_t i = 0; i < n; i++)
                cur = &ts[i], swap(&home, ts[i].sp);
        }
        for (uint32_t i = 0; i < n; i++)
            total += ts[i].sum;
    }
    else
    {
        wake = calloc(n, sizeof *wake), sums = calloc(n, 8), sem_init(&back, 0, 0);
        pthread_t *th = malloc(sizeof *th * n);
        pthread_attr_t a;
        pthread_attr_init(&a), pthread_attr_setstacksize(&a, 16384);
        for (uint32_t i = 0; i < n; i++)
        {
            sem_init(&wake[i], 0, 0);
            if (pthread_create(&th[i], &a, thread, (void *)(uintptr_t)i))
                return printf("no more threads at %u\n", i), 1;
        }
        t1 = now();
        for (uint32_t r = 0; r < rounds; r++)
        {
            in = r + 1;
            for (uint32_t i = 0; i < n; i++)
                sem_post(&wake[i]), sem_wait(&back);
        }
        long at = rss();
        for (uint32_t i = 0; i < n; i++)
            pthread_join(th[i], 0), total += sums[i];
        printf("%-6s tasks=%u  %.1f ns a wake  %.0f ns to start  %ld bytes each  (%llu)\n", v[1], n, (now() - t1) / n / rounds, (t1 - t0) / n, (at - before) / n, (unsigned long long)total);
        return 0;
    }
    double t2 = now();
    printf("%-6s tasks=%u  %.1f ns a wake  %.0f ns to start  %ld bytes each  (%llu)\n", v[1], n, (t2 - t1) / n / rounds, (t1 - t0) / n, (rss() - before) / n, (unsigned long long)total);
}
