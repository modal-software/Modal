// lanes.c: a loop that has just closed, and that only adds up or only writes element i, does the
// same with four elements at once (lanes.h). Its lines are read back from the tape, and what does
// not fit leaves it as it was. The four are of 32 bits and use only what every processor of the
// kind has, so there is one version of the code, and nothing to choose when it runs.
#include "tear/tape/lanes.h"
#include "tear/tape/inside.h"

typedef struct
{
    const TearTape *t;
    TearLine line[LANES_MOST];
    TearRef of[LANES_MOST]; // which line of the tape each one is
    int n;
    uint32_t head;
    TearRef i, sum; // what counts, and what adds up
} Lanes;

#define NO_REF UINT32_MAX

static int type_of(const TearTape *t, TearRef r)
{
    return ref_is_var(r) ? t->var[r & ~REF_VAR].ty : t->line[r].ty;
}

static int lane_put(Lanes *l, int what, int ty, uint32_t a, int imm, int64_t b, TearRef of)
{
    for (int k = 0; k < l->n; k++)
    {
        if ((what == OP_CONST || what == OP_LOADX) && l->line[k].cc == what && l->line[k].b == b)
        {
            return k;
        }
    }
    if (l->n == LANES_MOST)
    {
        return -1;
    }
    l->of[l->n] = of;
    l->line[l->n] = (TearLine){OP_LANE, (uint8_t)ty, (uint8_t)imm, (uint8_t)what, a, b};
    return l->n++;
}

static int lane_number(Lanes *l, int64_t n)
{
    return lane_put(l, OP_CONST, TY_I32, 0, 1, (int32_t)n, NO_REF);
}

// Does the processor multiply by k with a shift and a sum?
static int near_power(int64_t k)
{
    return k > 2 && (log2_of(k - 1) > 0 || log2_of(k + 1) > 0);
}

// The LANE that gives r, four at a time (-1: none can).
static int lane_of(Lanes *l, TearRef r)
{
    const TearTape *t = l->t;
    int ty = type_of(t, r);
    if (tear_bits[ty] != 32 || r == l->sum || r == l->i) // what counts is another in each of four
    {
        return -1;
    }
    for (int k = 0; k < l->n; k++)
    {
        if (l->of[k] == r)
        {
            return k;
        }
    }
    const TearLine *d = ref_is_var(r) ? NULL : &t->line[r];
    if (d && d->op == OP_CONST)
    {
        return lane_number(l, d->b);
    }
    if (!d || r < l->head)
    {
        return lane_put(l, OP_PARAM, ty, r, 1, 0, r);
    }
    if (d->op == OP_LOADX)
    {
        return d->a == l->i && ref_is_place(line_low(d))
                   ? lane_put(l, OP_LOADX, ty, 0, 1, line_two(0, line_low(d)), r)
                   : -1;
    }
    if (d->op > OP_SHR || d->op == OP_DIV || (d->op == OP_SHR && tear_signed[ty]))
    {
        return -1;
    }
    int a = lane_of(l, d->a);
    if (a < 0 || (d->op == OP_ADD && d->imm && !d->b))
    {
        return a;
    }
    if (d->imm && (d->op == OP_SHL || d->op == OP_SHR || (d->op == OP_MUL && near_power(d->b))))
    {
        return lane_put(l, d->op, ty, (uint32_t)a, 1, d->b, r);
    }
    int b = d->imm ? lane_number(l, d->b) : lane_of(l, line_low(d));
    return b < 0 ? -1 : lane_put(l, d->op, ty, (uint32_t)a, 0, b, r);
}

// What a sum becomes in a turn: how many times itself, one thing more, and numbers.
typedef struct
{
    int times, minus;
    TearRef term; // NO_REF: only numbers
    int64_t k;
} Turn;

static int sum_of(const Lanes *l, TearRef r, int ty, int minus, Turn *s)
{
    if (r == l->sum)
    {
        s->times += minus ? 9 : 1;
        return s->times == 1;
    }
    const TearTape *t = l->t;
    const TearLine *d = ref_is_var(r) || r < l->head ? NULL : &t->line[r];
    int widens = d && d->op == OP_ADD && d->imm && !d->b && tear_bits[d->ty] == 64;
    if (d && d->op == OP_CONST)
    {
        s->k = (int64_t)((uint64_t)s->k + (minus ? 0 - (uint64_t)d->b : (uint64_t)d->b));
        return 1;
    }
    if (d && d->ty == ty && (d->op == OP_ADD || d->op == OP_SUB) &&
        !(widens && tear_bits[type_of(t, d->a)] == 32))
    {
        if (!sum_of(l, d->a, ty, minus, s))
        {
            return 0;
        }
        if (d->imm)
        {
            s->k = (int64_t)((uint64_t)s->k + (minus ? 0 - (uint64_t)d->b : (uint64_t)d->b));
            return 1;
        }
        return sum_of(l, line_low(d), ty, minus ^ (d->op == OP_SUB), s);
    }
    if (s->term != NO_REF)
    {
        return 0;
    }
    s->term = widens ? d->a : r;
    s->minus = minus;
    return 1;
}

// What the loop does, if it is no more than this: maybe a condition, and one line that writes.
typedef struct
{
    uint32_t cmp, write; // lines (0: none)
    uint32_t end;        // the NEXT
} Shape;

static int shape_of(const TearTape *t, uint32_t head, Shape *s)
{
    uint32_t skip = 0;
    *s = (Shape){0};
    for (uint32_t k = head + 2;; k++)
    {
        const TearLine *d = &t->line[k];
        if (d->op == OP_NEXT)
        {
            s->end = k;
            return s->write && !skip;
        }
        if (s->write && d->op != OP_LABEL)
        {
            return 0;
        }
        if (d->op == OP_CMP && !s->cmp && d[1].op == OP_JF)
        {
            s->cmp = k++;
            skip = 1 + t->line[k].a;
        }
        else if (d->op == OP_LABEL && skip == 1 + d->a && s->write)
        {
            skip = 0;
        }
        else if ((d->op == OP_SET && !d->imm && !d->cc) || (d->op == OP_STOREX && !s->cmp))
        {
            s->write = k;
        }
        else if (!(d->op < OP_PURE && d->op != OP_DIV) && d->op != OP_CONST && d->op != OP_LOADX)
        {
            return 0;
        }
    }
}

// The LANE that is all ones where the condition holds. `other`: where it does not.
static int mask_of(Lanes *l, uint32_t cmp, int *other)
{
    const TearLine *d = &l->t->line[cmp];
    int cc = d[1].cc, eq = cc == OP_EQ || cc == OP_NE;
    if (tear_bits[d->ty] != 32)
    {
        return -1;
    }
    int a = lane_of(l, d->a), b = -1, top = -1;
    int flip = !eq && !tear_signed[d->ty]; // with no sign: the top bit of both turned, as if it had
    if (a < 0)
    {
        return -1;
    }
    if (flip)
    {
        top = lane_number(l, INT32_MIN);
        a = top < 0 ? -1 : lane_put(l, OP_ADD, TY_I32, (uint32_t)a, 0, top, NO_REF);
    }
    if (d->imm)
    {
        b = lane_number(l, flip ? (int32_t)((uint32_t)d->b + 0x80000000u) : d->b);
    }
    else
    {
        b = lane_of(l, line_low(d));
        b = b >= 0 && flip ? lane_put(l, OP_ADD, TY_I32, (uint32_t)b, 0, top, NO_REF) : b;
    }
    if (a < 0 || b < 0)
    {
        return -1;
    }
    *other = cc == OP_NE || cc == OP_LE || cc == OP_GE;
    int less = cc == OP_LT || cc == OP_GE;
    return lane_put(l, eq ? OP_EQ : OP_GT, TY_I32, (uint32_t)(less ? b : a), 0, less ? a : b,
                    NO_REF);
}

// The lines are known: they go on the tape, and the loop goes on from where they end, or is not.
static TearRef lanes_put(Gate *g, const Lanes *l, uint32_t var, uint32_t from, uint32_t count,
                         int ty, int sign)
{
    TearTape *t = &g->t;
    uint32_t m = count & ~3u, first = l->head;
    while (first && !(t->line[first].op == OP_SET && t->line[first].a == var))
    {
        first--;
    }
    if (count == m) // nothing is left for the loop itself
    {
        if (g->depth) // (and it asked the loop around it for nothing)
        {
            GateLoop *o = &g->loop[g->depth - 1];
            for (uint32_t q = g->loop[g->depth].around; q < o->n; q++)
            {
                TearRef r = o->keep[q];
                *(ref_is_var(r) ? &g->var_stamp[r & ~REF_VAR] : &g->stamp[r]) &= 1;
            }
            o->n = g->loop[g->depth].around;
        }
        while (g->nclaim && g->claim[g->nclaim - 1].at >= l->head)
        {
            g->nclaim--;
        }
        t->n = l->head;
        g->barrier = t->n;
    }
    else
    {
        t->line[first].b = from + m;
    }
    for (int q = 0; q < l->n; q++)
    {
        TearLine d = l->line[q];
        if (d.cc == OP_PARAM)
        {
            gate_use(g, d.a);
        }
        if (d.cc == OP_LOADX || d.cc == OP_STOREX)
        {
            d.b = line_two(line_low(&d) + from * 4, line_high(&d));
        }
        gate_raw(g, d);
    }
    g->stats.laned++;
    return gate_put(g, OP_LANES, ty, sign, (uint32_t)l->n, 1, m);
}

// for var: from..from + count - 1 has just closed.
void gate_lanes(Gate *g, uint32_t var, uint32_t from, uint32_t count)
{
    TearTape *t = &g->t;
    uint32_t end = t->n, m = count & ~3u;
    if (m < 8 || end < 4 || t->line[end - 1].op != OP_LABEL || t->line[end - 2].op != OP_BACK)
    {
        return;
    }
    Lanes l = {.t = t, .head = t->line[end - 2].a, .i = var | REF_VAR, .sum = NO_REF};
    Shape s;
    if (!shape_of(t, l.head, &s))
    {
        return;
    }
    const TearLine *w = &t->line[s.write];
    if (w->op == OP_STOREX)
    {
        if (w->a != l.i || !ref_is_place(line_high(w)) || tear_bits[w->ty] != 32)
        {
            return;
        }
        int v = w->imm ? lane_number(&l, (int32_t)line_low(w)) : lane_of(&l, line_low(w));
        if (v >= 0 &&
            lane_put(&l, OP_STOREX, w->ty, (uint32_t)v, 1, line_two(0, line_high(w)), NO_REF) >= 0)
        {
            lanes_put(g, &l, var, from, count, TY_NIL, 0);
        }
        return;
    }
    uint32_t sum = w->a;
    int ty = t->var[sum].ty, other = 0, mask = 0;
    Turn turn = {.term = NO_REF};
    l.sum = sum | REF_VAR;
    if (sum == var || tear_bits[ty] < 32 || !sum_of(&l, line_low(w), ty, 0, &turn) ||
        turn.times != 1)
    {
        return;
    }
    int outside = turn.term == NO_REF || gate_born(t, turn.term) < l.head;
    if (s.cmp)
    {
        mask = mask_of(&l, s.cmp, &other);
        if (mask < 0 || (!outside && turn.k))
        {
            return;
        }
        if (outside) // the same number in each turn: how many turns, times it
        {
            if (mask != l.n - 1)
            {
                return;
            }
            // (all ones is -1: the sum of the masks is how many hold, below zero)
            GateVal n = gate_ref(TY_U32, lanes_put(g, &l, var, from, count, TY_U32, 0));
            n = other ? gate_op(g, OP_ADD, TY_U32, n, gate_number(TY_U32, m))
                      : gate_op(g, OP_SUB, TY_U32, gate_number(TY_U32, 0), n);
            GateVal each = gate_number(ty, turn.k);
            if (turn.term != NO_REF)
            {
                GateVal x = gate_to(g, ty, gate_ref(type_of(t, turn.term), turn.term));
                each =
                    turn.minus ? gate_op(g, OP_SUB, ty, each, x) : gate_op(g, OP_ADD, ty, x, each);
            }
            GateVal all = gate_op(g, OP_MUL, ty, gate_to(g, ty, n), each);
            gate_set(g, sum, gate_op(g, OP_ADD, ty, gate_get(g, sum), all));
            return;
        }
    }
    if (outside)
    {
        return; // (a sum of the same number: it is not worth it)
    }
    int last = lane_of(&l, turn.term);
    // It may be a u32 that is said to be an i32: the same bits, and another number of 64.
    int sign = tear_signed[type_of(t, turn.term)];
    if (last >= 0 && s.cmp)
    {
        last = lane_put(&l, other ? OP_JF : OP_CSET, TY_I32, (uint32_t)last, 0, mask, NO_REF);
    }
    if (last < 0 || last != l.n - 1 || l.line[last].cc == OP_CONST || l.line[last].cc == OP_PARAM)
    {
        return;
    }
    GateVal x = gate_ref(ty, lanes_put(g, &l, var, from, count, ty, sign));
    GateVal now = gate_op(g, turn.minus ? OP_SUB : OP_ADD, ty, gate_get(g, sum), x);
    int64_t more = tear_fit(ty, (int64_t)((uint64_t)turn.k * m));
    gate_set(g, sum, gate_op(g, OP_ADD, ty, now, gate_number(ty, more)));
}
