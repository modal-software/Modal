// gate.h (v3): the gate, by which every line of a function goes on its way to the machine code
// (docs/nova-arquitetura.md §4). It reads the tape that the lowering wrote, in SSA form, once and
// forward, and writes another: what is known is a number, what was computed is not computed again,
// a check that cannot fail is not there, what does not change in a loop is before it, and a short
// function is read in the place of its call.
#ifndef MODAL_V3_GATE_H
#define MODAL_V3_GATE_H

#include "v3/mir/mir.h"

// What can be copied: the tape of function `fn` as the lowering left it, or NULL. (Who gives it
// knows by this what the function being made depends on.)
typedef const MirFunc *(*GateTape)(void *ctx, uint32_t fn);

typedef struct
{
    GateTape tape; // NULL: nobody is copied
    void *ctx;
} GateFrom;

// Can f be read in the place of a call of it, as far as its own lines say? (MirFunc.brief)
void mir_gate_note(MirFunc *f);
// The function as it is to run: no longer in SSA form, its code in REGION_LOWER.
MirFunc mir_gate(const MirFunc *f, const GateFrom *from);

#endif
