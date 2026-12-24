// slices.c (v3): what a value of a type that holds memory allows without an analysis of the body:
// slices (`xs[a..]`, `&xs[a..]`), a struct's nameless field (its body), `==` of two structs, and
// the rule that says which types own memory (R54). The analyses of moves and views are in moves.c
// and views.c.
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

// ---- the types that own memory (R54)

// A struct with a writable slice field (`*[..]T`, named or its body) owns the memory the slice
// views, as does a struct holding one by value, and an array of them: the rule is the type's
// shape, no word says it.
int type_owns(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    while (type_kind(ts, t) == T_ARRAY)
    {
        t = type_ref(ts, t);
    }
    if (type_kind(ts, t) != T_STRUCT)
    {
        return 0;
    }
    Sym *st = type_symbol(ts, t);
    uint8_t known = fact_known(c, st, FACT_OWNS);
    if (known)
    {
        return known == 3;
    }
    if (!st->decl)
    {
        return 0;
    }
    fact_keep(c, st, FACT_OWNS, 1); // (a struct holding itself by value is reported elsewhere)
    int owns = 0;
    for (const Node *m = st->decl->StructDecl.members; m && !owns; m = m->next)
    {
        if (m->kind == AST_FieldDecl && !(m->flags & AST_F_PLACED))
        {
            TypeId ft = member_type(c, st, m);
            owns = type_kind(ts, ft) == T_DYN_MUT || type_owns(c, ft);
        }
    }
    fact_keep(c, st, FACT_OWNS, owns ? 3 : 2);
    return owns;
}

// ---- a struct's body: its nameless field

// The symbol of a field's declaration.
Sym *field_of_decl(Ck *c, Sym *st, const Node *decl)
{
    const Mod *home = mod_at(c->ms, st->unit);
    const Token *t = ck_tok(home, decl->tok);
    for (Sym *s = scope_find(st->members, home->unit.src + t->start, t->len); s; s = s->next)
    {
        if (s->kind == SYM_FIELD && s->decl == decl)
        {
            return s;
        }
    }
    return NULL;
}

// The type of a struct's member. A side of a result's union was made with its type: read again, the
// `T` of `f(v: T): T, text` would be a name that says nothing outside of the one it was made in.
TypeId member_type(Ck *c, Sym *st, const Node *decl)
{
    if (st->id >= SYM_ID_UNION && decl->FieldDecl.type->kind != AST_Side)
    {
        return field_of_decl(c, st, decl)->vtype;
    }
    return resolve_type(c, mod_at(c->ms, st->unit), decl->FieldDecl.type, st, 0);
}

// A struct's nameless field, its body: of t, a struct or a reference to one. NULL if none.
Sym *body_field(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    if (type_kind(ts, t) == T_PTR)
    {
        t = type_ref(ts, t);
    }
    if (type_kind(ts, t) != T_STRUCT)
    {
        return NULL;
    }
    Sym *st = type_symbol(ts, t);
    if (!st->decl)
    {
        return NULL;
    }
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind == AST_FieldDecl && m->aux == FIELD_BODY)
        {
            return field_of_decl(c, st, m);
        }
    }
    return NULL;
}

// `xs` whose type is a struct with a body, where an array or a slice is read (`xs[i]`, `xs.len`,
// `xs[a..]`, `for x: xs`): the body instead. The fact is kept on the node that holds it (the tree
// is not rewritten). Returns the body's type, or the value's own when it has none.
TypeId to_body(Ck *c, const Node *parent, TypeId type)
{
    Sym *body = body_field(c, type);
    if (!body)
    {
        return type;
    }
    ck_info(c, parent, 1)->body = body;
    return value_type(c, body);
}

// `x[i]` and `x[a..]` of a struct with a body are two steps down a place: the element of the body,
// and the body of x. The type of the body; T_NONE when x is indexed itself.
TypeId body_step(Ck *c, const Node *n)
{
    const NodeInfo *i = n->kind == AST_Index ? ck_info(c, n, 0) : NULL;
    return i && i->body ? value_type(c, i->body) : T_NONE;
}

// The checks of a struct's nameless field.
void check_body_decl_field(Ck *c, Node *decl, Sym *owner, TypeId declared)
{
    const Types *ts = &c->ts;
    if (declared != T_NONE && !type_is_slice(ts, declared) && type_kind(ts, declared) != T_ARRAY)
    {
        ck_error(c, DIAG_BODY_NOT_ARRAY, decl->tok, ck_type(c, declared), NULL, NULL, NULL);
    }
    Sym *body = body_field(c, type_sym(&c->ts, T_STRUCT, owner));
    if (body && body != field_of_decl(c, owner, decl))
    {
        ck_error(c, DIAG_BODY_TWICE, decl->tok, NULL, NULL, NULL, NULL);
    }
}

// ---- `xs[a..]`

TypeId check_slice(Ck *c, Node *n, TypeId base)
{
    const Types *ts = &c->ts;
    if (type_kind(ts, base) == T_PTR && type_kind(ts, type_ref(ts, base)) == T_ARRAY)
    {
        base = type_ref(ts, base);
    }
    if (type_kind(ts, base) != T_ARRAY && !type_is_slice(ts, base))
    {
        ck_error(c, base == T_STR ? DIAG_SLICE_BYTES : DIAG_SLICE_WHAT, n->tok, ck_type(c, base),
                 NULL, NULL, NULL);
        return T_NONE;
    }
    Exact k;
    int known = exact_value(c, c->m, n->Index.index, &k);
    int from = (n->aux & INDEX_FROM) != 0;
    // a start may be the length (an empty slice); an end is an element's index, taken
    Exact past = from ? (Exact)type_len(ts, base) : (Exact)type_len(ts, base) - 1;
    if (known && type_kind(ts, base) == T_ARRAY && (k < 0 || k > past))
    {
        char *v = REGION_NEW(CHECK, char, 32), *hi = REGION_NEW(CHECK, char, 32);
        snprintf(v, 32, "%lld", (long long)k);
        snprintf(hi, 32, "%lld", (long long)past);
        ck_error(c, DIAG_SLICE_PAST, n->Index.index->tok,
                 from ? "the slice's start" : "the slice's end", v, ck_type(c, base), hi);
    }
    if (!known || type_is_slice(ts, base))
    {
        fx_panic(c, PANIC_INDEX); // a bound only the running program knows, or a slice of a slice
    }
    // a writing one's slices write
    return type_make(&c->ts, type_kind(ts, base) == T_DYN_MUT ? T_DYN_MUT : T_DYN,
                     type_ref(ts, base));
}

// `&x[1..]`: a slice that writes (as Rust's `&mut y[1..]`), of an array the function may change: a
// mutable local or parameter (type-first), what a pointer points to, or a slice that writes.
// 0 after saying why not.
int writable_slice(Ck *c, Node *n)
{
    const Types *ts = &c->ts;
    while (n->kind == AST_ParenGroup)
    {
        n = n->ParenGroup.expr;
    }
    if (n->kind != AST_Index || !(n->aux & (INDEX_FROM | INDEX_TO)))
    {
        ck_error(c, DIAG_WRITE_SLICE_NEEDS_SLICE, n->tok, NULL, NULL, NULL, NULL);
        return 0;
    }
    Node *of = n->Index.target;
    while (of->kind == AST_ParenGroup)
    {
        of = of->ParenGroup.expr;
    }
    const NodeInfo *bi = ck_info(c, of, 0);
    TypeId base = bi ? bi->type : T_NONE;
    TypeId body = body_step(c, n);
    if (body != T_NONE) // `&x[1..]` of a struct is of its body: a field, and no name of its own
    {
        base = body;
    }
    if (type_kind(ts, base) == T_DYN_MUT ||
        (type_kind(ts, base) == T_PTR && type_kind(ts, type_ref(ts, base)) == T_ARRAY))
    {
        return 1;
    }
    if (of->kind == AST_Index && (of->aux & (INDEX_FROM | INDEX_TO)))
    {
        return writable_slice(c, of); // `&x[1..][..2]`: x's
    }
    if (type_kind(ts, base) == T_ARRAY && of->kind == AST_Ident && body == T_NONE)
    {
        int at = local_find(c, of->tok);
        if (at >= 0 && c->locals.data[at].mut)
        {
            return 1;
        }
        ck_error(c, DIAG_WRITE_SLICE_IMMUTABLE, of->tok, ck_text(c->m, of->tok), NULL, NULL, NULL);
        return 0;
    }
    ck_error(c, DIAG_WRITE_SLICE_OF, body == T_NONE ? of->tok : n->Index.target->tok, NULL, NULL,
             NULL, NULL);
    return 0;
}

// ---- `==` of two structs

// The first field `==` of a struct cannot compare: its type, and its path (`in.name`) in path;
// T_NONE when every one is a number, a bool, a struct of those or an array of them. An owner is
// not compared (*owner 1).
static TypeId eq_refusal(Ck *c, TypeId t, char *path, size_t size, int *owner, const Within *out)
{
    const Types *ts = &c->ts;
    while (type_kind(ts, t) == T_ARRAY)
    {
        t = type_ref(ts, t);
    }
    if (type_is_int(t) || t == T_BOOL)
    {
        return T_NONE;
    }
    if (type_kind(ts, t) != T_STRUCT)
    {
        return t;
    }
    Sym *st = type_symbol(ts, t);
    if (is_within(out, st))
    {
        return T_NONE;
    }
    Within here = {st, out};
    Mod *home = mod_at(c->ms, st->unit);
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind != AST_FieldDecl)
        {
            continue;
        }
        TypeId ft = member_type(c, st, m);
        char inner[200] = "";
        int owns = type_owns(c, ft);
        TypeId bad = owns ? ft : eq_refusal(c, ft, inner, sizeof(inner), owner, &here);
        if (owns)
        {
            *owner = 1; // an owner (R60): its memory is its own, whatever two of them hold
        }
        if (bad != T_NONE)
        {
            const Token *f = ck_tok(home, m->tok);
            if (m->aux == FIELD_BODY)
            {
                snprintf(path, size, "<body>%s%s", *inner ? "." : "", inner);
            }
            else
            {
                snprintf(path, size, "%.*s%s%s", (int)f->len, home->unit.src + f->start,
                         *inner ? "." : "", inner);
            }
            return bad;
        }
    }
    return T_NONE;
}

TypeId struct_eq_refusal(Ck *c, TypeId t, char *path, size_t size, int *owner)
{
    return eq_refusal(c, t, path, size, owner, NULL);
}
