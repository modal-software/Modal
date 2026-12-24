// inferred.c (v3): inferred results, the type of a function that nobody wrote: `twice := (k: u64): k * 2`.
//
// The type is that of the expression, so when the expression names another of these functions it depends
// on the type of that one. When such a chain comes back to where it began, the type depends on itself:
// one of them has to have it written (docs/tear-study.md §7, decided by the owner). A function whose type is
// written ends the chain, as its type is read from its declaration.
//
// The rule is of what is written: which of these functions each one names, whatever is done with the
// name. So it does not depend on the order of the functions, of the files or of the jobs, and it is known
// before any body is checked. A method is named when what is before the dot says its type, `self.more(k)`.
// When it does not (`x := make()`, `x.more(k)`) every method of that name may be the one: that is no
// circle, but it has a say in who is checked first, and the call itself says when that was not enough. The bodies of a circle are checked all the same, with "anything" for the
// type nobody knows, and what they say of the values is what the message suggests (guess).
#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

typedef struct
{
    Sym *fn;
    Mod *m;
    const Node *lit;
    const Node *decl;
    uint32_t *names, nnames; // the ones its body names, by their places in the table: first the `nsure`
    uint32_t nsure;          // that it is known to name
    uint32_t alike;          // 1 + the next method of the same name
    uint32_t low, seen;      // (Tarjan's: 0 is not seen yet)
    uint32_t circle;         // 1 + the circle it is in (0: none)
    uint32_t turn;           // the ones it names have a lower one
    uint8_t open;
} Inferred;

struct InferredSet
{
    Ck *c;
    Inferred *all; // in the order of the files and, in each, in the order they are written
    uint32_t n, ncircles;
    uint32_t *slot, mask; // by the declaration: 1 + its place in `all`
    uint32_t *method;     // by the hash of a name, of the methods: 1 + the last of them
};

static const Node *inferred_lit(const Sym *s)
{
    const Node *lit = s->kind == SYM_METHOD && s->decl && s->decl->kind == AST_Define ? s->decl->Define.value : NULL;
    int is = lit && lit->kind == AST_FnLit && (lit->flags & AST_F_ONELINE) && lit->FnLit.sig &&
             !lit->FnLit.sig->Sig.ret && lit->FnLit.sig->Sig.body;
    return is ? lit : NULL;
}

static uint32_t slot_of(const InferredSet *u, const Node *decl)
{
    uint32_t at = (uint32_t)(((uintptr_t)decl >> 3) * 0x9E3779B97F4A7C15ull >> 32) & u->mask;
    while (u->slot[at] && u->all[u->slot[at] - 1].decl != decl)
    {
        at = (at + 1) & u->mask;
    }
    return at;
}

static uint32_t find(const InferredSet *u, const Sym *s) // 1 + its place (0: it is not one)
{
    return s && s->kind == SYM_METHOD && s->decl ? u->slot[slot_of(u, s->decl)] : 0;
}

typedef struct
{
    const InferredSet *u;
    const Inferred *me;
    VEC(uint32_t) names;
    VEC(uint32_t) maybe;
    VEC(uint32_t) own; // the tokens of the names the body declares itself: parameters, locals
    int looking;       // (the first walk is for those)
} Names;

// The struct that a type says, when it says one by its name: `point`, `*point`.
static Sym *struct_said(const Names *v, const Node *type)
{
    type = type && type->kind == AST_TypePtr ? type->TypePtr.pointee : type;
    if (!type || type->kind != AST_TypeName)
    {
        return NULL;
    }
    const Mod *m = v->me->m;
    const Token *t = ck_tok(m, type->tok);
    Sym *s = resolve_target(v->u->c, scope_find(m->r.scope, m->unit.src + t->start, t->len));
    return s && s->kind == SYM_STRUCT ? s : NULL;
}

// `x.more(k)`: the method, when x is a parameter whose type is written. *any: it may be any of that name.
static Sym *method_named(const Names *v, const Node *n, int *any)
{
    const Mod *m = v->me->m;
    const Node *target = n->Selector.target;
    const Token *name = ck_tok(m, n->tok);
    Sym *st = NULL;
    *any = 1;
    if (target->kind == AST_Ident)
    {
        for (const Node *p = v->me->lit->FnLit.params; p && !st; p = p->next)
        {
            int is = same_text(m, p->tok, target->tok);
            st = !is ? NULL : p->Param.type ? struct_said(v, p->Param.type) : ck_tok_is(m, p->tok, "self") ? v->me->fn->owner : NULL;
        }
        uint32_t declared = 0; // (a local of the same name further in: whose is it?)
        for (uint32_t i = 0; st && i < v->own.len; i++)
        {
            declared += (uint32_t)same_text(m, v->own.data[i], target->tok);
        }
        st = declared > 1 ? NULL : st;
    }
    *any = !st;
    return st && st->members ? scope_find(st->members, m->unit.src + name->start, name->len) : NULL;
}

static unsigned names_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Names *v = ctx;
    Mod *m = v->me->m;
    if (!v->looking)
    {
        if (n->kind == AST_Param || n->kind == AST_Define || n->kind == AST_FieldDecl)
        {
            VEC_PUSH(&regions[REGION_LOWER], &v->own, n->tok);
        }
        return 0;
    }
    Sym *s = NULL;
    int any = 0;
    if (n->kind == AST_Ident)
    {
        const Token *t = ck_tok(m, n->tok);
        s = scope_find(m->r.scope, m->unit.src + t->start, t->len);
        for (uint32_t i = 0; s && i < v->own.len; i++)
        {
            s = same_text(m, v->own.data[i], n->tok) ? NULL : s;
        }
    }
    else if (n->kind == AST_Selector) // `util.twice(k)`
    {
        s = module_member(v->u->c->ms, m, n->Selector.target, n->tok);
        s = s ? s : method_named(v, n, &any);
    }
    uint32_t at = find(v->u, resolve_target(v->u->c, s));
    if (at)
    {
        VEC_PUSH(&regions[REGION_LOWER], &v->names, at - 1);
    }
    const Token *t = any ? ck_tok(m, n->tok) : NULL;
    for (at = any ? v->u->method[(uint32_t)sym_hash(m->unit.src + t->start, t->len, 0) & v->u->mask] : 0; at;
         at = v->u->all[at - 1].alike)
    {
        const Sym *f = v->u->all[at - 1].fn;
        if (f->len == t->len && !memcmp(f->name, m->unit.src + t->start, t->len))
        {
            VEC_PUSH(&regions[REGION_LOWER], &v->maybe, at - 1);
        }
    }
    return 0;
}

static void names_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    const InferredSet *u = ctx;
    Inferred *me = &u->all[i];
    RegionMark mark = region_mark(&regions[REGION_LOWER]);
    Names v = {.u = u, .me = me};
    ast_walk(me->lit, names_visit, &v);
    v.looking = 1;
    ast_walk(me->lit->FnLit.sig->Sig.body, names_visit, &v);
    me->nsure = v.names.len;
    for (uint32_t k = 0; k < v.maybe.len; k++)
    {
        VEC_PUSH(&regions[REGION_LOWER], &v.names, v.maybe.data[k]);
    }
    me->names = VEC_COPY(CHECK, &v.names), me->nnames = v.names.len;
    region_release(&regions[REGION_LOWER], mark);
}

// Tarjan's: a function is given its turn after the ones it names (with sure, only those it is known to,
// and the circles are found).
static void walk(InferredSet *u, int sure)
{
    uint32_t *path = REGION_NEW(CHECK, uint32_t, u->n + 1), *open = REGION_NEW(CHECK, uint32_t, u->n + 1);
    uint32_t *at = REGION_ZNEW(CHECK, uint32_t, u->n + 1), nopen = 0, seen = 0, turn = 0;
    for (uint32_t i = 0; i < u->n; i++)
    {
        u->all[i].seen = 0;
    }
    for (uint32_t root = 0; root < u->n; root++)
    {
        uint32_t sp = 0;
        if (!u->all[root].seen)
        {
            path[sp++] = root;
        }
        while (sp)
        {
            uint32_t i = path[sp - 1];
            Inferred *f = &u->all[i];
            if (!f->seen)
            {
                f->seen = f->low = ++seen;
                f->open = 1;
                open[nopen++] = i;
            }
            uint32_t nnames = sure ? f->nsure : f->nnames;
            if (at[i] < nnames)
            {
                const Inferred *to = &u->all[f->names[at[i]]];
                if (!to->seen)
                {
                    path[sp++] = f->names[at[i]]; // (its own place in the list is read again after it)
                    continue;
                }
                f->low = to->open && to->low < f->low ? to->low : f->low;
                at[i]++;
                continue;
            }
            sp--;
            if (f->low != f->seen)
            {
                continue;
            }
            int itself = 0;
            for (uint32_t k = 0; k < nnames; k++)
            {
                itself |= f->names[k] == i;
            }
            itself |= open[nopen - 1] != i;
            itself &= sure;
            u->ncircles += (uint32_t)itself;
            for (uint32_t k = UINT32_MAX; k != i;)
            {
                k = open[--nopen];
                u->all[k].open = 0;
                u->all[k].circle = itself ? u->ncircles : u->all[k].circle;
                u->all[k].turn = ++turn;
            }
        }
    }
}

void inferred_start(Ck *c, Mod *const *mods, uint32_t nmods)
{
    VEC(Inferred) all = {0};
    for (uint32_t k = 0; k < nmods; k++)
    {
        for (uint32_t i = 0; i < mods[k]->r.syms.len; i++)
        {
            Sym *s = mods[k]->r.syms.data[i];
            const Node *lit = inferred_lit(s);
            if (lit)
            {
                VEC_PUSH(CHECK, &all, ((Inferred){.fn = s, .m = mods[k], .decl = s->decl, .lit = lit}));
            }
        }
    }
    if (!all.len)
    {
        return;
    }
    InferredSet *u = c->inferred = REGION_ZNEW(CHECK, InferredSet, 1);
    u->c = c, u->all = all.data, u->n = all.len;
    for (u->mask = 15; u->mask < 2 * u->n; u->mask = 2 * u->mask + 1)
    {
    }
    u->slot = REGION_ZNEW(CHECK, uint32_t, u->mask + 1);
    u->method = REGION_ZNEW(CHECK, uint32_t, u->mask + 1);
    int methods = 0;
    for (uint32_t i = 0; i < u->n; i++)
    {
        Inferred *f = &u->all[i];
        u->slot[slot_of(u, f->decl)] = i + 1;
        if (f->fn->owner)
        {
            uint32_t *last = &u->method[(uint32_t)sym_hash(f->fn->name, f->fn->len, 0) & u->mask];
            f->alike = *last;
            *last = i + 1;
            methods = 1;
        }
    }
    tear_run(c->tear, u->n, 32, names_job, u);
    walk(u, 1);
    if (methods)
    {
        walk(u, 0);
    }
    for (uint32_t i = 0; u->ncircles && i < u->n; i++)
    {
        if (u->all[i].circle)
        {
            u->all[i].fn->vtype = T_EXTERN; // (for whoever asks, before its body is checked and after)
            u->all[i].fn->vstate = 3;
        }
    }
}

Sym *inferred_fn(const Ck *c, const Node *decl, uint32_t *turn)
{
    const InferredSet *u = c->inferred;
    uint32_t at = u && decl->kind == AST_Define ? u->slot[slot_of(u, decl)] : 0;
    *turn = at ? u->all[at - 1].turn : 0;
    return at ? u->all[at - 1].fn : NULL;
}

// ---- what is said of a circle --------------------------------------------------------------------

// The type an expression of the circle would have if what is not known yet agreed with what is: that of
// the first branch, or operand, that says one. It is a guess, and it only goes in the message: a number
// written as `1` does not say which integer it is, and a branch may be of another type than the rest.
static TypeId guess(Ck *c, const Node *n)
{
    const NodeInfo *i = n ? ck_info(c, n, 0) : NULL;
    TypeId t = i ? i->type : T_NONE, other = T_NONE;
    if (t != T_NONE && t != T_EXTERN && t != T_VOID && t != T_NIL && t != T_INT_LIT)
    {
        return t;
    }
    switch (n ? n->kind : AST_Ident)
    {
    case AST_ParenGroup:
        return guess(c, n->ParenGroup.expr);
    case AST_BinOp:
        t = guess(c, n->BinOp.left);
        other = t == T_NONE || t == T_INT_LIT ? guess(c, n->BinOp.right) : T_NONE;
        return other == T_NONE ? t : other;
    case AST_If:
        return guess(c, n->If.branches);
    case AST_Branch:
        t = guess(c, n->Branch.then);
        other = t == T_NONE || t == T_INT_LIT ? guess(c, n->Branch.other) : T_NONE;
        return other == T_NONE ? t : other;
    case AST_Match:
        t = T_NONE;
        for (const Node *a = n->Match.arms; a && (t == T_NONE || t == T_INT_LIT); a = a->next)
        {
            other = a->kind == AST_Arm ? guess(c, a->Arm.result) : T_NONE;
            t = other == T_NONE ? t : other;
        }
        return t;
    default:
        return t == T_INT_LIT ? t : T_NONE;
    }
}

typedef struct
{
    uint32_t from, to;
} Tokens;

static unsigned tokens_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Tokens *e = ctx;
    e->from = n->tok < e->from ? n->tok : e->from;
    e->to = n->tok > e->to ? n->tok : e->to;
    return 0;
}

// `(k: u64, xs: []u8)` as the type-first form writes it: `u64 k, []u8 xs`
static const char *params_text(const Inferred *f)
{
    size_t cap = 256, n = 0;
    char *s = REGION_NEW(CHECK, char, cap);
    s[0] = 0;
    for (const Node *p = f->lit->FnLit.params; p; p = p->next)
    {
        const Token *name = ck_tok(f->m, p->tok);
        Tokens e = {UINT32_MAX, 0};
        if (p->Param.type)
        {
            ast_walk(p->Param.type, tokens_visit, &e);
        }
        const Token *a = p->Param.type ? ck_tok(f->m, e.from) : name;
        const Token *b = p->Param.type ? ck_tok(f->m, e.to) : name;
        if (ck_tok_is(f->m, p->tok, "self")) // (it has no type-first form)
        {
            a = b = name;
        }
        int len = a != name ? (int)(b->start + b->len - a->start) : 0;
        int k = snprintf(s + n, cap - n, "%s%.*s%s%.*s", n ? ", " : "", len, f->m->unit.src + a->start,
                         len ? " " : "", (int)name->len, f->m->unit.src + name->start);
        if (k < 0 || (size_t)k >= cap - n)
        {
            return "..."; // (longer than a line of a message)
        }
        n += (size_t)k;
    }
    return s;
}

void inferred_say(Ck *c)
{
    const InferredSet *u = c->inferred;
    if (!u || !u->ncircles)
    {
        return;
    }
    // the ones of each circle, in the order they are written (1 + the place of each; 0: no more)
    uint32_t *first = REGION_ZNEW(CHECK, uint32_t, u->ncircles + 1), *next = REGION_ZNEW(CHECK, uint32_t, u->n);
    uint32_t *len = REGION_ZNEW(CHECK, uint32_t, u->ncircles + 1);
    for (uint32_t i = u->n; i-- > 0;)
    {
        uint32_t k = u->all[i].circle;
        next[i] = first[k];
        first[k] = k ? i + 1 : 0;
        len[k]++;
    }
    for (uint32_t i = 0; i < u->n; i++)
    {
        const Inferred *f = &u->all[i], *at = f;
        if (!f->circle || first[f->circle] != i + 1)
        {
            continue; // (it is said at the first of them)
        }
        TypeId type = guess(c, f->lit->FnLit.sig->Sig.body);
        for (uint32_t k = next[i]; k && (type == T_NONE || type == T_INT_LIT); k = next[k - 1])
        {
            TypeId t = guess(c, u->all[k - 1].lit->FnLit.sig->Sig.body);
            if (t != T_NONE && t != type) // (the first that can say one is the one to write it in)
            {
                type = t, at = &u->all[k - 1];
            }
        }
        const char *through = "";
        if (next[i])
        {
            const Sym *other = at == f ? u->all[next[i] - 1].fn : f->fn;
            uint32_t more = len[f->circle] - 2;
            char *s = REGION_NEW(CHECK, char, 160);
            snprintf(s, 160, more ? ", through '%.*s' and %u more" : ", through '%.*s'",
                     (int)(other->len < 100 ? other->len : 100), other->name, more);
            through = s;
        }
        begin_unit(c, at->m);
        ck_error(c, type == T_INT_LIT ? DIAG_RESULT_CIRCLE_NUMBER : DIAG_RESULT_CIRCLE, at->fn->tok, ck_text_n(at->fn->name, at->fn->len), through,
                 type == T_NONE ? "T" : ck_type(c, type == T_INT_LIT ? T_INT : type), params_text(at));
    }
}
