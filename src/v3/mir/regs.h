// regs.h (v3): where each value of a function is while the function runs. The cut (x64.c) asks for
// this before it writes the function's code: which values are in a register and from where to
// where, which have a place in the frame, and which need neither, because the instruction that
// reads them can say them itself (a number, an address in the frame, a sum inside an address).
//
// The code between two calls is a stretch: a call leaves nothing in the registers. A value that a
// call finds alive has a home in the frame, always up to date (every write of it goes there too),
// and in a stretch that reads it, it is loaded once: before the loop that reads it, not in it.
// Any other value is only in its register. So a loop without calls gets registers whatever the
// function around it does.
//
// Nothing is solved to a fixed point. It is one pass forward (who is written once, where the
// loops are), one backward (who reads what, and from where to where), and one over the places
// where a value starts to need a register. All linear, but for the loops around a value's ends.
//
// What it takes for granted, of code that the lowering made: a value is written before it is read
// on every path, and a value written once is written before, in the order of the code, it is read.
// A loop that is entered in the middle is not of that kind: then no value gets a register.
#ifndef MODAL_V3_REGS_H
#define MODAL_V3_REGS_H

#include "v3/mir/mir.h"

typedef enum
{
    VAL_VAR,    // in a register, in the frame, or in both
    VAL_NUMBER, // always k: whoever reads it says it
    VAL_FRAME,  // always the address k in the function's own memory
    VAL_PART,   // computed by whoever reads it, inside an address
    VAL_RESULT, // read by the `move 0` right after it: it is where a function's result is left
} ValKind;

enum
{
    REG_NONE = 0xff,
    REG_MANY = 16,   // no machine here has more to give
    COPY_SMALL = 64, // a copy of up to this many bytes is made in place, and calls nothing
};
#define NOWHERE UINT32_MAX

typedef struct
{
    int64_t k;
    uint32_t def; // the instruction that writes it, when only one does (NOWHERE: the caller)
    // where it is written or read, from 1 on (0: before the first instruction)
    uint32_t first, last;
    uint32_t last_loop;
    uint32_t first_run, span_run; // the stretch of `first`, and that of `span`
    uint32_t span;
    uint32_t read_from, read_to;
    uint32_t next_def;
    uint32_t slot; // NOWHERE: it has no place in the frame
    uint8_t ndef, kind;
    uint8_t read, whole; // somebody reads it; and somebody who cannot compute it
    uint8_t indexed;     // a reader adds to it a value times a power, in an address
    uint8_t kept;        // every write goes to the frame too
} RegVal;

// A value in a stretch, from the first place there that needs it to the last.
typedef struct
{
    uint32_t val, from, to;
    uint32_t next; // the next one that starts at the same instruction
    uint32_t from_loop, to_loop;
    uint32_t reads, weight;
    uint8_t reg;
    uint8_t starts_written, load; // load: its home has it before `from`
} RegSpan;

typedef struct
{
    uint32_t spans;              // those that start here
    uint32_t run, helps;         // how many calls, and calls of C, come before it
    uint32_t jump_from, jump_to; // the first and the last that jumps here (none: from > to)
    uint32_t loop_end;           // the last that jumps back here (0: none)
    uint8_t skip;                // nothing is to be written for it
    uint8_t fused;               // a comparison that the branch after it reads: one instruction
    uint8_t after_result;        // register 0 is written just before it
} RegAt;

typedef struct
{
    uint32_t top, end, parent, depth;
    uint8_t calls;
} RegLoop;

typedef struct
{
    RegVal *val;
    RegAt *at;
    RegSpan *span;
    RegLoop *loop;
    uint32_t nspan, nloop;
    uint32_t nslots;
    uint8_t result;                   // 1: every write of register 0 is where the function returns
    uint8_t plain;                    // 1: no value got a register
    uint32_t vals, ats, spans, loops; // what there is room for
} Regs;

// What the machine has: registers by number, the ones a C function gives back as they were in
// `saved`, in the order they are taken; and where the program's data and variables are.
typedef struct
{
    uint8_t order[REG_MANY], turn[REG_MANY]; // turn: where in the order each one is
    uint32_t n, saved;
    uint64_t data, bss;
} RegMachine;

void regs_plan(Regs *r, const RegMachine *m, const MirFunc *f);
void regs_end(Regs *r);

typedef enum
{
    LEAVES_ALL,   // the registers as they were
    LEAVES_SAVED, // a C function: those it must give back
    LEAVES_NONE,  // a function of the program
} RegLeaves;
RegLeaves regs_after(const MirInst *i);

// Is v a value times 2, 4 or 8, written once? (which value, and the power)
int regs_scaled(const Regs *r, const MirFunc *f, uint32_t v, uint32_t *of, uint32_t *power);
static inline int regs_is_number(const Regs *r, int32_t v)
{
    return r->val[v].kind == VAL_NUMBER;
}
static inline int regs_fits(int64_t k)
{
    return k >= INT32_MIN && k <= INT32_MAX;
}

#endif
