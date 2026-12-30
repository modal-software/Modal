// literal.c: functions that are written inside others: `add := (x: u64): x + base`, and `x: x * 2`
// where one is given. A literal is a function of its own, with a strand of its own; what it reads
// of the function around it goes to it at each call, after its parameters, as it is then. So there
// is no closure, and a small one is copied to where it is called like any other.
//
// Its strand is made when the types of its parameters are known. Here it is only stepped over, and
// the names around it that it says are noted.
#include "v4/body/read.h"

#include <string.h>

// After the `)` of the `(` in hand.
static Scan after_paren(const Reader *r)
{
    Scan s = r->s;
    uint32_t open = 0;
    do
    {
        open += s.kind == '(';
        open -= s.kind == ')';
        scan_next(&s);
    } while (open && s.kind != T_END);
    return s;
}

int read_is_literal(const Reader *r)
{
    Scan s = after_paren(r);
    if (s.kind == '{')
    {
        return r->head != r->paren + 1 && (!s.line || r->paren);
    }
    if (s.line)
    {
        return 0;
    }
    if (s.kind == ':')
    {
        scan_next(&s);
        return !s.line;
    }
    int list = s.kind == '[';
    if (list)
    {
        scan_next(&s);
    }
    return list ? s.kind == ']' : s.kind == T_NAME;
}

// ---- over it ------------------------------------------------------------------------------------

typedef struct
{
    Reader *r;
    Literal *l;
    uint32_t cap;
} Over;

static void says(Over *o, uint64_t hash)
{
    Literal *l = o->l;
    const Name *n = read_name(o->r, hash);
    if (!n)
    {
        return;
    }
    uint32_t which = (uint32_t)(n - o->r->name);
    o->r->name[which].told = 1;
    for (uint32_t i = 0; i < l->nname; i++)
    {
        if (l->name[i] == which)
        {
            return;
        }
    }
    if (l->nname == o->cap)
    {
        o->cap = o->cap ? o->cap * 2 : 8;
        uint32_t *more = TEAR_TEMP(o->r->at, uint32_t, o->cap);
        if (l->nname)
        {
            memcpy(more, l->name, l->nname * sizeof *more);
        }
        l->name = more;
    }
    l->name[l->nname++] = which;
}

// Over the parameters, from after the `(` to after the `)`.
static void parameters(Over *o)
{
    Reader *r = o->r;
    Literal *l = o->l;
    Scan *s = &r->s;
    uint32_t from = 0, first_at = 0, first_len = 0; // of those that wait for a `: T`
    while (s->kind != ')')
    {
        if (s->kind != T_NAME)
        {
            read_not_yet(r, "this parameter");
        }
        const Scan name = *s;
        scan_next(s);
        if (from == l->np)
        {
            first_at = name.at;
            first_len = name.len;
        }
        l->np++;
        if (s->kind == ',')
        {
            scan_next(s);
            continue;
        }
        if (s->kind == ')')
        {
            l->waits = from;
            l->wait_at = first_at;
            l->wait_len = first_len;
            break;
        }
        if (s->kind == ':')
        {
            scan_next(s);
        }
        else
        {
            says(o, name.hash); // its type
        }
        for (uint32_t open = 0; open || (s->kind != ',' && s->kind != ')'); scan_next(s))
        {
            if (s->kind == T_END)
            {
                read_not_yet(r, "this parameter");
            }
            open += s->kind == '(' || s->kind == '[';
            open -= s->kind == ')' || s->kind == ']';
            if (s->kind == T_NAME)
            {
                says(o, s->hash);
            }
        }
        read_accept(r, ',');
        from = l->np;
    }
    if (from == l->np)
    {
        l->waits = l->np;
    }
    scan_next(s);
}

static int waits(uint32_t kind) // a sign with something after it, maybe in the next line
{
    return (kind < T_END && strchr("+-*/=<>!,:", (int)kind)) || (kind >= T_EQ && kind <= T_GE) ||
           kind == T_AND || kind == T_OR || kind == T_DEFINE;
}

// Over the body: to the `}` that closes it, or to where its line ends.
static void body(Over *o)
{
    Reader *r = o->r;
    Scan *s = &r->s;
    uint32_t open = 0, before = ':';
    for (;; before = s->kind, scan_next(s))
    {
        if (!open)
        {
            if (s->kind == T_END || s->kind == ',' || s->kind == ')' || s->kind == ']' ||
                s->kind == '}' || s->kind == ';')
            {
                return;
            }
            if (s->line && !r->paren && !waits(before) && s->kind != '.')
            {
                return;
            }
        }
        if (s->kind == T_END)
        {
            read_not_yet(r, "a `{` that nothing closes");
        }
        open += s->kind == '(' || s->kind == '[' || s->kind == '{';
        open -= s->kind == ')' || s->kind == ']' || s->kind == '}';
        if (s->kind == T_NAME && before != '.')
        {
            says(o, s->hash);
        }
    }
}

Expr read_literal(Reader *r)
{
    Literal *l = TEAR_TEMP(r->at, Literal, 1);
    Over o = {r, l, 0};
    *l = (Literal){.at = r->s.at};
    Expr e = {.kind = EXPR_FUNCTION, .at = r->s.at, .l = l};
    if (r->s.kind == T_NAME)
    {
        l->np = 1;
        l->wait_at = r->s.at;
        l->wait_len = r->s.len;
        scan_next(&r->s);
    }
    else
    {
        scan_next(&r->s);
        parameters(&o);
    }
    if (r->s.kind == '{')
    {
        uint32_t end = scan_close(r->s.text, r->p->len, r->s.at + 1);
        for (scan_next(&r->s); r->s.at < end; scan_next(&r->s))
        {
            if (r->s.kind == T_NAME)
            {
                says(&o, r->s.hash);
            }
        }
        scan_next(&r->s);
    }
    else
    {
        if (r->s.kind == ':')
        {
            scan_next(&r->s);
        }
        body(&o);
    }
    if (l->waits == l->np)
    {
        read_literal_made(r, &e, NULL);
    }
    return e;
}

// ---- made ---------------------------------------------------------------------------------------

static const Type *type_of_name(Reader *r, const Name *n) // NULL: a literal, that has none yet
{
    if (n->held)
    {
        return n->t->kind == TYPE_ARRAY ? type_type(r->at, n->t) : n->t;
    }
    switch (n->kind)
    {
    case IS_VARIABLE:
        return n->t ? n->t : type_plain(r->g->t.var[n->var].ty);
    case IS_FUNCTION:
        return n->f.t ? n->f.t : n->f.l->t;
    case IS_TYPE:
        return type_type(r->at, n->t);
    case IS_FAR:
        return type_type(r->at, n->t);
    case IS_ARRAY:
    case IS_FIXED:
        return type_type(r->at, type_array(r->at, type_plain(n->a.ty), n->a.count));
    default:
        return n->t ? n->t : type_plain(n->v.kind == GATE_COMPARE ? TY_BOOL : n->v.ty);
    }
}

void read_literal_made(Reader *r, Expr *e, const Type *const *arg)
{
    Literal *l = e->l;
    TypeReads *reads = TEAR_KEEP(r->at, TypeReads, l->nname + 1);
    const Type **kept = TEAR_KEEP(r->at, const Type *, l->np + 1);
    for (uint32_t i = 0; i < l->nname; i++)
    {
        const Name *n = &r->name[l->name[i]];
        const Type *t = type_of_name(r, n);
        if (!t)
        {
            read_not_yet(r, "a function that reads another, whose types nobody said yet");
        }
        reads[i] = (TypeReads){n->hash, n->kind == IS_TYPE ? 0 : n->at, t};
    }
    for (uint32_t i = 0; i < l->np; i++)
    {
        kept[i] = i >= l->waits ? arg[i] : NULL;
    }
    e->t = l->t =
        type_function(r->at, r->self, l->at, reads, l->nname, kept, l->waits == l->np ? 0 : l->np);
    if (e->t->len > 1u << 16)
    {
        read_not_yet(r, "a function that reads so much of the others");
    }
    type_strand(r->at, e->t); // (its body is read even if nobody calls it)
}

static uint32_t parts(Reader *r, const Literal *l, GateVal *to)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < l->nname; i++)
    {
        const Name *k = &r->name[l->name[i]];
        if (k->held)
        {
            const Expr e = read_held(r, k, k->at, 0);
            if (e.t->kind != TYPE_ARRAY)
            {
                memcpy(to + n, read_at(r, &e), e.t->values * sizeof *to);
                n += e.t->values;
            }
            continue;
        }
        switch (k->kind)
        {
        case IS_TYPE:
        case IS_FAR:
        case IS_ARRAY:
        case IS_FIXED:
            break;
        case IS_VARIABLE:
        {
            const Type *t = k->t ? k->t : type_plain(r->g->t.var[k->var].ty);
            memcpy(to + n, read_get_vars(r, k->var, t), t->values * sizeof *to);
            n += t->values;
            break;
        }
        case IS_FUNCTION:
            if (k->f.l)
            {
                n += parts(r, k->f.l, to + n);
                break;
            }
            for (uint32_t j = 0; j < k->f.t->values; j++)
            {
                to[n++] = k->f.part[j];
            }
            break;
        default:
            memcpy(to + n, k->t ? k->part : &k->v, (k->t ? k->t->values : 1) * sizeof *to);
            n += k->t ? k->t->values : 1;
        }
    }
    return n;
}

void read_function_parts(Reader *r, Expr *e)
{
    if (e->l && e->t->values)
    {
        GateVal *v = TEAR_TEMP(r->at, GateVal, e->t->values);
        parts(r, e->l, v);
        e->part = v;
        for (uint32_t i = 0; i < e->l->nname; i++)
        {
            const uint32_t sees = r->name[e->l->name[i]].sees;
            e->sees = sees > e->sees ? sees : e->sees;
        }
    }
}
