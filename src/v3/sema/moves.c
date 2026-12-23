// moves.c (v3): R54, a value that owns memory has one owner. Copying an owner (`ys := xs`,
// `T ys = xs`, `ys = xs`, an argument by value, a literal's field) moves it: the local it came
// from is not read again, until it is assigned a new value. A reference (`&xs`) or a stage
// (`xs.push(v)`) moves nothing. Out of a place that lives on (a field, an element, a module's
// variable) nothing moves: two owners would be left. Per body, in the order it is checked: a
// local moved in an arm is moved after the arms (mv_fork), and one moved in a for's body from
// before it is an error (the next turn reads it).
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

static TypeId type_at(Ck *c, const Node *n)
{
    const NodeInfo *i = ck_info(c, n, 0);
    return i ? i->type : T_NONE;
}

// `xs` read after it moved.
void mv_used(Ck *c, const Node *id, Local *l)
{
    const char *name = ck_text(c->m, id->tok);
    uint32_t line, col;
    diag_position(c->m->file, ck_tok(c->m, l->moved - 1)->start, &line, &col);
    reads_own_place();
    char *to = REGION_NEW(CHECK, char, 160), *ln = REGION_NEW(CHECK, char, 16);
    snprintf(ln, 16, "%u", line);
    if (l->moved_how == MV_ELEM)
    {
        snprintf(to, 160, "into an element");
    }
    else if (l->moved_how == MV_ARG)
    {
        snprintf(to, 160, "to a parameter of '%s'", fn_name(l->moved_fn));
    }
    else
    {
        snprintf(to, 160, "%s '%s'", l->moved_how == MV_FIELD ? "into the field" : "to",
                 ck_text(c->m, l->moved_to));
    }
    ck_error(c, DIAG_MOVE_USED, id->tok, name, to, ln, NULL);
    l->moved = 0; // said once
}

// A place's text for a diagnostic: `b.items`, `vs[i]`, or "this value".
static const char *mv_text(Ck *c, const Node *e)
{
    if (e->kind == AST_Index && !(e->aux & (INDEX_FROM | INDEX_TO)))
    {
        const char *base = mv_text(c, e->Index.target), *ix = value_text(c, e->Index.index);
        if (strcmp(base, "this value") && ix)
        {
            char *s = REGION_NEW(CHECK, char, strlen(base) + strlen(ix) + 3);
            sprintf(s, "%s[%s]", base, ix);
            return s;
        }
    }
    const char *t = value_text(c, e);
    return t ? t : "this value";
}

// The value e (checked) goes to `to`: an owner named by a local moves; out of a place, an error.
void mv_take(Ck *c, const Node *e, uint32_t to, int how, Sym *fn)
{
    const Types *ts = &c->ts;
    // (the side a union has open is all it holds: taking it takes the union)
    while (e->kind == AST_ParenGroup || (e->kind == AST_Selector && type_owns(c, type_at(c, e)) &&
                                         union_type(c, type_at(c, e->Selector.target))))
    {
        e = e->kind == AST_ParenGroup ? e->ParenGroup.expr : e->Selector.target;
    }
    if (e->kind != AST_Ident && e->kind != AST_Selector && e->kind != AST_Index &&
        e->kind != AST_UnaryOp && e->kind != AST_Match)
    {
        return; // made here: a call's result, a literal, a number
    }
    if (e->kind == AST_Match) // `ys := if k { 0: xs, _: zs }`: each arm's value moves
    {
        for (const Node *arm = e->Match.arms; arm; arm = arm->next)
        {
            if (!is_statement(arm->Arm.result))
            {
                mv_take(c, arm->Arm.result, to, how, fn);
            }
        }
        return;
    }
    TypeId t = type_at(c, e);
    const NodeInfo *si = ck_info(c, e, 0);
    if (si && si->side && union_type(c, t)) // a value given to a union is the side it was made
    {
        t = side_type(c, type_symbol(ts, t), si->side - 1); // (`weigh(p)`: a point, not the union)
    }
    if ((type_kind(ts, t) != T_STRUCT && type_kind(ts, t) != T_ARRAY) || !type_owns(c, t))
    {
        return;
    }
    int at = e->kind == AST_Ident ? local_find(c, e->tok) : -1;
    const NodeInfo *ei = ck_info(c, e, 0);
    if (at < 0 && (e->kind == AST_Ident
                       ? !(ei && ei->ref)
                       : e->kind != AST_Selector && e->kind != AST_Index &&
                             !(e->kind == AST_UnaryOp && ck_tok(c->m, e->tok)->kind == TOK_STAR)))
    {
        return; // made here: a call's result, a literal
    }
    Local *l = at >= 0 ? &c->locals.data[at] : NULL;
    if (!l && e->kind == AST_Index && c->m->in_std)
    {
        return; // std's vec takes an element out as it shrinks (pop): its own word (Rust's
                // ptr::read)
    }
    const char *text = mv_text(c, e);
    if (l && l->bound == 2)
    {
        ck_error(c, DIAG_MOVE_FOR_NAME, e->tok, text, NULL, NULL, NULL);
        return;
    }
    if (!l)
    {
        ck_error(c, DIAG_MOVE_LIVES_ON, e->tok, text, NULL, NULL, NULL);
        return;
    }
    if (how == MV_RETURN)
    {
        return;
    }
    if (c->literal && (uint32_t)at < c->fn_base)
    {
        ck_error(c, DIAG_LITERAL_MOVE, e->tok, text, NULL, NULL, NULL);
        return;
    }
    if ((uint32_t)at < c->loop_base)
    {
        ck_error(c, DIAG_MOVE_IN_LOOP, e->tok, text, NULL, NULL, NULL);
        return;
    }
    l->moved = e->tok + 1;
    l->moved_to = to;
    l->moved_fn = fn;
    l->moved_how = (uint8_t)how;
}

// The moves of a fork's arms: each arm starts from the state before them, and after them a local
// is moved if an arm that goes on moved it (or none ran, with every = 0, and it was moved).
void mv_fork(Ck *c, MvFork *f)
{
    f->n = c->mv_on ? (int)c->locals.len : 0;
    if (!f->n)
    {
        return;
    }
    f->was = REGION_NEW(CHECK, Local, f->n);
    memcpy(f->was, c->locals.data, (size_t)f->n * sizeof(Local));
    f->moved = REGION_ZNEW(CHECK, uint32_t, 2 * f->n);
    f->to = f->moved + f->n;
    f->fn = REGION_ZNEW(CHECK, Sym *, f->n);
    f->how = REGION_ZNEW(CHECK, uint8_t, f->n);
}

void mv_arm(Ck *c, MvFork *f, const Node *body)
{
    if (!f->n)
    {
        return;
    }
    int goes_on = !body || !always_returns(body);
    for (int i = 0; i < f->n && (uint32_t)i < c->locals.len; i++)
    {
        Local *l = &c->locals.data[i];
        if (goes_on && !f->moved[i] && l->moved)
        {
            f->moved[i] = l->moved, f->to[i] = l->moved_to, f->how[i] = l->moved_how;
            f->fn[i] = l->moved_fn;
        }
        l->moved = f->was[i].moved, l->moved_to = f->was[i].moved_to;
        l->moved_how = f->was[i].moved_how, l->moved_fn = f->was[i].moved_fn;
    }
}

void mv_join(Ck *c, MvFork *f, int every)
{
    for (int i = 0; i < f->n && (uint32_t)i < c->locals.len; i++)
    {
        Local *l = &c->locals.data[i];
        if (f->moved[i])
        {
            l->moved = f->moved[i], l->moved_to = f->to[i], l->moved_how = f->how[i];
            l->moved_fn = f->fn[i];
        }
        else if (every)
        {
            l->moved = 0;
        }
    }
}
