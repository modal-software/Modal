// lanes_x64.c: the code of a LANES (tear/tape/lanes.h): four elements in each turn, with what every
// x86-64 has (SSE2). rax counts the bytes up to zero, so nothing is compared; xmm0 is the sum, xmm1
// to xmm3 are of the moment, and every line has one of the others.
#include "tear/back/inside.h"
#include "tear/tape/lanes.h"

enum
{
    SUM,
    ONE,
    TWO,
    THREE,
    FIRST // of the lines
};

typedef struct
{
    const TearLine *line;
    int n, at[LANES_MOST], last[LANES_MOST]; // the register of each; who reads it last
} Lanes;

static int log2_near(int64_t k)
{
    return 63 - __builtin_clzll((uint64_t)k);
}

static int reads_two(int what)
{
    return what <= OP_GT || what == OP_CSET || what == OP_JF;
}

static int is_fixed(const Lanes *l, int k)
{
    return l->line[k].cc == OP_CONST || l->line[k].cc == OP_PARAM;
}

static void registers(Lanes *l)
{
    uint32_t free = 0xfff0;
    for (int k = 0; k < l->n; k++)
    {
        const TearLine *d = &l->line[k];
        l->last[k] = 0;
        if (is_fixed(l, k))
        {
            l->at[k] = 31 - __builtin_clz(free);
            free &= ~(1u << l->at[k]);
        }
        else if (reads_two(d->cc) || d->cc == OP_STOREX)
        {
            l->last[d->a] = k;
            if (reads_two(d->cc) && !d->imm)
            {
                l->last[d->b] = k;
            }
        }
    }
    for (int k = 0; k < l->n; k++)
    {
        const TearLine *d = &l->line[k];
        if (is_fixed(l, k) || d->cc == OP_STOREX)
        {
            continue;
        }
        int a = NONE, b = NONE; // whose register is free from here on
        if (reads_two(d->cc))
        {
            a = l->last[d->a] == k && !is_fixed(l, (int)d->a) ? (int)d->a : NONE;
            b = !d->imm && l->last[d->b] == k && !is_fixed(l, (int)d->b) ? (int)d->b : NONE;
        }
        int commutes = d->cc < OP_PURE ? tear_commutes[d->cc] : d->cc == OP_CSET;
        int not_mask = d->cc == OP_JF; // (pandn turns the mask: it is what is written over)
        int took = NONE;
        if (a != NONE && !not_mask)
        {
            took = a;
        }
        else if (b != NONE && (commutes || not_mask))
        {
            took = b;
        }
        l->at[k] = took != NONE ? l->at[took] : __builtin_ctz(free);
        free &= ~(1u << l->at[k]);
        if (a != NONE && l->at[a] != l->at[k])
        {
            free |= 1u << l->at[a];
        }
        if (b != NONE && l->at[b] != l->at[k])
        {
            free |= 1u << l->at[b];
        }
    }
}

static void copied(Code *c, int to, int from)
{
    if (to != from)
    {
        sse(c, 0x66, X_MOVDQ, to, from);
    }
}

static void times(Code *c, const Lanes *l, int k)
{
    const TearLine *d = &l->line[k];
    int to = l->at[k], a = l->at[d->a];
    if (d->imm)
    {
        int up = log2_near(d->b + 1);
        if (((d->b - 1) & (d->b - 2)) == 0) // 2^up + 1
        {
            up = log2_near(d->b - 1);
            sse(c, 0x66, X_PADDD, to, ONE);
            copied(c, to, a);
        }
        else
        {
            copied(c, to, ONE);
            sse(c, 0x66, X_PSUBD, ONE, a);
        }
        sse_k(c, X_PSHIFTD_K, 6, ONE, up);
        copied(c, ONE, a);
        return;
    }
    int b = l->at[d->b], fixed = is_fixed(l, (int)d->b); // (the processor multiplies the even ones)
    copied(c, to, ONE);
    sse(c, 0x66, X_PUNPCKLDQ, ONE, TWO);
    sse_k(c, X_PSHUFD_K, TWO, TWO, 8);
    sse_k(c, X_PSHUFD_K, ONE, ONE, 8);
    sse(c, 0x66, X_PMULUDQ, TWO, fixed ? b : THREE);
    if (!fixed)
    {
        sse_k(c, X_PSHIFTQ_K, 2, THREE, 32);
        copied(c, THREE, b);
    }
    sse_k(c, X_PSHIFTQ_K, 2, TWO, 32);
    copied(c, TWO, a);
    sse(c, 0x66, X_PMULUDQ, ONE, b);
    copied(c, ONE, a);
}

static void one_line(Back *b, const Lanes *l, int k, int32_t bytes)
{
    Code *c = &b->c;
    const TearLine *d = &l->line[k];
    int to = l->at[k];
    if (d->cc == OP_LOADX || d->cc == OP_STOREX)
    {
        int load = d->cc == OP_LOADX;
        Mem m = back_memory(b, line_high(d), (int64_t)line_low(d) + bytes);
        if (m.base == RIP)
        {
            m.base = RAX;
            m.hole = HOLE_DATA_LOW;
        }
        else
        {
            m.index = RAX;
        }
        op_mem(c, 0, load ? X_MOVDQ : X_MOVDQ_TO, load ? to : l->at[d->a], m, 0, 0xf3);
        return;
    }
    if (is_fixed(l, k))
    {
        return;
    }
    static const uint16_t code[] = {[OP_ADD] = X_PADDD,  [OP_SUB] = X_PSUBD, [OP_EQ] = X_PCMPEQD,
                                    [OP_GT] = X_PCMPGTD, [OP_CSET] = X_PAND, [OP_JF] = X_PANDN};
    int x = l->at[d->a], y = d->imm ? NONE : l->at[d->b];
    if (d->cc == OP_SHL || d->cc == OP_SHR)
    {
        sse_k(c, X_PSHIFTD_K, d->cc == OP_SHL ? 6 : 2, to, (int)d->b);
        copied(c, to, x);
        return;
    }
    if (d->cc == OP_MUL)
    {
        times(c, l, k);
        return;
    }
    if (d->cc == OP_JF || (to == y && to != x))
    {
        int t = x;
        x = y;
        y = t;
    }
    sse(c, 0x66, code[d->cc], to, y);
    copied(c, to, x);
}

static void add_up(Code *c, const TearLine *d, int x, int fixed)
{
    if (tear_bits[d->ty] == 32)
    {
        sse(c, 0x66, X_PADDD, SUM, x);
        return;
    }
    int high = fixed ? TWO : x; // the four become two and two, of 64 bits
    sse(c, 0x66, X_PADDQ, SUM, high);
    sse(c, 0x66, X_PUNPCKHDQ, high, THREE);
    copied(c, high, x);
    sse(c, 0x66, X_PADDQ, SUM, ONE);
    sse(c, 0x66, X_PUNPCKLDQ, ONE, THREE);
    copied(c, ONE, x);
    if (d->cc)
    {
        sse(c, 0x66, X_PCMPGTD, THREE, x);
    }
    sse(c, 0x66, X_PXOR, THREE, THREE);
}

// The sum is left in rax.
void back_lanes(Back *b, uint32_t i)
{
    Code *c = &b->c;
    const TearLine *d = &b->t->line[i];
    Lanes l = {.line = d - d->a, .n = (int)d->a};
    int32_t bytes = (int32_t)d->b * 4;
    int wide = tear_bits[d->ty] == 64;
    registers(&l);
    if (d->ty)
    {
        if (d->ty == TY_I32)
        {
            op_reg(c, 1, X_MOVSXD, RAX, RAX);
        }
        op_reg(c, wide, X_MOVD_TO, SUM, RAX);
        byte(c, 0x66);
        if (!wide)
        {
            sse(c, 0x66, X_PADDD, SUM, ONE);
            sse_k(c, X_PSHUFD_K, ONE, SUM, 0xb1);
        }
        sse(c, 0x66, wide ? X_PADDQ : X_PADDD, SUM, ONE);
        sse_k(c, X_PSHUFD_K, ONE, SUM, 0x4e);
    }
    code_room(c);
    uint32_t end = code_done(c), holes = c->nhole;
    for (int far = 0;;
         far = 1) // the jump is the first to be written, and its length the last known
    {
        if (far)
        {
            four(c, 0);
            byte(c, 0x80 | IF_NOT_EQUAL);
            byte(c, 0x0f);
        }
        else
        {
            byte(c, 0);
            byte(c, 0x70 | IF_NOT_EQUAL);
        }
        byte(c, 16);
        op_reg(c, 1, X_ARITH_K8, K_ADD, RAX);
        if (d->ty)
        {
            add_up(c, d, l.at[l.n - 1], is_fixed(&l, l.n - 1));
        }
        for (int k = l.n; k--;)
        {
            code_room(c);
            one_line(b, &l, k, bytes);
        }
        uint32_t size = code_done(c) - end;
        if (far)
        {
            int32_t back = -(int32_t)size;
            memcpy(c->end - end - 4, &back, 4);
            break;
        }
        if (size <= 128)
        {
            c->end[-(ptrdiff_t)end - 1] = (uint8_t)-(int)size;
            break;
        }
        c->now = c->end - end;
        c->nhole = holes;
    }
    code_room(c);
    if (d->ty)
    {
        sse(c, 0x66, X_PXOR, SUM, SUM);
    }
    number_to(c, RAX, -(int64_t)bytes);
    for (int k = l.n; k--;)
    {
        if (is_fixed(&l, k))
        {
            sse_k(c, X_PSHUFD_K, l.at[k], l.at[k], 0);
        }
        if (l.line[k].cc == OP_CONST)
        {
            sse(c, 0x66, X_MOVD, l.at[k], RAX);
            number_to(c, RAX, (int64_t)(uint32_t)l.line[k].b);
        }
        else if (l.line[k].cc == OP_PARAM)
        {
            int from = back_touch(b, l.line[k].a, NONE, 0);
            if (from < WORD)
            {
                sse(c, 0x66, X_MOVD, l.at[k], from);
            }
            else
            {
                op_at(b, 0, X_MOVD, l.at[k], from);
                byte(c, 0x66);
            }
        }
    }
}
