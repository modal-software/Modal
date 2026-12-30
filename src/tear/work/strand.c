// strand.c: the steps of the strands. It answers: what did this step of this strand make? See
// strand.h.
//
// A question may lead to another, and that one too: a line of questions. Up to DEEP of them are
// frames on the worker's stack, one inside the other. When the line is longer, all the frames are
// left and the line is written down; the worker begins at its end, and comes back through it: each
// finds its answer made. So a line of any length costs twice its steps, and never the stack.
//
// Who is asked for and is in the line already is in a circle. All in the line then have no value:
// each was waiting for one that has none. It does not matter where the line began, for what a step
// asks for is the same each time: so the circle, turned to start at its least, is the same in every
// order.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/work/inside.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum // the values of the jumps to a frame
{
    OUT_FAILED = 1,
    OUT_NO_VALUE, // what it asked for has none
    OUT_CIRCLE
};

// ---- an answer ----------------------------------------------------------------------------------
//
// A value of the host, or the address of a TearWhy with its low bit set.

static const TearWhy *why_of(const void *made)
{
    return (uintptr_t)made & 1 ? (const TearWhy *)((uintptr_t)made - 1) : NULL;
}

static const void *made_at(const TearStrand *s, uint32_t step)
{
    return atomic_load_explicit(&s->made[step], memory_order_acquire);
}

const void *tear_made(const TearStrand *s, uint32_t step, const TearWhy **why)
{
    const void *m = made_at(s, step);
    const TearWhy *w = why_of(m);
    if (why)
    {
        *why = w;
    }
    return w ? NULL : m;
}

const void *tear_name(const TearStrand *s, uint32_t *len)
{
    const Child *c = (const Child *)s;
    *len = s->number == TEAR_CHILD ? c->len : 0;
    return s->number == TEAR_CHILD ? c->name : NULL;
}

uint64_t tear_id(const TearStrand *s)
{
    return s->number == TEAR_CHILD ? ((const Child *)s)->hash : s->number;
}

static int order(TearNode a, TearNode b)
{
    if (a.strand != b.strand)
    {
        if (a.strand->number != b.strand->number)
        {
            return a.strand->number < b.strand->number ? -1 : 1;
        }
        const Child *x = (const Child *)a.strand, *y = (const Child *)b.strand;
        int by = memcmp(x->name, y->name, x->len < y->len ? x->len : y->len);
        return by ? by : x->len < y->len ? -1 : 1;
    }
    return a.step < b.step ? -1 : a.step > b.step;
}

static uint64_t mix(uint64_t h)
{
    h = (h ^ h >> 32) * 0xD6E8FEB86659FD93ull;
    h = (h ^ h >> 32) * 0xD6E8FEB86659FD93ull;
    return h ^ h >> 32;
}

static uint32_t draw(TearAt *a, uint32_t n)
{
    a->rng = a->rng * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)(a->rng >> 33) % n;
}

// ---- the line of questions left behind ----------------------------------------------------------

static uint32_t seen_from(const TearAt *a, TearNode x)
{
    return (uint32_t)mix((uint64_t)(uintptr_t)x.strand / TEAR_LINE * TEAR_STEPS + x.step) &
           (a->seen_cap - 1);
}

static void seen_add(TearAt *a, uint32_t at)
{
    uint32_t k = seen_from(a, a->line[at]);
    while (a->seen[k])
    {
        k = (k + 1) & (a->seen_cap - 1);
    }
    a->seen[k] = at + 1;
}

// Where a question is in the line, or UINT32_MAX.
static uint32_t seen_at(const TearAt *a, TearNode x)
{
    for (uint32_t k = a->line_n ? seen_from(a, x) : 0; a->line_n && a->seen[k];
         k = (k + 1) & (a->seen_cap - 1))
    {
        TearNode y = a->line[a->seen[k] - 1];
        if (y.strand == x.strand && y.step == x.step)
        {
            return a->seen[k] - 1;
        }
    }
    return UINT32_MAX;
}

static void line_push(TearAt *a, TearNode x)
{
    if (a->line_n == a->line_cap)
    {
        a->line_cap = a->line_cap ? a->line_cap * 2 : 4 * DEEP;
        a->line = realloc(a->line, a->line_cap * sizeof(TearNode));
        free(a->seen);
        for (a->seen_cap = 1; a->seen_cap < 2 * a->line_cap; a->seen_cap *= 2)
        {
        }
        a->seen = calloc(a->seen_cap, sizeof(uint32_t));
        if (!a->line || !a->seen)
        {
            tear_no_memory();
        }
        for (uint32_t i = 0; i < a->line_n; i++)
        {
            seen_add(a, i);
        }
    }
    a->line[a->line_n] = x;
    seen_add(a, a->line_n++);
}

// (The last that came in goes out, and after it none did: so a hole in the table hides nobody.)
static TearNode line_pop(TearAt *a)
{
    TearNode x = a->line[a->line_n - 1];
    uint32_t k = seen_from(a, x);
    while (a->seen[k] != a->line_n)
    {
        k = (k + 1) & (a->seen_cap - 1);
    }
    a->seen[k] = 0;
    a->line_n--;
    return x;
}

// ---- a step -------------------------------------------------------------------------------------

static void frame_back(TearAt *a, Frame *f)
{
    uint32_t depth = (uint32_t)(f - a->frame);
    arena_back(&a->keep[depth], f->keep, a->run->jitter);
    arena_back(&a->temp[depth], f->temp, a->run->jitter);
}

static void report(Reports *r, TearReport x)
{
    if (r->n == r->cap)
    {
        r->cap = r->cap ? 2 * r->cap : 16;
        r->at = realloc(r->at, r->cap * sizeof(TearReport));
        if (!r->at)
        {
            tear_no_memory();
        }
    }
    r->at[r->n++] = x;
}

static TearNode in_line(const TearAt *a, uint32_t i)
{
    return i < a->line_n ? a->line[i] : a->frame[i - a->line_n].node;
}

static const void *no_value(TearAt *a, TearWhy why)
{
    TearWhy *w = arena_alloc(&a->keep[a->depth - 1], sizeof(TearWhy), 16);
    *w = why;
    return (const char *)w + 1;
}

static const void *circle(TearAt *a, uint32_t from)
{
    uint32_t n = a->line_n + a->depth - from, least = 0;
    for (uint32_t i = 1; i < n; i++)
    {
        least = order(in_line(a, from + i), in_line(a, from + least)) < 0 ? i : least;
    }
    TearNode *at = arena_alloc(&a->keep[a->depth - 1], n * sizeof(TearNode), 16);
    for (uint32_t i = 0; i < n; i++)
    {
        at[i] = in_line(a, from + (least + i) % n);
    }
    return no_value(a, (TearWhy){.kind = TEAR_CIRCLE, .circle = at, .n = n});
}

static int same_circle(const TearWhy *v, const TearWhy *w)
{
    uint32_t i = 0;
    while (i < v->n && !order(v->circle[i], w->circle[i]))
    {
        i++;
    }
    return i == v->n;
}

// (a test) Are the two answers equal?
static int equal(TearAt *a, uint32_t step, const void *x, const void *y)
{
    const TearWhy *v = why_of(x), *w = why_of(y);
    if (!v && !w)
    {
        return a->run->plan.same(a->run->plan.ctx, step, x, y);
    }
    return v && w && v->kind == w->kind && v->what == w->what && v->n == w->n && same_circle(v, w);
}

// The answer is given to all, at once: the memory it is in was written before, and nobody writes it
// again. If another gave it first, that one stays, and this one goes.
static const void *publish(TearAt *a, Frame *f, const void *made)
{
    TearStrand *s = f->node.strand;
    const uint32_t step = f->node.step;
    const void *first = NULL;
    if (!atomic_compare_exchange_strong_explicit(&s->made[step], &first, made, memory_order_acq_rel,
                                                 memory_order_acquire))
    {
        a->stats.twice++;
        if (a->run->jitter && a->run->plan.same)
        {
            a->stats.different += !equal(a, step, made, first);
        }
        frame_back(a, f);
        return first;
    }
    const TearWhy *why = why_of(made);
    const int dead = why && why->kind == TEAR_DEAD;
    if (f->what)
    {
        report(&a->reports, (TearReport){s, step, dead, f->what});
    }
    atomic_fetch_or(&s->signal, TEAR_MADE(step) | (f->plain ? TEAR_REDONE(step) : 0) |
                                    (why ? TEAR_BROKEN(step) : 0));
    return made;
}

// (a test: TEAR_FAULT)
static int planted(const TearStrands *r, TearNode x)
{
    return r->fault && mix(tear_id(x.strand) * TEAR_STEPS + x.step + 1) % r->fault == 0;
}

// Makes a step whose steps before were made, by the first route and then by the plain one.
static const void *make(TearAt *a, TearStrand *s, uint32_t step)
{
    const TearStrands *r = a->run;
    const TearNode node = {s, step};
    for (uint32_t i = a->depth; i--;)
    {
        if (a->frame[i].node.strand == s && a->frame[i].node.step == step)
        {
            a->frame[a->depth - 1].from = a->line_n + i;
            longjmp(a->frame[a->depth - 1].out, OUT_CIRCLE);
        }
    }
    if (a->line_n)
    {
        uint32_t from = seen_at(a, node);
        if (from != UINT32_MAX)
        {
            a->frame[a->depth - 1].from = from;
            longjmp(a->frame[a->depth - 1].out, OUT_CIRCLE);
        }
    }
    if (a->depth == DEEP)
    {
        a->stats.deep++;
        for (uint32_t i = 0; i < DEEP; i++)
        {
            line_push(a, a->frame[i].node);
        }
        a->first = node;
        longjmp(a->base, OUT_DEEP);
    }

    const uint32_t depth = a->depth;
    Frame *const f = &a->frame[depth];
    f->node = node;
    f->keep = arena_mark(&a->keep[depth]);
    f->temp = arena_mark(&a->temp[depth]);
    f->ticks = 0;
    f->why = NULL;
    f->what = NULL;
    f->plain = 0;
    a->depth = depth + 1;
    if (r->kept && keeper_kept(r, node))
    {
        f->plain = 1;
        f->what = "a fault: the process began again";
    }
    const TearWhy *before = step ? why_of(made_at(s, step - 1)) : NULL;
    const void *made;
    const int out = _setjmp(f->out);
    a->depth = depth + 1; // (it may have been left from deeper)
    if (out)
    {
        frame_back(a, f);
    }
    if (before)
    {
        made = no_value(a, *before);
    }
    else if (out == OUT_CIRCLE)
    {
        made = circle(a, f->from);
    }
    else if (out == OUT_NO_VALUE && f->why->kind == TEAR_CIRCLE)
    {
        made = no_value(a, *f->why);
    }
    else if (out && (f->plain || r->plan.strict))
    {
        made = no_value(a, (TearWhy){.kind = TEAR_DEAD, .what = f->what});
    }
    else
    {
        f->plain |= out != 0;
        f->ticks = 0;
        made = r->plan.step(a, s, step, f->plain);
        if (!made)
        {
            tear_fail(a, "a step made nothing");
        }
        if (!f->plain && planted(r, node))
        {
            tear_fail(a, "a fault planted by TEAR_FAULT");
        }
    }
    a->stats.steps++;
    a->stats.asked += depth != 0;
    made = publish(a, f, made);
    arena_back(&a->temp[depth], f->temp, r->jitter);
    a->depth = depth;
    return made;
}

// The answer to a question: this step of this strand, and those before it.
static const void *answer(TearAt *a, TearStrand *s, uint32_t step)
{
    const void *made = NULL;
    for (uint32_t k = 0; k <= step; k++)
    {
        made = made_at(s, k);
        made = made ? made : make(a, s, k);
    }
    return made;
}

const void *tear_ask(TearAt *a, TearStrand *s, uint32_t step)
{
    const void *made = made_at(s, step);
    if (!made)
    {
        made = answer(a, s, step);
    }
    else if (a->run->jitter && a->run->plan.same && a->depth < 4 && !draw(a, 8))
    {
        made = make(a, s, step); // (a test: is it made equal again?)
    }
    const TearWhy *why = why_of(made);
    if (why)
    {
        Frame *f = &a->frame[a->depth - 1];
        f->why = why;
        if (why->kind == TEAR_DEAD)
        {
            tear_fail(a, "what it asked for failed");
        }
        longjmp(f->out, OUT_NO_VALUE);
    }
    return made;
}

_Noreturn void tear_fail(TearAt *a, const char *what)
{
    Frame *f = &a->frame[a->depth - 1];
    f->what = f->what ? f->what : what;
    longjmp(f->out, OUT_FAILED);
}

void tear_tick(TearAt *a, uint64_t n)
{
    Frame *f = &a->frame[a->depth - 1];
    f->ticks += n;
    if (a->run->plan.limit && f->ticks > a->run->plan.limit)
    {
        tear_fail(a, "it went over the limit");
    }
}

void *tear_keep_bytes(TearAt *a, size_t size, size_t align)
{
    return arena_alloc(&a->keep[a->depth - 1], size, align);
}

void *tear_temp_bytes(TearAt *a, size_t size, size_t align)
{
    return arena_alloc(&a->temp[a->depth - 1], size, align);
}

void *tear_ctx(const TearAt *a)
{
    return a->run->plan.ctx;
}

TearStrand *tear_numbered(const TearAt *a, uint32_t number)
{
    return &a->run->strand[number];
}

uint32_t tear_at_worker(const TearAt *a)
{
    return a->worker;
}

// ---- children -----------------------------------------------------------------------------------

static void strand_init(TearStrand *s, uint32_t number)
{
    memset(s, 0, sizeof *s);
    s->number = number;
}

static void shard_widen(Shard *h)
{
    uint32_t cap = h->cap ? 2 * h->cap : 16;
    Child **bucket = calloc(cap, sizeof(Child *));
    if (!bucket)
    {
        tear_no_memory();
    }
    for (uint32_t i = 0; i < h->cap; i++)
    {
        for (Child *c = h->bucket[i], *next; c; c = next)
        {
            next = c->next;
            c->next = bucket[c->hash / SHARDS & (cap - 1)];
            bucket[c->hash / SHARDS & (cap - 1)] = c;
        }
    }
    free(h->bucket);
    h->bucket = bucket;
    h->cap = cap;
}

// (A step that is thrown away after this leaves the child: by the same step it is asked for again,
// and what it is depends on its name alone.)
TearStrand *tear_child(TearAt *a, const void *name, uint32_t len)
{
    uint64_t hash = 0x9E3779B97F4A7C15ull ^ len;
    for (uint32_t i = 0; i < len; i += 8)
    {
        uint64_t part = 0;
        memcpy(&part, (const char *)name + i, len - i < 8 ? len - i : 8);
        hash = mix(hash ^ part);
    }
    Shard *h = &a->run->shard[hash % SHARDS];
    pthread_mutex_lock(&h->lock);
    Child *c = h->cap ? h->bucket[hash / SHARDS & (h->cap - 1)] : NULL;
    while (c && (c->hash != hash || c->len != len || memcmp(c->name, name, len)))
    {
        c = c->next;
    }
    if (c)
    {
        pthread_mutex_unlock(&h->lock);
        return &c->strand;
    }
    if (h->n == h->cap)
    {
        shard_widen(h);
    }
    size_t size = (sizeof(Child) + len + TEAR_LINE - 1) & ~(size_t)(TEAR_LINE - 1);
    c = aligned_alloc(TEAR_LINE, size);
    if (!c)
    {
        tear_no_memory();
    }
    strand_init(&c->strand, TEAR_CHILD);
    c->hash = hash;
    c->len = len;
    memcpy(c->name, name, len);
    c->next = h->bucket[hash / SHARDS & (h->cap - 1)];
    h->bucket[hash / SHARDS & (h->cap - 1)] = c;
    h->n++;
    pthread_mutex_unlock(&h->lock);
    a->stats.children++;
    void *job = &c->strand;
    tear_found(a->grow, a->worker, &job, 1);
    return &c->strand;
}

// ---- the run ------------------------------------------------------------------------------------

// Those whose turn it is are told. Either who tells sees the signal, or who gave the signal sees
// that it is its turn (each writes its own, then reads the other's).
static void tell(TearAt *a, uint32_t number)
{
    TearStrands *r = a->run;
    atomic_fetch_or(&r->strand[number].signal, TEAR_ENDED);
    uint32_t at = atomic_load(&r->told);
    if (at != number)
    {
        return;
    }
    while (at < r->n && atomic_load(&r->strand[at].signal) & TEAR_ENDED &&
           !atomic_exchange(&r->telling, 1))
    {
        at = atomic_load(&r->told);
        while (at < r->n && atomic_load(&r->strand[at].signal) & TEAR_ENDED && keeper_goes_on())
        {
            r->plan.tell(r->plan.ctx, &r->strand[at], at < r->again);
            atomic_store(&r->told, ++at);
        }
        atomic_store(&r->telling, 0);
        if (!keeper_goes_on())
        {
            return;
        }
        at = atomic_load(&r->told);
    }
}

// 0: it waits for the disk, and another may have it already.
static int run_strand(TearAt *a, TearStrand *s)
{
    a->job = s;
    const int out = _setjmp(a->base);
    while (a->depth)
    {
        a->depth--;
        frame_back(a, &a->frame[a->depth]);
    }
    if (out == OUT_PARKED)
    {
        for (a->first.strand = NULL; a->line_n;)
        {
            line_pop(a);
        }
        return 0;
    }
    while (a->first.strand)
    {
        answer(a, a->first.strand, a->first.step);
        a->first = a->line_n ? line_pop(a) : (TearNode){0};
    }
    answer(a, a->job, a->run->plan.steps - 1);
    return 1;
}

static TearAt *at_worker(TearStrands *r, TearGrow *g, uint32_t worker)
{
    TearAt *a = r->at[worker];
    if (!a)
    {
        a = aligned_alloc(TEAR_LINE, sizeof(TearAt));
        if (!a)
        {
            tear_no_memory();
        }
        memset(a, 0, sizeof *a);
        a->run = r;
        a->grow = g;
        a->worker = worker;
        a->rng = worker + 1;
        r->at[worker] = a;
    }
    return a;
}

static void all_strands(TearStrands *r, TearGrow *g, uint32_t worker)
{
    void *some[256];
    for (uint32_t i = 0; i < r->n;)
    {
        uint32_t n = 0;
        for (; n < 256 && i < r->n; i++)
        {
            some[n++] = &r->strand[i];
        }
        tear_found(g, worker, some, n);
    }
}

static void run_jobs(TearGrow *g, void *ctx, void *const *jobs, uint32_t n, uint32_t worker)
{
    TearStrands *r = ctx;
    TearAt *a = at_worker(r, g, worker);
    keeper_worker(a);
    for (uint32_t i = 0; i < n; i++)
    {
        TearStrand *s = jobs[i];
        if (!s) // (the first job of all)
        {
            all_strands(r, g, worker);
            continue;
        }
        if (run_strand(a, s) && r->plan.tell && s->number != TEAR_CHILD)
        {
            tell(a, s->number);
        }
    }
    keeper_worker(NULL);
}

static int by_order(const void *x, const void *y)
{
    const TearReport *a = x, *b = y;
    return order((TearNode){a->strand, a->step}, (TearNode){b->strand, b->step});
}

TearStrands *tear_strands(Tear *t, uint32_t n, const TearPlan *plan)
{
    static uint32_t runs;
    const char *jitter = getenv("TEAR_JITTER"), *fault = getenv("TEAR_FAULT");
    TearStrands *r = aligned_alloc(TEAR_LINE, sizeof(TearStrands));
    TearStrand *strand = aligned_alloc(TEAR_LINE, (n ? n : 1) * sizeof(TearStrand));
    if (!plan->steps || plan->steps > TEAR_STEPS)
    {
        fprintf(stderr, "tear: a strand has 1 to %d steps\n", TEAR_STEPS);
        abort();
    }
    if (!r || !strand)
    {
        tear_no_memory();
    }
    memset(r, 0, sizeof *r);
    r->plan = *plan;
    r->plan.grain = plan->grain ? plan->grain : 16;
    r->plan.worth = plan->worth ? plan->worth : 32;
    r->strand = strand;
    r->n = n;
    r->id = runs++;
    r->jitter = jitter != NULL;
    r->fault = fault ? (uint32_t)strtoul(fault, NULL, 10) : 0;
    for (uint32_t i = 0; i < n; i++)
    {
        strand_init(&strand[i], i);
    }
    for (uint32_t i = 0; i < SHARDS; i++)
    {
        pthread_mutex_init(&r->shard[i].lock, NULL);
    }
    loads_open(r);
    keeper_run(r);
    tear_grow(t, NULL, r->plan.grain, r->plan.worth, run_jobs, r, NULL);
    loads_close(r);
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        TearAt *a = r->at[i];
        if (!a)
        {
            continue;
        }
        for (uint32_t k = 0; k < a->reports.n; k++)
        {
            report(&r->reports, a->reports.at[k]);
        }
        uint64_t *sum = (uint64_t *)&r->stats, *one = (uint64_t *)&a->stats;
        for (uint32_t k = 0; k < sizeof(TearStrandsStats) / sizeof(uint64_t); k++)
        {
            sum[k] += one[k];
        }
    }
    if (r->reports.n)
    {
        qsort(r->reports.at, r->reports.n, sizeof(TearReport), by_order);
    }
    return r;
}

void tear_strands_free(TearStrands *r)
{
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        TearAt *a = r->at[i];
        for (uint32_t d = 0; a && d < DEEP; d++)
        {
            arena_free(&a->keep[d]);
            arena_free(&a->temp[d]);
        }
        if (a)
        {
            free(a->line);
            free(a->seen);
            free(a->reports.at);
            free(a);
        }
    }
    for (uint32_t i = 0; i < SHARDS; i++)
    {
        for (uint32_t k = 0; k < r->shard[i].cap; k++)
        {
            for (Child *c = r->shard[i].bucket[k], *next; c; c = next)
            {
                next = c->next;
                free(c);
            }
        }
        free(r->shard[i].bucket);
        pthread_mutex_destroy(&r->shard[i].lock);
    }
    free(r->reports.at);
    free(r->strand);
    free(r);
}

TearStrand *tear_strand(const TearStrands *r, uint32_t number)
{
    return &r->strand[number];
}

const TearReport *tear_reports(const TearStrands *r, uint32_t *n)
{
    *n = r->reports.n;
    return r->reports.at;
}

static int by_name(const void *a, const void *b)
{
    uint32_t x, y;
    const void *p = tear_name(*(TearStrand *const *)a, &x),
               *q = tear_name(*(TearStrand *const *)b, &y);
    return x != y ? (x < y ? -1 : 1) : memcmp(p, q, x);
}

TearStrand **tear_children(const TearStrands *r, uint32_t *n)
{
    TearStrand **all = malloc((r->stats.children + 1) * sizeof *all);
    if (!all)
    {
        tear_no_memory();
    }
    *n = 0;
    for (uint32_t i = 0; i < SHARDS; i++)
    {
        for (uint32_t k = 0; k < r->shard[i].cap; k++)
        {
            for (Child *c = r->shard[i].bucket[k]; c; c = c->next)
            {
                all[(*n)++] = &c->strand;
            }
        }
    }
    qsort(all, *n, sizeof *all, by_name);
    return all;
}

TearStrandsStats tear_strands_stats(const TearStrands *r)
{
    return r->stats;
}
