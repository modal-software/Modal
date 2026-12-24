// forks.c (v3): what a function writes through its parameters (study G1), over the call graph.
//
// The branches of a fork share what they are given: a branch reads it, never writes it. A function
// writes through a parameter when its body assigns to memory the caller sees through it: a field
// of `self` (given by reference), or an element or a field behind a pointer reached from it
// (`p[0] = v` with p: *[4]u8, `p.x = v` with p: *point). A parameter given by value (`p: point`,
// `b: [4]u8`) is the function's own copy: assigning to it writes nothing of the caller's. The
// module's variables are one more such parameter, given to every function.
//
// Each local has a key, and a key reaches the parameters its values reach: a local bound to an
// expression reaches what every name in it reaches, whatever the order of the statements (`r = p`
// after `r[0] = 1` counts), and a local bound some other way (an arm's value) reaches them all. At
// the end of a body its keys are closed, and its facts become the function's: the parameters it
// writes itself, and the calls that give a parameter on (written when the callee writes the one it
// is given as). forks_finish closes them over the calls, which are the graph of effects.c.
//
// The same facts say whether a reference to an immutable variable, given to a call, may be written
// through (R52, R73): `fill(&a)` with `a: T`, and `bump(pick(0, &a))`, where pick may give back
// the reference it is given (relays: the masks of views_finish.c).
#include "v3/sema/flow.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// A write of the thing itself; of a field declared mutable (`u32 k`), which is written whatever
// holds it is; and no write, but the reference is given to a parameter that asks for one that
// writes (`*holder h`): what is immutable has none to give.
enum
{
    PW_WHOLE,
    PW_FIELD,
    PW_ASKED
};
typedef struct
{
    uint32_t dst, src; // dst reaches what src reaches
} PwAlias;
typedef struct
{
    uint32_t key;
    Mod *m;
    uint32_t at;     // where (a token)
    uint32_t callee; // what key reaches is given to callee as its parameter `param`
    uint32_t param;
    int field; // what is given is in a field declared mutable (PwWrite)
} PwPass;
typedef struct
{
    uint32_t key;
    Mod *m;
    uint32_t at;
    uint8_t kind; // PW_WHOLE, or what makes it less than that
} PwWrite;
typedef struct
{
    uint32_t fn, bits;
    Mod *m;
    uint32_t at;
    uint8_t kind;
} PwOwn;
typedef struct
{
    uint32_t from, to, bits, param;
    Mod *m;
    uint32_t at;
    int field;
} PwEdge;
typedef struct
{
    Mod *m;
    uint32_t at, arg; // tokens
    uint32_t callee;
    uint32_t param; // 0: the call itself (what the callee does to the module)
} PwFork;
// `fill(&a)`: a reference to an immutable local given to a function.
typedef struct
{
    Mod *m;
    uint32_t name, callee, param;
    uint8_t how;
    uint8_t asks;   // the parameter is `*T p`: it asks for a reference that writes
    uint32_t pname; // the parameter's token (in the callee's module), 0: self
    Mod *pm;
} PwImm;
// `bump(pick(0, &w))`: a reference to an immutable given to a function whose result may be that
// very reference (R74). Where the result goes: to a parameter of `outer` (`outer` writes through
// it: an error) or to a place that keeps it or writes through it (outer 0: an error).
typedef struct
{
    Mod *m;
    uint32_t name;
    uint32_t outer, outerp;
    uint8_t how, ncond, asks, field;
    struct
    {
        uint32_t fn, param;
    } cond[6]; // the calls the reference goes through: each gives back what it is given
} PwRelay;

typedef struct Pw
{
    VEC(uint32_t) roots; // per key: the parameters it reaches (key 0: none)
    VEC(PwAlias) alias;
    VEC(PwPass) pass;
    VEC(PwWrite) write;
    VEC(PwOwn) own;
    VEC(PwEdge) edges;
    VEC(PwFork) forks;
    VEC(PwImm) imms;
    VEC(PwRelay) relays;
    int depth;         // the bodies being checked: facts are noted only inside one
    uint32_t *cl, *cw; // closed: the parameters each function writes (cw: but the mutable fields)
    uint32_t ncl;
    struct PwBody *cur; // the body being checked
} Pw;

static Pw *pw_of(Ck *c)
{
    if (!c->pw)
    {
        c->pw = REGION_ZNEW(CHECK, Pw, 1);
        VEC_PUSH(CHECK, &c->pw->roots, 0u); // key 0
    }
    return c->pw;
}

static TypeId type_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->type : T_NONE;
}

static Sym *ref_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->ref : NULL;
}

// Can a value of type t lead to memory of the caller's? A number, a bool or a []u8 cannot (a []u8
// is read only): giving one, or binding one, notes nothing.
static int pw_carries(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    switch (type_kind(ts, t))
    {
    case T_ARRAY:
    case T_SLICE:
        return pw_carries(c, type_ref(ts, t));
    case T_PTR:
    case T_STRUCT: // (a field may be a pointer)
    case T_FUNC:
    case T_NONE:
    case T_EXTERN:
    case T_MODULE:
    case T_TYPE:
        return 1;
    default:
        return 0;
    }
}

int pw_may_carry(Ck *c, TypeId t)
{
    return (t >= T__PRIM_COUNT || t == T_NONE || t == T_EXTERN || t == T_MODULE) &&
           pw_carries(c, t);
}

// ---- the keys of a body ----------------------------------------------------------------------

static uint32_t pw_key_of(Ck *c, uint32_t roots)
{
    Pw *p = pw_of(c);
    if (!p->depth)
    {
        return 0;
    }
    VEC_PUSH(CHECK, &p->roots, roots);
    return p->roots.len - 1;
}

uint32_t pw_new_key(Ck *c) // for a local just declared
{
    return pw_key_of(c, c->pw_all);
}

static void pw_add_alias(Ck *c, uint32_t dst, uint32_t src)
{
    if (dst && src && dst != src)
    {
        VEC_PUSH(CHECK, &pw_of(c)->alias, ((PwAlias){dst, src}));
    }
}

static uint32_t pw_self_key(Ck *c)
{
    return c->pw_self ? c->pw_self : (c->pw_self = pw_key_of(c, PW_SELF));
}
static uint32_t pw_global_key(Ck *c)
{
    return c->pw_global ? c->pw_global : (c->pw_global = pw_key_of(c, PW_GLOBAL));
}
static uint32_t pw_any_key(Ck *c)
{
    return c->pw_any ? c->pw_any : (c->pw_any = pw_key_of(c, ~0u));
}

typedef struct PwBody
{
    uint32_t mark[4]; // where its facts start
    uint32_t self, global, any, all;
    int fork;
    int inner;           // a literal inside a body: its facts are that body's, and also its own
    uint32_t params[29]; // (inner) the keys of its parameters
    int nparams;
    struct PwBody *outer;
} PwBody;

// A function's body starts. Its keys of self, of the module's variables and of a place reached
// some other way are made when first needed; a local bound some other way reaches every parameter
// (~0: the bits of parameters it does not have are never asked about). A literal inside a body
// (literal) keeps the body's keys: what it does is the body's too, since it may run where that one
// is called.
void *pw_body_begin(Ck *c, int literal)
{
    Pw *p = pw_of(c);
    PwBody *b = REGION_ZNEW(CHECK, PwBody, 1);
    b->mark[0] = p->roots.len, b->mark[1] = p->alias.len, b->mark[2] = p->pass.len,
    b->mark[3] = p->write.len;
    b->self = c->pw_self, b->global = c->pw_global, b->any = c->pw_any, b->all = c->pw_all;
    b->fork = c->pw_fork;
    b->inner = literal && p->depth;
    b->outer = p->cur;
    p->cur = b;
    if (!b->inner)
    {
        p->depth++;
        c->pw_all = ~0u;
        c->pw_self = c->pw_global = c->pw_any = 0;
        c->pw_fork = 0;
    }
    return b;
}

// A parameter's key reaches what it is given.
void pw_param(Ck *c, const Local *l, int param_at)
{
    Pw *p = pw_of(c);
    PwBody *b = p->cur;
    if (b && b->inner)
    {
        for (; b->nparams < param_at && b->nparams < 29; b->nparams++)
        {
            b->params[b->nparams] = 0; // (a pattern)
        }
        if (param_at < 29)
        {
            b->params[b->nparams++] = l->key;
        }
    }
    else if (l->key)
    {
        p->roots.data[l->key] = pw_bit(param_at);
    }
}

// The writes and the calls noted since b started are fn's, as the parameters roots says they reach.
static void pw_body_facts(Ck *c, const PwBody *b, uint32_t fn, const uint32_t *roots)
{
    Pw *p = pw_of(c);
    uint32_t own[3] = {0};
    for (uint32_t k = b->mark[3]; k < p->write.len; k++)
    {
        uint8_t kind = p->write.data[k].kind;
        uint32_t r = roots[p->write.data[k].key] & ~own[kind];
        if (r)
        {
            VEC_PUSH(CHECK, &p->own,
                     ((PwOwn){fn, r, p->write.data[k].m, p->write.data[k].at, kind}));
            checked_fact(c, 'O', fx_sym(c, fn), p->write.data[k].at, (uint64_t)r << 8 | kind);
            own[kind] |= r;
        }
    }
    for (uint32_t k = b->mark[2]; k < p->pass.len; k++)
    {
        const PwPass *pp = &p->pass.data[k];
        uint32_t r = roots[pp->key];
        int seen = 0; // the same parameters given to the same callee's same parameter: once (as
                      // the last few edges show it)
        for (uint32_t e = p->edges.len;
             e-- > 0 && e + 32 > p->edges.len && p->edges.data[e].from == fn && !seen;)
        {
            seen = p->edges.data[e].to == pp->callee && p->edges.data[e].param == pp->param &&
                   p->edges.data[e].bits == r && p->edges.data[e].field == pp->field;
        }
        if (r && !seen)
        {
            VEC_PUSH(CHECK, &p->edges,
                     ((PwEdge){fn, pp->callee, r, pp->param, pp->m, pp->at, pp->field}));
            checked_fact(c, 'E', fx_sym(c, fn), pp->at, (uint64_t)pp->param << 32 | r);
            checked_fact(c, 'E', fx_sym(c, pp->callee), 0, (uint64_t)pp->field);
        }
    }
}

// It ends: its keys are closed, and its facts are fn's.
void pw_body_end(Ck *c, void *body, Sym *fn)
{
    Pw *p = pw_of(c);
    const PwBody *b = body;
    p->cur = b->outer;
    if (b->inner) // what it does with its own parameters is also its own: a call gives it a
                  // reference
    {
        uint32_t *roots = REGION_ZNEW(CHECK, uint32_t, p->roots.len + 1);
        for (uint32_t k = b->mark[0]; k < p->roots.len; k++)
        {
            roots[k] = p->roots.data[k] == ~0u ? ~0u : 0; // bound some other way: any of them
        }
        if (c->pw_any)
        {
            roots[c->pw_any] = ~0u;
        }
        for (int i = 0; i < b->nparams; i++)
        {
            if (b->params[i])
            {
                roots[b->params[i]] = pw_bit(i);
            }
        }
        for (int changed = 1; changed;)
        {
            changed = 0;
            for (uint32_t k = b->mark[1]; k < p->alias.len; k++)
            {
                uint32_t r = roots[p->alias.data[k].dst] | roots[p->alias.data[k].src];
                if (r != roots[p->alias.data[k].dst])
                {
                    roots[p->alias.data[k].dst] = r;
                    changed = 1;
                }
            }
        }
        if (fn)
        {
            pw_body_facts(c, b, fx_num(c, fn), roots);
        }
        return;
    }
    // Keys are made in the order of the text, and a value mostly names what was bound before it:
    // one pass in order closes them, and a second finds nothing new (an assignment to a local
    // declared earlier can take one more).
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (uint32_t k = b->mark[1]; k < p->alias.len; k++)
        {
            uint32_t r = p->roots.data[p->alias.data[k].dst] | p->roots.data[p->alias.data[k].src];
            if (r != p->roots.data[p->alias.data[k].dst])
            {
                p->roots.data[p->alias.data[k].dst] = r;
                changed = 1;
            }
        }
    }
    if (fn)
    {
        pw_body_facts(c, b, fx_num(c, fn), p->roots.data);
    }
    p->roots.len = b->mark[0];
    p->alias.len = b->mark[1];
    p->pass.len = b->mark[2];
    p->write.len = b->mark[3];
    p->depth--;
    c->pw_self = b->self;
    c->pw_global = b->global;
    c->pw_any = b->any;
    c->pw_all = b->all;
    c->pw_fork = b->fork;
}

// ---- what a job's body wrote and gave, joined to the program's (effects.c: fx_put) -----------

struct PwLog
{
    const PwOwn *own;
    const PwEdge *edges;
    const PwFork *forks;
    const PwImm *imms;
    const PwRelay *relays;
    uint32_t nown, nedges, nforks, nimms, nrelays;
};

const PwLog *pw_take(Ck *c, uint32_t *n)
{
    const Pw *p = pw_of(c);
    if (!(p->own.len | p->edges.len | p->forks.len | p->imms.len | p->relays.len))
    {
        return NULL;
    }
    PwLog *l = REGION_NEW(CHECK, PwLog, 1);
    *l = (PwLog){.nown = p->own.len, .nedges = p->edges.len, .nforks = p->forks.len,
                 .nimms = p->imms.len, .nrelays = p->relays.len};
    l->own = VEC_COPY(CHECK, &p->own);
    l->edges = VEC_COPY(CHECK, &p->edges);
    l->forks = VEC_COPY(CHECK, &p->forks);
    l->imms = VEC_COPY(CHECK, &p->imms);
    l->relays = VEC_COPY(CHECK, &p->relays);
    n[AT_OWN] = l->nown, n[AT_PW_EDGES] = l->nedges, n[AT_FORKS] = l->nforks, n[AT_IMMS] = l->nimms;
    n[AT_RELAYS] = l->nrelays;
    return l;
}

void pw_drop(Ck *c)
{
    Pw *p = pw_of(c);
    p->roots.len = 1; // (key 0)
    p->alias.len = p->pass.len = p->write.len = 0;
    p->own.len = p->edges.len = p->forks.len = p->imms.len = p->relays.len = 0;
    p->depth = 0; // (a body given up half way)
    p->cur = NULL;
}

void pw_room(Ck *c, uint32_t *n)
{
    Pw *p = pw_of(c);
    ROOM(&p->own, n[AT_OWN]);
    ROOM(&p->edges, n[AT_PW_EDGES]);
    ROOM(&p->forks, n[AT_FORKS]);
    ROOM(&p->imms, n[AT_IMMS]);
    ROOM(&p->relays, n[AT_RELAYS]);
}

void pw_counts(const PwLog *l, uint32_t *n)
{
    n[AT_OWN] = l ? l->nown : 0, n[AT_PW_EDGES] = l ? l->nedges : 0, n[AT_FORKS] = l ? l->nforks : 0;
    n[AT_IMMS] = l ? l->nimms : 0, n[AT_RELAYS] = l ? l->nrelays : 0;
}

void pw_lists(Ck *c, Lists *l)
{
    Pw *p = pw_of(c);
    l->at[AT_OWN] = LISTED(&p->own);
    l->at[AT_PW_EDGES] = LISTED(&p->edges);
    l->at[AT_FORKS] = LISTED(&p->forks);
    l->at[AT_IMMS] = LISTED(&p->imms);
    l->at[AT_RELAYS] = LISTED(&p->relays);
}

int pw_log_same(const PwLog *a, const uint32_t *anum, const PwLog *b, const uint32_t *bnum)
{
    static const PwLog none;
    a = a ? a : &none, b = b ? b : &none;
    int same = a->nown == b->nown && a->nedges == b->nedges &&
               !(a->nforks | b->nforks | a->nimms | b->nimms | a->nrelays | b->nrelays);
    for (uint32_t i = 0; same && i < a->nown; i++)
    {
        const PwOwn *x = &a->own[i], *y = &b->own[i];
        same = anum[x->fn] == bnum[y->fn] && x->kind == y->kind && x->bits == y->bits;
    }
    for (uint32_t i = 0; same && i < a->nedges; i++)
    {
        const PwEdge *x = &a->edges[i], *y = &b->edges[i];
        same = anum[x->from] == bnum[y->from] && anum[x->to] == bnum[y->to] && x->param == y->param &&
               x->bits == y->bits && x->field == y->field;
    }
    return same;
}

void pw_put(const Ck *c, const PwLog *l, const uint32_t *num, const uint32_t *at)
{
    if (!l)
    {
        return;
    }
    const Pw *p = c->pw;
    for (uint32_t i = 0; i < l->nown; i++)
    {
        PwOwn o = l->own[i];
        o.fn = num[o.fn];
        p->own.data[at[AT_OWN] + i] = o;
    }
    for (uint32_t i = 0; i < l->nedges; i++)
    {
        PwEdge e = l->edges[i];
        e.from = num[e.from], e.to = num[e.to];
        p->edges.data[at[AT_PW_EDGES] + i] = e;
    }
    for (uint32_t i = 0; i < l->nforks; i++)
    {
        PwFork f = l->forks[i];
        f.callee = num[f.callee];
        p->forks.data[at[AT_FORKS] + i] = f;
    }
    for (uint32_t i = 0; i < l->nimms; i++)
    {
        PwImm m = l->imms[i];
        m.callee = num[m.callee];
        p->imms.data[at[AT_IMMS] + i] = m;
    }
    for (uint32_t i = 0; i < l->nrelays; i++)
    {
        PwRelay r = l->relays[i];
        r.outer = r.outer ? num[r.outer - 1] + 1 : 0;
        for (uint32_t k = 0; k < r.ncond; k++)
        {
            r.cond[k].fn = num[r.cond[k].fn];
        }
        p->relays.data[at[AT_RELAYS] + i] = r;
    }
}

// ---- the names an expression reaches ---------------------------------------------------------

static int pw_global_var(Ck *c, const Node *id) // a name of a module variable (or a device)
{
    const Sym *s = ref_at(c, id);
    return s && (s->kind == SYM_FIELD || s->kind == SYM_CONST) && !s->owner &&
           (s->flags & SYM_F_MUT);
}

typedef struct
{
    uint32_t keys[16];
    int n, any; // any: it names a local, self or a module variable
    Ck *c;
} PwNames;

static void pw_names_add(PwNames *out, uint32_t key)
{
    out->any = 1;
    for (int i = 0; i < out->n; i++)
    {
        if (out->keys[i] == key)
        {
            return;
        }
    }
    if (key && out->n < 16)
    {
        out->keys[out->n++] = key;
    }
    else if (key)
    {
        out->keys[15] = pw_any_key(out->c); // more names than kept: what any of them may reach
    }
}

static unsigned names_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    PwNames *out = ctx;
    Ck *c = out->c;
    if (n->kind != AST_Ident)
    {
        return 0;
    }
    if (is_self_node(c, n) && c->has_self)
    {
        pw_names_add(out, c->owner ? pw_self_key(c)
                                   : pw_global_key(c)); // a module's self: its variables
        return 0;
    }
    Local *l = local_named(c, n);
    if (l)
    {
        pw_names_add(out, l->key);
    }
    else if (pw_global_var(c, n))
    {
        pw_names_add(out, pw_global_key(c));
    }
    return 0;
}

// The locals, self and module variables named anywhere in e.
static void pw_names(Ck *c, const Node *e, PwNames *out)
{
    out->c = c;
    ast_walk(e, names_visit, out);
}

// `x := v`, `T x = v`: the local bound at tok reaches what v names, and nothing else.
void pw_bind(Ck *c, uint32_t tok, const Node *value)
{
    Pw *p = pw_of(c);
    for (int i = (int)c->locals.len - 1; p->depth && i >= 0 && i >= (int)c->locals.len - 2; i--)
    {
        Local *l = &c->locals.data[i];
        if (l->tok != tok || !l->key)
        {
            continue;
        }
        uint32_t key = l->key;
        p->roots.data[key] = 0;
        PwNames names = {{0}, 0, 0, c};
        if (value && pw_carries(c, l->type))
        {
            pw_names(c, value, &names);
        }
        for (int k = 0; k < names.n; k++)
        {
            pw_add_alias(c, key, names.keys[k]);
        }
        return;
    }
}

// What expr gives is in a field declared mutable: `&h.inner`, or `h.inner` as a method's receiver.
static int in_mutable_field(Ck *c, const Node *place)
{
    return place_field(c, place) == 1;
}

static int gives_mutable_field(Ck *c, const Node *expr)
{
    while (expr->kind == AST_ParenGroup)
    {
        expr = expr->ParenGroup.expr;
    }
    if (expr->kind == AST_UnaryOp && ck_tok(c->m, expr->tok)->kind == TOK_AMP)
    {
        return in_mutable_field(c, expr->UnaryOp.operand);
    }
    return expr->kind == AST_Selector && type_kind(&c->ts, type_at(c, expr)) == T_STRUCT &&
           in_mutable_field(c, expr);
}

// `target = value`: a write through what target's root reaches when the path to the place goes
// through a pointer or self, or when the root is a module variable; otherwise the root (a local of
// its own) reaches what value names.
void pw_assign(Ck *c, const Node *target, const Node *value, uint32_t tok)
{
    Pw *p = pw_of(c);
    int through = 0;
    uint32_t key = 0;
    for (const Node *t = target;;)
    {
        if (t->kind == AST_Index || t->kind == AST_Selector)
        {
            const Node *of = t->kind == AST_Index ? t->Index.target : t->Selector.target;
            through |= type_kind(&c->ts, type_at(c, of)) == T_PTR;
            t = of;
            continue;
        }
        if (t->kind == AST_UnaryOp && ck_tok(c->m, t->tok)->kind == TOK_STAR) // `*p = v`
        {
            through = 1;
            t = t->UnaryOp.operand;
            continue;
        }
        if (t->kind == AST_Ident && is_self_node(c, t) && c->has_self)
        {
            key = c->owner ? pw_self_key(c) : pw_global_key(c);
            through |= t != target; // a field of self: the caller's
        }
        else if (t->kind == AST_Ident && local_named(c, t))
        {
            const Local *l = local_named(c, t);
            key = through || pw_carries(c, l->type) ? l->key
                                                    : 0; // a number of its own: nothing to note
        }
        else if (t->kind == AST_Ident && pw_global_var(c, t))
        {
            key = pw_global_key(c);
            through = 1; // a module variable is everyone's
        }
        else if (t->kind != AST_Ident)
        {
            key = pw_any_key(c); // a place reached some other way (`f().x = v`)
            through = 1;
        }
        break;
    }
    if (!p->depth || !key)
    {
        return;
    }
    if (through)
    {
        VEC_PUSH(CHECK, &p->write,
                 ((PwWrite){key, c->m, tok, in_mutable_field(c, target) ? PW_FIELD : PW_WHOLE}));
        return;
    }
    PwNames names = {{0}, 0, 0, c};
    pw_names(c, value, &names);
    for (int k = 0; k < names.n; k++)
    {
        pw_add_alias(c, key, names.keys[k]);
    }
}

// ---- a call gives what it names to a callee's parameters --------------------------------------

// `*holder h`: the parameter asks for a reference that writes, whatever the body does with it. An
// immutable variable has none to give (the owner, 2026-12-15). `h: *holder` asks for one to read,
// and to write the fields declared mutable.
static int pw_param_asks(Ck *c, Sym *fn, uint32_t param)
{
    const Node *p = pw_param_node(c, fn, param);
    return p && (p->flags & AST_F_MUT) && p->Param.type && p->Param.type->kind == AST_TypePtr;
}

static void pw_imm_add(Ck *c, const Node *ident, Sym *fn, uint32_t param, int how)
{
    const Node *pn = pw_param_node(c, fn, param);
    VEC_PUSH(
        CHECK, &pw_of(c)->imms,
        ((PwImm){c->m, ident->tok, fx_num(c, fn), param, (uint8_t)how,
                 (uint8_t)pw_param_asks(c, fn, param), pn ? pn->tok : 0, mod_at(c->ms, fn->unit)}));
    checked_fact(c, 'I', fn, ident->tok, (uint64_t)param << 32 | (uint32_t)how << 1 | (uint32_t)pw_param_asks(c, fn, param));
}

static void relay_walk(Ck *c, const Node *expr, uint32_t outer, uint32_t outerp,
                       const uint32_t (*conds)[2], int nconds);

// The value of call (through parentheses and arms) is given to a parameter of outer, or kept
// (outer 0): each `&w` of an immutable given to it, in a place the callee may return, is held to
// where the result goes.
void relay_note(Ck *c, const Node *expr, Sym *outer, uint32_t outerp)
{
    relay_walk(c, expr, outer ? fx_num(c, outer) + 1 : 0, outerp, NULL, 0);
}

static void relay_walk(Ck *c, const Node *expr, uint32_t outer, uint32_t outerp,
                       const uint32_t (*conds)[2], int nconds)
{
    Pw *p = pw_of(c);
    while (expr->kind == AST_ParenGroup)
    {
        expr = expr->ParenGroup.expr;
    }
    if (expr->kind == AST_Match)
    {
        for (const Node *arm = expr->Match.arms; arm; arm = arm->next)
        {
            if (!is_statement(arm->Arm.result))
            {
                relay_walk(c, arm->Arm.result, outer, outerp, conds, nconds);
            }
        }
        return;
    }
    if (expr->kind != AST_Call)
    {
        return;
    }
    Sym *fn = ref_at(c, expr);
    if (!fn || fn->kind != SYM_METHOD)
    {
        return;
    }
    int contexts = 0;
    for (const Node *q = fn_params(c, fn); q; q = q->next)
    {
        contexts += (q->flags & AST_F_CONTEXT) != 0;
    }
    int j = 0;
    for (const Node *a = expr->Call.args; a; a = a->next, j++)
    {
        uint32_t next[6][2];
        int nn = nconds < 5
                     ? nconds
                     : 5; // (past the list's end a call's condition is left out: more refused)
        for (int m = 0; m < nn; m++)
        {
            next[m][0] = conds[m][0];
            next[m][1] = conds[m][1];
        }
        next[nn][0] = fx_num(c, fn);
        next[nn][1] = contexts ? ~0u : pw_bit(j);
        nn++;
        const Node *an = a;
        while (an->kind == AST_ParenGroup)
        {
            an = an->ParenGroup.expr;
        }
        if (an->kind == AST_Call || an->kind == AST_Match)
        {
            relay_walk(c, a, outer, outerp, (const uint32_t (*)[2])next, nn);
            continue;
        }
        const Node *ident = NULL;
        int how = an->kind == AST_UnaryOp && ck_tok(c->m, an->tok)->kind == TOK_AMP
                      ? immutable_root(c, an->UnaryOp.operand, &ident)
                      : 0;
        if (how)
        {
            PwRelay r = {c->m,
                         ident->tok,
                         outer,
                         outerp,
                         (uint8_t)how,
                         (uint8_t)nn,
                         (uint8_t)(outer && pw_param_asks(c, fx_sym(c, outer - 1), outerp)),
                         0,
                         {{0, 0}}};
            for (int m = 0; m < nn; m++)
            {
                r.cond[m].fn = next[m][0];
                r.cond[m].param = next[m][1];
            }
            VEC_PUSH(CHECK, &p->relays, r);
            c->relays_pending = 1;
            checked_fact(c, 'R', outer ? fx_sym(c, outer - 1) : NULL, r.name, (uint64_t)outerp << 16 | r.how << 8 | r.asks);
            for (int m = 0; m < nn; m++)
            {
                checked_fact(c, 'R', fx_sym(c, r.cond[m].fn), 0, r.cond[m].param);
            }
        }
    }
}

// The relays noted since first are written through a place: `pick(0, &w).k = 9`.
uint32_t pw_relay_mark(Ck *c)
{
    return pw_of(c)->relays.len;
}

void pw_relay_field(Ck *c, uint32_t first, const Node *target)
{
    Pw *p = pw_of(c);
    for (uint32_t k = first; k < p->relays.len; k++)
    {
        p->relays.data[k].field = (uint8_t)in_mutable_field(c, target);
    }
}

// `&a` of an immutable, given to fn's parameter `param` (through the arms of a match:
// `f(if k { 0: &a, _: &b })`).
static void pw_imm_note(Ck *c, const Node *expr, Sym *fn, uint32_t param)
{
    while (expr->kind == AST_ParenGroup)
    {
        expr = expr->ParenGroup.expr;
    }
    if (expr->kind == AST_Match)
    {
        for (const Node *arm = expr->Match.arms; arm; arm = arm->next)
        {
            if (!is_statement(arm->Arm.result))
            {
                pw_imm_note(c, arm->Arm.result, fn, param);
            }
        }
        return;
    }
    if (expr->kind == AST_Call)
    {
        relay_note(c, expr, fn, param); // `bump(pick(0, &a))`
        return;
    }
    const Node *ident = NULL;
    int how = expr->kind == AST_UnaryOp && ck_tok(c->m, expr->tok)->kind == TOK_AMP
                  ? immutable_root(c, expr->UnaryOp.operand, &ident)
                  : 0;
    if (how) // `fill(&a)` with a type-last: an error if fill writes through it (forks_finish)
    {
        pw_imm_add(c, ident, fn, param, how);
    }
}

// What expr names is given to fn as its parameter `param`, at call.
void pw_pass_expr(Ck *c, const Node *expr, Sym *fn, uint32_t param, uint32_t call_tok)
{
    Pw *p = pw_of(c);
    pw_imm_note(c, expr, fn, param);
    if ((!p->depth && !c->pw_fork) || (param != PW_SELF && !pw_may_carry(c, type_at(c, expr))))
    {
        return; // (a number given leads nowhere)
    }
    PwNames names = {{0}, 0, 0, c};
    pw_names(c, expr, &names);
    uint32_t callee = fx_num(c, fn);
    int asked = p->depth && names.n && type_kind(&c->ts, type_at(c, expr)) == T_PTR &&
                !gives_mutable_field(c, expr) && pw_param_asks(c, fn, param);
    for (int k = 0; p->depth && k < names.n; k++)
    {
        if (asked) // `set(h)` with set(*holder h): h is asked for a reference that writes
        {
            VEC_PUSH(CHECK, &p->write, ((PwWrite){names.keys[k], c->m, call_tok, PW_ASKED}));
        }
        VEC_PUSH(
            CHECK, &p->pass,
            ((PwPass){names.keys[k], c->m, call_tok, callee, param, gives_mutable_field(c, expr)}));
    }
    if (c->pw_fork && names.any)
    {
        VEC_PUSH(CHECK, &p->forks, ((PwFork){c->m, call_tok, expr->tok, callee, param}));
        checked_fact(c, 'F', fx_sym(c, callee), expr->tok, param);
    }
}

// A system call's arguments: the system may write at every address it is given, so a reference
// passed is a write through what it points to (G1).
void pw_sys_args(Ck *c, const Node *args, uint32_t at)
{
    Pw *p = pw_of(c);
    for (const Node *a = args; a && p->depth; a = a->next)
    {
        if (type_kind(&c->ts, type_at(c, a)) != T_PTR)
        {
            continue;
        }
        PwNames names = {{0}, 0, 0, c};
        pw_names(c, a, &names);
        for (int k = 0; k < names.n; k++)
        {
            VEC_PUSH(CHECK, &p->write,
                     ((PwWrite){names.keys[k], c->m, at,
                                gives_mutable_field(c, a) ? PW_FIELD : PW_WHOLE}));
        }
    }
}

// A call to fn: its receiver and each argument are given as its parameters; in a branch of a fork,
// the call itself is held to what it does to the module (forks_finish).
void pw_call(Ck *c, const Node *call, Sym *fn)
{
    Pw *p = pw_of(c);
    if (!fn || fn->kind != SYM_METHOD)
    {
        return;
    }
    const Node *cn = call->Call.callee;
    {
        // `v.set(3)` is `set(&v, 3)`: with v immutable, an error if set writes through self (R73)
        const Node *ident = NULL;
        TypeId rt = cn->kind == AST_Selector ? type_at(c, cn->Selector.target) : T_NONE;
        int how = cn->kind == AST_Selector && fn_has_self(c, fn) && struct_of(c, rt) &&
                          type_kind(&c->ts, rt) != T_PTR
                      ? immutable_root(c, cn->Selector.target, &ident)
                      : 0;
        Sym *root = how == 5 ? ref_at(c, ident) : NULL;
        if (root && root->decl && (root->decl->flags & AST_F_PLACED))
        {
            how = 0; // a device at its address is written by its methods: that is what it is for
        }
        if (how)
        {
            pw_imm_add(c, ident, fn, PW_SELF, how);
        }
    }
    if (!p->depth && !c->pw_fork)
    {
        return;
    }
    uint32_t at = pw_call_tok(call);
    if (c->pw_fork)
    {
        VEC_PUSH(CHECK, &p->forks, ((PwFork){c->m, at, at, fx_num(c, fn), 0}));
        checked_fact(c, 'F', fn, at, 0);
    }
    if ((cn->kind == AST_Selector || c->has_self) && fn_has_self(c, fn))
    {
        if (cn->kind == AST_Selector && struct_of(c, type_at(c, cn->Selector.target)))
        {
            pw_pass_expr(c, cn->Selector.target, fn, PW_SELF, at); // `v.grow(4)`
        }
        else if (c->has_self && c->owner && p->depth)
        {
            VEC_PUSH(CHECK, &p->pass,
                     ((PwPass){pw_self_key(c), c->m, at, fx_num(c, fn), PW_SELF,
                               0})); // a bare member name
        }
    }
    int j = 0;
    for (const Node *a = call->Call.args; a; a = a->next, j++)
    {
        pw_pass_expr(c, a, fn, pw_bit(j), at);
    }
}

// ---- the end ------------------------------------------------------------------------------------

// The facts closed over the calls: a function writes what it gives a callee that writes it, and
// the module's variables when anything it calls writes them.
static void pw_close(Ck *c)
{
    Pw *p = pw_of(c);
    uint32_t n = p->ncl = fx_count(c);
    p->cl = REGION_ZNEW(CHECK, uint32_t, n + 1);
    p->cw = REGION_ZNEW(CHECK, uint32_t, n + 1);
    for (uint32_t k = 0; k < p->own.len; k++)
    {
        const PwOwn *o = &p->own.data[k];
        p->cl[o->fn] |= o->kind == PW_ASKED ? 0 : o->bits;
        p->cw[o->fn] |= o->kind == PW_FIELD ? 0 : o->bits;
    }
    for (uint32_t f = 0; f < n; f++)
    {
        if (!fx_checked(c, f)) // not checked: it may write anything it is given
        {
            p->cl[f] = p->cw[f] = ~0u;
        }
    }
    uint32_t ne;
    const FxEdge *calls = fx_edges(c, &ne);
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (uint32_t e = 0; e < p->edges.len; e++)
        {
            const PwEdge *pe = &p->edges.data[e];
            if ((p->cl[pe->to] & pe->param) && (p->cl[pe->from] | pe->bits) != p->cl[pe->from])
            {
                p->cl[pe->from] |= pe->bits;
                changed = 1;
            }
            if (!pe->field && (p->cw[pe->to] & pe->param) &&
                (p->cw[pe->from] | pe->bits) != p->cw[pe->from])
            {
                p->cw[pe->from] |= pe->bits;
                changed = 1;
            }
        }
        for (uint32_t e = 0; e < ne; e++)
        {
            if ((calls[e].flags & EE_CALLS) && (p->cl[calls[e].to] & PW_GLOBAL) &&
                !(p->cl[calls[e].from] & PW_GLOBAL))
            {
                p->cl[calls[e].from] |= PW_GLOBAL;
                changed = 1;
            }
        }
    }
}

// Does fn write through `param` what an immutable of `how` (immutable_root's) does not let it?
static int pw_writes_immutable(Pw *p, uint32_t fn, uint32_t param, int how)
{
    return fn < p->ncl && ((how == 4 || how == 5 ? p->cl : p->cw)[fn] & param) != 0;
}

static const char *base_name(const Mod *m)
{
    const char *b = strrchr(m->unit.path, '/');
    return b ? b + 1 : m->unit.path;
}

static int line_of(const Mod *m, uint32_t tok)
{
    uint32_t line, col;
    diag_position(m->file, ck_tok(m, tok)->start, &line, &col);
    return (int)line;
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

// Where fn writes through `bit`: its own write, or one of a function it gives it to ("through
// 'g'"). A walk over (function, parameter): only an error needs it.
static const char *pw_source(Ck *c, uint32_t fn, uint32_t bit, int whole)
{
    Pw *p = pw_of(c);
    const uint32_t *writes = whole ? p->cw : p->cl; // whole: but for the fields declared mutable
    enum
    {
        MAX_STATES = 256
    };
    uint32_t fns[MAX_STATES], first[MAX_STATES], bits[MAX_STATES];
    int n = 0;
    fns[n] = fn, bits[n] = bit, first[n++] = 0;
    uint32_t ne;
    const FxEdge *calls = fx_edges(c, &ne);
    for (int at = 0; at < n; at++)
    {
        for (uint32_t k = 0; k < p->own.len; k++)
        {
            const PwOwn *o = &p->own.data[k];
            if (o->fn == fns[at] && (o->bits & bits[at]) &&
                o->kind != (whole ? PW_FIELD : PW_ASKED))
            {
                if (first[at])
                {
                    const Sym *f = fx_sym(c, first[at] - 1);
                    return fmt("through '%.*s', %s:%d", (int)f->len, f->name, base_name(o->m),
                               line_of(o->m, o->at));
                }
                return fmt("%s:%d", base_name(o->m), line_of(o->m, o->at));
            }
        }
        for (uint32_t e = 0; e < p->edges.len + ne && n < MAX_STATES; e++)
        {
            int own = e < p->edges.len;
            uint32_t from = own ? p->edges.data[e].from : calls[e - p->edges.len].from;
            uint32_t to = own ? p->edges.data[e].to : calls[e - p->edges.len].to;
            uint32_t param = own ? p->edges.data[e].param : PW_GLOBAL;
            int gives =
                own ? (p->edges.data[e].bits & bits[at]) != 0 && !(whole && p->edges.data[e].field)
                    : bits[at] == PW_GLOBAL && (calls[e - p->edges.len].flags & EE_CALLS);
            if (from != fns[at] || !gives || !(writes[to] & param))
            {
                continue;
            }
            int was = 0;
            for (int k = 0; k < n && !was; k++)
            {
                was = fns[k] == to && bits[k] == param;
            }
            if (!was)
            {
                fns[n] = to, bits[n] = param, first[n] = first[at] ? first[at] : to + 1;
                n++;
            }
        }
    }
    return "it was not checked here";
}

static const char *fn_name_of(Ck *c, uint32_t fn)
{
    const Sym *f = fx_sym(c, fn);
    return ck_text_n(f->name, f->len);
}

// Once every body is checked: no branch of a fork writes what the branches share (study G1). A
// branch is given the fork's value, and the module's variables are everyone's.
static void forks_report(Ck *c)
{
    Pw *p = pw_of(c);
    Mod *saved = c->m;
    for (uint32_t k = 0; k < p->forks.len; k++)
    {
        const PwFork *f = &p->forks.data[k];
        int dup = 0; // a body checked twice: its fork once
        for (uint32_t j = 0; j < k && !dup; j++)
        {
            const PwFork *o = &p->forks.data[j];
            dup = o->m == f->m && o->at == f->at && o->param == f->param && o->callee == f->callee;
        }
        if (dup)
        {
            continue;
        }
        c->m = f->m;
        const char *name = fn_name_of(c, f->callee);
        if (f->param && (p->cl[f->callee] & f->param))
        {
            Sym *callee = fx_sym(c, f->callee);
            ck_error(c, DIAG_FORK_PARAM_WRITTEN, f->at, name, ck_text(f->m, f->arg),
                     pw_param_name(c, callee, f->param), pw_source(c, f->callee, f->param, 0));
        }
        else if (!f->param && (p->cl[f->callee] & PW_GLOBAL))
        {
            ck_error(c, DIAG_FORK_GLOBAL_WRITTEN, f->at, name,
                     pw_source(c, f->callee, PW_GLOBAL, 0), NULL, NULL);
        }
        else if (!f->param && fx_kinds(c, fx_sym(c, f->callee)) > 0 &&
                 (fx_kinds(c, fx_sym(c, f->callee)) & (FX_DEVICE | FX_SYSTEM)))
        {
            Sym *callee = fx_sym(c, f->callee);
            int device = (fx_kinds(c, callee) & FX_DEVICE) != 0;
            const char *why = fx_reason(c, callee, device ? FX_DEVICE : FX_SYSTEM);
            const char *said = device ? "a device register, " : "a system call, "; // (its start)
            ck_error(c, device ? DIAG_FORK_DEVICE_CALL : DIAG_FORK_SYSTEM_CALL, f->at, name,
                     !strncmp(why, said, strlen(said)) ? why + strlen(said) : why, NULL, NULL);
        }
    }
    c->m = saved;
}

// Each reference to an immutable local given to a function that writes through it is an error.
static void imms_report(Ck *c)
{
    Pw *p = pw_of(c);
    Mod *saved = c->m;
    for (uint32_t k = 0; k < p->imms.len; k++)
    {
        const PwImm *f = &p->imms.data[k];
        int writes = pw_writes_immutable(p, f->callee, f->param, f->how);
        int dup = 0; // a body checked twice: once (asked only of what is reported)
        for (uint32_t j = 0; (writes || f->asks) && j < k && !dup; j++)
        {
            dup = p->imms.data[j].m == f->m && p->imms.data[j].name == f->name &&
                  p->imms.data[j].callee == f->callee;
        }
        if (dup || (!writes && !f->asks))
        {
            continue;
        }
        c->m = f->m;
        const char *ns = ck_text(f->m, f->name), *name = fn_name_of(c, f->callee);
        Sym *callee = fx_sym(c, f->callee);
        const char *param = f->pname              ? ck_text(f->pm, f->pname)
                            : f->param == PW_SELF ? "self"
                                                  : pw_param_name(c, callee, f->param);
        const char *scope = f->how == 3   ? "parameter "
                            : f->how == 2 ? "local "
                            : f->how == 6 ? "field "
                            : f->how >= 4 ? "module variable "
                                          : "";
        const char *fix = f->how == 1 || f->how == 4 || f->how == 5
                              ? fmt("declare it type-first, `T %s = ...`", ns)
                              : fmt("declare it type-first, `T %s`", ns);
        const char *said = f->how == 1 || f->how == 4 ? fmt("bound with `%s := ...`", ns)
                                                      : fmt("declared `%s: T`", ns);
        if (!writes)
        {
            ck_error(c, DIAG_IMM_ASKED, f->name, fmt("%s'%s' is immutable (%s)", scope, ns, said),
                     fmt("'%s' asks for a reference that writes (its parameter '%s' is type-first, "
                         "`*T %s`)",
                         name, param, param),
                     fix, param);
            continue;
        }
        ck_error(c, DIAG_IMM_WRITTEN, f->name, fmt("%s'%s' is immutable (%s)", scope, ns, said),
                 fmt("'%s' writes through the reference (its parameter '%s', %s)", name, param,
                     pw_source(c, f->callee, f->param, f->how != 4 && f->how != 5)),
                 fix, NULL);
    }
    p->imms.len = 0;
    c->m = saved;
}

void forks_finish(Ck *c)
{
    Pw *p = pw_of(c);
    if (!p->forks.len && !p->imms.len && !p->relays.len)
    {
        return;
    }
    pw_close(c);
    forks_report(c);
    imms_report(c);
    p->forks.len = 0;
}

// After the masks are closed: a relayed reference is an error when the callee may return the
// parameter it was given as, and the result is kept or written through (outer 0) or given to a
// parameter outer writes.
void relays_finish(Ck *c)
{
    Pw *p = pw_of(c);
    Vw *w = vw_of(c);
    Mod *saved = c->m;
    uint32_t nreported = 0;
    for (uint32_t k = 0; k < p->relays.len; k++)
    {
        PwRelay *r = &p->relays.data[k];
        int skip = r->outer ? !r->asks && !pw_writes_immutable(p, r->outer - 1, r->outerp, r->how)
                            : r->field && r->how != 4 && r->how != 5;
        for (int m = 0; m < r->ncond && !skip; m++)
        {
            skip = r->cond[m].fn >= w->nfn || !(w->mask[r->cond[m].fn] & r->cond[m].param);
            if (!skip && w->unknown[r->cond[m].fn])
            {
                ck_note_out(c, OUT_VIEWS); // a function whose body is not checked here
                skip = 1;
            }
        }
        for (uint32_t m = 0; m < nreported && !skip; m++) // (a body checked twice, a name once)
        {
            skip = p->relays.data[m].m == r->m && p->relays.data[m].name == r->name;
        }
        if (skip)
        {
            continue;
        }
        p->relays.data[nreported++] = *r; // (the reported ones, first)
        c->m = r->m;
        ck_error(c, DIAG_IMM_RELAY, r->name, ck_text(r->m, r->name),
                 r->how == 1 || r->how == 4 ? "bound with `:=`" : "declared name-first, `x: T`",
                 fn_name_of(c, r->cond[r->ncond - 1].fn), NULL);
    }
    p->relays.len = 0;
    c->relays_pending = 0;
    c->m = saved;
}
