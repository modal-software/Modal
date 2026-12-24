// places.c (v3): what may be written. A field follows its own declaration (`k: T` is never
// assigned, `T k` is), an element is its array's, and a field or element of a variable that is
// immutable (bound, type-last, or a parameter) is as immutable as the variable (R73). `&w` of an
// immutable is legal only as a direct argument of a call (R73: what the callee writes is settled
// after the bodies).
#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

static TypeId type_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->type : T_NONE;
}

// The type of what a node reads its target as: its struct's body, when it goes through one.
static TypeId target_type(Ck *c, const Node *n, const Node *target)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i && i->body ? value_type(c, i->body) : type_at(c, target);
}

static Sym *ref_of(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->ref : NULL;
}

// What says whether the place may be written: 1 a field declared mutable (`u32 k`), 2 one that is
// not (`k: u32`), 0 no field, so the variable it is in. A field follows its own declaration,
// whatever holds it (the owner, 2026-12-15: an immutable name is never given another value, and
// its fields are as they say). An element is its array's, and a struct's nameless body is the
// struct's.
int place_field(Ck *c, const Node *place)
{
    int said = 0;
    for (const Node *n = place; said != 2;)
    {
        if (n->kind == AST_Selector)
        {
            Sym *s = ref_of(c, n);
            if (!said && s && s->kind == SYM_FIELD && s->owner)
            {
                said = (s->flags & SYM_F_MUT) ? 1 : 2;
            }
            n = n->Selector.target;
        }
        else if (n->kind == AST_Index)
        {
            said = 0;
            n = n->Index.target;
        }
        else if (n->kind == AST_ParenGroup)
        {
            n = n->ParenGroup.expr;
        }
        else
        {
            break;
        }
    }
    return said;
}

// `&a`, `&q.inner`, `&a[2]`: the local or parameter a reference is taken of, reached by fields and
// elements without a reference on the way (through one, the place is the pointee's). Its name's
// node in *ident, and how it is immutable: 1 bound (`a := ...`), 2 a type-last local, 3 a
// type-last parameter, 4 a bound module variable (`g := ...`), 5 a type-last one (`g: T = ...`);
// 0 when it may be written (type-first), or is no variable. A field follows its own declaration
// (place_field): 0 in a mutable one, 6 in a type-last one, whose node is then in *ident.
int immutable_root(Ck *c, const Node *id, const Node **ident)
{
    const Types *ts = &c->ts;
    int field = place_field(c, id);
    const Node *of = id; // the type-last field the place is in
    while (field == 2 && of)
    {
        Sym *s = of->kind == AST_Selector ? ref_of(c, of) : NULL;
        if (s && s->kind == SYM_FIELD)
        {
            break;
        }
        of = of->kind == AST_Selector     ? of->Selector.target
             : of->kind == AST_Index      ? of->Index.target
             : of->kind == AST_ParenGroup ? of->ParenGroup.expr
                                          : NULL;
    }
    if (!of)
    {
        of = id;
    }
    const Node *n = id;
    for (;;) // (each step goes down the tree: it ends, however long the chain)
    {
        const Node *next = NULL;
        if (n->kind == AST_ParenGroup)
        {
            next = n->ParenGroup.expr;
        }
        else if (n->kind == AST_Selector ||
                 (n->kind == AST_Index && !(n->aux & (INDEX_FROM | INDEX_TO))))
        {
            const Node *t = n->kind == AST_Selector ? n->Selector.target : n->Index.target;
            Sym *s = n->kind == AST_Selector ? ref_of(c, n) : NULL;
            const NodeInfo *ni = ck_info(c, n, 0);
            int is_field =
                n->kind == AST_Selector && ((ni && ni->body) || (s && s->kind == SYM_FIELD));
            int element = n->kind == AST_Index;
            TypeId tt = target_type(c, n, t);
            if ((is_field || element) && type_kind(ts, tt) != T_PTR && !type_is_slice(ts, tt) &&
                tt != T_STR)
            {
                next = t;
            }
        }
        if (!next)
        {
            break;
        }
        n = next;
    }
    *ident = of;
    if (n->kind != AST_Ident || (c->has_self && ck_tok_is(c->m, n->tok, "self")))
    {
        return field == 2 ? 6 : 0;
    }
    int k = local_find(c, n->tok);
    if (k < 0)
    {
        Sym *s = ref_of(c, n);
        if (!s || s->kind != SYM_CONST || (s->flags & SYM_F_MUT) || s->owner || !s->decl)
        {
            return field == 2 ? 6 : 0;
        }
        int kind = s->decl->kind;
        if (kind != AST_Define && kind != AST_FieldDecl)
        {
            return 0;
        }
        *ident = n;
        return kind == AST_Define ? 4 : 5;
    }
    if (field == 2)
    {
        return 6;
    }
    const Local *l = &c->locals.data[k];
    // (a for's name is a copy of an element, gone at the end of the turn: a write there is lost)
    if (l->mut || l->context || (field && l->bound != 2))
    {
        return 0;
    }
    *ident = n;
    return l->bound ? 1 : l->param ? 3 : 2;
}

// `&w` with w immutable is legal only as a direct argument of a call, where R52 holds it to what
// the callee writes. Kept in a variable (`p := &w`, `p = &w`), in a literal (`h{ p: &w }`) or in a
// result (`return &w`), the reference would be a way to write w (`p.k = 5`): refused (R73).
void no_kept_write_ref(Ck *c, const Node *v)
{
    while (v->kind == AST_ParenGroup)
    {
        v = v->ParenGroup.expr;
    }
    if (v->kind == AST_Match) // `if k { 0: &w, _: &w }`: each arm's value
    {
        for (const Node *arm = v->Match.arms; arm; arm = arm->next)
        {
            if (!is_statement(arm->Arm.result))
            {
                no_kept_write_ref(c, arm->Arm.result);
            }
        }
        return;
    }
    if (v->kind == AST_Call) // `p := pick(0, &w)`: the result may be the reference
    {
        relay_note(c, v, NULL, 0);
        return;
    }
    if (v->kind != AST_UnaryOp || ck_tok(c->m, v->tok)->kind != TOK_AMP ||
        v->UnaryOp.operand->kind == AST_StructLit ||
        type_is_slice(&c->ts, type_at(c, v->UnaryOp.operand)))
    {
        return;
    }
    const Node *ident = NULL;
    int how = immutable_root(c, v->UnaryOp.operand, &ident);
    if (how)
    {
        const char *name = ck_text(c->m, ident->tok);
        ck_error(c, DIAG_IMMUTABLE_REF_KEPT, v->tok, name,
                 how == 1 || how == 4 ? "bound with `:=`" : "declared name-first, `x: T`", NULL,
                 NULL);
    }
}

// `v.k = 7`, `w.h.k = 7`, `c[0].k = 7`: a field or element of a variable that is immutable is as
// immutable as the variable. Says so and returns 1 when it is.
int check_immutable_target(Ck *c, Node *assign, const Node *t)
{
    const Node *named = t->kind == AST_Index ? t->Index.target : t;
    if (!(t->kind == AST_Selector || (t->kind == AST_Index && named->kind != AST_Ident)))
    {
        return 0;
    }
    const Node *root = NULL;
    int how = immutable_root(c, t, &root);
    if (how == 6 || !how)
    {
        return 0; // `k: u32`: the field itself is not written, whatever holds it (said elsewhere)
    }
    const char *name = ck_text(c->m, root->tok);
    ck_error(c, DIAG_IMMUTABLE_ROOT, assign->tok, name,
             how == 1   ? "bound with `:=`"
             : how == 3 ? "a parameter declared `: T`"
             : how == 4 ? "a module variable bound with `:=`"
                        : "declared `: T`",
             NULL, NULL);
    return 1;
}

// G1: the branches of a fork share what they are given: a branch reads it, never writes it. A write
// whose path goes through a pointer, self, a module's variable or a place reached some other way
// (`f().x = v`) is memory the other branches may see.
void fork_assign(Ck *c, const Node *target, uint32_t tok)
{
    if (!c->pw_fork)
    {
        return;
    }
    int through = 0;
    for (const Node *t = target;;)
    {
        if (t->kind == AST_Index || t->kind == AST_Selector)
        {
            const Node *of = t->kind == AST_Index ? t->Index.target : t->Selector.target;
            through |= type_kind(&c->ts, type_at(c, of)) == T_PTR;
            t = of;
        }
        else if (t->kind == AST_UnaryOp && ck_tok(c->m, t->tok)->kind == TOK_STAR) // `*p = v`
        {
            through = 1;
            t = t->UnaryOp.operand;
        }
        else if (t->kind == AST_Ident && ck_tok_is(c->m, t->tok, "self") && c->has_self)
        {
            through |= t != target; // a field of self: the caller's
            break;
        }
        else if (t->kind == AST_Ident && local_named(c, t))
        {
            break;
        }
        else if (t->kind == AST_Ident)
        {
            const Sym *s = ref_of(c, t); // a module variable is everyone's
            through |= s && (s->kind == SYM_FIELD || s->kind == SYM_CONST) && !s->owner &&
                       (s->flags & SYM_F_MUT);
            break;
        }
        else
        {
            through = 1; // a place reached some other way (`f().x = v`)
            break;
        }
    }
    if (through)
    {
        ck_error(c, DIAG_FORK_WRITES, tok, NULL, NULL, NULL, NULL);
    }
}

// G1: a system call is made in an order; in a branch of a fork it has none.
void fork_sys_call(Ck *c, uint32_t at)
{
    if (c->pw_fork)
    {
        ck_error(c, DIAG_FORK_SYS_CALL, at, NULL, NULL, NULL, NULL);
    }
}
