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

#define GEN_PARAMS SPEC_GIVEN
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
    uint32_t nvar;    // the type variables the parameters name (types[n .. n + nvar) of a Spec)
    const Node *var[GEN_PARAMS]; // the first place that names each
    uint32_t nfn;                // the parameters `f: function(T): U`: a function the call gives
    const Node *fparam[GEN_PARAMS];
    uint32_t findex[GEN_PARAMS];
    uint8_t applies; // a parameter's type is a type function's struct (`xs: *vec(T)`)
    uint32_t nmade;  // the specializations of it there are
};

struct Spec
{
    Sym *of, *fn;            // the generic function and the specialization
    Mod *home;               // where the generic is written: its names are read there
    const GenericInfo *g;    // what is bound
    TypeId types[GEN_PARAMS]; // the `T: type` parameters', then the type variables'
    uint32_t lens[GEN_PARAMS]; // the length each `[]T` parameter was made for
    Sym *fns[GEN_PARAMS];    // the function each `function(...)` parameter was given
    uint32_t hash;           // of all that
    uint32_t types_before;   // (made in a job) the types its body had made by then: joined before it
    uint32_t depth;          // specializations made inside one another down to this one
    uint8_t told;     // a false constant `assert` of its body was reported
    Mod *call_mod;    // the call that made it: where that report is shown
    uint32_t call_tok;
};

static Mod *home_of_fn(const Ck *c, const Sym *fn)
{
    return mod_at(c->ms, fn->unit);
}

static const Node *length_slice(const Mod *home, const Node *param);

const Sym *spec_generic(const Spec *sp)
{
    return sp->of;
}

int spec_given(const Spec *sp, uint32_t i, TypeId *t, uint32_t *len, const Sym **fn)
{
    if (i == GEN_PARAMS)
    {
        return 0;
    }
    *t = sp->types[i], *len = sp->lens[i], *fn = sp->fns[i];
    return 1;
}

Sym *spec_sym(const Ck *c, uint32_t i)
{
    return c->specs.data[i]->fn;
}

// Which clause of its function the i-th specialization is made of (0: the first written).
uint32_t spec_clause(const Ck *c, uint32_t i)
{
    const Sym *of = c->specs.data[i]->of;
    const Mod *m = mod_at(c->ms, of->unit);
    uint32_t rank = 0;
    for (uint32_t k = 0; k < m->r.syms.len && m->r.syms.data[k] != of; k++)
    {
        const Sym *o = m->r.syms.data[k];
        int goes_on = 0; // only a definition with a pattern goes on to the next: others are overloads
        for (const Node *p = o->kind == SYM_METHOD ? fn_params((Ck *)c, o) : NULL; p; p = p->next)
        {
            goes_on |= (p->flags & AST_F_PATTERN) != 0;
        }
        rank += goes_on && o->owner == of->owner && o->len == of->len &&
                !memcmp(o->name, of->name, of->len);
    }
    return rank;
}

const Spec *spec_of(const Ck *c, const Sym *fn)
{
    return fn && fn->spec ? spec_by_id(c, fn->spec) : NULL;
}

const Spec *spec_by_id(const Ck *c, uint32_t id)
{
    uint32_t i = id - 1;
    return i < c->specs.len ? c->specs.data[i] : c->own_specs.data[i - c->specs.len];
}

Mod *spec_home(const Ck *c, uint32_t id)
{
    return spec_by_id(c, id)->home;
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

// The function a `function(...)` parameter of a specialization was given (its type is that
// function's), or NULL when the parameter is no such one.
Sym *spec_function_param(const Spec *sp, const Mod *home, const Node *param)
{
    if (home != sp->home)
    {
        return NULL;
    }
    for (uint32_t i = 0; i < sp->g->nfn; i++)
    {
        if (sp->g->fparam[i] == param)
        {
            return sp->fns[i];
        }
    }
    return NULL;
}

uint32_t spec_nfunctions(const Spec *sp)
{
    return sp->g->nfn;
}

Sym *spec_function(const Spec *sp, uint32_t i)
{
    return sp->fns[i];
}

// `xs.len` of `xs: []T` in a specialization: the length it was made for (context.md §64). Read
// in its body, or in its signature (`[xs.len]U`, the binding of the call that makes it).
int spec_bound_len(Ck *c, const Mod *home, const Node *target, uint64_t *out)
{
    const Spec *sp = c->binding ? c->binding : c->fn ? spec_of(c, c->fn) : NULL;
    if (!sp || home != sp->home || target->kind != AST_Ident)
    {
        return 0;
    }
    for (uint32_t i = 0; i < sp->g->nlen; i++)
    {
        if (same_text(home, sp->g->lparam[i]->tok, target->tok))
        {
            *out = sp->lens[i];
            return 1;
        }
    }
    return 0;
}

// Is fn given what a literal captures: its own captures, or a function it was made for that has
// some? Such a call is no jump in every backend (the captures go with it).
int fn_takes_captures(Ck *c, const Sym *fn)
{
    if (fn->flags & SYM_F_CAPTURES)
    {
        return 1;
    }
    const Spec *sp = spec_of(c, (Sym *)fn);
    for (uint32_t i = 0; sp && i < sp->g->nfn; i++)
    {
        if (sp->fns[i]->flags & SYM_F_CAPTURES)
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

// A type variable (context.md §67): a module-level `T: type` with no value (std/type.modal has `T`),
// seen through an import too. A parameter typed by one makes its function generic, and a call reads
// the type from the argument in that place: `map(xs: []T, ...)` with `[3]u16` is u16.
int type_variable(Ck *c, const Mod *home, const Node *tn)
{
    if (!tn || tn->kind != AST_TypeName || tn->aux || prim_type(home, tn->tok) != T_NONE)
    {
        return 0;
    }
    const Token *t = ck_tok(home, tn->tok);
    Sym *s = resolve_target(c, scope_find(home->r.scope, home->unit.src + t->start, t->len));
    if (!s || (s->kind != SYM_CONST && s->kind != SYM_FIELD) || s->owner || (s->flags & SYM_F_MUT) ||
        !s->decl || s->decl->kind != AST_FieldDecl || s->decl->FieldDecl.init ||
        !s->decl->FieldDecl.type)
    {
        return 0;
    }
    const Node *ty = s->decl->FieldDecl.type;
    return ty->kind == AST_TypeName && !ty->aux && ck_tok_is(mod_at(c->ms, s->unit), ty->tok, "type");
}

// The type variables a type node names, added to g->var once each. 0: a function type is in it
// (a function given while compiling: not made here yet), or there are too many.
static int vars_in(Ck *c, const Mod *home, const Node *t, GenericInfo *g, int depth)
{
    if (!t || depth > 32)
    {
        return 1;
    }
    switch (t->kind)
    {
    case AST_TypeFunc: // a function type: the variables its parameters and result name
        for (const Node *a = t->TypeFunc.params; a; a = a->next)
        {
            if (!vars_in(c, home, a, g, depth + 1))
            {
                return 0;
            }
        }
        return vars_in(c, home, t->TypeFunc.result, g, depth + 1);
    case AST_TypeApply:
        g->applies = 1;
        for (const Node *a = t->TypeApply.args; a; a = a->next)
        {
            if (!vars_in(c, home, a, g, depth + 1))
            {
                return 0;
            }
        }
        return 1;
    case AST_TypePtr:
        return vars_in(c, home, t->TypePtr.pointee, g, depth + 1);
    case AST_TypeSlice:
        return vars_in(c, home, t->TypeSlice.elem, g, depth + 1);
    case AST_TypeArray:
        return vars_in(c, home, t->TypeArray.elem, g, depth + 1);
    case AST_TypeName:
        if (type_variable(c, home, t))
        {
            for (uint32_t i = 0; i < g->nvar; i++)
            {
                if (same_text(home, g->var[i]->tok, t->tok))
                {
                    return 1;
                }
            }
            if (g->nvar == GEN_PARAMS)
            {
                return 0;
            }
            g->var[g->nvar++] = t;
        }
        return 1;
    default:
        return 1;
    }
}

int type_has_variable(Ck *c, const Mod *home, const Node *t)
{
    GenericInfo g = {0};
    return t && vars_in(c, home, t, &g, 0) && g.nvar > 0;
}

int is_std_type(Ck *c, TypeId t)
{
    if (type_kind(&c->ts, t) != T_STRUCT)
    {
        return 0;
    }
    const Sym *s = type_symbol(&c->ts, t);
    return s->len == 4 && !memcmp(s->name, "type", 4) && mod_at(c->ms, s->unit)->in_std;
}

static unsigned open_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    *(int *)ctx |= n->kind == AST_TypeExpr || n->kind == AST_TypeFunc ||
                   (n->kind == AST_TypeSlice && n->aux != 1) || // `[]T`: of the length each call has
                   (n->kind == AST_TypeArray && n->TypeArray.length &&
                    n->TypeArray.length->kind == AST_Selector); // `[xs.len]U`
    return 0;
}

// Is a part of the type t, of a parameter of fn, given by each call? One that says no type and is
// not open is a mistake (`x: nope`): the function is no generic one.
int type_left_open(Ck *c, const Mod *home, Sym *fn, const Node *t)
{
    int open = 0;
    ast_walk(t, open_visit, &open);
    for (const Node *q = fn_params(c, fn); q && !open; q = q->next)
    {
        open = !(q->flags & AST_F_PATTERN) && type_names(home, t, q) &&
               is_std_type(c, resolve_type(c, home_of_fn(c, fn), q->Param.type, fn->owner, 0));
    }
    return open || type_has_variable(c, home, t);
}

static GenericInfo *generic_find(Ck *c, Sym *fn);
static GenericInfo *generic_describe(Ck *c, Sym *fn);
static GenericInfo *generic_own(Ck *c, Sym *fn);

// Does another parameter, or the result, take the name of the type parameter p as a type? A type
// only the body uses is a value of std's `type`, the descriptor the call gives.
int type_param_used(const Mod *home, Sym *fn, const Node *p, Ck *c)
{
    const Node *f = fn_node(fn);
    const Node *sig = f->kid[1];
    int used = type_names(home, sig ? sig->Sig.ret : NULL, p);
    for (const Node *q = fn_params(c, fn); q && !used; q = q->next)
    {
        used = q != p && type_names(home, q->Param.type, p);
    }
    return used;
}

GenericInfo *generic_of(Ck *c, Sym *fn)
{
    if (fn->gen)
    {
        return fn->gen >= 2 ? c->generics.data[fn->gen - 2] : NULL;
    }
    const Spec *saved = c->binding;
    c->binding = NULL; // (the function as written)
    GenericInfo *g = c->job ? generic_own(c, fn) : generic_find(c, fn);
    c->binding = saved;
    return g;
}

// In a job: what the signature says is read again by each body that is the first to ask (it is the
// signature's alone, so it is the same), and kept for the rest of it; the union asks for everybody.
static GenericInfo *generic_own(Ck *c, Sym *fn)
{
    for (uint32_t i = 0; i < c->own_generics.len; i++)
    {
        if (c->own_generics.data[i].fn == fn)
        {
            return c->own_generics.data[i].g;
        }
    }
    uint32_t at = c->own_generics.len;
    VEC_PUSH(CHECK, &c->own_generics, ((OwnGeneric){fn, NULL}));
    GenericInfo *g = generic_describe(c, fn);
    c->own_generics.data[at].g = g;
    return g;
}

void generic_ahead(Ck *c, Sym *fn)
{
    int generic = fn_is_generic(c, fn);
    if (!fn->gen)
    {
        const Spec *saved = c->binding;
        c->binding = NULL;
        if (c->job && generic_describe(c, fn))
        {
            ck_alone(c); // (it goes in the program's list)
        }
        generic_find(c, fn);
        c->binding = saved;
    }
    fn->generic = generic ? 2 : 1;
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
    GenericInfo *g = generic_describe(c, fn);
    if (g)
    {
        VEC_PUSH(CHECK, &c->generics, g);
        fn->gen = 1 + c->generics.len; // 2 + its index
    }
    return g;
}

// What of its signature a call decides. NULL: nothing, or a kind not made here yet.
static GenericInfo *generic_describe(Ck *c, Sym *fn)
{
    if (fn->kind != SYM_METHOD || !fn->decl || fn_is_literal(fn) || fn->spec)
    {
        return NULL;
    }
    Mod *home = home_of_fn(c, fn);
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
            int used = type_param_used(home, fn, p, c);
            if (!used && !home->in_std)
            {
                return NULL; // a type only the body uses (`size_of(T: type): T.size`): a value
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
    uint32_t place = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next, place++)
    {
        if (!(p->flags & AST_F_PATTERN) && p->Param.type && p->Param.type->kind == AST_TypeFunc)
        {
            if (g->nfn == GEN_PARAMS)
            {
                return NULL;
            }
            g->fparam[g->nfn] = p;
            g->findex[g->nfn++] = place;
        }
    }
    // (std's own type variables stay out, but for a function that takes a function: array.modal's)
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        if (!(p->flags & AST_F_PATTERN) && p->Param.type && !vars_in(c, home, p->Param.type, g, 0))
        {
            return NULL;
        }
    }
    if (g->n + g->nvar > GEN_PARAMS)
    {
        return NULL;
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
    if (!g->n && !g->nlen && !g->nvar && !g->nfn)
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
        for (uint32_t i = 0; i < g->nfn; i++)
        {
            is_bound |= g->fparam[i] == p; // a function: the call gives it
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
        names_one |= type_has_variable(c, home, shape);
        if (t->kind == AST_TypeFunc || (!slice && type_kind(&c->ts, pt) == T_SLICE) ||
            (pt == T_NONE && !names_one && type_left_open(c, home, fn, shape)))
        {
            return NULL;
        }
    }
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
    for (uint32_t i = 0; i < sp->g->nvar; i++)
    {
        if (same_text(home, tok, sp->g->var[i]->tok))
        {
            return sp->types[sp->g->n + i];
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
    uint32_t saved_id = c->spec_id;
    if (!fn_is_literal(fn))
    {
        c->binding = spec_of(c, fn);
    }
    else if (fn->home_spec != c->spec_id) // a literal given to a specialization: what it knows is
    {                                       // kept where its body is written
        c->spec_id = fn->home_spec;
        c->binding = fn->home_spec ? spec_by_id(c, fn->home_spec) : NULL;
    }
    TypeId t = param_type(c, home_of_fn(c, fn), param, fn->owner, 0);
    c->binding = saved;
    c->spec_id = saved_id;
    return t;
}

// ---- making one -------------------------------------------------------------------------------

// The type a call's argument names: a basic type, a struct, an alias, or a type this
// specialization is itself made for.
TypeId argument_type(Ck *c, const Node *a)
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
                      Sym *const *fns, uint32_t at);

// A clause set made once per type: the clause a pattern that does not match goes on to is made
// for the same types and lengths (each of its bindings is matched by its parameter's place, a type
// variable by its name). A next clause that is not generic stays as it is.
static void spec_next_clause(Ck *c, Spec *sp, uint32_t at)
{
    Sym *next = sp->of->next_overload;
    int clauses = 0; // a pattern is what goes on to the next definition: another is an overload
    for (const Node *p = fn_params(c, sp->of); p; p = p->next)
    {
        clauses |= (p->flags & AST_F_PATTERN) != 0;
    }
    if (!next || next->kind != SYM_METHOD || !clauses)
    {
        return;
    }
    GenericInfo *ng = generic_of(c, next);
    if (!ng)
    {
        return;
    }
    const GenericInfo *g = sp->g;
    TypeId types[GEN_PARAMS];
    uint32_t lens[GEN_PARAMS];
    Sym *fns[GEN_PARAMS];
    Mod *home = sp->home;
    int found = 1;
    for (uint32_t j = 0; j < ng->n && found; j++)
    {
        found = 0;
        for (uint32_t i = 0; i < g->n && !found; i++)
        {
            if (g->index[i] == ng->index[j])
            {
                types[j] = sp->types[i];
                found = 1;
            }
        }
    }
    for (uint32_t j = 0; j < ng->nvar && found; j++)
    {
        found = 0;
        for (uint32_t i = 0; i < g->nvar && !found; i++)
        {
            if (same_text(home, g->var[i]->tok, ng->var[j]->tok))
            {
                types[ng->n + j] = sp->types[g->n + i];
                found = 1;
            }
        }
    }
    for (uint32_t j = 0; j < ng->nlen && found; j++)
    {
        found = 0;
        for (uint32_t i = 0; i < g->nlen && !found; i++)
        {
            if (g->lindex[i] == ng->lindex[j])
            {
                lens[j] = sp->lens[i];
                found = 1;
            }
        }
    }
    for (uint32_t j = 0; j < ng->nfn && found; j++)
    {
        found = 0;
        for (uint32_t i = 0; i < g->nfn && !found; i++)
        {
            if (g->findex[i] == ng->findex[j])
            {
                fns[j] = sp->fns[i];
                found = 1;
            }
        }
    }
    sp->fn->next_overload = found ? spec_made(c, next, ng, types, lens, fns, at) : NULL;
}

// What a specialization is made for: one number of it, to look it up by.
static uint32_t spec_hash(const Sym *fn, const GenericInfo *g, const TypeId *types,
                          const uint32_t *lens, Sym *const *fns)
{
    uint64_t h = (uintptr_t)fn >> 4;
    for (uint32_t i = 0; i < g->n + g->nvar; i++)
    {
        h = (h ^ types[i]) * 0x9E3779B97F4A7C15u;
    }
    for (uint32_t i = 0; i < g->nlen; i++)
    {
        h = (h ^ lens[i]) * 0x9E3779B97F4A7C15u;
    }
    for (uint32_t i = 0; i < g->nfn; i++)
    {
        h = (h ^ (uintptr_t)fns[i] >> 4) * 0x9E3779B97F4A7C15u;
    }
    return (uint32_t)(h >> 32 ^ h);
}

static int spec_is(const Spec *s, uint32_t hash, const Sym *fn, const GenericInfo *g,
                   const TypeId *types, const uint32_t *lens, Sym *const *fns)
{
    return s->hash == hash && s->of == fn &&
           !memcmp(s->types, types, (g->n + g->nvar) * sizeof(TypeId)) &&
           !memcmp(s->lens, lens, g->nlen * sizeof(uint32_t)) &&
           !memcmp(s->fns, fns, g->nfn * sizeof(Sym *));
}

static Spec *spec_find(const Ck *c, uint32_t hash, const Sym *fn, const GenericInfo *g,
                       const TypeId *types, const uint32_t *lens, Sym *const *fns)
{
    uint32_t mask = c->spec_tab_cap - 1;
    for (uint32_t i = hash & mask; c->spec_tab_cap && c->spec_tab[i]; i = (i + 1) & mask)
    {
        Spec *s = c->specs.data[c->spec_tab[i] - 1];
        if (spec_is(s, hash, fn, g, types, lens, fns))
        {
            return s;
        }
    }
    return NULL;
}

static void spec_tab_put(Ck *c, uint32_t index)
{
    uint32_t i = c->specs.data[index]->hash & (c->spec_tab_cap - 1);
    while (c->spec_tab[i])
    {
        i = (i + 1) & (c->spec_tab_cap - 1);
    }
    c->spec_tab[i] = index + 1;
}

// One more specialization of what g describes.
static void spec_count(Ck *c, const Spec *sp)
{
    GenericInfo *g = (GenericInfo *)sp->g;
    if (g->applies && g->nmade && sp->home->in_std)
    {
        // v2 (--eager, the oracle) rejects a program that makes std's `vec` functions for two
        // types (std/vec.modal:41), which it accepts without --eager (docs/v3-resultados.md, 3n)
        ck_note_out(c, OUT_TYPEFNS);
    }
    g->nmade++;
}

// One more in the list of the program: its number is its place there.
static void spec_add(Ck *c, Spec *sp)
{
    VEC_PUSH(CHECK, &c->specs, sp);
    sp->fn->spec = c->specs.len;
    if (2 * c->specs.len > c->spec_tab_cap)
    {
        c->spec_tab_cap = c->spec_tab_cap ? 2 * c->spec_tab_cap : 64;
        c->spec_tab = REGION_ZNEW(CHECK, uint32_t, c->spec_tab_cap);
        for (uint32_t i = 0; i + 1 < c->specs.len; i++)
        {
            spec_tab_put(c, i);
        }
    }
    spec_tab_put(c, c->specs.len - 1);
}

static Sym *spec_made(Ck *c, Sym *fn, GenericInfo *g, const TypeId *types, const uint32_t *lens,
                      Sym *const *fns, uint32_t at)
{
    uint32_t hash = spec_hash(fn, g, types, lens, fns);
    Spec *found = spec_find(c, hash, fn, g, types, lens, fns);
    if (found)
    {
        return found->fn;
    }
    for (uint32_t i = 0; i < c->own_specs.len; i++)
    {
        if (spec_is(c->own_specs.data[i], hash, fn, g, types, lens, fns))
        {
            return c->own_specs.data[i]->fn;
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
    sp->hash = hash;
    sp->depth = depth;
    sp->call_mod = c->m;
    sp->call_tok = at;
    memcpy(sp->types, types, (g->n + g->nvar) * sizeof(TypeId));
    memcpy(sp->lens, lens, g->nlen * sizeof(uint32_t));
    memcpy(sp->fns, fns, g->nfn * sizeof(Sym *));
    Sym *made = REGION_ZNEW(CHECK, Sym, 1);
    *made = *fn;
    made->fx = 0;
    made->gen = 1;
    made->generic = 0; // (its bindings are its own)
    made->tref = 0;
    made->flags |= SYM_F_SPEC;
    made->next = NULL;
    sp->fn = made;
    if (c->job) // (its body's own, with a number of its own, until the union)
    {
        sp->types_before = c->ts.types.len - c->ts.shared_types;
        VEC_PUSH(CHECK, &c->own_specs, sp);
        made->spec = c->specs.len + c->own_specs.len;
    }
    else
    {
        spec_add(c, sp);
        spec_count(c, sp);
    }
    spec_next_clause(c, sp, at);
    return made;
}

// The type a type variable has in `at`, read where the parameter's type node `t` names it
// (`[]T` against `[3]u16`: u16; `vec(T)` against a `vec(u8)`: u8), or T_NONE.
static TypeId infer_var(Ck *c, const Mod *home, const Node *t, TypeId at, const Node *name)
{
    const Types *ts = &c->ts;
    for (int depth = 0; t && at != T_NONE && depth < 32; depth++)
    {
        if (t->kind == AST_TypeName)
        {
            return !t->aux && same_text(home, t->tok, name->tok) ? at : T_NONE;
        }
        if (t->kind == AST_TypeApply) // `vec(T)` given a `vec(u8)`: what that struct was made with
        {
            const TypeId *made;
            uint32_t nm = 0;
            Sym *fn = typefn_of(c, at, &made, &nm);
            if (!fn || fn->len != ck_tok(home, t->tok)->len ||
                memcmp(fn->name, home->unit.src + ck_tok(home, t->tok)->start, fn->len) != 0)
            {
                return T_NONE;
            }
            uint32_t i = 0;
            for (const Node *q = t->TypeApply.args; q && i < nm; q = q->next, i++)
            {
                TypeId r = infer_var(c, home, q, made[i], name);
                if (r != T_NONE)
                {
                    return r;
                }
            }
            return T_NONE;
        }
        const Node *inner = t->kind == AST_TypePtr ? t->TypePtr.pointee : NULL;
        if (t->kind == AST_TypePtr && type_kind(ts, at) == T_PTR)
        {
            at = type_ref(ts, at);
            t = inner;
        }
        else if ((t->kind == AST_TypeSlice || t->kind == AST_TypeArray) &&
                 type_kind(ts, at) == T_ARRAY)
        {
            at = type_ref(ts, at);
            t = t->kind == AST_TypeSlice ? t->TypeSlice.elem : t->TypeArray.elem;
        }
        else if (t->kind == AST_TypeSlice && t->aux == 1 && type_is_slice(ts, at))
        {
            at = type_ref(ts, at); // `[..]T` given a `[..]u32`
            t = t->TypeSlice.elem;
        }
        else if (t->kind == AST_TypeSlice && t->aux == 1 && type_kind(ts, at) == T_PTR &&
                 type_kind(ts, type_ref(ts, at)) == T_ARRAY)
        {
            at = type_ref(ts, type_ref(ts, at)); // `[..]T` given `&xs`
            t = t->TypeSlice.elem;
        }
        else if (t->kind == AST_TypePtr && inner->kind == AST_TypeSlice &&
                 type_kind(ts, at) == T_ARRAY)
        {
            at = type_ref(ts, at); // `out: *[]U` given `out`: (a reference to) the array
            t = inner->TypeSlice.elem;
        }
        else
        {
            return T_NONE;
        }
    }
    return T_NONE;
}

// The types the type variables have at this call, read from the arguments, in order.
static int infer_variables(Ck *c, Sym *fn, GenericInfo *g, Node *args, uint32_t at, TypeId *types)
{
    Mod *home = home_of_fn(c, fn);
    for (uint32_t j = 0; j < g->nvar; j++)
    {
        TypeId *slot = &types[g->n + j];
        *slot = T_NONE;
        int unknown = 0;
        Node *a = args;
        for (const Node *p = fn_params(c, fn); p && a; p = p->next, a = a->next)
        {
            if (!p->Param.type || (p->flags & AST_F_PATTERN) || p->Param.type->kind == AST_TypeFunc)
            {
                continue;
            }
            c->quiet++; // (the call's own check of its arguments reports what is wrong with them)
            TypeId got = check_expr(c, a);
            c->quiet--;
            TypeId t = got == T_INT_LIT ? T_NONE : infer_var(c, home, p->Param.type, got, g->var[j]);
            unknown |= got == T_NONE || got == T_EXTERN; // (a type this stage does not know)
            if (t == T_NONE || t == T_EXTERN)
            {
                continue; // (an untyped number takes the type the others give)
            }
            if (*slot != T_NONE && union_type(c, *slot) &&
                side_for(c, type_symbol(&c->ts, *slot), t) >= 0)
            {
                continue; // `vs.push("x")` on a vec of a union: the union's side
            }
            if (*slot != T_NONE && *slot != t)
            {
                ck_error(c, DIAG_GENERIC_VARIABLE_DIFFERS, a->tok, fn_name(fn),
                         ck_text(home, g->var[j]->tok), ck_type(c, t), ck_type(c, *slot));
                return 0;
            }
            *slot = t;
        }
        if (*slot == T_NONE && unknown)
        {
            ck_note_out(c, OUT_TYPEFNS); // an argument of a type not known here may give it
            return 0;
        }
        if (*slot == T_NONE && g->nfn)
        {
            continue; // a function given may give it, by its result
        }
        if (*slot == T_NONE)
        {
            ck_error(c, DIAG_GENERIC_VARIABLE_UNGIVEN, at, fn_name(fn),
                     ck_text(home, g->var[j]->tok), NULL, NULL);
            return 0;
        }
    }
    return 1;
}

// The function a call gives to the parameter `f: function(T): U` (a name, or a literal written
// there), made once per function given. The literal's parameters are typed by the signature
// (`v: v * 2` with T known), and what the function gives names the variables its signature has
// left (U). Its parameters and result must be the signature's (docs/comptime.md §61). NULL after
// saying what is wrong.
#define WANT_MAX 16
static Sym *function_argument(Ck *c, Sym *fn, GenericInfo *g, uint32_t j, Node *a, TypeId *types)
{
    Mod *home = home_of_fn(c, fn);
    const Node *ft = g->fparam[j]->Param.type;
    Spec tmp = {0}; // the variables as this call binds them so far
    tmp.home = home;
    tmp.g = g;
    memcpy(tmp.types, types, (g->n + g->nvar) * sizeof(TypeId));
    const Spec *old = c->binding;
    TypeId want[WANT_MAX];
    uint32_t nwant = 0;
    c->binding = &tmp;
    for (const Node *t = ft->TypeFunc.params; t && nwant < WANT_MAX; t = t->next)
    {
        want[nwant++] = resolve_type(c, home, t, fn->owner, 0);
    }
    TypeId want_ret = resolve_type(c, home, ft->TypeFunc.result, fn->owner, 0);
    c->binding = old;
    if (a->kind == AST_FnLit)
    {
        uint32_t i = 0;
        const Node *wt = ft->TypeFunc.params;
        for (const Node *q = a->kid[0]; q && wt; q = q->next, wt = wt->next, i++)
        {
            if (q->Param.type || (q->flags & AST_F_PATTERN) || i >= nwant || want[i] != T_NONE)
            {
                continue;
            }
            for (uint32_t v = 0; v < g->nvar; v++) // a variable of the parameter no argument gave
            {
                if (types[g->n + v] == T_NONE && type_names(home, wt, g->var[v]))
                {
                    ck_error(c, DIAG_GENERIC_FUNCTION_VARIABLE, q->tok, fn_name(fn),
                             ck_text(home, g->var[v]->tok), ck_text(c->m, q->tok), NULL);
                    return NULL;
                }
            }
        }
        i = 0;
        for (const Node *q = a->kid[0]; q; q = q->next, i++)
        {
            if (!q->Param.type && !(q->flags & AST_F_PATTERN) && i < nwant)
            {
                ck_info(c, q, 1)->type = want[i]; // `x: ...`: x is what the signature says
            }
        }
    }
    TypeId got = (a->kind == AST_FnLit || a->kind == AST_Ident) ? check_expr(c, a) : T_NONE;
    Sym *given = type_kind(&c->ts, got) == T_FUNC ? type_symbol(&c->ts, got) : NULL;
    if (!given)
    {
        ck_error(c, DIAG_GENERIC_FUNCTION_ARGUMENT, a->tok, fn_name(fn), NULL, NULL, NULL);
        return NULL;
    }
    uint32_t i = 0;
    const Node *gp = fn_params(c, given);
    for (; gp && i < nwant; gp = gp->next, i++)
    {
        TypeId pt = sym_param_type(c, given, gp);
        if (pt != want[i] && !(gp->flags & AST_F_PATTERN))
        {
            ck_error(c, DIAG_GENERIC_FUNCTION_PARAM_TYPE, a->tok, fn_name(fn), ck_type(c, pt),
                     ck_type(c, want[i]), NULL);
            return NULL;
        }
    }
    if (gp || i != nwant)
    {
        char *have = REGION_NEW(CHECK, char, 12), *wants = REGION_NEW(CHECK, char, 12);
        snprintf(have, 12, "%u", i + (gp ? 1 : 0));
        snprintf(wants, 12, "%u", nwant);
        ck_error(c, DIAG_GENERIC_FUNCTION_PARAM_COUNT, a->tok, fn_name(fn), have, wants, NULL);
        return NULL;
    }
    TypeId gr = fn_ret_type(c, given);
    if (want_ret == T_NONE && ft->TypeFunc.result) // a variable its result names: the function gives it
    {
        for (uint32_t v = 0; v < g->nvar; v++)
        {
            TypeId *slot = &types[g->n + v];
            TypeId t = *slot == T_NONE
                           ? infer_var(c, home, ft->TypeFunc.result, gr == T_INT_LIT ? T_INT : gr,
                                       g->var[v])
                           : T_NONE;
            *slot = t != T_NONE ? t : *slot;
        }
        memcpy(tmp.types, types, (g->n + g->nvar) * sizeof(TypeId));
        c->binding = &tmp;
        want_ret = resolve_type(c, home, ft->TypeFunc.result, fn->owner, 0);
        c->binding = old;
    }
    if (want_ret != T_VOID && want_ret != T_NONE && gr != T_NONE && !fits(c, gr, want_ret))
    {
        ck_error(c, DIAG_GENERIC_FUNCTION_RESULT, a->tok, fn_name(fn), ck_type(c, gr),
                 ck_type(c, want_ret), NULL);
        return NULL;
    }
    return given;
}

Sym *specialize(Ck *c, Sym *fn, GenericInfo *g, Node *args, uint32_t at)
{
    TypeId types[GEN_PARAMS]; // the `T: type` parameters', then the type variables'
    uint32_t lens[GEN_PARAMS];
    Sym *fns[GEN_PARAMS];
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
    ok = ok && infer_variables(c, fn, g, args, at, types);
    for (uint32_t j = 0; j < g->nfn && ok; j++) // a function: typed by the others, then it gives
    {
        Node *a = args;
        for (uint32_t i = 0; a && i < g->findex[j]; i++)
        {
            a = a->next;
        }
        fns[j] = a ? function_argument(c, fn, g, j, a, types) : NULL;
        ok = fns[j] != NULL;
    }
    for (uint32_t v = 0; v < g->nvar && ok && g->nfn; v++) // (what the functions did not give)
    {
        if (types[g->n + v] == T_NONE)
        {
            ck_error(c, DIAG_GENERIC_VARIABLE_UNGIVEN, at, fn_name(fn),
                     ck_text(home_of_fn(c, fn), g->var[v]->tok), NULL, NULL);
            ok = 0;
        }
    }
    return ok ? spec_made(c, fn, g, types, lens, fns, at) : NULL;
}

Sym *spec_now(const Ck *c, Sym *s)
{
    return s && s->spec ? c->specs.data[s->spec - 1]->fn : s;
}

// In the order the body asked for them: one that a body before it asked for too is that one from
// here on, by its number (spec_now); another is the program's next.
void specs_join(Ck *c, Spec *const *own, uint32_t n, const OwnGeneric *asked, uint32_t nasked,
                TypesJoin *types)
{
    for (uint32_t k = 0; k < n; k++)
    {
        Spec *sp = own[k];
        const GenericInfo *g = sp->g;
        types_join_to(&c->ts, types, sp->types_before);
        for (uint32_t i = 0; i < g->n + g->nvar; i++)
        {
            sp->types[i] = types_joined(types, sp->types[i]);
        }
        for (uint32_t i = 0; i < g->nfn; i++)
        {
            sp->fns[i] = spec_now(c, sp->fns[i]);
        }
        sp->hash = spec_hash(sp->of, g, sp->types, sp->lens, sp->fns);
        const Spec *found = spec_find(c, sp->hash, sp->of, g, sp->types, sp->lens, sp->fns);
        if (!found)
        {
            spec_add(c, sp);
            continue;
        }
        sp->fn->spec = found->fn->spec;
        for (uint32_t i = 0; i < types->log->nsyms; i++) // (a type of the body is the function's)
        {
            types->syms[i] = types->syms[i] == sp->fn ? found->fn : types->syms[i];
        }
    }
    types_join_to(&c->ts, types, types->log->ntypes);
    for (uint32_t i = 0; i < nasked; i++)
    {
        generic_of(c, asked[i].fn);
    }
    for (uint32_t k = 0; k < n; k++)
    {
        Spec *sp = own[k];
        if (c->specs.data[sp->fn->spec - 1] == sp)
        {
            sp->g = generic_of(c, sp->of);
            sp->fn->next_overload = spec_now(c, sp->fn->next_overload);
            spec_count(c, sp);
        }
    }
}

void spec_check(Ck *c, uint32_t id)
{
    const Spec *sp = spec_by_id(c, id);
    c->spec_id = id;
    c->binding = sp;
    check_callable(c, sp->of->decl, sp->of->owner, sp->fn);
    c->binding = NULL;
    c->spec_id = 0;
}

// Each specialization made, checked once, where its generic is written, after the last body: the
// ones there are are a round, and the ones made while they are checked are the next.
void specs_drain(Ck *c)
{
    while (c->spec_head < c->specs.len)
    {
        uint32_t from = c->spec_head;
        c->spec_head = c->specs.len;
        specs_check(c, from, c->spec_head);
    }
}

// ---- a constant assert of a specialization ----------------------------------------------------

// A condition known while compiling: `true`, `false`, or a comparison of two exact values.
static int constant_bool(Ck *c, const Node *n, int *out)
{
    if (n->kind == AST_ParenGroup)
    {
        return constant_bool(c, n->ParenGroup.expr, out);
    }
    if (n->kind == AST_Ident && (ck_tok_is(c->m, n->tok, "true") || ck_tok_is(c->m, n->tok, "false")) &&
        !ck_info(c, n, 0)->ref)
    {
        *out = ck_tok_is(c->m, n->tok, "true");
        return 1;
    }
    Exact a, b;
    if (n->kind != AST_BinOp || !exact_value(c, c->m, n->BinOp.left, &a) ||
        !exact_value(c, c->m, n->BinOp.right, &b))
    {
        return 0;
    }
    switch (ck_tok(c->m, n->tok)->kind)
    {
    case TOK_CMP:
        *out = a == b;
        return 1;
    case TOK_NEQ:
        *out = a != b;
        return 1;
    case TOK_LT:
        *out = a < b;
        return 1;
    case TOK_GT:
        *out = a > b;
        return 1;
    case TOK_LE:
        *out = a <= b;
        return 1;
    case TOK_GE:
        *out = a >= b;
        return 1;
    default:
        return 0;
    }
}

// `assert(cond)` of std in the body of a function made once per type, cond known while compiling
// and false for what this one was made for (`assert(sizeof(B) == 1)` with B a u32): an error at the
// call that made it, where the wrong type came from (as v2, study R27). Once for each specialization.
void spec_constant_assert(Ck *c, const Node *call, const Sym *fn)
{
    const Spec *sp = c->fn ? spec_of(c, c->fn) : NULL;
    const Node *cond = call->Call.args;
    int ok;
    if (!sp || sp->told || !cond || fn->len != 6 || memcmp(fn->name, "assert", 6) != 0 ||
        !mod_at(c->ms, fn->unit)->in_std || !constant_bool(c, cond, &ok) || ok)
    {
        return;
    }
    ck_alone(c); // (it is reported: nothing of it is written before)
    ((Spec *)sp)->told = 1;
    const Token *open = ck_tok(c->m, call->Call.callee->tok + 1);
    const Token *close = open->kind == TOK_LPAREN && open->match ? ck_tok(c->m, open->match) : NULL;
    const char *from = c->m->unit.src + open->start + 1;
    int text = close && c->m->unit.src + close->start > from ? (int)(c->m->unit.src + close->start - from) : 0;
    char bound[160];
    size_t at = 0;
    bound[0] = 0;
    for (uint32_t i = 0; i < sp->g->n + sp->g->nvar && at < sizeof(bound) - 40; i++)
    {
        const Node *name = i < sp->g->n ? sp->g->param[i] : sp->g->var[i - sp->g->n];
        at += (size_t)snprintf(bound + at, sizeof(bound) - at, "%s%s is %s", at ? ", " : ": ",
                               ck_text(sp->home, name->tok), ck_type(c, sp->types[i]));
    }
    uint32_t line, col;
    diag_position(c->m->file, ck_tok(c->m, call->Call.callee->tok)->start, &line, &col);
    reads_own_place();
    char *place = REGION_NEW(CHECK, char, 600), *what = REGION_NEW(CHECK, char, 200);
    snprintf(place, 600, "%s:%u", c->m->unit.path, line);
    snprintf(what, 200, "%.*s", text, from);
    Mod *saved = c->m;
    c->m = sp->call_mod;
    ck_error(c, DIAG_ASSERT_FALSE_CALL, sp->call_tok, fn_name(sp->of), what, bound, place);
    c->m = saved;
}
