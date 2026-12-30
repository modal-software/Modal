// backward.h (v3): where each value of a function is while the function runs, decided while its
// code is written from the last instruction to the first (x64.c). Read that way, the first time a
// value is seen is its last use, and the instruction that makes it is where it ends.
//
// One pass forward goes ahead (back_read): who is written more than once, where the jumps go, how
// many calls come before each instruction, and, when a loop closes, which values it needs from
// outside: they are alive in all of it, and backward that must be known at its end.
//
// A value has at most two places: a register, and a home in the frame. A value that is `kept` has
// every write of it in its home too, so it can leave its register at any point: the code from there
// on loads it (BackLoad), and what comes before finds it at home. A value with no home stays in one
// register from its first write to its last read. Half the registers are given back by whoever is
// called: a value that a call finds alive goes in one of them, or is kept.
//
// What it takes for granted, of code that the lowering made: on every path a value is written
// before it is read, and its first write comes before its reads in the order of the code. A loop
// that is entered in the middle is not of that kind: then no value gets a register (`plain`).
#ifndef MODAL_V3_BACKWARD_H
#define MODAL_V3_BACKWARD_H

#include "v3/mir/mir.h"

typedef enum
{
    VAL_ASK,    // (not asked yet: back_kind)
    VAL_VAR,    // in a register, in the frame, or in both
    VAL_NUMBER, // always k: whoever reads it says it
    VAL_FRAME,  // always the address k in the function's own memory
} ValKind;

enum
{
    REG_NONE = 0xff,
    REG_MOST = 16,   // no machine here has more to give
    COPY_SMALL = 64, // a copy of up to this many bytes is made in place, and calls nothing
};
#define NOWHERE UINT32_MAX

// Places in the code are counted from 1, so that 0 is the entry, where the parameters are written.
typedef struct
{
    int64_t k;
    uint32_t def;                  // the instruction that writes it first (NOWHERE: the caller)
    uint32_t first, last_def;      // the places of its first and last writes
    uint32_t calls;                // how many calls come before it is there
    uint32_t reads, weight, stamp; // weight: its reads, those in a loop for more
    uint32_t slot;                 // its home (NOWHERE: none)
    uint8_t kind, many;            // many: more than one instruction writes it
    uint8_t crosses;               // a call finds it alive
    uint8_t kept, reg;
} BackVal;

typedef struct
{
    uint32_t calls;     // before it
    uint32_t from;      // the first that jumps here from above (NOWHERE: none)
    uint32_t state;     // where the values are, for who jumps here
    uint32_t args : 28; // of a call: how many values were given since the last one
    uint32_t top : 1;   // a loop starts here
    uint32_t skip : 1;  // it is part of the tail call before it
    uint32_t tail : 1;
} BackAt;

typedef struct
{
    uint32_t top, end;    // (end NOWHERE: another jump to the same top came after)
    uint32_t keep, keeps; // the values it needs from outside
    uint32_t parent;
    uint32_t has[REG_MOST]; // where they are when it goes round
} BackLoop;

typedef struct
{
    uint32_t has[REG_MOST];
} BackState;

typedef struct
{
    uint8_t reg;
    uint32_t val;
} BackLoad;

// The registers to be given: first those a call leaves as it wants, then those it gives back. Of
// these a function uses the first ones only.
typedef struct
{
    uint8_t free[REG_MOST], saved[REG_MOST];
    uint32_t nfree, nsaved, nargs; // nargs: how many values are given in registers (args)
    uint8_t args[REG_MOST];
    uint64_t data, bss;
} BackMachine;

typedef struct
{
    const BackMachine *machine;
    const MirFunc *f;
    BackVal *val;
    BackAt *at;
    BackLoop *loop;
    BackState *state;
    uint32_t *keep;
    uint32_t nloop, nstate, nkeep, stamp;
    uint32_t vals, ats, loops, states, keeps; // what there is room for
    uint32_t ncross, calls, to_end;
    uint8_t result; // every write of register 0 is where the function returns
    uint8_t plain;
    uint8_t guards;    // it has a boundary: a stop comes back there with no register given back
    uint32_t jump_at;  // the first place nobody goes on from (NOWHERE: none)
    uint32_t stack_at; // where it asks whether the stack is full (NOWHERE: it does not)
    // now:
    uint32_t has[REG_MOST]; // the value in each register
    uint32_t in_loop;       // the innermost (NOWHERE: none)
    uint32_t next_loop;
    uint32_t locked; // registers the instruction being made reads
    uint32_t nslots, budget,
        used; // of the registers that are given back: how many may be, and are, used
    BackLoad load[2 * REG_MOST]; // to be written after the instruction being made
    uint32_t nload;
    uint8_t lost; // something is not as it was taken for: it is to be made again, plain
} Back;

// Does it call somebody who comes back, and leaves only half the registers as they were?
int back_is_call(const MirInst *i);
int back_compares(int op); // it can be one with the branch that reads it

void back_read(Back *b, const BackMachine *m, const MirFunc *f, int plain, int tails);
void back_end(Back *b);
ValKind back_kind(Back *b, uint32_t v);

void back_keep(Back *b, uint32_t v); // it has a home from now on
// The register of v, which instruction pc reads: the one it has, or one from here up (REG_NONE: it
// is read from its home). hint: the best one, if it is free.
uint8_t back_need(Back *b, uint32_t v, uint32_t pc, uint8_t hint);
void back_free(Back *b, uint32_t v);        // above here it is not there
void back_leave(Back *b, uint32_t reg);     // what is in reg is loaded after this
void back_enter_loop(Back *b, uint32_t pc); // if pc jumps back to the top of one, the last to do it
void back_loop_top(Back *b, uint32_t pc);   // ... and is its top
int back_state(Back *b, uint32_t pc);       // for who jumps to pc. 0: into the middle of a loop
// What is to be loaded on the way from pc to the instruction `to`, which is made already or is a
// loop's top.
uint32_t back_edge(Back *b, uint32_t pc, uint32_t to, BackLoad out[REG_MOST]);

static inline int back_fits(int64_t k)
{
    return k >= INT32_MIN && k <= INT32_MAX;
}

static inline int back_label(const Back *b, uint32_t pc)
{
    return b->at[pc].top || b->at[pc].from != NOWHERE;
}

#endif
