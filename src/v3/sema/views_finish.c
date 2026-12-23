// views_finish.c (v3): R69 and R71 once every body is checked. The masks (which parameters a
// function's result may view, and which it keeps in what others refer to) are closed over the facts
// the bodies noted, by a worklist (a recursion's result may view what it gives itself); then each
// view kept past its memory through calls that all view what they are given is an error: once per
// place and array, among those that hold, so one that does not hold hides none that does.
#include "v3/sema/flow.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the masks ---------------------------------------------------------------------------------

// Does fn keep what its parameter `from` is given in what its `to` refers to? An unknown function
// may keep anything anywhere.
static int stores_has(const Vw *w, uint32_t fn, uint32_t from, uint32_t to, uint32_t own)
{
    if (w->mask[fn] == ~0u)
    {
        return 1;
    }
    for (uint32_t k = w->st_head[fn]; k; k = w->st.data[k - 1].next)
    {
        const VwStore *s = &w->st.data[k - 1];
        if ((s->from & from) && (s->to & to) && s->own == own)
        {
            return 1;
        }
    }
    return 0;
}

// Does every call of the chain view what it is given (a store: keep it where it says)? *unknown
// is set when one of them is a function this stage knows nothing of.
static int holds(const Vw *w, uint32_t chain, int *unknown)
{
    int yes = 1;
    for (; chain; chain = w->links.data[chain - 1].before)
    {
        const VwCond *k = &w->links.data[chain - 1].k;
        *unknown |= w->unknown[k->fn];
        if (k->to ? !stores_has(w, k->fn, k->param, k->to, k->own)
                  : !((k->own ? w->own : w->mask)[k->fn] & k->param))
        {
            yes = 0;
        }
    }
    return yes;
}

// A fact adds its bits to its function's mask when its calls all view what they are given: the
// function is queued, to look again at the facts that have a call of it.
static void apply(Vw *w, const VwFact *f, uint32_t *queue, uint32_t *tail)
{
    int unknown = 0;
    if (f->to)
    {
        if (w->mask[f->fn] != ~0u && !stores_has(w, f->fn, f->bit, f->to, f->own) &&
            holds(w, f->calls, &unknown))
        {
            VEC_PUSH(CHECK, &w->st, ((VwStore){f->bit, f->to, f->own, w->st_head[f->fn]}));
            w->st_head[f->fn] = w->st.len;
            w->unknown[f->fn] |= (uint8_t)unknown;
            queue[(*tail)++] = f->fn;
        }
        return;
    }
    uint32_t *mask = f->own ? w->own : w->mask;
    if ((mask[f->fn] & f->bit) != f->bit && holds(w, f->calls, &unknown))
    {
        mask[f->fn] |= f->bit;
        w->unknown[f->fn] |= (uint8_t)unknown;
        queue[(*tail)++] = f->fn;
    }
}

static void close_masks(Ck *c)
{
    Vw *w = vw_of(c);
    uint32_t n = w->nfn = fx_count(c);
    w->mask = REGION_ZNEW(CHECK, uint32_t, n + 1);
    w->own = REGION_ZNEW(CHECK, uint32_t, n + 1);
    w->st_head = REGION_ZNEW(CHECK, uint32_t, n + 1);
    w->unknown = REGION_ZNEW(CHECK, uint8_t, n + 1);
    w->st.len = 0;
    for (uint32_t f = 0; f < n; f++)
    {
        if (!fx_checked(c, f)) // not checked here: it may give back, or keep, anything it is given
        {
            w->mask[f] = w->own[f] = ~0u;
            w->unknown[f] = 1;
        }
    }
    // the facts by the functions their calls are of (counted, then placed)
    uint32_t *first = REGION_ZNEW(CHECK, uint32_t, n + 2), nrefs = 0;
    for (uint32_t k = 0; k < w->facts.len; k++)
    {
        for (uint32_t l = w->facts.data[k].calls; l; l = w->links.data[l - 1].before)
        {
            first[w->links.data[l - 1].k.fn + 1]++;
            nrefs++;
        }
    }
    uint32_t *refs = REGION_NEW(CHECK, uint32_t, nrefs + 1),
             *fill = REGION_NEW(CHECK, uint32_t, n + 2);
    uint32_t *queue = REGION_NEW(CHECK, uint32_t, w->facts.len + 1); // (a fact adds its bits once)
    for (uint32_t f = 0; f < n; f++)
    {
        first[f + 1] += first[f];
    }
    memcpy(fill, first, (n + 1) * sizeof(uint32_t));
    for (uint32_t k = 0; k < w->facts.len; k++)
    {
        for (uint32_t l = w->facts.data[k].calls; l; l = w->links.data[l - 1].before)
        {
            refs[fill[w->links.data[l - 1].k.fn]++] = k;
        }
    }
    uint32_t head = 0, tail = 0;
    for (uint32_t k = 0; k < w->facts.len; k++)
    {
        apply(w, &w->facts.data[k], queue, &tail);
    }
    while (head < tail)
    {
        uint32_t g = queue[head++];
        for (uint32_t r = first[g]; r < first[g + 1]; r++)
        {
            apply(w, &w->facts.data[refs[r]], queue, &tail);
        }
    }
}

// ---- the messages
// --------------------------------------------------------------------------------

// A function as a message names it: 'name', or "the function literal" for one that has no name.
static const char *fn_text(Sym *fn)
{
    if (fn->len)
    {
        char *s = REGION_NEW(CHECK, char, (size_t)fn->len + 3);
        snprintf(s, fn->len + 3, "'%.*s'", (int)fn->len, fn->name);
        return s;
    }
    return "the function literal";
}

static const char *fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
static const char *fmt(const char *f, ...)
{
    char *s = REGION_NEW(CHECK, char, 640);
    va_list ap;
    va_start(ap, f);
    vsnprintf(s, 640, f, ap);
    va_end(ap);
    return s;
}

static const char *kind_text(int kind)
{
    return kind == DIES_LOCAL ? "an array local to this function"
           : kind == DIES_COPY
               ? "a type-first parameter, the function's own copy of the caller's array"
           : kind == DIES_GIVEN ? "an array whose length is known when it runs"
           : kind == DIES_PLACE ? "a local of this function"
                                : "a struct of this function's (a local, or a parameter given by "
                                  "value) that holds the array";
}

static const char *keeps_text(Ck *c, Sym *fn, uint32_t to)
{
    return to == PW_GLOBAL ? "in a module's variable"
           : to == PW_SELF ? "in 'self'"
                           : fmt("in what its parameter '%s' refers to", pw_param_name(c, fn, to));
}

// The error for a view given to a call that keeps it in what outlives the view's memory.
static void report_store(Ck *c, const VwEsc *e, const char *chain)
{
    Sym *callee = fx_sym(c, e->sfn);
    const char *a = ck_text(e->m, e->arr), *name = ck_text(e->m, e->name);
    const char *head = e->named ? fmt("'%s'", name)
                       : e->has_place
                           ? fmt("the result of '%s'", ck_text(e->m, e->at))
                           : (strncmp(e->text, "this ", 5) ? fmt("'%s'", e->text) : e->text);
    int itself = e->named && !strcmp(name, a);
    const char *via = chain ? fmt(" (%s)", chain) : "";
    const char *what = kind_text(e->kind);
    const char *verb = itself ? "is" : fmt("views '%s',", a);
    Mod *saved = c->m;
    c->m = e->m;
    ck_error(c, DIAG_VIEW_CALL_KEEPS, e->at, fmt("%s %s %s%s", head, verb, what, via),
             fmt("%s keeps its parameter '%s' %s", fn_text(callee),
                 pw_param_name(c, callee, e->sparam), keeps_text(c, callee, e->sto)),
             fn_text(callee), a);
    c->m = saved;
}

// The error for a reference to a local kept past the local (`return &h`, `p := pick(0, &h)`).
static void report_place(Ck *c, const VwEsc *e, const VwCond *calls, int ncalls)
{
    const char *a = ck_text(e->m, e->arr), *name = ck_text(e->m, e->name);
    const char *head;
    if (e->named && !strcmp(name, a))
    {
        head = fmt("'%s' holds a reference to itself", a);
    }
    else if (e->named)
    {
        head = fmt("'%s' holds a reference to '%s'", name, a);
    }
    else if (ncalls)
    {
        head = fmt("the result of '%s' may hold a reference to '%s'", ck_text(e->m, e->at), a);
    }
    else
    {
        head = fmt(e->own ? "this is a reference to '%s'" : "this may be a reference to '%s'", a);
    }
    const char *via = "";
    if (ncalls)
    {
        const VwCond *k = &calls[0];
        Sym *fn = fx_sym(c, k->fn);
        via = k->param == PW_SELF
                  ? fmt(" (%s %s its 'self')", fn_text(fn), k->to ? "keeps" : "may give back")
                  : fmt(" (%s %s its parameter '%s')", fn_text(fn),
                        k->to ? "keeps" : "may give back", pw_param_name(c, fn, k->param));
    }
    Mod *saved = c->m;
    c->m = e->m;
    if (e->has_place)
    {
        ck_error(c, DIAG_VIEW_CALL_REF_PLACE, e->at, fmt("%s%s", head, via), a,
                 ck_text(e->m, e->place), NULL);
    }
    else
    {
        ck_error(c, DIAG_VIEW_CALL_REF, e->at, fmt("%s, a local of this function%s", head, via),
                 e->where, NULL, NULL);
    }
    c->m = saved;
}

// The error for a view kept past its memory through the calls of e.
static void report(Ck *c, const VwEsc *e)
{
    const Vw *w = vw_of(c);
    VwCond calls[VW_MAXC];
    int ncalls = vw_chain_calls(w, e->calls, calls);
    if (e->kind == DIES_PLACE && !e->store)
    {
        report_place(c, e, calls, ncalls);
        return;
    }
    // what each call gives back: "'first' returns a view of its parameter 'xs'", innermost first
    char *chain = REGION_NEW(CHECK, char, 400);
    snprintf(chain, 400, "%s",
             e->called ? "the calls here may give back a view of it"
                       : "read through a reference to what holds it");
    int used = 0, shown = 0;
    for (int i = 0; i < ncalls && used < 399; i++)
    {
        if (calls[i].to && e->store)
        {
            continue; // (the call that keeps it: said apart)
        }
        Sym *fn = fx_sym(c, calls[i].fn);
        const char *name = fn_text(fn), *param = pw_param_name(c, fn, calls[i].param);
        const char *piece;
        if (calls[i].to) // a call that keeps what it is given in what another refers to
        {
            const char *which = calls[i].to == PW_GLOBAL ? "a module's variable"
                                : calls[i].to == PW_SELF ? "'self'"
                                                         : fmt("what its parameter '%s' refers to",
                                                               pw_param_name(c, fn, calls[i].to));
            piece = fmt(shown++ ? ", and %s keeps its parameter '%s' in %s"
                                : "%s keeps its parameter '%s' in %s",
                        name, param, which);
        }
        else
        {
            const char *which =
                calls[i].param == PW_SELF ? "'self'" : fmt("its parameter '%s'", param);
            piece = fmt(shown++ ? ", and %s of %s" : "%s returns a view of %s", name, which);
        }
        int wrote = snprintf(chain + used, 400 - (size_t)used, "%s", piece);
        used += wrote > 0 ? wrote : 0;
        if (used > 399)
        {
            used = 399;
        }
    }
    if (e->store)
    {
        report_store(c, e, shown ? chain : NULL);
        return;
    }
    // the outermost call: named where the view is (its function's name), else the last one followed
    const char *name = ck_text(e->m, e->name), *at = ck_text(e->m, e->at),
               *a = ck_text(e->m, e->arr);
    const char *outer = !e->named ? fmt("'%s'", at)
                        : ncalls  ? fmt("'%.*s'", (int)fx_sym(c, calls[ncalls - 1].fn)->len,
                                        fx_sym(c, calls[ncalls - 1].fn)->name)
                                  : "the call";
    int stored = ncalls && calls[ncalls - 1].to; // it is in what a call kept it in
    const char *head = e->named               ? fmt("'%s'", name)
                       : stored || !e->called ? "this value"
                                              : fmt("the result of %s", outer);
    Mod *saved = c->m;
    c->m = e->m;
    if (e->has_place)
    {
        ck_error(c, DIAG_VIEW_CALL_PLACE, e->at, fmt("%s views '%s' (%s)", head, a, chain),
                 ck_text(e->m, e->place), a, NULL);
    }
    else if (e->kind == DIES_GIVEN)
    {
        ck_error(
            c, DIAG_VIEW_CALL_GIVEN, e->at,
            fmt("%s views '%s', an array whose length is known when it runs (%s)", head, a, chain),
            e->where, NULL, NULL);
    }
    else
    {
        const char *fix =
            stored ? fmt("Keep a copy of the array, or give the call something that ends with '%s' "
                         "(declared after it) to keep it in",
                         a)
            : e->kind == DIES_LOCAL
                ? fmt("Keep a copy of what %s returns, or give it memory that outlives the call (a "
                      "parameter `p: *[N]T`, a module's array, std's vec)",
                      outer)
            : e->kind == DIES_COPY ? fmt("Take '%s' in place (`%s: [N]T`) or by reference (`%s: "
                                         "*[N]T`) to give %s the "
                                         "caller's array",
                                         a, a, a, outer)
                                   : fmt("Keep a copy of what %s returns, or give it a struct that "
                                         "outlives the call (a "
                                         "parameter `%s: *T`)",
                                         outer, a);
        ck_error(c, DIAG_VIEW_CALL, e->at,
                 fmt("%s views '%s', %s (%s)", head, a, kind_text(e->kind), chain), e->where, fix,
                 NULL);
    }
    c->m = saved;
}

static uint32_t place(const Mod *m, uint32_t tok)
{
    return diag_place(m->file, ck_tok(m, tok)->start);
}

static int esc_order(const void *pa, const void *pb)
{
    const VwEsc *x = *(const VwEsc *const *)pa, *y = *(const VwEsc *const *)pb;
    if (x->m != y->m)
    {
        return x->m->id < y->m->id ? -1 : 1;
    }
    uint32_t xa = place(x->m, x->at), ya = place(y->m, y->at);
    if (xa != ya)
    {
        return xa < ya ? -1 : 1;
    }
    uint32_t xr = place(x->m, x->arr), yr = place(y->m, y->arr);
    if (xr != yr)
    {
        return xr < yr ? -1 : 1;
    }
    if (x->kind != y->kind)
    {
        return x->kind < y->kind ? -1 : 1; // (an array's message before a local's)
    }
    return x < y ? -1 : x > y; // (as they were noted)
}

// Two notes of one place about one local: said once.
static int esc_same(const VwEsc *a, const VwEsc *b)
{
    return a->m == b->m && ck_tok(a->m, a->at)->start == ck_tok(b->m, b->at)->start &&
           ck_tok(a->m, a->arr)->start == ck_tok(b->m, b->arr)->start;
}

void views_finish(Ck *c)
{
    Vw *w = vw_of(c);
    if (!w->esc.len && !c->relays_pending)
    {
        return;
    }
    close_masks(c);
    relays_finish(c);
    // (nearly every view given to a call does not go past its memory: only the ones that do are put in
    // the order of the text)
    VEC(const VwEsc *) kept = {0};
    for (uint32_t k = 0; k < w->esc.len; k++)
    {
        int unknown = 0;
        if (holds(w, w->esc.data[k].calls, &unknown))
        {
            VEC_PUSH(CHECK, &kept, &w->esc.data[k]);
        }
    }
    if (kept.len)
    {
        qsort(kept.data, kept.len, sizeof(*kept.data), esc_order);
    }
    const VwEsc *last = NULL;
    for (uint32_t k = 0; k < kept.len; k++)
    {
        const VwEsc *e = kept.data[k];
        int unknown = 0;
        if (last && esc_same(e, last))
        {
            continue;
        }
        holds(w, e->calls, &unknown);
        if (unknown)
        {
            ck_note_out(c, OUT_VIEWS); // a function whose body is not checked here
        }
        else
        {
            report(c, e);
        }
        last = e;
    }
    w->esc.len = 0;
}
