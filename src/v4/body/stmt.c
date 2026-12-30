// stmt.c: statements. Each goes through the gate in the order of the text. A name that never
// changes is its value, and nothing is written for it.
#include "v4/body/number.h"
#include "v4/say/doors.h"

#include <stdio.h>
#include <string.h>

int read_block(Reader *r)
{
    Scan *s = &r->s;
    uint32_t names = r->nname, block = r->block, promises = r->g->npromise, paren = r->paren;
    int ends = 0;
    if (s->kind == '{')
    {
        Scan first = *s;
        const int whole = r->whole;
        r->whole = 0;
        scan_next(&first);
        if (read_arm_at(&first))
        {
            if (!whole)
            {
                read_wrong(r, s->at,
                           "arms without a value before them match a function's parameters: they "
                           "are a whole function body");
            }
            return read_arms_of_parameters(r);
        }
    }
    read_expect(r, '{');
    r->paren = 0;
    r->block = ++r->blocks;
    for (;;)
    {
        while (read_accept(r, ';'))
        {
        }
        if (s->kind == '}')
        {
            break;
        }
        ends |= read_statement(r);
        if (s->kind != '}' && s->kind != ';' && !s->line)
        {
            if (s->kind == T_NAME || s->kind == T_RETURN || s->kind == T_IF || s->kind == T_FOR)
            {
                read_wrong(r, s->at, "expected a newline or ';' between statements");
            }
            read_not_yet(r, "what is written here");
        }
    }
    r->block = block;
    read_forget(r, names);
    r->g->npromise = promises; // (nobody can name them any more)
    r->paren = paren;
    read_block_end(r);
    return ends;
}

void read_block_end(Reader *r)
{
    // Where the function ends, the word after it may be of any kind: it is not read.
    if (r->s.at != r->p->item[r->self].end)
    {
        scan_next(&r->s);
    }
}

static int branch(Reader *r) // a block, or one statement
{
    if (r->s.kind == '{')
    {
        return read_block(r);
    }
    uint32_t names = r->nname, block = r->block, promises = r->g->npromise;
    r->block = ++r->blocks;
    r->within = 1;
    int ends = read_statement(r);
    r->block = block;
    read_forget(r, names);
    r->g->npromise = promises;
    return ends;
}

// ---- names --------------------------------------------------------------------------------------

static Name *named(Reader *r, uint64_t hash, uint32_t at, int kind)
{
    read_hides(r, hash);
    return read_bind(r, hash, at, kind);
}

static GateArray copied(Reader *r, GateArray from) // a new array of the frame, equal to it
{
    Gate *g = r->g;
    from = gate_kept(g, from);
    GateArray to = {gate_area(g, from.count * (tear_bits[from.ty] / 8)), 0, from.count, from.ty};
    GateCount c;
    gate_count(g, &c, TY_U64, gate_number(TY_U64, 0), gate_number(TY_U64, from.count - 1));
    GateVal i = gate_get(g, c.var);
    gate_store_at(g, to.ty, to.place, i, gate_load_at(g, from.ty, from.place, i));
    gate_count_end(g, &c);
    return to;
}

static void bound(Reader *r, uint64_t hash, uint32_t at, uint32_t len, const Type *ty, Expr e)
{
    Gate *g = r->g;
    read_kept(r, &e, r->block);
    if (e.kind == EXPR_NOTHING)
    {
        read_wrong(r, at, "'%.*s' cannot be bound: the expression has no value", (int)len,
                   r->s.text + at);
    }
    if (e.kind == EXPR_ARRAY && !ty)
    {
        GateArray a = !e.len     ? read_array_named(r, hash, e.a)
                      : !g->dead ? copied(r, e.a)
                                 : (GateArray){REF_FRAME, 0, e.a.count, e.a.ty};
        Name *n = named(r, hash, at, IS_FIXED);
        n->a = a;
        n->far = (a.place & REF_DATA) != 0;
        return;
    }
    if (e.kind == EXPR_FUNCTION && !ty)
    {
        named(r, hash, at, IS_FUNCTION)->f = e;
        return;
    }
    if ((ty && ty->kind != TYPE_SCALAR) || e.kind == EXPR_PARTS || e.kind == EXPR_TEXT)
    {
        const Type *t = ty ? ty : read_expr_type(&e);
        const GateVal *v = read_fixed(r, t, read_parts_as(r, e, t, GOES_FIRST, e.at));
        Name *n = named(r, hash, at, ty ? IS_TYPED : IS_VALUE);
        n->sees = e.sees;
        if (!read_hold(r, n, t, v))
        {
            n->t = t;
            n->part = v;
        }
        return;
    }
    GateVal v = ty ? read_as(r, e, ty, GOES_FIRST, e.at) : read_value(r, e);
    Name *n = named(r, hash, at, ty ? IS_TYPED : IS_VALUE);
    if (read_hold(r, n, type_plain(v.ty), &v))
    {
        return;
    }
    if (v.kind == GATE_REF && ref_is_var(v.a) && !g->dead) // that one may change
    {
        v = gate_get(g, gate_var(g, v.ty, v));
    }
    n->v = v;
}

// `x := e`, `x: T = e`, after the sign
static void bind(Reader *r, uint64_t hash, uint32_t at, uint32_t len, const Type *ty)
{
    bound(r, hash, at, len, ty, read_expr_for(r, 0, ty));
}

static void variables(Reader *r, const Type *t) // `T x`, `T x = e`, `T x, y`: after the type
{
    Scan *s = &r->s;
    int more = 1, many = 0;
    if (t->kind != TYPE_SCALAR && t->kind != TYPE_SLICE && t->kind != TYPE_STRUCT &&
        t->kind != TYPE_REF && t->kind != TYPE_UNION && t->kind != TYPE_ERROR)
    {
        read_not_yet(r, "a variable of this type");
    }
    for (; more; more = more && read_accept(r, ','))
    {
        if (s->kind != T_NAME)
        {
            read_not_yet(r, "this declaration");
        }
        uint64_t hash = s->hash;
        uint32_t at = s->at;
        const GateVal *v = NULL;
        uint32_t sees = 0;
        scan_next(s);
        if (s->kind == '=')
        {
            if (many)
            {
                read_wrong(
                    r, s->at,
                    "`T a, b` declares locals that start at zero: give a value to each on its "
                    "own line (`T a = 1`)");
            }
            scan_next(s);
            Expr e = read_expr_for(r, 0, t);
            read_kept(r, &e, r->block);
            v = read_parts_as(r, e, t, GOES_FIRST, e.at);
            sees = e.sees;
            more = 0;
        }
        many = 1;
        Name *n = named(r, hash, at, IS_VARIABLE);
        n->sees = sees;
        if (!read_hold(r, n, t, v))
        {
            n->var = read_new_vars(r, t, v);
            n->t = t->kind == TYPE_SCALAR ? NULL : t;
        }
    }
}

// An array of zeros, after its name: `= {}` says the same.
static void zeroed(Reader *r, uint64_t hash, uint32_t at, const Type *t, int kind)
{
    Scan *s = &r->s;
    if (read_accept(r, '='))
    {
        if (s->kind != '{' || *s->p != '}')
        {
            read_not_yet(r, "an array with its first values");
        }
        scan_next(s);
        scan_next(s);
    }
    Name *n = named(r, hash, at, kind);
    if (t->of->kind != TYPE_SCALAR)
    {
        read_hold(r, n, t, NULL);
        return;
    }
    GateArray a = {REF_FRAME, 0, t->count, t->of->ty};
    if (!r->g->dead)
    {
        a.place = gate_area(r->g, type_size(t));
        gate_zero(r->g, a.place);
    }
    n->a = a;
}

// `[n]T xs`: it lives in the frame, and begins at zero. Or `[]T xs`, `*T x`.
static void array(Reader *r)
{
    Scan *s = &r->s;
    const Type *t = read_type(r);
    if (t && t->kind != TYPE_ARRAY)
    {
        variables(r, t);
        return;
    }
    if (!t || t->kind != TYPE_ARRAY)
    {
        read_not_yet(r, "this type");
    }
    if (s->kind != T_NAME)
    {
        read_not_yet(r, "this declaration");
    }
    do
    {
        const Scan name = *s;
        scan_next(s);
        zeroed(r, name.hash, name.at, t, IS_ARRAY);
    } while (read_accept(r, ',') && s->kind == T_NAME);
}

static _Noreturn void does_not_change(Reader *r, const Name *n, uint32_t at, uint32_t len,
                                      uint32_t sign)
{
    const char *x = r->s.text + at;
    int l = (int)len;
    switch (n->kind)
    {
    case IS_VALUE:
        read_wrong(r, sign,
                   "'%.*s' is immutable (bound with `%.*s := ...`). Declare it type-first, `T %.*s "
                   "= ...`, to assign to it",
                   l, x, l, x, l, x);
    case IS_TURN:
        read_wrong(r, sign,
                   "'%.*s' is a for's name: the loop gives it each value. To change a value, keep "
                   "it in a local of your own (`T y = %.*s`)",
                   l, x, l, x);
    case IS_READ:
    case IS_FAR:
        read_wrong(r, sign,
                   "'%.*s' is a local of the function around this literal: the literal reads it, "
                   "and cannot assign to it (give it as a parameter, or return the new value)",
                   l, x);
    case IS_FUNCTION:
    case IS_TYPE:
        read_not_yet(r, "a function that is assigned");
    case IS_ARRAY:
        read_wrong(r, sign, "an array is not assigned whole: assign its elements (`a[i] = v`)");
    case IS_FIXED:
        read_not_yet(r, "an array that is assigned");
    default:
        read_wrong(r, sign,
                   "%s '%.*s' is immutable (declared `%.*s: T`). Declare it type-first, `T %.*s`, "
                   "to assign to it",
                   n->kind == IS_PARAM ? "parameter" : "local", l, x, l, x, l, x);
    }
}

static const Type *var_type(const Reader *r, uint32_t var)
{
    return type_plain(r->g->t.var[var].ty);
}

static void assign(Reader *r, uint64_t hash, uint32_t at, uint32_t len) // at the `=`
{
    const Name *n = read_name(r, hash);
    uint32_t sign = r->s.at, item = n ? UINT32_MAX : program_find(r->p, hash);
    const char *x = r->s.text + at;
    if (n)
    {
        if (n->kind != IS_VARIABLE)
        {
            does_not_change(r, n, at, len, sign);
        }
        Expr to = read_held(r, n, at, len);
        to.t = n->t ? n->t : var_type(r, n->var);
        scan_next(&r->s);
        read_assign(r, &to, sign);
        return;
    }
    if (item == UINT32_MAX)
    {
        read_wrong(r, at, "'%.*s' is not declared", (int)len, x);
    }
    int kind = r->p->item[item].kind;
    if (kind == ITEM_FUNCTION || kind == ITEM_STD)
    {
        read_not_yet(r, "a function that is assigned");
    }
    const Face *f = read_face(r, item);
    if (kind == ITEM_CONSTANT)
    {
        read_wrong(r, sign,
                   "'%.*s' is immutable (declared `%.*s: T`). Declare it type-first, `T %.*s`, to "
                   "assign to it",
                   (int)len, x, (int)len, x, (int)len, x);
    }
    if (f->gives->kind == TYPE_ARRAY)
    {
        read_wrong(r, sign, "an array is not assigned whole: assign its elements (`a[i] = v`)");
    }
    const Expr to = {
        .kind = EXPR_PLACE, .t = f->gives, .place = {.at = gate_ref(TY_U64, REF_DATA | item)}};
    scan_next(&r->s);
    read_assign(r, &to, sign);
}

// Does the name come again before the function ends?
static int is_read_after(const Reader *r, uint64_t hash)
{
    Scan s = r->s;
    for (const uint32_t end = r->p->item[r->self].end; s.at < end && s.kind != T_END; scan_next(&s))
    {
        if (s.kind == T_NAME && s.hash == hash)
        {
            return 1;
        }
    }
    return 0;
}

// Nobody reads the error: if there is one, the program ends there.
static void not_read(Reader *r, const Scan *name, GateVal error)
{
    Gate *g = r->g;
    uint32_t line, column;
    program_place(r->p, name->at, &line, &column);
    const size_t most = strlen(r->p->file) + name->len + 80;
    char *says = TEAR_TEMP(r->at, char, most);
    const int n =
        snprintf(says, most, "%s:%u:%u: panic.unhandled: the error in '%.*s' is not handled\n",
                 r->p->file, line, column, (int)name->len, name->text + name->at);
    if (r->how == READ_SHORT)
    {
        read_leave(r);
    }
    r->acts = r->ways = 1;
    gate_keep_all(g);
    const uint32_t none = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, error, gate_number(TY_U64, 0)), none);
    const GateVal v[2] = {gate_text(g, says, (uint32_t)n), gate_number(TY_U64, n)};
    gate_call(g, TY_NIL, r->p->nitem + DOOR_FAILS, v, 2);
    gate_place(g, none);
}

static void value_or_error(Reader *r, const Scan *value) // `n, e := f()`, at the `,`
{
    Scan *s = &r->s;
    scan_next(s);
    const Scan error = *s;
    scan_next(s);
    if (error.kind != T_NAME || s->kind != T_DEFINE)
    {
        read_not_yet(r, "more than one name");
    }
    scan_next(s);
    Expr caught = {.kind = EXPR_NOTHING};
    r->caught = &caught;
    r->caught_at = 0;
    const Expr e = read_expr_for(r, 0, NULL);
    r->caught = NULL;
    if (caught.kind == EXPR_NOTHING || r->caught_at != s->at || e.kind == EXPR_ARRAY ||
        e.kind == EXPR_FUNCTION)
    {
        read_not_yet(r, "the error of this");
    }
    if (!is_read_after(r, error.hash))
    {
        not_read(r, &error, caught.part[0]);
    }
    bound(r, value->hash, value->at, value->len, NULL, e);
    bound(r, error.hash, error.at, error.len, NULL, caught);
}

static void expression(Reader *r, Expr *gives)
{
    const uint32_t first = r->s.at;
    r->ends = 0;
    r->last = gives && r->gives_last;
    r->target = 1;
    Expr e = read_expr_for(r, 0, gives ? r->gives_want : &type_nothing);
    r->last = r->target = 0;
    if (e.kind == EXPR_PLACE)
    {
        const uint32_t sign = r->s.at;
        if (e.place.name && r->name[e.place.name - 1].kind == IS_READ)
        {
            e.place.name = 0; // (a copy that this function has)
        }
        if (e.place.fixed && !e.place.block)
        {
            uint64_t hash;
            const char *x = r->s.text + e.place.fixed;
            const int len = (int)scan_name(x, &hash);
            read_wrong(
                r, sign,
                "'%.*s' is immutable (a module variable bound with `%.*s := ...`). Declare it "
                "type-first, `T %.*s`, to assign to its fields and elements",
                len, x, len, x, len, x);
        }
        scan_next(&r->s);
        read_assign(r, &e, sign);
        e = (Expr){.kind = EXPR_NOTHING, .at = sign};
    }
    if (!gives && read_is_error(&e) && !e.len) // `check(n)`, alone
    {
        read_goes_up(r, e.part[0], first, 0);
        e = (Expr){.kind = EXPR_NOTHING, .at = first};
    }
    if (r->s.kind == '=' && e.element)
    {
        read_wrong(r, r->s.at,
                   "only the elements of an array local, parameter or field can be assigned");
    }
    if (gives)
    {
        *gives = e;
    }
}

// `x...`: what is said of a name, or an expression
static void name(Reader *r, Expr *gives)
{
    Scan *s = &r->s, first = *s;
    const Type *ty = read_type_word(r);
    scan_next(s);
    if (s->kind == T_NAME && !s->line)
    {
        if (!ty)
        {
            read_not_yet(r, "this declaration");
        }
        variables(r, ty);
        return;
    }
    if (s->kind == T_DEFINE)
    {
        scan_next(s);
        bind(r, first.hash, first.at, first.len, NULL);
        return;
    }
    if (s->kind == ':')
    {
        scan_next(s);
        ty = read_type(r);
        if (ty && ty->kind == TYPE_ARRAY && s->kind == '=')
        {
            zeroed(r, first.hash, first.at, ty, IS_FIXED);
            return;
        }
        if (!ty || s->kind != '=')
        {
            read_not_yet(r, "this declaration");
        }
        scan_next(s);
        bind(r, first.hash, first.at, first.len, ty);
        return;
    }
    if (s->kind == '=')
    {
        assign(r, first.hash, first.at, first.len);
        return;
    }
    if (s->kind == '[' && !s->line)
    {
        const Name *n = read_name(r, first.hash);
        if (n && n->kind == IS_ARRAY && !n->held)
        {
            read_store(r, &n->a);
            return;
        }
        if (n && n->kind == IS_FIXED && !n->held)
        {
            read_not_yet(r, "an element of this");
        }
    }
    if (s->kind == ',' && !gives)
    {
        value_or_error(r, &first);
        return;
    }
    *s = first;
    expression(r, gives);
}

// ---- the others ---------------------------------------------------------------------------------

static void give_back(Reader *r)
{
    Scan *s = &r->s;
    uint32_t at = s->at;
    const Type *t = read_wants(r->face);
    int want = t->kind != TYPE_NOTHING;
    scan_next(s);
    if (s->kind == '}' || s->kind == ';' || s->kind == T_END || s->kind == ',' || s->kind == ')' ||
        (s->line && !want))
    {
        if (want)
        {
            read_wrong(r, at,
                       "the result should be %s, as the function declares, but it is nothing",
                       read_type_says(r, t));
        }
        gate_return(r->g, (GateVal){0});
        return;
    }
    r->last = want;
    Expr e = read_expr_for(r, 0, want ? t : NULL);
    r->last = 0;
    if (!want)
    {
        if (e.kind == EXPR_NOTHING)
        {
            read_not_yet(r, "a return of what gives nothing");
        }
        read_wrong(r, at, "this function declares no return type, but returns %s",
                   read_expr_says(r, &e));
    }
    read_give_back(r, e, at);
}

const Type *read_wants(const Face *f)
{
    return f->fails && f->gives->kind == TYPE_NOTHING ? &type_error : f->gives;
}

int read_gives_back(const Reader *r, const Expr *e)
{
    const Face *f = r->face;
    return e->kind == EXPR_NUMBER || (f->fails && read_is_error(e)) ||
           type_same(read_expr_type(e), f->gives) ||
           ((f->gives->kind == TYPE_UNION || f->fails) && read_goes(e, read_wants(f)));
}

void read_give_back(Reader *r, Expr e, uint32_t at)
{
    const Face *f = r->face;
    read_kept(r, &e, 0);
    if (f->fails && (read_is_error(&e) || f->gives->kind == TYPE_NOTHING))
    {
        gate_return(r->g, *read_parts_as(r, e, &type_error, GOES_RETURN, at));
        return;
    }
    if (f->fails)
    {
        read_give_parts(r, f->gives, read_parts_as(r, e, f->gives, GOES_RETURN, at));
        return;
    }
    if (r->face->gives->values > 1)
    {
        read_give_parts(r, r->face->gives, read_parts_as(r, e, r->face->gives, GOES_RETURN, at));
        return;
    }
    GateVal v = *read_parts_as(r, e, r->face->gives, GOES_RETURN, at);
    if (!gate_again(r->g, v, r->who))
    {
        gate_return(r->g, v);
    }
}

static int if_(Reader *r)
{
    Gate *g = r->g;
    int ends = 1;
    const int within = r->within;
    r->within = 0;
    uint32_t out = UINT32_MAX;
    for (;;) // `else if` is one more turn: a long line of them is not deep
    {
        scan_next(&r->s);
        if (read_if_is_match(r))
        {
            int arms;
            read_match(r, NULL, 1, 0, &arms);
            if (r->s.kind == T_ELSE && out == UINT32_MAX && !within)
            {
                read_wrong(
                    r, r->s.at,
                    "arms take no 'else' after them: end them with `else: ...` inside, which "
                    "takes the rest");
            }
            ends &= arms;
            break;
        }
        uint32_t no = read_condition(r);
        ends &= branch(r);
        if (r->s.kind != T_ELSE)
        {
            gate_place(g, no);
            ends = 0;
            break;
        }
        scan_next(&r->s);
        out = out == UINT32_MAX ? gate_label(g) : out;
        gate_jump(g, out);
        gate_place(g, no);
        if (r->s.kind != T_IF)
        {
            ends &= branch(r);
            break;
        }
    }
    if (out != UINT32_MAX)
    {
        gate_place(g, out);
    }
    return ends;
}

static void turn(Reader *r, uint64_t hash, uint32_t at, GateVal v)
{
    named(r, hash, at, IS_TURN)->v = v;
}

// The ends of `lo..hi`, both of the type that is given back.
static int range(Reader *r, Expr *lo, Expr *hi, uint32_t sign)
{
    int is_lo = lo->kind == EXPR_NUMBER || (lo->kind == EXPR_VALUE && lo->v.ty != TY_BOOL);
    int is_hi = hi->kind == EXPR_NUMBER || (hi->kind == EXPR_VALUE && hi->v.ty != TY_BOOL);
    if (!is_lo || !is_hi)
    {
        read_wrong(r, sign, "a range's ends are integers, not %s and %s", read_expr_says(r, lo),
                   read_expr_says(r, hi));
    }
    int ty = lo->kind == EXPR_VALUE   ? lo->v.ty
             : hi->kind == EXPR_VALUE ? hi->v.ty
             : lo->n < 0 || hi->n < 0 ? TY_I64
                                      : TY_U64;
    if (hi->kind == EXPR_VALUE && hi->v.ty != ty)
    {
        read_wrong(r, sign, "a range's ends have one type, not %s and %s: convert one (`u64(x)`)",
                   read_expr_says(r, lo), read_expr_says(r, hi));
    }
    lo->v = lo->kind == EXPR_NUMBER ? number_as(r, lo->n, ty, lo->at) : lo->v;
    hi->v = hi->kind == EXPR_NUMBER ? number_as(r, hi->n, ty, hi->at) : hi->v;
    return ty;
}

// What a loop over a slice walks is read by its name each turn, `xs` or `o.xs`: up to `end`.
static int walk_is_named(Scan path, uint32_t end)
{
    int name = 1;
    for (; path.at < end; scan_next(&path), name = !name)
    {
        if (path.kind != (name ? T_NAME : '.'))
        {
            return 0;
        }
    }
    return 1;
}

// May the body, from its `{`, give it another? A field may change by any call or assignment.
static int walk_changes(Scan path, const Scan *body)
{
    const uint64_t hash = path.hash;
    scan_next(&path);
    const int field = path.at < body->at;
    uint32_t open = 0;
    Scan s = *body;
    do
    {
        const int is = s.kind == T_NAME && s.hash == hash;
        open += s.kind == '{';
        open -= s.kind == '}';
        scan_next(&s);
        if ((s.kind == '=' && (is || field)) || (s.kind == '(' && field))
        {
            return 1;
        }
    } while (open && s.kind != T_END);
    return 0;
}

// The elements of the slice that `path` is now: the one at i, if it is still there.
static GateVal walked(Reader *r, const Scan *path, GateVal i, uint32_t at)
{
    const Scan after = r->s;
    const uint32_t head = r->head;
    r->s = *path;
    r->head = r->paren + 1;
    Expr e = read_made_expr(r, 0);
    r->head = head;
    r->s = after;
    e = e.kind == EXPR_PARTS ? read_body(r, e) : e;
    const Type *t = read_expr_type(&e);
    const GateVal *v = read_parts(r, &e);
    r->acts = 1;
    gate_bound_by(r->g, i, v[1], (GateSite){STOP_INDEX, at, t == &type_text ? 0 : -1});
    return read_element(r, t, v, i);
}

static void for_(Reader *r)
{
    Gate *g = r->g;
    Scan *s = &r->s;
    const uint32_t start = s->at;
    uint64_t hash[2];
    uint32_t at[2], n = 0, names = r->nname, block = r->block;
    do
    {
        scan_next(s);
        if (s->kind != T_NAME || n == 2)
        {
            read_not_yet(r, "this for");
        }
        hash[n] = s->hash;
        at[n++] = s->at;
        scan_next(s);
    } while (s->kind == ',');
    read_expect(r, ':');
    const uint32_t head = r->head;
    const Scan path = *s;
    r->head = r->paren + 1;
    Expr lo = read_made_expr(r, 0);
    GateCount c;
    uint32_t sign = s->at, none = UINT32_MAX;
    if (n == 1 && read_accept(r, T_RANGE))
    {
        Expr hi = read_made_expr(r, 0);
        r->head = head;
        int ty = range(r, &lo, &hi, sign);
        gate_count(g, &c, ty, lo.v, hi.v);
        r->block = ++r->blocks;
        turn(r, hash[0], at[0], gate_get(g, c.var));
    }
    else
    {
        r->head = head;
        lo = lo.kind == EXPR_PARTS ? read_body(r, lo) : lo;
        const Type *t = read_is_slice(&lo) ? read_expr_type(&lo) : NULL;
        const int places = lo.kind == EXPR_PLACE && lo.t->kind == TYPE_ARRAY;
        if (lo.kind != EXPR_ARRAY && !t && !places)
        {
            read_not_yet(r, "a for of this");
        }
        if (t && t->of->kind != TYPE_SCALAR)
        {
            read_not_yet(r, "a for of this");
        }
        if (t && !walk_is_named(path, s->at))
        {
            read_wrong(r, lo.at,
                       "for reads what it walks by name, each turn: bind it first (`xs := f()`, "
                       "then `for x: xs { ... }`)");
        }
        const int changes = t && walk_changes(path, s);
        const GateVal *v = t ? read_fixed(r, t, read_parts(r, &lo)) : NULL;
        GateArray a = t || places ? (GateArray){0} : gate_kept(g, lo.a);
        a.count = places ? lo.t->count : a.count;
        GateVal last = gate_number(TY_U64, (int64_t)a.count - 1);
        if (t)
        {
            none = gate_label(g);
            gate_jump_false(g, gate_op(g, OP_NE, TY_U64, v[1], gate_number(TY_U64, 0)), none);
            last = gate_op(g, OP_SUB, TY_U64, v[1], gate_number(TY_U64, 1));
        }
        gate_count(g, &c, TY_U64, gate_number(TY_U64, 0), last);
        GateVal i = gate_get(g, c.var);
        GateVal x = places    ? (GateVal){0}
                    : changes ? walked(r, &path, i, start)
                    : t       ? read_element(r, t, v, i)
                    : g->dead ? gate_number(a.ty, 0)
                              : gate_load_at(g, a.ty, a.place, i);
        r->block = ++r->blocks;
        if (n == 2)
        {
            turn(r, hash[0], at[0], i);
        }
        if (places)
        {
            const Expr e = read_one_of(r, lo, i);
            Name *k = named(r, hash[n - 1], at[n - 1], IS_TURN);
            if (!read_hold(r, k, e.t, read_at(r, &e)))
            {
                k->t = e.t;
                k->part = read_at(r, &e);
            }
        }
        else
        {
            turn(r, hash[n - 1], at[n - 1], x);
        }
    }
    const uint32_t loop = r->loop;
    r->loop = r->block;
    read_block(r);
    r->loop = loop;
    gate_count_end(g, &c);
    if (none != UINT32_MAX)
    {
        gate_place(g, none);
    }
    r->block = block;
    read_forget(r, names);
}

static int is_reference(const Reader *r)
{
    Scan s = r->s;
    scan_over_type(&s);
    return s.kind == T_NAME && !s.line;
}

static int one(Reader *r)
{
    Expr *gives = r->gives;
    r->gives = NULL;
    if (gives && r->s.kind == T_IF)
    {
        Scan s = r->s;
        scan_next(&r->s);
        int match = read_if_is_match(r);
        r->s = s;
        if (match)
        {
            expression(r, gives);
            return r->ends && gives->kind == EXPR_NOTHING;
        }
    }
    switch (r->s.kind)
    {
    case '{':
        gate_keep_all(r->g);
        return read_block(r);
    case T_IF: // what is inside may not run, or run again
        gate_keep_all(r->g);
        return if_(r);
    case T_FOR:
        r->within = 0;
        gate_keep_all(r->g);
        for_(r);
        return 0;
    case T_RETURN:
        give_back(r);
        return 1;
    case '[':
        array(r);
        return 0;
    case '*':
        if (is_reference(r)) // `*T p = ...`
        {
            array(r);
            return 0;
        }
        r->ends = 0;
        expression(r, gives);
        return 0;
    case T_NAME:
        r->ends = 0;
        name(r, gives);
        return r->ends && (!gives || gives->kind == EXPR_NOTHING);
    default:
        expression(r, gives);
        return r->ends && (!gives || gives->kind == EXPR_NOTHING);
    }
}

int read_statement(Reader *r) // 1: what is after it never runs
{
    read_deeper(r);
    int ends = one(r);
    r->deep--;
    return ends;
}

int read_statement_value(Reader *r, Expr *e, const Type *want, int last)
{
    r->gives_last = last;
    r->gives = e;
    r->gives_want = want;
    return read_statement(r);
}
