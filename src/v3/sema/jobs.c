// jobs.c (v3): the bodies of the program checked as jobs of the engine (src/tear).
//
// A body reads the declarations, which are done, and writes what is known of its own nodes. Each
// worker checks with a fork of the check: its own locals, types, facts of the call graph. What a body
// adds for everybody (types it is the first to name, the calls it makes, what it writes and views)
// is a log, by numbers of its own; the union joins the logs in the order of the bodies, which gives
// each thing the number one worker checking them one by one gives it.
//
// A body that needs what only one at a time may do (say an error, make a function for a type, load a
// file of std, know what another body is found to return) is given up (ck_alone): the union checks it
// alone, when all that finished are joined and after the ones it calls. Whether it is given up depends
// on what was known before the round and on nothing else, so it is the same bodies with any number of
// workers.
#include "v3/sema/flow.h"

#include "v3/base/ptime.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    const Node *node;
    uint32_t spec, at;
} Beside; // a node that is not of the parse region (made by a worker), or read in a specialization, and what is known of it

typedef struct
{
    void *at;
    uint64_t was;
    size_t size;
} Written; // in the tree of the body, which is the job's: as it was

struct BodyWork
{
    jmp_buf give_up;
    const Ck *program;
    Ck fresh;             // the fork before a body
    VEC(uint32_t) placed; // the nodes of the body, by place, that something is known of
    VEC(Beside) beside;
    VEC(Written) written;
    Sym *result; // `(k: u64): k * limit`: its result's type is known once it is checked
    TypeId result_type;
};

typedef struct
{
    TypesLog types;
    const FxLog *fx;
    const PwLog *pw;
    const VwLog *vw;
    const Beside *beside;
    const DomainUse *uses;
    Sym *const *done;
    Sym *result;
    TypeId result_type;
    Spec *const *specs; // the specializations it is the first to ask for, that it knows of
    const OwnGeneric *generics;
    const OwnFact *facts;
    uint32_t nbeside, nuses, ndone, nspecs, ngenerics, nfacts;
    uint32_t out;
    uint32_t info_at, info_end; // what it knows of its nodes: c->infos[info_at .. info_end)
    uint32_t *at;        // how many it has for each of `lists`; joined: where in the list they go
    const uint32_t *num; // joined: its functions' numbers in the program
    uint16_t lists;      // the lists of the program (1 << AtList) it has something for: one or two, most
    uint8_t relays;
} BodyLog;

typedef struct
{
    Mod *m;
    Node *decl;
    BodyLog *log;       // NULL: given up
    const TypeId *map;  // its types' numbers in the program (NULL: the ones it gave them)
    uint32_t spec;      // it is the body of this specialization (0: of its declaration)
    Sym *in;            // the struct it is a member of, when it is a body by itself (NULL: a declaration of the file)
    uint32_t turn;      // among the functions whose result nobody wrote (0: it is not one)
    uint8_t implicit_self;
    Checked *checked;   // what it read and gave (NULL: nobody asks)
} Body;

typedef struct Bodies
{
    Ck *c;
    Body *body;
    NodeInfo *infos;
    uint32_t first, types0, syms0;
    uint32_t at[AT_LISTS]; // how many the bodies joined since `first` have for each list; then where those begin
    Sym **fns; // of the program: what is found of each before the bodies ask
    Ck *own[TEAR_MAX_WORKERS];
    uint8_t sliced[TEAR_MAX_WORKERS]; // it has its part of the table of the infos
    uint32_t all, alone;
} Bodies;

static int why;

void ck_alone_at(Ck *c, const char *file, int line)
{
    if (c->job)
    {
        if (why)
        {
            fprintf(stderr, "alone %s:%d\n", file, line);
        }
        longjmp(c->job->give_up, 1);
    }
}

static int frozen; // (a check, TEAR_FREEZE: 1 while what the jobs share cannot be written)

void job_writes(Ck *c, void *at, size_t size)
{
    if (c->spec_id)
    {
        ck_alone(c);
    }
    if (c->job)
    {
        Written w = {at, 0, size};
        memcpy(&w.was, at, size);
        VEC_PUSH(CHECK, &c->job->written, w);
        if (frozen)
        {
            region_open(at);
        }
    }
}

void job_result(Ck *c, Sym *fn, TypeId t)
{
    c->job->result = fn;
    c->job->result_type = t;
}

void job_placed(Ck *c, uint32_t place)
{
    VEC_PUSH(CHECK, &c->job->placed, place);
}

void job_beside(Ck *c, const Node *n, uint32_t spec, uint32_t at)
{
    VEC_PUSH(CHECK, &c->job->beside, ((Beside){n, spec, at}));
}

static uint8_t *fact_place(Sym *st, Fact fact)
{
    return fact == FACT_OWNS ? &st->owns : &st->carries;
}

uint8_t fact_known(const Ck *c, const Sym *st, Fact fact)
{
    uint8_t v = *fact_place((Sym *)st, fact);
    for (uint32_t i = 0; !v && i < c->own_facts.len; i++)
    {
        const OwnFact *f = &c->own_facts.data[i];
        v = f->st == st && f->fact == fact ? f->value : 0;
    }
    return v;
}

void fact_keep(Ck *c, Sym *st, Fact fact, uint8_t value)
{
    if (!c->job)
    {
        *fact_place(st, fact) = value;
        return;
    }
    for (uint32_t i = 0; i < c->own_facts.len; i++)
    {
        OwnFact *f = &c->own_facts.data[i];
        if (f->st == st && f->fact == fact)
        {
            f->value = value;
            return;
        }
    }
    VEC_PUSH(CHECK, &c->own_facts, ((OwnFact){st, (uint8_t)fact, value}));
}

const Ck *job_program(const Ck *c)
{
    return c->job->program;
}

static Ck *worker_ck(Bodies *j, uint32_t worker)
{
    if (j->own[worker])
    {
        return j->own[worker];
    }
    if (worker && !j->sliced[worker]) // (the caller is worker 0: its regions are the program's)
    {
        j->sliced[worker] = 1;
        region_slice(&regions[REGION_INFO], (char *)j->infos, worker);
    }
    Ck *c = j->own[worker] = REGION_NEW(CHECK, Ck, 1);
    *c = *j->c;
    types_fork(&c->ts);
    c->lay.ts = &c->ts;
    c->lay.ctx = c;
    c->ms = REGION_NEW(CHECK, ModuleSet, 1);
    *c->ms = *j->c->ms;
    c->ms->frozen = 2;
    memset(&c->ms->uses, 0, sizeof c->ms->uses);
    memset(&c->locals, 0, sizeof c->locals);
    memset(&c->tails, 0, sizeof c->tails);
    memset(&c->captures, 0, sizeof c->captures);
    memset(&c->capture_of, 0, sizeof c->capture_of);
    memset(&c->pending, 0, sizeof c->pending);
    memset(&c->done, 0, sizeof c->done);
    memset(c->covers, 0, sizeof c->covers);
    c->spec_at = NULL;
    c->spec_cap = c->spec_used = 0;
    c->fx = NULL, c->pw = NULL, c->vw = NULL;
    c->out = 0;
    c->relays_pending = 0;
    memset(&c->own_specs, 0, sizeof c->own_specs);
    memset(&c->own_generics, 0, sizeof c->own_generics);
    memset(&c->own_facts, 0, sizeof c->own_facts);
    c->job = REGION_ZNEW(CHECK, struct BodyWork, 1);
    c->job->program = j->c;
    fx_drop(c), pw_drop(c), vw_drop(c);
    c->job->fresh = *c;
    return c;
}

// The fork is as it was before the body, but for the memory its lists and tables have grown to.
static void body_drop(Ck *c)
{
    struct BodyWork *w = c->job;
    fx_drop(c), pw_drop(c), vw_drop(c);
    types_drop(&c->ts);
    Ck *f = &w->fresh;
    f->ts = c->ts;
    f->locals = c->locals, f->locals.len = 0;
    f->tails = c->tails, f->tails.len = 0;
    f->done = c->done, f->done.len = 0;
    f->own_specs = c->own_specs, f->own_specs.len = 0;
    f->own_generics = c->own_generics, f->own_generics.len = 0;
    f->own_facts = c->own_facts, f->own_facts.len = 0;
    memcpy(f->covers, c->covers, sizeof f->covers);
    f->spec_at = c->spec_at, f->spec_cap = c->spec_cap, f->spec_used = c->spec_used;
    *c = *f;
    c->ms->uses.len = 0;
    w->placed.len = w->beside.len = w->written.len = 0;
    w->result = NULL;
}

// Every parameter is a pattern or of a type the language has (`a: u64`): most functions, and nothing
// of such a signature is left for a call to say.
static int plain_signature(const Ck *c, const Sym *fn)
{
    const Mod *home = mod_at(c->ms, fn->unit);
    for (const Node *p = fn->decl ? fn_node(fn)->kid[0] : NULL; p; p = p->next)
    {
        const Node *t = p->Param.type;
        if (!(p->flags & AST_F_PATTERN) && !(t && t->kind == AST_TypeName && !t->aux && prim_type(home, t->tok)))
        {
            return 0;
        }
    }
    return fn->decl != NULL;
}

// Is the function made once per type at its calls? A question of its signature alone, asked at every
// call: each job writes the answer in its own function.
static void ahead_job(void *ctx, uint32_t i, uint32_t worker)
{
    Bodies *j = ctx;
    if (plain_signature(j->c, j->fns[i]))
    {
        j->fns[i]->gen = 1;
        j->fns[i]->generic = 1;
        return;
    }
    Ck *c = worker_ck(j, worker);
    if (setjmp(c->job->give_up))
    {
        j->fns[i]->gen = 0; // (it is, or its types are not made yet: found alone)
        body_drop(c);
        return;
    }
    generic_ahead(c, j->fns[i]);
    body_drop(c);
}

// What is found the first time it is asked and kept in the symbol: a body's job only reads it.
static void facts_ahead(Bodies *j, Mod *const *mods, uint32_t nmods)
{
    Ck *c = j->c;
    VEC(Sym *) fns = {0};
    for (uint32_t k = 0; k < nmods; k++)
    {
        for (uint32_t i = 0; i < mods[k]->r.syms.len; i++)
        {
            Sym *s = mods[k]->r.syms.data[i];
            if (s->kind == SYM_METHOD)
            {
                VEC_PUSH(CHECK, &fns, s);
            }
            else if (s->kind == SYM_STRUCT && s->decl)
            {
                TypeId t = type_sym(&c->ts, T_STRUCT, s);
                vw_carries_type(c, t);
                type_owns(c, t);
            }
        }
    }
    j->fns = fns.data;
    tear_run(c->tear, fns.len, 64, ahead_job, j);
    for (uint32_t i = 0; i < fns.len; i++)
    {
        if (!fns.data[i]->gen)
        {
            generic_ahead(c, fns.data[i]);
        }
    }
}

static uint32_t info_next(const Bodies *j)
{
    const Region *r = &regions[REGION_INFO];
    return (uint32_t)((NodeInfo *)(r->base + r->used) - j->infos);
}

static void body_check(Ck *c, Body *b)
{
    if (c->note_checks)
    {
        b->checked = checked_start(c, b->m, b->spec ? spec_sym(c, b->spec - 1)->decl : b->decl, b->spec);
    }
    if (b->spec)
    {
        spec_check(c, b->spec);
    }
    else
    {
        check_body(c, b->decl, b->in);
    }
    checked_end();
}

static VEC(Checked *) checks; // in the order of the union

static void checks_keep(const Ck *c, const Body *b)
{
    if (c->note_checks)
    {
        VEC_PUSH(CHECK, &checks, b->checked);
    }
}

void checks_say(Ck *c)
{
    if (c->note_checks)
    {
        checked_write(c, checks.data, checks.len, getenv("MODAL3_CHECKS"));
    }
}

static void body_job(void *ctx, uint32_t i, uint32_t worker)
{
    Bodies *j = ctx;
    Body *b = &j->body[j->first + i];
    Ck *c = worker_ck(j, worker);
    struct BodyWork *w = c->job;
    c->m = b->m;
    c->implicit_self = b->implicit_self;
    uint32_t info_at = info_next(j);
    RegionMark infos = region_mark(&regions[REGION_INFO]);
    if (setjmp(w->give_up))
    {
        checked_end(); // (a job checks nothing in the middle of another body)
        for (uint32_t k = 0; k < w->placed.len; k++)
        {
            c->node_at[w->placed.data[k]] = 0; // nothing is known of its nodes
        }
        while (w->written.len)
        {
            const Written *x = &w->written.data[--w->written.len];
            memcpy(x->at, &x->was, x->size);
        }
        // (the infos beside the tree stay where they are: their nodes are asked about no more)
        if (!w->beside.len)
        {
            region_release(&regions[REGION_INFO], infos);
        }
        body_drop(c);
        return;
    }
    body_check(c, b);
    BodyLog *l = REGION_ZNEW(CHECK, BodyLog, 1);
    types_take(&c->ts, &l->types);
    uint32_t many[AT_LISTS] = {0}, some = 0;
    l->fx = fx_take(c, many);
    l->pw = pw_take(c, many);
    l->vw = vw_take(c, many);
    for (uint32_t k = 0; k < AT_LISTS; k++)
    {
        if (many[k])
        {
            l->lists |= (uint16_t)(1 << k);
            many[some++] = many[k];
        }
    }
    l->at = some ? memcpy(REGION_NEW(CHECK, uint32_t, some), many, some * sizeof(uint32_t)) : NULL;
    l->beside = VEC_COPY(CHECK, &w->beside), l->nbeside = w->beside.len;
    l->uses = VEC_COPY(CHECK, &c->ms->uses), l->nuses = c->ms->uses.len;
    l->done = VEC_COPY(CHECK, &c->done), l->ndone = c->done.len;
    l->specs = VEC_COPY(CHECK, &c->own_specs), l->nspecs = c->own_specs.len;
    l->generics = VEC_COPY(CHECK, &c->own_generics), l->ngenerics = c->own_generics.len;
    l->facts = VEC_COPY(CHECK, &c->own_facts), l->nfacts = c->own_facts.len;
    l->result = w->result, l->result_type = w->result_type;
    l->out = c->out;
    l->relays = (uint8_t)c->relays_pending;
    l->info_at = info_at, l->info_end = info_next(j);
    b->log = l;
    body_drop(c);
}

// What a body left is put in its places in the program's lists; and what it knows of its nodes speaks
// from here on of the types by the program's numbers, and of the specializations it asked for by the
// program's own.
static void put_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    const Bodies *j = ctx;
    const Body *b = &j->body[j->first + i];
    const BodyLog *l = b->log;
    uint32_t at[AT_LISTS], nth = 0;
    for (uint32_t some = l->lists; some; some &= some - 1)
    {
        uint32_t k = (uint32_t)__builtin_ctz(some);
        at[k] = j->at[k] + l->at[nth++];
    }
    if (l->lists)
    {
        fx_put(j->c, l->fx, l->num, at);
        pw_put(j->c, l->pw, l->num, at);
        vw_put(j->c, l->vw, l->num, at);
    }
    for (uint32_t k = l->info_at; b->map && k < l->info_end; k++)
    {
        TypeId t = j->infos[k].type;
        j->infos[k].type = t >= j->types0 ? b->map[t - j->types0] : t;
    }
    for (uint32_t k = l->info_at; l->nspecs && k < l->info_end; k++)
    {
        j->infos[k].ref = spec_now(j->c, j->infos[k].ref);
    }
}

// What only the order of the bodies says: the numbers of the types, the specializations and the
// functions a body is the first to name, and where in each list what it left goes. One time over them
// all: they do not fit in the cache, so a second one costs more than what jobs would take from this.
static void body_join(Bodies *j, Body *b)
{
    Ck *c = j->c;
    BodyLog *l = b->log;
    TypesJoin types;
    types_join_start(&types, &l->types, j->types0, j->syms0);
    specs_join(c, l->specs, l->nspecs, l->generics, l->ngenerics, &types);
    b->map = types.same ? NULL : types.map;
    l->num = fx_number(c, l->fx);
    uint32_t nth = 0;
    for (uint32_t some = l->lists; some; some &= some - 1, nth++)
    {
        uint32_t *all = &j->at[__builtin_ctz(some)], n = l->at[nth];
        l->at[nth] = *all;
        *all += n;
    }
    for (uint32_t i = 0; i < l->nfacts; i++)
    {
        uint8_t *at = fact_place(l->facts[i].st, l->facts[i].fact);
        *at = *at ? *at : l->facts[i].value;
    }
    for (uint32_t i = 0; i < l->nbeside; i++)
    {
        ck_info_beside(c, l->beside[i].node, l->beside[i].spec, l->beside[i].at);
    }
    for (uint32_t i = 0; i < l->nuses; i++)
    {
        module_use(c->ms, spec_now(c, l->uses[i].member), l->uses[i].domain);
    }
    for (uint32_t i = 0; i < l->ndone; i++)
    {
        VEC_PUSH(CHECK, &c->done, l->done[i]);
    }
    if (l->result)
    {
        TypeId t = l->result_type;
        l->result->vtype = b->map && t >= j->types0 ? b->map[t - j->types0] : t;
        l->result->vstate = 2;
    }
    c->out |= l->out;
    c->relays_pending |= l->relays;
}

// With TEAR_FREEZE in the environment a write to what the jobs share is a fault at its line.
static void freeze(int on)
{
    static int asked = -1;
    asked = asked < 0 ? getenv("TEAR_FREEZE") != NULL : asked;
    if (asked)
    {
        frozen = on != 0;
        node_chunk_at = node_chunk_end = NULL; // (a node made from here on is not among the frozen)
        region_freeze(&regions[REGION_SOURCE], on);
        region_freeze(&regions[REGION_PARSE], on);
        region_freeze(&regions[REGION_CHECK], on);
    }
}

static Bodies *bodies_of(Ck *c)
{
    if (!c->bodies)
    {
        // (the table of the round, where each job writes its own line, is not in the memory they share)
        c->bodies = REGION_ZNEW(&regions[REGION_EMIT], Bodies, 1);
        c->bodies->c = c;
    }
    return c->bodies;
}

// One round: every body of the list, as jobs.
static void bodies_round(Bodies *j, Body *body, uint32_t n)
{
    Ck *c = j->c;
    why = getenv("MODAL3_JOBS_WHY") != NULL;
    j->body = body;
    j->first = 0;
    j->infos = c->infos;
    memset(j->own, 0, sizeof j->own); // (a fork is of the program as it is now)
    j->types0 = c->ts.types.len;
    j->syms0 = c->ts.syms.len;
    freeze(2);
    tear_run(c->tear, n, 16, body_job, j);
    freeze(0);
    ptime_mark("bodies: round");
    j->all += n;
}

// The union, in the list's order; the ones given up are checked in their turn. The ones between two of
// these are joined in two steps: what hangs on their order here, and the rest as jobs.
static void bodies_union(Bodies *j, Body *body, uint32_t n)
{
    Ck *c = j->c;
    memset(j->at, 0, sizeof j->at);
    for (uint32_t i = 0; i <= n; i++)
    {
        if (i < n && body[i].log)
        {
            body_join(j, &body[i]);
            checks_keep(c, &body[i]);
            continue;
        }
        if (i > j->first)
        {
            fx_room(c, j->at), pw_room(c, j->at), vw_room(c, j->at);
            tear_run(c->tear, i - j->first, 256, put_job, j);
            memset(j->at, 0, sizeof j->at);
        }
        j->first = i + 1;
        if (i < n)
        {
            begin_unit(c, body[i].m);
            body_check(c, &body[i]);
            checks_keep(c, &body[i]);
            j->alone++;
        }
    }
}

// The one of a declaration in a list that is in the order of its file.
static uint32_t decl_place(const Mod *m, const Node *decl)
{
    return diag_place(m->file, ck_tok(m, decl->tok)->start);
}

static const Body *body_of(const Body *list, uint32_t n, const Node *decl)
{
    uint32_t place = n ? decl_place(list->m, decl) : 0;
    uint32_t from = 0;
    for (uint32_t to = n; from < to;)
    {
        uint32_t mid = from + (to - from) / 2;
        if (decl_place(list[mid].m, list[mid].decl) < place)
        {
            from = mid + 1;
        }
        else
        {
            to = mid;
        }
    }
    return from < n && list[from].decl == decl ? &list[from] : NULL;
}

// The bodies of each file (they are together, in the order it is written) after the ones they call.
static void callees_first(Ck *c, Body *list, uint32_t n)
{
    for (uint32_t from = 0, to; from < n; from = to)
    {
        for (to = from + 1; to < n && list[to].m == list[from].m; to++)
        {
        }
        if (to - from == 1)
        {
            continue;
        }
        RegionMark mark = region_mark(&regions[REGION_LOWER]);
        const Body *was = memcpy(REGION_NEW(&regions[REGION_LOWER], Body, to - from), &list[from],
                                 (to - from) * sizeof(Body));
        begin_unit(c, was->m);
        Node **decls;
        uint32_t nd = body_order(c, &decls), at = from;
        for (uint32_t i = 0; i < nd; i++)
        {
            const Body *b = body_of(was, to - from, decls[i]);
            if (b)
            {
                list[at++] = *b;
            }
        }
        region_release(&regions[REGION_LOWER], mark);
    }
}

static int by_turn(const void *a, const void *b)
{
    uint32_t x = ((const Body *)a)->turn, y = ((const Body *)b)->turn;
    return (x > y) - (x < y);
}

// A body asks what a function gives, when nobody wrote it, after that one is checked: so they come before
// all the others, each after those it names. (The order of the calls does not do: it goes through the
// functions whose type is written, which wait for nobody, and through files that import each other.)
// Returns how many they are.
static uint32_t inferred_first(Body *body, uint32_t n)
{
    uint32_t first = 0, rest = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        rest += body[i].turn != 0;
    }
    if (!rest)
    {
        return 0;
    }
    RegionMark mark = region_mark(&regions[REGION_LOWER]);
    const Body *was = memcpy(REGION_NEW(&regions[REGION_LOWER], Body, n), body, n * sizeof(Body));
    uint32_t all = rest;
    for (uint32_t i = 0; i < n; i++)
    {
        body[was[i].turn ? first++ : rest++] = was[i];
    }
    qsort(body, all, sizeof(Body), by_turn);
    region_release(&regions[REGION_LOWER], mark);
    return all;
}

// The methods of a struct whose result nobody wrote are bodies by themselves: one may be asked of before
// another member of the same struct can be checked.
typedef VEC(Body) BodyList;
static void list_members(const Ck *c, BodyList *list, Body b, const Node *st)
{
    for (Node *m = st->StructDecl.members; m; m = m->next)
    {
        b.decl = m;
        b.in = inferred_fn(c, m, &b.turn);
        if (b.in)
        {
            b.in = b.in->owner;
            VEC_PUSH(&regions[REGION_EMIT], list, b);
        }
        else if (m->kind == AST_StructDecl)
        {
            list_members(c, list, b, m);
        }
    }
}

// Those that are finished come first: nobody asks anything of them but what they left. Only the
// ones given up ask what others were found to do, and follow the order of the calls.
static void finished_first(Ck *c, Body *body, uint32_t n)
{
    uint32_t done = 0, left = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        left += !body[i].log;
    }
    if (!left)
    {
        return;
    }
    RegionMark mark = region_mark(&regions[REGION_LOWER]);
    Body *alone = REGION_NEW(&regions[REGION_LOWER], Body, left);
    left = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        if (!body[i].log)
        {
            alone[left++] = body[i];
        }
        else if (done++ != i)
        {
            body[done - 1] = body[i];
        }
    }
    memcpy(&body[done], alone, left * sizeof(Body));
    region_release(&regions[REGION_LOWER], mark);
    uint32_t first = inferred_first(&body[done], left);
    callees_first(c, &body[done + first], left - first);
}

static void stats_say(const Bodies *j, const char *what)
{
    if (getenv("MODAL3_JOBS_STATS"))
    {
        fprintf(stderr, "%s: %u bodies so far, checked alone %u\n", what, j->all, j->alone);
    }
}

void bodies_check(Ck *c, Mod *const *mods, uint32_t nmods, int listed)
{
    Region *table = &regions[REGION_EMIT];
    Bodies *j = bodies_of(c);
    BodyList list = {0};
    for (uint32_t k = 0; k < nmods; k++)
    {
        begin_unit(c, mods[k]);
        for (Node *d = mods[k]->unit.root->Module.decls; d; d = d->next)
        {
            if (has_body(d))
            {
                Body b = {.m = mods[k], .decl = d, .implicit_self = (uint8_t)c->implicit_self};
                inferred_fn(c, d, &b.turn);
                VEC_PUSH(table, &list, b);
                if (c->inferred && d->kind == AST_StructDecl)
                {
                    b.turn = 0;
                    list_members(c, &list, b, d);
                }
            }
        }
    }
    if (listed)
    {
        uint32_t first = inferred_first(list.data, list.len);
        callees_first(c, list.data + first, list.len - first);
    }
    ptime_mark("bodies: list");
    ck_info_start(c);
    j->infos = c->infos;
    facts_ahead(j, mods, nmods);
    ptime_mark("bodies: ahead");
    c->note_checks = getenv("MODAL3_CHECKS") != NULL;
    bodies_round(j, list.data, list.len);
    if (!listed)
    {
        finished_first(c, list.data, list.len);
    }
    bodies_union(j, list.data, list.len);
    stats_say(j, "bodies");
}

#define FEW_SPECS 8 // (a round is not worth its start: the same bodies alone, with any number of workers)

void specs_check(Ck *c, uint32_t from, uint32_t to)
{
    Bodies *j = bodies_of(c);
    int few = to - from < FEW_SPECS && !getenv("TEAR_JITTER");
    Body *list = few ? NULL : REGION_ZNEW(&regions[REGION_EMIT], Body, to - from);
    for (uint32_t i = from; i < to; i++)
    {
        begin_unit(c, spec_home(c, i + 1));
        if (few)
        {
            Body b = {.m = c->m, .spec = i + 1};
            body_check(c, &b);
            checks_keep(c, &b);
            continue;
        }
        list[i - from] = (Body){.m = c->m, .spec = i + 1, .implicit_self = (uint8_t)c->implicit_self};
    }
    if (!few)
    {
        ck_info_start(c);
        bodies_round(j, list, to - from);
        bodies_union(j, list, to - from);
        stats_say(j, "specializations");
    }
}
