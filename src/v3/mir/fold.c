// fold.c (v3): what an instruction gives for operands that are known (the gate asks: gate.c), and a
// minimal dead-code pass over one function. What folds, what reads and writes a register, and what
// may be deleted all come from defs/mir.def; no instruction is named here but the phi.
#include "v3/mir/mir.h"

#include <stdlib.h>
#include <string.h>

// ---- the semantics of the table, as a function of known values ---------------------------------

// The value of a foldable VAL instruction (the same expression the interpreter runs).
#define MIR_FOLDCASE_VAL_YES(name, ...)                                                            \
    case MIR_##name:                                                                               \
        return (__VA_ARGS__);
#define MIR_FOLDCASE_VAL_NO(name, ...)
#define MIR_FOLDCASE_CTL_NO(name, ...)
#define MIR_FOLDCASE_EFF_NO(name, ...)
#define MIR_FOLDCASE_CTL_YES(name, ...)

static int64_t fold_eval(MirOp op, int64_t a, int64_t b, int64_t k)
{
    (void)a;
    (void)b;
    (void)k;
#define A a
#define B b
#define K k
    switch (op)
    {
#define MIR_INST(name, kind, d, ra, rb, rk, fx, fold, ...)                                         \
    MIR_FOLDCASE_##kind##_##fold(name, __VA_ARGS__)
#include "v3/defs/mir.def"
#undef MIR_INST
    default:
        return 0;
    }
#undef A
#undef B
#undef K
}

int mir_fold_value(MirOp op, int64_t a, int64_t b, int64_t k, int64_t *out)
{
    if (mir_info[op].kind != MIR_KIND_VAL || !mir_info[op].fold)
    {
        return 0;
    }
    *out = fold_eval(op, a, b, k);
    return 1;
}

// ---- the passes --------------------------------------------------------------------------------

// Delete the marked instructions; branch targets move to the next one that stays. The edges of
// the phis are named by the pc of the jump or branch that takes them: they follow it, and the
// operand of an edge whose instruction is deleted goes with it.
uint32_t mir_compact(MirFunc *f, const uint8_t *dead)
{
    uint32_t *at = malloc(((size_t)f->len + 1) * sizeof(uint32_t));
    uint32_t n = 0;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        at[pc] = n;
        n += !dead[pc];
    }
    at[f->len] = n;
    n = 0;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (dead[pc])
        {
            continue;
        }
        MirInst i = f->code[pc];
        if (mir_info[i.op].role[3] == MIR_ROLE_T)
        {
            i.k = at[i.k];
        }
        if (i.op == MIR_phi)
        {
            int32_t *ops = f->phi_ops + i.k, m = 0;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                if (!dead[ops[1 + 2 * j]])
                {
                    ops[1 + 2 * m] = (int32_t)at[ops[1 + 2 * j]];
                    ops[2 + 2 * m] = ops[2 + 2 * j];
                    m++;
                }
            }
            ops[0] = m;
        }
        f->code[n++] = i;
    }
    free(at);
    f->len = n;
    return n;
}

uint32_t mir_dce(MirFunc *f)
{
    uint32_t *reads = calloc(f->nregs, sizeof(uint32_t));
    uint8_t *dead = calloc((size_t)f->len + 1, 1);
    reads[0] = 1; // the result
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        int32_t reg[3] = {i->d, i->a, i->b};
        for (int s = 0; s < 3; s++)
        {
            reads[reg[s]] += info->role[s] == MIR_ROLE_R;
        }
    }
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *i = &f->code[pc];
            const MirInfo *info = &mir_info[i->op];
            // deletable: yields a value, nobody reads it, and it writes no memory and no control
            if (dead[pc] || info->kind != MIR_KIND_VAL || info->role[0] != MIR_ROLE_W ||
                (info->fx & (MIR_FX_MEMW | MIR_FX_CTRL)) || reads[i->d])
            {
                continue;
            }
            dead[pc] = 1;
            changed = 1;
            int32_t reg[3] = {i->d, i->a, i->b};
            for (int s = 0; s < 3; s++)
            {
                reads[reg[s]] -= info->role[s] == MIR_ROLE_R;
            }
        }
    }
    uint32_t n = mir_compact(f, dead);
    free(reads);
    free(dead);
    return n;
}
