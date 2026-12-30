// expr.c: expressions, by how tightly each sign binds. What each part gives goes through the gate
// as soon as it is read, in the order of the text, and that is the order it happens in.
#include "v4/body/number.h"

#include <string.h>

enum
{
    BINDS_OR = 1,
    BINDS_AND,
    BINDS_COMPARE,
    BINDS_TERM,
    BINDS_FACTOR,
};

static const struct
{
    uint8_t op, binds;
} signs[256] = {
    ['+'] = {OP_ADD, BINDS_TERM},    ['-'] = {OP_SUB, BINDS_TERM},
    ['*'] = {OP_MUL, BINDS_FACTOR},  ['/'] = {OP_DIV, BINDS_FACTOR},
    ['<'] = {OP_LT, BINDS_COMPARE},  ['>'] = {OP_GT, BINDS_COMPARE},
    [T_EQ] = {OP_EQ, BINDS_COMPARE}, [T_NE] = {OP_NE, BINDS_COMPARE},
    [T_LE] = {OP_LE, BINDS_COMPARE}, [T_GE] = {OP_GE, BINDS_COMPARE},
};

static int type_of(const Expr *e) // NIL: it is not a value of a type
{
    return e->kind != EXPR_VALUE ? TY_NIL : e->v.kind == GATE_COMPARE ? TY_BOOL : e->v.ty;
}

// ---- elements -----------------------------------------------------------------------------------

// The index of a[...], from its `[` to after its `]`: a number that is inside, or that was looked
// at. `a[lo..hi]` is a part of it, and no index is given.
static GateVal index_of(Reader *r, const GateArray *a, Expr *part)
{
    uint32_t at = r->s.at;
    read_expect(r, '[');
    r->paren++;
    Expr e = {0};
    const int from = r->s.kind != T_RANGE;
    if (from)
    {
        e = read_made_expr(r, 0);
    }
    r->paren--;
    if (r->s.kind == T_RANGE)
    {
        *part = read_array_slice(r, a, from ? &e : NULL, at);
        return (GateVal){0};
    }
    read_expect(r, ']');
    if (e.kind == EXPR_NUMBER)
    {
        if (e.n < 0 || e.n >= a->count)
        {
            read_wrong(r, e.at, "index %lld is out of range for [%u]%s (0 to %u)", (long long)e.n,
                       a->count, read_type_says(r, type_plain(a->ty)), a->count - 1);
        }
        return gate_number(TY_U64, (int64_t)e.n);
    }
    if (e.kind != EXPR_VALUE || e.v.ty == TY_BOOL)
    {
        read_wrong(r, e.at, "an index is an integer, not %s", read_expr_says(r, &e));
    }
    if (r->g->dead || e.v.kind != GATE_NUMBER || (uint64_t)e.v.n >= a->count)
    {
        r->acts = 1; // (where nobody comes, a value is not known)
    }
    gate_bound(r->g, e.v, a->count, (GateSite){STOP_INDEX, at, (int32_t)a->count});
    return e.v;
}

Expr read_index(Reader *r, const Expr *e)
{
    const GateArray *a = &e->a;
    uint32_t at = r->s.at;
    Expr part;
    GateVal i = index_of(r, a, &part);
    part.sees = e->sees;
    part.fixed = e->fixed;
    return i.kind == GATE_NOTHING ? part : expr_value(gate_element(r->g, a, i), at);
}

void read_store(Reader *r, const GateArray *a)
{
    Expr part;
    GateVal i = index_of(r, a, &part);
    uint32_t at = r->s.at;
    if (r->s.line || r->s.kind == ';' || r->s.kind == '}')
    {
        return;
    }
    read_expect(r, '=');
    if (i.kind == GATE_NOTHING)
    {
        read_wrong(r, at,
                   "a slice ([..]T) is read only: `&x[1..]` makes one that writes x (a *[..]T)");
    }
    r->acts = 1;
    GateVal v = read_as(r, read_expr(r, 0), type_plain(a->ty), GOES_ASSIGN, at);
    gate_keep_all(r->g);
    gate_store_at(r->g, a->ty, a->place, i, v);
}

static Expr array(Reader *r, Expr e, uint32_t at, uint32_t len) // its name was read
{
    GateArray a = e.a;
    if (r->literal && !(a.place & REF_DATA))
    {
        read_not_yet(r, "an array of the function around this one");
    }
    if (r->s.kind == '[' && !r->s.line)
    {
        if (a.promise)
        {
            r->acts = 1;
            a = gate_kept(r->g, a);
            if (a.promise) // (nobody comes here)
            {
                a = (GateArray){REF_FRAME, 0, a.count, a.ty};
            }
        }
        e.a = a;
        return read_index(r, &e);
    }
    if (r->s.kind == '.' && r->s.p[0] != '(' && !read_is_from(r))
    {
        at = r->s.at;
        scan_next(&r->s);
        if (r->s.len == 3 && !memcmp(r->s.text + r->s.at, "len", 3))
        {
            scan_next(&r->s);
            return expr_value(gate_number(TY_U64, a.count), at);
        }
        read_wrong(r, r->s.at, "a value of type [%u]%s has no member '%.*s'", a.count,
                   read_type_says(r, type_plain(a.ty)), (int)r->s.len, r->s.text + r->s.at);
    }
    e.at = at;
    e.len = len;
    return e;
}

// ---- names --------------------------------------------------------------------------------------

static Expr converted(Reader *r, int to) // u64(x): the same number, cut when it does not fit
{
    uint32_t at = r->s.at;
    scan_next(&r->s);
    r->paren++;
    Expr e = read_made_expr(r, 0);
    r->paren--;
    read_expect(r, ')');
    if (e.kind == EXPR_NUMBER)
    {
        return expr_value(gate_number(to, tear_fit(to, (int64_t)e.n)), at);
    }
    if (e.kind != EXPR_VALUE)
    {
        read_wrong(r, e.at, "%s(x) converts an integer, but this is %s",
                   read_type_says(r, type_plain(to)), read_expr_says(r, &e));
    }
    return expr_value(gate_to(r->g, to, e.v), at);
}

static Expr of_item(Reader *r, uint32_t item, uint32_t at, uint32_t len)
{
    const Item *it = &r->p->item[item];
    if (it->kind == ITEM_FUNCTION)
    {
        Expr e = {.kind = EXPR_FUNCTION, .at = at, .len = len};
        Type is = {.kind = TYPE_FUNCTION, .item = item};
        uint32_t open = r->s.at;
        if (r->s.kind == '(' && !r->s.line)
        {
            scan_next(&r->s);
            e.t = &is;
            return read_call(r, &e, open);
        }
        e.t = type_function(r->at, item, 0, NULL, 0, NULL, 0);
        return e;
    }
    if (it->kind == ITEM_STD)
    {
        uint32_t open = r->s.at;
        if (r->s.kind != '(')
        {
            read_not_yet(r, "a name of std that is not called");
        }
        scan_next(&r->s);
        if (it->which == STD_FOLD)
        {
            return read_fold(r, open);
        }
        if (it->which == STD_MAP)
        {
            return read_map(r, open);
        }
        if (it->which != STD_PRINT)
        {
            read_not_yet(r, "a type as a value");
        }
        if (r->how == READ_SHORT || r->how == READ_VALUE)
        {
            read_leave(r);
        }
        r->acts = 1;
        read_print(r, NULL);
        return (Expr){.kind = EXPR_NOTHING, .at = open};
    }
    if (it->kind == ITEM_ERROR)
    {
        return read_error(r, ERROR_OF(item), at);
    }
    if (it->kind == ITEM_STRUCT)
    {
        return read_struct_name(r, item, at);
    }
    const Face *f = read_face(r, item);
    const Expr there = {.kind = EXPR_PLACE,
                        .at = at,
                        .len = len,
                        .t = f->gives,
                        .place = {.at = gate_ref(TY_U64, REF_DATA | item),
                                  .fixed = it->kind == ITEM_CONSTANT ? at : 0}};
    const int whole = f->gives->kind == TYPE_STRUCT || f->gives->kind == TYPE_UNION;
    if (it->kind == ITEM_CONSTANT && whole && r->how == READ_VALUE)
    {
        return read_of_bytes(r, f->gives, f->first, at);
    }
    if (it->kind == ITEM_CONSTANT && !whole)
    {
        Expr e = {.kind = EXPR_NUMBER, .at = at, .len = len, .n = f->value};
        if (f->gives == &type_text)
        {
            e.kind = EXPR_TEXT;
        }
        else if (!f->literal)
        {
            e.kind = EXPR_VALUE;
            e.v = gate_number(f->gives->ty, (int64_t)f->value);
        }
        return e;
    }
    if (r->how == READ_VALUE)
    {
        r->reads = 1; // (read_module_value says it)
        return expr_value(gate_number(f->gives->ty ? f->gives->ty : TY_U64, 0), at);
    }
    if (f->gives->kind == TYPE_ARRAY && f->gives->of->kind == TYPE_SCALAR)
    {
        const GateArray a = {REF_DATA | item, 0, f->gives->count, f->gives->of->ty};
        Expr e = {.kind = EXPR_ARRAY, .a = a, .fixed = it->kind == ITEM_CONSTANT ? at : 0};
        e = array(r, e, at, len);
        e.element = e.kind == EXPR_VALUE;
        return e;
    }
    return there;
}

// `u64(x)`, `T.size`: after the name of the type t
static Expr of_type(Reader *r, const Type *t, uint32_t at, uint32_t len)
{
    Scan *s = &r->s;
    int ty = t->kind == TYPE_SCALAR && t->ty != TY_BOOL ? t->ty : 0;
    if (ty && s->kind == '(')
    {
        return converted(r, ty);
    }
    if (ty && s->kind == '.' && !strncmp(s->p, "size", 4) && !scan_is_name(s->p[4]))
    {
        scan_next(s);
        scan_next(s);
        return expr_value(gate_number(TY_U64, tear_bits[ty] / 8), at);
    }
    (void)len;
    read_not_yet(r, "a type as a value");
}

static int built_in(uint64_t hash) // a name of the language that is not read yet
{
    static const char *const names[] = {
        "nil",       "self",     "error",   "out",   "any",      "type",   "f32",
        "f64",       "sizeof",   "alignof", "load",  "offsetof", "typeof", "trap",
        "undefined", "function", "assert",  "panic", "sys",      "std",    "uint",
        "usize",     "isize",    "byte",    "char",  "_",        "void",   "never",
        "len",       "min",      "max",     "float", "string"};
    for (uint32_t i = 0; i < sizeof names / sizeof *names; i++)
    {
        if (scan_hash(names[i]) == hash)
        {
            return 1;
        }
    }
    return 0;
}

Expr read_loaded(Reader *r, Expr e)
{
    if (e.kind == EXPR_PLACE && e.t->kind == TYPE_ARRAY && e.t->of->kind == TYPE_SCALAR)
    {
        const GateVal at = read_address(r, &e);
        const GateArray a = {at.kind == GATE_REF ? at.a : REF_FRAME, 0, e.t->count, e.t->of->ty};
        return (Expr){.kind = EXPR_ARRAY, .at = e.at, .len = e.len, .sees = e.place.block, .a = a};
    }
    if (e.kind != EXPR_PLACE || e.t->kind == TYPE_ARRAY) // (a `for` may want that one)
    {
        return e;
    }
    Expr v = read_of_parts(e.t, read_at(r, &e), e.at);
    v.len = e.len;
    v.sees = e.sees;
    return v;
}

Expr read_name_value(Reader *r, const Name *n, uint32_t at, uint32_t len)
{
    Expr e;
    if (n->held)
    {
        return read_held(r, n, at, len);
    }
    switch (n->kind)
    {
    case IS_FUNCTION:
        e = n->f;
        e.t = e.l && e.l->t ? e.l->t : e.t;
        break;
    case IS_FAR:
        read_wrong(r, at,
                   "a literal reads '%.*s' of the function around it, a %s: a number, a bool, a "
                   "[]u8, an error, a reference or a struct can be read so, an array not yet (pass "
                   "it as a parameter)",
                   (int)len, r->s.text + at, read_type_says(r, n->t));
    case IS_TYPE:
        read_not_yet(r, "a type as a value");
    case IS_ARRAY:
    case IS_FIXED:
        e = (Expr){.kind = EXPR_ARRAY, .a = n->a, .sees = n->far ? 0 : n->block};
        e.fixed = n->kind == IS_FIXED ? n->at : 0;
        break;
    case IS_VARIABLE:
        e = n->t ? read_of_parts(n->t, read_get_vars(r, n->var, n->t), at)
                 : expr_value(gate_get(r->g, n->var), at);
        break;
    default:
        e = n->t ? read_of_parts(n->t, n->part, at) : expr_value(n->v, at);
    }
    e.at = at;
    e.len = len;
    e.sees = e.sees ? e.sees : n->sees;
    return e;
}

static Expr of_name(Reader *r, const Name *n, uint32_t at, uint32_t len) // it was read
{
    Scan *s = &r->s;
    if (n->kind == IS_TYPE)
    {
        return of_type(r, n->t, at, len);
    }
    Expr e = read_name_value(r, n, at, len);
    if (e.kind == EXPR_ARRAY)
    {
        return array(r, e, at, len);
    }
    if (s->kind == '(' && !s->line)
    {
        if (e.kind == EXPR_FUNCTION)
        {
            uint32_t open = s->at;
            scan_next(s);
            return read_call(r, &e, open);
        }
        if (n->kind == IS_VALUE)
        {
            read_not_yet(r, "a name that is called");
        }
        read_wrong(r, at, "'%.*s' is not a function", (int)len, s->text + at);
    }
    if (e.kind == EXPR_FUNCTION && e.t)
    {
        read_function_parts(r, &e);
    }
    return e;
}

static Expr size_of(Reader *r, uint32_t at) // `sizeof(T)`, `sizeof(x)`: at the `(`
{
    scan_next(&r->s);
    const Name *n = r->s.kind == T_NAME ? read_name(r, r->s.hash) : NULL;
    const Type *t = NULL;
    if (n && n->kind != IS_TYPE)
    {
        Expr e = read_name_value(r, n, at, 0);
        t = e.kind == EXPR_ARRAY ? type_array(r->at, type_plain(e.a.ty), e.a.count)
                                 : read_expr_type(&e);
        scan_next(&r->s);
    }
    else
    {
        t = read_type(r);
    }
    if (!t || r->s.kind != ')' || t->kind == TYPE_FUNCTION)
    {
        read_not_yet(r, "the size of this");
    }
    scan_next(&r->s);
    return expr_value(gate_number(TY_U64, type_size(t)), at);
}

static void is_member(Reader *r, uint64_t hash, uint32_t at, uint32_t len) // (to say so)
{
    for (uint32_t i = 0; r->p->methods && i < r->p->nitem; i++)
    {
        const Item *it = &r->p->item[i];
        if (it->of && it->len == len && !memcmp(r->s.text + it->name, r->s.text + at, len))
        {
            const Item *of = &r->p->item[program_find(r->p, it->of)];
            const char *x = r->s.text + at;
            read_wrong(r, at,
                       "'%.*s' is a member of '%.*s', not a free name: reach it through a value, "
                       "`value.%.*s`",
                       (int)len, x, (int)of->len, r->s.text + of->name, (int)len, x);
        }
    }
    (void)hash;
}

static Expr name(Reader *r)
{
    Scan *s = &r->s;
    uint32_t at = s->at, len = s->len;
    uint64_t hash = s->hash;
    const Name *n = read_name(r, hash);
    if (n)
    {
        scan_next(s);
        return of_name(r, n, at, len);
    }
    uint32_t item = program_find(r->p, hash);
    if (item != UINT32_MAX)
    {
        scan_next(s);
        return of_item(r, item, at, len);
    }
    int to = s->type;
    int is = len == 4 && !memcmp(s->text + at, "true", 4)    ? 1
             : len == 5 && !memcmp(s->text + at, "false", 5) ? 0
                                                             : -1;
    scan_next(s);
    if (is >= 0)
    {
        Expr e = expr_value(gate_number(TY_BOOL, is), at);
        e.len = len;
        return e;
    }
    if (to)
    {
        return of_type(r, type_plain(to), at, len);
    }
    if (len == 6 && s->kind == '(' && !memcmp(s->text + at, "sizeof", 6))
    {
        return size_of(r, at);
    }
    if (len == 3 && !memcmp(s->text + at, "nil", 3))
    {
        return (Expr){.kind = EXPR_PARTS, .at = at, .len = len, .t = &type_nothing};
    }
    if (built_in(hash) || s->kind == ':' || s->kind == '{' ||
        (!s->line && (s->kind == T_DEFINE || s->kind == T_NAME)))
    {
        read_not_yet(r, "this name");
    }
    is_member(r, hash, at, len);
    if (s->kind == '(' && at > 1 && !memcmp(s->text + at - 2, ".(", 2))
    {
        read_not_yet(r, "a stage of std");
    }
    if (s->kind == '(')
    {
        read_wrong(r, at, "call to undeclared function '%.*s'", (int)len, s->text + at);
    }
    read_wrong(r, at, "'%.*s' is not declared", (int)len, s->text + at);
}

static Expr primary(Reader *r);

static Expr one(Reader *r, int last)
{
    Scan *s = &r->s;
    uint32_t at = s->at;
    Expr e = {.at = at, .len = s->len};
    switch (s->kind)
    {
    case T_NUMBER:
        e.kind = EXPR_NUMBER;
        e.n = s->number;
        scan_next(s);
        return e;
    case T_TEXT:
        e.kind = EXPR_TEXT;
        e.n = at;
        scan_next(s);
        return e;
    case T_NAME:
        return name(r);
    case '(':
        if (read_is_literal(r))
        {
            return read_literal(r);
        }
        scan_next(s);
        r->paren++;
        e = read_expr_for(r, 0, r->want);
        r->paren--;
        read_expect(r, ')');
        e.at = at;
        e.len = 0;
        return e;
    case T_IF:
        scan_next(s);
        if (!read_if_is_match(r))
        {
            read_wrong(r, at, "an 'if' used as a value takes arms: `if c { 0: ...,  _: ... }`");
        }
        return read_match(r, r->want, 0, last, &r->ends);
    case '{':
        if (r->s.p[0] != '}' || !r->want || r->want->kind == TYPE_ARRAY)
        {
            read_not_yet(r, "what is written here");
        }
        scan_next(s);
        scan_next(s);
        return read_zero(r, r->want, at);
    case '&':
        scan_next(s);
        r->target = 2;
        return read_refer(r, primary(r), at);
    case '*':
        scan_next(s);
        return read_ref(r, primary(r), at);
    case '-':
        scan_next(s);
        e = primary(r);
        read_made(r, &e);
        if (e.kind == EXPR_NUMBER)
        {
            e.n = -e.n;
        }
        else if (e.kind == EXPR_VALUE && e.v.ty != TY_BOOL)
        {
            e.v = gate_op(r->g, OP_SUB, e.v.ty, gate_number(e.v.ty, 0), e.v);
        }
        else
        {
            read_wrong(r, at, "'-' cannot be applied to %s", read_expr_says(r, &e));
        }
        e.at = at;
        e.len = 0;
        return e;
    case '!':
        scan_next(s);
        e = primary(r);
        if (type_of(&e) != TY_BOOL)
        {
            read_wrong(r, at, "'!' cannot be applied to %s", read_expr_says(r, &e));
        }
        e.v = gate_not(r->g, e.v);
        e.at = at;
        e.len = 0;
        return e;
    default:
        read_not_yet(r, "what is written here");
    }
}

static Expr primary(Reader *r) // one, and what is after it: `.a`, `[i]`, `.(f)`
{
    read_deeper(r);
    const Type *want = r->want;
    const int statement = want == &type_nothing;
    const int last = r->last, target = r->target;
    r->last = r->target = 0;
    r->want = statement ? NULL : want;
    Expr e = one(r, last && r->s.kind == T_IF && read_is_last(r));
    if (r->s.kind == '.' && e.kind != EXPR_NUMBER && read_is_from(r))
    {
        const Expr from = read_loaded(r, e);
        r->want = statement ? NULL : want;
        e = read_from(r, &from);
    }
    while (e.kind != EXPR_NUMBER && e.kind != EXPR_NOTHING &&
           ((r->s.kind == '[' && !r->s.line) || (r->s.kind == '.' && r->s.p[0] != '(')))
    {
        read_made(r, &e);
        e = read_is_slice(&e) ? read_of_slice(r, e) : read_member(r, e);
    }
    if (e.kind == EXPR_PLACE && !(target == 2 || (target == 1 && r->s.kind == '=' && !r->s.line)))
    {
        e = read_loaded(r, e);
    }
    if (r->s.kind == '.' && r->s.p[0] == '(')
    {
        uint64_t name = 0;
        if (e.len)
        {
            scan_name(r->s.text + e.at, &name);
        }
        e = read_stages(r, e, name, statement ? NULL : want, statement, last && read_is_last(r),
                        &r->ends);
    }
    r->want = want;
    r->deep--;
    return e;
}

// ---- operations ---------------------------------------------------------------------------------

static _Noreturn void do_not_go(Reader *r, uint32_t at, uint32_t len, const Expr *a, const Expr *b)
{
    if (a->kind == EXPR_ARRAY || b->kind == EXPR_ARRAY)
    {
        read_not_yet(r, "an operation of arrays");
    }
    read_wrong(r, at, "'%.*s' cannot be applied to %s and %s", (int)len, r->s.text + at,
               read_expr_says(r, a), read_expr_says(r, b));
}

// Integers of two types are compared by what they are, and not by their bits.
static Expr compared(Reader *r, int op, GateVal a, GateVal b, uint32_t at)
{
    Gate *g = r->g;
    if (a.ty != TY_U64 && b.ty != TY_U64)
    {
        a = gate_to(g, TY_I64, a);
        b = gate_to(g, TY_I64, b);
        return expr_value(gate_op(g, op, TY_I64, a, b), at);
    }
    if (a.ty == TY_U64)
    {
        GateVal t = a;
        a = b;
        b = t;
        op = tear_flip(op);
    }
    if (!tear_signed[a.ty])
    {
        return expr_value(gate_op(g, op, TY_U64, gate_to(g, TY_U64, a), b), at);
    }
    // a may be under zero, and b is not
    r->ways = 1;
    gate_keep_all(g);
    int less = op == OP_LT || op == OP_LE || op == OP_NE;
    uint32_t v = gate_var(g, TY_BOOL, gate_number(TY_BOOL, less)), done = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_GE, a.ty, a, gate_number(a.ty, 0)), done);
    gate_set(g, v, gate_op(g, op, TY_U64, gate_to(g, TY_U64, a), b));
    gate_place(g, done);
    return expr_value(gate_get(g, v), at);
}

static Expr operation(Reader *r, Expr a, int op, uint32_t at, uint32_t len, const Expr *right)
{
    Expr b = *right;
    int ta = type_of(&a), tb = type_of(&b);
    if (a.kind == EXPR_NUMBER && b.kind == EXPR_NUMBER)
    {
        if (op == OP_DIV && !b.n)
        {
            read_wrong(r, b.at, "division by zero");
        }
        return number_op(r, op, &a, &b, at);
    }
    if ((op == OP_EQ || op == OP_NE) && read_goes(&a, &type_text) && read_goes(&b, &type_text) &&
        a.kind != EXPR_ARRAY && b.kind != EXPR_ARRAY)
    {
        GateVal same = read_same_text(r, read_parts(r, &a), read_parts(r, &b));
        return expr_value(op == OP_EQ ? same : gate_not(r->g, same), at);
    }
    if ((op == OP_EQ || op == OP_NE) && a.kind == EXPR_PARTS && b.kind == EXPR_PARTS &&
        a.t->kind == TYPE_STRUCT && type_same(a.t, b.t))
    {
        GateVal same = read_same(r, &a, &b, at);
        return expr_value(op == OP_EQ ? same : gate_not(r->g, same), at);
    }
    if (a.kind == EXPR_NUMBER && tb && tb != TY_BOOL)
    {
        a = expr_value(number_as(r, a.n, tb, a.at), a.at);
        ta = tb;
    }
    else if (b.kind == EXPR_NUMBER && ta && ta != TY_BOOL)
    {
        b = expr_value(number_as(r, b.n, ta, b.at), b.at);
        tb = ta;
    }
    if (ta != tb && ta > TY_BOOL && tb > TY_BOOL && op >= OP_EQ)
    {
        return compared(r, op, a.v, b.v, at);
    }
    if (ta != tb || !ta || (ta == TY_BOOL && op != OP_EQ && op != OP_NE))
    {
        do_not_go(r, at, len, &a, &b);
    }
    if (op != OP_DIV)
    {
        return expr_value(gate_op(r->g, op, ta, a.v, b.v), at);
    }
    if (b.v.kind == GATE_NUMBER && !b.v.n && right->kind == EXPR_NUMBER)
    {
        read_wrong(r, b.at, "division by zero");
    }
    if (b.v.kind != GATE_NUMBER || !b.v.n)
    {
        r->acts = 1;
    }
    return expr_value(gate_div(r->g, ta, a.v, b.v, (GateSite){STOP_DIVISION, at, 0}), at);
}

void read_operation(Reader *r, Expr *a, int op, uint32_t at, uint32_t len, const Expr *b)
{
    if (a->kind == EXPR_VALUE && b->kind == EXPR_VALUE && a->v.ty == b->v.ty &&
        a->v.ty != TY_BOOL && op != OP_DIV)
    {
        const GateVal v = gate_op(r->g, op, a->v.ty, a->v, b->v);
        *a = expr_value(v, at);
        return;
    }
    *a = operation(r, *a, op, at, len, b);
}

// a and b, a or b: a jump, and a variable that has the answer.
static Expr both(Reader *r, Expr a, int is_and, uint32_t at)
{
    Gate *g = r->g;
    int binds = is_and ? BINDS_AND : BINDS_OR;
    if (type_of(&a) != TY_BOOL)
    {
        Expr b = read_expr(r, binds);
        do_not_go(r, at, is_and ? 3 : 2, &a, &b);
    }
    read_made(r, &a);
    if (a.v.kind == GATE_NUMBER && a.v.n == is_and && !g->dead)
    {
        Expr b = read_made_expr(r, binds);
        if (type_of(&b) != TY_BOOL)
        {
            do_not_go(r, at, is_and ? 3 : 2, &a, &b);
        }
        b.at = at;
        b.len = 0;
        return b;
    }
    r->ways = 1;
    gate_keep_all(g);
    uint32_t v = gate_var(g, TY_BOOL, a.v), done = gate_label(g);
    GateVal c = a.v.kind == GATE_NUMBER ? a.v : gate_get(g, v);
    gate_jump_false(g, is_and ? c : gate_not(g, c), done);
    Expr b = read_expr(r, binds);
    if (type_of(&b) != TY_BOOL)
    {
        do_not_go(r, at, is_and ? 3 : 2, &a, &b);
    }
    gate_set(g, v, b.v);
    gate_place(g, done);
    return expr_value(gate_get(g, v), at);
}

static int goes_on(const Reader *r) // the word in hand is still of this expression
{
    return !r->s.line || r->paren;
}

int read_is_operator(uint32_t kind)
{
    return signs[kind].binds || kind == T_AND || kind == T_OR;
}

// Most of what is written is the name of one value, with nothing after it. It is made where it
// goes: to copy what was just written, field by field, makes the processor wait.
static int plain(Reader *r, Expr *to)
{
    Scan *s = &r->s;
    const Name *n = s->kind == T_NAME ? read_name(r, s->hash) : NULL;
    const char next = *s->p;
    if (!n || n->held || n->t || n->kind > IS_VARIABLE ||
        (next != ' ' && next != ')' && next != '\n'))
    {
        return 0;
    }
    const Scan name = *s;
    scan_next(s);
    if (s->kind == '.' || s->kind == '(' || s->kind == '[')
    {
        *s = name;
        return 0;
    }
    *to = (Expr){.kind = EXPR_VALUE, .at = name.at, .len = name.len, .sees = n->sees};
    to->v = n->kind == IS_VARIABLE ? gate_get(r->g, n->var) : n->v;
    r->last = r->target = 0;
    return 1;
}

static void expr_to(Reader *r, int above, const Type *want, Expr *to)
{
    const Type *was = r->want;
    r->want = want;
    if (!plain(r, to))
    {
        *to = primary(r);
    }
    read_operators(r, to, above);
    r->want = was;
}

Expr read_expr_for(Reader *r, int above, const Type *want)
{
    Expr e;
    expr_to(r, above, want, &e);
    return e;
}

Expr read_expr(Reader *r, int above)
{
    return read_expr_for(r, above, NULL);
}

void read_operators(Reader *r, Expr *a, int above)
{
    Scan *s = &r->s;
    const Type *want = r->want;
    while (goes_on(r))
    {
        uint32_t at = s->at, len = s->len;
        if ((s->kind == T_AND && above < BINDS_AND) || (s->kind == T_OR && above < BINDS_OR))
        {
            int is_and = s->kind == T_AND;
            scan_next(s);
            *a = both(r, *a, is_and, at);
            continue;
        }
        int op = signs[s->kind].op, binds = signs[s->kind].binds;
        if (binds <= above)
        {
            break;
        }
        scan_next(s);
        read_made(r, a);
        Expr b;
        expr_to(r, binds, a->kind == EXPR_VALUE && op < OP_EQ ? read_expr_type(a) : want, &b);
        read_made(r, &b);
        read_operation(r, a, op, at, len, &b);
    }
}

// ---- conditions ---------------------------------------------------------------------------------

// A condition jumps: no value is made.
static uint32_t condition(Reader *r)
{
    Gate *g = r->g;
    uint32_t yes = 0, no = gate_label(g), at = 0, len = 0;
    int has_or = 0;
    const Expr before = expr_value(gate_number(TY_BOOL, 0), 0);
    for (;;)
    {
        Expr c = read_expr(r, BINDS_AND);
        int kind = goes_on(r) ? (int)r->s.kind : 0, more = kind == T_AND || kind == T_OR;
        if (type_of(&c) != TY_BOOL)
        {
            if (len)
            {
                do_not_go(r, at, len, &before, &c);
            }
            if (more)
            {
                at = r->s.at;
                len = r->s.len;
                scan_next(&r->s);
                Expr b = read_expr(r, kind == T_AND ? BINDS_AND : BINDS_OR);
                do_not_go(r, at, len, &c, &b);
            }
            read_wrong(r, c.at, "an if's condition is a bool, not %s", read_expr_says(r, &c));
        }
        if (!more)
        {
            gate_jump_false(g, c.v, no);
            if (has_or)
            {
                gate_place(g, yes);
            }
            return no;
        }
        at = r->s.at;
        len = r->s.len;
        scan_next(&r->s);
        if (kind == T_AND)
        {
            gate_jump_false(g, c.v, no);
            continue;
        }
        if (!has_or)
        {
            yes = gate_label(g);
            has_or = 1;
        }
        gate_jump_false(g, gate_not(g, c.v), yes);
        gate_place(g, no);
        no = gate_label(g);
    }
}

uint32_t read_condition(Reader *r)
{
    const uint32_t head = r->head;
    r->head = r->paren + 1;
    const uint32_t no = condition(r);
    r->head = head;
    return no;
}
