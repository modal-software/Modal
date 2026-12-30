// tape.c: the tape, the gate, the backward and the finish, without any language. Programs are
// drawn: functions that count, loop, choose, stop, call each other and write memory. Each is
// written through the gate in many ways (with what makes the code better, without it, with some of
// it), and each way is run by the walker and by the processor. All must give the same: what each
// call gives, where it stops, and what it left in memory.
//
//   tape [FROM [TO]]     programs FROM to TO - 1
//   tape show SEED WAY   the tapes of one
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/finish/finish.h"
#include "tear/tape/gate.h"
#include "tear/tape/walk.h"

#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

enum
{
    FUNCTIONS = 9, // the last two: the one that calls the others, and the one that reads memory
    DOOR = FUNCTIONS - 2,
    READS = FUNCTIONS - 1,
    DRAWN = FUNCTIONS - 2,
    PARAMS = 10,
    DATA = 7, // pieces
    TABLE = DATA,
    NAMES, // the table of functions
    ALL_DATA,
    CALLS = 10,
    SPOIL = 1000, // who + SPOIL: the same function, and after it no register is what it was
    LINES = 300000,
};

typedef struct
{
    uint64_t s;
} Rng;

static uint32_t draw(Rng *r, uint32_t n) // 0..n-1
{
    r->s += 0x9e3779b97f4a7c15u;
    uint64_t z = r->s;
    z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9u;
    z = (z ^ z >> 27) * 0x94d049bb133111ebu;
    return (uint32_t)((z ^ z >> 31) >> 32) % n;
}

typedef struct
{
    uint8_t ty[PARAMS], ret;
    uint32_t n;
    int waits, again; // who calls it calls it by WAIT; it calls itself (the first counts down)
} Head;

typedef struct
{
    uint64_t seed;
    uint32_t without;
    int plain;
    Head fn[FUNCTIONS];
    uint8_t data_ty[DATA];
    uint32_t count[DATA];
    TearData data[ALL_DATA];
} Program;

static const uint8_t numbers[] = {TY_U8, TY_U16, TY_U32, TY_U64, TY_I8, TY_I16, TY_I32, TY_I64};

// ---- drawing a program --------------------------------------------------------------------------

typedef struct
{
    Gate *g;
    const Program *p;
    Rng r;
    uint32_t self;
    struct
    {
        uint32_t var;
        uint8_t ty, fixed;
    } var[40];
    uint32_t nvar;
    struct
    {
        TearRef place;
        uint32_t count;
        uint8_t ty;
    } arr[DATA + 4];
    uint32_t narr, left, site, inside; // left: how many statements more
} Gen;

static GateVal expr(Gen *g, int ty, int deep);

static GateSite site(Gen *g, uint32_t why)
{
    g->site++;
    return (GateSite){why, g->self * 1000 + g->site, (int32_t)g->site * 3};
}

static int64_t any_number(Gen *g, int ty)
{
    static const int64_t some[] = {0,
                                   1,
                                   -1,
                                   2,
                                   3,
                                   5,
                                   7,
                                   8,
                                   9,
                                   16,
                                   100,
                                   127,
                                   128,
                                   255,
                                   256,
                                   32767,
                                   65535,
                                   65536,
                                   INT32_MAX,
                                   INT32_MIN,
                                   0xffffffffll,
                                   0x80000000ll,
                                   INT64_MAX,
                                   INT64_MIN,
                                   0x123456789abll};
    uint64_t n = (uint64_t)some[draw(&g->r, sizeof some / sizeof *some)];
    return tear_fit(ty, (int64_t)(n + (draw(&g->r, 4) == 0)));
}

static GateVal some_index(Gen *g, uint32_t count)
{
    if (draw(&g->r, 3) == 0)
    {
        return gate_number(TY_U64, draw(&g->r, count));
    }
    GateVal i = gate_to(g->g, TY_U64, expr(g, draw(&g->r, 2) ? TY_U8 : TY_U64, 1));
    if (draw(&g->r, 12)) // (mostly inside)
    {
        i = gate_op(g->g, OP_SHR, TY_U64, i, gate_number(TY_U64, 62));
    }
    gate_bound(g->g, i, count, site(g, 2));
    return i;
}

static GateVal call_of(Gen *g, uint32_t f, int64_t first)
{
    const Head *h = &g->p->fn[f];
    GateVal v[PARAMS];
    for (uint32_t i = 0; i < h->n; i++)
    {
        v[i] = i == 0 && first >= 0 ? gate_number(h->ty[0], first) : expr(g, h->ty[i], 1);
    }
    gate_keep_all(g->g);
    return h->waits ? gate_wait(g->g, h->ret, f + SPOIL, v, h->n)
                    : gate_call(g->g, h->ret, f, v, h->n);
}

static GateVal comparison(Gen *g, int deep)
{
    int ty = numbers[draw(&g->r, 8)], op = OP_EQ + (int)draw(&g->r, 6);
    GateVal a = expr(g, ty, deep);
    return gate_op(g->g, op, ty, a, expr(g, ty, deep));
}

static GateVal expr(Gen *g, int ty, int deep)
{
    uint32_t n = draw(&g->r, deep > 0 ? 14 : 5);
    if (n < 3 && g->nvar)
    {
        uint32_t v = draw(&g->r, g->nvar);
        for (uint32_t i = 0; i < g->nvar && n; i++) // (one of this type, if there is)
        {
            uint32_t k = (v + i) % g->nvar;
            v = g->var[k].ty == ty ? k : v;
            n = g->var[k].ty == ty ? 0 : n;
        }
        return gate_to(g->g, ty, gate_get(g->g, g->var[v].var));
    }
    if (n < 5)
    {
        return gate_number(ty, any_number(g, ty));
    }
    if (ty == TY_BOOL)
    {
        GateVal c = comparison(g, deep - 1);
        return draw(&g->r, 3) ? c : gate_not(g->g, c);
    }
    if (n < 10)
    {
        static const uint8_t ops[] = {OP_ADD, OP_ADD, OP_SUB, OP_MUL, OP_SHL, OP_SHR};
        int op = ops[draw(&g->r, 6)];
        GateVal a = expr(g, ty, deep - 1);
        GateVal b = op == OP_SHL || op == OP_SHR
                        ? gate_number(ty, draw(&g->r, (uint32_t)tear_bits[ty]))
                        : expr(g, ty, deep - 1);
        return op == OP_SHR && tear_signed[ty] ? a : gate_op(g->g, op, ty, a, b);
    }
    if (n < 11)
    {
        GateVal a = expr(g, ty, deep - 1), b = expr(g, ty, deep - 1);
        return gate_div(g->g, ty, a, b, site(g, 1));
    }
    if (n < 13)
    {
        uint32_t a = draw(&g->r, g->narr);
        GateVal i = some_index(g, g->arr[a].count);
        return gate_to(g->g, ty, gate_load_at(g->g, g->arr[a].ty, g->arr[a].place, i));
    }
    if (g->self && g->self < DRAWN && draw(&g->r, 2))
    {
        uint32_t f = draw(&g->r, g->self);
        if (g->p->fn[f].waits <= g->p->fn[g->self].waits)
        {
            return gate_to(g->g, ty,
                           call_of(g, f, g->p->fn[f].again ? (int64_t)draw(&g->r, 9) : -1));
        }
    }
    return gate_to(g->g, ty, expr(g, numbers[draw(&g->r, 8)], deep - 1));
}

static void new_var(Gen *g, uint32_t var, int ty, int fixed)
{
    if (g->nvar < 40)
    {
        g->var[g->nvar].var = var;
        g->var[g->nvar].ty = (uint8_t)ty;
        g->var[g->nvar++].fixed = (uint8_t)fixed;
    }
}

typedef struct
{
    int ty, op;
    int64_t k;
} Item;

static GateVal item(void *ctx, Gate *g, const void *how, GateVal x)
{
    (void)ctx;
    const Item *m = how;
    return gate_op(g, OP_ADD, m->ty,
                   gate_op(g, m->op, m->ty, gate_to(g, m->ty, x), gate_number(m->ty, m->k)),
                   gate_number(m->ty, 1));
}

static void statement(Gen *g);

static void block(Gen *g, uint32_t most)
{
    uint32_t nvar = g->nvar;
    for (uint32_t n = 1 + draw(&g->r, most); n-- && g->left;)
    {
        statement(g);
    }
    g->nvar = nvar;
}

// The loops that lanes.c looks for, and those that look like them.
static void over_array(Gen *g)
{
    Gate *t = g->g;
    uint32_t a = draw(&g->r, g->narr), b = draw(&g->r, g->narr);
    uint32_t most = g->arr[a].count < g->arr[b].count ? g->arr[a].count : g->arr[b].count;
    uint32_t from = draw(&g->r, 3), to = most - 1 - draw(&g->r, 2);
    int ty = g->arr[a].ty, sum_ty = draw(&g->r, 2) ? TY_U64 : ty, how = (int)draw(&g->r, 4);
    if (most < 4)
    {
        return;
    }
    GateVal x0 = expr(g, ty, 1);
    uint32_t keep = gate_var(t, ty, x0), sum = gate_var(t, sum_ty, gate_number(sum_ty, 5)), out = 0;
    GateCount c;
    gate_keep_all(t);
    gate_count(t, &c, TY_U64, gate_number(TY_U64, from), gate_number(TY_U64, to));
    GateVal i = gate_get(t, c.var);
    gate_bound(t, i, g->arr[a].count, site(g, 2));
    GateVal x = gate_load_at(t, ty, g->arr[a].place, i);
    if (how & 1)
    {
        out = gate_label(t);
        GateVal with = draw(&g->r, 2) ? gate_get(t, keep) : gate_number(ty, any_number(g, ty));
        gate_jump_false(t, gate_op(t, OP_EQ + (int)draw(&g->r, 6), ty, x, with), out);
    }
    GateVal y = x;
    for (uint32_t n = draw(&g->r, 3); n--;)
    {
        static const uint8_t ops[] = {OP_ADD, OP_SUB, OP_MUL, OP_SHL, OP_SHR};
        int op = ops[draw(&g->r, 5)];
        GateVal z = op >= OP_SHL ? gate_number(ty, 1 + draw(&g->r, 7))
                    : draw(&g->r, 2)
                        ? gate_get(t, keep)
                        : gate_number(ty, draw(&g->r, 2) ? any_number(g, ty) : 3 + draw(&g->r, 9));
        if (g->arr[b].ty == ty && op < OP_SHL && draw(&g->r, 3) == 0)
        {
            gate_bound(t, i, g->arr[b].count, site(g, 2));
            z = gate_load_at(t, ty, g->arr[b].place, i);
        }
        y = op == OP_SHR && tear_signed[ty] ? y : gate_op(t, op, ty, y, z);
    }
    if (how < 2)
    {
        GateVal more =
            draw(&g->r, 4) ? gate_to(t, sum_ty, y) : gate_number(sum_ty, any_number(g, sum_ty));
        gate_set(t, sum,
                 gate_op(t, draw(&g->r, 4) ? OP_ADD : OP_SUB, sum_ty, gate_get(t, sum), more));
    }
    else
    {
        gate_bound(t, i, g->arr[b].count, site(g, 2));
        gate_store_at(t, g->arr[b].ty, g->arr[b].place, i, gate_to(t, g->arr[b].ty, y));
    }
    if (how & 1)
    {
        gate_place(t, out);
    }
    gate_count_end(t, &c);
    new_var(g, sum, sum_ty, 0);
}

static void promises(Gen *g)
{
    Gate *t = g->g;
    uint32_t a = draw(&g->r, g->narr);
    GateArray x = {g->arr[a].place, 0, g->arr[a].count, g->arr[a].ty};
    for (uint32_t n = 1 + draw(&g->r, 3); n--;)
    {
        Item *m = TEAR_TEMP(t->at, Item, 1);
        *m = (Item){numbers[draw(&g->r, 8)], draw(&g->r, 2) ? OP_MUL : OP_ADD,
                    (int64_t)draw(&g->r, 100)};
        GateArray y = gate_promise(t, x, m->ty, item, m, 0, draw(&g->r, 6) == 0);
        if (draw(&g->r, 3))
        {
            gate_taken(t, x);
        }
        x = y;
    }
    uint32_t sum = gate_var(t, TY_U64, gate_number(TY_U64, 0));
    if (draw(&g->r, 3) == 0)
    {
        x = gate_kept(t, x);
    }
    else
    {
        gate_taken(t, x);
    }
    GateCount c;
    gate_count(t, &c, TY_U64, gate_number(TY_U64, 0), gate_number(TY_U64, x.count - 1));
    GateVal v = gate_to(t, TY_U64, gate_element(t, &x, gate_get(t, c.var)));
    gate_set(t, sum, gate_op(t, OP_ADD, TY_U64, gate_get(t, sum), v));
    gate_count_end(t, &c);
    new_var(g, sum, TY_U64, 0);
    gate_keep_all(t);
}

static void loop(Gen *g)
{
    Gate *t = g->g;
    g->inside++;
    if (draw(&g->r, 2))
    {
        int ty = numbers[draw(&g->r, 8)];
        GateVal from = gate_number(ty, draw(&g->r, 3));
        GateVal to = gate_number(ty, draw(&g->r, 12));
        if (draw(&g->r, 3) == 0)
        {
            to =
                gate_to(t, ty, gate_op(t, OP_SHR, TY_U8, expr(g, TY_U8, 1), gate_number(TY_U8, 5)));
        }
        if (draw(&g->r, 5) == 0) // up to the very last number of the type
        {
            from = gate_number(
                ty, tear_fit(ty, (tear_signed[ty] ? INT64_MAX >> (64 - tear_bits[ty]) : -1)) - 3);
            to = gate_number(ty, from.n + 3);
        }
        GateCount c;
        gate_count(t, &c, ty, from, to);
        uint32_t nvar = g->nvar;
        new_var(g, c.var, ty, 1);
        block(g, 4);
        g->nvar = nvar;
        gate_count_end(t, &c);
    }
    else
    {
        uint32_t k = gate_var(t, TY_U32, gate_number(TY_U32, 0)), out = gate_label(t);
        GateWhile c;
        gate_while(t, &c);
        GateVal less =
            gate_op(t, OP_LT, TY_U32, gate_get(t, k), gate_number(TY_U32, 1 + draw(&g->r, 9)));
        gate_jump_false(t, less, out);
        if (draw(&g->r, 2))
        {
            gate_jump_false(t, comparison(g, 1), out);
        }
        gate_while_body(t, &c, out);
        uint32_t nvar = g->nvar;
        new_var(g, k, TY_U32, 1);
        gate_set(t, k, gate_op(t, OP_ADD, TY_U32, gate_get(t, k), gate_number(TY_U32, 1)));
        block(g, 4);
        g->nvar = nvar;
        gate_while_end(t, &c);
    }
    g->inside--;
}

static void statement(Gen *g)
{
    Gate *t = g->g;
    uint32_t n = draw(&g->r, 20);
    g->left--;
    if (n < 4)
    {
        int ty = draw(&g->r, 9) ? numbers[draw(&g->r, 8)] : TY_BOOL;
        GateVal v = expr(g, ty, 2);
        new_var(g, gate_var(t, ty, v), ty, 0);
    }
    else if (n < 9)
    {
        uint32_t v = g->nvar ? draw(&g->r, g->nvar) : 0;
        if (g->nvar && !g->var[v].fixed)
        {
            gate_set(t, g->var[v].var, expr(g, g->var[v].ty, 3));
        }
    }
    else if (n < 12)
    {
        uint32_t no = gate_label(t), out = gate_label(t);
        int other = (int)draw(&g->r, 2);
        gate_jump_false(t, expr(g, TY_BOOL, 2), no);
        block(g, 3);
        if (g->inside < 3 && draw(&g->r, 8) == 0)
        {
            gate_return(t, expr(g, g->p->fn[g->self].ret, 1));
        }
        if (other)
        {
            gate_jump(t, out);
        }
        gate_place(t, no);
        if (other)
        {
            block(g, 3);
            gate_place(t, out);
        }
    }
    else if (n < 14)
    {
        loop(g);
    }
    else if (n < 16)
    {
        uint32_t a = draw(&g->r, g->narr);
        GateVal i = some_index(g, g->arr[a].count);
        GateVal v = expr(g, g->arr[a].ty, 2);
        gate_store_at(t, g->arr[a].ty, g->arr[a].place, i, v);
    }
    else if (n < 17) // by an address
    {
        uint32_t a = draw(&g->r, g->narr);
        int ty = g->arr[a].ty, size = tear_bits[ty] / 8;
        int32_t up = (int32_t)draw(&g->r, g->arr[a].count) * size;
        GateVal p = gate_address(t, g->arr[a].place, up);
        GateVal v = expr(g, ty, 1);
        gate_store(t, ty, p, 0, v);
        GateVal r = gate_load(t, ty, p, up ? -size : 0);
        new_var(g, gate_var(t, ty, r), ty, 0);
    }
    else if (n < 19)
    {
        over_array(g);
    }
    else
    {
        promises(g);
    }
}

static void write_drawn(Gen *g)
{
    const Head *h = &g->p->fn[g->self];
    Gate *t = g->g;
    for (uint32_t i = 0; i < h->n; i++)
    {
        GateVal v = gate_param(t, h->ty[i]);
        if (draw(&g->r, 6)) // (some are never read)
        {
            new_var(g, v.a, h->ty[i], 1);
            g->var[g->nvar - 1].fixed = 2;
        }
    }
    for (uint32_t i = 0; i < g->nvar; i++) // the language reads a parameter as any other name
    {
        g->var[i].var = gate_var(t, g->var[i].ty, gate_ref(g->var[i].ty, g->var[i].var));
        g->var[i].fixed = 0;
    }
    for (uint32_t i = draw(&g->r, 3); i--;)
    {
        uint32_t a = g->narr++;
        g->arr[a].ty = numbers[draw(&g->r, 8)];
        g->arr[a].count = 1 + draw(&g->r, draw(&g->r, 3) ? 12 : 90);
        g->arr[a].place = gate_area(t, g->arr[a].count * tear_bits[g->arr[a].ty] / 8);
        gate_zero(t, g->arr[a].place);
    }
    g->left = 3 + draw(&g->r, 14);
    if (draw(&g->r, 3) == 0) // something short
    {
        g->left = draw(&g->r, 3);
    }
    if (h->again)
    {
        uint32_t go = gate_label(t);
        GateVal p0 = gate_ref(TY_U8, 0);
        gate_jump_false(t, gate_op(t, OP_LT, TY_U8, p0, gate_number(TY_U8, 1)), go);
        gate_return(t, expr(g, h->ret, 1));
        gate_place(t, go);
    }
    while (g->left)
    {
        statement(g);
    }
    for (int way = h->again && draw(&g->r, 2) ? 2 : 1; way--;)
    {
        uint32_t no = gate_label(t);
        if (way)
        {
            gate_jump_false(t, comparison(g, 1), no);
        }
        if (h->again)
        {
            GateVal v[PARAMS];
            v[0] = gate_op(t, OP_SUB, TY_U8, gate_ref(TY_U8, 0), gate_number(TY_U8, 1));
            for (uint32_t i = 1; i < h->n; i++)
            {
                v[i] = expr(g, h->ty[i], 1);
            }
            GateVal r = gate_call(t, h->ret, g->self, v, h->n);
            if (!gate_again(t, r, g->self))
            {
                gate_return(t, r);
            }
        }
        else
        {
            GateVal v = expr(g, h->ret, 2);
            gate_return(t, v);
        }
        gate_place(t, no);
    }
}

static void write_door(Gen *g) // (which, ten more): it calls that one with those
{
    Gate *t = g->g;
    GateVal in[PARAMS + 1];
    for (uint32_t i = 0; i <= PARAMS; i++)
    {
        in[i] = gate_param(t, TY_I64);
    }
    for (uint32_t f = 0; f < FUNCTIONS; f++)
    {
        const Head *h = &g->p->fn[f];
        uint32_t no = gate_label(t);
        GateVal v[PARAMS];
        if (f == DOOR)
        {
            continue;
        }
        gate_jump_false(t, gate_op(t, OP_EQ, TY_I64, in[0], gate_number(TY_I64, f)), no);
        for (uint32_t i = 0; i < h->n; i++)
        {
            v[i] = gate_to(t, h->ty[i], in[i + 1]);
        }
        gate_return(t, h->waits ? gate_wait(t, h->ret, f + SPOIL, v, h->n)
                                : gate_call(t, h->ret, f, v, h->n));
        gate_place(t, no);
    }
    gate_return(t, gate_number(TY_I64, 0));
}

static void write_reads(Gen *g) // a number made of all that is in memory
{
    Gate *t = g->g;
    uint32_t sum = gate_var(t, TY_U64, gate_number(TY_U64, 17));
    for (uint32_t a = 0; a < DATA; a++)
    {
        GateCount c;
        gate_count(t, &c, TY_U64, gate_number(TY_U64, 0), gate_number(TY_U64, g->p->count[a] - 1));
        GateVal x = gate_load_at(t, g->p->data_ty[a], REF_DATA | a, gate_get(t, c.var));
        GateVal m = gate_op(t, OP_MUL, TY_U64, gate_get(t, sum), gate_number(TY_U64, 31));
        gate_set(t, sum, gate_op(t, OP_ADD, TY_U64, m, gate_to(t, TY_U64, x)));
        gate_count_end(t, &c);
    }
    gate_return(t, gate_get(t, sum));
}

static void draw_program(Program *p, uint64_t seed)
{
    Rng r = {seed * 977 + 5};
    static uint8_t bytes[DATA][8 * 128];
    memset(p, 0, sizeof *p);
    p->seed = seed;
    for (uint32_t f = 0; f < DRAWN; f++)
    {
        Head *h = &p->fn[f];
        h->again = draw(&r, 4) == 0;
        h->waits = !h->again && f > 2 && draw(&r, 3) == 0;
        h->n = draw(&r, draw(&r, 3) ? 4 : PARAMS + 1);
        h->n = h->again && !h->n ? 1 : h->waits && h->n > 6 ? 6 : h->n;
        h->ret = numbers[draw(&r, 8)];
        for (uint32_t i = 0; i < h->n; i++)
        {
            h->ty[i] = numbers[draw(&r, 8)];
        }
        h->ty[0] = h->again ? TY_U8 : h->ty[0];
    }
    p->fn[DOOR] = (Head){.n = PARAMS + 1, .ret = TY_I64};
    p->fn[READS] = (Head){.ret = TY_U64};
    for (uint32_t i = 0; i < DATA; i++)
    {
        p->data_ty[i] = i < 3 ? TY_U32 : i == 3 ? TY_I32 : numbers[draw(&r, 8)];
        p->count[i] = i == 6 ? 1 : 5 + draw(&r, 60);
        uint32_t size = p->count[i] * tear_bits[p->data_ty[i]] / 8;
        for (uint32_t k = 0; k < size; k++)
        {
            bytes[i][k] = (uint8_t)(draw(&r, 3) ? draw(&r, 256) : 0);
        }
        int zero = i % 3 == 2;
        p->data[i] =
            (TearData){zero ? DATA_ZERO : DATA_BYTES, 16, size, zero ? NULL : bytes[i], 0, NULL};
    }
    p->data[TABLE] = (TearData){.kind = DATA_STOPS, .align = 4};
    p->data[NAMES] = (TearData){.kind = DATA_FUNCTIONS, .align = 4};
}

// ---- making it ----------------------------------------------------------------------------------

static const void *make(TearAt *a, TearStrand *s, uint32_t step, int redone)
{
    const Program *p = tear_ctx(a);
    (void)redone;
    if (step)
    {
        return tear_backward(a, tear_ask(a, s, 0), (p->plain ? BACK_PLAIN : 0) | BACK_MARKS);
    }
    Gate g;
    Gen e = {.g = &g, .p = p, .r = {p->seed * 31 + s->number}, .self = s->number};
    gate_open(&g, a, p->without, NULL);
    for (uint32_t i = 0; i < DATA; i++)
    {
        e.arr[e.narr].place = REF_DATA | i;
        e.arr[e.narr].count = p->count[i];
        e.arr[e.narr++].ty = p->data_ty[i];
    }
    if (s->number == DOOR)
    {
        write_door(&e);
    }
    else if (s->number == READS)
    {
        write_reads(&e);
    }
    else
    {
        write_drawn(&e);
    }
    gate_close(&g);
    return tear_tape_keep(a, &g.t);
}

typedef struct
{
    int64_t value;
    uint32_t end, why, place; // WalkEnd; of the stop
    int32_t number;
    uint64_t memory;
} Outcome;

typedef struct
{
    const Program *p;
    const TearStrands *run;
    int64_t arg[CALLS][PARAMS + 1];
    Outcome out[CALLS];
    char *memory[DATA];
} Runs;

static const TearTape *tape_of(void *ctx, uint64_t who)
{
    const Runs *r = ctx;
    return tear_made(tear_strand(r->run, (uint32_t)(who % SPOIL)), 0, NULL);
}

static void *data_of(void *ctx, uint32_t which, int writes)
{
    (void)writes;
    return ((Runs *)ctx)->memory[which];
}

static const void *walk_all(TearAt *a, TearStrand *s, uint32_t step, int redone)
{
    Runs *r = tear_ctx(a);
    (void)s;
    (void)step;
    (void)redone;
    for (uint32_t i = 0; i < DATA; i++)
    {
        r->memory[i] = tear_temp_bytes(a, r->p->data[i].size, 16);
        memset(r->memory[i], 0, r->p->data[i].size);
        if (r->p->data[i].bytes)
        {
            memcpy(r->memory[i], r->p->data[i].bytes, r->p->data[i].size);
        }
    }
    for (uint32_t c = 0; c < CALLS; c++)
    {
        TearWalk w = {.ctx = r, .tape = tape_of, .data = data_of, .lines = LINES, .calls = 2000};
        Outcome *o = &r->out[c];
        memset(o, 0, sizeof *o);
        o->end = tear_walk(a, &w, tape_of(r, DOOR), r->arg[c]);
        if (o->end == WALK_DONE)
        {
            o->value = w.value;
        }
        else if (o->end == WALK_STOPPED)
        {
            o->why = w.line->a;
            o->place = line_low(w.line);
            o->number = (int32_t)line_high(w.line);
        }
        w = (TearWalk){.ctx = r, .tape = tape_of, .data = data_of, .lines = LINES, .calls = 9};
        int64_t none[1] = {0};
        tear_walk(a, &w, tape_of(r, READS), none);
        o->memory = (uint64_t)w.value;
        if (o->end > WALK_STOPPED)
        {
            break;
        }
    }
    return "";
}

// ---- running it ---------------------------------------------------------------------------------

static const TearPiece *piece_of(void *ctx, uint64_t who)
{
    if (who < SPOIL)
    {
        return tear_made(tear_strand(ctx, (uint32_t)who), 1, NULL);
    }
    // sub rsp, 8; call it; add rsp, 8; then every register but rax and rsp becomes junk; ret
    static const uint8_t code[] = {
        0x48, 0x83, 0xec, 8,    0xe8, 0,    0,    0,    0,    0x48, 0x83, 0xc4, 8,    0x48, 0xc7,
        0xc1, 0xad, 0xde, 0xad, 0xde, 0x48, 0x89, 0xca, 0x48, 0x89, 0xcb, 0x48, 0x89, 0xcd, 0x48,
        0x89, 0xce, 0x48, 0x89, 0xcf, 0x49, 0x89, 0xc8, 0x49, 0x89, 0xc9, 0x49, 0x89, 0xca, 0x49,
        0x89, 0xcb, 0x49, 0x89, 0xcc, 0x49, 0x89, 0xcd, 0x49, 0x89, 0xce, 0x49, 0x89, 0xcf, 0xc3};
    static TearHole hole[FUNCTIONS];
    static TearPiece piece[FUNCTIONS];
    uint32_t f = (uint32_t)(who - SPOIL);
    hole[f] = (TearHole){.kind = HOLE_CALL, .at = 5, .who = f};
    piece[f] =
        (TearPiece){.code = code, .size = sizeof code, .hole = &hole[f], .nhole = 1, .stack = 16};
    return &piece[f];
}

static int before(void *ctx, uint64_t a, uint64_t b)
{
    (void)ctx;
    return a < b;
}

static void say(void *ctx, uint64_t who, const TearStop *stop, uint32_t to[4])
{
    (void)ctx;
    to[0] = (uint32_t)who;
    if (stop)
    {
        to[1] = stop->why;
        to[2] = stop->place;
        to[3] = (uint32_t)stop->number;
    }
}

static sigjmp_buf out;
static volatile uint64_t stopped_at;
static volatile int stopped_by;

static void on_signal(int which, siginfo_t *i, void *ctx)
{
    (void)i;
    stopped_at = (uint64_t)((ucontext_t *)ctx)->uc_mcontext.gregs[REG_RIP];
    stopped_by = which;
    siglongjmp(out, 1);
}

// Calls it, and says if a register it had to give back is another.
extern int64_t call_it(void *f, const int64_t *arg, uint64_t *wrong);
__asm__(".text\n.globl call_it\ncall_it:\n"
        "push %rbx; push %rbp; push %r12; push %r13; push %r14; push %r15; push %rdx\n"
        "mov %rdi,%rax; mov %rsi,%r10\n"
        "mov $11,%ebx; mov $12,%ebp; mov $13,%r12d; mov $14,%r13d; mov $15,%r14d; mov $16,%r15d\n"
        "sub $8,%rsp\n"
        "push 80(%r10); push 72(%r10); push 64(%r10); push 56(%r10); push 48(%r10)\n"
        "mov (%r10),%rdi; mov 8(%r10),%rsi; mov 16(%r10),%rdx; mov 24(%r10),%rcx\n"
        "mov 32(%r10),%r8; mov 40(%r10),%r9\n"
        "call *%rax\n"
        "add $48,%rsp; pop %rdx\n"
        "sub $11,%rbx; sub $12,%rbp; sub $13,%r12; sub $14,%r13; sub $15,%r14; sub $16,%r15\n"
        "or %rbx,%rbp; or %rbp,%r12; or %r12,%r13; or %r13,%r14; or %r14,%r15; mov %r15,(%rdx)\n"
        "pop %r15; pop %r14; pop %r13; pop %r12; pop %rbp; pop %rbx; ret\n");

static int wrong; // answers

static const char *run_machine(Runs *r, Tear *t, const Outcome *want)
{
    static char why[200];
    TearParts parts = {.ctx = (void *)r->run,
                       .piece = piece_of,
                       .numbered = FUNCTIONS,
                       .before = before,
                       .say = say,
                       .data = r->p->data,
                       .ndata = ALL_DATA};
    TearReach reach = {0};
    if (!tear_reach(&reach, &parts, DOOR))
    {
        return "a function has no piece";
    }
    reach.data[TABLE] = reach.data[NAMES] = 1;
    TearImage *m = tear_image(t, &parts, &reach, DOOR);
    void *f = m ? tear_image_map(m) : NULL;
    if (!f)
    {
        return "no image";
    }
    why[0] = 0;
    // (nobody but this test asks where the table is: it is the first thing after the headers)
    const TearPlace *table = (const void *)(m->base + 64 + 56 * 3); // NOLINT
    int anywhere = 0; // some function calls by WAIT: the door may give back junk
    for (uint32_t i = 0; i < DRAWN; i++)
    {
        anywhere |= r->p->fn[i].waits;
    }
    for (uint32_t c = 0; c < CALLS && !why[0] && want[c].end <= WALK_STOPPED; c++)
    {
        Outcome o = {0};
        uint64_t spoiled = 0;
        static const int signals[] = {SIGILL, SIGFPE, SIGSEGV, SIGBUS, SIGTRAP};
        struct sigaction act = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_ONSTACK},
                         was[5];
        for (int i = 0; i < 5; i++)
        {
            sigaction(signals[i], &act, &was[i]);
        }
        if (!sigsetjmp(out, 1))
        {
            o.value = call_it(f, r->arg[c], &spoiled);
        }
        else
        {
            uint64_t i = 0;
            while (i < reach.stops && table[i].at != stopped_at)
            {
                i++;
            }
            if (i == reach.stops)
            {
                const TearPlace *f = table + reach.stops;
                while (f[1].at <= stopped_at)
                {
                    f++;
                }
                snprintf(why, sizeof why,
                         "call %u: signal %d in f%u at %lx, that is no place to stop", c,
                         stopped_by, f->say[0], (unsigned long)stopped_at - f->at);
            }
            else
            {
                o.end = WALK_STOPPED;
                o.why = table[i].say[1];
                o.place = table[i].say[2];
                o.number = (int32_t)table[i].say[3];
            }
        }
        if (!why[0])
        {
            int64_t reads[PARAMS + 1] = {READS};
            uint64_t none;
            if (sigsetjmp(out, 1))
            {
                snprintf(why, sizeof why, "call %u: who reads the memory stopped", c);
            }
            else
            {
                o.memory = (uint64_t)call_it(f, reads, &none);
            }
        }
        for (int i = 0; i < 5; i++)
        {
            sigaction(signals[i], &was[i], NULL);
        }
        if (!why[0] && spoiled && !anywhere)
        {
            snprintf(why, sizeof why, "call %u: a register was not given back", c);
        }
        if (!why[0] && memcmp(&o, &want[c], sizeof o))
        {
            snprintf(why, sizeof why,
                     "call %u of f%ld: gave %ld stop %u:%u:%d memory %lx, not %ld %u:%u:%d %lx", c,
                     (long)r->arg[c][0], (long)o.value, o.why, o.place, o.number,
                     (unsigned long)o.memory, (long)want[c].value, want[c].why, want[c].place,
                     want[c].number, (unsigned long)want[c].memory);
        }
    }
    tear_image_unmap(m);
    tear_image_free(m);
    tear_reach_free(&reach);
    return why[0] ? why : NULL;
}

static const uint32_t ways[] = {GATE_PLAIN, 0,    GATE_NO_LANES, GATE_NO_COPY,
                                1000,       1001, GATE_NO_FOLD};
#define WAYS (sizeof ways / sizeof *ways)

static TearStrands *made(Tear *t, Program *p, uint32_t way, int plain)
{
    TearPlan plan = {.steps = 2, .step = make, .ctx = p, .strict = 1};
    Rng r = {p->seed * 7 + way};
    p->without = ways[way] >= 1000 ? draw(&r, 128) : ways[way];
    if (way == 1 && getenv("WITHOUT")) // to find which of them is wrong
    {
        p->without = (uint32_t)atoi(getenv("WITHOUT"));
    }
    p->plain = plain;
    return tear_strands(t, FUNCTIONS, &plan);
}

static uint64_t lines, laned, stops, long_ones;

static void one(Tear *t, uint64_t seed)
{
    static Program p;
    static Runs runs;
    static char text[200];
    Outcome want[CALLS];
    draw_program(&p, seed);
    runs.p = &p;
    Rng r = {seed + 99};
    for (uint32_t c = 0; c < CALLS; c++)
    {
        for (uint32_t i = 0; i <= PARAMS; i++)
        {
            uint64_t x = (uint64_t)draw(&r, 1u << 31) << 33 ^ draw(&r, 1u << 31);
            runs.arg[c][i] = (int64_t)(draw(&r, 2) ? x : draw(&r, 10));
        }
        runs.arg[c][0] = c < DRAWN ? c : draw(&r, DRAWN);
        runs.arg[c][1] = draw(&r, 9);
    }
    for (uint32_t way = 0; way < WAYS * 2; way++)
    {
        const char *what = NULL;
        TearStrands *s = made(t, &p, way / 2, (int)(way & 1));
        uint32_t n;
        const TearReport *bad = tear_reports(s, &n);
        if (n)
        {
            what = bad->what;
        }
        else
        {
            runs.run = s;
            if (!(way & 1))
            {
                TearPlan plan = {.steps = 1, .step = walk_all, .ctx = &runs, .strict = 1};
                tear_strands_free(tear_strands(t, 1, &plan));
                if (!way)
                {
                    memcpy(want, runs.out, sizeof want);
                }
                for (uint32_t c = 0; c < CALLS && !what; c++)
                {
                    if (want[c].end > WALK_STOPPED)
                    {
                        long_ones += !way;
                        break;
                    }
                    stops += want[c].end == WALK_STOPPED && !way;
                    if (runs.out[c].end <= WALK_STOPPED &&
                        memcmp(&runs.out[c], &want[c], sizeof *want))
                    {
                        snprintf(text, sizeof text,
                                 "the walker, call %u of f%ld: %ld stop %u:%u memory %lx, not %ld "
                                 "%u:%u %lx",
                                 c, (long)runs.arg[c][0], (long)runs.out[c].value, runs.out[c].why,
                                 runs.out[c].place, (unsigned long)runs.out[c].memory,
                                 (long)want[c].value, want[c].why, want[c].place,
                                 (unsigned long)want[c].memory);
                        what = text;
                    }
                }
            }
            what = what ? what : run_machine(&runs, t, want);
            for (uint32_t f = 0; f < FUNCTIONS && way == 2; f++)
            {
                const TearTape *q = tear_made(tear_strand(s, f), 0, NULL);
                lines += q->n;
                for (uint32_t i = 0; i < q->n; i++)
                {
                    laned += q->line[i].op == OP_LANES;
                }
            }
        }
        if (what)
        {
            wrong++;
            printf("program %lu, way %u (without %u)%s: %s\n", (unsigned long)seed, way, p.without,
                   way & 1 ? ", the plain backward" : "", what);
            fflush(stdout);
        }
        tear_strands_free(s);
        if (what)
        {
            return;
        }
    }
}

static void show(Tear *t, uint64_t seed, uint32_t way)
{
    static Program p;
    draw_program(&p, seed);
    TearStrands *s = made(t, &p, way / 2, (int)(way & 1));
    for (uint32_t f = 0; f < FUNCTIONS; f++)
    {
        const TearTape *q = tear_made(tear_strand(s, f), 0, NULL);
        const TearPiece *c = tear_made(tear_strand(s, f), 1, NULL);
        printf("---- f%u%s\n", f, p.fn[f].waits ? " waits" : "");
        if (q)
        {
            tear_tape_show(q, stdout);
        }
        char name[32];
        snprintf(name, sizeof name, "f%u.bin", f);
        FILE *o = c ? fopen(name, "wb") : NULL;
        if (o)
        {
            fwrite(c->code, 1, c->size, o);
            fclose(o);
            printf("%s: %u bytes, entered at %u\n", name, c->size, c->begin);
        }
    }
    tear_strands_free(s);
}

int main(int argc, char **argv)
{
    static char alt[1 << 16];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&ss, NULL);
    Tear *t = tear_open(1);
    if (argc > 3 && !strcmp(argv[1], "show"))
    {
        show(t, strtoull(argv[2], NULL, 10), (uint32_t)atoi(argv[3]));
        tear_close(t);
        return 0;
    }
    uint64_t from = argc > 1 ? strtoull(argv[1], NULL, 10) : 0;
    uint64_t to = argc > 2 ? strtoull(argv[2], NULL, 10) : from + 400;
    for (uint64_t i = from; i < to && wrong < 20; i++)
    {
        one(t, i);
    }
    tear_close(t);
    printf("tape: %lu programs, %lu lines, %lu loops of four at once, %lu stops, %lu cut short: %d "
           "wrong\n",
           (unsigned long)(to - from), (unsigned long)lines, (unsigned long)laned,
           (unsigned long)stops, (unsigned long)long_ones, wrong);
    return wrong != 0;
}
