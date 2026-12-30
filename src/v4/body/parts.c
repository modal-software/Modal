// parts.c: values of more than one part, and the first of them: a slice, that is where its first
// element is and how many there are. A text is a slice of bytes. The parts go about each by itself,
// in registers, and are written together only where a function gives them back.
#include "v4/body/number.h"
#include "v4/say/doors.h"

#include <string.h>

Expr read_of_parts(const Type *t, const GateVal *part, uint32_t at)
{
    if (t->kind == TYPE_SCALAR)
    {
        return expr_value(*part, at);
    }
    return (Expr){.kind = EXPR_PARTS, .at = at, .t = t, .part = part};
}

const GateVal *read_parts(Reader *r, const Expr *e)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, 2);
    switch (e->kind)
    {
    case EXPR_PARTS:
        return e->part;
    case EXPR_PLACE:
        return read_at(r, e);
    case EXPR_VALUE:
        *v = gate_made(r->g, e->v);
        return v;
    case EXPR_TEXT:
    {
        uint32_t n;
        const char *b = read_text(r, (uint32_t)e->n, &n);
        v[0] = n ? gate_text(r->g, b, n) : gate_number(TY_U64, 0);
        v[1] = gate_number(TY_U64, n);
        return v;
    }
    default:
        read_not_yet(r, "this value");
    }
}

GateVal read_where(Reader *r, TearRef place) // its address
{
    return r->g->dead            ? gate_number(TY_U64, 0)
           : ref_is_place(place) ? gate_address(r->g, place, 0)
                                 : gate_ref(TY_U64, place);
}

int read_goes(const Expr *e, const Type *t)
{
    if (e->kind == EXPR_ARRAY)
    {
        return t->kind == TYPE_SLICE && !t->writes && type_same(t->of, type_plain(e->a.ty));
    }
    const Type *is = e->kind == EXPR_VALUE || e->kind == EXPR_PARTS || e->kind == EXPR_TEXT ||
                             e->kind == EXPR_PLACE
                         ? read_expr_type(e)
                         : NULL;
    if (is && t->kind == TYPE_SLICE && is != t)
    {
        const Type *of = is->kind == TYPE_SLICE && is->writes >= t->writes              ? is->of
                         : is->kind == TYPE_REF && is->of && is->of->kind == TYPE_ARRAY ? is->of->of
                                                                                        : NULL;
        return of && type_same(of, t->of);
    }
    if (t->kind == TYPE_UNION && !(is && type_same(is, t)))
    {
        return read_side_of(e, t) >= 0;
    }
    return is && (type_same(is, t) || (t->kind == TYPE_ERROR && is->kind == TYPE_NOTHING &&
                                       e->kind == EXPR_PARTS)); // (nil: no error)
}

const GateVal *read_parts_as(Reader *r, Expr e, const Type *t, Goes why, uint32_t at)
{
    if (t->kind == TYPE_UNION &&
        (e.kind == EXPR_NUMBER || e.kind == EXPR_ARRAY || !type_same(read_expr_type(&e), t)))
    {
        return read_as_side(r, e, t, at);
    }
    if (e.kind == EXPR_NUMBER || !read_goes(&e, t))
    {
        GateVal *v = TEAR_TEMP(r->at, GateVal, 1);
        *v = read_as(r, e, t, why, at);
        return v;
    }
    const Type *is = e.kind == EXPR_ARRAY ? NULL : read_expr_type(&e);
    if (is && is->kind == TYPE_NOTHING && t->kind == TYPE_ERROR)
    {
        return read_error(r, 0, at).part;
    }
    if (is && is->kind == TYPE_REF && t->kind == TYPE_SLICE) // all of the array
    {
        GateVal *all = TEAR_TEMP(r->at, GateVal, 2);
        all[0] = *read_parts(r, &e);
        all[1] = gate_number(TY_U64, is->of->count);
        return all;
    }
    if (is)
    {
        return read_parts(r, &e);
    }
    GateVal *v = TEAR_TEMP(r->at, GateVal, 2);
    r->acts |= e.a.promise != 0;
    GateArray a = gate_kept(r->g, e.a);
    v[0] = read_where(r, a.place);
    v[1] = gate_number(TY_U64, a.count);
    return v;
}

uint32_t read_new_vars(Reader *r, const Type *t, const GateVal *first)
{
    uint32_t var = 0;
    for (uint32_t i = 0; i < t->values; i++)
    {
        const int ty = type_part(t, i);
        uint32_t one = gate_var(r->g, ty, first ? first[i] : gate_number(ty, 0));
        var = i ? var : one;
    }
    return var;
}

void read_set_vars(Reader *r, uint32_t var, const Type *t, const GateVal *v)
{
    if (t->values > 1) // `a = b`, where b has parts of a: all of them are what they were
    {
        v = read_fixed(r, t, v);
    }
    for (uint32_t i = 0; i < t->values; i++)
    {
        gate_set(r->g, var + i, v[i]);
    }
}

const GateVal *read_get_vars(Reader *r, uint32_t var, const Type *t)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values);
    for (uint32_t i = 0; i < t->values; i++)
    {
        v[i] = r->g->dead ? gate_number(type_part(t, i), 0) : gate_get(r->g, var + i);
    }
    return v;
}

const GateVal *read_fixed(Reader *r, const Type *t, const GateVal *v)
{
    GateVal *k = TEAR_TEMP(r->at, GateVal, t->values);
    for (uint32_t i = 0; i < t->values; i++)
    {
        k[i] = gate_made(r->g, v[i]);
        if (k[i].kind == GATE_REF && ref_is_var(k[i].a) && !r->g->dead)
        {
            k[i] = gate_get(r->g, gate_var(r->g, k[i].ty, k[i]));
        }
    }
    return k;
}

void read_give_parts(Reader *r, const Type *t, const GateVal *v)
{
    for (uint32_t i = 0; i < t->values; i++)
    {
        gate_store(r->g, type_part(t, i), r->result, type_up(t, i), v[i]);
    }
    gate_return(r->g, r->face->fails ? gate_number(TY_U64, 0) : (GateVal){0});
}

// ---- texts --------------------------------------------------------------------------------------

const char *read_text(Reader *r, uint32_t word, uint32_t *n)
{
    Scan s = {.text = r->s.text};
    scan_from(&s, word);
    const char *c = s.text + word + 1, *end = c + s.len - 2;
    if (!memchr(c, '\\', s.len - 2))
    {
        *n = s.len - 2;
        return c;
    }
    char *to = TEAR_TEMP(r->at, char, s.len), *t = to;
    for (; c < end; c++)
    {
        *t = *c;
        if (*c == '\\')
        {
            static const char known[] = "ntr0\\\"", is[] = "\n\t\r\0\\\"";
            const char *k = *++c ? strchr(known, *c) : NULL;
            if (!k)
            {
                read_wrong(r, word,
                           "unknown escape '\\%c' in a string (known: \\n \\t \\r \\0 \\\\ \\\")",
                           *c);
            }
            *t = is[k - known];
        }
        t++;
    }
    *n = (uint32_t)(t - to);
    return to;
}

GateVal read_same_text(Reader *r, const GateVal *a, const GateVal *b)
{
    Gate *g = r->g;
    gate_keep_all(g);
    r->ways = 1;
    if (r->how == READ_SHORT)
    {
        read_leave(r);
    }
    uint32_t is = gate_var(g, TY_BOOL, gate_number(TY_BOOL, 0)), end = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, a[1], b[1]), end);
    const GateVal v[3] = {a[0], b[0], a[1]};
    gate_set(g, is, gate_call(g, TY_BOOL, r->p->nitem + DOOR_SAME, v, 3));
    gate_place(g, end);
    return g->dead ? gate_number(TY_BOOL, 0) : gate_get(g, is);
}

// ---- slices -------------------------------------------------------------------------------------

int read_is_slice(const Expr *e)
{
    return e->kind == EXPR_TEXT ||
           ((e->kind == EXPR_PARTS || e->kind == EXPR_PLACE) && e->t->kind == TYPE_SLICE);
}

static GateVal place(Reader *r, Expr *e) // an index, or an end of a slice
{
    read_made(r, e);
    if (e->kind == EXPR_NUMBER)
    {
        return number_as(r, e->n, TY_U64, e->at);
    }
    if (e->kind != EXPR_VALUE || e->v.ty == TY_BOOL)
    {
        read_wrong(r, e->at, "an index is an integer, not %s", read_expr_says(r, e));
    }
    return gate_to(r->g, TY_U64, e->v);
}

static GateVal plus(Reader *r, GateVal a, int64_t n)
{
    return gate_op(r->g, OP_ADD, TY_U64, a, gate_number(TY_U64, n));
}

// lo..hi of v, whose elements are `of`: at the `..`. at: of the `[`. count: how many an array has,
// that is known now (0: it is not one).
static Expr part_of(Reader *r, const Type *t, const GateVal *v, const Expr *lo, uint32_t at,
                    uint32_t count)
{
    Gate *g = r->g;
    Scan *s = &r->s;
    Expr from = lo ? *lo : (Expr){.kind = EXPR_NUMBER}, to = {0};
    scan_next(s);
    const int open = s->kind == ']';
    const char *says = NULL;
    if (count)
    {
        says = read_type_says(r, type_array(r->at, t->of, count));
    }
    if (count && from.kind == EXPR_NUMBER && (from.n < 0 || from.n > count))
    {
        read_wrong(r, from.at, "the slice's start %lld is past the end of %s (0 to %u)",
                   (long long)from.n, says, count);
    }
    GateVal first = place(r, &from), end = v[1];
    if (!open)
    {
        r->paren++;
        to = read_made_expr(r, 0);
        r->paren--;
        if (count && to.kind == EXPR_NUMBER && (to.n < 0 || to.n >= count))
        {
            read_wrong(r, to.at, "the slice's end %lld is past the end of %s (0 to %u)",
                       (long long)to.n, says, count - 1);
        }
        GateVal last = place(r, &to);
        r->acts = 1;
        gate_bound_by(g, last, end, (GateSite){STOP_END, at, 0});
        end = plus(r, last, 1);
    }
    read_expect(r, ']');
    if (first.kind != GATE_NUMBER || first.n)
    {
        r->acts = 1;
        gate_bound_by(g, first, plus(r, end, 1), (GateSite){STOP_START, at, 0});
    }
    GateVal *k = TEAR_TEMP(r->at, GateVal, 2);
    const GateVal size = gate_number(TY_U64, type_size(t->of));
    k[0] = gate_op(g, OP_ADD, TY_U64, v[0], gate_op(g, OP_MUL, TY_U64, first, size));
    k[1] = gate_op(g, OP_SUB, TY_U64, end, first);
    Expr all = read_of_parts(t, k, at);
    all.writes = count || t->writes;
    return all;
}

Expr read_array_slice(Reader *r, const GateArray *a, const Expr *lo, uint32_t at)
{
    const Type *t = type_slice(r->at, type_plain(a->ty), 0);
    Expr e = {.kind = EXPR_ARRAY, .at = at, .a = *a};
    return part_of(r, t, read_parts_as(r, e, t, GOES_FIRST, at), lo, at, a->count);
}

GateVal read_element(Reader *r, const Type *t, const GateVal *v, GateVal i) // that is inside
{
    Gate *g = r->g;
    const int ty = t->of->ty;
    if (g->dead || v[0].kind != GATE_REF) // (nobody comes: it is empty)
    {
        return gate_number(ty, 0);
    }
    return gate_load_at(g, ty, v[0].a, i);
}

Expr read_of_slice(Reader *r, Expr e)
{
    Scan *s = &r->s;
    const uint32_t at = s->at, sees = e.sees;
    const Type *t = read_expr_type(&e);
    const GateVal *v = read_parts(r, &e);
    if (s->kind == '.')
    {
        scan_next(s);
        const uint32_t name = s->at;
        if (s->kind == T_NAME && s->len == 3 && !memcmp(s->text + s->at, "len", 3))
        {
            scan_next(s);
            return expr_value(v[1], at);
        }
        if (s->kind == T_NAME && s->len == 2 && !memcmp(s->text + s->at, "at", 2))
        {
            scan_next(s);
            return expr_value(v[0], at);
        }
        read_wrong(r, name, "a value of type %s has no member '%.*s'", read_type_says(r, t),
                   (int)s->len, s->text + s->at);
    }
    scan_next(s);
    if (s->kind == T_RANGE)
    {
        e = part_of(r, t, v, NULL, at, 0);
        e.sees = sees;
        return e;
    }
    r->paren++;
    Expr i = read_made_expr(r, 0);
    r->paren--;
    if (s->kind == T_RANGE)
    {
        e = part_of(r, t, v, &i, at, 0);
        e.sees = sees;
        return e;
    }
    read_expect(r, ']');
    if (s->kind == '=' && !s->line && !t->writes)
    {
        read_wrong(r, s->at,
                   t == &type_text
                       ? "a []u8 is read only: its bytes cannot be assigned"
                       : "a slice ([..]T) is read only: `&x[1..]` makes one that writes "
                         "x (a *[..]T)");
    }
    GateVal k = place(r, &i);
    r->acts = 1;
    gate_bound_by(r->g, k, v[1], (GateSite){STOP_INDEX, at, t == &type_text ? 0 : -1});
    if (t->of->kind == TYPE_SCALAR && (s->kind != '=' || s->line))
    {
        return expr_value(read_element(r, t, v, k), at);
    }
    Expr one = {.kind = EXPR_PLACE, .at = at, .t = type_array(r->at, t->of, 1), .sees = sees};
    one.place = (Place){.at = v[0], .block = sees};
    return read_one_of(r, one, k);
}
