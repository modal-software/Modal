// typefn.c (v3): types made by type functions (docs/comptime.md, the owner's R47). `pair(T: type):
// struct { T a, T b }` gives a struct for each set of types: `pair(u8)` is a struct of its own, made
// once from the function's struct, with T the type given. The same function and types are the same
// struct, so two ids never stand for one type (type_sym interns by the symbol).
//
// Where v2 writes the struct's text into a unit of its own, here the symbol is a copy of the
// function's struct: its declaration (the members, shared), its scope of members, and the types
// it was made for. A name written in that struct is read where the function is (the symbol's unit);
// one of the function's parameters is the type given (typefn_bound).
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

#define TYPEFN_PARAMS 8

struct TypeMade
{
    Sym *fn;   // the type function
    Sym *made; // the struct
    uint32_t n;
    const Node *param[TYPEFN_PARAMS]; // its parameters, `T: type`
    TypeId types[TYPEFN_PARAMS];
};

static Mod *home_of(const Ck *c, const Sym *s)
{
    return mod_at(c->ms, s->unit);
}

// Reports at a token of `home` (which is not always the unit being checked).
static void error_in(Ck *c, Mod *home, DiagCode code, uint32_t tok, const char *a0, const char *a1,
                     const char *a2, const char *a3)
{
    Mod *saved = c->m;
    c->m = home;
    ck_error(c, code, tok, a0, a1, a2, a3);
    c->m = saved;
}

static int is_type_param(const Mod *home, const Node *p)
{
    const Node *t = p->Param.type;
    return t && t->kind == AST_TypeName && !t->aux && ck_tok_is(home, t->tok, "type");
}

static TypeMade *find_made(Ck *c, Sym *fn, const TypeId *types, uint32_t n)
{
    for (uint32_t i = 0; i < c->made.len; i++)
    {
        TypeMade *m = c->made.data[i];
        if (m->fn == fn && m->n == n && !memcmp(m->types, types, n * sizeof(TypeId)))
        {
            return m;
        }
    }
    return NULL;
}

const Sym *typefn_made(const Ck *c, uint32_t i)
{
    return i < c->made.len ? c->made.data[i]->made : NULL;
}

// The struct `fn` gives for these types, made when it is not yet. NULL: an error was reported.
static Sym *make(Ck *c, Mod *at, uint32_t tok, Sym *fn, const TypeId *types, uint32_t n, int loud)
{
    TypeMade *found = find_made(c, fn, types, n);
    if (found)
    {
        return found->made;
    }
    Mod *home = home_of(c, fn);
    const Node *decl = fn->decl;
    uint32_t np = 0;
    const Node *params[TYPEFN_PARAMS];
    for (const Node *p = decl->TypefnDecl.params; p; p = p->next)
    {
        if (np == TYPEFN_PARAMS || !is_type_param(home, p))
        {
            if (loud)
            {
                error_in(c, home, DIAG_TYPE_FUNCTION_PARAMS, p->tok, NULL, NULL, NULL, NULL);
            }
            return NULL;
        }
        params[np++] = p;
    }
    if (np != n)
    {
        if (loud)
        {
            char a[24], b[24];
            snprintf(a, sizeof a, "%u type%s", np, np == 1 ? "" : "s");
            snprintf(b, sizeof b, "%u %s", n, n == 1 ? "is" : "are");
            error_in(c, at, DIAG_TYPE_FUNCTION_COUNT, tok, ck_text(home, fn->tok),
                     ck_text_n(a, (uint32_t)strlen(a)), ck_text_n(b, (uint32_t)strlen(b)), NULL);
        }
        return NULL;
    }
    ck_alone(c);
    Node *body = decl->TypefnDecl.body;
    Node *sd = new_StructDecl(fn->tok, body->TypeStruct.members);
    sd->aux = body->aux;
    TypeMade *m = REGION_ZNEW(CHECK, TypeMade, 1);
    m->fn = fn;
    m->n = n;
    memcpy(m->param, params, np * sizeof(Node *));
    memcpy(m->types, types, n * sizeof(TypeId));
    VEC_PUSH(CHECK, &c->made, m);
    // (listed before its members are declared: a field of `pair(T)` that names it finds this one)
    Sym *made = resolve_made_struct(&home->r, fn->tok, sd);
    made->unit = fn->unit;
    made->made = c->made.len;
    m->made = made;
    return made;
}

TypeId typefn_apply(Ck *c, Mod *home, const Node *tn, Sym *owner, int loud)
{
    TypeId given[TYPEFN_PARAMS];
    uint32_t n = 0;
    for (const Node *a = tn->TypeApply.args; a; a = a->next)
    {
        TypeId at = resolve_type(c, home, a, owner, loud);
        if (at == T_NONE || n == TYPEFN_PARAMS)
        {
            return T_NONE;
        }
        if (at == T_EXTERN) // a type variable, or a type of another module: not known here
        {
            if (!type_variable(c, home, a)) // (a variable: a generic function reads its own)
            {
                ck_note_out(c, OUT_TYPEFNS);
            }
            return T_NONE;
        }
        given[n++] = at;
    }
    const Token *t = ck_tok(home, tn->tok);
    Sym *fn = resolve_target(c, scope_find(home->r.scope, home->unit.src + t->start, t->len));
    if (!fn || fn->kind != SYM_TYPEFN)
    {
        if (loud)
        {
            error_in(c, home, DIAG_NOT_TYPE_FUNCTION, tn->tok, ck_text(home, tn->tok), NULL, NULL,
                     NULL);
        }
        return T_NONE;
    }
    Sym *made = make(c, home, tn->tok, fn, given, n, loud);
    return made ? type_sym(&c->ts, T_STRUCT, made) : T_NONE;
}

// `pair(u8)` written where a value goes (`sizeof(pair(u8))`): its arguments are names of types.
TypeId typefn_call(Ck *c, Sym *fn, const Node *call)
{
    TypeId given[TYPEFN_PARAMS];
    uint32_t n = 0;
    for (Node *a = call->Call.args; a; a = a->next)
    {
        TypeId at = argument_type(c, a);
        if (at == T_NONE && a->kind == AST_Call)
        {
            TypeId made = check_expr(c, a); // `pair(pair(u8))`
            at = type_kind(&c->ts, made) == T_TYPE ? type_make(&c->ts, T_STRUCT, type_ref(&c->ts, made))
                                                  : T_NONE;
        }
        if (at == T_NONE || n == TYPEFN_PARAMS)
        {
            ck_error(c, DIAG_TYPE_FUNCTION_GIVEN, a->tok, ck_text(c->m, call->Call.callee->tok),
                     NULL, NULL, NULL);
            return T_NONE;
        }
        given[n++] = at;
    }
    Sym *made = make(c, c->m, call->Call.callee->tok, fn, given, n, 1);
    return made ? type_sym(&c->ts, T_TYPE, made) : T_NONE;
}

TypeId typefn_bound(Ck *c, const Mod *home, Sym *owner, uint32_t tok)
{
    for (const Sym *o = owner; o; o = o->owner)
    {
        if (!o->made)
        {
            continue;
        }
        const TypeMade *m = c->made.data[o->made - 1];
        if (home != home_of(c, o))
        {
            continue;
        }
        for (uint32_t i = 0; i < m->n; i++)
        {
            if (same_text(home, tok, m->param[i]->tok))
            {
                return m->types[i];
            }
        }
    }
    return T_NONE;
}

Sym *typefn_of(Ck *c, TypeId t, const TypeId **types, uint32_t *n)
{
    if (type_kind(&c->ts, t) != T_STRUCT || !type_symbol(&c->ts, t)->made)
    {
        return NULL;
    }
    const TypeMade *m = c->made.data[type_symbol(&c->ts, t)->made - 1];
    *types = m->types;
    *n = m->n;
    return m->fn;
}

// The fields of each struct made are checked once, where the function is written (as v2 checks the
// unit it makes), with T the type given.
void typefn_drain(Ck *c)
{
    for (; c->made_head < c->made.len; c->made_head++)
    {
        TypeMade *m = c->made.data[c->made_head];
        Sym *st = m->made;
        begin_unit(c, home_of(c, st));
        for (Node *f = st->decl->StructDecl.members; f; f = f->next)
        {
            if (f->kind == AST_FieldDecl)
            {
                check_field_decl(c, f, st);
            }
        }
    }
}

// The function `name` of the file that declares the type function of a struct it made (a made
// type's methods are written beside the function: `push(xs: *pair(T), v: T)`), as an array's are
// std's. NULL when t is no such struct (or a reference to one), or the file has none. std's own
// (`vec`): its functions use type variables of std, which stay out (OUT_TYPEFNS, see make).
Sym *typefn_function(Ck *c, TypeId t, uint32_t name)
{
    t = type_kind(&c->ts, t) == T_PTR ? type_ref(&c->ts, t) : t;
    const TypeId *types;
    uint32_t n;
    Sym *fn = typefn_of(c, t, &types, &n);
    if (!fn)
    {
        return NULL;
    }
    Mod *home = home_of(c, fn);
    const Token *tk = ck_tok(c->m, name);
    Sym *s = scope_find(home->r.scope, c->m->unit.src + tk->start, tk->len);
    return s && s->kind == SYM_METHOD ? s : NULL;
}

// The call `made` (of a stage, `xs.(push: v)`, or of `xs.push(v)`) when the function takes a
// reference first: the value's place is given, `push(&xs, v)`, as a method call would. Only a place
// (a name, a field, an element) of a struct or an array; a reference is given as it is. `made` is
// the call as it reads, beside the tree: the `&` is a node of that call alone. `known`: the type of
// the first argument when the caller has it (T_NONE: it is checked here, quietly).
void stage_by_address(Ck *c, Node *made, Sym *fn, TypeId known)
{
    Node *arg = made->Call.args;
    const Node *p = fn_params(c, fn);
    if (!p || !arg || !p->Param.type || p->Param.type->kind != AST_TypePtr ||
        (arg->kind != AST_Ident && arg->kind != AST_Selector && arg->kind != AST_Index))
    {
        return;
    }
    TypeId at = known;
    if (at == T_NONE)
    {
        c->quiet++; // (the call checks its arguments: a mistake in this one is reported there)
        at = check_expr(c, arg);
        c->quiet--;
    }
    if (type_kind(&c->ts, at) != T_STRUCT && type_kind(&c->ts, at) != T_ARRAY)
    {
        return;
    }
    job_writes(c, &arg->next, sizeof arg->next);
    job_writes(c, &made->Call.args, sizeof made->Call.args);
    Node *amp = node_make(AST_UnaryOp, TOK_SYNTH_AMP, arg, NULL);
    amp->next = arg->next;
    arg->next = NULL;
    made->Call.args = amp;
}

// `xs.push(v)` of a struct a type function made: the call is `push(&xs, v)` of the function of the
// file that declares it, with the receiver first. It is made beside the tree and held in the
// call's NodeInfo (`made`); the callee is a name of that call alone, with the function as its ref.
static TypeId made_method_call(Ck *c, Node *call, Node *receiver, uint32_t name, Sym *fn,
                               TypeId base)
{
    Node *first = copy_node(receiver);
    first->next = call->Call.args; // (the arguments written are shared, not changed)
    if (receiver == call->Call.args) // `xs.(pop)`: the receiver is the first argument written
    {
        first->next = receiver->next;
    }
    Node *callee = node_make(AST_Ident, name, NULL, NULL);
    Node *made = new_Call(name, callee, first);
    made->flags |= AST_F_STAGED;
    ck_info(c, callee, 1)->ref = fn;
    ck_info(c, call, 1)->made = made;
    c->handled = c->handled == call ? made : c->handled; // what the call is asked is asked of it
    c->guard = c->guard == call ? made : c->guard;
    stage_by_address(c, made, fn, base);
    return call_function(c, made, name, fn);
}

TypeId typefn_method_call(Ck *c, Node *call, Sym *fn, TypeId base)
{
    Node *sel = call->Call.callee;
    return made_method_call(c, call, sel->Selector.target, sel->tok, fn, base);
}

// `xs.(pop)`: the stage that is a name alone is `pop(xs)`, written as a call of the value (flagged
// staged) to a name this file lacks; when xs is a struct a type function made, the name is a
// function of the file that declares it.
int typefn_stage_call(Ck *c, Node *call, TypeId *type)
{
    Node *value = call->Call.args;
    if (!(call->flags & AST_F_STAGED) || !value)
    {
        return 0;
    }
    c->quiet++;
    TypeId vt = check_expr(c, value);
    c->quiet--;
    Sym *fn = typefn_function(c, vt, call->Call.callee->tok);
    if (!fn)
    {
        return 0;
    }
    *type = made_method_call(c, call, value, call->Call.callee->tok, fn, vt);
    return 1;
}

// ---- type.each (module.c makes the structs; here their fields are typed) ----------------------

// The type of a field of a struct type.each made: its rule, written in the binding's file, applied to
// the type the field has in the struct it is made from (F of the rule).
int each_field_type(Ck *c, Sym *owner, const Node *tn, TypeId *out)
{
    const EachMade *row = c->ms->each.data[owner->each - 1];
    uint32_t i = 0;
    while (i < row->n && row->fields[i]->FieldDecl.type != tn)
    {
        i++;
    }
    if (i == row->n)
    {
        return 0;
    }
    Mod *from_home = home_of(c, row->from);
    TypeId was = resolve_type(c, from_home, row->types[i], row->from, 0);
    if (was == T_NONE)
    {
        *out = T_NONE;
        return 1;
    }
    const EachMade *saved = c->each_bind;
    TypeId saved_type = c->each_type;
    Mod *saved_m = c->m;
    c->each_bind = row;
    c->each_type = was;
    c->m = row->home; // (an error in the rule is in its file: said for the first field only)
    const Node *body = row->body;
    if (body->kind == AST_Ident) // a name written as a value: `u64`, `point`
    {
        Node *name = node_make(AST_TypeName, body->tok, NULL, NULL);
        *out = resolve_type(c, row->home, name, NULL, i == 0 && c->each_loud);
    }
    else
    {
        *out = resolve_type(c, row->home, body, NULL, i == 0 && c->each_loud);
    }
    c->m = saved_m;
    c->each_bind = saved;
    c->each_type = saved_type;
    return 1;
}

int each_binding(const Ck *c, const Node *decl)
{
    for (uint32_t i = 0; i < c->ms->each.len; i++)
    {
        if (c->ms->each.data[i]->binding == decl)
        {
            return 1;
        }
    }
    return 0;
}

void each_drain(Ck *c)
{
    for (; c->each_head < c->ms->each.len; c->each_head++)
    {
        const EachMade *row = c->ms->each.data[c->each_head];
        Sym *st = row->made;
        if (!st) // (no struct came of it)
        {
            continue;
        }
        begin_unit(c, home_of(c, st));
        c->each_loud = 1;
        for (Node *f = st->decl->StructDecl.members; f; f = f->next)
        {
            check_field_decl(c, f, st);
        }
        c->each_loud = 0;
    }
}
