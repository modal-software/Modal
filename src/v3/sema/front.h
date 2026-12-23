// front.h (v3): the files of a program read, parsed and declared ahead, by green tasks (src/tear).
//
// module.c decides everything about a program's files, in one order: which are loaded, their
// numbers, what is said of them. That is a task too, the first. The others go ahead of it: a task
// for each import looks for its file, reads it, parses it, begins a task for each import it finds
// there, and declares what the file declares. When module.c comes to a file it takes it from here,
// asleep until it is there.
//
// What is made ahead is only a guess of what will be asked: a file with an error is parsed again by
// who asks for it, so errors are said once, in order; a file nobody asks for is never spoken of.
#ifndef MODAL_V3_FRONT_H
#define MODAL_V3_FRONT_H

#include "tear/tear.h"
#include "v3/sema/module.h"

typedef struct Front Front;

typedef struct Ahead
{
    struct Ahead *next; // in its line of the table
    const char *path;   // as it is written where it was found: imports are looked for from there
    const char *canon;
    size_t canon_len;
    TearCell read;   // the text is there, or there is no such file (src NULL)
    TearCell parsed; // the tree is there and declared, or it has errors (root NULL)
    const char *src;
    size_t len;
    uint64_t dev, ino;
    TokenList toks;
    Node *root;
    uint8_t cut; // the tree was made in pieces (1), or whole after the pieces were of no use (2)
    uint8_t ordered; // made in pieces, but its names were declared in order: something is wrong, or
                     // rare
    ImportSites imports;
    Resolver r; // what it declares, but for its place in the set (resolve_place)
} Ahead;

// The file at `path` and all it leads to, loaded and linked: module_load and modules_link, with the
// files made ahead. NULL if it cannot be read.
Mod *modules_read(ModuleSet *ms, const char *path, Tear *t);

// For module.c, in that call. front_take: the file at `path` (`canon`, normalized), once it is
// read: by who asks, if nobody went for it yet. front_tree: its tree is there, if it has no errors.
Ahead *front_take(Front *f, const char *path, const char *canon, size_t len);
int front_tree(Front *f, Ahead *a);

#endif
