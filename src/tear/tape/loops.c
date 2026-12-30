// loops.c: where a loop begins and ends (gate.h), and what is known only when it closes: what in it
// gives the same in every turn, which goes before it, and what it needs from outside, which is said
// once, at its end (KEEP).
#include "tear/tape/inside.h"

#include <string.h>

void loop_open(Gate *g)
{
    if (g->depth == g->loop_cap)
    {
        uint32_t cap = g->loop_cap ? g->loop_cap * 2 : 8;
        g->loop = gate_grown(g->at, g->loop, g->loop_cap * sizeof *g->loop, cap * sizeof *g->loop);
        memset(g->loop + g->loop_cap, 0, (cap - g->loop_cap) * sizeof *g->loop);
        g->loop_cap = cap;
    }
    GateLoop *l = &g->loop[g->depth++];
    l->around = g->depth > 1 ? l[-1].n : 0;
    l->head = gate_raw(g, (TearLine){.op = OP_HEAD});
    l->n = 0;
    l->id = ++g->loop_ids;
}

// ---- what does not change goes before the loop --------------------------------------------------
//
// Only lines that cannot stop the program and change nothing: so it does not matter that a turn
// might not have made them. The lines of the loop are the last ones of the tape: they are read
// again, here, once.
#define LIFT_LINES 512 // a loop longer than this stays as it is
#define LIFT_NAMES 64  // ... and one that writes or needs more than so many

typedef struct
{
    uint32_t var[LIFT_NAMES], nvar;   // the variables it writes
    uint32_t line[LIFT_NAMES], nline; // the lines that may write memory
    int calls;
} Written;

static int written_in(const Gate *g, uint32_t from, Written *w)
{
    const TearTape *t = &g->t;
    w->nvar = w->nline = 0;
    w->calls = 0;
    for (uint32_t i = from; i < t->n; i++)
    {
        const TearLine *d = &t->line[i];
        uint32_t var = tear_writes(d);
        if (var != UINT32_MAX)
        {
            if (w->nvar == LIFT_NAMES)
            {
                return 0;
            }
            w->var[w->nvar++] = var;
        }
        int call = d->op == OP_CALL || d->op == OP_SYSCALL || d->op == OP_WAIT;
        w->calls |= call;
        if (call || d->op == OP_STORE || d->op == OP_STOREX || d->op == OP_ZERO ||
            (d->op == OP_LANE && d->cc == OP_STOREX))
        {
            if (w->nline == LIFT_NAMES)
            {
                return 0;
            }
            w->line[w->nline++] = i;
        }
    }
    return 1;
}

// Does line i give the same in every turn? `out`: of the lines above it in the loop, those that do.
static int same_always(Gate *g, uint32_t head, uint32_t i, const Written *w, const uint8_t *out)
{
    TearTape *t = &g->t;
    TearLine *d = &t->line[i];
    uint32_t *at[3];
    if (d->op == OP_CONST)
    {
        return 1;
    }
    if (d->op == OP_LOAD && ref_is_place(d->a))
    {
        for (uint32_t k = 0; k < w->nline; k++)
        {
            if (tear_spoils(t, &t->line[w->line[k]], d))
            {
                return 0;
            }
        }
        return 1;
    }
    if (d->op >= OP_PURE || (d->op == OP_DIV && !d->cc))
    {
        return 0;
    }
    for (int k = tear_refs(d, at); k--;)
    {
        TearRef r = *at[k];
        for (uint32_t q = 0; ref_is_var(r) && q < w->nvar; q++)
        {
            if (w->var[q] == (r & ~REF_VAR))
            {
                return 0;
            }
        }
        if (!ref_is_var(r) && r >= head && !out[r - head])
        {
            return 0;
        }
    }
    return 1;
}

static void lift(Gate *g, GateLoop *l)
{
    TearTape *t = &g->t;
    uint32_t head = l->head, n = t->n - head, up = 0, nkeep = 0, *at[3];
    uint32_t keep[LIFT_NAMES], map[LIFT_LINES];
    uint8_t out[LIFT_LINES];
    Written w;
    if ((g->without & GATE_NO_LIFT) || n > LIFT_LINES || !written_in(g, head, &w))
    {
        return;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        out[i] = (uint8_t)same_always(g, head, head + i, &w, out);
        up += out[i];
    }
    // What the loop would have to keep in registers afterwards. When that is too much, nothing
    // moves.
    int read = 0;
    for (uint32_t i = 0; i < n && up; i++)
    {
        for (int k = out[i] ? 0 : tear_refs(&t->line[head + i], at); k--;)
        {
            TearRef r = *at[k];
            int inside = !ref_is_var(r) && r >= head;
            if (ref_is_var(r) ? t->var[r & ~REF_VAR].born >= head : inside && !out[r - head])
            {
                continue;
            }
            read |= inside;
            uint32_t q = 0;
            while (q < nkeep && keep[q] != r)
            {
                q++;
            }
            if (q == nkeep)
            {
                if (nkeep == LIFT_NAMES)
                {
                    return;
                }
                keep[nkeep++] = r;
            }
        }
    }
    if (!read || nkeep > (w.calls ? 6 : 10))
    {
        return;
    }
    TearLine *line = TEAR_TEMP(g->at, TearLine, n);
    uint32_t *weight = TEAR_TEMP(g->at, uint32_t, n), *stamp = TEAR_TEMP(g->at, uint32_t, n);
    memcpy(line, t->line + head, n * sizeof *line);
    memcpy(weight, t->weight + head, n * 4ul);
    memcpy(stamp, g->stamp + head, n * 4ul);
    for (uint32_t i = 0, a = head, b = head + up; i < n; i++)
    {
        uint32_t to = map[i] = out[i] ? a++ : b++;
        t->line[to] = line[i];
        t->weight[to] = out[i] ? weight[i] >> 3 : weight[i];
        g->stamp[to] = stamp[i] & 1;
    }
#define MOVED(r) (!ref_is_var(r) && (r) >= head ? map[(r) - head] : (r))
    for (uint32_t i = head; i < t->n; i++)
    {
        TearLine *d = &t->line[i];
        for (int k = tear_refs(d, at); k--;)
        {
            *at[k] = MOVED(*at[k]);
        }
        if (d->op == OP_BACK)
        {
            d->a = map[d->a - head];
        }
        if (d->op == OP_HEAD && d->b)
        {
            d->b = map[d->b - head];
        }
    }
    for (uint32_t i = t->ncall; i-- && t->call[i] >= head;)
    {
        t->call[i] = map[t->call[i] - head];
    }
    g->last_call = MOVED(g->last_call);
    for (uint32_t i = 0; i < t->nvar; i++)
    {
        t->var[i].born = t->var[i].born < t->n ? MOVED(t->var[i].born) : t->var[i].born;
    }
    for (uint32_t i = g->nclaim; i-- && g->claim[i].at >= head;) // (they say at which line)
    {
        TearClaim *c = &g->claim[i];
        c->at = c->at < head + n ? map[c->at - head] : c->at;
        c->r = c->kind == CLAIM_SAME ? MOVED((uint32_t)c->r) : c->r;
        c->a = c->kind == CLAIM_INSIDE ? MOVED((uint32_t)c->a) : c->a;
    }
    l->head = head + up;
    l->n = 0;
    for (uint32_t i = 0; i < nkeep; i++)
    {
        GATE_ROOM(g, uint32_t, l->keep, l->n, l->cap);
        l->keep[l->n++] = MOVED(keep[i]);
    }
#undef MOVED
    for (uint32_t i = head; i < head + up; i++) // read out here now: a loop around keeps them
    {
        for (int k = tear_refs(&t->line[i], at); k--;)
        {
            if (gate_born(t, *at[k]) < head)
            {
                gate_use(g, *at[k]);
            }
        }
    }
    g->stats.lifted += up;
}

void loop_close(Gate *g, int counts)
{
    TearTape *t = &g->t;
    GateLoop *l = &g->loop[--g->depth];
    if (counts)
    {
        lift(g, l);
    }
#define WEIGHT(r) (ref_is_var(r) ? t->var[(r) & ~REF_VAR].weight : t->weight[r])
    for (uint32_t i = 1; i < l->n; i++)
    {
        uint32_t r = l->keep[i], j = i;
        for (; j && WEIGHT(l->keep[j - 1]) < WEIGHT(r); j--)
        {
            l->keep[j] = l->keep[j - 1];
        }
        l->keep[j] = r;
    }
#undef WEIGHT
    for (uint32_t i = l->n; i--;) // read backwards, the most used comes first
    {
        gate_use(g, l->keep[i]);
        gate_raw(g, (TearLine){.op = OP_KEEP, .a = l->keep[i]});
    }
    gate_raw(g, (TearLine){.op = OP_BACK, .cc = (uint8_t)counts, .a = l->head, .b = l->n});
    g->dead = 1;
}

// ---- a loop that counts -------------------------------------------------------------------------

void gate_count(Gate *g, GateCount *c, int ty, GateVal from, GateVal to)
{
    from = gate_made(g, from);
    to = gate_made(g, to);
    if (to.kind == GATE_REF && ref_is_var(to.a)) // it may change in the loop, and the end does not
    {
        to = gate_get(g, gate_var(g, ty, to));
    }
    if (to.kind == GATE_NUMBER && !fits32(to.n))
    {
        to = gate_ref(ty, gate_as_ref(g, to));
    }
    *c = (GateCount){.from = from, .to = to, .ty = (uint8_t)ty};
    c->var = gate_var(g, ty, from);
    if (to.kind == GATE_NUMBER && !tear_signed[ty])
    {
        g->t.var[c->var].bounded = 1;
        g->t.var[c->var].most = (uint64_t)to.n;
    }
    c->out = gate_label(g);
    GateVal first = from.kind == GATE_NUMBER ? from : gate_get(g, c->var);
    gate_jump_false(g, gate_op(g, OP_LE, ty, first, to), c->out);
    c->open = !g->dead;
    if (c->open)
    {
        loop_open(g);
        gate_raw(g, (TearLine){.op = OP_TOP});
        g->barrier = g->t.n;
    }
}

void gate_count_end(Gate *g, GateCount *c)
{
    if (c->open)
    {
        int imm = c->to.kind == GATE_NUMBER;
        if (!g->dead)
        {
            const TearLine *last = imm || ref_is_var(c->to.a) ? NULL : &g->t.line[c->to.a];
            const int ends = last && last->op == OP_ADD && last->ty == TY_U64 && c->ty == TY_U64 &&
                             last->imm && last->b == -1 && !ref_is_var(last->a);
            const TearRef to = ends ? last->a : c->to.a; // (up to n - 1: n is there already)
            gate_put(g, OP_NEXT, c->ty, ends, c->var, imm, imm ? c->to.n : (int64_t)to);
            gate_use(g, c->var | REF_VAR);
            gate_aim(g, c->out);
        }
        loop_close(g, 1);
    }
    gate_place(g, c->out);
    if (c->open && !g->dead && c->from.kind == GATE_NUMBER && c->to.kind == GATE_NUMBER &&
        !tear_signed[c->ty] && !(g->without & GATE_NO_LANES) && c->to.n < 1 << 28)
    {
        gate_lanes(g, c->var, (uint32_t)c->from.n, (uint32_t)(c->to.n - c->from.n + 1));
    }
}

// ---- a loop with a condition --------------------------------------------------------------------

void gate_while(Gate *g, GateWhile *c)
{
    *c = (GateWhile){.open = !g->dead};
    if (c->open)
    {
        loop_open(g);
        c->head = g->t.n - 1;
        g->barrier = g->t.n;
    }
}

void gate_while_body(Gate *g, GateWhile *c, uint32_t out)
{
    c->out = out;
    if (!c->open)
    {
        return;
    }
    if (g->dead) // it is never true: the lines are there, and there is no loop
    {
        g->depth--;
        g->t.line[c->head] = (TearLine){.op = OP_LABEL, .a = gate_label(g)}; // (nobody jumps to it)
        c->open = 0;
        return;
    }
    gate_raw(g, (TearLine){.op = OP_TOP});
    g->t.line[c->head].b = g->t.n - 1;
    g->twice_from = c->head;
    g->twice_to = g->barrier = g->t.n;
}

void gate_while_end(Gate *g, GateWhile *c)
{
    if (c->open)
    {
        loop_close(g, 0);
    }
    gate_place(g, c->out);
}
