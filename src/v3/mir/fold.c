// fold.c (v3): constant folding and a minimal dead-code pass over one function. What folds,
// what reads and writes a register, and what may be deleted all come from defs/mir.def; the
// only instructions named here are `const`, the form a folded value takes, and `jump`, the form
// of a branch that is always taken.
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

#undef MIR_FOLDCASE_VAL_YES
#undef MIR_FOLDCASE_CTL_YES
#define MIR_FOLDCASE_VAL_YES(name, ...)
#define MIR_FOLDCASE_CTL_YES(name, ...)                                                            \
    case MIR_##name:                                                                               \
        return (__VA_ARGS__) != 0;

// Whether a foldable CTL instruction jumps, for these values.
static int fold_taken(MirOp op, int64_t a, int64_t b, int64_t k)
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
        return 1;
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

int mir_fold_taken(MirOp op, int64_t a, int64_t b, int64_t k, int *taken)
{
    if (mir_info[op].kind != MIR_KIND_CTL || !mir_info[op].fold)
    {
        return 0;
    }
    *taken = fold_taken(op, a, b, k);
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

// ---- over the SSA form (docs/v3.md 4j) -----------------------------------------------------------
// A register is written once (r0, the result, is the exception: nothing is known of it), and the
// write comes before every read on every path. So what is known of a register holds everywhere,
// and nothing is cleared at a join: the facts reach it by the phis. A phi of one value is that
// value; a phi whose operands all hold the same constant holds it. A branch that is never taken
// is deleted with its edge (compact drops the operand of every phi that came by it), and the
// code that only it reached goes.

static int resolve_to(const int32_t *repl, int32_t r)
{
    while (repl[r] >= 0)
    {
        r = repl[r];
    }
    return r;
}

static uint32_t fold_ssa(MirFunc *f)
{
    uint32_t total = f->len, nregs = f->nregs;
    // one set of tables for every round (the code only shrinks)
    uint8_t *known = malloc(nregs + 1), *is_target = malloc((size_t)f->len + 1);
    uint8_t *dead = malloc((size_t)f->len + 1);
    int64_t *val = malloc(sizeof(int64_t) * (nregs + 1));
    int32_t *repl = malloc(sizeof(int32_t) * (nregs + 1));
    for (int round = 0; round < 8; round++)
    {
        memset(known, 0, nregs + 1);
        memset(is_target, 0, (size_t)f->len + 1);
        memset(dead, 0, (size_t)f->len + 1);
        memset(repl, 0xff, sizeof(int32_t) * (nregs + 1)); // -1: none
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
            {
                is_target[f->code[pc].k] = 1;
            }
        }
        // another round is only worth it when something may have changed what an earlier
        // instruction saw: a deleted edge (a phi may have lost an operand), or a fact that came
        // after a phi that reads it by a back edge
        int again = 0, learned = 0, back = 0, unreachable = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            MirInst *i = &f->code[pc];
            const MirInfo *info = &mir_info[i->op];
            if (is_target[pc])
            {
                unreachable = 0;
            }
            if (unreachable)
            {
                dead[pc] = 1;
                again = 1;
                continue;
            }
            if (i->op == MIR_phi)
            {
                int32_t *ops = f->phi_ops + i->k;
                int32_t same = -1, nalive = 0, differ = 0, allknown = 1;
                int64_t v = 0;
                for (int32_t j = 0; j < ops[0]; j++)
                {
                    int32_t r = resolve_to(repl, ops[2 + 2 * j]);
                    learned |= r != ops[2 + 2 * j]; // (code that changed: the later rounds may see more)
                    ops[2 + 2 * j] = r;
                    uint32_t e = (uint32_t)ops[1 + 2 * j];
                    back |= e >= pc;
                    if ((e < pc && dead[e]) || r == i->d)
                    {
                        continue; // the edge is gone, or it brings the phi itself
                    }
                    nalive++;
                    differ |= same >= 0 && same != r;
                    same = r;
                    if (!known[r] || (nalive > 1 && val[r] != v))
                    {
                        allknown = 0;
                    }
                    v = val[r];
                }
                if (nalive > 0 && !differ && i->d != 0)
                {
                    repl[i->d] = same; // one value: the phi is that register
                }
                else if (nalive > 0 && allknown && i->d != 0)
                {
                    known[i->d] = 1;
                    val[i->d] = v;
                }
                continue;
            }
            int32_t *slot[3] = {&i->d, &i->a, &i->b};
            int all = 1;
            for (int sl = 1; sl < 3; sl++)
            {
                if (info->role[sl] == MIR_ROLE_R)
                {
                    int32_t r = resolve_to(repl, *slot[sl]);
                    learned |= r != *slot[sl];
                    *slot[sl] = r;
                    all &= known[r];
                }
            }
            int64_t a = info->role[1] == MIR_ROLE_R ? val[i->a] : 0;
            int64_t b = info->role[2] == MIR_ROLE_R ? val[i->b] : 0;
            if (info->kind == MIR_KIND_VAL && info->role[0] == MIR_ROLE_W && i->d != 0)
            {
                if (i->op == MIR_const)
                {
                    known[i->d] = 1;
                    val[i->d] = i->k;
                }
                else if (all && info->fold)
                {
                    int64_t v = fold_eval((MirOp)i->op, a, b, i->k);
                    *i = (MirInst){MIR_const, i->d, 0, 0, v};
                    known[i->d] = 1;
                    val[i->d] = v;
                    learned = 1;
                }
                else if (i->op == MIR_move && i->a != 0)
                {
                    repl[i->d] = i->a; // a copy: its readers read the source
                }
            }
            else if (info->kind == MIR_KIND_CTL && all && info->fold)
            {
                if (!fold_taken((MirOp)i->op, a, b, i->k))
                {
                    dead[pc] = 1; // never taken: a fall through
                    again = 1;
                }
                else
                {
                    again |= i->op != MIR_jump;
                    *i = (MirInst){MIR_jump, 0, 0, 0, i->k}; // always taken: what follows is dead
                    unreachable = 1;
                }
            }
        }
        again |= back && learned;
        if (again)
        {
            total = mir_compact(f, dead);
        }
        if (!again)
        {
            break;
        }
    }
    free(known);
    free(val);
    free(repl);
    free(is_target);
    free(dead);
    return total;
}

uint32_t mir_fold(MirFunc *f)
{
    if (f->ssa)
    {
        return fold_ssa(f);
    }
    uint8_t *known = calloc(f->nregs, 1);
    int64_t *val = calloc(f->nregs, sizeof(int64_t));
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    uint8_t *dead = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[pc].k] = 1;
        }
    }
    int unreachable = 0; // after a branch that is always taken, up to the next target
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        if (is_target[pc])
        {
            memset(known, 0, f->nregs); // other paths arrive here
            unreachable = 0;
        }
        if (unreachable)
        {
            dead[pc] = 1;
            continue;
        }
        int32_t reg[3] = {i->d, i->a, i->b};
        int all = 1;
        for (int s = 0; s < 3; s++)
        {
            if (info->role[s] == MIR_ROLE_R && !known[reg[s]])
            {
                all = 0;
            }
        }
        int64_t a = info->role[1] == MIR_ROLE_R ? val[i->a] : 0;
        int64_t b = info->role[2] == MIR_ROLE_R ? val[i->b] : 0;
        if (info->kind == MIR_KIND_VAL)
        {
            if (all && info->fold)
            {
                int64_t v = fold_eval((MirOp)i->op, a, b, i->k);
                *i = (MirInst){MIR_const, i->d, 0, 0, v};
                known[i->d] = 1;
                val[i->d] = v;
            }
            else if (info->role[0] == MIR_ROLE_W)
            {
                known[i->d] = 0;
            }
        }
        else if (info->kind == MIR_KIND_CTL && all && info->fold)
        {
            if (!fold_taken((MirOp)i->op, a, b, i->k))
            {
                dead[pc] = 1; // never taken: a fall through
            }
            else
            {
                *i = (MirInst){MIR_jump, 0, 0, 0, i->k}; // always taken: what follows is dead
                unreachable = 1;
            }
        }
    }
    uint32_t n = mir_compact(f, dead);
    free(known);
    free(val);
    free(is_target);
    free(dead);
    return n;
}

// The same over the SSA form: what the result, a store, a branch or a stop reaches is alive, and
// the rest goes, a phi and the operands only it reads included (a cycle of phis is not alive by
// reading itself).
static uint32_t dce_ssa(MirFunc *f)
{
    int32_t *defpc = malloc(sizeof(int32_t) * (f->nregs + 1));
    uint8_t *live = calloc((size_t)f->len + 1, 1);
    uint32_t *stack = malloc(sizeof(uint32_t) * ((size_t)f->len + 1)), n = 0;
    for (uint32_t r = 0; r <= f->nregs; r++)
    {
        defpc[r] = -1;
    }
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        if (info->role[0] == MIR_ROLE_W && i->d != 0)
        {
            defpc[i->d] = (int32_t)pc;
        }
    }
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        // a root: it does something besides yield a value nobody may read (r0 is the result)
        if (info->kind != MIR_KIND_VAL || info->role[0] != MIR_ROLE_W ||
            (info->fx & (MIR_FX_MEMW | MIR_FX_CTRL)) || i->d == 0)
        {
            live[pc] = 1;
            stack[n++] = pc;
        }
    }
    while (n)
    {
        const MirInst *i = &f->code[stack[--n]];
        const MirInfo *info = &mir_info[i->op];
        int32_t reg[3] = {i->d, i->a, i->b};
        for (int s = 1; s < 3; s++)
        {
            int32_t d = info->role[s] == MIR_ROLE_R ? defpc[reg[s]] : -1;
            if (d >= 0 && !live[d])
            {
                live[d] = 1;
                stack[n++] = (uint32_t)d;
            }
        }
        if (i->op == MIR_phi)
        {
            const int32_t *ops = f->phi_ops + i->k;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                int32_t d = defpc[ops[2 + 2 * j]];
                if (d >= 0 && !live[d])
                {
                    live[d] = 1;
                    stack[n++] = (uint32_t)d;
                }
            }
        }
    }
    uint8_t *dead = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        dead[pc] = !live[pc];
    }
    uint32_t len = mir_compact(f, dead);
    free(defpc);
    free(live);
    free(stack);
    free(dead);
    return len;
}

uint32_t mir_dce(MirFunc *f)
{
    if (f->ssa)
    {
        return dce_ssa(f);
    }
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
