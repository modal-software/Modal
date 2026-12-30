// main.c: the compiler from the command line: a text, its strands, and the program.
#define _GNU_SOURCE
#include "tear/finish/finish.h"
#include "v4/say/doors.h"
#include "v4/say/say.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef struct
{
    enum
    {
        DO_CHECK,
        DO_RUN,
        DO_FILE,
        DO_TAPE
    } what;
    const char *file, *out;
    uint32_t jobs, without, back;
    int stats, asked;
} Ask;

typedef struct
{
    Program p;
    Tear *tear;
    TearStrands *run;
    TearData *data;
    uint64_t *first; // of each variable: its first value
    double at[6];    // when each part ended, in ms
    int receives;    // a name would receive a stop, and that is not written yet
} Compile;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void *zeroed(size_t n, size_t size)
{
    void *at = calloc(n + 1, size);
    if (!at)
    {
        fputs("fatal: no memory\n", stderr);
        exit(1);
    }
    return at;
}

// ---- the text -----------------------------------------------------------------------------------

static const char *text_of(const char *file, uint32_t *len) // of malloc, and 64 bytes of zero
{
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st))
    {
        fprintf(stderr, "fatal: %s: %s\n", file, strerror(errno));
        exit(1);
    }
    if (!S_ISREG(st.st_mode) || st.st_size > INT32_MAX)
    {
        fprintf(stderr, "fatal: %s: it is not a file of less than 2 GB\n", file);
        exit(1);
    }
    size_t size = (size_t)st.st_size, n = 0;
    char *b = malloc(size + 64);
    if (!b)
    {
        fputs("fatal: no memory\n", stderr);
        exit(1);
    }
    for (ssize_t k; n < size && (k = read(fd, b + n, size - n)) != 0; n += (size_t)k)
    {
        if (k < 0)
        {
            fprintf(stderr, "fatal: %s: %s\n", file, strerror(errno));
            exit(1);
        }
    }
    close(fd);
    memset(b + n, 0, size + 64 - n);
    if (memchr(b, 0, n))
    {
        fprintf(stderr, "%s: unsupported: a byte 0 in the text\n", file);
        exit(2);
    }
    *len = (uint32_t)n;
    return b;
}

// Is there a file with this name where the program is? It would have something to say of it.
static int beside(const char *file, const char *name)
{
    const char *bar = strrchr(file, '/');
    size_t n = bar ? (size_t)(bar + 1 - file) : 0;
    char *path = zeroed(n + strlen(name), 1);
    memcpy(path, file, n);
    strcpy(path + n, name);
    int is = !access(path, F_OK);
    free(path);
    return is;
}

// ---- the strands --------------------------------------------------------------------------------

static const void *step(TearAt *a, TearStrand *s, uint32_t which, int plain)
{
    static const Face door;
    const Program *p = tear_ctx(a);
    if (which == STEP_FACE)
    {
        return s->number != TEAR_CHILD && s->number >= p->nitem ? &door : face_step(a, p, s);
    }
    return which == STEP_SHORT ? (const void *)short_step(a, p, s, plain)
                               : (const void *)body_step(a, p, s, plain);
}

static void say_strand(Say *say, const Program *p, const TearStrand *s)
{
    for (uint32_t k = STEP_FACE; k < STEPS; k++)
    {
        const TearWhy *why = NULL;
        const void *made = tear_made(s, k, &why);
        if (made)
        {
            say_fault(say, k == STEP_FACE   ? ((const Face *)made)->fault
                           : k == STEP_BODY ? ((const Body *)made)->fault
                                            : NULL);
            continue;
        }
        if (why->kind == TEAR_CIRCLE)
        {
            uint32_t item, at;
            strand_made_of(s, &item, &at);
            Fault f = {at ? at : p->item[item].name, 1, "what needs itself to be known"};
            say_fault(say, &f);
            return;
        }
        fprintf(say->to, "fatal: %s: %s\n", p->file, why->what);
        say->errors++;
        return;
    }
}

static void say_reports(const Compile *c)
{
    uint32_t n;
    const TearReport *r = tear_reports(c->run, &n);
    for (uint32_t i = 0; i < n; i++)
    {
        fprintf(stderr, "%s: a step failed (%s), and was made by the plain route\n", c->p.file,
                r[i].what);
    }
}

static int is_wrong(const Compile *c) // all that is wrong is said: 0, or the status to end with
{
    Say say = {.to = stderr, .p = &c->p};
    say_fault(&say, &c->p.fault);
    if (c->run)
    {
        uint32_t n;
        for (uint32_t i = 0; i < c->p.nitem + DOORS; i++)
        {
            say_strand(&say, &c->p, tear_strand(c->run, i));
        }
        TearStrand **child = tear_children(c->run, &n);
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t item, at;
            if (!strand_made_of(child[i], &item,
                                &at)) // (that one is of a function that says it too)
            {
                say_strand(&say, &c->p, child[i]);
            }
        }
        free(child);
        say_reports(c);
    }
    say_end(&say);
    return say.errors ? 1 : say.unsupported ? 2 : 0;
}

// ---- the program --------------------------------------------------------------------------------

static const Body *body_of(const Compile *c, uint64_t who)
{
    const TearStrand *s = who < c->p.nitem + DOORS ? tear_strand(c->run, (uint32_t)who)
                                                   : (const TearStrand *)(uintptr_t)who;
    return tear_made(s, STEP_BODY, NULL);
}

static const TearPiece *piece(void *ctx, uint64_t who)
{
    return body_of(ctx, who)->piece;
}

static int before(void *ctx, uint64_t a, uint64_t b)
{
    uint32_t na, nb;
    (void)ctx;
    const void *x = tear_name((const TearStrand *)(uintptr_t)a, &na),
               *y = tear_name((const TearStrand *)(uintptr_t)b, &nb);
    return na != nb ? na < nb : memcmp(x, y, na) < 0;
}

static void say_of(void *ctx, uint64_t who, const TearStop *stop, uint32_t say[4])
{
    const Program *p = &((const Compile *)ctx)->p;
    if (stop)
    {
        program_place(p, stop->place, &say[0], &say[1]);
        say[2] = stop->why;
        say[3] = (uint32_t)stop->number;
        return;
    }
    say[3] = 1;
    if (who >= p->nitem && who < p->nitem + DOORS)
    {
        return;
    }
    uint32_t item = (uint32_t)who, at = 0;
    if (who >= p->nitem)
    {
        strand_made_of((const TearStrand *)(uintptr_t)who, &item, &at);
    }
    program_place(p, at ? at : p->item[item].name, &say[0], &say[1]);
}

static void data(Compile *c)
{
    const Program *p = &c->p;
    c->data = zeroed(p->nitem + DATAS, sizeof *c->data);
    c->first = zeroed(p->nitem, sizeof *c->first);
    for (uint32_t i = 0; i < p->nitem; i++)
    {
        const Face *f = tear_made(tear_strand(c->run, i), STEP_FACE, NULL);
        const int kind = p->item[i].kind;
        if (kind != ITEM_VARIABLE &&
            (kind != ITEM_CONSTANT || !f->gives ||
             (f->gives->kind != TYPE_STRUCT && f->gives->kind != TYPE_UNION)))
        {
            continue;
        }
        if (f->gives->kind != TYPE_SCALAR &&
            (f->gives->kind != TYPE_ARRAY || f->gives->of->kind != TYPE_SCALAR))
        {
            c->data[i] = (TearData){f->first ? DATA_BYTES : DATA_ZERO,
                                    8,
                                    f->first ? f->nfirst : type_size(f->gives),
                                    f->first,
                                    f->ninside,
                                    f->inside};
            continue;
        }
        const Type *t = f->gives->kind == TYPE_ARRAY ? f->gives->of : f->gives;
        uint32_t size = tear_bits[t->ty] / 8, count = f->gives->count;
        TearData *d = &c->data[i];
        *d = (TearData){DATA_ZERO, size, (count ? count : 1ul) * size, NULL, 0, NULL};
        if (count)
        {
            d->align = 16;
        }
        c->first[i] = (uint64_t)f->value;
        if (c->first[i])
        {
            d->kind = DATA_BYTES;
            d->bytes = &c->first[i];
        }
    }
    TearData *d = &c->data[p->nitem];
    d[DATA_WAITS] = (TearData){DATA_ZERO, 8, 16, NULL, 0, NULL};
    d[DATA_WAITING] = (TearData){DATA_ZERO, 16, WAITING_SIZE, NULL, 0, NULL};
    d[DATA_PLACES] = (TearData){DATA_STOPS, 4, 0, NULL, 0, NULL};
    d[DATA_WHO] = (TearData){DATA_FUNCTIONS, 4, 0, NULL, 0, NULL};
    d[DATA_ALTERNATE] = (TearData){DATA_ZERO, 16, ALTERNATE_SIZE, NULL, 0, NULL};
}

// Is there a place to stop in who, or in whom it calls? seen: a byte for each of the reached.
static int may_stop(const Compile *c, TearReach *r, uint8_t *seen, uint64_t who)
{
    uint32_t at = 0;
    while (at < r->n && r->fn[at].who != who)
    {
        at++;
    }
    if (at == r->n || seen[at])
    {
        return 0;
    }
    seen[at] = 1;
    const TearPiece *k = r->fn[at].piece;
    int stops = k->nstop != 0;
    for (uint32_t i = 0; i < k->nhole && !stops; i++)
    {
        stops = k->hole[i].kind <= HOLE_FUNC && may_stop(c, r, seen, k->hole[i].who);
    }
    return stops;
}

// `n, e := f()` receives the stops of f too, and that is not written yet: does it need it?
static int catches_stop(const Compile *c, TearReach *r)
{
    const Program *p = &c->p;
    int stops = 0;
    for (uint32_t i = 0; r->stops && i < r->n && !stops; i++)
    {
        const uint64_t who = r->fn[i].who;
        const Body *b = who >= p->nitem && who < p->nitem + DOORS ? NULL : body_of(c, who);
        for (uint32_t k = 0; b && k < b->ncaught && !stops; k++)
        {
            uint8_t *seen = zeroed(r->n, 1);
            stops = may_stop(c, r, seen, b->caught[k].who);
            free(seen);
            if (stops)
            {
                uint32_t line, column;
                program_place(p, b->caught[k].at, &line, &column);
                fprintf(stderr, "%s: unsupported: a stop that a name receives (%s:%u:%u)\n",
                        p->file, p->file, line, column);
            }
        }
    }
    return stops;
}

static TearImage *image(Compile *c, TearReach *r)
{
    const Program *p = &c->p;
    uint32_t n = p->nitem + DOORS;
    TearParts parts = {.ctx = c,
                       .piece = piece,
                       .numbered = n,
                       .before = before,
                       .say = say_of,
                       .data = c->data,
                       .ndata = p->nitem + DATAS};
    const Face *f = p->main == UINT32_MAX || p->item[p->main].kind != ITEM_FUNCTION
                        ? NULL
                        : tear_made(tear_strand(c->run, p->main), STEP_FACE, NULL);
    if (!f || f->np)
    {
        fprintf(stderr,
                "\nerror [%s:1:1]: backend native: the program needs one `main()` without "
                "parameters to start from\n\n1 error\n",
                p->file);
        return NULL;
    }
    uint64_t deepest = tear_reach(r, &parts, p->main);
    int full = deepest > STACK_GIVEN, stops = r->stops != 0;
    if (deepest && catches_stop(c, r))
    {
        c->receives = 1;
        return NULL;
    }
    if (full || stops) // who hears that it stopped has the places in a table
    {
        program_lines(&c->p);
    }
    uint64_t in = p->nitem + (full && stops                      ? DOOR_IN_BOTH
                              : full                             ? DOOR_IN_FULL
                              : stops                            ? DOOR_IN_STOPS
                              : r->of[p->nitem + DOOR_TEXT] != 0 ? DOOR_IN
                                                                 : DOOR_QUIET);
    TearImage *m = NULL;
    if (deepest && tear_reach(r, &parts, in))
    {
        m = tear_image(c->tear, &parts, r, in);
        if (!m)
        {
            fprintf(stderr, "%s: unsupported: a program of more than 2 GB\n", p->file);
        }
        return m;
    }
    fprintf(stderr, "fatal: %s: function %llu was not made\n", p->file,
            (unsigned long long)r->missing);
    return NULL;
}

static void tapes(const Compile *c)
{
    for (uint32_t i = 0; i < c->p.nitem; i++)
    {
        const Body *b = body_of(c, i);
        if (b->tape)
        {
            printf("== %.*s (%u)\n", (int)c->p.item[i].len, c->p.text + c->p.item[i].name, i);
            tear_tape_show(b->tape, stdout);
        }
    }
}

static void stats(const Compile *c, const TearImage *m, const TearReach *r)
{
    GateStats all = {0};
    for (uint32_t i = 0; i < c->p.nitem; i++)
    {
        const uint64_t *one = (const uint64_t *)body_of(c, i)->stats;
        for (uint32_t k = 0; one && k < sizeof all / sizeof(uint64_t); k++)
        {
            ((uint64_t *)&all)[k] += one[k];
        }
    }
    TearStrandsStats s = tear_strands_stats(c->run);
    const double *t = c->at;
    fprintf(stderr, "read %.2f  items %.2f  strands %.2f  finish %.2f  = %.2f ms, %u workers\n",
            t[1] - t[0], t[2] - t[1], t[3] - t[2], t[4] - t[3], t[4] - t[0], tear_workers(c->tear));
    fprintf(stderr, "%u items, %llu made by types; steps %llu, asked %llu, made twice %llu\n",
            c->p.nitem, (unsigned long long)s.children, (unsigned long long)s.steps,
            (unsigned long long)s.asked, (unsigned long long)s.twice);
    fprintf(stderr,
            "lines %llu, copied %llu, opened %llu, lifted %llu, lanes %llu, not written %llu, "
            "written %llu\n",
            (unsigned long long)all.lines, (unsigned long long)all.copied,
            (unsigned long long)all.opened, (unsigned long long)all.lifted,
            (unsigned long long)all.laned, (unsigned long long)all.fused,
            (unsigned long long)all.stored);
    if (m)
    {
        fprintf(stderr, "%zu bytes: %llu of code, %u functions, %llu places to stop\n", m->size,
                (unsigned long long)m->code, r->n, (unsigned long long)r->stops);
    }
}

static int same_file(const char *a, const char *b)
{
    struct stat x, y;
    return !stat(a, &x) && !stat(b, &y) && x.st_ino == y.st_ino && x.st_dev == y.st_dev;
}

static int compile(const Ask *q)
{
    Compile c = {
        .p =
            {
                .file = q->file,
                .without = q->without,
                .back = q->back,
                .tells = q->what == DO_TAPE || q->stats,
                .checks = q->what == DO_CHECK,
            },
    };
    int status = 0;
    c.at[0] = now();
    c.p.text = text_of(q->file, &c.p.len);
    if (beside(q->file, "mod.modal") || beside(q->file, "build.modal"))
    {
        fprintf(stderr, "%s: unsupported: the other files of its folder\n", q->file);
        free((char *)c.p.text);
        return 2;
    }
    c.at[1] = now();
    c.tear = tear_open(q->jobs);
    program_skim(&c.p);
    c.at[2] = now();
    if (!c.p.fault.text)
    {
        TearPlan plan = {.steps = STEPS, .step = step, .ctx = &c.p, .same = NULL};
        c.run = tear_strands(c.tear, c.p.nitem + DOORS, &plan);
    }
    c.at[3] = now();
    status = is_wrong(&c);
    TearReach r = {0};
    TearImage *m = NULL;
    if (!status && (q->what == DO_RUN || q->what == DO_FILE))
    {
        data(&c);
        m = image(&c, &r);
        status = m ? 0 : c.receives ? 2 : 1;
        if (m && q->what == DO_FILE)
        {
            if (same_file(q->file, q->out))
            {
                fprintf(stderr, "fatal: %s: it is the program itself\n", q->out);
                status = 1;
            }
            else if ((errno = tear_image_write(m, q->out)))
            {
                fprintf(stderr, "fatal: %s: %s\n", q->out, strerror(errno));
                status = 1;
            }
        }
    }
    else if (!status && q->what == DO_TAPE)
    {
        tapes(&c);
    }
    c.at[4] = now();
    if (q->stats && c.run && status != 1)
    {
        stats(&c, m, &r);
    }
    if (m && q->what == DO_RUN && !status)
    {
        char *argv[] = {(char *)q->file, NULL};
        fprintf(stderr, "fatal: %s: %s\n", q->file, strerror(tear_image_run(m, argv, environ)));
        status = 1;
    }
    tear_image_free(m);
    tear_reach_free(&r);
    if (c.run)
    {
        tear_strands_free(c.run);
    }
    free(c.data);
    free(c.first);
    program_free(&c.p);
    free((char *)c.p.text);
    tear_close(c.tear);
    return status;
}

// ---- the command line ---------------------------------------------------------------------------

static _Noreturn void usage(void)
{
    fputs("modal4 [--check | --run | --out FILE | --tape] [--jobs N] [--stats] FILE.modal\n"
          "  --check     only says what is wrong\n"
          "  --run       makes the program and becomes it (nothing is written to the disk)\n"
          "  --out FILE  makes the program\n"
          "  --tape      shows the tape of each function\n"
          "  --jobs N    N workers (as many as the processor has)\n"
          "  --stats     how long each part took, and what was done\n"
          "  --plain [N] the simple route: without these optimizations (gate.h; all of them)\n",
          stderr);
    exit(1);
}

int main(int argc, char **argv)
{
    Ask q = {0};
    tear_keeper(argv);
    for (int i = 1; i < argc; i++)
    {
        const char *x = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(x, "--check") || !strcmp(x, "--run") || !strcmp(x, "--tape"))
        {
            q.what = x[2] == 'c' ? DO_CHECK : x[2] == 'r' ? DO_RUN : DO_TAPE;
            q.asked = 1;
        }
        else if (!strcmp(x, "--out") && next)
        {
            q.what = DO_FILE;
            q.out = argv[++i];
            q.asked = 1;
        }
        else if (!strcmp(x, "--jobs") && next)
        {
            q.jobs = (uint32_t)strtoul(argv[++i], NULL, 10);
        }
        else if (!strcmp(x, "--stats"))
        {
            q.stats = 1;
        }
        else if (!strcmp(x, "--plain"))
        {
            q.without = GATE_PLAIN;
            q.back = BACK_PLAIN;
            if (next && *next >= '0' && *next <= '9')
            {
                q.without = (uint32_t)strtoul(argv[++i], NULL, 10);
                q.back = q.without & 128 ? BACK_PLAIN : 0; // (128: the backward's)
            }
        }
        else if (*x != '-' && !q.file)
        {
            q.file = x;
        }
        else
        {
            usage();
        }
    }
    if (!q.file || !q.asked)
    {
        usage();
    }
    scan_words();
    return compile(&q);
}
