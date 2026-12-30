// keep.h (v3): --run --keep FILE: the program is written to FILE, as --out writes it
// (mir/deliver.h), and run from there; and the next time that this is asked, when nothing it was
// made of is another, it is run from there and nothing is compiled.
//
// After the program, where the system does not look, FILE has a note: which compiler made it, what
// it was asked, every file that was read, every path that was looked for and was not there, and
// what the compile wrote. FILE is made only where it is asked for, and one with no note is not
// written over.
#ifndef MODAL_V3_KEEP_H
#define MODAL_V3_KEEP_H

#include "v3/sema/module.h"

typedef struct
{
    const char *file; // where it is kept
    const char *path; // the program, as it was asked for
    const char *std;  // the folder of std (NULL: none)
    int fold;         // how it is lowered
    uint64_t began;   // when this process did, in nanoseconds since 1970
} Keep;

typedef enum
{
    KEEP_NONE,   // it is not there
    KEEP_OTHER,  // it is something that this did not write
    KEEP_OLD,    // what it was made of is another
    KEEP_SERVES, // it is what a compile would make
} KeepState;

KeepState keep_state(const Keep *k);
// Writes it. said: what the compile wrote to the output. 0: *why.
int keep_write(const Keep *k, const ModuleSet *ms, const uint8_t *program, size_t len,
               const uint8_t *said, size_t nsaid, const char **why);
int keep_run(const Keep *k, int say); // (it comes back only when it cannot) say: what the note has

#endif
