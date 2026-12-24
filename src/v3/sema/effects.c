// effects.c (v3): the facts of a program that a body does not decide on its own, and the one place
// they are settled: the graph of calls. Each checked body notes what its callers inherit (a call
// and what goes up through it, the errors it returns, the panics it can raise); once the last body
// is checked fx_finish closes those facts over the calls, and the passes that need them read them:
// the errors of a function (here), what it writes through its parameters (forks.c) and what its
// result views (views_finish.c). The graph is built once and kept in the Fx of the checker.
//
// A body reads none of it: what it would see depends on which others were checked before. What it
// asks (fx_nil, fx_match) it notes too, and fx_finish answers.
//
// A function is a number (Sym.fx - 1), made when it is first named. Edges and returned errors are
// kept in the order they were noted, and read as lists by function (a counting sort), so the walk
// of a function's errors finds them in the order of the text, as the messages show them.
#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

enum
{
    EF_SEEN = 1,  // its body was checked
    EF_ANY = 2,   // it returns an error it holds: which one is not known
    EF_FRAME = 16, // it holds a struct or an array of its own: a call that ends it grows the stack
    EF_GLOBALS = 32 // it uses a mutable module variable
};
enum
{
    FXC_NOTWHOLE = 1, // it, or a function it reaches, has no body checked
    FXC_STD = 2,      // ... and one of those is std's
    FXC_ANY = 4,
    FXC_GLOBALS = 8, // it, or a function it reaches, uses a mutable module variable
    FXC_FAILS = 16,  // an error comes up from it: one of its own, or of a function it calls
};

typedef struct
{
    Sym *sym;
    uint8_t flags, panics;
    uint8_t own; // its own kind effects (FX_* bits)
} FxFn;
// Where a function's first effect of each kind is (for --sig's reason).
typedef struct
{
    uint32_t fn;
    uint8_t fx;
    const Mod *m;
    uint32_t off; // a byte offset in the file
} FxWhere;
typedef struct
{
    uint32_t fn;
    uint64_t id;
    const Sym *name; // NULL for a panic
} FxId;
typedef struct
{
    Mod *m;
    uint32_t tok;
    Sym *callee;
    uint8_t value; // the match is a value: what it leaves out is an error, not a warning
    uint32_t ntaken;
    uint64_t taken[32];
} FxMatch;

// `n, e := f()`: is e always nil?
typedef struct
{
    Mod *m;
    uint32_t tok; // e
    Sym *callee;
} FxNil;

typedef struct
{
    const Node *define;
    Sym *callee;
    uint8_t blocked; // something already says the arena stays as the call leaves it: 1 an argument is a reference, 2 the value could be
    const Mod *m;    // where the call is (--audit says it)
    uint32_t tok;
} FxArena;

typedef struct
{
    Mod *m;
    DiagCode code;
    uint32_t tok;
    const char *arg[4];
} FxLate;

typedef struct
{
    uint32_t domain;
    int allowed; // FX_ bits
} FxLimit;

typedef struct Fx Fx;
struct Fx
{
    VEC(FxFn) fns;
    VEC(FxEdge) edges;
    VEC(FxId) ids;
    VEC(FxMatch) matches;
    VEC(FxNil) nils;
    VEC(FxLate) late;
    VEC(FxArena) arenas;
    VEC(FxWhere) where;
    VEC(FxLimit) limits;
    uint32_t *slot, slots; // (a job's) by the function's address: 1 + its number in this body
    uint32_t facts;  // noted so far
    uint32_t closed; // the facts the closure was made from
    // the closure
    uint32_t n;
    uint32_t *adj; // the calls of function f: to[adj[f] .. adj[f + 1])
    uint32_t *to;
    uint8_t *fl;
    uint32_t *radj; // the callers of g: from[radj[g] .. radj[g + 1]), with the flags of the call
    uint32_t *from;
    uint8_t *rfl;
    uint32_t *idx; // the errors of function f: sorted[idx[f] .. idx[f + 1])
    FxId *sorted;
    uint8_t *panics; // what comes up to f
    uint8_t *val;    // FXC_*
    uint8_t *kfx;    // the kind effects of f and of everything it reaches
    uint32_t *comp;  // the strongly connected component of f
};

static Fx *fx_of(Ck *c)
{
    if (!c->fx)
    {
        c->fx = REGION_ZNEW(CHECK, Fx, 1);
        c->fx->closed = UINT32_MAX;
    }
    return c->fx;
}

// In a job the numbers are of its body alone, in the order it meets the functions: the symbol is
// everybody's, so they are not written there.
static uint32_t *fn_slot_of(const Fx *x, const Sym *fn)
{
    uint32_t i = (uint32_t)(((uintptr_t)fn >> 4) * 0x9E3779B1u) >> 8 & (x->slots - 1);
    while (x->slot[i] && x->fns.data[x->slot[i] - 1].sym != fn)
    {
        i = (i + 1) & (x->slots - 1);
    }
    return &x->slot[i];
}

static uint32_t fn_number_in_job(Fx *x, Sym *fn)
{
    if (2 * (x->fns.len + 1) > x->slots)
    {
        x->slots = x->slots ? 2 * x->slots : 64;
        x->slot = REGION_ZNEW(CHECK, uint32_t, x->slots);
        for (uint32_t i = 0; i < x->fns.len; i++)
        {
            *fn_slot_of(x, x->fns.data[i].sym) = i + 1;
        }
    }
    uint32_t *at = fn_slot_of(x, fn);
    if (!*at)
    {
        VEC_PUSH(CHECK, &x->fns, ((FxFn){fn, 0, 0, 0}));
        *at = x->fns.len;
    }
    return *at - 1;
}

static uint32_t fn_number(Ck *c, Sym *fn)
{
    Fx *x = fx_of(c);
    if (c->job)
    {
        return fn_number_in_job(x, fn);
    }
    if (!fn->fx)
    {
        VEC_PUSH(CHECK, &x->fns, ((FxFn){fn, 0, 0, 0}));
        fn->fx = x->fns.len;
    }
    return fn->fx - 1;
}

uint32_t fx_num(Ck *c, Sym *fn)
{
    return fn_number(c, fn);
}

Sym *fx_sym(Ck *c, uint32_t n)
{
    return fx_of(c)->fns.data[n].sym;
}

uint32_t fx_count(Ck *c)
{
    return fx_of(c)->fns.len;
}

const FxEdge *fx_edges(Ck *c, uint32_t *n)
{
    *n = fx_of(c)->edges.len;
    return fx_of(c)->edges.data;
}

int fx_checked(Ck *c, uint32_t n)
{
    return (fx_of(c)->fns.data[n].flags & EF_SEEN) != 0;
}

// ---- noting facts, as the bodies are checked ---------------------------------------------------

void fx_seen(Ck *c, Sym *fn)
{
    Fx *x = fx_of(c);
    uint32_t at = fn_number(c, fn);
    FxFn *f = &x->fns.data[at];
    if (!(f->flags & EF_SEEN))
    {
        f->flags |= EF_SEEN;
        x->facts++;
    }
}

void fx_panic(Ck *c, int kind)
{
    if (c->fn)
    {
        Fx *x = fx_of(c);
        uint32_t at = fn_number(c, c->fn);
        x->fns.data[at].panics |= (uint8_t)(1u << (kind - 1));
        checked_fact(c, 'p', c->fn, 0, (uint64_t)kind);
        x->facts++;
    }
}

void fx_any(Ck *c)
{
    if (c->fn)
    {
        Fx *x = fx_of(c);
        uint32_t at = fn_number(c, c->fn);
        x->fns.data[at].flags |= EF_ANY;
        checked_fact(c, 'y', c->fn, 0, 0);
        x->facts++;
    }
}

void fx_global(Ck *c)
{
    if (c->fn)
    {
        Fx *x = fx_of(c);
        FxFn *f = &x->fns.data[fn_number(c, c->fn)];
        if (!(f->flags & EF_GLOBALS))
        {
            f->flags |= EF_GLOBALS;
            checked_fact(c, 'g', c->fn, 0, 0);
            x->facts++;
        }
    }
}

// The function being checked has a kind effect (FX_*), first met at token `tok`.
void fx_note(Ck *c, int fx, uint32_t tok)
{
    if (!c->fn)
    {
        return;
    }
    Fx *x = fx_of(c);
    FxFn *f = &x->fns.data[fn_number(c, c->fn)];
    if (!(f->own & fx))
    {
        f->own |= (uint8_t)fx;
        checked_fact(c, 'w', c->fn, tok, (uint64_t)fx);
        VEC_PUSH(CHECK, &x->where,
                 ((FxWhere){fn_number(c, c->fn), (uint8_t)fx, c->m, ck_tok(c->m, tok)->start}));
        x->facts++;
    }
}

// ---- the facts of a body checked by a job: taken from its fork, joined to the graph in the order
// of the bodies, which gives the functions the numbers they would have had
struct FxLog
{
    FxFn *fns; // joined: their numbers, in the same memory (fx_number)
    const FxEdge *edges;
    const FxId *ids;
    const FxMatch *matches;
    const FxNil *nils;
    const FxArena *arenas;
    const FxWhere *where;
    uint32_t nfns, nedges, nids, nmatches, nnils, narenas, nwhere;
};

const FxLog *fx_take(Ck *c, uint32_t *n)
{
    const Fx *x = fx_of(c);
    FxLog *l = REGION_NEW(CHECK, FxLog, 1);
    *l = (FxLog){.nfns = x->fns.len, .nedges = x->edges.len, .nids = x->ids.len,
                 .nmatches = x->matches.len, .nnils = x->nils.len, .narenas = x->arenas.len,
                 .nwhere = x->where.len};
    l->fns = VEC_COPY(CHECK, &x->fns);
    l->edges = VEC_COPY(CHECK, &x->edges);
    l->ids = VEC_COPY(CHECK, &x->ids);
    l->matches = VEC_COPY(CHECK, &x->matches);
    l->nils = VEC_COPY(CHECK, &x->nils);
    l->arenas = VEC_COPY(CHECK, &x->arenas);
    l->where = VEC_COPY(CHECK, &x->where);
    n[AT_EDGES] = l->nedges, n[AT_IDS] = l->nids, n[AT_MATCHES] = l->nmatches, n[AT_NILS] = l->nnils;
    n[AT_ARENAS] = l->narenas;
    return l;
}

void fx_drop(Ck *c)
{
    Fx *x = fx_of(c);
    if (x->fns.len)
    {
        memset(x->slot, 0, x->slots * sizeof(uint32_t));
    }
    x->fns.len = x->edges.len = x->ids.len = x->where.len = 0;
    x->matches.len = x->nils.len = x->arenas.len = 0;
}

uint32_t *fx_number(Ck *c, const FxLog *l)
{
    Fx *x = fx_of(c);
    uint32_t *num = (uint32_t *)(void *)l->fns; // (each is written where one already read was)
    _Static_assert(sizeof(FxFn) >= 2 * sizeof(uint32_t), "a number takes the place of a function");
    for (uint32_t i = 0; i < l->nfns; i++)
    {
        FxFn f = l->fns[i];
        uint32_t k = fn_number(c, spec_now(c, f.sym));
        x->fns.data[k].flags |= f.flags;
        x->fns.data[k].panics |= f.panics;
        num[i] = k;
    }
    for (uint32_t i = 0; i < l->nwhere; i++)
    {
        FxWhere w = l->where[i];
        w.fn = num[w.fn];
        if (!(x->fns.data[w.fn].own & w.fx))
        {
            x->fns.data[w.fn].own |= w.fx;
            VEC_PUSH(CHECK, &x->where, w);
        }
    }
    x->facts++;
    return num;
}

void fx_room(Ck *c, uint32_t *n)
{
    Fx *x = fx_of(c);
    ROOM(&x->edges, n[AT_EDGES]);
    ROOM(&x->ids, n[AT_IDS]);
    ROOM(&x->matches, n[AT_MATCHES]);
    ROOM(&x->nils, n[AT_NILS]);
    ROOM(&x->arenas, n[AT_ARENAS]);
}

void fx_put(const Ck *c, const FxLog *l, const uint32_t *num, const uint32_t *at)
{
    const Fx *x = c->fx;
    for (uint32_t i = 0; i < l->nedges; i++)
    {
        const FxEdge *e = &l->edges[i];
        x->edges.data[at[AT_EDGES] + i] = (FxEdge){num[e->from], num[e->to], e->flags};
    }
    for (uint32_t i = 0; i < l->nids; i++)
    {
        x->ids.data[at[AT_IDS] + i] = (FxId){num[l->ids[i].fn], l->ids[i].id, l->ids[i].name};
    }
    for (uint32_t i = 0; i < l->nmatches; i++)
    {
        FxMatch m = l->matches[i];
        m.callee = spec_now(c, m.callee);
        x->matches.data[at[AT_MATCHES] + i] = m;
    }
    for (uint32_t i = 0; i < l->nnils; i++)
    {
        const FxNil *q = &l->nils[i];
        x->nils.data[at[AT_NILS] + i] = (FxNil){q->m, q->tok, spec_now(c, q->callee)};
    }
    for (uint32_t i = 0; i < l->narenas; i++)
    {
        FxArena a = l->arenas[i];
        a.callee = spec_now(c, a.callee);
        x->arenas.data[at[AT_ARENAS] + i] = a;
    }
}

// ---- a program kept open (again.c)

void fx_counts(const FxLog *l, uint32_t *n)
{
    n[AT_EDGES] = l->nedges, n[AT_IDS] = l->nids, n[AT_MATCHES] = l->nmatches, n[AT_NILS] = l->nnils;
    n[AT_ARENAS] = l->narenas;
}

uint32_t fx_functions(const FxLog *l)
{
    return l->nfns;
}

void fx_lists(Ck *c, Lists *l)
{
    Fx *x = fx_of(c);
    l->at[AT_EDGES] = LISTED(&x->edges);
    l->at[AT_IDS] = LISTED(&x->ids);
    l->at[AT_MATCHES] = LISTED(&x->matches);
    l->at[AT_NILS] = LISTED(&x->nils);
    l->at[AT_ARENAS] = LISTED(&x->arenas);
    l->late = &x->late.len;
}

static int returns(const Fx *x, uint32_t f)
{
    return (x->fns.data[f].flags & EF_SEEN) && !x->panics[f] &&
           !(x->val[f] & (FXC_NOTWHOLE | FXC_STD));
}

FxOwn fx_own(Ck *c, const Sym *fn)
{
    const FxFn *f = &fx_of(c)->fns.data[fn->fx - 1];
    return (FxOwn){f->flags, f->panics, f->own};
}

void fx_own_clear(Ck *c, const Sym *fn)
{
    Fx *x = fx_of(c);
    uint32_t at = fn->fx - 1, kept = 0;
    for (uint32_t i = 0; x->fns.data[at].own && i < x->where.len; i++)
    {
        if (x->where.data[i].fn != at)
        {
            x->where.data[kept++] = x->where.data[i];
        }
    }
    x->where.len = x->fns.data[at].own ? kept : x->where.len;
    x->fns.data[at] = (FxFn){.sym = x->fns.data[at].sym};
    x->facts++;
}

int fx_log_same(const FxLog *a, const uint32_t *anum, const FxLog *b, const uint32_t *bnum)
{
    int same = a->nedges == b->nedges && a->nids == b->nids && a->nnils == b->nnils &&
               !(a->nmatches | b->nmatches | a->narenas | b->narenas); // (an answer to these goes in the body)
    for (uint32_t i = 0; same && i < a->nedges; i++)
    {
        const FxEdge *x = &a->edges[i], *y = &b->edges[i];
        same = anum[x->from] == bnum[y->from] && anum[x->to] == bnum[y->to] && x->flags == y->flags;
    }
    for (uint32_t i = 0; same && i < a->nids; i++)
    {
        const FxId *x = &a->ids[i], *y = &b->ids[i];
        same = anum[x->fn] == bnum[y->fn] && x->id == y->id && x->name == y->name;
    }
    for (uint32_t i = 0; same && i < a->nnils; i++)
    {
        same = a->nils[i].callee == b->nils[i].callee;
    }
    return same;
}

FxSaid fx_said(Ck *c, Region *r)
{
    const Fx *x = fx_of(c);
    FxSaid s = {.nfns = x->fns.len, .narenas = x->arenas.len};
    s.returns = REGION_ZNEW(r, uint8_t, s.nfns + 1);
    s.rolls = REGION_ZNEW(r, uint8_t, s.narenas + 1);
    for (uint32_t f = 0; x->panics && f < x->n; f++)
    {
        s.returns[f] = (uint8_t)returns(x, f);
    }
    for (uint32_t k = 0; k < s.narenas; k++)
    {
        const NodeInfo *i = ck_info(c, x->arenas.data[k].define, 0);
        s.rolls[k] = i && i->rollback == 1;
    }
    return s;
}

static void fx_close(Ck *c);

int fx_is_closed(Ck *c)
{
    return fx_of(c)->closed != UINT32_MAX;
}

void fx_open_again(Ck *c, int closed)
{
    Fx *x = fx_of(c);
    x->closed = UINT32_MAX;
    x->n = 0;
    x->adj = x->to = x->radj = x->from = x->idx = x->comp = NULL;
    x->fl = x->rfl = x->panics = x->val = x->kfx = NULL;
    x->sorted = NULL;
    if (closed)
    {
        fx_close(c);
    }
    for (uint32_t k = 0; k < x->arenas.len; k++)
    {
        ck_info(c, x->arenas.data[k].define, 1)->rollback = 0;
    }
}

void fx_arena_note(Ck *c, const Node *define, Sym *callee, int blocked, uint32_t tok)
{
    VEC_PUSH(CHECK, &fx_of(c)->arenas, ((FxArena){define, callee, (uint8_t)blocked, c->m, tok}));
    checked_fact(c, 'a', callee, tok, (uint64_t)blocked);
}

// --audit: the k-th `n, e := f()` that takes the arena, and what an error does to it ("'f': on an
// error the arena goes back ..."). 0 when there is no k-th.
int fx_boundary(Ck *c, uint32_t k, const Mod **m, uint32_t *tok, char *text, size_t cap)
{
    Fx *x = fx_of(c);
    if (k >= x->arenas.len)
    {
        return 0;
    }
    fx_close(c);
    const FxArena *a = &x->arenas.data[k];
    uint32_t f = a->callee->fx ? a->callee->fx - 1 : x->n;
    const char *why = a->blocked == 1   ? "an argument is a reference, which could keep what it allocates"
                      : a->blocked == 2 ? "its value could hold a reference to what it allocates"
                      : f >= x->n || ((x->val[f] & FXC_NOTWHOLE) && !(x->val[f] & FXC_GLOBALS))
                          ? "what it does is not known here yet"
                      : (x->val[f] & FXC_GLOBALS)
                          ? "it, or a function it calls, uses a mutable module variable, which could keep what it allocates"
                          : NULL;
    int len = (int)a->callee->len;
    if (why)
    {
        snprintf(text, cap, "'%.*s': the arena keeps what it allocated on an error: %s", len, a->callee->name, why);
    }
    else
    {
        snprintf(text, cap, "'%.*s': on an error the arena goes back to where it was at the call", len,
                 a->callee->name);
    }
    *m = a->m;
    *tok = a->tok;
    return 1;
}

void fx_error(Ck *c, uint64_t id, const Sym *name)
{
    if (c->fn)
    {
        Fx *x = fx_of(c);
        uint32_t at = fn_number(c, c->fn);
        VEC_PUSH(CHECK, &x->ids, ((FxId){at, id, name}));
        checked_fact(c, 'i', name, 0, name ? 0 : id);
        x->facts++;
    }
}

void fx_edge(Ck *c, Sym *to, uint8_t flags)
{
    if (!c->fn || !to || !flags)
    {
        return;
    }
    Fx *x = fx_of(c);
    uint32_t from = fn_number(c, c->fn), target = fn_number(c, to);
    VEC_PUSH(CHECK, &x->edges, ((FxEdge){from, target, flags}));
    checked_fact(c, 'e', c->fn, 0, flags);
    checked_fact(c, 'e', to, 0, 0);
    x->facts++;
}

void fx_frame(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    if (c->fn && t >= T__PRIM_COUNT &&
        (type_kind(ts, t) == T_STRUCT || type_kind(ts, t) == T_ARRAY))
    {
        Fx *x = fx_of(c);
        uint32_t at = fn_number(c, c->fn);
        FxFn *f = &x->fns.data[at];
        x->facts += !(f->flags & EF_FRAME);
        f->flags |= EF_FRAME;
    }
}

// ---- tail calls: the calls that are the function's last act
// --------------------------------------
//
// A recursion through a call that is a jump in every backend is a loop; any other grows the stack
// (panic.stack). C asks the most (the same prototype, nothing that points into the frame given
// up): what is not sure is said to grow, so a card never promises less than what can happen.

void fx_tail_mark(Ck *c, const Node *n)
{
    while (n && n->kind == AST_ParenGroup)
    {
        n = n->ParenGroup.expr;
    }
    if (!n)
    {
        return;
    }
    if (n->kind == AST_Match)
    {
        for (const Node *a = n->Match.arms; a; a = a->next)
        {
            fx_tail_mark(c, a->Arm.result);
        }
    }
    else if (n->kind == AST_If)
    {
        fx_tail_mark(c, n->If.branches->Branch.then);
        fx_tail_mark(c, n->If.branches->Branch.other);
    }
    else if (n->kind == AST_Block)
    {
        const Node *last = n->Block.stmts;
        while (last && last->next)
        {
            last = last->next;
        }
        fx_tail_mark(c, last);
    }
    else
    {
        VEC_PUSH(CHECK, &c->tails, n); // a call, or what the checker makes one
    }
}

static int is_tail(const Ck *c, const Node *call)
{
    for (uint32_t k = c->tail_base; k < c->tails.len; k++)
    {
        if (c->tails.data[k] == call)
        {
            return 1;
        }
    }
    return 0;
}

static int passed_in_word(TypeId t)
{
    return t == T_VOID || t == T_BOOL || (type_is_int(t) && t != T_INT_LIT);
}

int fx_tail_jumps(Ck *c, const Node *call, Sym *fn)
{
    const Types *ts = &c->ts;
    if (!fn || !c->fn || !is_tail(c, call) || call->kind != AST_Call ||
        call->Call.callee->kind != AST_Ident || fn->owner || c->fn->owner || fn_fails(fn) ||
        fn_nil(fn) || fn_fails(c->fn) || fn_nil(c->fn) || fn_takes_captures(c, fn) ||
        fn_takes_captures(c, c->fn))
    {
        return 0;
    }
    TypeId ret = fn_ret_type(c, fn);
    if (ret != fn_ret_type(c, c->fn) || !passed_in_word(ret))
    {
        return 0;
    }
    const Node *p = fn_params(c, fn), *q = fn_params(c, c->fn), *arg = call->Call.args;
    for (; p && q; p = p->next, q = q->next, arg = arg ? arg->next : NULL)
    {
        TypeId t = sym_param_type(c, fn, p);
        const Local *l = arg && arg->kind == AST_Ident ? local_named(c, arg) : NULL;
        int own = l && l->param && !l->mut && !l->frame; // what the caller was given, unchanged
        if (t != sym_param_type(c, c->fn, q) ||
            !(passed_in_word(t) || type_kind(ts, t) == T_FUNC ||
              (own && (type_kind(ts, t) == T_ARRAY || type_kind(ts, t) == T_PTR) &&
               !(p->flags & AST_F_MUT))))
        {
            return 0;
        }
    }
    return !p && !q;
}

// ---- the closure -------------------------------------------------------------------------------

// val[f] |= val[g] for every call of f to g whose flags meet mask: what a function does, its
// callees do for it. When it is an error that nobody reads that comes back from g, f gets `unread`.
// A worklist over the callers; a recursion settles in one pass over its cycle.
static void close_over(const Fx *x, unsigned mask, uint8_t unread, uint8_t *val)
{
    uint32_t qcap = x->n + 1, *queue = REGION_NEW(CHECK, uint32_t, qcap), head = 0, tail = 0;
    uint8_t *queued = REGION_ZNEW(CHECK, uint8_t, x->n + 1);
    for (uint32_t g = 0; g < x->n; g++)
    {
        if (val[g])
        {
            queue[tail++ % qcap] = g;
            queued[g] = 1;
        }
    }
    while (head != tail)
    {
        uint32_t g = queue[head++ % qcap];
        queued[g] = 0;
        for (uint32_t r = x->radj[g]; r < x->radj[g + 1]; r++)
        {
            uint32_t f = x->from[r];
            uint8_t up = (uint8_t)((x->rfl[r] & mask ? val[g] : 0) | (x->rfl[r] & EE_UNREAD ? unread : 0));
            if ((val[f] | up) != val[f])
            {
                val[f] |= up;
                if (!queued[f])
                {
                    queued[f] = 1;
                    queue[tail++ % qcap] = f;
                }
            }
        }
    }
}

// The strongly connected components of the calls (Tarjan, without recursion).
static void components(Fx *x)
{
    uint32_t n = x->n, nstack = 0, nframes = 0, count = 0, next = 1;
    uint32_t *num = REGION_ZNEW(CHECK, uint32_t, n + 1), *low = REGION_NEW(CHECK, uint32_t, n + 1);
    uint32_t *stack = REGION_NEW(CHECK, uint32_t, n + 1), *fv = REGION_NEW(CHECK, uint32_t, n + 1);
    uint32_t *fe = REGION_NEW(CHECK, uint32_t, n + 1);
    uint8_t *on = REGION_ZNEW(CHECK, uint8_t, n + 1);
    x->comp = REGION_NEW(CHECK, uint32_t, n + 1);
    for (uint32_t root = 0; root < n; root++)
    {
        if (num[root])
        {
            continue;
        }
        fv[nframes] = root;
        fe[nframes++] = x->adj[root];
        num[root] = low[root] = next++;
        stack[nstack++] = root;
        on[root] = 1;
        while (nframes)
        {
            uint32_t v = fv[nframes - 1];
            if (fe[nframes - 1] < x->adj[v + 1])
            {
                uint32_t w = x->to[fe[nframes - 1]++];
                if (!num[w])
                {
                    num[w] = low[w] = next++;
                    stack[nstack++] = w;
                    on[w] = 1;
                    fv[nframes] = w;
                    fe[nframes++] = x->adj[w];
                }
                else if (on[w] && num[w] < low[v])
                {
                    low[v] = num[w];
                }
                continue;
            }
            nframes--;
            if (low[v] == num[v])
            {
                uint32_t m;
                do
                {
                    m = stack[--nstack];
                    on[m] = 0;
                    x->comp[m] = count;
                } while (m != v);
                count++;
            }
            if (nframes && low[v] < low[fv[nframes - 1]])
            {
                low[fv[nframes - 1]] = low[v];
            }
        }
    }
}

// Can an error or a panic come back from f?
static int comes_back(const Fx *x, uint32_t f)
{
    return x->panics[f] || (x->val[f] & (FXC_FAILS | FXC_NOTWHOLE));
}

// The calls as lists by caller and by callee, the returned errors by function, and the closure of
// every fact over the calls: the panics that come up to a function, the errors it holds that are
// not known, and whether every function it reaches was checked. Linear in functions and calls;
// made again only when facts were noted since.
static void fx_close(Ck *c)
{
    Fx *x = fx_of(c);
    if (x->closed == x->facts)
    {
        return;
    }
    enum
    {
        UNREAD = 1u << (PANIC_UNHANDLED - 1)
    };
    uint32_t n = x->n = x->fns.len, ne = x->edges.len, ni = x->ids.len;
    x->adj = REGION_ZNEW(CHECK, uint32_t, n + 2);
    x->radj = REGION_ZNEW(CHECK, uint32_t, n + 2);
    x->idx = REGION_ZNEW(CHECK, uint32_t, n + 2);
    x->to = REGION_NEW(CHECK, uint32_t, ne + 1);
    x->fl = REGION_NEW(CHECK, uint8_t, ne + 1);
    x->from = REGION_NEW(CHECK, uint32_t, ne + 1);
    x->rfl = REGION_NEW(CHECK, uint8_t, ne + 1);
    x->sorted = REGION_NEW(CHECK, FxId, ni + 1);
    for (uint32_t e = 0; e < ne; e++)
    {
        x->adj[x->edges.data[e].from + 1]++;
        x->radj[x->edges.data[e].to + 1]++;
    }
    for (uint32_t k = 0; k < ni; k++)
    {
        x->idx[x->ids.data[k].fn + 1]++;
    }
    for (uint32_t f = 0; f < n; f++) // each list's start
    {
        x->adj[f + 1] += x->adj[f];
        x->radj[f + 1] += x->radj[f];
        x->idx[f + 1] += x->idx[f];
    }
    uint32_t *at = REGION_NEW(CHECK, uint32_t, n + 1), *rat = REGION_NEW(CHECK, uint32_t, n + 1),
             *iat = REGION_NEW(CHECK, uint32_t, n + 1);
    memcpy(at, x->adj, n * sizeof(uint32_t));
    memcpy(rat, x->radj, n * sizeof(uint32_t));
    memcpy(iat, x->idx, n * sizeof(uint32_t));
    for (uint32_t e = 0; e < ne; e++) // in order: each list keeps the order of its calls
    {
        const FxEdge *ed = &x->edges.data[e];
        x->to[at[ed->from]] = ed->to;
        x->fl[at[ed->from]++] = ed->flags;
        x->from[rat[ed->to]] = ed->from;
        x->rfl[rat[ed->to]++] = ed->flags;
    }
    for (uint32_t k = 0; k < ni; k++)
    {
        x->sorted[iat[x->ids.data[k].fn]++] = x->ids.data[k];
    }
    x->val = REGION_ZNEW(CHECK, uint8_t, n + 1);
    x->panics = REGION_ZNEW(CHECK, uint8_t, n + 1);
    for (uint32_t f = 0; f < n; f++)
    {
        const FxFn *fn = &x->fns.data[f];
        x->panics[f] = fn->panics;
        x->val[f] |= (fn->flags & EF_GLOBALS) ? FXC_GLOBALS : 0;
        if (!(fn->flags & EF_SEEN))
        {
            x->val[f] |= FXC_NOTWHOLE | (mod_at(c->ms, fn->sym->unit)->in_std ? FXC_STD : 0);
        }
    }
    close_over(x, EE_CALLS | EE_ERRORS | EE_PANICS, 0, x->val);
    x->kfx = REGION_ZNEW(CHECK, uint8_t, n + 1);
    for (uint32_t f = 0; f < n; f++)
    {
        x->kfx[f] = x->fns.data[f].own;
    }
    close_over(x, EE_CALLS | EE_ERRORS | EE_PANICS, 0, x->kfx);
    uint8_t *errors = REGION_ZNEW(CHECK, uint8_t, n + 1);
    for (uint32_t f = 0; f < n; f++)
    {
        errors[f] = (x->fns.data[f].flags & EF_ANY) ? FXC_ANY | FXC_FAILS
                    : x->idx[f] != x->idx[f + 1]    ? FXC_FAILS
                                                    : 0;
    }
    close_over(x, EE_ERRORS, 0, errors);
    for (uint32_t f = 0; f < n; f++)
    {
        x->val[f] |= errors[f];
    }
    components(x);
    for (uint32_t f = 0; f < n; f++) // a recursion with a call that stays a call can fill the stack
    {
        for (uint32_t e = x->adj[f]; e < x->adj[f + 1]; e++)
        {
            uint32_t g = x->to[e];
            if (((x->fl[e] & EE_GROWS) || (x->fns.data[f].flags & EF_FRAME)) &&
                x->adj[g] != x->adj[g + 1] && x->comp[f] == x->comp[g])
            {
                x->panics[f] |= (uint8_t)(1u << (PANIC_STACK - 1));
            }
            if ((x->fl[e] & EE_UNREAD) && comes_back(x, g))
            {
                x->panics[f] |= UNREAD;
            }
        }
    }
    close_over(x, EE_PANICS, UNREAD, x->panics);
    x->closed = x->facts;
}

// The errors fn returns, its own and those its error calls bring up (a walk over them: they are
// few). At most cap are written; returns how many.
static uint32_t error_ids_of(const Fx *x, uint32_t fn, const FxId **out, uint32_t cap)
{
    uint32_t stack[256], seen[256], ns = 0, nseen = 0, n = 0;
    stack[ns++] = fn;
    seen[nseen++] = fn;
    while (ns)
    {
        uint32_t f = stack[--ns];
        for (uint32_t i = x->idx[f]; i < x->idx[f + 1]; i++)
        {
            int have = 0;
            for (uint32_t k = 0; k < n && !have; k++)
            {
                have = out[k]->id == x->sorted[i].id;
            }
            if (!have && n < cap)
            {
                out[n++] = &x->sorted[i];
            }
        }
        for (uint32_t e = x->adj[f]; e < x->adj[f + 1]; e++)
        {
            if (!(x->fl[e] & EE_ERRORS))
            {
                continue;
            }
            int was = 0;
            for (uint32_t k = 0; k < nseen && !was; k++)
            {
                was = seen[k] == x->to[e];
            }
            if (!was && nseen < 256 && ns < 256)
            {
                seen[nseen++] = x->to[e];
                stack[ns++] = x->to[e];
            }
        }
    }
    return n;
}

void fx_error_set(Ck *c, Sym *fn, FxSet *out)
{
    *out = (FxSet){0};
    fx_close(c);
    Fx *x = c->fx;
    if (!fn || !fn->fx || !(x->fns.data[fn->fx - 1].flags & EF_SEEN))
    {
        out->std_unseen = fn && mod_at(c->ms, fn->unit)->in_std;
        return;
    }
    uint32_t f = fn->fx - 1;
    const FxId *found[128];
    uint32_t n = error_ids_of(x, f, found, 128);
    uint64_t *ids = REGION_NEW(CHECK, uint64_t, n + 1);
    const Sym **names = REGION_NEW(CHECK, const Sym *, n + 1);
    for (uint32_t k = 0; k < n; k++)
    {
        ids[k] = found[k]->id;
        names[k] = found[k]->name;
    }
    out->panics = x->panics[f];
    out->any = (x->val[f] & FXC_ANY) != 0;
    out->n = n;
    out->ids = ids;
    out->names = (const Sym *const *)names;
    out->whole = !(x->val[f] & FXC_NOTWHOLE);
    out->std_unseen = (x->val[f] & FXC_STD) != 0;
}

// ---- `if e { ... }` on the error of a call: its arms against the callee's set -----------------

void fx_match(Ck *c, uint32_t tok, Sym *callee, int value, const uint64_t *taken, uint32_t ntaken)
{
    Fx *x = fx_of(c);
    FxMatch em = {.m = c->m, .tok = tok, .callee = callee, .value = (uint8_t)value};
    for (uint32_t k = 0; k < ntaken && em.ntaken < 32; k++)
    {
        em.taken[em.ntaken++] = taken[k];
    }
    VEC_PUSH(CHECK, &x->matches, em);
    checked_fact(c, 'm', callee, tok, 2 * em.ntaken + em.value); // (which ones: they are named in the arms)
}

// ---- `n, e := f()`, where f says it cannot fail: is e always nil? -----------------------------

void fx_nil(Ck *c, uint32_t tok, Sym *callee, int unread)
{
    if (!c->quiet)
    {
        VEC_PUSH(CHECK, &fx_of(c)->nils, ((FxNil){c->m, tok, callee}));
        checked_fact(c, 'n', callee, tok, 0);
    }
    fn_number(c, callee); // (outside a function there is no call in the graph)
    fx_edge(c, callee, unread ? EE_UNREAD : 0);
}

static void nils_finish(Ck *c)
{
    Fx *x = fx_of(c);
    if (x->nils.len)
    {
        fx_close(c);
    }
    Mod *saved = c->m;
    for (uint32_t k = 0; k < x->nils.len; k++)
    {
        const FxNil *q = &x->nils.data[k];
        uint32_t f = q->callee->fx - 1;
        if (!comes_back(x, f))
        {
            c->m = q->m;
            ck_error(c, DIAG_DEFINE_ALWAYS_NIL, q->tok, ck_text(q->m, q->tok),
                     ck_text_n(q->callee->name, q->callee->len), NULL, NULL);
        }
        if (x->val[f] & FXC_STD)
        {
            ck_note_out(c, OUT_ERROR_SETS); // a function of std, whose body is not checked here
        }
    }
    c->m = saved;
    x->nils.len = 0;
}

static const char *const panic_names[] = {"division",  "index",  "assert", "anytype",
                                          "unhandled", "raised", "stack"};

static void errors_finish(Ck *c)
{
    Fx *x = fx_of(c);
    for (uint32_t k = 0; k < x->matches.len; k++)
    {
        const FxMatch *em = &x->matches.data[k];
        FxSet set;
        fx_error_set(c, em->callee, &set);
        if (set.std_unseen && (!set.whole || set.any))
        {
            ck_note_out(c, OUT_ERROR_SETS); // a function of std, whose body is not checked here
        }
        // what `e` can hold: nil, the errors, the panics
        char missing[400] = ""; // (most have nothing to say: what is said is copied)
        size_t ml = 0;
        for (uint32_t i = 0; i < set.n + 8; i++)
        {
            uint64_t id = 0;
            const char *name = "nil";
            if (i)
            {
                if (i <= set.n)
                {
                    id = set.ids[i - 1];
                    name = set.names[i - 1]
                               ? ck_text_n(set.names[i - 1]->name, set.names[i - 1]->len)
                               : NULL;
                    if (!name)
                    {
                        name = panic_names[id - 1]; // (a panic a function returns by name)
                    }
                }
                else
                {
                    unsigned p = i - set.n - 1;
                    if (p >= 7 || !(set.panics & (1u << p)))
                    {
                        continue;
                    }
                    id = p + 1;
                    name = panic_names[p];
                }
            }
            int taken = 0;
            for (uint32_t t = 0; t < em->ntaken && !taken; t++)
            {
                taken = em->taken[t] == id;
            }
            if (!taken && ml + 40 < sizeof(missing))
            {
                int panic = i && id >= 1 && id <= 7;
                ml += (size_t)snprintf(missing + ml, sizeof(missing) - ml, "%s%s%s", ml ? ", " : "",
                                       panic ? "panic." : "", name);
            }
        }
        if (set.whole && !set.any && !missing[0])
        {
            continue;
        }
        Mod *saved = c->m;
        c->m = em->m;
        const char *fname = ck_text_n(em->callee->name, em->callee->len);
        if (!set.whole || set.any)
        {
            ck_error(c, em->value ? DIAG_ERRORS_NOT_KNOWN : DIAG_ERRORS_NOT_KNOWN_WARNING, em->tok,
                     fname,
                     set.any ? "it returns an error it holds"
                             : "it calls a function not checked yet",
                     NULL, NULL);
        }
        else
        {
            ck_error(c, em->value ? DIAG_ERRORS_MISSING : DIAG_ERRORS_MISSING_WARNING, em->tok,
                     fname, ck_text_n(missing, (uint32_t)strlen(missing)), NULL, NULL);
        }
        c->m = saved;
    }
    x->matches.len = 0;
}

// A diagnostic that v2 gives only once the call graph is settled (it is the same fact seen from
// the views' side): kept with its place, said in fx_finish.
void ck_error_late(Ck *c, DiagCode code, uint32_t tok, const char *a0, const char *a1)
{
    ck_alone(c);
    VEC_PUSH(CHECK, &fx_of(c)->late, ((FxLate){c->m, code, tok, {a0, a1, NULL, NULL}}));
    checked_said(c, code, tok, (const char *const[]){a0, a1, NULL, NULL});
}

static void late_finish(Ck *c)
{
    Fx *x = fx_of(c);
    Mod *saved = c->m;
    for (uint32_t k = 0; k < x->late.len; k++)
    {
        const FxLate *l = &x->late.data[k];
        c->m = l->m;
        ck_error(c, l->code, l->tok, l->arg[0], l->arg[1], l->arg[2], l->arg[3]);
    }
    c->m = saved;
    x->late.len = 0;
}

// Each `n, e := f()` that takes the arena: given back on an error when nothing the call allocates
// can stay reachable, which is also that neither f nor what it calls uses a mutable module variable
// (one that is not known counts as one). A node reached by several bodies (a specialization) is
// given back only when every one agrees.
static void arenas_finish(Ck *c)
{
    Fx *x = fx_of(c);
    if (!x->arenas.len)
    {
        return;
    }
    fx_close(c);
    for (uint32_t k = 0; k < x->arenas.len; k++)
    {
        const FxArena *a = &x->arenas.data[k];
        uint32_t f = a->callee->fx ? a->callee->fx - 1 : x->n;
        int ok = !a->blocked && f < x->n && !(x->val[f] & (FXC_NOTWHOLE | FXC_GLOBALS));
        NodeInfo *i = ck_info(c, a->define, 1);
        i->rollback = ok && i->rollback != 2 ? 1 : 2;
    }
}

// ---- the limits of build.modal (study C2, C3) ---------------------------------------------------
//
// Each value of std's `build.limit` that build.modal computed is the limit of a domain. A call from
// outside the domain into one of its functions whose effect card has an effect the limit does not
// allow is an error, at the limit: the build that declared it is the one it breaks. (v2: build_limits.)

static const char *base_name(const char *path);
static const char *const card_names[] = {"prints", "device", "global", "error", "stops", "allocates", "system"};
static const int card_bits[] = {FX_PRINTS, FX_DEVICE, FX_GLOBAL, FX_ERROR, FX_STOPS, FX_ALLOCATES, FX_SYSTEM};

// What the limit of domain d allows (FX_ bits), -1: no limit.
int fx_domain_limit(Ck *c, uint32_t d)
{
    const Fx *x = fx_of(c);
    for (uint32_t i = 0; i < x->limits.len; i++)
    {
        if (x->limits.data[i].domain == d)
        {
            return x->limits.data[i].allowed;
        }
    }
    return -1;
}

static void limit_check(Ck *c, const Sym *at, uint32_t domain, int allowed)
{
    Fx *x = fx_of(c);
    const char *dname = ck_text_n(c->ms->domains.data[domain].name, c->ms->domains.data[domain].name_len);
    Sym *seen[64];
    uint32_t nseen = 0, reported = 0;
    for (uint32_t e = 0; e < x->edges.len; e++)
    {
        Sym *caller = x->fns.data[x->edges.data[e].from].sym, *callee = x->fns.data[x->edges.data[e].to].sym;
        if (mod_at(c->ms, callee->unit)->domain != domain || mod_at(c->ms, caller->unit)->domain == domain ||
            callee->kind != SYM_METHOD || mod_at(c->ms, caller->unit)->is_build)
        {
            continue;
        }
        int fx = fx_effects(c, callee);
        int beyond = fx < 0 ? 0 : fx & ~allowed;
        int known = 0;
        for (uint32_t k = 0; k < nseen && !known; k++)
        {
            known = seen[k] == callee;
        }
        if (!beyond || known)
        {
            continue;
        }
        if (nseen < 64)
        {
            seen[nseen++] = callee;
        }
        if (++reported > 8)
        {
            continue; // (the first few say enough)
        }
        for (int k = 0; k < 7; k++)
        {
            if (!(beyond & card_bits[k]))
            {
                continue;
            }
            char *by = REGION_NEW(CHECK, char, 600);
            snprintf(by, 600, "'%.*s' (%s), has it (%s)", (int)caller->len, caller->name,
                     base_name(mod_at(c->ms, caller->unit)->unit.path), fx_reason(c, callee, card_bits[k]));
            ck_error(c, DIAG_LIMIT_REFUSES, at->decl->tok, dname, card_names[k], ck_text_n(callee->name, callee->len),
                     by);
            break; // one effect a function: the first the limit refuses
        }
    }
    if (reported > 8)
    {
        char *more = REGION_NEW(CHECK, char, 16);
        snprintf(more, 16, "%u", reported - 8);
        ck_error(c, DIAG_LIMIT_MORE, at->decl->tok, more, dname, NULL, NULL);
    }
}

static void limits_finish(Ck *c)
{
    Fx *x = fx_of(c);
    Mod *saved = c->m;
    for (uint32_t i = 0; i < c->ms->mods.len; i++)
    {
        Mod *b = mod_at(c->ms, i);
        if (!b->is_build || b->broken || b->errors || !b->unit.root)
        {
            continue;
        }
        c->m = b;
        for (uint32_t k = 0; k < b->r.syms.len; k++)
        {
            Sym *s = b->r.syms.data[k];
            const char *name;
            uint32_t len;
            int allowed;
            if (s->owner || (s->kind != SYM_CONST && s->kind != SYM_FIELD) ||
                !ct_limit(c, s, &name, &len, &allowed))
            {
                continue;
            }
            uint32_t domain = UINT32_MAX;
            for (uint32_t d = 0; d < c->ms->domains.len && domain == UINT32_MAX; d++)
            {
                const Domain *dom = &c->ms->domains.data[d];
                domain = dom->name_len == len && !memcmp(dom->name, name, len) ? d : domain;
            }
            if (domain == UINT32_MAX)
            {
                ck_error(c, DIAG_LIMIT_NO_DOMAIN, s->decl->tok, ck_text_n(name, len), NULL, NULL, NULL);
                continue;
            }
            VEC_PUSH(CHECK, &x->limits, ((FxLimit){domain, allowed}));
            limit_check(c, s, domain, allowed);
        }
    }
    c->m = saved;
}

// The call graph is settled: every body is checked.
void fx_finish(Ck *c)
{
    arenas_finish(c);
    nils_finish(c);
    errors_finish(c);
    forks_finish(c);
    views_finish(c);
    late_finish(c);
    limits_finish(c); // and every function's card: the build's limits are held to them
}

// ---- the effect card: what --sig says of a function ---------------------------------------------

static const char *const fx_names[] = {"prints", "device", "global", "error", "stops", "allocates", "system"};
static const int fx_bits[] = {FX_PRINTS, FX_DEVICE, FX_GLOBAL, FX_ERROR, FX_STOPS, FX_ALLOCATES, FX_SYSTEM};

// The kind effects of fn and of what it calls (FX_*), or -1 when its body is not checked here.
int fx_kinds(Ck *c, Sym *fn)
{
    fx_close(c);
    Fx *x = c->fx;
    if (!fn || !fn->fx || !(x->fns.data[fn->fx - 1].flags & EF_SEEN))
    {
        return -1;
    }
    return x->kfx[fn->fx - 1];
}

// fx_kinds, with what an error or a panic that can come back from it adds.
int fx_effects(Ck *c, Sym *fn)
{
    int fx = fx_kinds(c, fn);
    if (fx < 0)
    {
        return -1;
    }
    FxSet set;
    fx_error_set(c, fn, &set);
    return fx | (set.n || set.any ? FX_ERROR : 0) | (set.panics ? FX_STOPS : 0);
}

// Once the graph is closed (the lowering's jobs only read it): every body fn reaches was checked,
// and no panic goes up from it.
int fx_returns(const Ck *c, const Sym *fn)
{
    const Fx *x = c->fx;
    return x && fn->fx && x->panics && returns(x, fn->fx - 1);
}

// `prints, error`, or `none`: the names of the bits of fx, in the order --sig lists them.
const char *fx_names_of(int fx)
{
    char *buf = REGION_NEW(CHECK, char, 80);
    size_t n = 0;
    for (int i = 0; i < 7; i++)
    {
        if (fx & fx_bits[i])
        {
            n += (size_t)snprintf(buf + n, 80 - n, "%s%s", n ? ", " : "", fx_names[i]);
        }
    }
    if (!n)
    {
        return "none";
    }
    return buf;
}

// Can f stop the program itself: a panic of its own, or an error that comes back to it unread?
static int stops_itself(const Fx *x, uint32_t f)
{
    int stops = x->fns.data[f].panics != 0;
    for (uint32_t e = x->adj[f]; e < x->adj[f + 1] && !stops; e++)
    {
        stops = (x->fl[e] & EE_UNREAD) && comes_back(x, x->to[e]);
    }
    return stops;
}

// The function nearest fn (breadth first over the calls) that has effect fx itself, and the callee of
// fn the chain goes through (-1: fn has it itself).
static uint32_t effect_source(const Fx *x, uint32_t fn, int fx, int64_t *through)
{
    // a panic follows the calls whose panics come up, an error those whose errors do; the other
    // effects every call
    unsigned mask = fx == FX_STOPS ? EE_PANICS : fx == FX_ERROR ? EE_ERRORS : EE_CALLS | EE_ERRORS | EE_PANICS;
#define OWN(h)                                                                                     \
    (fx == FX_STOPS   ? stops_itself(x, h)                                                         \
     : fx == FX_ERROR ? (x->idx[(h) + 1] > x->idx[h] || (x->fns.data[h].flags & EF_ANY))            \
                      : (x->fns.data[h].own & fx) != 0)
    *through = -1;
    if (OWN(fn))
    {
        return fn;
    }
    uint32_t *queue = REGION_NEW(CHECK, uint32_t, x->n + 1), *first = REGION_NEW(CHECK, uint32_t, x->n + 1);
    uint8_t *seen = REGION_ZNEW(CHECK, uint8_t, x->n + 1);
    uint32_t head = 0, tail = 0;
    seen[fn] = 1;
    queue[tail++] = fn;
    while (head < tail)
    {
        uint32_t g = queue[head++];
        for (uint32_t e = x->adj[g]; e < x->adj[g + 1]; e++)
        {
            uint32_t h = x->to[e];
            if (seen[h] || !(x->fl[e] & mask))
            {
                continue;
            }
            seen[h] = 1;
            first[h] = g == fn ? h : first[g];
            if (OWN(h))
            {
                *through = first[h];
                return h;
            }
            queue[tail++] = h;
        }
    }
#undef OWN
    return fn;
}

static const char *base_name(const char *path)
{
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

// Why fn has the kind effect fx: "prints, util.modal:8", or "a mutable module variable, through
// 'count', util.modal:19".
const char *fx_reason(Ck *c, Sym *fn, int fx)
{
    fx_close(c);
    Fx *x = c->fx;
    int64_t through;
    uint32_t at = effect_source(x, fn->fx - 1, fx, &through);
    const FxWhere *w = NULL;
    for (uint32_t k = 0; k < x->where.len && !w; k++)
    {
        w = x->where.data[k].fn == at && x->where.data[k].fx == fx ? &x->where.data[k] : NULL;
    }
    const char *what = fx == FX_PRINTS    ? "prints"
                       : fx == FX_DEVICE  ? "a device register"
                       : fx == FX_GLOBAL  ? "a mutable module variable"
                       : fx == FX_SYSTEM  ? "a system call"
                       : fx == FX_ERROR   ? "an error can come back"
                       : fx == FX_STOPS   ? "a panic can stop the program"
                                          : "takes the arena";
    const Sym *src = x->fns.data[at].sym;
    const Mod *m = w ? w->m : mod_at(c->ms, src->unit);
    uint32_t off = w ? w->off : ck_tok(m, src->decl->tok)->start;
    uint32_t line, col;
    diag_position(m->file, off, &line, &col);
    char *buf = REGION_NEW(CHECK, char, 400);
    if (through < 0)
    {
        snprintf(buf, 400, "%s, %s:%u", what, base_name(m->unit.path), line);
    }
    else
    {
        const Sym *t = x->fns.data[through].sym;
        snprintf(buf, 400, "%s, through '%.*s', %s:%u", what, (int)t->len, t->name,
                 base_name(m->unit.path), line);
    }
    return buf;
}
