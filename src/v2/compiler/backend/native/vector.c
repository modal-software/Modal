// vector.c (v2): finds the loops that only add up elements (`for x: xs { s = s + x }`).
//
// The shape is the one the lowering and the optimizer leave (mir/lower.c, lower_for):
//
//   L:  t = i * 8; p = base + t; x = load [p]; s = s + x; i = i + 1; c = i < n; jnz c, L
//   L:  ...                                                             ; c = i != n; jnz c, L
//
// Each instruction is given what it stands for (Is): the index, an address, the elements, a sum so
// far, or a value the loop does not change. One that stands for nothing here ends the search, and
// the loop stays as it was. Sums of integers wrap, so adding them in another order gives the same.
#include "v2/compiler/backend/native/vector.h"
#include <string.h>

typedef enum
{
    IS_OTHER,
    IS_SAME,    // not changed by the loop: slot `slot`, or the constant `imm`
    IS_INDEX,   // i + imm (imm: 0 or 1)
    IS_SCALED,  // i * imm
    IS_ADDRESS, // slot + i * imm
    IS_LANES,   // step `at`
    IS_SUM,     // sum `at`, with some of this turn's elements in it
} IsWhat;

typedef struct
{
    IsWhat what;
    MirSlot slot;
    uint64_t imm;
    uint8_t at;
} Is;

typedef struct
{
    const MirInst *body;
    int n;
    MirSlot test; // the slot the loop's test is made in: nothing else may be there
    Is is[VEC_BODY];
    VecLoop *out;
} Finder;

static int makes(const MirInst *in, MirSlot s)
{
    switch (in->op)
    {
    case MIR_CONST:
    case MIR_COPY:
    case MIR_LOAD:
    case MIR_BIN:
    case MIR_BINI:
    case MIR_NORM:
        return in->d == s;
    default:
        return 0;
    }
}

static int bits(int var)
{
    return 8 << (var & 3);
}

// What slot s stands for where instruction k of the body reads it.
static Is read_at(Finder *f, int k, MirSlot s)
{
    for (int j = k; j-- > 0;)
    {
        if (makes(&f->body[j], s))
        {
            return f->is[j];
        }
    }
    if (s == f->test)
    {
        return (Is){0};
    }
    if (s == f->out->i)
    {
        return (Is){.what = IS_INDEX};
    }
    for (int j = k; j < f->n; j++)
    {
        if (!makes(&f->body[j], s))
        {
            continue;
        }
        // written below: what it has here is from the turn before, a sum
        for (int m = 0; m < f->out->nsums; m++)
        {
            if (f->out->sum[m].s == s)
            {
                return (Is){.what = IS_SUM, .at = (uint8_t)m};
            }
        }
        if (f->out->nsums == VEC_SUMS)
        {
            return (Is){0};
        }
        f->out->sum[f->out->nsums].s = s;
        f->out->sum[f->out->nsums].var = MV__COUNT; // (its first addition says)
        return (Is){.what = IS_SUM, .at = (uint8_t)f->out->nsums++};
    }
    return (Is){.what = IS_SAME, .slot = s};
}

static Is step(Finder *f, VecStep st)
{
    if (f->out->nsteps == VEC_BODY)
    {
        return (Is){0};
    }
    f->out->step[f->out->nsteps] = st;
    return (Is){.what = IS_LANES, .at = (uint8_t)f->out->nsteps++};
}

static Is in_lanes(Finder *f, Is v)
{
    return v.what == IS_SAME ? step(f, (VecStep){.op = VS_SAME, .base = v.slot, .imm = v.imm}) : v;
}

static Is add_or_sub(Finder *f, const MirInst *in, Is a, Is b)
{
    VecLoop *out = f->out;
    int sub = in->sub == MB_SUB;
    if (in->var == MV_U64 && !sub)
    {
        if (a.what == IS_INDEX && a.imm == 0 && b.what == IS_SAME && b.slot == RA_NOWHERE && b.imm == 1)
        {
            return (Is){.what = IS_INDEX, .imm = 1};
        }
        Is base = a.what == IS_SAME ? a : b, at = a.what == IS_SAME ? b : a;
        if (base.what == IS_SAME && base.slot != RA_NOWHERE && (at.what == IS_SCALED || (at.what == IS_INDEX && !at.imm)))
        {
            return (Is){.what = IS_ADDRESS, .slot = base.slot, .imm = at.what == IS_SCALED ? at.imm : 1};
        }
    }
    if (a.what == IS_SUM || (b.what == IS_SUM && !sub))
    {
        Is sum = a.what == IS_SUM ? a : b, more = in_lanes(f, a.what == IS_SUM ? b : a);
        if (more.what != IS_LANES || (out->sum[sum.at].var != MV__COUNT && out->sum[sum.at].var != in->var))
        {
            return (Is){0};
        }
        out->sum[sum.at].var = in->var;
        out->step[more.at].uses++;
        return step(f, (VecStep){.op = sub ? VS_LESS : VS_SUM, .a = more.at, .to = sum.at}).what == IS_LANES ? sum : (Is){0};
    }
    if (a.what != IS_LANES && b.what != IS_LANES)
    {
        return (Is){0};
    }
    a = in_lanes(f, a);
    b = in_lanes(f, b);
    if (a.what != IS_LANES || b.what != IS_LANES || out->elem == MV__COUNT || bits(in->var) != bits(out->elem))
    {
        return (Is){0}; // (a narrower result would wrap in the middle of a wider lane)
    }
    out->step[a.at].uses++;
    out->step[b.at].uses++;
    return step(f, (VecStep){.op = sub ? VS_SUB : VS_ADD, .a = a.at, .b = b.at});
}

static Is stands_for(Finder *f, int k)
{
    const MirInst *in = &f->body[k];
    VecLoop *out = f->out;
    Is a = in->op == MIR_CONST ? (Is){0} : read_at(f, k, in->a);
    switch (in->op)
    {
    case MIR_CONST:
        return (Is){.what = IS_SAME, .slot = RA_NOWHERE, .imm = in->imm};
    case MIR_COPY:
        return a;
    case MIR_NORM: // between signed and unsigned of the elements' width, the lanes have the same bits
        return a.what == IS_LANES && bits(in->var) == bits(out->elem) ? a : (Is){0};
    case MIR_LOAD:
        if (a.what != IS_ADDRESS || in->sub == MIR_MEM_DEVICE || a.imm != (uint64_t)bits(in->var) / 8 ||
            in->imm > INT32_MAX / 2 || (out->elem != MV__COUNT && out->elem != in->var))
        {
            return (Is){0};
        }
        out->elem = in->var;
        return step(f, (VecStep){.op = VS_LOAD, .base = a.slot, .disp = (int32_t)in->imm});
    case MIR_BINI:
        if (in->sub == MB_MUL && in->var == MV_U64 && a.what == IS_INDEX && a.imm == 0)
        {
            return (Is){.what = IS_SCALED, .imm = in->imm};
        }
        return in->sub == MB_ADD || in->sub == MB_SUB
                   ? add_or_sub(f, in, a, (Is){.what = IS_SAME, .slot = RA_NOWHERE, .imm = in->imm})
                   : (Is){0};
    case MIR_BIN:
        return in->sub == MB_ADD || in->sub == MB_SUB ? add_or_sub(f, in, a, read_at(f, k, in->b)) : (Is){0};
    default:
        return (Is){0};
    }
}

int vec_loop(const MirInst *code, size_t n, size_t at, VecLoop *out)
{
    size_t end = at + 1; // the jump back
    while (end < n && end - at < VEC_BODY && !MIR_BRANCHES(&code[end]) && code[end].op != MIR_LABEL && !MIR_ENDS(&code[end]))
    {
        end++;
    }
    if (end - at < 4 || end >= n || code[end].op != MIR_JNZ || code[end].imm != code[at].imm)
    {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    const MirInst *cmp = &code[end - 1];
    Finder f = {code + at + 1, (int)(end - at) - 2, cmp->d, {{0}}, out};
    if ((cmp->op != MIR_BIN && cmp->op != MIR_BINI) || cmp->var != MV_U64 || cmp->d != code[end].a ||
        (cmp->sub != MB_LT && cmp->sub != MB_NE))
    {
        return 0;
    }
    out->i = cmp->a;
    out->elem = MV__COUNT;
    for (int k = 0; k < f.n; k++)
    {
        f.is[k] = stands_for(&f, k);
        if (f.is[k].what == IS_OTHER)
        {
            return 0;
        }
    }
    Is limit = cmp->op == MIR_BINI ? (Is){.what = IS_SAME, .slot = RA_NOWHERE, .imm = cmp->imm}
                                   : read_at(&f, f.n, cmp->b);
    Is index = read_at(&f, f.n, out->i);
    if (limit.what != IS_SAME || index.what != IS_INDEX || index.imm != 1 || out->elem == MV__COUNT || !out->nsums)
    {
        return 0;
    }
    out->n = limit.slot;
    out->limit = limit.imm;
    // Each sum ends the turn in its own slot, and adds elements of its width, or wider sums of the
    // elements themselves, which are widened as they are read.
    for (int m = 0; m < out->nsums; m++)
    {
        Is end_of = read_at(&f, f.n, out->sum[m].s);
        if (end_of.what != IS_SUM || end_of.at != m || out->sum[m].var == MV__COUNT)
        {
            return 0;
        }
        out->wide |= bits(out->sum[m].var) != bits(out->elem);
    }
    if (out->wide && out->elem != MV_U8 && out->elem != MV_U32 && out->elem != MV_I32)
    {
        return 0;
    }
    for (int k = 0; k < out->nsteps && out->wide; k++)
    {
        const VecStep *s = &out->step[k];
        if (s->op == VS_ADD || s->op == VS_SUB || ((s->op == VS_SUM || s->op == VS_LESS) && out->step[s->a].op != VS_LOAD))
        {
            return 0;
        }
    }
    return 1;
}
