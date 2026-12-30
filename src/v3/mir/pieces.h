// pieces.h (v3): the machine code of every function of a program, made by jobs of the engine, each
// in the memory of the worker that made it. No function has a place yet: whoever gives them theirs
// copies each there and fills its holes (cut.c, in memory; deliver.c, in a file).
#ifndef MODAL_V3_PIECES_H
#define MODAL_V3_PIECES_H

#include "tear/tear.h"
#include "v3/mir/x64.h"

typedef struct
{
    const uint8_t *code;
    const X64Call *calls;
    uint32_t size, ncalls;
    int64_t stack;
} Piece;

typedef struct Pieces Pieces;
// NULL: some function has what machine code is not made of yet.
Pieces *pieces_make(const X64Program *with, const MirProgram *p, Tear *tear);
const Piece *pieces_of(const Pieces *s); // by function
void pieces_end(Pieces *s);

#endif
