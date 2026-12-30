// x64.h (v3): the machine code of one function, for x86-64. Where its values are is backward.h's;
// what it needs to know of the program is X64Program, the same for every function, so that a
// function's code is a product of the function alone. What it calls has no place yet: each call is
// a hole, a distance that whoever puts the functions in their places fills (cut.c, deliver.c), and
// X64Made says where each one is.
#ifndef MODAL_V3_X64_H
#define MODAL_V3_X64_H

#include "v3/mir/mir.h"

typedef struct
{
    uint32_t at, fn; // the 32-bit field of a call, and whom it calls: a function of the program, or
                     // X64_HELP and an instruction, for what does that instruction outside the code
} X64Call;
#define X64_HELP (1u << 31)

// What is called for an instruction finds a, b and k in rsi, rdx and rcx (in the place of b, for
// trap_str and hold_str, how many pairs were given; for a sink, k is where its function is), and in
// rdi the end of the caller's frame, where the values given since the last call are from the second
// word on. It gives its result in rax, and rdi, rbx, rbp and r12 to r15 as they were.

typedef struct
{
    const void *run;         // the program while it runs (cut.c, Run)
    uint32_t boundary, keep; // ... and where its open boundary is in it
    int32_t margin; // the frames grow up and the hardware's stack down, in one memory: less than
                    // this between them, and a function that checks says that the stack is full
    uint64_t data, bss;
    const uint8_t *help; // by instruction: there is who does it outside the code
    int exact;           // the ends of a function take only the bytes they need: it is made twice
    int poison;          // every call is followed by a wrong value in every register (a check)
    int plain;           // no value is in a register (a check)
} X64Program;

typedef struct
{
    uint8_t *code; // (until the next function is made)
    size_t len;
    const X64Call *calls;
    uint32_t ncalls;
    int64_t stack; // what it takes of the stack: its frame, and what it pushes
} X64Made;

typedef struct X64 X64;
// *m: what it works with, made the first time. fn: the function's number. 0: it has something that
// machine code is not made of yet.
int x64_make(X64 **m, const X64Program *p, const MirFunc *f, uint32_t fn, X64Made *out);
size_t x64_frame_most(const MirFunc *f);
void x64_end(X64 *m);

#endif
