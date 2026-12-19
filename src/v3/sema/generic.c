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
    uint32_t nparams; // how many parameters in all
};

struct Spec
{
    Sym *of, *fn;            // the generic function and the specialization
    Mod *home;               // where the generic is written: its names are read there
    const GenericInfo *g;    // what is bound
    TypeId types[GEN_PARAMS];
    uint32_t depth;          // specializations made inside one another down to this one
    uint8_t queued;
};

static Mod *home_of_fn(const Ck *c, const Sym *fn)
{
    return mod_at(c->ms, fn->unit);
}

const Spec *spec_of(const Ck *c, const Sym *fn)
{
    return fn && fn->spec ? c->specs.data[fn->spec - 1] : NULL;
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

// ---- what makes a function generic ------------------------------------------------------------

typedef struct
{
    const Mod *home;
    const Node *param;
    int hit;
    int slice; // a `[]T` is in the type: an array of the length each call has (not made here yet)
} Names;

static unsigned names_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Names *x = ctx;
    if (n->kind == AST_TypeSlice && n->aux != 1)
    {
        x->slice = 1;
    }
    if (n->kind == AST_TypeName && !n->aux && same_text(x->home, n->tok, x->param->tok))
    {
        x->hit = 1;
    }
    return 0;
}

// Does the type node name the parameter's name? (`*slice`: also say if it holds a `[]`)
static int type_names_in(const Mod *home, const Node *type, const Node *param, int *slice)
{
    if (!type)
    {
        return 0;
    }
    Names x = {home, param, 0, 0};
    ast_walk(type, names_visit, &x);
    if (slice)
    {
        *slice |= x.slice;
    }
    return x.hit;
}

static int type_names(const Mod *home, const Node *type, const Node *param)
{
    return type_names_in(home, type, param, NULL);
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

GenericInfo *generic_of(Ck *c, Sym *fn)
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
    if (!g->n)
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
        int is_type_param = 0;
        for (uint32_t i = 0; i < g->n; i++)
        {
            is_type_param |= g->param[i] == p;
        }
        if (is_type_param)
        {
            continue;
        }
        TypeId pt = resolve_type(c, home, t, fn->owner, 0);
        int names_one = 0, slice = 0;
        for (uint32_t i = 0; i < g->n; i++)
        {
            names_one |= type_names_in(home, t, g->param[i], &slice);
        }
        if (t->kind == AST_TypeFunc || type_kind(&c->ts, pt) == T_SLICE ||
            (pt == T_NONE && !names_one) || (names_one && slice))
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

static Sym *spec_made(Ck *c, Sym *fn, GenericInfo *g, const TypeId *types, uint32_t at)
{
    for (uint32_t i = 0; i < c->specs.len; i++)
    {
        Spec *s = c->specs.data[i];
        if (s->of == fn && !memcmp(s->types, types, g->n * sizeof(TypeId)))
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
    return ok ? spec_made(c, fn, g, types, at) : NULL;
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
