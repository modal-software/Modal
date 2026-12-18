// interp.c (v3): the MIR interpreter (comptime). Every case comes from defs/mir.def.
#include "v3/mir/mir.h"

#include <stdio.h>
#include <stdlib.h>

int64_t mir_interp(const MirFunc *f, int64_t *regs)
{
    const MirInst *code = f->code;
    uint32_t pc = 0;
    while (pc < f->len)
    {
        const MirInst *i = &code[pc++];
#define A (regs[i->a])
#define B (regs[i->b])
#define K (i->k)
#define MIR_RUN_VAL(...) regs[i->d] = (__VA_ARGS__)
#define MIR_RUN_EFF(...) __VA_ARGS__
#define MIR_RUN_CTL(...)                                                                           \
    if (__VA_ARGS__)                                                                               \
    pc = (uint32_t)i->k
        switch ((MirOp)i->op)
        {
// the instructions that need their program (effects *_RT) have no case: see defs/mir.def
#define MIR_CASE(name, kind, ...)                                                                  \
    case MIR_##name:                                                                               \
        MIR_RUN_##kind(__VA_ARGS__);                                                               \
        break;
#define MIR_CASE_NONE(...) MIR_CASE(__VA_ARGS__)
#define MIR_CASE_MEMR(...) MIR_CASE(__VA_ARGS__)
#define MIR_CASE_MEMW(...) MIR_CASE(__VA_ARGS__)
#define MIR_CASE_CTRL(...) MIR_CASE(__VA_ARGS__)
#define MIR_CASE_NONE_RT(...)
#define MIR_CASE_MEMW_RT(...)
#define MIR_CASE_CTRL_RT(...)
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...) MIR_CASE_##fx(name, kind, __VA_ARGS__)
#include "v3/defs/mir.def"
#undef MIR_INST
        default:
            fprintf(stderr, "mir_interp: %s needs its program to run in\n", mir_info[i->op].name);
            abort();
        }
#undef MIR_RUN_VAL
#undef MIR_RUN_CTL
#undef MIR_RUN_EFF
#undef A
#undef B
#undef K
    }
    return regs[0];
}
