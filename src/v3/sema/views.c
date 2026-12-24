// views.c (v3): the part of R69 a body decides on its own: memory that ends with the function or
// its block (an array local, a copy given by value, `[n]T buf`), and where a view of it may go.
// A view of such memory kept in the result, a field, a module's variable or a local declared before
// it is an error here. What a view a *call* gives back or keeps may be (R69, R71) is a fact of the
// call graph and is settled after the bodies (see check_set).
#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

const char the_result[] = "the result";

static TypeId type_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->type : T_NONE;
}

Local *local_named(Ck *c, const Node *id)
{
    if (id->kind != AST_Ident)
    {
        return NULL;
    }
    int at = local_find(c, id->tok);
    return at >= 0 ? &c->locals.data[at] : NULL;
}

// Can a value of type t view memory: a view, a reference, a struct that holds one, an array of
// them.
static int vw_carries(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    switch (type_kind(ts, t))
    {
    case T_SLICE:
    case T_PTR:
        return 1;
    case T_ARRAY:
        return vw_carries(c, type_ref(ts, t));
    case T_STRUCT:
    {
        Sym *st = type_symbol(ts, t);
        uint8_t said = fact_known(c, st, FACT_CARRIES);
        if (said)
        {
            return said == 2;
        }
        if (!st->decl)
        {
            return 1;
        }
        fact_keep(c, st, FACT_CARRIES, 1); // (one that holds itself by value: an error of its own)
        int carries = 0, known = 1;
        for (const Node *m = st->decl->StructDecl.members; m && !carries; m = m->next)
        {
            if (m->kind != AST_FieldDecl)
            {
                continue;
            }
            TypeId ft = member_type(c, st, m);
            TypeKind k = type_kind(ts, ft);
            known &= k != T_NONE;
            carries = k == T_NONE || k == T_EXTERN || k == T_FUNC || vw_carries(c, ft);
        }
        fact_keep(c, st, FACT_CARRIES, !known ? 0 : carries ? 2 : 1);
        return carries;
    }
    default:
        return type_is_slice(ts, t);
    }
}

int vw_carries_type(Ck *c, TypeId t)
{
    return vw_carries(c, t);
}

// A struct that holds an array by value, itself or in a struct it holds: a view of that array is of
// the struct's memory.
static int has_array(Ck *c, TypeId t, const Within *out)
{
    const Types *ts = &c->ts;
    if (type_kind(ts, t) != T_STRUCT)
    {
        return 0;
    }
    Sym *st = type_symbol(ts, t);
    if (!st->decl || is_within(out, st))
    {
        return 0;
    }
    Within here = {st, out};
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind != AST_FieldDecl)
        {
            continue;
        }
        TypeId ft = member_type(c, st, m);
        if (type_kind(ts, ft) == T_ARRAY || has_array(c, ft, &here))
        {
            return 1;
        }
    }
    return 0;
}

int holds_array(Ck *c, TypeId t)
{
    return has_array(c, t, NULL);
}

static const Node *through_parens(const Node *n)
{
    while (n->kind == AST_ParenGroup)
    {
        n = n->ParenGroup.expr;
    }
    return n;
}

// e, put in a place of type want, keeps a view of memory of this function's (Local.dies): the
// local that is that memory, or holds a view of it; *at: the expression that does. A struct
// literal keeps what its fields keep. NULL: nothing such.
Local *kept_view_of(Ck *c, const Node *e, TypeId want, const Node **at)
{
    if (!c->heap_on)
    {
        return NULL;
    }
    const Types *ts = &c->ts;
    e = through_parens(e);
    if (e->kind == AST_StructLit && e->aux == 0)
    {
        for (const Node *f = e->StructLit.inits; f; f = f->next)
        {
            const NodeInfo *fi = ck_info(c, f, 0);
            Sym *field = fi ? fi->ref : NULL;
            TypeId ft = field && field->kind == SYM_FIELD ? symbol_type(c, field) : T_NONE;
            Local *l = kept_view_of(c, f->FieldInit.value, ft, at);
            if (l)
            {
                return l;
            }
        }
        return NULL;
    }
    if (e->kind == AST_Match) // `if k { 0: "x", _: a[1..] }`: it is what any arm's value is
    {
        for (const Node *arm = e->Match.arms; arm; arm = arm->next)
        {
            Local *l =
                !is_statement(arm->Arm.result) ? kept_view_of(c, arm->Arm.result, want, at) : NULL;
            if (l)
            {
                return l;
            }
        }
        // (`s.("": "-")`: s itself, where no arm takes it)
        return (e->aux & MATCH_PARTIAL) && e->Match.subject
                   ? kept_view_of(c, e->Match.subject, want, at)
                   : NULL;
    }
    TypeId t = type_at(c, e);
    const Node *root = e, *r = e;
    // through `&`, a slice `x[a..]`, a field of a struct held by value (`h.b`) and an element of an
    // array held by value (`names[0]`)
    for (;;)
    {
        const Node *next = NULL;
        if (r->kind == AST_UnaryOp && ck_tok(c->m, r->tok)->kind == TOK_AMP)
        {
            next = r->UnaryOp.operand;
        }
        else if (r->kind == AST_Index)
        {
            const TypeId body = body_step(c, r), of = type_at(c, r->Index.target);
            if (((r->aux & (INDEX_FROM | INDEX_TO)) || type_kind(ts, body ? body : of) == T_ARRAY) &&
                (!body || type_kind(ts, of) == T_STRUCT))
            {
                next = r->Index.target;
            }
        }
        else if (r->kind == AST_ParenGroup)
        {
            next = r->ParenGroup.expr;
        }
        else if (r->kind == AST_Selector &&
                 type_kind(ts, type_at(c, r->Selector.target)) == T_STRUCT)
        {
            next = r->Selector.target;
        }
        if (!next)
        {
            break;
        }
        root = r = next;
    }
    Local *l = local_named(c, root);
    if (!l || !l->dies)
    {
        return NULL;
    }
    // it views that memory (a view, or a struct or an array holding one: `r[0] = buf[..1]`)
    int holder = l->dies_tok != l->tok;
    if (view_type(c, want) || view_type(c, t) ||
        (holder && (type_kind(ts, t) == T_STRUCT || type_kind(ts, t) == T_ARRAY) &&
         vw_carries(c, t)))
    {
        *at = e;
        return l;
    }
    return NULL;
}

// The local just declared (or l) has memory of this function's, of this kind.
void dies_mark(Ck *c, Local *l, int kind)
{
    l->dies = (uint8_t)kind;
    l->dies_tok = l->tok;
    l->dies_base = l->block;
    c->heap_on = 1;
}

// The error: what `at` views (l's memory), and that it is not kept in `where` (or in the local
// place, declared before that memory's block).
static void view_error(Ck *c, Local *l, const Node *at, const char *where, const Local *place)
{
    const char *text = value_text(c, at);
    const char *r = ck_text(c->m, l->dies_tok);
    if (l->dies == DIES_GIVEN && !place)
    {
        ck_error(c, DIAG_VIEW_GIVEN, at->tok, text ? text : "this slice", where, NULL, NULL);
        return;
    }
    const char *what = l->dies == DIES_LOCAL ? "an array local to this function"
                       : l->dies == DIES_COPY
                           ? "a type-first parameter, the function's own copy of the caller's array"
                       : l->dies == DIES_STRUCT
                           ? "a struct of this function's (a local, or a parameter given by value) "
                             "that holds the array"
                           : "an array whose length is known when it runs";
    char *head = REGION_NEW(CHECK, char, 400);
    // `a` itself (`return a` as a []u8): "'a' is ...; a view of it"; else "'v' views 'a', ..."
    int itself = text && !strcmp(text, r);
    if (itself)
    {
        snprintf(head, 400, "'%s' is %s", r, what);
    }
    else
    {
        int amp = at->kind == AST_UnaryOp && ck_tok(c->m, at->tok)->kind == TOK_AMP;
        const char *unnamed = !amp                                     ? "this slice"
                              : at->UnaryOp.operand->kind == AST_Index ? "this writable slice"
                                                                       : "this reference";
        snprintf(head, 400, "%s%s%s views '%s', %s", text ? "'" : "", text ? text : unnamed,
                 text ? "'" : "", r, what);
    }
    const char *it = itself ? "a view of it" : "it";
    if (place)
    {
        ck_error(c, DIAG_VIEW_PLACE, at->tok, head, ck_text(c->m, place->tok), it, r);
        // (the reference the slice makes is said once the calls are settled: vw_bind)
    }
    else if (l->dies == DIES_LOCAL)
    {
        ck_error(c, DIAG_VIEW_LOCAL, at->tok, head, it, where, NULL);
    }
    else if (l->dies == DIES_STRUCT)
    {
        ck_error(c, DIAG_VIEW_STRUCT, at->tok, head, it, where, r);
    }
    else
    {
        ck_error(c, DIAG_VIEW_COPY, at->tok, head, it, where, r);
    }
}

// The local that p, bound once (`p := &b`), refers to: NULL when it may be another's memory.
static Local *referred(Ck *c, const Local *p)
{
    return p->refers && p->refers - 1 < c->locals.len ? &c->locals.data[p->refers - 1] : NULL;
}

// The local that a place (`h.b`, `h.items[i]`) is part of, held by value; NULL when the place is
// reached through a reference or a view, or is a module's variable: it outlives the function.
// Through `p := &b`, which refers to b and nothing else (p is immutable), it is b.
Local *place_local(Ck *c, const Node *target)
{
    const Types *ts = &c->ts;
    const Node *n = target;
    for (;;)
    {
        const Node *next;
        if (n->kind == AST_ParenGroup)
        {
            n = n->ParenGroup.expr;
            continue;
        }
        if (n->kind == AST_Selector)
        {
            next = n->Selector.target;
        }
        else if (n->kind == AST_Index)
        {
            next = n->Index.target;
        }
        else
        {
            break;
        }
        const TypeId body = body_step(c, n);
        if (body && (type_kind(ts, body) == T_PTR || view_type(c, body)))
        {
            return NULL; // (`xs[i]` of a vec: in the memory its body views)
        }
        TypeId bt = type_at(c, next);
        if (type_kind(ts, bt) == T_PTR || view_type(c, bt))
        {
            const Local *p = type_kind(ts, bt) == T_PTR ? local_named(c, next) : NULL;
            return p && p->bound ? referred(c, p) : NULL;
        }
        n = next;
    }
    return local_named(c, n);
}

// l is bound or assigned e, in a place of type want: a view of memory of this function's makes it
// hold one too. Assigned, l must not outlive that memory's block.
void dies_bind(Ck *c, Local *l, TypeId want, const Node *e, int assigned)
{
    if (e)
    {
        vw_bind(c, l, want, e, assigned); // what it may view through a call (resolved at the end)
        const Node *a = through_parens(e);
        if (a->kind == AST_UnaryOp && ck_tok(c->m, a->tok)->kind == TOK_AMP)
        {
            const Node *r = a->UnaryOp.operand;
            while (r->kind == AST_Selector || r->kind == AST_Index || r->kind == AST_ParenGroup)
            {
                r = r->kind == AST_Selector ? r->Selector.target
                    : r->kind == AST_Index  ? r->Index.target
                                            : r->ParenGroup.expr;
            }
            Local *to = local_named(c, r);
            l->refers = to ? (uint32_t)(to - c->locals.data) + 1 : 0;
        }
    }
    const Node *at = NULL;
    Local *r = e ? kept_view_of(c, e, want, &at) : NULL;
    if (!r || r == l)
    {
        return;
    }
    if (assigned && (uint32_t)(l - c->locals.data) < r->dies_base)
    {
        view_error(c, r, at, NULL, l);
        return;
    }
    if (l->dies == DIES_LOCAL && type_kind(&c->ts, want) == T_ARRAY)
    {
        l->dies_tok = r->dies_tok; // an array of its own holding a view (`r2 = r`): it ends first
        return;
    }
    l->dies = r->dies;
    l->dies_tok = r->dies_tok;
    l->dies_base = r->dies_base;
}

// e, given to a place of type want that outlives the function (where): a view of memory of this
// function's is an error, which says what it views and why.
void heap_kept(Ck *c, const Node *e, TypeId want, const char *where)
{
    const Node *at = NULL;
    Local *l = kept_view_of(c, e, want, &at);
    int captured = l && c->literal && (uint32_t)(l - c->locals.data) < c->fn_base;
    if (l && !(captured && where == the_result))
    {
        view_error(c, l, at, where, NULL);
    }
    else
    {
        vw_kept(c, e, want, where); // a view a call gives back: held to the same, at the end
    }
}

// A reference into this function's frame: 1 for `&T{ ... }` (a literal given storage here), 2 for a
// local that holds one (`a`, after `a: *T = &T{ ... }`), 0 otherwise.
int frame_reference(Ck *c, const Node *e)
{
    e = through_parens(e);
    if (e->kind == AST_UnaryOp && ck_tok(c->m, e->tok)->kind == TOK_AMP &&
        e->UnaryOp.operand->kind == AST_StructLit)
    {
        return 1;
    }
    Local *l = local_named(c, e);
    return l && l->frame ? 2 : 0;
}

// `[n]T buf`, n known when it runs (R58): buf is a `*[..]T` over n zeroed elements, given back when
// the function returns or the block ends. Declared type-first (its elements are written), with no
// value (it starts zero).
TypeId check_runtime_array(Ck *c, Node *n)
{
    const Node *tn = n->FieldDecl.type;
    TypeId elem = resolve_type(c, c->m, tn->TypeArray.elem, c->owner, 1);
    c->expect = T_U64;
    TypeId lt = check_expr(c, tn->TypeArray.length);
    if (!type_is_int(lt) && lt != T_NONE)
    {
        ck_error(c, DIAG_RUNTIME_ARRAY_LENGTH, tn->TypeArray.length->tok, ck_type(c, lt), NULL,
                 NULL, NULL);
        elem = T_NONE;
    }
    if (n->FieldDecl.init)
    {
        ck_error(c, DIAG_RUNTIME_ARRAY_VALUE, n->FieldDecl.init->tok, ck_text(c->m, n->tok), NULL,
                 NULL, NULL);
    }
    if (!(n->flags & AST_F_MUT))
    {
        ck_error(c, DIAG_RUNTIME_ARRAY_MUT, n->tok, ck_text(c->m, n->tok), NULL, NULL, NULL);
    }
    if (elem != T_NONE)
    {
        // its memory is std/local.modal's local_take and local_give, which no import names
        ck_alone(c);
        Mod *lm = module_std_file(c->ms, "local");
        Sym *take = lm ? scope_find(lm->r.scope, "local_take", 10) : NULL;
        Sym *give = lm ? scope_find(lm->r.scope, "local_give", 10) : NULL;
        if (!take || !give || take->kind != SYM_METHOD || give->kind != SYM_METHOD)
        {
            ck_error(c, DIAG_RUNTIME_ARRAY_NO_STD, n->tok, ck_text(c->m, n->tok), NULL, NULL,
                     NULL);
            elem = T_NONE;
        }
        else
        {
            fx_edge(c, take, EE_CALLS | EE_PANICS | EE_GROWS);
            fx_edge(c, give, EE_CALLS | EE_PANICS | EE_GROWS);
        }
    }
    TypeId t = elem == T_NONE ? T_NONE : type_make(&c->ts, T_DYN_MUT, elem);
    push_local(c, n->tok, t, 0); // its elements are written through it; it is never assigned
    if (c->locals.len && c->locals.data[c->locals.len - 1].tok == n->tok)
    {
        Local *l = &c->locals.data[c->locals.len - 1];
        l->heap = 1;
        dies_mark(c, l, DIES_GIVEN);
    }
    return t;
}
