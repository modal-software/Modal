// union.c: a value that is one of some types: which side it is, and the words that this side uses.
// In memory the side is one byte, and what it holds is as the side itself has it, so an arm may
// give the side a name of its own there and nothing is copied. An error is a number: 0 is none.
#include "v4/body/number.h"

#include <stdio.h>
#include <string.h>

int read_word_is(const Scan *s, const char *word)
{
    return s->kind == T_NAME && s->len == strlen(word) && !memcmp(s->text + s->at, word, s->len);
}

static _Noreturn void side_twice(Reader *r, const Type *t, uint32_t at)
{
    if (t->kind == TYPE_NOTHING)
    {
        read_wrong(r, at, "a union has one `nil`");
    }
    const Item *it = &r->p->item[r->self];
    read_wrong(r, at,
               "'%.*s' has two sides of one type, %s: a side is told by its type. Give one of them "
               "a struct of its own",
               (int)it->len, r->p->text + it->name, read_type_says(r, t));
}

const Type *read_sides(Reader *r, const Type *first, int *fails)
{
    const Type *side[SIDES_MOST];
    uint32_t n = 0;
    int known = 1;
    uint32_t at = r->s.at;
    for (const Type *t = first;;)
    {
        if (fails && t == &type_error)
        {
            *fails = 1;
        }
        else
        {
            known &= t != NULL;
            for (uint32_t i = 0; t && i < n; i++)
            {
                if (type_same(side[i], t))
                {
                    side_twice(r, t, at);
                }
            }
            if (n == SIDES_MOST || (t && (t->memory || t->kind == TYPE_ARRAY)))
            {
                read_not_yet(r, "a union with this side");
            }
            side[n++] = t;
        }
        if (r->s.kind != ',' || r->s.line)
        {
            break;
        }
        scan_next(&r->s);
        at = r->s.at;
        const int nil = read_word_is(&r->s, "nil");
        if (nil)
        {
            scan_next(&r->s);
        }
        t = nil ? &type_nothing : read_type(r);
    }
    return n == 0   ? &type_nothing
           : n == 1 ? side[0]
           : known  ? type_union(r->at, NO_ITEM, side, n)
                    : NULL;
}

// The side by the name it has where the union is declared.
const char *read_side_name(Reader *r, const Type *t, uint32_t which, int *len)
{
    if (t->item == NO_ITEM)
    {
        const char *is =
            t->arg[which]->kind == TYPE_NOTHING ? "nil" : read_type_says(r, t->arg[which]);
        *len = (int)strlen(is);
        return is;
    }
    Scan s = r->s;
    scan_from(&s, r->p->item[t->item].open);
    for (; which; which -= s.kind == ',', scan_next(&s))
    {
    }
    const uint32_t at = s.at;
    uint32_t end = at;
    while (s.kind != T_END && s.kind != ',' && (!s.line || s.at == at))
    {
        end = s.at + s.len;
        scan_next(&s);
    }
    *len = (int)(end - at);
    return s.text + at;
}

const char *read_sides_say(Reader *r, const Type *t) // `u64, text or nil`
{
    char *b = TEAR_TEMP(r->at, char, 300);
    b[0] = 0;
    for (uint32_t i = 0, n = 0; i < t->narg && n < 299; i++)
    {
        int len;
        const char *one = read_side_name(r, t, i, &len);
        n += (uint32_t)snprintf(b + n, 300 - n, "%s%.*s",
                                !i                 ? ""
                                : i + 1 == t->narg ? " or "
                                                   : ", ",
                                len, one);
    }
    return b;
}

// ---- which side ---------------------------------------------------------------------------------

int read_side_of(const Expr *e, const Type *t)
{
    int side = -1;
    for (uint32_t i = 0; i < t->narg; i++)
    {
        const Type *k = t->arg[i];
        if (e->kind == EXPR_NUMBER ? k->kind == TYPE_SCALAR && k->ty != TY_BOOL : read_goes(e, k))
        {
            if (side >= 0 && e->kind == EXPR_NUMBER)
            {
                return -2; // it may be more than one
            }
            side = side >= 0 ? side : (int)i;
        }
    }
    return side;
}

// How the i-th value of a side is inside the words of the union.
typedef struct
{
    int ty, word; // its type; the type of a word
    uint32_t which, shift;
} Inside;

static Inside inside(const Type *t, const Type *side, uint32_t i)
{
    const uint32_t up = (uint32_t)type_up(side, i), size = tear_bits[t->part[1].ty] / 8;
    return (Inside){type_part(side, i), t->part[1].ty, 1 + up / size, up % size * 8};
}

static int without_sign(int ty)
{
    static const uint8_t of[TY_COUNT] = {[TY_BOOL] = TY_U8, [TY_U8] = TY_U8,   [TY_I8] = TY_U8,
                                         [TY_U16] = TY_U16, [TY_I16] = TY_U16, [TY_U32] = TY_U32,
                                         [TY_I32] = TY_U32, [TY_U64] = TY_U64, [TY_I64] = TY_U64};
    return of[ty];
}

const GateVal *read_as_side(Reader *r, Expr e, const Type *t, uint32_t at)
{
    const int is = read_side_of(&e, t);
    if (is == -2)
    {
        read_wrong(r, e.at,
                   "'%s' is %s, and this number could be more than one of them: say which, "
                   "`u64(%lld)`",
                   read_type_says(r, t), read_sides_say(r, t), (long long)e.n);
    }
    if (is < 0)
    {
        read_wrong(r, at, "'%s' is %s, and this value is %s", read_type_says(r, t),
                   read_sides_say(r, t), read_expr_says(r, &e));
    }
    const Type *side = t->arg[is];
    const GateVal *v = side->values ? read_parts_as(r, e, side, GOES_FIRST, at) : NULL;
    GateVal *to = TEAR_TEMP(r->at, GateVal, t->values);
    to[0] = gate_number(TY_U8, is);
    for (uint32_t i = 1; i < t->values; i++)
    {
        to[i] = gate_number(t->part[i].ty, 0);
    }
    for (uint32_t i = 0; i < side->values; i++)
    {
        const Inside k = inside(t, side, i);
        GateVal x = gate_to(r->g, k.word, gate_to(r->g, without_sign(k.ty), v[i]));
        x = gate_op(r->g, OP_SHL, k.word, x, gate_number(k.word, k.shift));
        to[k.which] = gate_op(r->g, OP_ADD, k.word, to[k.which], x);
    }
    return to;
}

GateVal read_tag(Reader *r, const Expr *e)
{
    if (e->kind != EXPR_PLACE)
    {
        return e->part[0];
    }
    return e->place.at.kind == GATE_NOTHING ? gate_get(r->g, e->place.var)
                                            : gate_load(r->g, TY_U8, e->place.at, e->place.up);
}

Expr read_side(Reader *r, const Expr *e, uint32_t which)
{
    const Type *t = read_expr_type(e), *side = t->arg[which];
    if (!side->values)
    {
        return (Expr){.kind = EXPR_PARTS, .at = e->at, .t = side};
    }
    if (e->kind == EXPR_PLACE && e->place.at.kind != GATE_NOTHING)
    {
        Expr to = *e;
        to.t = side;
        to.len = 0;
        to.sees = type_views(side) ? e->sees : 0;
        to.place.up += (int32_t)t->part[1].up;
        return to;
    }
    const GateVal *from = read_parts(r, e);
    GateVal *v = TEAR_TEMP(r->at, GateVal, side->values);
    for (uint32_t i = 0; i < side->values; i++)
    {
        const Inside k = inside(t, side, i);
        v[i] = gate_op(r->g, OP_SHR, k.word, from[k.which], gate_number(k.word, k.shift));
        v[i] = gate_to(r->g, k.ty, v[i]);
    }
    Expr to = read_of_parts(side, v, e->at);
    to.sees = type_views(side) ? e->sees : 0;
    return to;
}

void read_named_side(Reader *r, uint64_t hash, const Expr *e, uint32_t which, int far)
{
    Expr side = read_side(r, e, which);
    if (far && side.kind == EXPR_PLACE &&
        (side.t->kind == TYPE_SCALAR || side.t->kind == TYPE_STRUCT))
    {
        side = read_refer(r, side, side.at);
    }
    if (side.kind == EXPR_PARTS && !side.t->values) // (nothing is there to be named)
    {
        return;
    }
    const Name *was = read_name(r, hash);
    const uint32_t at = was && was->at ? was->at : e->at;
    if (side.kind != EXPR_PLACE)
    {
        Name *n = read_bind(r, hash, at, IS_PARAM);
        n->sees = side.sees;
        n->t = side.kind == EXPR_PARTS ? side.t : NULL;
        n->part = side.kind == EXPR_PARTS ? side.part : NULL;
        n->v = side.kind == EXPR_VALUE ? side.v : (GateVal){0};
        return;
    }
    Name *n = read_bind(r, hash, at, side.place.fixed ? IS_VALUE : IS_VARIABLE);
    n->t = side.t;
    n->held = 1;
    n->where = side.place.at;
    n->up = side.place.up;
    n->sees = side.sees;
    n->far = !side.place.block;
    n->block = side.place.block ? side.place.block : n->block;
}

// ---- errors -------------------------------------------------------------------------------------

Expr read_error(Reader *r, int64_t number, uint32_t at)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, 1);
    *v = gate_number(TY_U64, number);
    return read_of_parts(&type_error, v, at);
}

int read_is_error(const Expr *e)
{
    return e->kind == EXPR_PARTS && e->t == &type_error;
}

void read_goes_up(Reader *r, GateVal error, uint32_t at, int sure)
{
    uint64_t hash;
    if (r->p->item[r->self].kind != ITEM_FUNCTION) // (a value of the module: it is computed now)
    {
        read_not_yet(r, "a value that cannot be computed now");
    }
    if (!r->face->fails)
    {
        uint32_t len = r->p->item[r->self].len;
        const char *x = r->s.text + at, *in = r->s.text + r->p->item[r->self].name;
        const int n = (int)scan_name(x, &hash);
        read_wrong(r, at,
                   "'%.*s' can fail, and its error is not handled here: bind it, `n, e := "
                   "%.*s(...)`, or say that '%.*s' can fail too (`, error` in its result)",
                   n, x, n, x, (int)len, in);
    }
    if (r->how == READ_FACE)
    {
        return;
    }
    if (sure)
    {
        gate_return(r->g, error);
        return;
    }
    r->ways = 1;
    gate_keep_all(r->g);
    const uint32_t none = gate_label(r->g);
    gate_jump_false(r->g, gate_op(r->g, OP_NE, TY_U64, error, gate_number(TY_U64, 0)), none);
    gate_return(r->g, error);
    gate_place(r->g, none);
}
