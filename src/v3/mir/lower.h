// lower.h (v3): the checked program to MIR (docs/v3.md §3 items 6-8). The lowering reads what the
// check knows through typed.h and writes the program of mir.h: every function reachable from
// `main`, the data its strings and module variables need, and the messages of its stops.
//
// It optimizes as it builds: a value computed from constants is a constant, a branch on a
// constant is not emitted, and what follows a jump that always happens is skipped (fold = 1).
// fold is a mask: 1 folds while building, 2 runs fold.c's passes on each finished function; 0
// builds the plain code, which is what both are measured against.
#ifndef MODAL_V3_LOWER_H
#define MODAL_V3_LOWER_H

#include "v3/mir/mir.h"
#include "v3/sema/typed.h"

typedef struct
{
    uint32_t funcs;   // functions lowered (those main reaches)
    uint32_t insts;   // MIR instructions of the whole program, at the end
    uint32_t reached; // functions the reach pass found before lowering
} LowerStats;

// Lowers the program a check_set checked (typed_open of its checker). Returns 0 and fills *out; or 1 when the program
// holds a construct the lowering does not cover yet, with *why naming it (nothing is written).
int lower_program(const Typed *t, int fold, MirProgram *out, LowerStats *stats, const char **why);

#endif
