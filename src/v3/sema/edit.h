// edit.h (v3): a file as it was, made into what it is now, without moving what did not change.
#ifndef MODAL_V3_EDIT_H
#define MODAL_V3_EDIT_H

#include "v3/ast/ast.h"

// Of a file read, scanned and parsed as it was (`u`, in diagnostics file `file`), what changed is written
// after the end of its text, tokens and tree, and every token of the rest keeps its number. Which parts are
// the file now, and in what order: u->live, and diag_edited for the text. Returns 0, with u as it was, when
// that cannot be done (what changed, or what was, does not parse): the new text has to be read whole.
int unit_edit(Unit *u, uint32_t file, const char *now, size_t len);

// Where the tokens of the declaration at `tok` end, `next` being the declaration after it (NULL: the last).
uint32_t unit_upto(const Unit *u, uint32_t tok, const Node *next);

#endif
