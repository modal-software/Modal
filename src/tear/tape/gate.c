// gate.c: see gate.h. The lines, one at a time: numbers, variables, jumps, memory and calls.
#include "tear/tape/inside.h"

#include <string.h>

#define NEAR 24       // how far above the same line is looked for
#define NEAR_LOADS 24 // ... and the same load

void *gate_grown(TearAt *at, const void *was, size_t used, size_t size)
{
    void *now = tear_temp_bytes(at, size, 16);
    return used ? memcpy(now, was, used) : now;
}

void gate_open(Gate *g, TearAt *at, uint32_t without, void *ctx)
{
    memset(g, 0, sizeof *g);
    g->at = at;
    g->without = without;
    g->ctx = ctx;
}

void gate_claim(Gate *g, TearClaim c)
{
    GATE_ROOM(g, TearClaim, g->claim, g->nclaim, g->claim_cap);
    c.at = g->t.n;
    g->claim[g->nclaim++] = c;
}

// ---- lines --------------------------------------------------------------------------------------

uint32_t gate_raw(Gate *g, TearLine d)
{
    TearTape *t = &g->t;
    if (t->n == g->cap)
    {
        uint32_t cap = g->cap ? g->cap * 2 : 128;
        t->line = gate_grown(g->at, t->line, t->n * sizeof *t->line, cap * sizeof *t->line);
        t->weight = gate_grown(g->at, t->weight, t->n * 4ul, cap * 4ul);
        g->stamp = gate_grown(g->at, g->stamp, t->n * 4ul, cap * 4ul);
        g->cap = cap;
    }
    if (t->n >= REF_FRAME - 1)
    {
        tear_fail(g->at, "a tape of 500 million lines");
    }
    t->weight[t->n] = 0;
    g->stamp[t->n] = 0;
    t->line[t->n] = d;
    return t->n++;
}

// All that is known of what is alive in a loop: a loop that reads something made before it says so
// once, at its end.
void gate_use(Gate *g, TearRef r)
{
    TearTape *t = &g->t;
    if (ref_is_place(r))
    {
        return;
    }
    int var = ref_is_var(r);
    uint32_t k = r & ~REF_VAR, born = gate_born(t, r);
    uint32_t *stamp = var ? &g->var_stamp[k] : &g->stamp[k];
    uint32_t deep = g->depth > 8 ? 8 : g->depth;
    *(var ? &t->var[k].weight : &t->weight[k]) += 1u << (3 * deep);
    if (born < g->last_call && !(*stamp & 1))
    {
        *stamp |= 1;
        t->crossing++;
    }
    if (!g->depth)
    {
        return;
    }
    GateLoop *l = &g->loop[g->depth - 1];
    if (born < l->head && *stamp >> 1 != l->id)
    {
        *stamp = l->id << 1 | (*stamp & 1);
        GATE_ROOM(g, uint32_t, l->keep, l->n, l->cap);
        l->keep[l->n++] = r;
    }
}

uint32_t gate_put(Gate *g, int op, int ty, int cc, uint32_t a, int imm, int64_t b)
{
    TearLine d = {(uint8_t)op, (uint8_t)ty, (uint8_t)imm, (uint8_t)cc, a, b};
    uint32_t *at[3];
    if (g->dead)
    {
        return 0;
    }
    for (int k = 0, n = tear_refs(&d, at); k < n; k++)
    {
        gate_use(g, *at[k]);
    }
    uint32_t i = gate_raw(g, d);
    if (op == OP_CALL || op == OP_SYSCALL || op == OP_WAIT)
    {
        GATE_ROOM(g, uint32_t, g->t.call, g->t.ncall, g->call_cap);
        g->t.call[g->t.ncall++] = i;
        g->last_call = i;
    }
    return i;
}

GateVal gate_number(int ty, int64_t n)
{
    return (GateVal){.kind = GATE_NUMBER, .ty = (uint8_t)ty, .n = n};
}

GateVal gate_ref(int ty, TearRef r)
{
    return (GateVal){.kind = GATE_REF, .ty = (uint8_t)ty, .a = r};
}

TearRef gate_as_ref(Gate *g, GateVal v)
{
    v = gate_made(g, v);
    return v.kind == GATE_REF ? v.a : gate_put(g, OP_CONST, v.ty, 0, 0, 1, v.n);
}

GateVal gate_param(Gate *g, int ty)
{
    return gate_ref(ty, gate_put(g, OP_PARAM, ty, 0, g->t.params++, 1, 0));
}

// ---- operations ---------------------------------------------------------------------------------

// Everything that needs only what is on the tape: numbers, what does nothing, and the same thing
// asked twice. (`safe`: of a DIV, what goes in cc.)
static GateVal op_of(Gate *g, int op, int ty, GateVal a, GateVal b, int safe)
{
    int given = op >= OP_EQ ? TY_BOOL : ty;
    a = gate_made(g, a);
    b = gate_made(g, b);
    if (g->dead)
    {
        return gate_number(given, 0);
    }
    int fold = !(g->without & GATE_NO_FOLD);
    if (fold && a.kind == GATE_NUMBER && b.kind == GATE_NUMBER)
    {
        int64_t r = tear_value(op, ty, a.n, b.n);
        gate_claim(g, (TearClaim){CLAIM_VALUE, (uint8_t)op, (uint8_t)ty, 0, a.n, b.n, r});
        return gate_number(given, r);
    }
    if (fold && a.kind == GATE_NUMBER && !a.n && op == OP_SUB) // 0 - x
    {
        op = OP_MUL;
        a = b;
        b = gate_number(ty, tear_fit(ty, -1));
    }
    if (a.kind == GATE_NUMBER && (tear_commutes[op] || op >= OP_EQ))
    {
        GateVal t = a;
        a = b;
        b = t;
        op = op >= OP_EQ ? tear_flip(op) : op;
    }
    if (b.kind == GATE_NUMBER && op == OP_SUB)
    {
        op = OP_ADD; // (the result is cut to its type anyway)
        b.n = tear_fit(ty, (int64_t)(0 - (uint64_t)b.n));
    }
    if (fold && b.kind == GATE_NUMBER)
    {
        int64_t k = b.n;
        if (a.kind == GATE_REF && !ref_is_var(a.a) && op == OP_ADD && tear_bits[ty] == 64)
        {
            const TearLine *d = &g->t.line[a.a]; // (x + 1) + 2; x is not a variable: it may be
            if (d->op == OP_ADD && d->imm && d->ty == ty && !ref_is_var(d->a)) // another by now
            {
                k = (int64_t)((uint64_t)k + (uint64_t)d->b);
                a = gate_ref(ty, d->a);
            }
        }
        if (k == 0 && (op == OP_ADD || op == OP_SHL || op == OP_SHR))
        {
            return a;
        }
        if (op == OP_MUL)
        {
            if (k == 0 || k == 1)
            {
                return k ? a : gate_number(ty, 0);
            }
            if (log2_of(k) > 0)
            {
                op = OP_SHL;
                k = log2_of(k);
            }
        }
        if (op == OP_DIV)
        {
            if (k == 1)
            {
                return a;
            }
            if (log2_of(k) > 0 && !tear_signed[ty])
            {
                op = OP_SHR;
                k = log2_of(k);
            }
        }
        b.n = k;
    }
    if (fold && b.kind == GATE_NUMBER && !b.n && !tear_signed[ty] && (op == OP_GE || op == OP_LT))
    {
        return gate_number(TY_BOOL, op == OP_GE); // (nothing without a sign is under 0)
    }
    int imm = b.kind == GATE_NUMBER && fits32(b.n);
    if (op == OP_DIV) // the processor divides by a register; a power of two has its own way
    {
        imm = imm && tear_signed[ty] && b.n > 1 && log2_of(b.n) > 0;
    }
    if (op == OP_SHL || op == OP_SHR ? !imm : 0)
    {
        tear_fail(g->at, "a shift by what is not a number");
    }
    TearRef ra = gate_as_ref(g, a);
    int64_t rb = imm ? b.n : (int64_t)gate_as_ref(g, b);
    if (op >= OP_EQ)
    {
        return (GateVal){GATE_COMPARE, (uint8_t)ty, (uint8_t)op, (uint8_t)imm, ra, rb};
    }
    const int vars = ref_is_var(ra) || (!imm && ref_is_var((TearRef)rb));
    uint32_t sure = UINT32_MAX, stop = gate_after(g->barrier, ra);
    stop = imm ? stop : gate_after(stop, (TearRef)rb);
    for (uint32_t i = g->t.n; fold && op != OP_DIV && i > stop && g->t.n - i < NEAR;)
    {
        const TearLine *d = &g->t.line[--i];
        if (gate_sure(g, i, &sure) && d->op == op && d->a == ra && d->b == rb && d->imm == imm &&
            d->ty == ty)
        {
            gate_claim(g, (TearClaim){CLAIM_SAME, (uint8_t)op, (uint8_t)ty, 0, ra, rb, i});
            return gate_ref(ty, i);
        }
        const uint32_t wrote = vars ? tear_writes(d) : UINT32_MAX;
        if (wrote != UINT32_MAX && ((wrote | REF_VAR) == ra || (!imm && (wrote | REF_VAR) == rb)))
        {
            break;
        }
    }
    return gate_ref(ty, gate_put(g, op, ty, op == OP_DIV ? safe : 0, ra, imm, rb));
}

GateVal gate_op(Gate *g, int op, int ty, GateVal a, GateVal b)
{
    return op_of(g, op, ty, a, b, 0);
}

GateVal gate_div(Gate *g, int ty, GateVal a, GateVal b, GateSite by_zero)
{
    b = gate_made(g, b);
    int known = b.kind == GATE_NUMBER && b.n;
    int safe = !known ? 0 : b.n == -1 ? 1 : 2;
    int always = b.kind == GATE_NUMBER && !b.n; // it stops here
    if (always)
    {
        b = gate_ref(ty, gate_as_ref(g, b));
    }
    uint32_t was = g->t.n;
    GateVal v = op_of(g, OP_DIV, ty, a, b, safe);
    if (!g->dead && !known && g->t.n > was)
    {
        gate_raw(g, (TearLine){.op = OP_SITE,
                               .imm = 1,
                               .a = by_zero.why,
                               .b = line_two(by_zero.place, (uint32_t)by_zero.number)});
        g->dead = always;
    }
    return v;
}

GateVal gate_made(Gate *g, GateVal v)
{
    if (v.kind == GATE_COMPARE)
    {
        return gate_ref(TY_BOOL, gate_put(g, v.cc, v.ty, 0, v.a, v.imm, v.n));
    }
    return v;
}

GateVal gate_not(Gate *g, GateVal v)
{
    if (v.kind == GATE_COMPARE)
    {
        v.cc = (uint8_t)tear_negate(v.cc);
        return v;
    }
    return gate_op(g, OP_EQ, TY_BOOL, v, gate_number(TY_BOOL, 0));
}

// A parameter and a variable are whole: who reads 32 bits of one of 8 finds the 8 and nothing
// above them. A line that made one leaves what it likes there, so before it takes their place it is
// asked to be whole: the sum with nothing, of 64 bits, reads all of it.
GateVal gate_whole(Gate *g, GateVal v)
{
    if (v.kind == GATE_REF && !g->dead && !ref_is_var(v.a) && tear_bits[v.ty] < 32 &&
        g->t.line[v.a].op < OP_PURE && g->t.line[v.a].ty != TY_U64)
    {
        v.a = gate_put(g, OP_ADD, TY_U64, 0, v.a, 1, 0);
    }
    return v;
}

GateVal gate_to(Gate *g, int ty, GateVal v)
{
    v = gate_made(g, v);
    if (v.kind == GATE_NUMBER)
    {
        return gate_number(ty, tear_fit(ty, v.n));
    }
    if (v.ty == ty)
    {
        return v;
    }
    if (g->dead)
    {
        return gate_number(ty, 0);
    }
    int line = !ref_is_var(v.a) && g->t.line[v.a].op < OP_PURE;
    int from = tear_bits[v.ty], to = tear_bits[ty];
    if (from < to || (to == 64 && from < 64))
    {
        // The line keeps its own type and is asked to be whole. (One of u32 always is.)
        if (line && v.ty != TY_U32)
        {
            v.a = gate_put(g, OP_ADD, TY_U64, 0, v.a, 1, 0);
        }
        if (to == 64 || !tear_signed[v.ty] || tear_signed[ty])
        {
            v.ty = (uint8_t)ty;
            return v;
        }
    }
    else if (to == 64)
    {
        v.ty = (uint8_t)ty;
        return v;
    }
    return gate_ref(ty, gate_put(g, OP_ADD, ty, 0, v.a, 1, 0));
}

// The most that r can be, as what made it says: a count, and what is asked of one.
static uint64_t most_of(const Gate *g, TearRef r, int deep)
{
    if (ref_is_var(r))
    {
        const TearVar *v = &g->t.var[r & ~REF_VAR];
        return v->bounded ? v->most : UINT64_MAX;
    }
    const TearLine *d = &g->t.line[r];
    if (tear_signed[d->ty])
    {
        return UINT64_MAX;
    }
    const uint64_t all = tear_bits[d->ty] < 64 ? (1ull << tear_bits[d->ty]) - 1 : UINT64_MAX;
    if (!deep || (d->op != OP_ADD && d->op != OP_MUL && d->op != OP_SHL && d->op != OP_SHR &&
                  d->op != OP_DIV))
    {
        return all;
    }
    const uint64_t a = most_of(g, d->a, deep - 1);
    const uint64_t b = d->imm ? (uint64_t)d->b : most_of(g, line_low(d), deep - 1);
    uint64_t most;
    int over = 1;
    switch (d->op)
    {
    case OP_ADD:
        over = __builtin_add_overflow(a, b, &most);
        break;
    case OP_MUL:
        over = __builtin_mul_overflow(a, b, &most);
        break;
    case OP_SHL:
        over = !d->imm || __builtin_mul_overflow(a, 1ull << b, &most);
        break;
    case OP_SHR:
        return d->imm ? a >> b : a;
    case OP_DIV:
        return d->imm && b ? a / b : a;
    }
    return over || most > all ? all : most;
}

// Was the same index held to the same count just before?
static int known_bound(Gate *g, int ty, TearRef i, int imm, int64_t count)
{
    uint32_t sure = UINT32_MAX;
    const uint32_t stop = gate_after(g->barrier, i);
    for (uint32_t k = g->t.n; k > stop && g->t.n - k < NEAR && !(g->without & GATE_NO_FOLD);)
    {
        const TearLine *d = &g->t.line[--k];
        const uint32_t wrote = tear_writes(d);
        if (gate_sure(g, k, &sure) && d->op == OP_BOUND && d->a == i && d->imm == imm &&
            d->b == count && d->ty == ty)
        {
            gate_claim(g, (TearClaim){CLAIM_SAME, OP_BOUND, (uint8_t)ty, 0, i, count, k});
            return 1;
        }
        if (wrote != UINT32_MAX && ((wrote | REF_VAR) == i || (!imm && (wrote | REF_VAR) == count)))
        {
            return 0;
        }
    }
    return 0;
}

void gate_bound(Gate *g, GateVal i, uint32_t count, GateSite outside)
{
    if (g->dead || (i.kind == GATE_NUMBER && (uint64_t)i.n < count))
    {
        return;
    }
    if (i.kind == GATE_REF && !(g->without & GATE_NO_FOLD) && most_of(g, i.a, 4) < count)
    {
        gate_claim(g, (TearClaim){CLAIM_INSIDE, OP_BOUND, i.ty, 0, i.a, count, 0});
        return;
    }
    const TearRef at = gate_as_ref(g, i);
    if (known_bound(g, i.ty, at, 1, count))
    {
        return;
    }
    gate_put(g, OP_BOUND, i.ty, 0, at, 1, count);
    gate_raw(g, (TearLine){.op = OP_SITE,
                           .imm = 1,
                           .a = outside.why,
                           .b = line_two(outside.place, (uint32_t)outside.number)});
    g->dead = i.kind == GATE_NUMBER; // it stops here, always: nothing after it is made
}

void gate_bound_by(Gate *g, GateVal i, GateVal count, GateSite outside)
{
    if (count.kind == GATE_NUMBER && (uint64_t)count.n <= INT32_MAX)
    {
        gate_bound(g, i, (uint32_t)count.n, outside);
    }
    else if (!g->dead)
    {
        TearRef n = gate_as_ref(g, count), at = gate_as_ref(g, i);
        if (known_bound(g, i.ty, at, 0, n))
        {
            return;
        }
        gate_put(g, OP_BOUND, i.ty, 0, at, 0, n);
        gate_raw(g, (TearLine){.op = OP_SITE,
                               .imm = 1,
                               .a = outside.why,
                               .b = line_two(outside.place, (uint32_t)outside.number)});
    }
}

// ---- variables ----------------------------------------------------------------------------------

uint32_t gate_new_var(Gate *g, int ty)
{
    TearTape *t = &g->t;
    if (t->nvar == g->var_cap)
    {
        uint32_t cap = g->var_cap ? g->var_cap * 2 : 32;
        t->var = gate_grown(g->at, t->var, t->nvar * sizeof *t->var, cap * sizeof *t->var);
        g->var_stamp = gate_grown(g->at, g->var_stamp, t->nvar * 4ul, cap * 4ul);
        g->var_cap = cap;
    }
    t->var[t->nvar] = (TearVar){.born = t->n, .ty = (uint8_t)ty};
    g->var_stamp[t->nvar] = 0;
    return t->nvar++;
}

void gate_write(Gate *g, uint32_t var, GateVal v, int first)
{
    v = gate_made(g, v);
    if (v.kind == GATE_NUMBER && !fits32(v.n))
    {
        v = gate_ref(v.ty, gate_as_ref(g, v));
    }
    if (first)
    {
        g->t.var[var].born = g->t.n;
    }
    gate_put(g, OP_SET, g->t.var[var].ty, first, var, v.kind == GATE_NUMBER,
             v.kind == GATE_NUMBER ? v.n : (int64_t)v.a);
}

uint32_t gate_var(Gate *g, int ty, GateVal first)
{
    first = gate_made(g, first);
    uint32_t v = gate_new_var(g, ty);
    if (first.kind == GATE_NOTHING)
    {
        if (!g->dead)
        {
            gate_raw(g, (TearLine){.op = OP_VAR, .a = v});
        }
        return v;
    }
    gate_write(g, v, first, 1);
    return v;
}

void gate_set(Gate *g, uint32_t var, GateVal v)
{
    gate_write(g, var, v, 0);
}

GateVal gate_get(Gate *g, uint32_t var)
{
    return gate_ref(g->t.var[var].ty, var | REF_VAR);
}

// Variable var[k] becomes v[k] if c holds: a comparison, and moves that do not jump.
void gate_choose(Gate *g, GateVal c, const uint32_t *var, const TearRef *v, uint32_t n)
{
    gate_put(g, OP_CMP, c.ty, c.cc, c.a, c.imm, c.n);
    for (uint32_t k = 0; k < n; k++)
    {
        gate_put(g, OP_CSET, c.ty, c.cc, var[k] | REF_VAR, 0, v[k]);
    }
}

// ---- jumps --------------------------------------------------------------------------------------

uint32_t gate_label(Gate *g)
{
    uint32_t cap = g->label_cap;
    GATE_ROOM(g, uint8_t, g->aimed, g->t.nlabel, cap);
    GATE_ROOM(g, uint32_t, g->first, g->t.nlabel, g->label_cap);
    g->aimed[g->t.nlabel] = 0;
    g->first[g->t.nlabel] = UINT32_MAX;
    return g->t.nlabel++;
}

// A label that nothing alive jumps to is not a place: what is dead before it is dead after it, and
// what is known before it is known after it.
void gate_place(Gate *g, uint32_t label)
{
    if (g->aimed[label])
    {
        g->dead = 0;
        gate_raw(g, (TearLine){.op = OP_LABEL, .a = label, .b = g->aimed[label]});
    }
}

void gate_jump(Gate *g, uint32_t label)
{
    if (!g->dead)
    {
        gate_put(g, OP_JUMP, 0, 0, label, 1, 0);
        gate_aim(g, label);
        g->dead = 1;
    }
}

void gate_jump_false(Gate *g, GateVal c, uint32_t label)
{
    if (c.kind == GATE_NUMBER)
    {
        if (!c.n)
        {
            gate_jump(g, label);
        }
        return;
    }
    if (c.kind == GATE_REF)
    {
        c = (GateVal){GATE_COMPARE, TY_BOOL, OP_NE, 1, c.a, 0};
    }
    if (!g->dead)
    {
        gate_put(g, OP_CMP, c.ty, c.cc, c.a, c.imm, c.n);
        gate_put(g, OP_JF, c.ty, c.cc, label, 1, 0);
        gate_aim(g, label);
    }
}

// ---- memory -------------------------------------------------------------------------------------

TearRef gate_area(Gate *g, uint32_t bytes)
{
    GATE_ROOM(g, uint32_t, g->t.area, g->t.narea, g->area_cap);
    g->t.area[g->t.narea] = (bytes + 15) & ~15u;
    return REF_FRAME | g->t.narea++;
}

void gate_zero(Gate *g, TearRef area)
{
    gate_put(g, OP_ZERO, 0, 0, area, 1, g->t.area[area & REF_MASK]);
}

// Read or written just before, and nothing in between may have changed it: it is still that.
static int known_load(Gate *g, const TearLine *want, GateVal *v)
{
    TearTape *t = &g->t;
    TearLine w = *want;
    uint32_t *at[3];
    int n = tear_refs(&w, at);
    if (g->dead || (g->without & GATE_NO_FOLD))
    {
        return 0;
    }
    uint32_t sure = UINT32_MAX, stop = g->barrier;
    for (int k = 0; k < n; k++)
    {
        stop = gate_after(stop, *at[k]);
    }
    for (uint32_t i = t->n; i > stop && t->n - i < NEAR_LOADS;)
    {
        const TearLine *d = &t->line[--i];
        const int is_sure = gate_sure(g, i, &sure);
        if (is_sure && d->op == w.op && d->ty == w.ty && d->a == w.a && d->b == w.b)
        {
            gate_claim(g, (TearClaim){CLAIM_SAME, w.op, w.ty, 0, w.a, w.b, i});
            *v = gate_ref(w.ty, i);
            return 1;
        }
        if (w.op == OP_LOAD && d->op == OP_STORE && d->ty == w.ty && d->a == w.a && is_sure &&
            (int32_t)line_high(d) == w.b && (d->imm || !ref_is_var(line_low(d))))
        {
            gate_claim(g, (TearClaim){CLAIM_SAME, w.op, w.ty, 0, w.a, w.b, i});
            *v = d->imm ? gate_number(w.ty, (int32_t)line_low(d)) : gate_ref(w.ty, line_low(d));
            return 1;
        }
        uint32_t wrote = tear_writes(d);
        for (int k = 0; k < n && wrote != UINT32_MAX; k++)
        {
            if (*at[k] == (wrote | REF_VAR))
            {
                return 0;
            }
        }
        if (tear_spoils(t, d, &w))
        {
            return 0;
        }
    }
    return 0;
}

// `base + i * size` is what the processor adds by itself, if it is told of the two: which are they?
static int is_element(const Gate *g, int ty, TearRef at, TearRef *base, TearRef *i)
{
    const TearTape *t = &g->t;
    const int size = tear_bits[ty] / 8;
    if (ref_is_var(at) || ref_is_place(at) || (g->without & GATE_NO_FOLD))
    {
        return 0;
    }
    const TearLine *sum = &t->line[at];
    if (sum->op != OP_ADD || sum->imm || sum->ty != TY_U64)
    {
        return 0;
    }
    *base = sum->a;
    *i = line_low(sum);
    if (size > 1)
    {
        const TearLine *by = ref_is_var(*i) ? sum : &t->line[*i];
        if (by->op != OP_SHL || !by->imm || by->ty != TY_U64 || 1 << by->b != size)
        {
            return 0;
        }
        at = *i;
        *i = by->a;
    }
    for (uint32_t k = t->n; k-- > at;) // are they still what they were?
    {
        const uint32_t wrote = tear_writes(&t->line[k]);
        if (t->n - k > NEAR ||
            (wrote != UINT32_MAX && ((wrote | REF_VAR) == *base || (wrote | REF_VAR) == *i)))
        {
            return 0;
        }
    }
    return 1;
}

GateVal gate_load(Gate *g, int ty, GateVal at, int32_t up)
{
    TearRef base, i;
    if (!g->dead && !up && at.kind == GATE_REF && is_element(g, ty, at.a, &base, &i))
    {
        return gate_load_at(g, ty, base, gate_ref(TY_U64, i));
    }
    TearLine d = {OP_LOAD, (uint8_t)ty, 0, 0, gate_as_ref(g, at), up};
    GateVal v;
    if (g->dead)
    {
        return gate_number(ty, 0);
    }
    return known_load(g, &d, &v) ? v : gate_ref(ty, gate_put(g, OP_LOAD, ty, 0, d.a, 0, d.b));
}

void gate_store(Gate *g, int ty, GateVal at, int32_t up, GateVal v)
{
    TearRef base, i;
    if (!g->dead && !up && at.kind == GATE_REF && is_element(g, ty, at.a, &base, &i))
    {
        gate_store_at(g, ty, base, gate_ref(TY_U64, i), v);
        return;
    }
    v = gate_made(g, v);
    TearRef to = gate_as_ref(g, at);
    int imm = v.kind == GATE_NUMBER && fits32(v.n);
    uint32_t low = imm ? (uint32_t)v.n : gate_as_ref(g, v);
    gate_put(g, OP_STORE, ty, 0, to, imm, line_two(low, (uint32_t)up));
}

GateVal gate_load_at(Gate *g, int ty, TearRef place, GateVal index)
{
    if (index.kind == GATE_NUMBER && (uint64_t)index.n < INT32_MAX / 8)
    {
        return gate_load(g, ty, gate_ref(TY_U64, place), (int32_t)index.n * (tear_bits[ty] / 8));
    }
    TearLine d = {OP_LOADX, (uint8_t)ty, 0, 0, gate_as_ref(g, index), line_two(place, 0)};
    GateVal v;
    if (g->dead)
    {
        return gate_number(ty, 0);
    }
    return known_load(g, &d, &v) ? v : gate_ref(ty, gate_put(g, OP_LOADX, ty, 0, d.a, 0, d.b));
}

void gate_store_at(Gate *g, int ty, TearRef place, GateVal index, GateVal v)
{
    if (index.kind == GATE_NUMBER && (uint64_t)index.n < INT32_MAX / 8)
    {
        gate_store(g, ty, gate_ref(TY_U64, place), (int32_t)index.n * (tear_bits[ty] / 8), v);
        return;
    }
    v = gate_made(g, v);
    TearRef i = gate_as_ref(g, index);
    int imm = v.kind == GATE_NUMBER && fits32(v.n);
    uint32_t low = imm ? (uint32_t)v.n : gate_as_ref(g, v);
    gate_put(g, OP_STOREX, ty, 0, i, imm, line_two(low, place));
}

GateVal gate_address(Gate *g, TearRef place, int32_t up)
{
    g->t.escapes |= (place & REF_FRAME) != 0;
    return gate_ref(TY_U64, gate_put(g, OP_ADDR, TY_U64, 0, place, 0, up));
}

GateVal gate_text(Gate *g, const char *bytes, uint32_t n)
{
    TearTape *t = &g->t;
    if (g->dead)
    {
        return gate_number(TY_U64, 0);
    }
    if (t->ntext + n > g->text_cap)
    {
        g->text_cap = (t->ntext + n) * 2 + 64;
        t->text = gate_grown(g->at, t->text, t->ntext, g->text_cap);
    }
    memcpy(t->text + t->ntext, bytes, n);
    t->ntext += n;
    return gate_ref(TY_U64, gate_put(g, OP_TEXT, TY_U64, 0, t->ntext - n, 1, n));
}

GateVal gate_function(Gate *g, uint64_t who)
{
    return gate_ref(TY_U64, gate_put(g, OP_FUNC, TY_U64, 0, 0, 1, (int64_t)who));
}

// ---- calls --------------------------------------------------------------------------------------

static GateVal called(Gate *g, int op, int ty, uint64_t who, const GateVal *arg, uint32_t n)
{
    if (g->dead)
    {
        return ty ? gate_number(ty, 0) : (GateVal){0};
    }
    GateVal *v = TEAR_TEMP(g->at, GateVal, n + 1);
    for (uint32_t i = 0; i < n; i++) // what they need of their own comes before the first ARG
    {
        v[i] = gate_made(g, arg[i]);
        if (v[i].kind == GATE_NUMBER && !fits32(v[i].n))
        {
            v[i] = gate_ref(v[i].ty, gate_as_ref(g, v[i]));
        }
    }
    for (uint32_t i = 0; i < n; i++)
    {
        int imm = v[i].kind == GATE_NUMBER;
        gate_put(g, OP_ARG, v[i].ty, 0, 0, imm, imm ? v[i].n : (int64_t)v[i].a);
    }
    if (op != OP_SYSCALL && n > g->t.given)
    {
        g->t.given = n;
    }
    g->t.waits += op == OP_WAIT;
    uint32_t r = gate_put(g, op, ty, 0, n, 1, (int64_t)who);
    return ty ? gate_ref(ty, r) : (GateVal){0};
}

GateVal gate_call(Gate *g, int ty, uint64_t who, const GateVal *arg, uint32_t n)
{
    return called(g, OP_CALL, ty, who, arg, n);
}

GateVal gate_system(Gate *g, const GateVal *arg, uint32_t n)
{
    return called(g, OP_SYSCALL, TY_I64, 0, arg, n);
}

GateVal gate_wait(Gate *g, int ty, uint64_t who, const GateVal *arg, uint32_t n)
{
    return called(g, OP_WAIT, ty, who, arg, n);
}

void gate_return(Gate *g, GateVal v)
{
    v = gate_made(g, v);
    if (v.kind == GATE_NUMBER && !fits32(v.n))
    {
        v = gate_ref(v.ty, gate_as_ref(g, v));
    }
    int has = v.kind != GATE_NOTHING;
    if (has)
    {
        g->t.ret = v.ty;
    }
    gate_put(g, OP_RET, has ? v.ty : 0, has, 0, v.kind != GATE_REF,
             v.kind == GATE_REF ? (int64_t)v.a : v.n);
    g->dead = 1;
}

// A way out near the start, that needs neither calls nor variables, runs before the frame is made.
// This finds the label where the rest begins: no jump goes past it, and above it is a way out.
static uint32_t frameless(const TearTape *t)
{
    uint64_t open = 0;
    int out = 0;
    if (t->again || !t->ncall || t->call[0] <= t->params)
    {
        return 0;
    }
    for (uint32_t i = t->params; i < t->call[0]; i++)
    {
        const TearLine *d = &t->line[i];
        // (a division uses rdx, where the third parameter still is)
        if (tear_writes(d) != UINT32_MAX || d->op == OP_HEAD || (d->op == OP_DIV && t->params > 2))
        {
            return 0;
        }
        if ((ref_is_place(d->a) && (d->a & REF_FRAME) && (tear_reads[d->op] & READS_A)) ||
            d->op == OP_LOADX || d->op == OP_STOREX || d->op == OP_LANES)
        {
            return 0;
        }
        if (d->op == OP_JF || d->op == OP_JUMP || d->op == OP_LABEL)
        {
            if (d->a > 63)
            {
                return 0;
            }
            if (d->op != OP_LABEL)
            {
                open |= 1ull << d->a;
                out = 0;
                continue;
            }
            open &= ~(1ull << d->a);
            if (!open && out)
            {
                return i;
            }
        }
        out = d->op == OP_RET;
    }
    return 0;
}

void gate_close(Gate *g)
{
    if (!(g->without & GATE_NO_FOLD))
    {
        g->t.wrap = frameless(&g->t);
    }
    g->stats.lines += g->t.n;
}
