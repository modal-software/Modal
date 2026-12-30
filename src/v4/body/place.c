// place.c: what is somewhere: structs, their fields, references, and the names whose address is
// taken. A struct that nobody points to is only its values, each in a variable of the tape, as if
// it had been written as many names. If somebody takes its address, or a method may change it, it
// is in memory from its beginning: the text of the body says so before it is read.
#include "v4/body/number.h"

#include <string.h>

// ---- names whose address is taken ---------------------------------------------------------------

static void taken(Reader *r, uint64_t hash)
{
    r->taken[hash >> 6 & 3] |= (uint64_t)1 << (hash & 63);
}

static int is_taken(const Reader *r, uint64_t hash)
{
    return r->taken[hash >> 6 & 3] >> (hash & 63) & 1;
}

// `&x`, and `x.f(` or `x.a.f(`: a method may be told where x is. (`x.(f)` is not one.)
void read_look(Reader *r, uint32_t body, uint32_t end)
{
    const char *t = r->s.text, *stop = t + end;
    if (r->looked == body)
    {
        return;
    }
    r->looked = body;
    memset(r->taken, 0, sizeof r->taken);
    for (const char *c = t + body; (c = memchr(c, '&', (size_t)(stop - c))); c++)
    {
        uint64_t hash;
        const char *n = c + 1;
        while (*n == ' ')
        {
            n++;
        }
        if (scan_name(n, &hash))
        {
            taken(r, hash);
        }
    }
    if (!r->p->methods)
    {
        return;
    }
    for (const char *c = t + body; (c = memchr(c, '(', (size_t)(stop - c))); c++)
    {
        const char *n = c;
        uint32_t dots = 0;
        while (n > t + body && (scan_is_name(n[-1]) || n[-1] == '.'))
        {
            dots += *--n == '.';
        }
        uint64_t hash;
        if (dots && n < c && scan_name(n, &hash))
        {
            taken(r, hash);
        }
    }
}

// ---- places -------------------------------------------------------------------------------------

int type_views(const Type *t)
{
    if (t->kind == TYPE_STRUCT)
    {
        for (uint32_t i = 0; i < t->nfield; i++)
        {
            if (type_views(t->field[i].t))
            {
                return 1;
            }
        }
        return 0;
    }
    for (uint32_t i = 0; t->kind == TYPE_UNION && i < t->narg; i++)
    {
        if (type_views(t->arg[i]))
        {
            return 1;
        }
    }
    return t->kind == TYPE_SLICE || t->kind == TYPE_REF;
}

void read_kept(Reader *r, const Expr *e, uint32_t block)
{
    if (e->fixed)
    {
        uint64_t hash;
        const char *x = r->s.text + e->fixed;
        const int len = (int)scan_name(x, &hash);
        read_wrong(r, e->at,
                   "'%.*s' is immutable (bound with `:=`): a reference to it kept in a variable, a "
                   "literal or a result could write it. Declare it type-first, `T %.*s`, or give "
                   "`&%.*s` to the call that uses it",
                   len, x, len, x, len, x);
    }
    if (e->sees > block)
    {
        read_not_yet(r, "the address of what ends before the place where it is kept");
    }
}

static GateVal frame(Reader *r, const Type *t) // memory for it
{
    return gate_ref(TY_U64, r->g->dead ? REF_FRAME : gate_area(r->g, (type_size(t) + 7) & ~7u));
}

int read_hold(Reader *r, Name *n, const Type *t, const GateVal *v)
{
    // (an arm may write in the side it opened, so a union that changes is somewhere)
    const int memory = is_taken(r, n->hash) || t->kind == TYPE_ARRAY || t->memory ||
                       (n->kind == IS_VARIABLE && type_has_union(t));
    if (!memory && t->kind != TYPE_STRUCT)
    {
        return 0;
    }
    n->t = t;
    n->held = 1;
    if (!memory)
    {
        n->var = read_new_vars(r, t, v);
        return 1;
    }
    n->where = frame(r, t);
    if (v)
    {
        const Expr to = {.kind = EXPR_PLACE, .t = t, .place = {.at = n->where}};
        read_put(r, &to, v);
    }
    else if (!r->g->dead)
    {
        gate_zero(r->g, n->where.a);
    }
    return 1;
}

Expr read_held(const Reader *r, const Name *n, uint32_t at, uint32_t len)
{
    const int fixed = n->kind == IS_VALUE || n->kind == IS_TYPED || n->kind == IS_PARAM;
    return (Expr){.kind = EXPR_PLACE,
                  .at = at,
                  .len = len,
                  .t = n->t,
                  .sees = n->sees,
                  .place = {n->where, n->var, n->up, n->far ? 0 : n->block,
                            1 + (uint32_t)(n - r->name), fixed && !n->far ? n->at : 0}};
}

Expr read_area(Reader *r, const Type *t, const GateVal *v)
{
    Expr e = {.kind = EXPR_PLACE, .t = t, .place = {.at = frame(r, t), .block = r->block}};
    if (v)
    {
        read_put(r, &e, v);
    }
    else if (!r->g->dead)
    {
        gate_zero(r->g, e.place.at.a);
    }
    return e;
}

const GateVal *read_at(Reader *r, const Expr *e)
{
    const Type *t = e->t;
    if (t->kind == TYPE_ARRAY)
    {
        read_not_yet(r, "an array of structs as a value");
    }
    if (e->place.at.kind == GATE_NOTHING)
    {
        return read_get_vars(r, e->place.var, t);
    }
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values);
    for (uint32_t i = 0; i < t->values; i++)
    {
        v[i] = gate_load(r->g, type_part(t, i), e->place.at, e->place.up + type_up(t, i));
    }
    return v;
}

void read_put(Reader *r, const Expr *e, const GateVal *v)
{
    const Type *t = e->t;
    if (e->place.at.kind == GATE_NOTHING)
    {
        read_set_vars(r, e->place.var, t, v);
        return;
    }
    for (uint32_t i = 0; i < t->values && !r->g->dead; i++)
    {
        gate_store(r->g, type_part(t, i), e->place.at, e->place.up + type_up(t, i), v[i]);
    }
}

void read_assign(Reader *r, const Expr *to, uint32_t sign)
{
    if (to->t->kind == TYPE_ARRAY)
    {
        read_wrong(r, sign, "an array is not assigned whole: assign its elements (`a[i] = v`)");
    }
    r->acts |= to->place.at.kind != GATE_NOTHING;
    Expr e = read_expr_for(r, 0, to->t);
    const GateVal *v = read_parts_as(r, e, to->t, GOES_ASSIGN, sign);
    read_kept(r, &e, to->place.block);
    if (e.sees && to->place.name)
    {
        Name *n = &r->name[to->place.name - 1];
        if (n->told ||
            (r->loop && n->block < r->loop)) // (it was read before, as if it saw nothing)
        {
            read_not_yet(r, "the address of a local that is kept later than it is read");
        }
        n->sees = e.sees > n->sees ? e.sees : n->sees;
    }
    gate_keep_all(r->g);
    read_put(r, to, v);
}

GateVal read_address(Reader *r, const Expr *e)
{
    GateVal at = e->place.at;
    if (r->g->dead)
    {
        return gate_number(TY_U64, 0);
    }
    if (at.kind == GATE_REF && ref_is_place(at.a))
    {
        return gate_address(r->g, at.a, e->place.up);
    }
    return e->place.up ? gate_op(r->g, OP_ADD, TY_U64, at, gate_number(TY_U64, e->place.up)) : at;
}

static Expr reference(Reader *r, const Type *of, GateVal to, uint32_t at)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, 1);
    *v = to;
    return read_of_parts(
        of->kind == TYPE_STRUCT ? type_ref_struct(r->at, of->item) : type_ref(r->at, of), v, at);
}

static void slice_writes(Reader *r, const Expr *e)
{
    if (e->fixed)
    {
        uint64_t hash;
        const char *x = r->s.text + e->fixed;
        read_wrong(r, e->at,
                   "'%.*s' is immutable: a slice that writes needs an array declared type-first, "
                   "`[N]T %.*s`",
                   (int)scan_name(x, &hash), x, (int)scan_name(x, &hash), x);
    }
}

Expr read_refer(Reader *r, Expr e, uint32_t at)
{
    if (e.kind == EXPR_PARTS && e.t->kind == TYPE_SLICE && e.writes)
    {
        Expr to = read_of_parts(type_slice(r->at, e.t->of, 1), e.part, at);
        to.sees = e.sees;
        slice_writes(r, &e);
        return to;
    }
    if (e.kind == EXPR_ARRAY)
    {
        const GateVal where = read_where(r, gate_kept(r->g, e.a).place);
        Expr to = reference(r, type_array(r->at, type_plain(e.a.ty), e.a.count), where, at);
        to.sees = e.sees;
        to.fixed = e.fixed;
        return to;
    }
    if (e.kind != EXPR_PLACE || e.place.at.kind == GATE_NOTHING ||
        (e.t->kind != TYPE_STRUCT && e.t->kind != TYPE_SCALAR && e.t->kind != TYPE_ARRAY &&
         e.t->kind != TYPE_UNION))
    {
        read_not_yet(r, "a reference to this");
    }
    Expr to = reference(r, e.t, read_address(r, &e), at);
    to.sees = e.place.block;
    to.fixed = e.place.fixed;
    return to;
}

Expr read_ref(Reader *r, Expr e, uint32_t at)
{
    if (e.kind != EXPR_PARTS || e.t->kind != TYPE_REF)
    {
        read_wrong(r, at, "only a pointer can be dereferenced");
    }
    GateVal to = r->g->dead ? gate_ref(TY_U64, REF_FRAME) : *read_fixed(r, e.t, e.part);
    return (Expr){.kind = EXPR_PLACE,
                  .at = at,
                  .t = read_ref_of(r, e.t),
                  .sees = e.sees,
                  .place = {.at = to, .block = e.sees}};
}

// ---- fields -------------------------------------------------------------------------------------

static uint32_t method_of(const Reader *r, const Type *t, uint64_t name)
{
    return t->kind == TYPE_STRUCT || (t->kind == TYPE_UNION && t->item != NO_ITEM)
               ? program_find(r->p, program_method(name, r->p->item[t->item].hash))
               : UINT32_MAX;
}

static const TypeField *field_of(const Type *t, uint64_t name)
{
    for (uint32_t i = 0; t->kind == TYPE_STRUCT && i < t->nfield; i++)
    {
        if (t->field[i].hash == name)
        {
            return &t->field[i];
        }
    }
    return NULL;
}

Expr read_one_of(Reader *r, Expr e, GateVal i)
{
    const uint32_t size = type_size(e.t->of);
    GateVal up = gate_op(r->g, OP_MUL, TY_U64, gate_to(r->g, TY_U64, i), gate_number(TY_U64, size));
    GateVal to = gate_op(r->g, OP_ADD, TY_U64, read_address(r, &e), up);
    e.place.at = r->g->dead ? gate_ref(TY_U64, REF_FRAME) : to;
    e.place.up = 0;
    e.t = e.t->of;
    return e;
}

void read_copy_array(Reader *r, const Expr *to, const Expr *from)
{
    GateCount c;
    gate_count(r->g, &c, TY_U64, gate_number(TY_U64, 0), gate_number(TY_U64, to->t->count - 1));
    const GateVal i = gate_get(r->g, c.var);
    const Expr x = read_one_of(r, *from, i), y = read_one_of(r, *to, i);
    read_put(r, &y, read_at(r, &x));
    gate_count_end(r->g, &c);
}

static Expr element(Reader *r, Expr e) // e[i], where e is an array that is somewhere: at the `[`
{
    const uint32_t at = r->s.at, count = e.t->count;
    Expr i = {0};
    scan_next(&r->s);
    r->paren++;
    const int from = r->s.kind != T_RANGE;
    if (from)
    {
        i = read_made_expr(r, 0);
    }
    r->paren--;
    if (r->s.kind == T_RANGE)
    {
        const Expr all = read_loaded(r, e);
        if (all.kind != EXPR_ARRAY)
        {
            read_not_yet(r, "a part of an array of structs");
        }
        Expr part = read_array_slice(r, &all.a, from ? &i : NULL, at);
        part.sees = e.place.block;
        return part;
    }
    read_expect(r, ']');
    if (i.kind == EXPR_NUMBER && (i.n < 0 || i.n >= count))
    {
        read_wrong(r, i.at, "index %lld is out of range for %s (0 to %u)", (long long)i.n,
                   read_type_says(r, e.t), count - 1);
    }
    if (i.kind == EXPR_NUMBER)
    {
        e.place.up += (int32_t)i.n * (int32_t)type_size(e.t->of);
        e.t = e.t->of;
    }
    else if (i.kind != EXPR_VALUE || i.v.ty == TY_BOOL)
    {
        read_wrong(r, i.at, "an index is an integer, not %s", read_expr_says(r, &i));
    }
    else
    {
        r->acts = 1;
        gate_bound(r->g, i.v, count, (GateSite){STOP_INDEX, at, (int32_t)count});
        e = read_one_of(r, e, i.v);
    }
    e.len = 0;
    e.at = at;
    return e;
}

static Expr field(Reader *r, Expr e, const TypeField *f, uint32_t at) // f of e
{
    if (f->fixed && f->t->kind == TYPE_ARRAY && r->s.kind == '[')
    {
        Scan s = r->s;
        uint32_t open = 0;
        do
        {
            open += s.kind == '[';
            open -= s.kind == ']';
            scan_next(&s);
        } while (open && s.kind != T_END);
        if (s.kind == '=' && !s.line)
        {
            const char *x = r->s.text + f->at;
            read_wrong(
                r, s.at,
                "'%.*s' is immutable (declared `%.*s: T`). Declare it type-first, `T %.*s`, to "
                "assign to its elements",
                (int)f->len, x, (int)f->len, x, (int)f->len, x);
        }
    }
    const uint32_t sees = type_views(f->t) ? e.sees : 0;
    if (e.kind != EXPR_PLACE && f->t->kind == TYPE_ARRAY)
    {
        e = read_area(r, e.t, e.part);
    }
    if (e.kind != EXPR_PLACE)
    {
        e = read_of_parts(f->t, e.part + f->part, at);
        e.sees = sees;
        return e;
    }
    e.sees = sees;
    e.at = at;
    e.len = 0;
    e.t = f->t;
    e.place.var += f->part;
    e.place.up += (int32_t)f->up;
    return e;
}

Expr read_body(Reader *r, Expr e)
{
    const Type *t = read_expr_type(&e);
    if (t && t->kind == TYPE_REF && read_ref_of(r, t)->kind != TYPE_SCALAR)
    {
        e = read_ref(r, read_loaded(r, e), e.at);
        t = e.t;
    }
    const TypeField *body = t ? field_of(t, 0) : NULL;
    return read_loaded(r, body ? field(r, e, body, e.at) : e);
}

static int is_of_body(const Reader *r, const Type *t) // is `.x` not of the struct itself?
{
    Scan s = r->s;
    scan_next(&s);
    return s.kind == T_NAME && !field_of(t, s.hash) && method_of(r, t, s.hash) == UINT32_MAX;
}

Expr read_member(Reader *r, Expr e)
{
    Scan *s = &r->s;
    if (e.kind == EXPR_PLACE && e.t->kind == TYPE_REF)
    {
        const GateVal *v = read_at(r, &e);
        const uint32_t sees = e.sees;
        e = read_of_parts(e.t, v, e.at);
        e.sees = sees;
    }
    const Type *whole = read_expr_type(&e);
    if (whole && whole->kind == TYPE_REF && read_ref_of(r, whole)->kind != TYPE_SCALAR)
    {
        e = read_ref(r, e, e.at);
    }
    const Type *t = read_expr_type(&e);
    const TypeField *body = t ? field_of(t, 0) : NULL;
    if (body && (s->kind == '[' || is_of_body(r, t)))
    {
        return field(r, e, body, s->at);
    }
    if (s->kind == '[')
    {
        if (e.kind == EXPR_PLACE && t->kind == TYPE_ARRAY)
        {
            return element(r, e);
        }
        read_wrong(r, s->at, "only an array or a []u8 can be indexed, not %s",
                   read_expr_says(r, &e));
    }
    const uint32_t dot = s->at;
    scan_next(s);
    const Scan name = *s;
    if (name.kind != T_NAME)
    {
        read_not_yet(r, "what is written here");
    }
    scan_next(s);
    if (t && t->kind == TYPE_ARRAY && name.len == 3 && !memcmp(name.text + name.at, "len", 3))
    {
        return expr_value(gate_number(TY_U64, t->count), dot);
    }
    const TypeField *f = t ? field_of(t, name.hash) : NULL;
    const uint32_t method = t ? method_of(r, t, name.hash) : UINT32_MAX;
    const int calls = s->kind == '(' && !s->line;
    if (method != UINT32_MAX && calls)
    {
        scan_next(s);
        return read_method(r, method, e, &name, 0);
    }
    if (method != UINT32_MAX && !f)
    {
        read_wrong(r, name.at, "'%.*s' is a method of '%s': call it, `x.%.*s(...)`", (int)name.len,
                   name.text + name.at, read_type_says(r, t), (int)name.len, name.text + name.at);
    }
    if (f && calls)
    {
        read_wrong(r, name.at, "'%.*s' is a field, not a method", (int)name.len,
                   name.text + name.at);
    }
    if (!f && t && t->kind == TYPE_STRUCT)
    {
        read_wrong(r, name.at, "'%s' has no member '%.*s'", read_type_says(r, t), (int)name.len,
                   name.text + name.at);
    }
    if (!f)
    {
        read_wrong(r, name.at, "a value of type %s has no member '%.*s'", read_expr_says(r, &e),
                   (int)name.len, name.text + name.at);
    }
    return field(r, e, f, dot);
}

// ---- whole ones ---------------------------------------------------------------------------------

Expr read_zero(Reader *r, const Type *t, uint32_t at)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values + 1);
    for (uint32_t i = 0; i < t->values; i++)
    {
        v[i] = gate_number(type_part(t, i), 0);
    }
    return read_of_parts(t, v, at);
}

Expr read_of_bytes(Reader *r, const Type *t, const uint8_t *from, uint32_t at)
{
    Expr e = read_zero(r, t, at);
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values);
    for (uint32_t i = 0; from && i < t->values; i++)
    {
        const int ty = type_part(t, i);
        int64_t n = 0;
        memcpy(&n, from + type_up(t, i), tear_bits[ty] / 8);
        v[i] = gate_number(ty, tear_fit(ty, n));
    }
    return from ? read_of_parts(t, v, at) : e;
}

int read_is_from(const Reader *r)
{
    Scan s = r->s;
    if (s.kind != '.' || r->head == r->paren + 1)
    {
        return 0;
    }
    scan_next(&s);
    return s.kind == '{' || (s.kind == T_NAME && *s.p == '{');
}

Expr read_from(Reader *r, const Expr *from)
{
    const uint32_t dot = r->s.at;
    const char *b = r->s.text;
    const int alone = scan_is_name(b[dot - 1]) || b[dot - 1] == ')' || b[dot - 1] == ']';
    if (!alone)
    {
        const char *n = r->s.p;
        const int len = (int)(strchr(n, '{') - n);
        read_wrong(r, dot,
                   "a fork starts from a name: bind the value first, `b := ...` then "
                   "`b.%.*s{ crc: crc32 }`",
                   len, n);
    }
    scan_next(&r->s);
    if (r->s.kind == '{' && r->s.at != dot + 1)
    {
        read_wrong(r, dot,
                   "a fork is written with its brace right after the dot: `bytes.{ crc: crc32 }`");
    }
    const Type *t = r->s.kind == T_NAME ? read_type(r) : r->want;
    if (!t || t->kind != TYPE_STRUCT)
    {
        read_not_yet(r, "a struct made from a value");
    }
    return read_struct(r, t, from);
}

// The field f of `v.t{ f, f: g, f: x + 1 }`, after its `:`.
static Expr from_value(Reader *r, const Expr *from, const TypeField *f)
{
    Scan after = r->s;
    scan_next(&after);
    if (r->s.kind == T_NAME && (after.kind == ',' || after.kind == '}' || after.line))
    {
        const Type *t = read_expr_type(from);
        if (t && t->kind == TYPE_REF)
        {
            t = read_ref_of(r, t);
        }
        const uint32_t method = t ? method_of(r, t, r->s.hash) : UINT32_MAX;
        if (method != UINT32_MAX)
        {
            const Scan name = r->s;
            scan_next(&r->s);
            return read_method(r, method, *from, &name, 1);
        }
        if (read_is_called(r, r->s.hash))
        {
            return read_stage_call(r, *from, 1);
        }
    }
    return read_expr_for(r, 0, f->t);
}

// The values of an array that goes into a struct.
static const GateVal *elements(Reader *r, const Expr *e, uint32_t n)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, n);
    const GateArray a = gate_kept(r->g, e->a);
    for (uint32_t i = 0; i < n; i++)
    {
        v[i] = r->g->dead ? gate_number(a.ty, 0)
                          : gate_load_at(r->g, a.ty, a.place, gate_number(TY_U64, i));
    }
    return v;
}

Expr read_struct(Reader *r, const Type *t, const Expr *from)
{
    Scan *s = &r->s;
    const uint32_t at = s->at, head = r->head;
    Expr e = read_zero(r, t, at);
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values);
    uint8_t *given = memset(TEAR_TEMP(r->at, uint8_t, t->nfield + 1), 0, t->nfield + 1);
    uint32_t n = 0, sees = 0;
    scan_next(s);
    if (read_accept(r, '}'))
    {
        return e;
    }
    r->paren++;
    r->head = 0;
    while (s->kind != '}')
    {
        const Scan name = *s;
        const TypeField *f = name.kind == T_NAME ? field_of(t, name.hash) : NULL;
        const TypeField *body = field_of(t, 0);
        scan_next(s);
        const int alone = s->kind == ',' || s->kind == '}' || s->line;
        const int of_body = body && (name.kind != T_NAME || (s->kind != ':' && !f));
        if (of_body)
        {
            f = body;
            *s = name;
        }
        else if (name.kind != T_NAME || (s->kind != ':' && !alone))
        {
            read_wrong(
                r, name.at,
                "a value without a name is a struct's nameless field, and '%s' has none: give "
                "the field's name, `name: value`",
                read_type_says(r, t));
        }
        if (!f)
        {
            read_wrong(r, name.at, "'%s' has no field '%.*s'", read_type_says(r, t), (int)name.len,
                       name.text + name.at);
        }
        if (given[f - t->field]++)
        {
            read_wrong(r, name.at, "'%.*s' is given twice", (int)name.len, name.text + name.at);
        }
        if (alone)
        {
            *s = name;
        }
        else if (!of_body)
        {
            scan_next(s);
        }
        const uint32_t many = f->t->kind == TYPE_ARRAY ? f->t->count * f->t->of->values : 0;
        if (many && s->kind == '{' && *s->p == '}')
        {
            scan_next(s);
            scan_next(s);
            memcpy(v + f->part, e.part + f->part, many * sizeof *v);
            n++;
            read_accept(r, ',');
            continue;
        }
        Expr x = from ? from_value(r, from, f) : read_expr_for(r, 0, f->t);
        read_made(r, &x);
        if (many && x.kind == EXPR_ARRAY && x.a.count == f->t->count && x.a.ty == f->t->of->ty)
        {
            memcpy(v + f->part, elements(r, &x, many), many * sizeof *v);
            n++;
            read_accept(r, ',');
            continue;
        }
        if (x.kind != EXPR_NUMBER && !read_goes(&x, f->t))
        {
            read_wrong(r, name.at, "'%.*s' is %s, but this value is %s", (int)name.len,
                       name.text + name.at, read_type_says(r, f->t), read_expr_says(r, &x));
        }
        if (x.kind == EXPR_NUMBER && f->t->kind != TYPE_UNION &&
            (f->t->kind != TYPE_SCALAR || f->t->ty == TY_BOOL))
        {
            read_wrong(r, name.at, "'%.*s' is %s, but this value is int", (int)name.len,
                       name.text + name.at, read_type_says(r, f->t));
        }
        read_kept(r, &x, UINT32_MAX);
        sees = x.sees > sees ? x.sees : sees;
        const GateVal *part = read_fixed(r, f->t, read_parts_as(r, x, f->t, GOES_FIRST, x.at));
        memcpy(v + f->part, part, f->t->values * sizeof *v);
        n++;
        if (s->kind != '}' && !read_accept(r, ',') && !s->line)
        {
            read_not_yet(r, "what is written here");
        }
    }
    r->paren--;
    r->head = head;
    for (uint32_t i = 0; n < t->nfield && i < t->nfield; i++)
    {
        if (!given[i])
        {
            const char *x = s->text + t->field[i].at;
            const int len = (int)t->field[i].len;
            read_wrong(r, at,
                       "'%.*s' is not given: a literal gives every field (`%s{ ..., %.*s: 0 }`)",
                       len, x, read_type_says(r, t), len, x);
        }
    }
    scan_next(s);
    e = read_of_parts(t, v, at);
    e.sees = sees;
    return e;
}

Expr read_struct_name(Reader *r, uint32_t item, uint32_t at)
{
    Scan *s = &r->s;
    if (s->kind == '{' && r->head != r->paren + 1)
    {
        return read_struct(r, read_face(r, item)->gives, NULL);
    }
    if (s->kind == '.' && s->p[0] != '(')
    {
        const Type *t = read_face(r, item)->gives;
        scan_next(s);
        const Scan name = *s;
        const uint32_t method = method_of(r, t, name.hash);
        scan_next(s);
        if (method != UINT32_MAX && s->kind == '(')
        {
            scan_next(s);
            return read_method(r, method, read_zero(r, t, at), &name, 0);
        }
        if (method == UINT32_MAX && !field_of(t, name.hash))
        {
            read_wrong(r, name.at, "'%s' has no member '%.*s'", read_type_says(r, t), (int)name.len,
                       name.text + name.at);
        }
        r->s.at = name.at;
    }
    read_not_yet(r, "a type as a value");
}

// ---- equality -----------------------------------------------------------------------------------

static void comparable(Reader *r, const Type *whole, const Type *t, uint32_t at)
{
    for (uint32_t i = 0; i < t->nfield; i++)
    {
        const TypeField *f = &t->field[i];
        if (f->t->kind == TYPE_STRUCT)
        {
            comparable(r, whole, f->t, at);
        }
        else if (f->t->kind != TYPE_SCALAR && f->t->kind != TYPE_ARRAY)
        {
            read_wrong(r, at,
                       "'==' compares two %s field by field: numbers, bools, structs and arrays of "
                       "those. Its field '%.*s' is %s: compare the fields one by one",
                       read_type_says(r, whole), (int)f->len, r->s.text + f->at,
                       read_type_says(r, f->t));
        }
    }
}

GateVal read_same(Reader *r, const Expr *a, const Expr *b, uint32_t at)
{
    Gate *g = r->g;
    const Type *t = a->t;
    comparable(r, t, t, at);
    const GateVal *x = read_parts(r, a), *y = read_parts(r, b);
    if (t->values == 1)
    {
        return gate_op(g, OP_EQ, t->part[0].ty, x[0], y[0]);
    }
    r->ways = 1;
    gate_keep_all(g);
    uint32_t is = gate_var(g, TY_BOOL, gate_number(TY_BOOL, 0)), end = gate_label(g);
    for (uint32_t i = 0; i < t->values; i++)
    {
        gate_jump_false(g, gate_op(g, OP_EQ, t->part[i].ty, x[i], y[i]), end);
    }
    gate_set(g, is, gate_number(TY_BOOL, 1));
    gate_place(g, end);
    return g->dead ? gate_number(TY_BOOL, 0) : gate_get(g, is);
}
