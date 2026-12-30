// known.c (v3): see known.h.
#include "v3/mir/known.h"

#include "v3/base/region.h"

#include <string.h>

#define MEM (&regions[REGION_LOWER])

enum
{
    DEPTH = 32,      // calls inside calls
    FRAME = 4096,    // bytes of all the frames that are open
    REGS = 2048,     // ... and their registers
    PHIS = 32,       // of one block
    PLACE = 1 << 30, // where the memory of a frame is, for the program: no address of ours is in it
};

typedef struct
{
    const GateFrom *from;
    uint8_t *mem;
    int64_t *regs; // of the calls that are open, one after the other
    uint32_t nregs;
    uint32_t used, steps;
} Ahead;

static const uint8_t sizes[MIR__COUNT] = {
    [MIR_load] = 8,  [MIR_ld8u] = 1,  [MIR_ld8s] = 1,  [MIR_ld16u] = 2,
    [MIR_ld16s] = 2, [MIR_ld32u] = 4, [MIR_ld32s] = 4, [MIR_store] = 8,
    [MIR_st8] = 1,   [MIR_st16] = 2,  [MIR_st32] = 4,
};

// The n bytes at `at`, that are to be of an open frame (NULL).
static uint8_t *bytes(const Ahead *a, int64_t at, int64_t n)
{
    const int64_t off = at - PLACE;
    return at >= PLACE && n >= 0 && off <= (int64_t)a->used && n <= (int64_t)a->used - off
               ? a->mem + off
               : NULL;
}

static int64_t widened(MirOp op, const uint8_t *from)
{
    uint64_t v = 0;
    memcpy(&v, from, sizes[op]);
    switch (op)
    {
    case MIR_ld8s:
        return (int8_t)v;
    case MIR_ld16s:
        return (int16_t)v;
    case MIR_ld32s:
        return (int32_t)v;
    default:
        return (int64_t)v;
    }
}

// The phis at pc, all at once, for who came by the line `by`. Returns the line after them.
static uint32_t joined(const MirFunc *f, int64_t *regs, uint32_t pc, uint32_t by)
{
    int64_t v[PHIS];
    uint32_t n = 0;
    for (; pc + n < f->len && f->code[pc + n].op == MIR_phi; n++)
    {
        const int32_t *ops = f->phi_ops + f->code[pc + n].k;
        int32_t j = 0;
        while (j < ops[0] && (uint32_t)ops[1 + 2 * j] != by)
        {
            j++;
        }
        if (n == PHIS || j == ops[0])
        {
            return UINT32_MAX;
        }
        v[n] = regs[ops[2 + 2 * j]];
    }
    for (uint32_t i = 0; i < n; i++)
    {
        regs[f->code[pc + i].d] = v[i];
    }
    return pc + n;
}

static int run(Ahead *a, uint32_t fn, const int64_t *args, uint32_t nargs, uint32_t depth,
               int64_t *out)
{
    const MirFunc *f = a->from->tape(a->from->ctx, fn);
    const uint32_t frame = (a->used + 15) & ~15u;
    if (!f || !f->alone || nargs != f->nargs || depth == DEPTH || frame + f->nframe > FRAME ||
        a->nregs + f->nregs + 1 > REGS)
    {
        return 0;
    }
    int64_t *regs = a->regs + a->nregs, given[KNOWN_ARGS], v;
    memset(regs, 0, (f->nregs + 1) * sizeof(*regs));
    a->nregs += f->nregs + 1;
    memcpy(regs + 1, args, nargs * sizeof(*args));
    regs[f->fp] = PLACE + frame;
    const uint32_t was = a->used;
    a->used = frame + f->nframe;
    memset(a->mem + frame, 0, f->nframe);
    uint32_t pc = 0, n = 0;
    while (pc < f->len)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        const int64_t x = mi->role[1] == MIR_ROLE_R ? regs[i->a] : 0,
                      y = mi->role[2] == MIR_ROLE_R ? regs[i->b] : 0;
        uint8_t *to, *from;
        if (!a->steps)
        {
            return 0;
        }
        a->steps--;
        if (mi->kind == MIR_KIND_CTL)
        {
            const int goes =
                i->op == MIR_jump || (i->op == MIR_br_if    ? x != 0
                                      : i->op == MIR_br_ifz ? x == 0
                                                            : (uint64_t)x >= (uint64_t)y);
            const uint32_t by = pc;
            pc = goes ? (uint32_t)i->k : pc + 1;
            if (goes && pc < f->len && f->code[pc].op == MIR_phi &&
                (pc = joined(f, regs, pc, by)) == UINT32_MAX)
            {
                return 0;
            }
            continue;
        }
        switch (i->op)
        {
        case MIR_stack:
            break;
        case MIR_arg:
            if (n == KNOWN_ARGS)
            {
                return 0;
            }
            given[n++] = x;
            break;
        case MIR_call:
            if (!run(a, (uint32_t)i->k, given, n, depth + 1, &v))
            {
                return 0;
            }
            regs[i->d] = v, n = 0;
            break;
        case MIR_zero:
            to = bytes(a, x, i->k);
            if (!to)
            {
                return 0;
            }
            memset(to, 0, (size_t)i->k);
            break;
        case MIR_copy:
            to = bytes(a, x, i->k), from = bytes(a, y, i->k);
            if (!to || !from)
            {
                return 0;
            }
            memmove(to, from, (size_t)i->k);
            break;
        case MIR_store:
        case MIR_st8:
        case MIR_st16:
        case MIR_st32:
            to = bytes(a, x + i->k, sizes[i->op]);
            if (!to)
            {
                return 0;
            }
            memcpy(to, &y, sizes[i->op]);
            break;
        default:
            if (sizes[i->op])
            {
                from = bytes(a, x + i->k, sizes[i->op]);
                if (!from)
                {
                    return 0;
                }
                regs[i->d] = widened((MirOp)i->op, from);
            }
            else if (mir_fold_value((MirOp)i->op, x, y, i->k, &v))
            {
                regs[i->d] = v;
            }
            else
            {
                return 0; // (a stop, or something that is not of this function alone)
            }
        }
        pc++;
    }
    a->used = was, a->nregs -= f->nregs + 1;
    *out = regs[0];
    return *out < PLACE || *out > PLACE + FRAME; // (an address is not a number)
}

int mir_known(const GateFrom *from, uint32_t fn, const int64_t *args, uint32_t nargs, Known *k,
              int64_t *out)
{
    if (!k->mem) // (kept until the function is done: who gives the tapes may write in the same
                 // region meanwhile)
    {
        k->mem = REGION_NEW(MEM, uint8_t, FRAME), k->regs = REGION_NEW(MEM, int64_t, REGS);
    }
    const uint32_t steps = k->steps < KNOWN_TRY ? k->steps : KNOWN_TRY;
    Ahead a = {from, k->mem, k->regs, 0, 0, steps};
    const int is = run(&a, fn, args, nargs, 0, out);
    k->steps -= steps - a.steps;
    return is;
}

void mir_known_note(MirFunc *f)
{
    f->alone = 0;
    if (f->len > KNOWN_LINES || f->nargs > KNOWN_ARGS || f->nframe > FRAME)
    {
        return;
    }
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const int own = i->op == MIR_stack || i->op == MIR_arg || i->op == MIR_call ||
                        i->op == MIR_zero || i->op == MIR_copy || i->op == MIR_trap ||
                        i->op == MIR_phi || sizes[i->op];
        if (!own && !mir_info[i->op].fold)
        {
            return;
        }
    }
    f->alone = 1;
}
