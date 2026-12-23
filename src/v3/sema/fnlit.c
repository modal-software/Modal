// fnlit.c (v3): function literals written in a body, and what they read of the function around
// them (context.md §60). A literal is a function of its own: it gets a symbol (named by its
// binding), calls to it are checked like any other, and its body is checked where it is written,
// while the locals around it are in scope. A local of the function around that the literal reads
// is a capture: a parameter of the literal's own that every call passes, and a literal inside a
// literal passes it on; it is read, never assigned, and is one slot.
#include "v3/sema/check_int.h"

#include <string.h>

int fn_is_literal(const Sym *fn)
{
    return fn && (fn->flags & SYM_F_LITERAL) != 0;
}

static Sym *literal_new(Ck *c, Node *n, uint32_t name_tok)
{
    Sym *s = REGION_ZNEW(CHECK, Sym, 1);
    const Token *t = ck_tok(c->m, name_tok);
    s->kind = SYM_METHOD;
    s->flags = SYM_F_LITERAL;
    s->id = LITERAL_ID + c->nliterals++;
    VEC_PUSH(CHECK, &c->capture_of, 0u);
    s->unit = c->m->id;
    s->tok = name_tok;
    s->name = c->m->unit.src + t->start;
    s->len = t->len;
    s->hash = (uint32_t)sym_hash(s->name, s->len, 0);
    s->decl = n;
    return s;
}

// ---- captures ---------------------------------------------------------------------------------

static void note_capture(Ck *c, Sym *lit, uint32_t tok, const Local *l)
{
    uint32_t *link = &c->capture_of.data[lit->id - LITERAL_ID];
    while (*link)
    {
        FnCapture *k = &c->captures.data[*link - 1];
        if (same_text(c->m, k->tok, tok))
        {
            return;
        }
        link = &k->next;
    }
    TypeId ty = l->type;
    int one = type_is_int(ty) || ty == T_BOOL || ty == T_STR || ty == T_ERROR ||
              type_kind(&c->ts, ty) == T_PTR || type_kind(&c->ts, ty) == T_STRUCT;
    if (!one)
    {
        ck_error(c, DIAG_LITERAL_CAPTURE_KIND, tok, ck_text(c->m, tok), ck_type(c, ty), NULL, NULL);
        return;
    }
    *link = c->captures.len + 1; // (before the push: it may move the list)
    VEC_PUSH(CHECK, &c->captures, ((FnCapture){lit, tok, ty == T_INT_LIT ? T_INT : ty, 0}));
}

// The local at `at`, of the function around the literal being checked, is read: every literal
// between this one and the local's own function reads it (an outer one passes it to the inner
// one's calls).
void fnlit_read_outer(Ck *c, uint32_t tok, int at)
{
    for (int j = 0; j < c->nlits; j++)
    {
        if ((uint32_t)at < c->lit_base[j])
        {
            c->lits[j]->flags |= SYM_F_CAPTURES;
            note_capture(c, c->lits[j], tok, &c->locals.data[at]);
        }
    }
}

void fnlit_enter(Ck *c, Sym *lit)
{
    if (c->nlits < 16)
    {
        c->lits[c->nlits] = lit;
        c->lit_base[c->nlits++] = c->locals.len;
    }
    c->literal = lit;
}

void fnlit_leave(Ck *c)
{
    if (c->nlits)
    {
        c->nlits--;
    }
    c->literal = c->nlits ? c->lits[c->nlits - 1] : NULL;
}

// ---- the literal ------------------------------------------------------------------------------

TypeId fnlit_expr(Ck *c, Node *n)
{
    uint32_t name_tok = c->literal_name ? c->literal_name : n->tok; // named by its binding
    c->literal_name = 0;
    const NodeInfo *known = ck_info(c, n, 0);
    if (known && known->ref && fn_is_literal(known->ref))
    {
        return type_sym(&c->ts, T_FUNC, known->ref); // checked already (an argument checked again)
    }
    ck_alone(c);
    Sym *lit = literal_new(c, n, name_tok);
    lit->home_spec = c->spec_id;
    ck_info(c, n, 1)->ref = lit;
    int bare = 0; // a pattern alone as a parameter: typed by the first call, checked then
    for (const Node *p = n->kid[0]; p && !bare; p = p->next)
    {
        const NodeInfo *pi = ck_info(c, p, 0);
        bare = !p->Param.type && (p->flags & AST_F_PATTERN);
        if (!p->Param.type && !(p->flags & AST_F_PATTERN) && !(pi && pi->type) &&
            !(c->out & (OUT_TYPEFNS | OUT_ARRAY_METHODS)))
        {
            ck_error(c, DIAG_LITERAL_NEEDS_TYPE, p->tok, ck_text(c->m, p->tok), NULL, NULL, NULL);
        }
    }
    if (bare && c->pending.len < 64)
    {
        VEC_PUSH(CHECK, &c->pending, ((PendingLit){lit, n, c->locals.len}));
        return type_sym(&c->ts, T_FUNC, lit);
    }
    check_callable(c, n, c->owner, lit);
    return type_sym(&c->ts, T_FUNC, lit);
}

// A literal whose parameter is a pattern alone waits for its first call: that call's argument
// gives the parameter its type (use decides), and the body is checked then, seeing the locals
// that were there where it is written.
void fnlit_call_waiting(Ck *c, Sym *lit, Node *args)
{
    for (uint32_t i = 0; i < c->pending.len; i++)
    {
        if (c->pending.data[i].lit != lit)
        {
            continue;
        }
        PendingLit w = c->pending.data[i];
        c->pending.data[i] = c->pending.data[--c->pending.len];
        Node *a = args;
        for (const Node *p = w.node->kid[0]; p; p = p->next, a = a ? a->next : NULL)
        {
            if (p->Param.type || !(p->flags & AST_F_PATTERN))
            {
                continue;
            }
            TypeId at = a ? check_expr(c, a) : T_NONE;
            ck_info(c, p, 1)->type =
                at == T_INT_LIT ? T_INT : at; // the argument's type is the parameter's
        }
        // the locals declared after the literal are put aside while its body is checked
        uint32_t keep = c->locals.len > w.nlocals ? c->locals.len - w.nlocals : 0;
        Local *saved = keep ? REGION_NEW(CHECK, Local, keep) : NULL;
        if (keep)
        {
            memcpy(saved, c->locals.data + w.nlocals, keep * sizeof(Local));
            c->locals.len = w.nlocals;
        }
        uint32_t saved_base = c->block_base;
        if (c->block_base > c->locals.len)
        {
            c->block_base = c->locals.len;
        }
        check_callable(c, w.node, c->owner, lit);
        c->block_base = saved_base;
        c->locals.len = w.nlocals;
        for (uint32_t k = 0; k < keep; k++)
        {
            VEC_PUSH(CHECK, &c->locals, saved[k]);
        }
        return;
    }
}
