// generic.c (v3): functions made once per type (docs/comptime.md §3.2). A parameter of std's type
// that another parameter, or the result, takes as its type (`first(T: type, a: T, b: T): T`) is
// known while compiling: the function is made once for each type a call gives, a specialization,
// a symbol of its own with T bound. No marker says so: the use does. The generic itself is never
// checked, only its specializations, each after the last body (specs_drain), under its own node
// info (NodeInfo.spec) so each reads its own types.
//
// This file covers the type parameters. A function with a function-typed parameter, a slice of a
// type given, a context, or a type written as a value is not made here yet: generic_of says NULL
// and its calls stay noted as «type-functions» (check.h).
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

#define GEN_PARAMS 8
#define SPEC_DEPTH_MAX 8192 // a recursion over fields is as deep as its struct has fields

struct GenericInfo
{
    uint32_t n;                    // the parameters that are types
    const Node *param[GEN_PARAMS]; // each, and its place among the parameters
    uint32_t index[GEN_PARAMS];
    uint32_t nlen; // the parameters `xs: []T` whose length the argument gives
    const Node *lparam[GEN_PARAMS];
    uint32_t lindex[GEN_PARAMS];
    uint32_t nparams; // how many parameters in all
};

struct Spec
{
    Sym *of, *fn;            // the generic function and the specialization
    Mod *home;               // where the generic is written: its names are read there
    const GenericInfo *g;    // what is bound
    TypeId types[GEN_PARAMS];
    uint32_t lens[GEN_PARAMS]; // the length each `[]T` parameter was made for
    uint32_t depth;          // specializations made inside one another down to this one
    uint8_t queued;
};

static Mod *home_of_fn(const Ck *c, const Sym *fn)
{
    return mod_at(c->ms, fn->unit);
}

static const Node *length_slice(const Mod *home, const Node *param);

const Spec *spec_of(const Ck *c, const Sym *fn)
{
    return fn && fn->spec ? c->specs.data[fn->spec - 1] : NULL;
}

// The type of `xs: []T` in a specialization: an array of the length it was made for.
TypeId length_param_type(Ck *c, const Spec *sp, Mod *home, const Node *param, Sym *owner,
                         int loud)
{
    for (uint32_t i = 0; i < sp->g->nlen; i++)
    {
        if (sp->g->lparam[i] != param)
        {
            continue;
        }
        const Node *slice = length_slice(home, param);
        TypeId elem = resolve_type(c, home, slice->TypeSlice.elem, owner, loud);
        if (elem == T_NONE)
        {
            return T_NONE;
        }
        TypeId at = type_array(&c->ts, elem, sp->lens[i]);
        return param->Param.type->kind == AST_TypePtr ? type_make(&c->ts, T_PTR, at) : at;
    }
    return T_NONE;
}

int spec_length_param(const Spec *sp, const Mod *home, const Node *param)
{
    if (home != sp->home)
    {
        return 0;
    }
    for (uint32_t i = 0; i < sp->g->nlen; i++)
    {
        if (sp->g->lparam[i] == param)
        {
            return 1;
        }
    }
    return 0;
}

int spec_type_param(const Spec *sp, const Node *param)
{
    for (uint32_t i = 0; i < sp->g->n; i++)
    {
        if (sp->g->param[i] == param)
        {
            return 1;
        }
    }
    return 0;
}

// The slice type of a parameter `xs: []T` or `out: *[]T` whose length its argument gives (T not
// u8: a `[]u8` is a string, its length read when the program runs; `[..]T` the run's too), or NULL.
static const Node *length_slice(const Mod *home, const Node *param)
{
    const Node *t = param->Param.type;
    if (t && t->kind == AST_TypePtr)
    {
        t = t->TypePtr.pointee;
    }
    if (!t || t->kind != AST_TypeSlice || t->aux == 1)
    {
        return NULL;
    }
    const Node *e = t->TypeSlice.elem;
    int is_u8 = e->kind == AST_TypeName && !e->aux && ck_tok_is(home, e->tok, "u8");
    return is_u8 ? NULL : t;
}

// ---- what makes a function generic ------------------------------------------------------------

typedef struct
{
    const Mod *home;
    const Node *param;
    int hit;
} Names;

static unsigned names_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Names *x = ctx;
    if (n->kind == AST_TypeName && !n->aux && same_text(x->home, n->tok, x->param->tok))
    {
        x->hit = 1;
    }
    return 0;
}

// Does the type node name the parameter's name?
static int type_names(const Mod *home, const Node *type, const Node *param)
{
    if (!type)
    {
        return 0;
    }
    Names x = {home, param, 0};
    ast_walk(type, names_visit, &x);
    return x.hit;
}

static int is_std_type(Ck *c, TypeId t)
{
    if (type_kind(&c->ts, t) != T_STRUCT)
    {
        return 0;
    }
    const Sym *s = type_symbol(&c->ts, t);
    return s->len == 4 && !memcmp(s->name, "type", 4) && mod_at(c->ms, s->unit)->in_std;
}

static GenericInfo *generic_find(Ck *c, Sym *fn);

GenericInfo *generic_of(Ck *c, Sym *fn)
{
    if (fn->gen)
    {
        return fn->gen >= 2 ? c->generics.data[fn->gen - 2] : NULL;
    }
    const Spec *saved = c->binding;
    c->binding = NULL; // (the function as written)
    GenericInfo *g = generic_find(c, fn);
    c->binding = saved;
    return g;
}

static GenericInfo *generic_find(Ck *c, Sym *fn)
{
    if (fn->gen == 1)
    {
        return NULL;
    }
    if (fn->gen >= 2)
    {
        return c->generics.data[fn->gen - 2];
    }
    fn->gen = 1;
    if (fn->kind != SYM_METHOD || !fn->decl || fn_is_literal(fn) || fn->spec)
    {
        return NULL;
    }
    Mod *home = home_of_fn(c, fn);
    const Node *f = fn_node(fn);
    const Node *sig = f->kid[1];
    GenericInfo *g = REGION_ZNEW(CHECK, GenericInfo, 1);
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        g->nparams++;
        if (p->flags & (AST_F_PATTERN | AST_F_CONTEXT))
        {
            if (p->flags & AST_F_CONTEXT)
            {
                return NULL;
            }
            continue;
        }
        const Node *t = p->Param.type;
        if (t && t->kind == AST_TypeName && !t->aux &&
            is_std_type(c, resolve_type(c, home, t, fn->owner, 0)))
        {
            // used: another parameter or the result takes its name as a type
            int used = type_names(home, sig ? sig->Sig.ret : NULL, p);
            for (const Node *q = fn_params(c, fn); q && !used; q = q->next)
            {
                used = q != p && type_names(home, q->Param.type, p);
            }
            if (used)
            {
                if (g->n == GEN_PARAMS)
                {
                    return NULL;
                }
                g->param[g->n] = p;
                g->index[g->n++] = g->nparams - 1;
            }
        }
    }
    uint32_t at = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next, at++)
    {
        if (!(p->flags & AST_F_PATTERN) && length_slice(home, p))
        {
            if (g->nlen == GEN_PARAMS)
            {
                return NULL;
            }
            g->lparam[g->nlen] = p;
            g->lindex[g->nlen++] = at;
        }
    }
    if (!g->n && !g->nlen)
    {
        return NULL;
    }
    // every other part that a call decides is one of these: nothing else is left open
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        const Node *t = p->Param.type;
        if (!t || (p->flags & AST_F_PATTERN))
        {
            continue;
        }
        int is_bound = 0;
        for (uint32_t i = 0; i < g->n; i++)
        {
            is_bound |= g->param[i] == p;
        }
        if (is_bound)
        {
            continue;
        }
        const Node *slice = length_slice(home, p);
        const Node *shape = slice ? slice->TypeSlice.elem : t; // (a length param: its element)
        TypeId pt = resolve_type(c, home, shape, fn->owner, 0);
        int names_one = 0;
        for (uint32_t i = 0; i < g->n; i++)
        {
            names_one |= type_names(home, shape, g->param[i]);
        }
        if (t->kind == AST_TypeFunc || (!slice && type_kind(&c->ts, pt) == T_SLICE) ||
            (pt == T_NONE && !names_one))
        {
            return NULL;
        }
    }
    VEC_PUSH(CHECK, &c->generics, g);
    fn->gen = 1 + c->generics.len; // 2 + its index
    return g;
}

// ---- the names a specialization binds ---------------------------------------------------------

TypeId bound_type(Ck *c, const Mod *home, uint32_t tok)
{
    const Spec *sp = c->binding;
    if (!sp || home != sp->home)
    {
        return T_NONE;
    }
    for (uint32_t i = 0; i < sp->g->n; i++)
    {
        if (same_text(home, tok, sp->g->param[i]->tok))
        {
            return sp->types[i];
        }
    }
    return T_NONE;
}

int bound_number(Ck *c, const Mod *home, const Node *n, uint64_t *out)
{
    (void)c, (void)home, (void)n, (void)out;
    return 0; // (no number is given by a call yet)
}

TypeId sym_param_type(Ck *c, Sym *fn, const Node *param)
{
    const Spec *saved = c->binding;
    if (!fn_is_literal(fn))
    {
        c->binding = spec_of(c, fn);
    }
    TypeId t = param_type(c, home_of_fn(c, fn), param, fn->owner, 0);
    c->binding = saved;
    return t;
}

// ---- making one -------------------------------------------------------------------------------

// The type a call's argument names: a basic type, a struct, an alias, or a type this
// specialization is itself made for.
static TypeId argument_type(Ck *c, const Node *a)
{
    if (a->kind != AST_Ident)
    {
        return T_NONE;
    }
    TypeId t = prim_type(c->m, a->tok);
    if (t != T_NONE)
    {
        return t;
    }
    t = bound_type(c, c->m, a->tok);
    if (t != T_NONE)
    {
        return t;
    }
    Sym *s;
    TypeId lt;
    NameKind k = find_name(c, a->tok, &s, &lt);
    if (k != NAME_SYMBOL && k != NAME_MEMBER)
    {
        return T_NONE;
    }
    Sym *target = resolve_target(c, s);
    return is_alias(c, s)                         ? alias_type(c, s)
           : target && target->kind == SYM_STRUCT ? type_sym(&c->ts, T_STRUCT, target)
                                                  : T_NONE;
}

static Sym *spec_made(Ck *c, Sym *fn, GenericInfo *g, const TypeId *types, const uint32_t *lens,
                      uint32_t at)
{
    for (uint32_t i = 0; i < c->specs.len; i++)
    {
        Spec *s = c->specs.data[i];
        if (s->of == fn && !memcmp(s->types, types, g->n * sizeof(TypeId)) &&
            !memcmp(s->lens, lens, g->nlen * sizeof(uint32_t)))
        {
            return s->fn;
        }
    }
    const Spec *parent = c->binding;
    uint32_t depth = parent ? parent->depth + 1 : 0;
    if (depth >= SPEC_DEPTH_MAX)
    {
        char n[12];
        snprintf(n, sizeof n, "%d", SPEC_DEPTH_MAX);
        ck_error(c, DIAG_GENERIC_DEPTH, at, fn_name(fn), ck_text_n(n, (uint32_t)strlen(n)), NULL,
                 NULL);
        return NULL;
    }
    Spec *sp = REGION_ZNEW(CHECK, Spec, 1);
    sp->of = fn;
    sp->home = home_of_fn(c, fn);
    sp->g = g;
    sp->depth = depth;
    memcpy(sp->types, types, g->n * sizeof(TypeId));
    memcpy(sp->lens, lens, g->nlen * sizeof(uint32_t));
    Sym *made = REGION_ZNEW(CHECK, Sym, 1);
    *made = *fn;
    made->fx = 0;
    made->gen = 1;
    made->flags |= SYM_F_SPEC;
    made->spec = c->specs.len + 1;
    made->next = NULL;
    sp->fn = made;
    VEC_PUSH(CHECK, &c->specs, sp);
    sp->queued = 1;
    return made;
}

Sym *specialize(Ck *c, Sym *fn, GenericInfo *g, Node *args, uint32_t at)
{
    TypeId types[GEN_PARAMS];
    uint32_t lens[GEN_PARAMS];
    int ok = 1;
    for (uint32_t j = 0; j < g->n; j++)
    {
        Node *a = args;
        for (uint32_t i = 0; a && i < g->index[j]; i++)
        {
            a = a->next;
        }
        types[j] = a ? argument_type(c, a) : T_NONE;
        if (types[j] == T_NONE)
        {
            ck_error(c, DIAG_GENERIC_TYPE_ARGUMENT, a ? a->tok : at, fn_name(fn), NULL, NULL, NULL);
            ok = 0;
        }
    }
    for (uint32_t j = 0; j < g->nlen; j++) // `xs: []T`: the argument's length
    {
        Node *a = args;
        for (uint32_t i = 0; a && i < g->lindex[j]; i++)
        {
            a = a->next;
        }
        TypeId got = a ? check_expr(c, a) : T_NONE;
        if (type_kind(&c->ts, got) == T_PTR)
        {
            got = type_ref(&c->ts, got);
        }
        lens[j] = 0;
        if (type_kind(&c->ts, got) != T_ARRAY)
        {
            if (got != T_NONE)
            {
                ck_error(c, DIAG_GENERIC_LENGTH_ARGUMENT, a ? a->tok : at, fn_name(fn), NULL, NULL,
                         NULL);
            }
            ok = 0;
            continue;
        }
        lens[j] = type_len(&c->ts, got);
    }
    return ok ? spec_made(c, fn, g, types, lens, at) : NULL;
}

// Each specialization made, checked once, where its generic is written, after the last body (and
// the ones made while these are checked).
void specs_drain(Ck *c)
{
    for (; c->spec_head < c->specs.len; c->spec_head++)
    {
        Spec *sp = c->specs.data[c->spec_head];
        begin_unit(c, sp->home);
        c->spec_id = c->spec_head + 1;
        c->binding = sp;
        Node *decl = sp->of->decl;
        check_callable(c, decl, sp->of->owner, sp->fn);
        c->binding = NULL;
        c->spec_id = 0;
    }
}
