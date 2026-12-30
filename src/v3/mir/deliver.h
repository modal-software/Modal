// deliver.h (v3): the program as a file that runs by itself: an x86-64 ELF for Linux, with no cc,
// no linker, no libc, and none of the compiler in it.
#ifndef MODAL_V3_DELIVER_H
#define MODAL_V3_DELIVER_H

#include "v3/mir/mir.h"

typedef struct
{
    uint32_t bytes, headers, data, house, code, tables; // (tables: the messages and the names)
    uint32_t funcs, of;                                 // the functions in it, and in the program
    uint32_t msgs;
    int ran; // the program ran to its end while it was made: the file writes what it wrote
} DeliverStats;

typedef struct
{
    // The most instructions and nested calls for running a program that asks nothing of the system
    // while the file is made (0: it is not tried).
    uint64_t steps;
    uint32_t depth;
    int small; // the functions are made twice, for the ends of each to take only what they need
} DeliverHow;

// The bytes of the file (malloc), *len of them. NULL: *why says what this file cannot be made of.
uint8_t *deliver_make(const MirProgram *p, const DeliverHow *how, Tear *tear, size_t *len,
                      DeliverStats *stats, const char **why);

// Writes it at `path`, for whoever may read it to run it. The file takes the place of what was
// there when it is whole. 0: *why.
int deliver_write(const char *path, const uint8_t *bytes, size_t len, const char **why);

#endif
