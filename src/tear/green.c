// green.c: tasks that wait; see tear.h.
//
// One lock guards the queues and the cells. `active` counts the tasks that can go on by themselves:
// running, in a queue, or with a call of theirs being made. At 0 nothing will ever change: the
// tasks left are asleep for good.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/tear.h"
#include "tear/watch.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#if defined(__SANITIZE_THREAD__)
#define TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define TSAN 1
#endif
#endif
#ifdef TSAN
#include <sanitizer/tsan_interface.h>
#endif

#define STACK ((size_t)8 << 20) // as the main thread's: address space, a page is given when touched
#define GUARD ((size_t)64 << 10)
#define HELPERS 8 // threads that make the calls that block

// ---- a stack changes for another ----------------------------------------------------------------

#if defined(__x86_64__) && !defined(TEAR_UCONTEXT)
typedef void *Context;

// Keeps what a call must keep (the System V ABI) on the stack that stops, and takes it from the
// other: no system call, about the cost of a call.
void tear_switch(Context *from, Context to);
__asm__(".text\n.globl tear_switch\n.type tear_switch,@function\ntear_switch:\n"
        "pushq %rbp\npushq %rbx\npushq %r12\npushq %r13\npushq %r14\npushq %r15\n"
        "subq $8, %rsp\nstmxcsr (%rsp)\nfnstcw 4(%rsp)\n"
        "movq %rsp, (%rdi)\nmovq %rsi, %rsp\n"
        "ldmxcsr (%rsp)\nfldcw 4(%rsp)\naddq $8, %rsp\n"
        "popq %r15\npopq %r14\npopq %r13\npopq %r12\npopq %rbx\npopq %rbp\nret\n"
        ".size tear_switch,.-tear_switch\n");

static void context_make(Context *c, char *stack, void (*enter)(void))
{
    void **sp = (void **)(stack + STACK) - 1; // (a function starts 8 bytes past a multiple of 16)
    *sp = 0;                                  // (it returns to nobody)
    *--sp = (void *)enter;
    for (int i = 0; i < 6; i++)
    {
        *--sp = 0;
    }
    uint32_t *fp = (uint32_t *)--sp;
    __asm__("stmxcsr %0\n\tfnstcw %1" : "=m"(fp[0]), "=m"(*(uint16_t *)&fp[1]));
    *c = sp;
}
#define SWITCH(from, to) tear_switch(&(from), (to))
#else
#include <ucontext.h>
typedef ucontext_t Context;

static void context_make(Context *c, char *stack, void (*enter)(void))
{
    getcontext(c);
    c->uc_stack.ss_sp = stack;
    c->uc_stack.ss_size = STACK;
    c->uc_link = NULL;
    makecontext(c, enter, 0);
}
#define SWITCH(from, to) swapcontext(&(from), &(to))
#endif

// ---- the tasks ----------------------------------------------------------------------------------

typedef struct Stack
{
    struct Stack *next;
    char *at; // above its guard
} Stack;

typedef struct Task
{
    struct Task *next;
    TearTask *run;
    void *ctx;
    size_t cost;
    Stack *stack; // NULL: not begun
    uint32_t owner;
    int ended;
    void (*call)(void *); // tear_block
    void *arg;
    Context at;
#ifdef TSAN
    void *fiber;
#endif
} Task;

typedef struct
{
    Task *head, *tail;
} Queue;

typedef struct
{
    Queue q;
    uint32_t n;
    size_t cost;
} Line; // of tasks not begun: anyone's

typedef struct
{
    _Alignas(TEAR_LINE) Queue mine; // tasks of this worker that can go on
    Task *running;
    Stack *stacks; // of tasks that ended
    Context loop;
    uint64_t rng;
    int came;
#ifdef TSAN
    void *fiber;
#endif
} Worker;

struct TearGreen
{
    Tear *t;
    pthread_mutex_t lock;
    pthread_cond_t change, calls;
    Line asked, ahead; // somebody waits for what they make; or they go ahead, and may be dropped
    size_t worth;      // tasks not begun that cost more than this call the others
    uint32_t active, left;
    int together, jitter, closing;
    Queue to_call;
    uint32_t helpers, idle;
    pthread_t helper[HELPERS];
    TearGreenStats stats;
    TearWatch *watch;
    Worker w[TEAR_MAX_WORKERS];
};

static _Thread_local uint32_t self; // the worker this thread is, inside tear_green

static void fail(const char *what)
{
    fprintf(stderr, "tear: no memory for %s\n", what);
    exit(70);
}

static void push(Queue *q, Task *k)
{
    k->next = NULL;
    if (q->tail)
    {
        q->tail->next = k;
    }
    else
    {
        q->head = k;
    }
    q->tail = k;
}

static Task *pop(Queue *q, uint32_t skip)
{
    Task **at = &q->head, *before = NULL;
    for (; skip && *at && (*at)->next; skip--)
    {
        before = *at;
        at = &(*at)->next;
    }
    Task *k = *at;
    if (k)
    {
        *at = k->next;
        q->tail = q->tail == k ? before : q->tail;
    }
    return k;
}

static Stack *stack_get(Worker *w)
{
    Stack *s = w->stacks;
    if (s)
    {
        w->stacks = s->next;
        return s;
    }
    char *p = mmap(NULL, GUARD + STACK, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    s = malloc(sizeof(Stack));
    if (p == MAP_FAILED || !s)
    {
        fail("a task's stack");
    }
#ifdef MADV_NOHUGEPAGE
    madvise(p, GUARD + STACK, MADV_NOHUGEPAGE); // (a shallow task must not pay for 2 MB of zeros)
#endif
    mprotect(p, GUARD, PROT_NONE);
    s->at = p + GUARD;
    return s;
}

static TearGreen *
entering(TearGreen *g) // (a task begins with no argument: who it is, is of its thread)
{
    static _Thread_local TearGreen *kept;
    return g ? (kept = g) : kept;
}

static void to_loop(Worker *w, Task *k)
{
#ifdef TSAN
    __tsan_switch_to_fiber(w->fiber, 0);
#endif
    SWITCH(k->at, w->loop);
}

static void enter(void)
{
    TearGreen *g = entering(NULL);
    Worker *w = &g->w[self];
    Task *k = w->running;
    k->run(g, k->ctx);
    k->ended = 1;
    to_loop(w, k);
    abort(); // (an ended task is not gone back to)
}

// Runs a task until it ends or sleeps. The lock is not held.
static void go_on(Worker *w, Task *k)
{
    w->running = k;
    if (!k->stack)
    {
        k->owner = self;
        k->stack = stack_get(w);
        context_make(&k->at, k->stack->at, enter);
#ifdef TSAN
        k->fiber = __tsan_create_fiber(0);
#endif
    }
#ifdef TSAN
    w->fiber = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(k->fiber, 0);
#endif
    SWITCH(w->loop, k->at);
    w->running = NULL;
}

// The next task to begin: what was asked for goes first. (A test: any may be the next.)
static Task *begin_next(TearGreen *g, Worker *w)
{
    uint32_t n = g->asked.n + g->ahead.n, skip = 0;
    if (!n)
    {
        return NULL;
    }
    if (g->jitter)
    {
        w->rng = w->rng * 6364136223846793005u + 1442695040888963407u;
        skip = (uint32_t)(w->rng >> 33) % n;
    }
    Line *l = skip < g->asked.n ? &g->asked : &g->ahead;
    Task *k = pop(&l->q, l == &g->ahead ? skip - g->asked.n : skip);
    l->n--;
    l->cost -= k->cost;
    return k;
}

// The worker's loop. Returns 1 when the tasks not begun are worth calling the others.
static int loop(TearGreen *g, uint32_t id)
{
    Worker *w = &g->w[id];
    self = id;
    entering(g);
    pthread_mutex_lock(&g->lock);
    if (!w->came)
    {
        w->came = 1;
        g->stats.workers++;
    }
    while (g->active)
    {
        if (!g->together && g->asked.n + g->ahead.n > 1 &&
            g->asked.cost + g->ahead.cost > g->worth && tear_workers(g->t) > 1)
        {
            g->together = 1;
            pthread_mutex_unlock(&g->lock);
            return 1;
        }
        Task *k = pop(&w->mine, 0);
        k = k ? k : begin_next(g, w);
        if (!k)
        {
            pthread_cond_wait(&g->change, &g->lock);
            continue;
        }
        pthread_mutex_unlock(&g->lock);
        const uint64_t from = g->watch ? tear_now() : 0;
        go_on(w, k);
        if (from)
        {
            g->watch->busy[id] += tear_now() - from;
        }
        int ended = k->ended;
        if (ended)
        {
#ifdef TSAN
            __tsan_destroy_fiber(k->fiber);
#endif
            k->stack->next = w->stacks;
            w->stacks = k->stack;
            free(k);
        }
        pthread_mutex_lock(&g->lock);
        if (ended)
        {
            g->left--;
            g->active--;
        }
    }
    pthread_cond_broadcast(&g->change);
    pthread_mutex_unlock(&g->lock);
    return 0;
}

static void loop_job(void *ctx, uint32_t job, uint32_t worker)
{
    (void)job;
    loop(ctx, worker);
}

static Task *task_make(TearTask *run, void *ctx, size_t cost)
{
    Task *k = calloc(1, sizeof(Task));
    if (!k)
    {
        fail("a task");
    }
    k->run = run, k->ctx = ctx, k->cost = cost;
    return k;
}

static void add(TearGreen *g, Line *l, TearTask *run, void *ctx, size_t cost)
{
    Task *k = task_make(run, ctx, cost);
    pthread_mutex_lock(&g->lock);
    push(&l->q, k);
    l->n++;
    l->cost += cost;
    g->active++;
    g->left++;
    g->stats.tasks++;
    if (g->together)
    {
        pthread_cond_signal(&g->change); // (all who sleep on it can take it)
    }
    pthread_mutex_unlock(&g->lock);
}

void tear_spawn(TearGreen *g, TearTask *task, void *ctx, size_t cost)
{
    add(g, &g->asked, task, ctx, cost);
}

void tear_ahead(TearGreen *g, TearTask *task, void *ctx, size_t cost)
{
    add(g, &g->ahead, task, ctx, cost);
}

// Back in its worker's queue. (Its worker may be still leaving it: only that worker takes it from
// there, once it has left.) The lock is held.
static void wake(TearGreen *g, Task *k)
{
    push(&g->w[k->owner].mine, k);
    pthread_cond_broadcast(&g->change);
}

void tear_wait(TearGreen *g, TearCell *c)
{
    if (atomic_load_explicit(&c->full, memory_order_acquire))
    {
        return;
    }
    Worker *w = &g->w[self];
    Task *k = w->running;
    pthread_mutex_lock(&g->lock);
    if (atomic_load_explicit(&c->full, memory_order_relaxed))
    {
        pthread_mutex_unlock(&g->lock);
        return;
    }
    k->next = c->waiting;
    c->waiting = k;
    g->stats.waits++;
    g->active--;
    pthread_mutex_unlock(&g->lock);
    to_loop(w, k);
}

void tear_fill(TearGreen *g, TearCell *c)
{
    pthread_mutex_lock(&g->lock);
    Task *k = c->waiting;
    c->waiting = NULL;
    atomic_store_explicit(&c->full, 1, memory_order_release);
    while (k)
    {
        Task *next = k->next;
        g->active++;
        wake(g, k);
        k = next;
    }
    pthread_mutex_unlock(&g->lock);
}

static void *helper(void *arg)
{
    TearGreen *g = arg;
    pthread_mutex_lock(&g->lock);
    for (;;)
    {
        Task *k = pop(&g->to_call, 0);
        if (k)
        {
            pthread_mutex_unlock(&g->lock);
            k->call(k->arg);
            pthread_mutex_lock(&g->lock);
            wake(g, k);
            continue;
        }
        if (g->closing)
        {
            break;
        }
        g->idle++;
        pthread_cond_wait(&g->calls, &g->lock);
        g->idle--;
    }
    pthread_mutex_unlock(&g->lock);
    return NULL;
}

void tear_block(TearGreen *g, void (*call)(void *), void *arg)
{
    Worker *w = &g->w[self];
    Task *k = w->running;
    k->call = call, k->arg = arg;
    pthread_mutex_lock(&g->lock);
    g->stats.blocks++;
    if (!g->idle && g->helpers < HELPERS &&
        !pthread_create(&g->helper[g->helpers], NULL, helper, g))
    {
        g->helpers++;
    }
    if (!g->helpers) // (no thread to be had: the call is made here)
    {
        pthread_mutex_unlock(&g->lock);
        call(arg);
        return;
    }
    push(&g->to_call, k);
    pthread_cond_signal(&g->calls);
    pthread_mutex_unlock(&g->lock);
    to_loop(w, k);
}

void tear_drop(TearGreen *g)
{
    pthread_mutex_lock(&g->lock);
    Task *k = g->ahead.q.head;
    g->active -= g->ahead.n;
    g->left -= g->ahead.n;
    g->stats.tasks -= g->ahead.n;
    g->ahead = (Line){0};
    pthread_mutex_unlock(&g->lock);
    for (Task *next; k; k = next)
    {
        next = k->next;
        free(k);
    }
}

uint32_t tear_worker(const TearGreen *g)
{
    (void)g;
    return self;
}

uint32_t tear_green(Tear *t, TearTask *first, void *ctx, size_t worth, TearGreenStats *stats)
{
    TearGreen *g = aligned_alloc(TEAR_LINE, sizeof(TearGreen));
    if (!g)
    {
        fail("the tasks");
    }
    const char *seed = getenv("TEAR_JITTER");
    *g = (TearGreen){
        .t = t, .jitter = seed != NULL, .worth = seed ? 0 : worth, .active = 1, .left = 1};
    g->stats.tasks = 1;
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->change, NULL);
    pthread_cond_init(&g->calls, NULL);
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        g->w[i].rng = (seed ? strtoull(seed, NULL, 10) : 0) * 1000003 + i;
    }
    push(&g->w[0].mine, task_make(first, ctx, 0)); // (the caller is worker 0)
    tear_watch_in(t);
    tear_watch_in(t); // (the round of the loops)
    g->watch = tear_watch_of(t);
    if (loop(g, 0))
    {
        tear_run(t, tear_workers(t), 1, loop_job, g); // (each has one loop to run, and stays in it)
    }
    pthread_mutex_lock(&g->lock);
    g->closing = 1;
    pthread_cond_broadcast(&g->calls);
    pthread_mutex_unlock(&g->lock);
    for (uint32_t i = 0; i < g->helpers; i++)
    {
        pthread_join(g->helper[i], NULL);
    }
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        for (Stack *s = g->w[i].stacks, *next; s; s = next)
        {
            next = s->next;
            munmap(s->at - GUARD, GUARD + STACK);
            free(s);
        }
    }
    uint32_t left =
        g->left; // (a task asleep for good keeps its stack: what it points to may be there)
    tear_watch_out(t);
    tear_watch_out(t);
    if (g->watch)
    {
        g->watch->jobs -= g->together ? tear_workers(t) : 0; // (the loops were counted as jobs)
        g->watch->tasks += g->stats.tasks;
        g->watch->waits += g->stats.waits;
        g->watch->blocks += g->stats.blocks;
    }
    if (stats)
    {
        *stats = g->stats;
    }
    pthread_cond_destroy(&g->calls);
    pthread_cond_destroy(&g->change);
    pthread_mutex_destroy(&g->lock);
    free(g);
    return left;
}
