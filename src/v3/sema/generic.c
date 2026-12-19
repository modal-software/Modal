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
    uint32_t nvar;    // the type variables the parameters name (types[n .. n + nvar) of a Spec)
    const Node *var[GEN_PARAMS]; // the first place that names each
};

struct Spec
{
    Sym *of, *fn;            // the generic function and the specialization
    Mod *home;               // where the generic is written: its names are read there
    const GenericInfo *g;    // what is bound
    TypeId types[GEN_PARAMS]; // the `T: type` parameters', then the type variables'
    uint32_t lens[GEN_PARAMS]; // the length each `[]T` parameter was made for
    uint32_t depth;          // specializations made inside one another down to this one
    uint8_t queued;
};

static Mod *home_of_fn(const Ck *c, const Sym *fn)
{
    return mod_at(c->ms, fn->unit);
}

static const Node *length_slice(const Mod *home, const Node *param);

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
        rank += o->kind == SYM_METHOD && o->owner == of->owner && o->len == of->len &&
                !memcmp(o->name, of->name, of->len);
    }
    return rank;
}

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

// `xs.len` of `xs: []T` in a specialization: the length it was made for (context.md §64).
int spec_bound_len(Ck *c, const Mod *home, const Node *target, uint64_t *out)
{
    const Spec *sp = c->fn ? spec_of(c, c->fn) : NULL;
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
    case AST_TypeFunc:
        return 0;
    case AST_TypeApply:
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
            if (!used && !home->in_std)
            {
                return NULL; // a type only the body uses (`size_of(T: type): T.size`): not made here yet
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
    for (const Node *p = fn_params(c, fn); p && !home->in_std; p = p->next) // (std's: as before)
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
    if (!g->n && !g->nlen && !g->nvar)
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
        names_one |= type_has_variable(c, home, shape);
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
                      uint32_t at);

// A clause set made once per type: the clause a pattern that does not match goes on to is made
// for the same types and lengths (each of its bindings is matched by its parameter's place, a type
// variable by its name). A next clause that is not generic stays as it is.
static void spec_next_clause(Ck *c, Spec *sp, uint32_t at)
{
    Sym *next = sp->of->next_overload;
    if (!next || next->kind != SYM_METHOD)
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
    sp->fn->next_overload = found ? spec_made(c, next, ng, types, lens, at) : NULL;
}

static Sym *spec_made(Ck *c, Sym *fn, GenericInfo *g, const TypeId *types, const uint32_t *lens,
                      uint32_t at)
{
    for (uint32_t i = 0; i < c->specs.len; i++)
    {
        Spec *s = c->specs.data[i];
        if (s->of == fn && !memcmp(s->types, types, (g->n + g->nvar) * sizeof(TypeId)) &&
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
    memcpy(sp->types, types, (g->n + g->nvar) * sizeof(TypeId));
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
        if (*slot == T_NONE)
        {
            ck_error(c, DIAG_GENERIC_VARIABLE_UNGIVEN, at, fn_name(fn),
                     ck_text(home, g->var[j]->tok), NULL, NULL);
            return 0;
        }
    }
    return 1;
}

Sym *specialize(Ck *c, Sym *fn, GenericInfo *g, Node *args, uint32_t at)
{
    TypeId types[GEN_PARAMS]; // the `T: type` parameters', then the type variables'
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
    ok = ok && infer_variables(c, fn, g, args, at, types);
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
