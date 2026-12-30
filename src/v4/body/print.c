// print.c: `print(a, b)`: what is printed goes to the doors (say/doors.h), the texts and the
// numbers that are known joined in one. A part that has to be computed comes after what is before
// it was printed: it may print too, or stop.
#include "v4/body/read.h"
#include "v4/say/doors.h"

#include <stdio.h>
#include <string.h>

typedef struct
{
    char *at;
    uint32_t n, cap;
} Text;

static void add(Reader *r, Text *t, const char *bytes, uint32_t n)
{
    if (t->n + n > t->cap)
    {
        t->cap = (t->n + n) * 2 + 64;
        char *more = TEAR_TEMP(r->at, char, t->cap);
        if (t->n)
        {
            memcpy(more, t->at, t->n);
        }
        t->at = more;
    }
    if (n)
    {
        memcpy(t->at + t->n, bytes, n);
    }
    t->n += n;
}

static void door(Reader *r, int which, const GateVal *v, uint32_t n)
{
    gate_keep_all(r->g);
    gate_call(r->g, TY_NIL, r->p->nitem + (uint32_t)which, v, n);
}

static void flush(Reader *r, Text *t)
{
    if (t->n)
    {
        GateVal v[2] = {gate_text(r->g, t->at, t->n), gate_number(TY_U64, t->n)};
        door(r, DOOR_TEXT, v, 2);
        t->n = 0;
    }
}

static void add_number(Reader *r, Text *t, int is_signed, int64_t n)
{
    char b[32];
    int len = is_signed ? snprintf(b, sizeof b, "%lld", (long long)n)
                        : snprintf(b, sizeof b, "%llu", (unsigned long long)n);
    add(r, t, b, (uint32_t)len);
}

static void add_value(Reader *r, Text *t, GateVal v)
{
    int sign = tear_signed[v.ty];
    if (v.kind == GATE_NUMBER)
    {
        if (v.ty == TY_BOOL)
        {
            add(r, t, v.n ? "true" : "false", v.n ? 4 : 5);
        }
        else
        {
            add_number(r, t, sign, v.n);
        }
        return;
    }
    flush(r, t);
    if (v.ty != TY_BOOL)
    {
        v = gate_to(r->g, sign ? TY_I64 : TY_U64, v);
    }
    door(r, v.ty == TY_BOOL ? DOOR_BOOL : sign ? DOOR_NUMBER : DOOR_COUNT, &v, 1);
}

static void add_expr(Reader *r, Text *t, Expr e, uint32_t which)
{
    if (e.kind == EXPR_NOTHING)
    {
        read_wrong(r, e.at, "argument %u has no value", which);
    }
    if (e.kind == EXPR_NUMBER && (e.n < INT64_MIN || e.n > UINT64_MAX))
    {
        read_not_yet(r, "a number of more than 64 bits");
    }
    if (e.kind == EXPR_NUMBER)
    {
        add_number(r, t, e.n < 0, (int64_t)e.n);
    }
    else if (e.kind == EXPR_VALUE && !e.t)
    {
        add_value(r, t, e.v);
    }
    else if (e.kind == EXPR_TEXT)
    {
        uint32_t n;
        const char *b = read_text(r, (uint32_t)e.n, &n);
        add(r, t, b, n);
    }
    else if (e.kind == EXPR_PARTS && e.t == &type_text)
    {
        flush(r, t);
        door(r, DOOR_TEXT, e.part, 2);
    }
    else if (read_is_error(&e) && e.part->kind == GATE_NUMBER && e.part->n >= ERROR_OF(0))
    {
        const Item *it = &r->p->item[e.part->n - ERROR_OF(0)];
        add(r, t, r->p->text + it->name, it->len);
    }
    else if (read_is_error(&e))
    {
        flush(r, t);
        door(r, DOOR_ERROR, e.part, 1);
    }
    else
    {
        read_not_yet(r, "the print of this value");
    }
}

void read_print(Reader *r, const Expr *e)
{
    Scan *s = &r->s;
    Text t = {0};
    static const char name[32] = "out"; // (a name is read 16 bytes at a time)
    uint64_t out;
    scan_name(name, &out);
    if (read_name(r, out))
    {
        read_not_yet(r, "a print to the `out` in sight");
    }
    if (e)
    {
        add_expr(r, &t, *e, 1);
        add(r, &t, "\n", 1);
        flush(r, &t);
        return;
    }
    r->paren++;
    for (uint32_t which = 1; s->kind != ')'; which++)
    {
        if (which > 1)
        {
            add(r, &t, " ", 1);
        }
        Scan after = *s;
        scan_next(&after);
        int alone = after.kind == ',' || after.kind == ')';
        if (!alone)
        {
            flush(r, &t);
        }
        add_expr(r, &t, read_made_expr(r, 0), which);
        if (s->kind != ')')
        {
            read_expect(r, ',');
        }
    }
    r->paren--;
    scan_next(s);
    add(r, &t, "\n", 1);
    flush(r, &t);
}
