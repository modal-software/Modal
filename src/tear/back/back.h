// back.h: the backward: from the tape to machine code, reading the tape from its last line to its
// first. Read that way, the first time a value is seen is its last use, and the line that makes it
// is where it ends: so registers, what nobody uses, and which instructions join are answered in one
// reading.
//
// What it gives is a piece: bytes that work anywhere, with a hole wherever they name something that
// is not in them. The piece is memory of the run (tear_keep_bytes).
#ifndef TEAR_BACK_H
#define TEAR_BACK_H

#include "tear/tape/line.h"
#include "tear/work/strand.h"

typedef struct
{
    enum
    {
        HOLE_CALL,     // how far it is from the end of the field to the function `who`
        HOLE_JUMP,     // the same, and this function has already given its stack back
        HOLE_FUNC,     // the same, and it is not run here: only its address is taken
        HOLE_DATA,     // ... to the piece of data `who`, and `add` bytes more
        HOLE_DATA_LOW, // the address itself of the piece of data, in 32 bits, and `add` more
    } kind;
    uint32_t at; // of the 4 bytes, from the start of the piece
    int64_t add;
    uint64_t who;
} TearHole;

typedef struct
{
    uint32_t at; // the instruction the processor refuses
    uint32_t why, place;
    int32_t number; // (as in GateSite)
} TearStop;

// What the backward says it did, for who does not trust it (tear/prove): where the code of each
// line begins, and where its value is when it is made (a register, 16 and up a word of the frame,
// -1: nobody reads it, and it was not made).
typedef struct
{
    uint32_t at;
    int32_t place;
} TearMark;

typedef struct
{
    const uint8_t *code;
    const TearHole *hole;
    const TearStop *stop;
    const TearMark *mark; // of each line of the tape (NULL: BACK_MARKS was not asked)
    uint32_t size, nhole, nstop;
    uint32_t stack; // the bytes of stack a call of it takes, but for whom it calls
    uint32_t begin; // where it is entered: before it are the stops and the texts
} TearPiece;

enum
{
    BACK_PLAIN = 1, // every value lives in the frame: the simple route
    BACK_MARKS = 2,
};
const TearPiece *tear_backward(TearAt *a, const TearTape *t, int how);

#endif
