// again.h (v3): a checked program, kept open: a body is checked again, and what it left takes the place of
// what it left before. (docs/tear-arquitetura.md, 7: steps 6c.2 and 6c.3)
//
// What an edit does not find here, and what it cannot be sure of, is not looked for: check_again says so and
// the program is to be compiled from nothing, by a process that begins again.
#ifndef MODAL_V3_AGAIN_H
#define MODAL_V3_AGAIN_H

#include "v3/sema/check.h"
#include "v3/sema/edit.h"

typedef struct Open Open;

Open *open_new(void); // before check_set, which is given it; the program's file is the set's first
// After check_set. NULL, or why nothing of this program can be done again.
const char *open_ready(Open *o, ModuleSet *ms);

typedef struct
{
    EditKind kind;
    const char *why;    // EDIT_REST: what was not covered
    uint32_t bodies;    // checked again
    uint32_t closed;    // the graph of calls was closed again: how many functions it has
    int lines_moved;    // (BodyEdit)
} Again;
Again check_again(Open *o, int file, size_t len); // the descriptor of the program's file as it is now

void open_say(Open *o); // every message of the program, in the order one check of it all says them

// The functions that may have another code, since the last time this was asked (good until the next
// edit).
typedef struct
{
    Sym *const *edited; // their text is another
    Sym *const *told;   // the same, but not what the end of the check says of them (their arenas)
    Sym *const *faces;  // something of them is another that the code of who calls them is made with
    uint32_t nedited, ntold, nfaces;
} OpenChanged;
OpenChanged open_changed(Open *o);

#endif
