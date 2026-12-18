// mir.c (v3): the instruction table as data (names, roles, effects) from defs/mir.def.
#include "v3/mir/mir.h"

#define MIR_ROLE_(r) MIR_ROLE_##r
#define MIR_FX_(e) MIR_FX_##e
#define MIR_KIND_(k) MIR_KIND_##k
#define MIR_FOLD_YES 1
#define MIR_FOLD_NO 0

const MirInfo mir_info[MIR__COUNT] = {
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...)                                            \
    [MIR_##name] = {#name,                                                                         \
                    MIR_KIND_(kind),                                                               \
                    {MIR_ROLE_(d), MIR_ROLE_(a), MIR_ROLE_(b), MIR_ROLE_(k)},                      \
                    MIR_FX_(fx),                                                                   \
                    MIR_FOLD_##fold},
#include "v3/defs/mir.def"
#undef MIR_INST
};
