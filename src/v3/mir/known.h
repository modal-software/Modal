// known.h (v3): a call whose arguments are all known, of a function that works on nothing but them
// and its own memory, is run while compiling, and what it gives takes its place
// (docs/nova-arquitetura.md §8.1). Loops and calls inside it run too. It is given up, and the call
// stays, when it stops, reads or writes anything that is not its own, or takes more lines than
// there are: the budget counts lines, and not time, so the program is the same on any machine.
#ifndef MODAL_V3_KNOWN_H
#define MODAL_V3_KNOWN_H

#include "v3/mir/gate.h"

enum
{
    KNOWN_ARGS = 16,
    KNOWN_LINES = 96,   // of a function that may be run
    KNOWN_TRY = 2048,   // the lines run for one call
    KNOWN_STEPS = 8192, // ... and for one function being compiled, those given up included
};

typedef struct
{
    uint32_t steps; // what is left
    uint8_t *mem;   // of those that run (NULL: nobody did yet)
    int64_t *regs;
} Known;

// Does f do only what can be done here, as far as its own lines say? (MirFunc.alone)
void mir_known_note(MirFunc *f);
// 1: it is *out.
int mir_known(const GateFrom *from, uint32_t fn, const int64_t *args, uint32_t nargs, Known *k,
              int64_t *out);

#endif
