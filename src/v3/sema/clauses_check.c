// clauses_check.c (v3): the literal patterns of the bodies: a clause's parameter (`(0): ...`) and
// an arm's pattern (`0..9: ...`, `limit: ...`, `"a": ...`), checked against the type they are
// matched with. What the patterns of the same name take (disjoint, ending with one that takes
// all) was checked when the declarations were; here a pattern must fit the type it is matched to,
// and a pattern the compiler can evaluate is a value or a range of the cover (arms.c).
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

int ty_signed(TypeId t)
{
    return t == T_I8 || t == T_I16 || t == T_I32 || t == T_INT || t == T_I64;
}

uint64_t ty_max(TypeId t)
{
    return t == T_U8                  ? 0xff
           : t == T_U16               ? 0xffff
           : t == T_U32               ? 0xffffffffu
           : t == T_U64               ? UINT64_MAX
           : t == T_I8                ? 0x7f
           : t == T_I16               ? 0x7fff
           : t == T_I32 || t == T_INT ? 0x7fffffff
                                      : 0x7fffffffffffffffull;
}

// A value as the cover orders it: signed types as signed.
Exact cv_value(TypeId t, uint64_t v)
{
    return ty_signed(t) ? (Exact)(int64_t)v : (Exact)v;
}

Exact cv_min(TypeId t)
{
    return t == T_BOOL ? 0 : ty_signed(t) ? -(Exact)ty_max(t) - 1 : 0;
}

Exact cv_max(TypeId t)
{
    return t == T_BOOL ? 1 : (Exact)ty_max(t);
}

// One number of a pattern, at token `tok` (negative: a `-` before it), checked against the type.
// 0 after reporting (loud) when it does not fit.
static int pattern_number(Ck *c, uint32_t tok, int negative, TypeId type, uint64_t *value, int loud)
{
    const Token *t = ck_tok(c->m, tok);
    uint64_t v = 0;
    int overflow = 0;
    if (t->kind != TOK_NUMBER || !number_value(c->m->unit.src + t->start, t->len, &v, &overflow))
    {
        overflow = 1;
    }
    if (type < T_U8 || type > T_I64 || type == T_INT_LIT || type == T_STR || type == T_EXTERN ||
        type == T_MODULE || type == T_ERROR)
    {
        if (loud && type != T_NONE)
        {
            ck_error(c, DIAG_PATTERN_NEEDS_INTEGER, tok, ck_type(c, type), NULL, NULL, NULL);
        }
        return 0;
    }
    uint64_t max = ty_max(type), min = ty_signed(type) ? max + 1 : 0;
    if (overflow || (negative ? v > min : v > max))
    {
        if (loud)
        {
            ck_error(c, DIAG_PATTERN_NUMBER_FIT, tok, negative ? "-" : "",
                     ck_text_n(c->m->unit.src + t->start, t->len), ck_type(c, type), NULL);
        }
        return 0;
    }
    *value = negative ? 0 - v : v;
    return 1;
}

// What a literal pattern takes (a parameter's or an arm's: the literal token and PAT_* in aux).
static int pattern_from(Ck *c, const Node *n, TypeId type, CkPattern *out, int loud)
{
    const Token *t = ck_tok(c->m, n->tok);
    *out = (CkPattern){.kind = PATTERN_VALUE, .tok = n->tok};
    if (n->aux & PAT_TEXT)
    {
        if (type != T_STR)
        {
            if (loud)
            {
                ck_error(c, DIAG_PATTERN_NEEDS_BYTES, n->tok, NULL, NULL, NULL, NULL);
            }
            return 0;
        }
        out->kind = PATTERN_TEXT;
        return 1;
    }
    if (t->kind == TOK_IDENTIFIER) // true / false
    {
        if (type != T_BOOL)
        {
            if (loud)
            {
                ck_error(c, DIAG_PATTERN_NOT_BOOL, n->tok, ck_text(c->m, n->tok), NULL, NULL, NULL);
            }
            return 0;
        }
        out->lo = t->len == 4;
        return 1;
    }
    if (!pattern_number(c, n->tok, (n->aux & PAT_NEG) != 0, type, &out->lo, loud))
    {
        return 0;
    }
    if (!(n->aux & PAT_RANGE))
    {
        return 1;
    }
    out->kind = PATTERN_RANGE;
    out->hi = ty_max(type);
    if (!(n->aux & PAT_OPEN))
    {
        uint32_t hi_tok = n->tok + 2 + ((n->aux & PAT_NEG_HI) ? 1 : 0);
        if (!pattern_number(c, hi_tok, (n->aux & PAT_NEG_HI) != 0, type, &out->hi, loud))
        {
            return 0;
        }
    }
    int empty = ty_signed(type) ? (int64_t)out->hi < (int64_t)out->lo : out->hi < out->lo;
    if (empty)
    {
        if (loud)
        {
            ck_error(c, DIAG_PATTERN_EMPTY_RANGE, n->tok, NULL, NULL, NULL, NULL);
        }
        return 0;
    }
    return 1;
}

// The value of a pattern's expression the compiler knows: a literal, a negative one, or a
// constant's name.
int pattern_const(Ck *c, const Node *e, TypeId type, uint64_t *v)
{
    Exact x;
    if (type == T_STR)
    {
        return 0;
    }
    if (e->kind == AST_UnaryOp && e->UnaryOp.operand->kind == AST_Ident) // `-limit`
    {
        if (!pattern_const(c, e->UnaryOp.operand, type, v))
        {
            return 0;
        }
        *v = 0 - *v;
        return 1;
    }
    if (e->kind != AST_Ident)
    {
        const NodeInfo *i = ck_info(c, e, 0);
        if (e->kind == AST_Selector && i && i->ref && i->ref->kind == SYM_CONST)
        {
            const Node *d = i->ref->decl;
            const Node *init = d->kind == AST_Define ? d->Define.value : NULL;
            return init && exact_value(c, mod_at(c->ms, i->ref->unit), init, &x) &&
                   (*v = (uint64_t)x, 1); // `panic.division`: a module's constant
        }
        if (!exact_value(c, c->m, e, &x))
        {
            return 0;
        }
        *v = (uint64_t)x;
        return 1;
    }
    if (exact_value(c, c->m, e, &x)) // an unsized constant
    {
        *v = (uint64_t)x;
        return 1;
    }
    const NodeInfo *i = ck_info(c, e, 0);
    Sym *s = i ? i->ref : NULL;
    if (type == T_ERROR && ck_tok_is(c->m, e->tok, "nil") && !s)
    {
        *v = 0; // no error
        return 1;
    }
    if (!s || s->owner || (s->decl && (s->decl->flags & AST_F_MUT)) || s->kind == SYM_METHOD)
    {
        return 0; // a local, a parameter, a field, a mutable module variable: known when it runs
    }
    if (s->kind == SYM_CONST) // `limit: u8 = 50`: its value, exactly
    {
        const Node *d = s->decl;
        const Node *init = d->kind == AST_Define      ? d->Define.value
                           : d->kind == AST_FieldDecl ? d->FieldDecl.init
                                                      : NULL;
        if (init && exact_value(c, mod_at(c->ms, s->unit), init, &x))
        {
            *v = (uint64_t)x;
            return 1;
        }
    }
    return 0;
}

// A range with a name at an end: both ends must be known now and fit the type, low <= high.
int ends_pattern(Ck *c, const Node *pn, TypeId type, CkPattern *out, int loud)
{
    *out = (CkPattern){.kind = PATTERN_RANGE, .tok = pn->tok};
    if (!type_is_int(type) || type == T_INT_LIT)
    {
        if (loud)
        {
            ck_error(c, DIAG_PATTERN_RANGE_NEEDS_INTEGER, pn->tok, ck_type(c, type), NULL, NULL,
                     NULL);
        }
        return 0;
    }
    const Node *ends[2] = {pn->Pattern.lo, pn->Pattern.hi};
    for (int e = 0; e < 2; e++)
    {
        uint64_t v;
        if (!ends[e])
        {
            out->hi = cv_max(type) < 0 ? 0 : (uint64_t)cv_max(type); // open: the type's last value
            continue;
        }
        if (!pattern_const(c, ends[e], type, &v))
        {
            if (loud)
            {
                ck_error(c, DIAG_PATTERN_END_UNKNOWN, ends[e]->tok, ck_text(c->m, ends[e]->tok),
                         NULL, NULL, NULL);
            }
            return 0;
        }
        Exact x = ty_signed(type) ? (Exact)(int64_t)v : (Exact)v;
        if (x < cv_min(type) || x > cv_max(type))
        {
            if (loud)
            {
                ck_error(c, DIAG_PATTERN_END_FIT, ends[e]->tok, ck_type(c, type), NULL, NULL, NULL);
            }
            return 0;
        }
        if (e == 0)
        {
            out->lo = (uint64_t)x;
        }
        else
        {
            out->hi = (uint64_t)x;
        }
    }
    int empty = ty_signed(type) ? (int64_t)out->hi < (int64_t)out->lo : out->hi < out->lo;
    if (empty)
    {
        if (loud)
        {
            ck_error(c, DIAG_PATTERN_EMPTY_RANGE, pn->tok, NULL, NULL, NULL, NULL);
        }
        return 0;
    }
    return 1;
}

// A clause's parameter that is a pattern: it must fit the type it is matched with.
int pattern_check_param(Ck *c, const Node *param, TypeId type)
{
    CkPattern p;
    return type != T_NONE && pattern_from(c, param, type, &p, 1);
}

// An arm's pattern known while compiling (a literal, or a name of a constant), for a subject of
// `type`. 0 for `_`, a name known only when the program runs, or an error. `loud`: report a
// literal that does not fit.
static int arm_pattern_in(Ck *c, const Node *pn, TypeId type, CkPattern *out, int loud)
{
    const NodeInfo *i = ck_info(c, pn, 0);
    if (i && i->side) // an arm on a union: the side it names
    {
        *out = (CkPattern){.kind = PATTERN_VALUE, .tok = pn->tok, .lo = (uint64_t)(i->side - 1)};
        return 1;
    }
    if (pn->aux & (PAT_ANY | PAT_COND))
    {
        return 0;
    }
    if (pn->aux & PAT_NAME)
    {
        *out = (CkPattern){.kind = PATTERN_VALUE, .tok = pn->tok};
        return pattern_const(c, pn->Pattern.lo, type, &out->lo);
    }
    if (pn->aux & PAT_ENDS)
    {
        return ends_pattern(c, pn, type, out, loud);
    }
    return pattern_from(c, pn, type, out, loud);
}

int arm_pattern(Ck *c, const Node *pn, TypeId type, CkPattern *out)
{
    return arm_pattern_in(c, pn, type, out, 0);
}

int arm_pattern_loud(Ck *c, const Node *pn, TypeId type, CkPattern *out)
{
    return arm_pattern_in(c, pn, type, out, 1);
}
