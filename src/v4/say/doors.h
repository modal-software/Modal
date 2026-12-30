// doors.h: what a program asks of the system: to write, to end, and to be told that the processor
// refused an instruction. A door is a function like any other, but its text is not Modal: it is
// written straight to the gate (doors.c), and goes through the same backward and the same finish.
// A program has only those it reaches.
#ifndef V4_SAY_DOORS_H
#define V4_SAY_DOORS_H

#include "v4/program.h"

// The number of a door is program->nitem + one of these.
enum
{
    DOOR_TEXT,   // (address, bytes): printed
    DOOR_COUNT,  // (u64)
    DOOR_NUMBER, // (i64)
    DOOR_BOOL,   // (bool)
    DOOR_ERROR,  // (error): its name is printed
    DOOR_SAME,   // (address, address, bytes): are they equal? (a bool)
    DOOR_FLUSH,  // what was printed goes out
    DOOR_FAILS,  // (address, bytes): said where errors are, and the program ends
    DOOR_WHOSE,  // (address): where the table of functions has who holds it, or 0
    // Who hears that the processor refused: in a program with places to stop, in one that may fill
    // the stack, in one with both.
    DOOR_HEARS,
    DOOR_HEARS_FULL = DOOR_HEARS + 2,
    // The way in, for a program that: prints nothing; prints; may stop; may fill the stack; both.
    DOOR_QUIET = DOOR_HEARS + 3,
    DOOR_IN,
    DOOR_IN_STOPS,
    DOOR_IN_FULL,
    DOOR_IN_BOTH,
    DOORS
};

// The pieces of data after those of the items (program->nitem + ...).
enum
{
    DATA_WAITS,     // how many bytes wait to go out; to where (0: the output, 1: the errors)
    DATA_WAITING,   // ... and they
    DATA_PLACES,    // DATA_STOPS: line, column, why, number
    DATA_WHO,       // DATA_FUNCTIONS: line, column, 0, 1 (a door: 0, 0, 0, 1)
    DATA_ALTERNATE, // the stack for when the stack is full
    DATAS
};

#define WAITING_SIZE 4096
#define ALTERNATE_SIZE 16384
#define STACK_SIZE (64 << 20) // of a program that may need a lot of it
#define STACK_GIVEN (4 << 20) // up to here, what the system gives is enough

// Writes the door to g. 0: this program does not have it.
int door_read(Gate *g, TearAt *a, const Program *p, uint32_t which);

#endif
