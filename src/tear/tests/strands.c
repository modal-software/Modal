// strands.c: strands, signals and the keeper alone. A graph of questions is drawn; it has circles,
// steps that fail by the first route or by both, that go over the limit, that wait for the disk and
// that bear children. What it must give is found by one thread that knows nothing of the engine
// (the oracle), and the engine must give that with any number of workers: every value, every
// circle, every report, told in order.
//
//   strands                 the test (TEAR_JITTER=N: with another order)
//   strands bench [N]       what a strand costs
//   strands fault HOW W     a run that faults; the test calls itself so
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/work/strand.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// A checker takes the faults for its own, and is slow: it has smaller graphs, and none that faults.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define CHECKED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define CHECKED 1
#endif
#endif
#ifndef CHECKED
#define CHECKED 0
#endif

enum
{
    MOST = 24000, // strands
    CHILDREN = 600,
    STEPS = 3,
    LOADS = 40,
    LIMIT = 1000,
    ASKS = 4
};

typedef enum
{
    MIXED, // some of all
    LINE,  // each asks the next: a line of questions as long as the graph
    RING,  // and the last asks the first
    CLEAN, // nothing fails by itself, and both routes give the same
    SHAPES
} Shape;

typedef struct
{
    uint64_t value;
    uint64_t guard[2];
} Answer;

// ---- what each step does, from its number alone -------------------------------------------------

typedef struct
{
    uint32_t asks, v[ASKS], step[ASKS];
    uint32_t after; // it fails after so many questions
    uint32_t load;  // it needs this load (LOADS: none)
    enum
    {
        GOES,
        FAILS,
        TICKS,
        NOTHING
    } end;
} Doing;

static struct
{
    Shape shape;
    uint64_t seed;
    uint32_t n;
    int fault; // (which fault, in `strands fault`)
} graph;

static uint64_t mix(uint64_t h)
{
    h = (h ^ h >> 31) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ h >> 29) * 0x94D049BB133111EBull;
    return h ^ h >> 32;
}

static uint64_t part(uint64_t *h)
{
    return *h = mix(*h + 0x9E3779B97F4A7C15ull);
}

static Doing doing(uint32_t v, uint32_t step, int plain)
{
    uint64_t h = mix(graph.seed * 1000003 + v * 8ull + step);
    Doing d = {.load = LOADS};
    if (graph.shape == LINE || graph.shape == RING)
    {
        uint32_t next = v + 1 < graph.n ? v + 1 : graph.shape == RING ? graph.n / 3 : v;
        d.asks = step == 0 && next != v;
        d.v[0] = next;
        d.load = v % 97 == 13 ? v % LOADS : LOADS;
        return d;
    }
    d.asks = (uint32_t)(part(&h) % (ASKS + 1));
    for (uint32_t i = 0; i < d.asks; i++)
    {
        uint32_t any =
            part(&h) % 40 == 0 && graph.shape == MIXED; // (one in so many may close a circle)
        uint32_t among = any || v == 0 ? graph.n + CHILDREN : v;
        d.v[i] = (uint32_t)(part(&h) % among);
        d.v[i] =
            part(&h) % 6 == 0 && v < graph.n ? graph.n + (uint32_t)(part(&h) % CHILDREN) : d.v[i];
        d.step[i] = (uint32_t)(part(&h) % STEPS);
        if (d.v[i] == v || (graph.shape == CLEAN && d.v[i] > v))
        {
            d.v[i] = v ? v - 1 : 0;
            d.step[i] = v ? d.step[i] : 0;
        }
    }
    d.asks = v == 0 && graph.shape == CLEAN ? 0 : d.asks;
    if (part(&h) % 11 == 0)
    {
        d.load = (uint32_t)(part(&h) % LOADS);
    }
    uint64_t ill = part(&h) % 60, worse = part(&h) % 4;
    d.after = (uint32_t)(part(&h) % (d.asks + 1));
    if (graph.shape == MIXED && ill < 3 && (!plain || !worse))
    {
        d.end = ill == 0 ? FAILS : ill == 1 ? TICKS : NOTHING;
    }
    if (plain && graph.shape == MIXED)
    {
        d.asks /= 2; // (it needs less: so it may be made where the first route was not)
        d.after = d.after < d.asks ? d.after : d.asks;
    }
    return d;
}

static uint64_t with(uint64_t value, uint64_t more)
{
    return mix(value * 31 + more);
}

static uint64_t load_value(uint32_t load)
{
    return mix(load + 77);
}

static uint64_t start(uint32_t v, uint32_t step, int plain)
{
    return mix(v * 16ull + step * 2 + (plain && graph.shape == MIXED));
}

// ---- the oracle ---------------------------------------------------------------------------------

typedef struct
{
    enum
    {
        NOT_YET,
        BEGUN,
        VALUE,
        CIRCLE,
        DEAD
    } is;
    int failed;     // it is in the reports
    uint64_t value; // of a circle: what its members are
} Truth;

static Truth truth[MOST + CHILDREN][STEPS];
static struct
{
    uint32_t v, step;
} chain[(MOST + CHILDREN) * STEPS];
static uint32_t chain_n;

static Truth *true_answer(uint32_t v, uint32_t step);

static uint64_t circle_value(uint64_t h, uint32_t v, uint32_t step)
{
    return with(h, v * 8ull + step);
}

// Returns what it asked for, when that has no value.
static Truth *true_step(uint32_t v, uint32_t step, int plain, uint64_t *value)
{
    static Truth fails = {.is = DEAD};
    Doing d = doing(v, step, plain);
    *value = start(v, step, plain);
    for (uint32_t i = 0; i < d.asks; i++)
    {
        if (d.end != GOES && d.after == i)
        {
            return &fails;
        }
        Truth *t = true_answer(d.v[i], d.step[i]);
        if (t->is != VALUE)
        {
            return t;
        }
        *value = with(*value, t->value);
    }
    *value = d.load < LOADS ? with(*value, load_value(d.load)) : *value;
    return d.end == GOES ? NULL : &fails;
}

static void true_make(uint32_t v, uint32_t step)
{
    Truth *t = &truth[v][step];
    if (step && truth[v][step - 1].is != VALUE)
    {
        *t = truth[v][step - 1];
        t->failed = 0;
        return;
    }
    t->is = BEGUN;
    chain[chain_n].v = v;
    chain[chain_n++].step = step;
    Truth *of = true_step(v, step, 0, &t->value);
    if (of && of->is == DEAD)
    {
        t->failed = 1;
        of = true_step(v, step, 1, &t->value);
    }
    chain_n--;
    t->is = of ? of->is : VALUE;
    t->value = of ? of->value : t->value;
}

static Truth *true_answer(uint32_t v, uint32_t step)
{
    for (uint32_t k = 0; k <= step; k++)
    {
        Truth *t = &truth[v][k];
        if (t->is == BEGUN)
        {
            static Truth circle;
            uint32_t from = chain_n, least;
            while (chain[--from].v != v || chain[from].step != k)
            {
            }
            least = from;
            for (uint32_t i = from; i < chain_n; i++)
            {
                least = chain[i].v * 8 + chain[i].step < chain[least].v * 8 + chain[least].step
                            ? i
                            : least;
            }
            uint64_t h = 1;
            for (uint32_t i = 0, n = chain_n - from; i < n; i++)
            {
                uint32_t at = from + (least - from + i) % n;
                h = circle_value(h, chain[at].v, chain[at].step);
            }
            circle = (Truth){.is = CIRCLE, .value = h};
            return &circle;
        }
        if (t->is == NOT_YET)
        {
            true_make(v, k);
        }
    }
    return &truth[v][step];
}

static void *oracle(void *arg)
{
    (void)arg;
    memset(truth, 0, sizeof truth);
    chain_n = 0;
    for (uint32_t v = 0; v < graph.n; v++)
    {
        true_answer(v, STEPS - 1);
    }
    for (int more = 1; more;) // (a child that was asked for one step goes through all)
    {
        more = 0;
        for (uint32_t v = graph.n; v < graph.n + CHILDREN; v++)
        {
            if (truth[v][0].is && !truth[v][STEPS - 1].is)
            {
                true_answer(v, STEPS - 1);
                more = 1;
            }
        }
    }
    return NULL;
}

static void find_truth(void)
{
    pthread_t thread;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, (size_t)1 << 30); // (it is as deep as the graph)
    if (pthread_create(&thread, &at, oracle, NULL))
    {
        abort();
    }
    pthread_join(thread, NULL);
    pthread_attr_destroy(&at);
}

// ---- the same, by strands -----------------------------------------------------------------------

typedef struct
{
    TearLoad load[LOADS];
    uint64_t read[LOADS];
    _Atomic uint32_t reads;
    TearStrand *_Atomic child[CHILDREN];
    uint32_t told, wrong;
    int say;
} Host;

static Host host;

static void disk(void *arg)
{
    uint64_t *to = arg;
    usleep(100);
    *to = load_value((uint32_t)(to - host.read));
    atomic_fetch_add(&host.reads, 1);
}

static uint32_t number_of(const TearStrand *s)
{
    if (s->number != TEAR_CHILD)
    {
        return s->number;
    }
    uint32_t len;
    const unsigned char *name = tear_name(s, &len);
    return len == 5 ? graph.n + ((uint32_t)name[3] << 8 | name[4]) : UINT32_MAX;
}

static TearStrand *strand_of(TearAt *a, uint32_t v)
{
    if (v < graph.n)
    {
        return tear_numbered(a, v);
    }
    uint32_t c = v - graph.n;
    TearStrand *s =
        tear_child(a, (unsigned char[]){'c', 'h', 0, (unsigned char)(c >> 8), (unsigned char)c}, 5);
    atomic_store(&host.child[c], s);
    return s;
}

static int *volatile nowhere;

static __attribute__((noinline)) void fall(int how)
{
    if (how == 1)
    {
        *nowhere = 1;
    }
    else if (how == 2)
    {
        abort();
    }
    else
    {
        volatile char big[4096];
        big[0] = (char)how;
        fall(how + (big[0] != 0));
        big[1] = 0;
    }
}

static const void *step_of(TearAt *a, TearStrand *s, uint32_t step, int plain)
{
    const uint32_t v = number_of(s);
    Doing d = doing(v, step, plain);
    Answer *made = TEAR_KEEP(a, Answer, 1);
    uint64_t *temp = TEAR_TEMP(a, uint64_t, 40);
    made->value = start(v, step, plain);
    made->guard[0] = made->guard[1] = v;
    for (uint32_t i = 0; i < 40; i++)
    {
        temp[i] = v + i;
    }
    tear_tick(a, LIMIT * 6 /
                     10); // (more than half: neither the route before nor what it asks counts here)
    if (d.load < LOADS && v % 2)
    {
        tear_load(a, &host.load[d.load]);
    }
    for (uint32_t i = 0;; i++)
    {
        if (d.after == i && d.end == FAILS)
        {
            tear_fail(a, "drawn");
        }
        if (d.after == i && d.end == NOTHING)
        {
            return NULL;
        }
        while (d.after == i && d.end == TICKS)
        {
            tear_tick(a, 100);
        }
        if (i == d.asks)
        {
            break;
        }
        const Answer *of = tear_ask(a, strand_of(a, d.v[i]), d.step[i]);
        made->value = with(made->value, of->value);
    }
    if (d.load < LOADS)
    {
        tear_need(a, &host.load[d.load]);
        made->value = with(made->value, host.read[d.load]);
    }
    // (what others made in between did not touch what is this one's)
    for (uint32_t i = 0; i < 40; i++)
    {
        made->guard[1] += temp[i] != v + i;
    }
    if (graph.fault && !plain && v % 1500 == 700 && step == v / 1500 % STEPS)
    {
        fall(graph.fault > 3 ? 1 + (int)(v / 1500 % 3) : graph.fault);
    }
    return made;
}

static void told(void *ctx, TearStrand *s, int again)
{
    (void)ctx;
    host.wrong += s->number != host.told++;
    if (host.say && !again)
    {
        char line[64];
        const TearWhy *why;
        const Answer *made = tear_made(s, STEPS - 1, &why);
        int n = snprintf(line, sizeof line, "%u %llx\n", s->number,
                         made ? (unsigned long long)made->value : 0);
        host.wrong += write(1, line, (size_t)n) != n;
    }
}

static int same(void *ctx, uint32_t step, const void *x, const void *y)
{
    (void)ctx, (void)step;
    return !memcmp(x, y, sizeof(Answer));
}

static TearStrands *run_graph(Tear *t, int strict)
{
    memset(&host, 0, sizeof host);
    for (uint32_t i = 0; i < LOADS; i++)
    {
        host.load[i].call = disk;
        host.load[i].arg = &host.read[i];
    }
    host.say = graph.fault != 0;
    TearPlan plan = {.steps = STEPS,
                     .step = step_of,
                     .tell = told,
                     .limit = LIMIT,
                     .same = same,
                     .strict = strict};
    return tear_strands(t, graph.n, &plan);
}

static int check(TearStrands *r)
{
    int bad = 0;
    uint32_t failed = 0, reports;
    for (uint32_t v = 0; v < graph.n + CHILDREN; v++)
    {
        TearStrand *s = v < graph.n ? tear_strand(r, v) : host.child[v - graph.n];
        if (!s || !truth[v][0].is)
        {
            bad += (s != NULL) != (truth[v][0].is != NOT_YET);
            continue;
        }
        for (uint32_t k = 0; k < STEPS; k++)
        {
            const Truth *t = &truth[v][k];
            const TearWhy *why;
            const Answer *made = tear_made(s, k, &why);
            failed += t->failed != 0;
            bad += !(s->signal & TEAR_MADE(k)) ||
                   !(s->signal & TEAR_BROKEN(k)) != (t->is == VALUE) ||
                   (s->signal & TEAR_REDONE(k) && !t->failed);
            if (t->is == VALUE)
            {
                bad +=
                    !made || made->value != t->value || made->guard[0] != v || made->guard[1] != v;
            }
            else if (made || !why || why->kind != (t->is == DEAD ? TEAR_DEAD : TEAR_CIRCLE))
            {
                bad++;
            }
            else if (t->is == CIRCLE)
            {
                uint64_t h = 1;
                for (uint32_t i = 0; i < why->n; i++)
                {
                    h = circle_value(h, number_of(why->circle[i].strand), why->circle[i].step);
                }
                bad += h != t->value;
            }
        }
    }
    const TearReport *p = tear_reports(r, &reports);
    bad += reports != failed;
    uint32_t last = 0;
    for (uint32_t i = 0; i < reports; i++)
    {
        uint32_t v = number_of(p[i].strand), at = v * 8 + p[i].step + 1;
        bad += at <= last || !truth[v][p[i].step].failed ||
               p[i].dead != (truth[v][p[i].step].is == DEAD);
        last = at;
    }
    TearStrandsStats st = tear_strands_stats(r);
    return bad + (host.told != graph.n) + (int)host.wrong + (st.different != 0);
}

// ---- the tests ----------------------------------------------------------------------------------

static int one_graph(uint32_t workers, TearStrandsStats *all)
{
    Tear *t = tear_open(workers);
    TearStrands *r = run_graph(t, 0);
    int wrong = check(r);
    if (wrong)
    {
        printf("shape %d, %u strands, %u workers: %d wrong\n", graph.shape, graph.n, workers,
               wrong);
    }
    TearStrandsStats st = tear_strands_stats(r);
    for (uint32_t k = 0; k < sizeof st / sizeof(uint64_t); k++)
    {
        ((uint64_t *)all)[k] += ((uint64_t *)&st)[k];
    }
    tear_strands_free(r);
    tear_close(t);
    return wrong;
}

static int graphs(int *runs, TearStrandsStats *all)
{
    static const uint32_t sizes[] = {0, 1, 2, 60, 700, CHECKED ? 900 : 5000};
    int bad = 0;
    const char *jitter = getenv("TEAR_JITTER");
    for (graph.shape = MIXED; graph.shape < SHAPES; graph.shape++)
    {
        for (uint32_t s = 0; s < sizeof sizes / sizeof *sizes; s++)
        {
            graph.n = sizes[s];
            graph.seed = s * 10 + graph.shape + (jitter ? strtoul(jitter, NULL, 10) * 1000 : 0);
            find_truth();
            for (uint32_t w = 1; w <= 8; w += w < 4 ? 1 : 4, ++*runs)
            {
                bad += one_graph(w, all);
            }
        }
    }
    // A small one, that waits for the disk with nothing else to do: how it ends is what may go
    // wrong.
    graph.shape = MIXED, graph.n = 60, graph.seed = 30;
    find_truth();
    for (uint32_t i = 0; i < 1500; i++, ++*runs)
    {
        bad += one_graph(2 + i % 3, all);
    }
    return bad;
}

// Faults planted in every step: the plain route gives the same, and each is in the reports. Strict:
// none is redone.
static int planted(uint32_t *redone)
{
    graph.shape = CLEAN, graph.n = 2000, graph.seed = 5;
    find_truth();
    setenv("TEAR_FAULT", "7", 1);
    Tear *t = tear_open(4);
    TearStrands *r = run_graph(t, 0);
    int bad = 0;
    for (uint32_t v = 0; v < graph.n; v++)
    {
        for (uint32_t k = 0; k < STEPS; k++)
        {
            const Answer *made = tear_made(tear_strand(r, v), k, NULL);
            bad += !made || made->value != truth[v][k].value;
        }
    }
    const TearReport *p = tear_reports(r, redone);
    bad += *redone < 2000 * STEPS / 9;
    for (uint32_t i = 0; i < *redone; i++)
    {
        bad += p[i].dead || !strstr(p[i].what, "planted");
    }
    tear_strands_free(r);
    r = run_graph(t, 1);
    uint32_t n;
    p = tear_reports(r, &n);
    bad += !n;
    for (uint32_t i = 0; i < n; i++)
    {
        bad += !p[i].dead;
    }
    tear_strands_free(r);
    tear_close(t);
    unsetenv("TEAR_FAULT");
    return bad;
}

// The program runs itself, and its output with faults must be the one without.
static uint64_t output_of(const char *self, const char *how, const char *workers, int *status)
{
    char command[4096];
    snprintf(command, sizeof command, "'%s' fault %s %s 2>/dev/null", self, how, workers);
    FILE *p = popen(command, "r");
    uint64_t h = 1;
    for (int c; p && (c = getc(p)) != EOF;)
    {
        h = with(h, (uint64_t)c);
    }
    *status = p ? pclose(p) : -1;
    return h;
}

static int faults(const char *self, int *runs)
{
    int bad = 0, status;
    uint64_t want = output_of(self, "0", "2", &status);
    bad += status != 0;
    static const char *const how[] = {"1", "2", "3", "4"}, *const workers[] = {"1", "2", "4", "8"};
    for (int i = 0; i < 4; i++)
    {
        for (int w = 0; w < 4; w++, ++*runs)
        {
            uint64_t got = output_of(self, how[i], workers[w], &status);
            int wrong = got != want || status != 0;
            if (wrong)
            {
                printf("fault %s, %s workers: status %x, output %s\n", how[i], workers[w], status,
                       got == want ? "right" : "wrong");
            }
            bad += wrong;
        }
    }
    output_of(self, "many", "4",
              &status); // (more than it begins again for: it dies, and does not go on forever)
    bad += status == 0;
    return bad;
}

static int one_with_faults(char **argv)
{
    tear_keeper(argv);
    graph.shape = CLEAN, graph.seed = 9;
    graph.n = !strcmp(argv[2], "many") ? 1500 * (TEAR_RESTARTS + 2) : 1500 * 3;
    graph.fault = !strcmp(argv[2], "many") ? 1 : atoi(argv[2]);
    Tear *t = tear_open((uint32_t)atoi(argv[3]));
    for (int turn = 0; turn < 2; turn++) // (two runs: what was said in the first is not said again)
    {
        graph.seed += (uint64_t)turn;
        memset(&host, 0, sizeof host);
        for (uint32_t i = 0; i < LOADS; i++)
        {
            host.load[i] = (TearLoad){.call = disk, .arg = &host.read[i]};
        }
        host.say = 1;
        TearPlan plan = {
            .steps = STEPS, .step = step_of, .tell = told, .limit = LIMIT, .same = same};
        TearStrands *r = tear_strands(t, graph.n, &plan);
        uint32_t n;
        tear_reports(r, &n);
        if (host.wrong || host.told != graph.n || (!graph.fault ? n : n > TEAR_RESTARTS))
        {
            return 1;
        }
        tear_strands_free(r);
    }
    tear_close(t);
    return 0;
}

// ---- what it costs ------------------------------------------------------------------------------

static double now(void)
{
    struct timespec s;
    clock_gettime(CLOCK_MONOTONIC, &s);
    return (double)s.tv_sec * 1e9 + (double)s.tv_nsec;
}

static const void *little(TearAt *a, TearStrand *s, uint32_t step, int plain)
{
    uint64_t *made = TEAR_KEEP(a, uint64_t, 1);
    *made = s->number + step + (uint32_t)plain;
    return made;
}

static const void *asks_before(TearAt *a, TearStrand *s, uint32_t step, int plain)
{
    uint64_t *made = TEAR_KEEP(a, uint64_t, 1);
    *made = step + (uint32_t)plain;
    if (s->number > 1)
    {
        *made += *(const uint64_t *)tear_ask(a, tear_numbered(a, s->number / 2), 0);
    }
    return made;
}

static uint64_t *bench_out;

static void grow_job(TearGrow *g, void *ctx, void *const *jobs, uint32_t n, uint32_t worker)
{
    uint32_t *all = ctx;
    if (!jobs[0])
    {
        void **some = malloc(*all * sizeof(void *));
        for (uint32_t i = 0; i < *all; i++)
        {
            some[i] = &bench_out[i];
        }
        tear_found(g, worker, some, *all);
        free(some);
        return;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        *(uint64_t *)jobs[i] = (uint64_t)((uint64_t *)jobs[i] - bench_out);
    }
}

static void green_one(TearGreen *g, void *ctx)
{
    (void)g;
    *(uint64_t *)ctx = 1;
}

static void green_all(TearGreen *g, void *ctx)
{
    for (uint32_t i = 0; i < *(uint32_t *)ctx; i++)
    {
        tear_spawn(g, green_one, &bench_out[i], 1);
    }
}

static int bench(uint32_t n)
{
    bench_out = calloc(n, sizeof(uint64_t));
    printf("ns a strand, all included, best of 15; %u strands\n", n);
    for (uint32_t w = 1; w <= 4; w *= 2)
    {
        double best[6] = {1e18, 1e18, 1e18, 1e18, 1e18, 1e18};
        Tear *t = tear_open(w);
        for (int turn = 0; turn < 15; turn++)
        {
            double at = now();
            tear_grow(t, NULL, 16, 32, grow_job, &n, NULL);
            double took = now() - at;
            best[0] = took < best[0] ? took : best[0];
            at = now();
            tear_green(t, green_all, &n, 0, NULL);
            took = now() - at;
            best[5] = took < best[5] ? took : best[5];
            for (int k = 1; k < 5; k++)
            {
                TearPlan plan = {.steps = k == 2 ? 3 : 1, .step = k == 3 ? asks_before : little};
                const uint32_t many = k == 4 ? 1 : n;
                at = now();
                TearStrands *r = tear_strands(t, many, &plan);
                tear_strands_free(r);
                took = now() - at;
                best[k] = took < best[k] ? took : best[k];
            }
        }
        tear_close(t);
        printf("%u workers: a job of tear_grow %.0f; a green task %.0f; a strand of one step %.0f; "
               "three steps %.0f; one that asks %.0f; "
               "a run of a single strand %.1f us\n",
               w, best[0] / n, best[5] / n, best[1] / n, best[2] / n, best[3] / n, best[4] / 1000);
    }
    free(bench_out);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 3 && !strcmp(argv[1], "fault"))
    {
        return one_with_faults(argv);
    }
    if (argc > 1 && !strcmp(argv[1], "bench"))
    {
        return bench(argc > 2 ? (uint32_t)atoi(argv[2]) : 54000);
    }
    int runs = 0, fault_runs = 0;
    uint32_t redone;
    TearStrandsStats st = {0};
    int bad = graphs(&runs, &st), plant_bad = planted(&redone),
        fault_bad = CHECKED ? 0 : faults(argv[0], &fault_runs);
    printf("strands: %d graphs, %d wrong; %u faults planted, %d wrong; %d runs with a fault of "
           "memory, %d wrong\n",
           runs, bad, redone, plant_bad, fault_runs, fault_bad);
    printf("  %llu steps, %llu made by who asked, %llu made twice, %llu waits for the disk, %llu "
           "lines too long, "
           "%llu children\n",
           (unsigned long long)st.steps, (unsigned long long)st.asked, (unsigned long long)st.twice,
           (unsigned long long)st.parked, (unsigned long long)st.deep,
           (unsigned long long)st.children);
    return bad + plant_bad + fault_bad != 0;
}
