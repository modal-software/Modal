// vector.h (v2): which loops can take several elements at a time (native backend, study R99).
#ifndef MODAL_V2_VECTOR_H
#define MODAL_V2_VECTOR_H

#include "v2/compiler/backend/native/regalloc.h"

#define VEC_BODY 24 // instructions of a loop looked at, from its label to its jump back
#define VEC_SUMS 3  // sums a loop may keep

// What one step does, on 16 bytes of elements at a time. A step is named by its place in `step`.
typedef enum
{
    VS_LOAD, // the elements at base + i * size + disp
    VS_SAME, // the same value in every lane: slot `base`, or the constant `imm` when it is RA_NOWHERE
    VS_ADD,  // a + b, lane by lane
    VS_SUB,  // a - b
    VS_SUM,  // sum `to` += a
    VS_LESS, // sum `to` -= a
} VecOp;

#define RA_NOWHERE UINT32_MAX

typedef struct
{
    uint8_t op; // VecOp
    uint8_t a, b, to;
    uint8_t uses; // steps that read it
    MirSlot base;
    int32_t disp;
    uint64_t imm;
} VecStep;

// A loop over i that only adds up what it reads: i, i + 1, ... below n (or until it is n: the same
// when it starts below). It runs at least once when it is entered, as the scalar code does.
typedef struct
{
    MirSlot i;
    MirSlot n; // RA_NOWHERE: it is the constant limit
    uint64_t limit;
    uint8_t elem; // the variant of the elements
    int wide;     // the sums have 64-bit lanes, wider than the elements
    int nsteps, nsums;
    VecStep step[VEC_BODY];
    struct
    {
        MirSlot s;
        uint8_t var;
    } sum[VEC_SUMS];
} VecLoop;

// Is the loop whose label is at code[at] one? Nothing in it may write memory, call, stop or leave
// before its test, so reading elements ahead reads only what the loop would have read: `i` goes
// through all of them. `code`: after register allocation (names, regalloc.h).
int vec_loop(const MirInst *code, size_t n, size_t at, VecLoop *out);

#endif // MODAL_V2_VECTOR_H
