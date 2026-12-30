// array.c: `map` and `fold`. A map writes nothing until somebody needs the whole array (the
// promises of the gate), so a fold over it is one loop, with no array between them. What is
// promised is a text and the array it reads: to have one element is to read that text again, where
// the name is that element.
#include "v4/body/read.h"

// The function that is given: one that has a type, or `x: x + 1`, `(s, x): s + x`, that is read
// here for each element: it needs no strand of its own.
typedef struct
{
    const Type *t; // NULL: written in place
    const GateVal *part;
    uint64_t hash[2];
    uint32_t at[2], len, body; // (len: of the first name)
    uint32_t begins;
} Given;

static int in_place(const Reader *r, uint32_t n) // are its names alone, and is its body a line?
{
    Scan s = r->s;
    int open = s.kind == '(';
    for (uint32_t i = 0; i < (open ? n : 1); i++)
    {
        if (i || open)
        {
            scan_next(&s);
        }
        if (s.kind != T_NAME)
        {
            return 0;
        }
        scan_next(&s);
        if (open && s.kind != (i + 1 < n ? ',' : ')'))
        {
            return 0;
        }
    }
    if (open)
    {
        scan_next(&s);
    }
    int is = s.kind == ':' && (open || n == 1);
    scan_next(&s);
    return is && s.kind != '{';
}

static Given given_function(Reader *r, uint32_t n)
{
    Scan *s = &r->s;
    Given f = {.begins = s->at};
    if (!in_place(r, n))
    {
        Expr e = read_expr(r, 0);
        if (e.kind != EXPR_FUNCTION || !e.t || read_face_of(r, e.t)->open ||
            read_face_of(r, e.t)->np != n)
        {
            read_not_yet(r, "this function, given to another");
        }
        f.t = e.t;
        f.part = e.part;
        return f;
    }
    int open = read_accept(r, '(');
    for (uint32_t i = 0; i < n; i++)
    {
        if (i)
        {
            read_expect(r, ',');
        }
        f.hash[i] = s->hash;
        f.at[i] = s->at;
        f.len = i ? f.len : s->len;
        scan_next(s);
    }
    if (open)
    {
        read_expect(r, ')');
    }
    read_expect(r, ':');
    f.body = s->at;
    return f;
}

// What it gives of the values v. Where the reading is after it does not matter: who calls knows.
static GateVal given_value(Reader *r, const Given *f, const GateVal *v, uint32_t n)
{
    if (f->t)
    {
        const Face *face = read_face_of(r, f->t);
        GateVal *all = TEAR_TEMP(r->at, GateVal, n + f->t->values + 1);
        for (uint32_t i = 0; i < n; i++)
        {
            if (!type_same(type_plain(v[i].ty), face->param[i].t))
            {
                read_not_yet(r, "a function of another type");
            }
            all[i] = v[i];
        }
        for (uint32_t i = 0; i < f->t->values; i++)
        {
            all[n + i] = f->part[i];
        }
        if (face->gives->kind != TYPE_SCALAR)
        {
            read_not_yet(r, "a function that does not give a number");
        }
        return read_called(r, f->t, face, all, n + f->t->values, r->s.at).v;
    }
    uint32_t names = r->nname, block = r->block, paren = r->paren, promises = r->g->npromise;
    r->block = ++r->blocks;
    for (uint32_t i = 0; i < n; i++)
    {
        read_bind(r, f->hash[i], f->at[i], IS_VALUE)->v = v[i];
    }
    scan_from(&r->s, f->body);
    r->paren = 1;
    r->literal++;
    GateVal x = read_value(r, read_expr(r, 0));
    r->literal--;
    r->paren = paren;
    r->block = block;
    r->g->npromise = promises;
    read_forget(r, names);
    return x;
}

static GateVal item(void *ctx, Gate *g, const void *how, GateVal x)
{
    Reader *r = ctx;
    Scan here = r->s;
    (void)g;
    x = given_value(r, how, &x, 1);
    r->s = here;
    return x;
}

typedef struct
{
    int ty, acts, ways;
} Does; // (acts, ways: see Reader)

// Reads it once where nobody comes, to know what it gives and what it does. The reading is then
// after it.
static Does does(Reader *r, const Given *f, const GateVal *v, uint32_t n)
{
    int dead = r->g->dead, acts = r->acts, ways = r->ways;
    r->g->dead = 1;
    r->acts = r->ways = 0;
    Scan here = r->s;
    Does d = {.ty = given_value(r, f, v, n).ty};
    if (f->t)
    {
        r->s = here;
    }
    d.acts = r->acts;
    d.ways = r->ways;
    r->g->dead = dead;
    r->acts |= acts;
    r->ways |= ways;
    return d;
}

static GateArray array_given(Reader *r)
{
    Expr e = read_expr(r, 0);
    if (e.kind != EXPR_ARRAY)
    {
        read_not_yet(r, "what is not an array, given to map or fold");
    }
    gate_taken(r->g, e.a);
    read_expect(r, ',');
    return e.a;
}

Expr read_map(Reader *r, uint32_t at)
{
    if (r->how == READ_VALUE)
    {
        read_not_yet(r, "an array that is computed now");
    }
    r->paren++;
    GateArray from = array_given(r);
    Given *f = TEAR_TEMP(r->at, Given, 1);
    *f = given_function(r, 1);
    GateVal x = gate_number(from.ty, 0);
    Does d = does(r, f, &x, 1);
    r->paren--;
    read_expect(r, ')');
    GateArray a = gate_promise(r->g, from, d.ty, item, f, d.acts || d.ways, d.acts);
    return (Expr){.kind = EXPR_ARRAY, .at = at, .a = a};
}

Expr read_fold(Reader *r, uint32_t at)
{
    Gate *g = r->g;
    if (r->how == READ_VALUE)
    {
        read_not_yet(r, "an array that is read now");
    }
    r->paren++;
    GateArray from = array_given(r);
    // The first value may write what the promise reads: then the array is written before it.
    GatePromise *p = from.promise ? &g->promise[from.promise - 1] : NULL;
    if (p && !p->now.count)
    {
        p->open = 1;
    }
    Expr begin = read_made_expr(r, 0);
    GateVal first = read_value(r, begin);
    gate_taken(g, from);
    read_expect(r, ',');
    Given f = given_function(r, 2);
    if (begin.kind == EXPR_NUMBER) // it has no type, and nobody else gives one
    {
        if (f.t)
        {
            read_wrong(r, f.begins,
                       "the function given to 'fold' takes %s, but its signature gives it ?",
                       read_type_says(r, read_face_of(r, f.t)->param[0].t));
        }
        read_wrong(r, f.at[0],
                   "'fold': no argument gives A, which '%.*s' takes (an untyped number takes the "
                   "type the others give): say it, `u64(0)`",
                   (int)f.len, r->p->text + f.at[0]);
    }
    GateVal v[2] = {gate_number(first.ty, 0), gate_number(from.ty, 0)};
    Does d = does(r, &f, v, 2);
    if (d.ty != first.ty)
    {
        read_wrong(r, f.begins, "the function given to 'fold' gives %s, but its signature wants %s",
                   read_type_says(r, type_plain(d.ty)), read_type_says(r, type_plain(first.ty)));
    }
    r->paren--;
    read_expect(r, ')');
    if (g->dead)
    {
        return expr_value(gate_number(first.ty, 0), at);
    }
    if (d.acts)
    {
        from = gate_kept(g, from);
    }
    if (d.acts || d.ways || (from.promise && g->promise[from.promise - 1].alone))
    {
        gate_keep_all(g); // not inside this loop
    }
    Scan here = r->s;
    uint32_t sum = gate_var(g, first.ty, first);
    GateCount c;
    gate_count(g, &c, TY_U64, gate_number(TY_U64, 0), gate_number(TY_U64, from.count - 1));
    v[1] = gate_element(g, &from, gate_get(g, c.var));
    v[0] = gate_get(g, sum);
    gate_set(g, sum, given_value(r, &f, v, 2));
    gate_count_end(g, &c);
    r->s = here;
    return expr_value(gate_get(g, sum), at);
}

// ---- names of arrays ----------------------------------------------------------------------------

static int says(const Reader *r, uint32_t from, uint32_t to, uint64_t hash) // how many times
{
    Scan s = {.text = r->s.text};
    int n = 0;
    for (scan_from(&s, from); s.at < to && s.kind != T_END; scan_next(&s))
    {
        n += s.kind == T_NAME && s.hash == hash;
    }
    return n;
}

// If the rest of the body says its name more than once, the array is written; if never, nobody
// reads it.
GateArray read_array_named(Reader *r, uint64_t hash, GateArray a)
{
    if (a.promise && says(r, r->s.at, r->p->item[r->self].end, hash) > 1)
    {
        a = gate_kept(r->g, a);
    }
    return a;
}

// A promise is a text that will be read again: what it says has to mean the same then.
void read_hides(Reader *r, uint64_t hash)
{
    Gate *g = r->g;
    for (uint32_t i = 0; i < g->npromise && !g->dead; i++)
    {
        const Given *f = g->promise[i].how;
        if (g->promise[i].open && !f->t && f->hash[0] != hash)
        {
            Scan s = {.text = r->s.text};
            uint32_t open = 0;
            for (scan_from(&s, f->body); s.kind != T_END; scan_next(&s))
            {
                open += s.kind == '(' || s.kind == '[';
                if ((s.kind == ')' || s.kind == ']') && !open--)
                {
                    break;
                }
                if (s.kind == T_NAME && s.hash == hash)
                {
                    gate_keep_all(g);
                    return;
                }
            }
        }
    }
}
