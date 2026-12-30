// number.c: numbers that are written, and what goes where a type is wanted. A number has no type
// until it meets one: it is kept in 128 bits, and then it fits or it does not.
#include "v4/body/number.h"

#include <stdio.h>
#include <string.h>

__int128 number_least(int ty)
{
    return tear_signed[ty] ? -((__int128)1 << (tear_bits[ty] - 1)) : 0;
}

__int128 number_most(int ty)
{
    return ((__int128)1 << (tear_bits[ty] - tear_signed[ty])) - 1;
}

static const char *digits(Reader *r, __int128 n)
{
    char *b = TEAR_TEMP(r->at, char, 48), *p = b + 47;
    unsigned __int128 v = n < 0 ? -(unsigned __int128)n : (unsigned __int128)n;
    *p = 0;
    do
    {
        *--p = (char)('0' + (int)(v % 10));
        v /= 10;
    } while (v);
    if (n < 0)
    {
        *--p = '-';
    }
    return p;
}

GateVal number_as(Reader *r, __int128 n, int ty, uint32_t at)
{
    if (n < number_least(ty) || n > number_most(ty))
    {
        read_wrong(r, at, "%s does not fit %s (%s to %s, %d bits)", digits(r, n),
                   read_type_says(r, type_plain(ty)), digits(r, number_least(ty)),
                   digits(r, number_most(ty)), tear_bits[ty]);
    }
    return gate_number(ty, (int64_t)n);
}

// (64 bits: more than any type holds is not read yet, as a value with no type)
Expr number_op(Reader *r, int op, const Expr *a, const Expr *b, uint32_t at)
{
    __int128 x = a->n, y = b->n, n = 0;
    Expr e = {.kind = EXPR_NUMBER, .at = at};
    switch (op)
    {
    case OP_ADD:
        n = x + y;
        break;
    case OP_SUB:
        n = x - y;
        break;
    case OP_MUL:
        if (__builtin_mul_overflow(x, y, &n))
        {
            read_not_yet(r, "a number of more than 128 bits");
        }
        break;
    case OP_DIV:
        n = x / y;
        break;
    default:
        n = op == OP_EQ   ? x == y
            : op == OP_NE ? x != y
            : op == OP_LT ? x < y
            : op == OP_GE ? x >= y
            : op == OP_LE ? x <= y
                          : x > y;
        return expr_value(gate_number(TY_BOOL, (int64_t)n), at);
    }
    if (n > (__int128)1 << 100 || n < -((__int128)1 << 100))
    {
        read_not_yet(r, "a number of more than 100 bits");
    }
    e.n = n;
    return e;
}

GateVal read_value(Reader *r, Expr e)
{
    if (e.kind == EXPR_NUMBER)
    {
        return number_as(r, e.n, TY_I32, e.at);
    }
    if (e.kind != EXPR_VALUE)
    {
        read_not_yet(r, "this value");
    }
    return gate_made(r->g, e.v);
}

static int is_type(const Expr *e, const Type *t)
{
    const Type *is = read_expr_type(e);
    return e->kind == EXPR_VALUE && (is == t || type_same(is, t));
}

static int is_number(const Type *t)
{
    return t->kind == TYPE_SCALAR && t->ty != TY_BOOL;
}

GateVal read_as(Reader *r, Expr e, const Type *t, Goes why, uint32_t at)
{
    if (e.kind == EXPR_NUMBER && is_number(t))
    {
        return number_as(r, e.n, t->ty, e.at);
    }
    if (is_type(&e, t))
    {
        return gate_made(r->g, e.v);
    }
    read_does_not_go(r, e, t, why, at);
}

void read_does_not_go(Reader *r, Expr e, const Type *t, Goes why, uint32_t at)
{
    const char *want = read_type_says(r, t), *is = read_expr_says(r, &e), *x = r->s.text + e.at;
    const Type *has = read_expr_type(&e);
    const int refers = t->kind == TYPE_REF && has && type_same(read_ref_of(r, t), has) && e.len;
    if (refers && why != GOES_ASSIGN)
    {
        read_wrong(r, e.at,
                   why == GOES_FIRST
                       ? "cannot initialize %s with %s: pass a reference to it, `&%.*s`"
                       : "`%4$.*3$s` should be %1$s, as the function declares, but it is "
                         "%2$s: pass a reference to it, `&%4$.*3$s`",
                   want, is, (int)e.len, x);
    }
    if (why == GOES_FIRST && e.len && has && has->kind == TYPE_REF &&
        type_same(read_ref_of(r, has), t))
    {
        read_wrong(r, e.at,
                   "cannot initialize %s with %s: it is a reference, and `*%.*s` is the value it "
                   "points to",
                   want, is, (int)e.len, x);
    }
    switch (why)
    {
    case GOES_FIRST:
        read_wrong(r, e.at, "cannot initialize %s with %s", want, is);
    case GOES_ASSIGN:
        read_wrong(r, at, "cannot assign %s to %s", is, want);
    default:
        if (e.len)
        {
            read_wrong(r, at, "`%.*s` should be %s, as the function declares, but it is %s",
                       (int)e.len, r->s.text + e.at, want, is);
        }
        read_wrong(r, at, "the result should be %s, as the function declares, but it is %s", want,
                   is);
    }
}

GateVal number_argument(Reader *r, Expr e, const Param *p, uint32_t which, const Type *f)
{
    if (e.kind == EXPR_NUMBER && is_number(p->t))
    {
        return number_as(r, e.n, p->t->ty, e.at);
    }
    if (is_type(&e, p->t))
    {
        return gate_made(r->g, e.v);
    }
    uint32_t len;
    const int refers = p->t->kind == TYPE_REF && read_expr_type(&e) &&
                       type_same(read_ref_of(r, p->t), read_expr_type(&e));
    which -= !f->at && r->p->item[f->item].of;
    if (refers && e.len)
    {
        const char *x = r->s.text + e.at, *who = strand_name(r->p, f, &len);
        read_wrong(
            r, e.at,
            "`%.*s` should be %s, but it is %s: pass a reference to it, `&%.*s` (argument %u "
            "of '%.*s', parameter '%.*s')",
            (int)e.len, x, read_type_says(r, p->t), read_expr_says(r, &e), (int)e.len, x, which,
            (int)len, who, (int)p->len, r->s.text + p->at);
    }
    const char *t = r->s.text, *want = read_type_says(r, p->t), *is = read_expr_says(r, &e),
               *name = strand_name(r->p, f, &len);
    if (e.kind == EXPR_NOTHING)
    {
        read_wrong(r, e.at, "argument %u has no value", which);
    }
    if (e.len)
    {
        read_wrong(r, e.at,
                   "`%.*s` should be %s, but it is %s (argument %u of '%.*s', parameter '%.*s')",
                   (int)e.len, t + e.at, want, is, which, (int)len, name, (int)p->len, t + p->at);
    }
    read_wrong(r, e.at, "argument %u of '%.*s' should be %s, but it is %s (parameter '%.*s')",
               which, (int)len, name, want, is, (int)p->len, t + p->at);
}
