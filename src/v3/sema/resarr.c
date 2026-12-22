// resarr.c (v3): `[.]T` results (study, I3). The length is the array the body returns: a local
// declared `[N]T name` (or `name := ...` of one), an array parameter, or a call to another function
// with an array result. A call of the function itself gives nothing (`return find(n + 1)`: the
// other returns say). The body is read while the signature is; the checker then holds every return
// to the type found, as for a written length. The port of v2's «`[.]T` results».
#include "v3/sema/check_int.h"

#include <string.h>

#define RES_MAX_RETS 64
#define RES_MAX_DECLS 256

typedef struct
{
    const Node *rets[RES_MAX_RETS];
    int nrets;
    const Node *decls[RES_MAX_DECLS]; // FieldDecl and Define, in the order written
    int ndecls;
} ResultScan;

static unsigned scan_result(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    ResultScan *r = ctx;
    if (n->kind == AST_FnLit)
    {
        return 3; // a literal's returns are its own
    }
    if (n->kind == AST_Return && n->Return.value && r->nrets < RES_MAX_RETS)
    {
        r->rets[r->nrets++] = n->Return.value;
    }
    if ((n->kind == AST_FieldDecl || n->kind == AST_Define) && r->ndecls < RES_MAX_DECLS)
    {
        r->decls[r->ndecls++] = n;
    }
    return 0;
}

static int same_name(const Mod *m, uint32_t a, uint32_t b)
{
    const Token *x = ck_tok(m, a), *y = ck_tok(m, b);
    return x->len == y->len && memcmp(m->unit.src + x->start, m->unit.src + y->start, x->len) == 0;
}

// The function a body calls by this name (in fn's file, or through an import binding), or NULL
// (also for fn itself).
static Sym *called_function(Ck *c, const Mod *home, Sym *fn, uint32_t tok)
{
    const Token *t = ck_tok(home, tok);
    Sym *s = scope_find(home->r.scope, home->unit.src + t->start, t->len);
    if (!s && fn->owner && fn->owner->members)
    {
        s = scope_find(fn->owner->members, home->unit.src + t->start, t->len);
    }
    if (s && s->kind == SYM_IMPORT)
    {
        s = module_binding_target(c->ms, s);
    }
    return s && s->kind == SYM_METHOD && s != fn ? s : NULL;
}

static int result_busy(Ck *c, const Sym *fn)
{
    for (uint32_t i = 0; i < c->results.len; i++)
    {
        if (c->results.data[i].fn == fn)
        {
            return c->results.data[i].busy;
        }
    }
    return 0;
}

static TypeId array_or_none(Ck *c, TypeId t)
{
    return type_kind(&c->ts, t) == T_ARRAY ? t : T_NONE;
}

static TypeId result_value(Ck *c, const Mod *home, Sym *fn, const Node *f, const ResultScan *r,
                           const Node *v, int depth)
{
    if (depth > 8)
    {
        return T_NONE;
    }
    if (v->kind == AST_ParenGroup)
    {
        return result_value(c, home, fn, f, r, v->ParenGroup.expr, depth + 1);
    }
    if (v->kind == AST_Call && v->Call.callee->kind == AST_Ident)
    {
        Sym *callee = called_function(c, home, fn, v->Call.callee->tok);
        TypeId t = callee && !result_busy(c, callee) ? fn_ret_type(c, callee) : T_NONE;
        return array_or_none(c, t);
    }
    if (v->kind != AST_Ident)
    {
        return T_NONE;
    }
    for (int i = 0; i < r->ndecls; i++)
    {
        const Node *d = r->decls[i];
        if (!same_name(home, d->tok, v->tok))
        {
            continue;
        }
        if (d->kind == AST_Define)
        {
            return result_value(c, home, fn, f, r, d->Define.value, depth + 1);
        }
        const Node *tn = d->FieldDecl.type;
        if (tn && tn->kind == AST_TypeArray && tn->TypeArray.length)
        {
            return array_or_none(c, resolve_type(c, (Mod *)home, tn, fn->owner, 0));
        }
        return tn ? T_NONE
                  : (d->FieldDecl.init
                         ? result_value(c, home, fn, f, r, d->FieldDecl.init, depth + 1)
                         : T_NONE);
    }
    for (const Node *p = f->kid[0]; p; p = p->next) // an array parameter
    {
        const Node *tn = p->kind == AST_Param ? p->Param.type : NULL;
        if (tn && same_name(home, p->tok, v->tok) && tn->kind == AST_TypeArray &&
            tn->TypeArray.length)
        {
            return array_or_none(c, resolve_type(c, (Mod *)home, tn, fn->owner, 0));
        }
    }
    return T_NONE;
}

// The array type fn's body returns, or T_NONE: asked once per function, a cycle gives nothing.
static TypeId inferred_result(Ck *c, Sym *fn)
{
    for (uint32_t i = 0; i < c->results.len; i++)
    {
        if (c->results.data[i].fn == fn)
        {
            return c->results.data[i].busy ? T_NONE : c->results.data[i].type;
        }
    }
    ck_alone(c);
    uint32_t slot = c->results.len;
    VEC_PUSH(CHECK, &c->results, ((ResultSlot){fn, T_NONE, 1}));
    const Mod *home = mod_at(c->ms, fn->unit);
    const Node *f = fn_node(fn);
    const Node *sig = f->kid[1];
    const Node *body = sig ? sig->Sig.body : NULL;
    TypeId t = T_NONE;
    if (body)
    {
        ResultScan *r = REGION_ZNEW(CHECK, ResultScan, 1);
        if (f->flags & AST_F_ONELINE)
        {
            r->rets[r->nrets++] = body; // `: value`
        }
        ast_walk(body, scan_result, r);
        for (int i = 0; i < r->nrets && t == T_NONE; i++)
        {
            t = result_value(c, home, fn, f, r, r->rets[i], 0);
        }
    }
    c->results.data[slot].type = t;
    c->results.data[slot].busy = 0;
    return t;
}

TypeId result_array(Ck *c, TypeId elem, const Node *tn, int loud)
{
    TypeId t = c->result_of ? inferred_result(c, c->result_of) : T_NONE;
    if (t != T_NONE && type_ref(&c->ts, t) != elem)
    {
        if (loud)
        {
            ck_error(c, DIAG_RESULT_ARRAY_TYPE, tn->tok, ck_type(c, elem), ck_type(c, t), NULL,
                     NULL);
        }
        return T_NONE;
    }
    if (t == T_NONE && loud)
    {
        ck_error(c, c->result_of ? DIAG_RESULT_ARRAY_LENGTH : DIAG_RESULT_ARRAY_PLACE, tn->tok,
                 NULL, NULL, NULL, NULL);
    }
    return t;
}
