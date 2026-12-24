// vterms.c (v3): what a view a call gives back may be (R69), noted while the bodies are checked.
//
// `return first(a)`, with `[]u8 first(xs: [3]u8): xs[1..]` and `a` an array local: the result views
// a. A function's result may view what some of its parameters are given (its mask, in pw_bit's
// places, `self` as PW_SELF); a call's result views what the arguments in those places view, and
// is held to Local.dies's rules (the result, a field through a reference, a module's variable, a
// local declared before the array's block). A body's order is not its callees' (a recursion, a
// method), so what an expression may view through calls is a list of terms: a source and the
// calls it goes through, the innermost first. views_finish.c closes the masks (a fixed point: a
// recursion's result may view what it gives itself) and says an error for a term whose calls all
// view what they are given, in a place that outlives it.
//
// Nothing is dropped: past VW_MAXC calls in a chain one of them is taken as viewing what it is
// given (its condition left out); past VW_MAXT terms in a list two of a kind are merged into one
// that holds when either would (vw_merge). Either way a program is refused, never let through.
//
// A reference to a local (`&h`, or `h.me()`, which takes one) is followed the same way, but a call
// given one may give back the address itself (`pick(h: *T): *T { return h }`) or what it reads
// there (`next(n: *T): *T { return n.next }`), and only the first ends with the local. So a term
// says which it is: `own`, the address itself; not own, the address or anything read through it.
// A parameter that is a reference starts with one of each, reading through a reference drops the
// own ones, and a function has a mask for each (Vw.mask, Vw.own).
#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

// The type a node was checked as (`self` the receiver of a call is not: it is its struct).
static TypeId type_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    if (i && i->type != T_NONE)
    {
        return i->type;
    }
    return n->kind == AST_Ident && c->has_self && ck_tok_is(c->m, n->tok, "self") ? self_type(c)
                                                                                  : T_NONE;
}

static Sym *ref_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->ref : NULL;
}

Vw *vw_of(Ck *c)
{
    if (!c->vw)
    {
        c->vw = REGION_ZNEW(CHECK, Vw, 1);
    }
    return c->vw;
}

// ---- the chains of calls, each of a body there once --------------------------------------------

static size_t link_slot(Vw *w, const VwLink *l)
{
    uint64_t key = ((uint64_t)l->k.fn << 32 | l->before) ^
                   (uint64_t)(l->k.param ^ l->k.to * 31u ^ l->k.own << 31) << 17;
    key *= 0x9e3779b97f4a7c15ull;
    size_t h = (size_t)(key ^ key >> 32) & (w->link_cap - 1);
    while (w->link_index[h])
    {
        const VwLink *o = &w->links.data[w->link_index[h] - 1];
        if (o->k.fn == l->k.fn && o->k.param == l->k.param && o->k.to == l->k.to &&
            o->k.own == l->k.own && o->before == l->before)
        {
            break;
        }
        h = (h + 1) & (w->link_cap - 1);
    }
    return h;
}

// The chain `before` with the call k after it.
static uint32_t vw_chain(Vw *w, uint32_t before, VwCond k)
{
    if (2 * (w->links.len - w->link_from + 1) > w->link_cap)
    {
        w->link_cap = w->link_cap ? w->link_cap * 4 : 1024;
        w->link_index = REGION_ZNEW(CHECK, uint32_t, w->link_cap);
        for (uint32_t i = w->link_from; i < w->links.len; i++)
        {
            w->link_index[link_slot(w, &w->links.data[i])] = i + 1;
        }
    }
    VwLink l = {k, before, before ? w->links.data[before - 1].n + 1 : 1};
    size_t h = link_slot(w, &l);
    if (!w->link_index[h])
    {
        VEC_PUSH(CHECK, &w->links, l);
        w->link_index[h] = w->links.len;
    }
    return w->link_index[h];
}

// ---- what a job's body views and keeps, joined to the program's (effects.c: fx_put)

struct VwLog
{
    const VwLink *links;
    const VwFact *facts;
    const VwEsc *esc;
    uint32_t nlinks, nfacts, nesc;
};

const VwLog *vw_take(Ck *c, uint32_t *n)
{
    const Vw *w = vw_of(c);
    if (!(w->facts.len | w->esc.len)) // (a chain nothing kept speaks of is not needed)
    {
        return NULL;
    }
    VwLog *l = REGION_NEW(CHECK, VwLog, 1);
    *l = (VwLog){.nlinks = w->links.len, .nfacts = w->facts.len, .nesc = w->esc.len};
    l->links = VEC_COPY(CHECK, &w->links);
    l->facts = VEC_COPY(CHECK, &w->facts);
    l->esc = VEC_COPY(CHECK, &w->esc);
    n[AT_LINKS] = l->nlinks, n[AT_FACTS] = l->nfacts, n[AT_ESC] = l->nesc;
    return l;
}

void vw_drop(Ck *c)
{
    Vw *w = vw_of(c);
    if (w->links.len)
    {
        memset(w->link_index, 0, w->link_cap * sizeof(uint32_t));
    }
    w->links.len = w->facts.len = w->esc.len = w->t.len = w->caps.len = 0;
    w->owner = NULL;
}

// (No body asks for a chain of another, so the table begins again after the ones that come here.)
void vw_room(Ck *c, uint32_t *n)
{
    Vw *w = vw_of(c);
    if (w->links.len != w->link_from)
    {
        memset(w->link_index, 0, w->link_cap * sizeof(uint32_t));
    }
    ROOM(&w->links, n[AT_LINKS]);
    ROOM(&w->facts, n[AT_FACTS]);
    ROOM(&w->esc, n[AT_ESC]);
    w->link_from = w->links.len;
}

void vw_counts(const VwLog *l, uint32_t *n)
{
    n[AT_LINKS] = l ? l->nlinks : 0, n[AT_FACTS] = l ? l->nfacts : 0, n[AT_ESC] = l ? l->nesc : 0;
}

void vw_lists(Ck *c, Lists *l)
{
    Vw *w = vw_of(c);
    l->at[AT_LINKS] = LISTED(&w->links);
    l->at[AT_FACTS] = LISTED(&w->facts);
    l->at[AT_ESC] = LISTED(&w->esc);
}

void vw_open_again(Ck *c)
{
    Vw *w = vw_of(c);
    w->mask = w->own = w->st_head = NULL;
    w->unknown = NULL;
    w->nfn = 0;
    memset(&w->st, 0, sizeof w->st);
}

int vw_log_same(const VwLog *a, const uint32_t *anum, const VwLog *b, const uint32_t *bnum)
{
    static const VwLog none;
    a = a ? a : &none, b = b ? b : &none;
    int same = a->nlinks == b->nlinks && a->nfacts == b->nfacts && !(a->nesc | b->nesc);
    for (uint32_t i = 0; same && i < a->nlinks; i++)
    {
        const VwLink *x = &a->links[i], *y = &b->links[i];
        same = anum[x->k.fn] == bnum[y->k.fn] && x->k.param == y->k.param && x->k.to == y->k.to &&
               x->k.own == y->k.own && x->before == y->before;
    }
    for (uint32_t i = 0; same && i < a->nfacts; i++)
    {
        const VwFact *x = &a->facts[i], *y = &b->facts[i];
        same = anum[x->fn] == bnum[y->fn] && x->bit == y->bit && x->to == y->to && x->own == y->own &&
               x->calls == y->calls;
    }
    return same;
}

void vw_put(const Ck *c, const VwLog *l, const uint32_t *num, const uint32_t *at)
{
    if (!l)
    {
        return;
    }
    const Vw *w = c->vw;
    uint32_t first = at[AT_LINKS];
    for (uint32_t i = 0; i < l->nlinks; i++)
    {
        VwLink k = l->links[i];
        k.k.fn = num[k.k.fn];
        k.before += k.before ? first : 0;
        w->links.data[first + i] = k;
    }
    for (uint32_t i = 0; i < l->nfacts; i++)
    {
        VwFact f = l->facts[i];
        f.fn = num[f.fn], f.calls += f.calls ? first : 0;
        w->facts.data[at[AT_FACTS] + i] = f;
    }
    for (uint32_t i = 0; i < l->nesc; i++)
    {
        VwEsc e = l->esc[i];
        e.sfn = e.store ? num[e.sfn] : e.sfn, e.calls += e.calls ? first : 0;
        w->esc.data[at[AT_ESC] + i] = e;
    }
}

// The calls of a chain, the innermost first (out: VW_MAXC of them). Returns how many.
int vw_chain_calls(const Vw *w, uint32_t chain, VwCond *out)
{
    int n = chain ? (int)w->links.data[chain - 1].n : 0;
    for (int i = n; chain; chain = w->links.data[chain - 1].before)
    {
        out[--i] = w->links.data[chain - 1].k;
    }
    return n;
}

// A fact of views left for after the bodies, with the calls its chain goes through (checked_fact).
static void fact_views(Ck *c, int what, const Sym *s, uint32_t tok, uint64_t v, uint32_t chain)
{
    checked_fact(c, what, s, tok, v);
    for (const Vw *w = vw_of(c); chain; chain = w->links.data[chain - 1].before)
    {
        const VwCond *k = &w->links.data[chain - 1].k;
        checked_fact(c, 'L', fx_sym(c, k->fn), 0, (uint64_t)k->param << 32 | k->to << 1 | (k->own != 0));
    }
}

// Does the chain hold the condition already (an AND of mask bits: once is enough)?
static int vw_has_cond(const Vw *w, uint32_t chain, VwCond k)
{
    for (; chain; chain = w->links.data[chain - 1].before)
    {
        const VwCond *o = &w->links.data[chain - 1].k;
        if (o->fn == k.fn && o->param == k.param && o->to == k.to && o->own == k.own)
        {
            return 1;
        }
    }
    return 0;
}

// The chain of t goes through one call more (the innermost first): once each. Past VW_MAXC it takes
// the place of the one before it, which is taken as holding: the term holds in more programs, never
// in fewer, and the last call, the one that may let go of the view, is always asked.
static void vw_add_cond(Vw *w, VwTerm *t, VwCond k)
{
    if (!vw_has_cond(w, t->calls, k))
    {
        int full = t->calls && w->links.data[t->calls - 1].n == VW_MAXC;
        t->calls = vw_chain(w, full ? w->links.data[t->calls - 1].before : t->calls, k);
    }
}

// ---- lists of terms ----------------------------------------------------------------------------

static int vw_same(const VwTerm *a, const VwTerm *b)
{
    return a->kind == b->kind && a->bit == b->bit && a->calls == b->calls && a->own == b->own &&
           a->of == b->of && (!a->kind || a->arr == b->arr);
}

// a becomes a term that holds whenever a or b would: the conditions both have, both sources (the
// parameters' bits joined; of two arrays, a's named, and the block that ends first).
static void vw_merge(Vw *w, VwTerm *a, const VwTerm *b)
{
    VwCond calls[VW_MAXC];
    int n = vw_chain_calls(w, a->calls, calls);
    a->calls = 0;
    for (int i = 0; i < n; i++)
    {
        if (vw_has_cond(w, b->calls, calls[i]))
        {
            a->calls = vw_chain(w, a->calls, calls[i]);
        }
    }
    a->bit |= b->bit;
    a->base = a->base > b->base ? a->base : b->base;
}

// t joins the list that starts at from (the top of the stack): once. A full list makes room by
// merging two terms of a kind (both parameters' or both arrays', both own or not): nothing is let
// go.
static void vw_add(Ck *c, const VwTerm *t, uint32_t from)
{
    Vw *w = vw_of(c);
    VwTerm copy = *t; // (t may be in w->t, which grows)
    copy.of = t->of ? t->of : c->fn ? fx_num(c, c->fn) + 1 : 0;
    for (uint32_t i = from; i < w->t.len; i++)
    {
        if (vw_same(&w->t.data[i], &copy))
        {
            return;
        }
    }
    for (uint32_t i = from; w->t.len - from >= VW_MAXT && i < w->t.len; i++)
    {
        for (uint32_t j = i + 1; j < w->t.len; j++)
        {
            if ((w->t.data[i].kind != 0) == (w->t.data[j].kind != 0) &&
                w->t.data[i].own == w->t.data[j].own && w->t.data[i].of == w->t.data[j].of)
            {
                vw_merge(w, &w->t.data[i], &w->t.data[j]);
                w->t.data[j] = w->t.data[--w->t.len];
                break;
            }
        }
    }
    VEC_PUSH(CHECK, &w->t, copy);
}

// ---- reading an expression
// -----------------------------------------------------------------------

static void vw_expr(Ck *c, const Node *e, int force, uint32_t from);
static void vw_captured(Ck *c, TypeId t, Sym *lit, uint32_t from);
static uint32_t vw_local_fn(Ck *c, const Local *l);
static void vw_path(Ck *c, const Node *e, int addr, uint32_t from);

static int is_amp(Ck *c, const Node *n)
{
    return n->kind == AST_UnaryOp && ck_tok(c->m, n->tok)->kind == TOK_AMP;
}

static int is_star(Ck *c, const Node *n)
{
    return n->kind == AST_UnaryOp && ck_tok(c->m, n->tok)->kind == TOK_STAR;
}

// What a path's node reads: `&x`, `*x`, `x.f`, `x[i]`, `(x)`.
static const Node *under(const Node *n)
{
    switch (n->kind)
    {
    case AST_UnaryOp:
        return n->UnaryOp.operand;
    case AST_Selector:
        return n->Selector.target;
    case AST_Index:
        return n->Index.target;
    case AST_ParenGroup:
        return n->ParenGroup.expr;
    default:
        return NULL;
    }
}

int is_self_node(Ck *c, const Node *n)
{
    return n->kind == AST_Ident && ck_tok_is(c->m, n->tok, "self");
}

// The local of this function's memory that a parameter given arg sees (Local.dies): an array given
// in place or by reference, a struct by reference (`self`, `&s`), a view of either; a struct given
// by value only carries the views it holds.
static Local *vw_local(Ck *c, const Node *arg, TypeId pt, int by_ref)
{
    if (!c->heap_on)
    {
        return NULL;
    }
    const Types *ts = &c->ts;
    const Node *root = arg;
    while (root->kind == AST_ParenGroup || is_amp(c, root) ||
           (root->kind == AST_Index && (root->aux & (INDEX_FROM | INDEX_TO)) &&
            (!body_step(c, root) || type_kind(ts, type_at(c, root->Index.target)) == T_STRUCT)) ||
           (root->kind == AST_Selector &&
            type_kind(ts, type_at(c, root->Selector.target)) == T_STRUCT))
    {
        root = under(root);
    }
    Local *l = local_named(c, root);
    if (!l || !l->dies)
    {
        return NULL;
    }
    int holder = l->dies_tok != l->tok; // it views that memory (a view, or a struct holding one)
    if (by_ref || type_kind(ts, pt) == T_PTR || type_kind(ts, pt) == T_ARRAY || view_type(c, pt) ||
        view_type(c, type_at(c, arg)) || (holder && vw_carries_type(c, pt)))
    {
        return l;
    }
    return NULL;
}

// The terms of what fn's parameter bit (the node p; NULL: self) sees when given arg: the condition
// (fn, bit) is added to each (conds: else the terms are what arg views).
static void vw_arg(Ck *c, const Node *arg, Sym *fn, const Node *p, uint32_t bit, int conds)
{
    Vw *w = vw_of(c);
    const Types *ts = &c->ts;
    TypeId pt = type_at(c, arg); // (it fits the parameter's: a kind of its own is what is read)
    int by_ref = !p;
    if (p && type_kind(ts, pt) == T_ARRAY && (p->flags & AST_F_MUT))
    {
        TypeId taken = sym_param_type(c, fn, p); // (`[]u8 s`: a view, as any slice)
        if (taken == T_NONE || type_kind(ts, taken) == T_ARRAY)
        {
            return; // `[3]u8 a`: its own copy, nothing of the caller's
        }
    }
    if (!by_ref && !vw_carries_type(c, pt) && type_kind(ts, pt) != T_ARRAY)
    {
        return; // a number given views nothing
    }
    uint32_t start = w->t.len;
    if (by_ref && type_kind(ts, pt) == T_STRUCT)
    {
        vw_path(c, arg, 1, start); // `h.me()`: the call takes h's address
    }
    else
    {
        vw_expr(c, arg, 1, start);
    }
    for (uint32_t i = start; !by_ref && type_kind(ts, pt) != T_PTR && i < w->t.len; i++)
    {
        w->t.data[i].own = 0; // (a struct that holds the address: the function reads it there)
    }
    Local *l = vw_local(c, arg, pt, by_ref);
    if (l)
    {
        VwTerm t = {0};
        t.kind = l->dies;
        t.arr = l->dies_tok;
        t.base = l->dies_base;
        vw_add(c, &t, start);
    }
    uint32_t num = fx_num(c, fn);
    for (uint32_t i = start; conds && i < w->t.len; i++)
    {
        vw_add_cond(w, &w->t.data[i], (VwCond){num, bit, 0, w->t.data[i].own});
    }
}

// Each argument of the call, with the parameter of fn it fills (a call may leave every context
// out: the others, in order). The receiver first: arg NULL for a bare member name (self's), param
// NULL for `self`.
typedef struct
{
    const Node *arg, *param;
    uint32_t bit;
    int is_self;
} VwPair;

static int vw_pairs(Ck *c, const Node *call, Sym *fn, VwPair **outp)
{
    int n = 0, cap = 1;
    for (const Node *a = call->Call.args; a; a = a->next)
    {
        cap++; // (the receiver, and each argument: none is left out)
    }
    VwPair *out = *outp = REGION_NEW(CHECK, VwPair, cap);
    const Node *cn = call->Call.callee;
    if ((cn->kind == AST_Selector || c->has_self) && fn_has_self(c, fn))
    {
        if (cn->kind == AST_Selector && struct_of(c, type_at(c, cn->Selector.target)))
        {
            out[n++] = (VwPair){cn->Selector.target, NULL, PW_SELF, 1};
        }
        else if (cn->kind != AST_Selector && c->has_self)
        {
            out[n++] = (VwPair){NULL, NULL, PW_SELF, 1};
        }
    }
    const Node *p = fn_params(c, fn);
    int nargs = 0, nparams = 0, contexts = 0;
    for (const Node *q = p; q; q = q->next)
    {
        nparams++;
        contexts += (q->flags & AST_F_CONTEXT) != 0;
    }
    for (const Node *a = call->Call.args; contexts && a; a = a->next)
    {
        nargs++;
    }
    int skip = contexts && nargs == nparams - contexts;
    int i = 0;
    for (const Node *a = call->Call.args; a && p; a = a->next, p = p->next, i++)
    {
        while (skip && p && (p->flags & AST_F_CONTEXT))
        {
            p = p->next;
            i++;
        }
        if (!p)
        {
            break;
        }
        if (!(p->flags & AST_F_PATTERN))
        {
            out[n++] = (VwPair){a, p, pw_bit(i), 0};
        }
    }
    return n;
}

// The terms of a call's result: what the arguments in the places of fn's mask view. Of a call that
// is no function's of the program (`holder(a)` of an *any, `load(T, p, 0)`): what any argument
// does.
static void vw_call(Ck *c, const Node *call, uint32_t from)
{
    Vw *w = vw_of(c);
    Sym *fn = ref_at(c, call);
    if (!vw_carries_type(c, type_at(c, call)))
    {
        return;
    }
    if (!fn || fn->kind != SYM_METHOD || !fn->decl)
    {
        uint32_t given = w->t.len;
        int reads = !fn && ck_tok_is(c->m, pw_call_tok(call), "load"); // (a value in memory)
        for (const Node *a = call->Call.args; a; a = a->next)
        {
            vw_expr(c, a, 0, given);
        }
        uint32_t last = w->t.len;
        w->t.len = given;
        for (uint32_t k = given; k < last; k++)
        {
            VwTerm t = w->t.data[k];
            if (!reads || !t.own)
            {
                vw_add(c, &t, from);
            }
        }
        return;
    }
    uint32_t start = w->t.len;
    VwPair *pr;
    int np = vw_pairs(c, call, fn, &pr);
    for (int i = 0; i < np; i++)
    {
        if (pr[i].is_self && !pr[i].arg) // a bare member name: self's
        {
            VwTerm t = {0};
            uint32_t at = w->t.len;
            t.bit = PW_SELF;
            t.calls = vw_chain(w, 0, (VwCond){fx_num(c, fn), PW_SELF, 0, 0});
            vw_add(c, &t, at);
            t.own = 1;
            t.calls = vw_chain(w, 0, (VwCond){fx_num(c, fn), PW_SELF, 0, 1});
            vw_add(c, &t, at);
        }
        else
        {
            vw_arg(c, pr[i].arg, fn, pr[i].param, pr[i].bit, 1);
        }
    }
    vw_captured(c, T_NONE, fn, start);
    for (const Node *a = call->Call.args; a;
         a = a->next) // `ap(n: p)`: ap may give back what it gives
    {
        vw_captured(c, type_at(c, a), NULL, start);
    }
    uint32_t at = pw_call_tok(call);
    for (uint32_t k = start; k < w->t.len; k++)
    {
        w->t.data[k].call = at; // (the outermost call it goes through, so far)
    }
    // into the list that starts at from, once each (what is added lands below what is read)
    uint32_t end = w->t.len;
    w->t.len = start;
    for (uint32_t k = start; k < end; k++)
    {
        VwTerm t = w->t.data[k];
        vw_add(c, &t, from);
    }
}

// `f(x).(text: g)`, `v.(first)`: a stage whose arm names a function is a call of it.
static int error_stage(const Node *m)
{
    return (m->aux & MATCH_STAGE) != 0;
}

// The terms of a match's value: those of any arm's. A function an arm names (`f(x).(text: g)`) is
// a call of it: of what is matched, only what g gives back of its parameter is in the value.
static void vw_match(Ck *c, const Node *m, int force, uint32_t from)
{
    Vw *w = vw_of(c);
    const Node *subject = m->Match.subject;
    uint32_t given = w->t.len;
    uint32_t start = w->t.len;
    int errors = error_stage(m);
    for (const Node *arm = m->Match.arms; arm; arm = arm->next)
    {
        const Node *v = arm->Arm.result;
        if (!v || is_statement(v))
        {
            continue;
        }
        Sym *fn = v->kind == AST_Ident ? ref_at(c, v) : NULL; // (a function's name: its value)
        if (errors && fn && fn->kind == SYM_METHOD)
        {
            const Node *p = fn->decl ? fn_params(c, fn) : NULL;
            uint32_t at = w->t.len;
            if (!p)
            {
                vw_expr(c, subject, 1, at); // (no body to ask: what it is given)
            }
            else if (!(p->flags & AST_F_PATTERN))
            {
                vw_arg(c, subject, fn, p, pw_bit(0), 1);
            }
            for (uint32_t k = at; k < w->t.len; k++)
            {
                w->t.data[k].call = v->tok;
            }
        }
        else
        {
            vw_expr(c, v, force, start);
        }
        vw_captured(c, type_at(c, v), NULL, start);
    }
    int takes_all = 0;
    for (const Node *arm = m->Match.arms; arm; arm = arm->next)
    {
        const Node *r = arm->Arm.result;
        Sym *named = r && r->kind == AST_Ident ? ref_at(c, r) : NULL;
        takes_all |= (arm->Arm.patterns && (arm->Arm.patterns->aux & PAT_ANY) != 0) ||
                     (errors && named && named->kind == SYM_METHOD); // (a function takes the value)
    }
    if ((m->aux & MATCH_PARTIAL) &&
        !takes_all) // `f(x).(nil: "")`, `s.("": "-")`: the value itself, where no arm takes it
    {
        Local *l = vw_local(c, subject, type_at(c, subject), 0);
        if (l)
        {
            VwTerm t = {0};
            t.kind = l->dies;
            t.arr = l->dies_tok;
            t.base = l->dies_base;
            vw_add(c, &t, start);
        }
        vw_expr(c, subject, 1, start);
    }
    uint32_t end = w->t.len; // into the list that starts at from, as vw_call does
    w->t.len = given;
    for (uint32_t k = start; k < end; k++)
    {
        VwTerm t = w->t.data[k];
        vw_add(c, &t, from);
    }
}

// Appends to the list that starts at from what e may view through calls, or of the parameters of
// the function being checked. force: the place e goes can view (else e's type says).
static void vw_expr(Ck *c, const Node *e, int force, uint32_t from)
{
    Vw *w = vw_of(c);
    (void)w;
    while (e->kind == AST_ParenGroup)
    {
        e = e->ParenGroup.expr;
    }
    if (!force &&
        !vw_carries_type(c, type_at(c, e))) // (as deep as check_expr went on the same nodes)
    {
        return;
    }
    if (e->kind == AST_StructLit && e->aux == 0)
    {
        for (const Node *f = e->StructLit.inits; f; f = f->next)
        {
            Sym *field = ref_at(c, f);
            TypeId ft = field && field->kind == SYM_FIELD ? symbol_type(c, field) : T_NONE;
            if (f->FieldInit.value)
            {
                vw_expr(c, f->FieldInit.value, vw_carries_type(c, ft), from);
            }
        }
        return;
    }
    if (e->kind == AST_Match)
    {
        vw_match(c, e, force, from);
        return;
    }
    vw_path(c, e, 0, from);
}

// Does the local's own memory hold the value (not the caller's: an array taken in place, `xs:
// [3]T`)?
static int vw_owns(Ck *c, const Local *l)
{
    return !(l->param && type_kind(&c->ts, l->type) == T_ARRAY && l->dies != DIES_COPY);
}

// The function, or the literal, that local l is declared in.
static uint32_t vw_local_fn(Ck *c, const Local *l)
{
    Vw *w = vw_of(c);
    Sym *fn = c->nlits ? w->owner : c->fn;
    for (int j = 0; j < c->nlits && (uint32_t)(l - c->locals.data) >= c->lit_base[j]; j++)
    {
        fn = c->lits[j];
    }
    return fn ? fx_num(c, fn) + 1 : 0;
}

// The terms of what the literal of type t (a function's) gives back of the function around it.
static void vw_captured(Ck *c, TypeId t, Sym *lit, uint32_t from)
{
    Vw *w = vw_of(c);
    lit = lit ? lit : type_kind(&c->ts, t) == T_FUNC ? type_symbol(&c->ts, t) : NULL;
    if (lit && (lit->flags & SYM_F_LITERAL) && (lit->flags & SYM_F_CAPTURES))
    {
        uint32_t num = fx_num(c, lit);
        for (uint32_t k = 0; k < w->caps.len; k++)
        {
            if (w->caps.data[k].lit == num)
            {
                VwTerm t2 = w->caps.data[k].t;
                vw_add(c, &t2, from);
            }
        }
    }
}

// The local in scope that a term's memory is (a DIES_PLACE's), or NULL: its block has ended.
static Local *vw_place(Ck *c, const VwTerm *t)
{
    for (int i = t->kind == DIES_PLACE ? (int)c->locals.len - 1 : -1; i >= 0; i--)
    {
        if (c->locals.data[i].tok == t->arr)
        {
            return &c->locals.data[i];
        }
    }
    return NULL;
}

// The list from start holds references to locals: what those hold now may be read through them
// (`p := &b`, then `b.r = &h`: p.r is &h), and what that refers to, in turn.
static void vw_held(Ck *c, uint32_t start)
{
    Vw *w = vw_of(c);
    for (uint32_t k = start; k < w->t.len; k++)
    {
        const Local *l = vw_place(c, &w->t.data[k]);
        for (uint32_t i = 0; l && i < l->nvt; i++)
        {
            VwTerm t = w->t.data[l->vt + i];
            t.own = 0;
            vw_add(c, &t, start);
        }
        if (l && l->dies && l->dies_tok != l->tok) // a view of an array (`b.s = a[..]`)
        {
            VwTerm t = {0};
            t.kind = l->dies;
            t.arr = l->dies_tok;
            t.base = l->dies_base;
            t.of = vw_local_fn(c, l);
            vw_add(c, &t, start);
        }
    }
}

// The terms of e, an expression followed through `&` and `*`, a slice or an element, a field, to
// what is named or called. addr: it is e's address that is asked (`h.me()` takes h's).
static void vw_path(Ck *c, const Node *e, int addr, uint32_t from)
{
    Vw *w = vw_of(c);
    const Types *ts = &c->ts;
    const Node *root = e;
    int loaded = 0; // the value is read through a reference (`p.next`): not the address p holds
    for (;;)
    {
        if (is_amp(c, root))
        {
            TypeId t = type_at(c, root);
            addr = type_kind(ts, t) == T_PTR && type_kind(ts, type_ref(ts, t)) != T_ARRAY;
        }
        else if (root->kind == AST_Selector || is_star(c, root) || root->kind == AST_Index)
        {
            const TypeId of = type_at(c, under(root)), body = body_step(c, root);
            const TypeId bt = body ? body : of;
            if (root->kind == AST_Index && (root->aux & (INDEX_FROM | INDEX_TO)))
            {
                addr = type_kind(ts, bt) == T_ARRAY; // (a view of the array, where it is)
                if (type_kind(ts, bt) == T_PTR && type_kind(ts, type_ref(ts, bt)) != T_ARRAY)
                {
                    loaded = 1;
                }
            }
            else if (type_kind(ts, bt) == T_PTR || view_type(c, bt))
            {
                loaded |= !addr;
                addr = 0; // (`&p.f`: an address in what p refers to, p's own)
            }
            if (body && type_kind(ts, of) == T_PTR)
            {
                loaded |= !addr;
                addr = 0; // (the body of what x refers to)
            }
        }
        else if (root->kind != AST_ParenGroup)
        {
            break;
        }
        root = under(root);
    }
    uint32_t start = w->t.len;
    if (root->kind == AST_Call)
    {
        vw_call(c, root, start);
    }
    else if ((root->kind == AST_StructLit && root->aux == 0) || root->kind == AST_Match)
    {
        if (root != e)
        {
            vw_expr(c, root, 1, start); // `&T{ r: p }`, `(if k { ... }).r`
        }
    }
    else if (is_self_node(c, root) && c->has_self && !c->literal)
    {
        VwTerm t = {0};
        t.bit = PW_SELF;
        vw_add(c, &t, start);
        t.own = 1;
        vw_add(c, &t, start);
        loaded |= !addr && e->kind == AST_Selector; // `self.next` (a reference, as it is written)
        addr = 0;
    }
    else
    {
        Local *l = local_named(c, root);
        if (!l)
        {
            return;
        }
        for (uint32_t k = 0; k < l->nvt; k++)
        {
            VwTerm t = w->t.data[l->vt + k];
            vw_add(c, &t, start);
        }
        if (c->literal && (uint32_t)(l - c->locals.data) < c->fn_base && l->dies &&
            l->dies_tok != l->tok)
        {
            VwTerm t = {0}; // a capture that views an array of the function around the literal
            t.kind = l->dies;
            t.arr = l->dies_tok;
            t.base = l->dies_base;
            t.of = vw_local_fn(c, l);
            vw_add(c, &t, start);
        }
        if (addr && vw_owns(c, l))
        {
            w->t.len = start; // (what l holds is read through its address: vw_held)
            VwTerm t = {0};
            t.kind = DIES_PLACE;
            t.own = 1;
            t.arr = l->tok;
            t.base = l->block;
            vw_add(c, &t, start);
            c->heap_on = 1;
        }
    }
    vw_held(c, start);
    uint32_t end = w->t.len;
    w->t.len = start;
    for (uint32_t k = start; k < end; k++)
    {
        VwTerm t = w->t.data[k];
        if (!loaded || !t.own)
        {
            vw_add(c, &t, from);
        }
    }
}

// The local that p, bound once (`p := &b`), refers to: NULL when it may be another's memory.
Local *vw_referred(Ck *c, const Local *p)
{
    Vw *w = vw_of(c);
    const VwTerm *only = NULL;
    for (uint32_t k = 0; k < p->nvt; k++)
    {
        const VwTerm *t = &w->t.data[p->vt + k];
        if (t->own && (only || t->calls))
        {
            return NULL;
        }
        only = t->own ? t : only;
    }
    return only ? vw_place(c, only) : NULL;
}

// ---- where a term goes
// ---------------------------------------------------------------------------

// A term kept where it outlives the memory it views (where, or the local place): noted for the end.
static void vw_note(Ck *c, const Node *e, const VwTerm *t, const char *where, const Local *place)
{
    Local *made = local_named(c, e);
    if (made && made->frame && t->kind == DIES_PLACE && !place)
    {
        return; // (a literal's reference: check_return says so)
    }
    while (e->kind == AST_ParenGroup)
    {
        e = e->ParenGroup.expr;
    }
    VwEsc x = {0};
    x.m = c->m;
    x.named = e->kind == AST_Ident && local_named(c, e) != NULL;
    x.at = x.named || !t->call ? e->tok : t->call;
    x.name = e->tok;
    x.arr = t->arr;
    x.kind = t->kind;
    x.calls = t->calls;
    x.own = t->own;
    x.called = t->call != 0;
    x.where = where;
    if (place)
    {
        x.has_place = 1;
        x.place = place->tok;
    }
    VEC_PUSH(CHECK, &vw_of(c)->esc, x);
    fact_views(c, 'K', NULL, x.at, (uint64_t)x.kind << 3 | x.named << 2 | x.own << 1 | x.called, x.calls);
}

// e goes to a place that outlives the function (where): what it views through calls is noted.
void vw_kept(Ck *c, const Node *e, TypeId want, const char *where)
{
    Vw *w = vw_of(c);
    uint32_t start = w->t.len;
    vw_expr(c, e, vw_carries_type(c, want), start);
    for (uint32_t k = start; k < w->t.len; k++)
    {
        // (a literal's result, of the function around it: it goes to who calls the literal)
        if (w->t.data[k].kind && (where != the_result || w->t.data[k].of == fx_num(c, c->fn) + 1))
        {
            VwTerm t = w->t.data[k];
            vw_note(c, e, &t, where, NULL);
        }
    }
    w->t.len = start;
}

// l is bound or assigned e: it may view what e views through calls (assigned: that too, and l must
// not outlive the memory's block).
void vw_bind(Ck *c, Local *l, TypeId want, const Node *e, int assigned)
{
    Vw *w = vw_of(c);
    uint32_t start = w->t.len;
    vw_expr(c, e, vw_carries_type(c, want), start);
    if (frame_reference(c, e) == 1) // `a: *T = &T{ ... }`: the literal ends with a's block
    {
        VwTerm t = {0};
        t.kind = DIES_PLACE;
        t.own = 1;
        t.arr = l->tok;
        t.base = l->block;
        vw_add(c, &t, start);
    }
    if (w->t.len == start)
    {
        return;
    }
    uint32_t at = (uint32_t)(l - c->locals.data);
    if (assigned)
    {
        for (uint32_t k = start; k < w->t.len; k++)
        {
            if (w->t.data[k].kind && at < w->t.data[k].base)
            {
                VwTerm t = w->t.data[k];
                vw_note(c, e, &t, NULL, l);
            }
        }
        for (uint32_t k = 0; k < l->nvt; k++) // (and what it viewed: one of the two)
        {
            VwTerm t = w->t.data[l->vt + k];
            vw_add(c, &t, start);
        }
    }
    l->vt = start;
    l->nvt = w->t.len - start;
}

// The function being checked returns value: what it views of the parameters is the function's.
void vw_result(Ck *c, const Node *value)
{
    Vw *w = vw_of(c);
    if (!c->fn || (!c->vw_on && !c->literal) || !vw_carries_type(c, c->ret))
    {
        return;
    }
    uint32_t start = w->t.len;
    vw_expr(c, value, 1, start);
    uint32_t me = fx_num(c, c->fn);
    for (uint32_t k = start; k < w->t.len; k++)
    {
        const VwTerm *t = &w->t.data[k];
        if (t->of != me + 1) // a literal's: of the function around it
        {
            VEC_PUSH(CHECK, &w->caps, ((VwCapture){me, *t}));
        }
        else if (!t->kind)
        {
            VEC_PUSH(CHECK, &w->facts, ((VwFact){fx_num(c, c->fn), t->bit, t->calls, 0, t->own}));
            fact_views(c, 'V', c->fn, 0, (uint64_t)t->bit << 1 | (t->own != 0), t->calls);
        }
    }
    w->t.len = start;
}

// fn's next clause runs when its patterns do not match: fn's result views what that one's does.
void vw_next_clause(Ck *c, Sym *fn, Sym *next)
{
    if (!next)
    {
        return;
    }
    checked_fact(c, 'N', next, 0, 0);
    Vw *w = vw_of(c);
    uint32_t me = fx_num(c, fn), to = fx_num(c, next);
    // each parameter's bit (the 30th and those after share pw_bit(29): one fact for them all), and
    // self
    int i = 0;
    for (const Node *p = fn_params(c, fn); p && i < 30; p = p->next, i++)
    {
        for (uint32_t own = 0; own < 2; own++)
        {
            VEC_PUSH(
                CHECK, &w->facts,
                ((VwFact){me, pw_bit(i), vw_chain(w, 0, (VwCond){to, pw_bit(i), 0, own}), 0, own}));
        }
    }
    for (uint32_t own = 0; own < 2; own++)
    {
        VEC_PUSH(CHECK, &w->facts,
                 ((VwFact){me, PW_SELF, vw_chain(w, 0, (VwCond){to, PW_SELF, 0, own}), 0, own}));
    }
}

// ---- a view given to a call that keeps it (R71)
// ---------------------------------------------------
//
// `keep(v: *holder, s: []u8) { v.b = s }`: the function keeps its parameter s in what its parameter
// v points to (a store: VwFact.to, closed at the end as the masks are). A call of it, `keep(&h,
// a[..])`, is held to that: what the argument for s views must not end before what the argument for
// v refers to does (a module's variable: PW_GLOBAL, any parameter of the function around it: they
// outlive it). Where the argument for v is not known, it is taken as the module's: a view is
// refused, never let by.

typedef enum
{
    VW_D_GLOBAL,
    VW_D_BITS,
    VW_D_LOCAL
} VwDstKind;
typedef struct
{
    VwDstKind kind;
    int local;     // VW_D_LOCAL: the local (its own memory, a struct held by value)
    uint32_t bits; // VW_D_BITS: the parameters of this function it refers to
} VwDst;

// A struct a type function of std made (`vec(u8)`): the buffer its `*[..]T` field holds is its own
// (it asks the system for it), so a view kept in it ends with the vec. Any other struct borrows it.
static int vw_std_owner(Ck *c, TypeId t)
{
    t = type_kind(&c->ts, t) == T_PTR ? type_ref(&c->ts, t) : t;
    const TypeId *made;
    uint32_t n;
    Sym *fn = type_kind(&c->ts, t) == T_STRUCT ? typefn_of(c, t, &made, &n) : NULL;
    return fn && mod_at(c->ms, fn->unit)->in_std;
}

// What a place (the target of an assignment, a reference given with an argument) refers to. deref:
// target is a reference, and it is what that points to that is asked (`&w` is w's own memory;
// `w.next` points to what a field of w holds).
static VwDst vw_dst(Ck *c, const Node *target, int deref)
{
    const Types *ts = &c->ts;
    Vw *w = vw_of(c);
    const Node *root = target;
    int through = deref; // the references to structs followed from the root to the place
    while (root->kind == AST_ParenGroup)
    {
        root = root->ParenGroup.expr;
    }
    if (through && is_amp(c, root))
    {
        through = 0; // (`&x`: x's own)
    }
    while (is_amp(c, root) || is_star(c, root) || root->kind == AST_Index ||
           root->kind == AST_ParenGroup || root->kind == AST_Selector)
    {
        const Node *next = under(root);
        TypeId bt = root->kind == AST_UnaryOp ? T_NONE : type_at(c, next);
        if (root->kind == AST_UnaryOp
                ? is_star(c, root)
                : type_kind(ts, bt) == T_PTR && type_kind(ts, type_ref(ts, bt)) == T_STRUCT)
        {
            through++; // (a reference to a struct: what it points to)
        }
        const TypeId held = root->kind == AST_Selector ? type_at(c, root) : body_step(c, root);
        if (held && type_kind(ts, held) == T_DYN_MUT && !vw_std_owner(c, type_at(c, next)))
        {
            through++; // (R73: a `*[..]T` field a struct borrows: the memory is the lender's)
        }
        root = next;
    }
    VwDst global = {VW_D_GLOBAL, 0, 0};
    TypeId rt = type_at(c, root);
    if (is_self_node(c, root) && c->has_self && !c->literal)
    {
        // (a reference held in what self refers to: what that refers to is not known)
        return through > (type_kind(ts, rt) == T_PTR) ? global : (VwDst){VW_D_BITS, 0, PW_SELF};
    }
    Local *l = local_named(c, root);
    if (!l || (c->literal && (uint32_t)(l - c->locals.data) < c->fn_base))
    {
        return global;
    }
    if (through > (type_kind(ts, rt) == T_PTR || type_kind(ts, rt) == T_DYN_MUT))
    {
        return global; // (a reference held in what a parameter refers to, or in a local)
    }
    if (through && (type_kind(ts, rt) == T_STRUCT || type_kind(ts, rt) == T_ARRAY))
    {
        return global; // (a reference held in a local: what it refers to is not known)
    }
    if (type_kind(ts, rt) == T_STRUCT || type_kind(ts, rt) == T_ARRAY)
    {
        return (VwDst){VW_D_LOCAL, (int)(l - c->locals.data), 0}; // the local's own memory
    }
    uint32_t bits = 0; // a reference: a parameter's, if it is only that
    for (uint32_t k = 0; l->param && k < l->nvt; k++)
    {
        const VwTerm *t = &w->t.data[l->vt + k];
        if (t->kind || t->calls)
        {
            return global;
        }
        bits |= t->bit;
    }
    return bits ? (VwDst){VW_D_BITS, 0, bits} : global;
}

// A term kept by a call that stores what `from` is given in `to`: noted for the end.
static void vw_note_store(Ck *c, const Node *arg, const VwTerm *t, Sym *fn, uint32_t from,
                          uint32_t to)
{
    if (!arg)
    {
        return;
    }
    VwEsc x = {0};
    x.m = c->m;
    x.named = arg->kind == AST_Ident && local_named(c, arg) != NULL;
    x.at = x.named || !t->call ? arg->tok : t->call;
    x.name = arg->tok;
    x.arr = t->arr;
    x.kind = t->kind;
    x.calls = t->calls;
    x.own = t->own;
    x.called = t->call != 0;
    x.store = 1;
    x.sfn = fx_num(c, fn);
    x.sparam = from;
    x.sto = to;
    x.has_place = !x.named && t->call; // (the argument is a call's result: said so)
    const char *text = value_text(c, arg);
    snprintf(x.text, sizeof(x.text), "%s",
             text && strlen(text) < sizeof(x.text) ? text
             : t->kind == DIES_PLACE               ? "this reference"
                                                   : "this slice");
    VEC_PUSH(CHECK, &vw_of(c)->esc, x);
    fact_views(c, 'S', fn, x.at, (uint64_t)from << 32 | to, x.calls);
}

// Local l may view what the terms view too.
static void vw_taint(Ck *c, Local *l, const VwTerm *t, int n)
{
    Vw *w = vw_of(c);
    uint32_t start = w->t.len;
    for (uint32_t k = 0; k < l->nvt; k++)
    {
        VwTerm old = w->t.data[l->vt + k];
        vw_add(c, &old, start);
    }
    for (int k = 0; k < n; k++)
    {
        vw_add(c, &t[k], start);
    }
    l->vt = start;
    l->nvt = w->t.len - start;
}

// What the terms view is stored, when fn (called at arg) stores its parameter `from` in what its
// parameter `to` refers to (callee: the call; else, an assignment in this function: fn is NULL and
// the condition is the terms' own), in dst: kept past its memory is an error; in a local, it views
// what they do.
static void vw_keep(Ck *c, const Node *arg, const VwTerm *src, int ns, Sym *fn, uint32_t from,
                    uint32_t to, VwDst dst)
{
    Vw *w = vw_of(c);
    VwTerm *taint = REGION_NEW(CHECK, VwTerm, ns + 1);
    int nt = 0;
    for (int k = 0; k < ns; k++)
    {
        VwTerm x = src[k];
        if (fn)
        {
            vw_add_cond(w, &x, (VwCond){fx_num(c, fn), from, to, x.own});
        }
        if (dst.kind == VW_D_LOCAL && (!x.kind || (uint32_t)dst.local >= x.base))
        {
            taint[nt++] = x; // (a local declared with the memory, or after: it ends with it)
        }
        else if (x.kind)
        {
            vw_note_store(c, arg, &x, fn, from, to);
        }
        else if (c->fn)
        {
            // (a literal's capture: the store is the function's around it, in what is not known
            // here)
            VEC_PUSH(CHECK, &w->facts,
                     ((VwFact){x.of - 1, x.bit, x.calls,
                               dst.kind == VW_D_BITS && x.of == fx_num(c, c->fn) + 1 ? dst.bits
                                                                                     : PW_GLOBAL,
                               x.own}));
            fact_views(c, 'V', fx_sym(c, x.of - 1), 0, (uint64_t)x.bit << 1 | (x.own != 0), x.calls);
            checked_fact(c, 'V', NULL, 0, w->facts.data[w->facts.len - 1].to);
        }
    }
    if (nt)
    {
        vw_taint(c, &c->locals.data[dst.local], taint, nt);
    }
}

// A call of fn: what each argument views is kept by fn in what its other arguments refer to, when
// fn stores its parameter in theirs (known at the end).
void vw_stores(Ck *c, const Node *call, Sym *fn)
{
    Vw *w = vw_of(c);
    const Types *ts = &c->ts;
    if (!fn || fn->kind != SYM_METHOD || !fn->decl)
    {
        return;
    }
    int views = fn_has_self(c, fn);
    for (const Node *a = call->Call.args; a; a = a->next)
    {
        TypeId at = type_at(c, a);
        views |= vw_carries_type(c, at) || type_kind(ts, at) == T_ARRAY;
    }
    if (!views)
    {
        return; // (numbers: nothing to keep)
    }
    VwPair *pr;
    int np = vw_pairs(c, call, fn, &pr);
    for (int i = 0; i < np; i++)
    {
        uint32_t start = w->t.len;
        if (pr[i].arg)
        {
            vw_arg(c, pr[i].arg, fn, pr[i].param, pr[i].bit, 0);
        }
        else
        {
            VwTerm t = {0};
            t.bit = PW_SELF;
            vw_add(c, &t, start);
            t.own = 1;
            vw_add(c, &t, start);
        }
        int ns = (int)(w->t.len - start);
        VwTerm *src = REGION_NEW(CHECK, VwTerm, ns + 1);
        for (int k = 0; k < ns; k++)
        {
            src[k] = w->t.data[start + k];
        }
        w->t.len = start;
        if (!ns)
        {
            continue;
        }
        vw_keep(c, pr[i].arg, src, ns, fn, pr[i].bit, PW_GLOBAL, (VwDst){VW_D_GLOBAL, 0, 0});
        for (int j = 0; j < np; j++)
        {
            if (j == i)
            {
                continue;
            }
            VwDst d;
            if (!pr[j].arg)
            {
                d = (VwDst){VW_D_BITS, 0, PW_SELF};
            }
            else if (pr[j].bit == PW_SELF || type_kind(ts, type_at(c, pr[j].arg)) == T_PTR ||
                     type_kind(ts, type_at(c, pr[j].arg)) == T_DYN_MUT)
            {
                d = vw_dst(c, pr[j].arg, type_kind(ts, type_at(c, pr[j].arg)) != T_STRUCT);
            }
            else
            {
                continue; // (given by value: its own copy)
            }
            vw_keep(c, pr[i].arg, src, ns, fn, pr[i].bit, pr[j].bit, d);
        }
    }
}

// `target = value`, the target a place that outlives the function (through a reference, or a
// module's variable): what value views of the parameters is stored in what the target refers to.
void vw_store(Ck *c, const Node *target, const Node *value, TypeId want)
{
    Vw *w = vw_of(c);
    if (!c->fn || (!c->vw_on && !c->literal) || !vw_carries_type(c, want))
    {
        return;
    }
    VwDst d = vw_dst(c, target, 0);
    if (d.kind == VW_D_LOCAL)
    {
        return; // (its own memory: dies_bind)
    }
    uint32_t start = w->t.len;
    vw_expr(c, value, 1, start);
    VwTerm *src = REGION_NEW(CHECK, VwTerm, (w->t.len - start) + 1);
    int ns = 0;
    for (uint32_t k = start; k < w->t.len; k++)
    {
        if (!w->t.data[k].kind)
        {
            src[ns++] = w->t.data[k];
        }
    }
    w->t.len = start;
    vw_keep(c, NULL, src, ns, NULL, 0, 0, d);
}

// ---- the body's edges
// ----------------------------------------------------------------------------

// A parameter (the one at param_at, `self` apart) starts with what it views: the caller's memory,
// so a result that views it is the function's mask.
void vw_param(Ck *c, Local *l, TypeId pt, int param_at)
{
    Vw *w = vw_of(c);
    if (l->dies == DIES_COPY || !(vw_carries_type(c, pt) || type_kind(&c->ts, pt) == T_ARRAY))
    {
        return;
    }
    VwTerm t = {0};
    t.bit = pw_bit(param_at);
    l->vt = w->t.len;
    vw_add(c, &t, l->vt);
    if (type_kind(&c->ts, pt) == T_PTR)
    {
        t.own = 1; // (the address it is given)
        vw_add(c, &t, l->vt);
    }
    l->nvt = w->t.len - l->vt;
    c->vw_on = 1;
}

// A body starts: its locals' terms end with it.
void vw_body_begin(Ck *c, VwBody *b, Sym *sym)
{
    Vw *w = vw_of(c);
    b->mark = w->t.len;
    b->owner = w->owner;
    if (!c->literal)
    {
        w->owner = sym;
    }
    c->vw_on = c->has_self;
}

void vw_body_end(Ck *c, const VwBody *b, uint32_t saved_locals)
{
    Vw *w = vw_of(c);
    w->t.len = b->mark;
    w->owner = b->owner;
    for (uint32_t i = 0; i < saved_locals && i < c->locals.len; i++)
    {
        if (c->locals.data[i].vt + c->locals.data[i].nvt > w->t.len)
        {
            c->locals.data[i].nvt = 0; // (given terms in a literal, which cannot assign them: none)
        }
    }
}

// ---- what a call reads of its callee
// ---------------------------------------------------------------

int view_type(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    return type_is_slice(ts, t) ||
           (type_kind(ts, t) == T_PTR && type_kind(ts, type_ref(ts, t)) == T_ARRAY);
}

int fn_has_self(Ck *c, Sym *fn)
{
    const Node *f = fn->decl ? fn_node(fn) : NULL;
    return f && f->kid[0] && ck_tok_is(mod_at(c->ms, fn->unit), f->kid[0]->tok, "self");
}

// The token a call is shown at: its function's name (`escreve` in `u.escreve(q)`), not its '('.
uint32_t pw_call_tok(const Node *call)
{
    const Node *cn = call->Call.callee;
    return cn->kind == AST_Ident || cn->kind == AST_Selector ? cn->tok : call->tok;
}

// fn's parameter `bit` as written: NULL for a bare `self`, or past the 29th (they share a bit).
const Node *pw_param_node(Ck *c, Sym *fn, uint32_t bit)
{
    if (!fn->decl || bit == PW_GLOBAL || bit == pw_bit(29))
    {
        return NULL;
    }
    if (bit == PW_SELF)
    {
        const Node *first = fn_node(fn)->kid[0];
        return first && first->Param.type ? first : NULL;
    }
    int i = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next, i++)
    {
        if (pw_bit(i) == bit)
        {
            return p;
        }
    }
    return NULL;
}

const char *pw_param_name(Ck *c, Sym *fn, uint32_t bit)
{
    if (bit == PW_SELF)
    {
        return "self";
    }
    Mod *home = mod_at(c->ms, fn->unit);
    int i = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next, i++)
    {
        if (pw_bit(i) == bit)
        {
            return ck_text(home, p->tok);
        }
    }
    return "?";
}
