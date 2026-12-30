// walk.h: does what a tape says, line by line, with no machine code. It is what runs while
// compiling (a constant that is computed), and the second opinion on what the backward makes. It
// runs the same lines of the table of operations, reads only what the guest hands to it, and its
// limits are in lines, so the answer is the same on every machine.
#ifndef TEAR_TAPE_WALK_H
#define TEAR_TAPE_WALK_H

#include "tear/tape/line.h"
#include "tear/work/strand.h"

#define WALK_FIRST UINT64_MAX

typedef enum
{
    WALK_DONE,
    WALK_STOPPED, // at a BOUND or a DIV: `site`
    WALK_LONG,    // more than `lines`
    WALK_DEEP,    // more than `calls`, one inside another
    WALK_CANNOT,  // it needs what only the program has: `line`
} WalkEnd;

typedef struct
{
    void *ctx;
    const TearTape *(*tape)(void *ctx, uint64_t who);     // whom a CALL calls (NULL: it cannot be)
    void *(*data)(void *ctx, uint32_t which, int writes); // (NULL: it cannot be)
    uint64_t lines;
    uint32_t calls;
    // what happened:
    WalkEnd end;
    const TearLine *line; // where it ended early; when WALK_STOPPED, the SITE
    uint64_t in;          // ... in which function (WALK_FIRST: the one that was given)
    int64_t value;
} TearWalk;

// Runs t with the arguments, and tells how it ended. Its memory is of the step.
WalkEnd tear_walk(TearAt *a, TearWalk *w, const TearTape *t, const int64_t *arg);

#endif
