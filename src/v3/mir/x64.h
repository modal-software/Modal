// x64.h (v3): the machine code of one function, for x86-64. Where its values are is regs.h's; what
// it needs to know of the program is X64Program, the same for every function, so that a function's
// code is a product of the function alone. The calls are left open: x64_make says where each one
// is.
#ifndef MODAL_V3_X64_H
#define MODAL_V3_X64_H

#include "v3/mir/regs.h"

typedef struct
{
    uint32_t at, fn; // the 32-bit field of a call, and whom it calls
} X64Call;

typedef struct
{
    const void *run;         // what a help is given first (cut.c, Run)
    uint32_t boundary, keep; // ... and where its open boundary is in it
    uint64_t limit;          // the frame of a recursion ends below it
    uint64_t data, bss;
    const uint64_t *help; // by instruction: the function that does what the code itself does not
    int poison;           // every call is followed by a wrong value in every register (a check)
} X64Program;

typedef struct
{
    uint32_t at, to, from; // the 32-bit field of a jump, and its two instructions
} X64Jump;

typedef struct
{
    uint32_t start, loaded; // before and after what is loaded for who comes from elsewhere
    uint32_t from, to;      // who comes from between these has it all
} X64Label;

typedef struct
{
    uint8_t *code; // of the last function made: len bytes
    size_t len, cap;
    X64Call *calls;
    uint32_t ncalls;
    int64_t size; // of its frame
    // while it is made:
    const MirFunc *f;
    const X64Program *p;
    X64Jump *jumps;
    X64Label *label;
    MirInst *turned; // the function with its calls of itself as jumps
    uint32_t *moved;
    uint8_t *in; // the register each value is in, now
    uint8_t *is_target;
    uint32_t njumps, insts, vals, turns;
    uint32_t active[REG_MANY]; // the span that has each register, now
    int64_t memory;            // where the function's own memory is in the frame
    uint32_t cold_at;          // the jump to the stop when the stack is full
    Regs regs;
} X64;

// Returns 0 when the function has something that machine code is not made of yet. fn: its number.
int x64_make(X64 *m, const X64Program *p, const MirFunc *f, uint32_t fn);
size_t x64_frame_most(const MirFunc *f);
void x64_end(X64 *m);

#endif
