// copy.c: a short function goes to where it is called, and a call that is the last thing a function
// does to itself becomes a jump (gate.h). To copy is to read the tape of the other instead of its
// text: each line goes through the same gate, which now knows what was given.
#include "tear/tape/inside.h"

#include <string.h>

int tear_tape_short(const TearTape *t, int self)
{
    if (t->n > COPY_LINES)
    {
        return 0;
    }
    for (uint32_t i = 0; i < t->n; i++)
    {
        switch (t->line[i].op)
        {
        case OP_HEAD: // a loop is longer than its call
        case OP_LANES:
        case OP_AGAIN:
        case OP_SYSCALL:
        case OP_WAIT:
        case OP_FUNC:
            return 0;
        case OP_CALL:
            if (!self)
            {
                return 0;
            }
        }
    }
    return 1;
}

typedef struct
{
    Gate *g;
    const TearTape *t;
    GateVal *map;  // what each of its lines is here
    GateVal *once; // of a variable written once, where it is born: what was written
    uint32_t *area;
    uint32_t var, label; // where its own begin
} Copy;

static GateVal ref_here(const Copy *c, TearRef r)
{
    if (ref_is_var(r))
    {
        uint32_t v = r & ~REF_VAR;
        return c->once[v].kind ? c->once[v] : gate_ref(c->t->var[v].ty, r + c->var);
    }
    if (ref_is_place(r))
    {
        return gate_ref(TY_U64, r & REF_FRAME ? c->area[r & REF_MASK] : r);
    }
    return c->map[r];
}

static GateVal b_here(const Copy *c, const TearLine *d)
{
    return d->imm ? gate_number(d->ty, d->b) : ref_here(c, line_low(d));
}

// A variable of the other that is written once, by its first value, is that value: if the value
// itself is one that does not change while the copy runs.
static int is_once(const Copy *c, const TearLine *d, const uint8_t *sets, GateVal v)
{
    if (!d->cc || sets[d->a] != 1)
    {
        return 0;
    }
    if (v.kind == GATE_NUMBER || !ref_is_var(v.a))
    {
        return 1;
    }
    // A variable of who calls may only be here as a parameter, and nothing in the copy writes it.
    return !d->imm && !ref_is_var(line_low(d)) && c->t->line[line_low(d)].op == OP_PARAM;
}

// The operation of line d once more, of what a and b are here.
static GateVal again_here(Gate *g, const TearLine *d, GateVal a, GateVal b)
{
    if (d->op == OP_ADD && d->imm && !d->b && a.kind == GATE_REF)
    { // a sum of nothing is a number cut to its type, or made whole
        return gate_ref(d->ty, gate_put(g, OP_ADD, d->ty, 0, a.a, 1, 0));
    }
    return gate_made(g, gate_op(g, d->op, d->ty, a, b));
}

static uint32_t copy_compare(Copy *c, uint32_t i) // CMP and the JF or the CSETs after it
{
    Gate *g = c->g;
    const TearLine *d = &c->t->line[i];
    GateVal v = gate_op(g, d[1].cc, d->ty, ref_here(c, d->a), b_here(c, d));
    if (d[1].op == OP_JF)
    {
        gate_jump_false(g, v, d[1].a + c->label);
        return i + 1;
    }
    uint32_t n = 0;
    while (i + 1 + n < c->t->n && d[1 + n].op == OP_CSET)
    {
        n++;
    }
    uint32_t *var = TEAR_TEMP(g->at, uint32_t, n);
    TearRef *to = TEAR_TEMP(g->at, TearRef, n);
    for (uint32_t k = 0; k < n; k++)
    {
        var[k] = (d[1 + k].a & ~REF_VAR) + c->var;
        GateVal x = ref_here(c, line_low(&d[1 + k]));
        if (v.kind != GATE_NUMBER)
        {
            to[k] = gate_as_ref(g, x);
        }
        else if (v.n)
        {
            gate_set(g, var[k], x);
        }
    }
    if (v.kind == GATE_COMPARE)
    {
        gate_choose(g, v, var, to, n);
    }
    return i + n;
}

GateVal gate_copy(Gate *g, const TearTape *t, const GateVal *arg)
{
    Copy c = {g,
              t,
              TEAR_TEMP(g->at, GateVal, t->n),
              TEAR_TEMP(g->at, GateVal, t->nvar + 1),
              TEAR_TEMP(g->at, uint32_t, t->narea + 1),
              g->t.nvar,
              g->t.nlabel};
    uint8_t *sets = TEAR_TEMP(g->at, uint8_t, t->nvar + 1);
    uint32_t rets = 0, given = 0, was = 0, after = 0, out = 0, end = 0;
    GateVal res = t->ret ? gate_number(t->ret, 0) : (GateVal){0};
    if (g->dead)
    {
        return res;
    }
    g->stats.copied++;
    memset(sets, 0, t->nvar + 1);
    for (uint32_t i = 0; i < t->nvar; i++)
    {
        c.once[i].kind = GATE_NOTHING;
        gate_new_var(g, t->var[i].ty);
    }
    for (uint32_t i = 0; i < t->nlabel; i++)
    {
        gate_label(g);
    }
    for (uint32_t i = 0; i < t->narea; i++)
    {
        c.area[i] = gate_area(g, t->area[i]);
    }
    for (uint32_t i = 0; i < t->n; i++)
    {
        const TearLine *d = &t->line[i];
        rets += d->op == OP_RET;
        if (d->op == OP_SET || d->op == OP_CSET)
        {
            uint32_t v = d->a & ~REF_VAR;
            sets[v] = (uint8_t)(sets[v] + (sets[v] < 2));
        }
    }
    int many = rets > 1 || t->line[t->n - 1].op != OP_RET;
    if (many)
    {
        end = gate_label(g);
        out = t->ret ? gate_var(g, t->ret, (GateVal){0}) : 0;
    }
    for (uint32_t i = 0; i < t->n; i++)
    {
        const TearLine *d = &t->line[i];
        if (d->op == OP_LABEL)
        {
            gate_place(g, d->a + c.label);
            continue;
        }
        if (g->dead)
        {
            continue;
        }
        switch (d->op)
        {
        case OP_SITE: // the line above says if it stays
            break;
        case OP_VAR:
            g->t.var[d->a + c.var].born = g->t.n;
            gate_raw(g, (TearLine){.op = OP_VAR, .a = d->a + c.var});
            break;
        case OP_PARAM:
            c.map[i] = gate_whole(g, arg[d->a]);
            break;
        case OP_CONST:
            c.map[i] = gate_number(d->ty, d->b);
            break;
        case OP_SET:
        {
            GateVal v = b_here(&c, d);
            if (is_once(&c, d, sets, v))
            {
                c.once[d->a] = gate_whole(g, v);
                c.once[d->a].ty = t->var[d->a].ty;
                break;
            }
            gate_write(g, d->a + c.var, v, d->cc);
            break;
        }
        case OP_LOAD:
            c.map[i] = gate_load(g, d->ty, ref_here(&c, d->a), (int32_t)d->b);
            break;
        case OP_STORE:
            gate_store(g, d->ty, ref_here(&c, d->a), (int32_t)line_high(d),
                       d->imm ? gate_number(d->ty, (int32_t)line_low(d))
                              : ref_here(&c, line_low(d)));
            break;
        case OP_LOADX:
            c.map[i] = gate_load_at(g, d->ty, ref_here(&c, line_low(d)).a, ref_here(&c, d->a));
            break;
        case OP_STOREX:
            gate_store_at(g, d->ty, ref_here(&c, line_high(d)).a, ref_here(&c, d->a),
                          d->imm ? gate_number(d->ty, (int32_t)line_low(d))
                                 : ref_here(&c, line_low(d)));
            break;
        case OP_ADDR:
            c.map[i] = gate_address(g, ref_here(&c, d->a).a, (int32_t)d->b);
            break;
        case OP_ZERO:
            gate_zero(g, ref_here(&c, d->a).a);
            break;
        case OP_TEXT:
            c.map[i] = gate_text(g, t->text + d->a, (uint32_t)d->b);
            break;
        case OP_BOUND:
            gate_bound_by(g, ref_here(&c, d->a),
                          d->imm ? gate_number(TY_U64, d->b) : ref_here(&c, line_low(d)),
                          (GateSite){d[1].a, line_low(&d[1]), (int32_t)line_high(&d[1])});
            break;
        case OP_CMP:
            i = copy_compare(&c, i);
            break;
        case OP_JUMP:
            gate_jump(g, d->a + c.label);
            break;
        case OP_ARG:
        {
            uint32_t n = 0;
            while (d[n].op == OP_ARG)
            {
                n++;
            }
            GateVal *v = TEAR_TEMP(g->at, GateVal, n);
            for (uint32_t k = 0; k < n; k++)
            {
                v[k] = b_here(&c, &d[k]);
            }
            i += n;
            c.map[i] = gate_call(g, d[n].ty, (uint64_t)d[n].b, v, n);
            break;
        }
        case OP_CALL:
            c.map[i] = gate_call(g, d->ty, (uint64_t)d->b, NULL, 0);
            break;
        case OP_RET:
            if (t->ret)
            {
                res = b_here(&c, d);
                res.ty = t->ret; // (`return u64(a)` is a itself, with another name for its type)
            }
            if (!many)
            {
                break;
            }
            was = given++ ? was : g->t.n;
            if (t->ret)
            {
                gate_set(g, out, res);
            }
            if (i + 1 < t->n)
            {
                gate_jump(g, end);
            }
            after = given == 1 ? g->t.n : after;
            break;
        case OP_DIV:
        {
            GateSite site = {0};
            if (!d->cc)
            {
                site = (GateSite){d[1].a, line_low(&d[1]), (int32_t)line_high(&d[1])};
            }
            GateVal b = b_here(&c, d);
            uint32_t n = g->t.n;
            c.map[i] = gate_div(g, d->ty, ref_here(&c, d->a), b, site);
            if (d->cc && g->t.n > n && g->t.line[g->t.n - 1].op == OP_SITE)
            {
                g->t.n--; // it was known there that it does not stop
                g->t.line[g->t.n - 1].cc = d->cc;
            }
            break;
        }
        default:
            c.map[i] = again_here(g, d, ref_here(&c, d->a), b_here(&c, d));
        }
    }
    if (given == 1 && t->ret && g->t.n == after)
    { // with what is known here there is one way out, and it is the last thing written
        g->t.n = was;
        g->dead = 0;
        return res;
    }
    if (many)
    {
        gate_place(g, end);
        res = t->ret ? gate_get(g, out) : res;
    }
    return res;
}

// ---- the last call of a function to itself ------------------------------------------------------

static int harmless(const TearLine *d) // it may be made even when nobody asked
{
    return (d->op < OP_PURE && d->op != OP_DIV) || d->op == OP_CONST;
}

// `if c { return f(a, b) } return f(d, e)`: one way back, and each parameter chosen. The way that
// is taken in such a function is what the numbers say: the processor guesses it wrong, and a choice
// costs less than a wrong guess.
static void choose_way(Gate *g, uint32_t last)
{
    TearTape *t = &g->t;
    uint32_t np = t->params, l, j;
    if (last < np + 1)
    {
        return;
    }
    for (l = last - np; l-- && harmless(&t->line[l]);)
    {
    }
    if (l == UINT32_MAX || t->line[l].op != OP_LABEL || l < np + 3 || t->line[l - 1].op != OP_AGAIN)
    {
        return;
    }
    for (j = l - 1 - np; j-- && harmless(&t->line[j]);)
    {
    }
    if (j == UINT32_MAX || !j || t->line[j].op != OP_JF || t->line[j].a != t->line[l].a ||
        t->line[j - 1].op != OP_CMP || l - 1 - np - j + last - np - l > 8)
    {
        return;
    }
    for (uint32_t i = 0; i < j; i++)
    {
        const TearLine *d = &t->line[i];
        if ((d->op == OP_JF || d->op == OP_JUMP) && d->a == t->line[l].a)
        {
            return;
        }
    }
    uint32_t from = j - 1, n = t->n - from, begin = from, chosen = 0;
    TearLine *was = TEAR_TEMP(g->at, TearLine, n);
    GateVal *map = TEAR_TEMP(g->at, GateVal, n), *one = TEAR_TEMP(g->at, GateVal, np + 1),
            *two = TEAR_TEMP(g->at, GateVal, np + 1);
    uint32_t *var = TEAR_TEMP(g->at, uint32_t, np + 1), *which = TEAR_TEMP(g->at, uint32_t, np + 1);
    TearRef *to = TEAR_TEMP(g->at, TearRef, np + 1);
    memcpy(was, t->line + from, n * sizeof *was);
    while (begin)
    {
        int op = t->line[begin - 1].op;
        if (op == OP_LABEL || op == OP_TOP || op == OP_HEAD || op == OP_BACK)
        {
            break;
        }
        begin--;
    }
    t->n = from;
    g->barrier = begin;
    g->dead = 0;
#define WAS(r, type) (ref_is_var(r) || (r) < from ? gate_ref(type, r) : map[(r) - from])
    uint32_t arg = 0;
    for (uint32_t i = 2; i < n; i++)
    {
        const TearLine *d = &was[i];
        if (d->op == OP_LABEL || d->op == OP_AGAIN)
        {
            arg = 0;
            continue;
        }
        GateVal b = d->imm ? gate_number(d->ty, d->b) : WAS(line_low(d), d->ty);
        if (d->op == OP_ARG)
        {
            (i < l - from ? one : two)[arg++] = b;
        }
        else
        {
            map[i] = d->op == OP_CONST ? gate_number(d->ty, d->b)
                                       : again_here(g, d, WAS(d->a, d->ty), b);
        }
    }
#undef WAS
    for (uint32_t i = 0; i < np; i++)
    {
        int ty = t->line[i].ty;
        one[i].ty = two[i].ty = (uint8_t)ty;
        if (one[i].kind != two[i].kind || one[i].a != two[i].a || one[i].n != two[i].n)
        {
            var[chosen] = gate_var(g, ty, two[i]);
            which[chosen++] = i;
        }
    }
    for (uint32_t i = 0; i < chosen; i++)
    {
        to[i] = gate_as_ref(g, one[which[i]]);
        two[which[i]] = gate_get(g, var[i]);
    }
    if (chosen)
    {
        const TearLine *cmp = &was[0];
        gate_choose(g, (GateVal){GATE_COMPARE, cmp->ty, was[1].cc, cmp->imm, cmp->a, cmp->b}, var,
                    to, chosen);
    }
    for (uint32_t i = 0; i < np; i++)
    {
        if (two[i].kind == GATE_NUMBER && !fits32(two[i].n))
        {
            two[i] = gate_ref(two[i].ty, gate_as_ref(g, two[i]));
        }
    }
    for (uint32_t i = 0; i < np; i++)
    {
        int imm = two[i].kind == GATE_NUMBER;
        gate_put(g, OP_ARG, two[i].ty, 0, 0, imm, imm ? two[i].n : (int64_t)two[i].a);
    }
    gate_raw(g, (TearLine){.op = OP_AGAIN, .a = np});
    g->dead = 1;
}

int gate_again(Gate *g, GateVal v, uint64_t self)
{
    TearTape *t = &g->t;
    uint32_t last = t->n - 1;
    if ((g->without & GATE_NO_AGAIN) || g->dead || g->depth || v.kind != GATE_REF || v.a != last ||
        t->line[last].op != OP_CALL || (uint64_t)t->line[last].b != self || t->escapes ||
        t->line[last].a != t->params)
    {
        return 0;
    }
    t->n--;
    t->ncall--;
    g->last_call = t->ncall ? t->call[t->ncall - 1] : 0;
    gate_raw(g, (TearLine){.op = OP_AGAIN, .a = t->params});
    t->again = 1;
    g->dead = 1;
    choose_way(g, last);
    return 1;
}
