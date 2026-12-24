// edit.h (v3): the body of a function, written again in a program kept open.
//
// The signature of the function does not move: its text, its tokens and its nodes are the ones it had, and so
// is everything that points to them. The new body has blocks of its own (blocks.h) for the three, which are
// the edit's to give back when another takes its place. Nothing else of the file gets another number.
// (docs/tear-arquitetura.md, 7: step 6c)
#ifndef MODAL_V3_EDIT_H
#define MODAL_V3_EDIT_H

#include "v3/ast/ast.h"
#include "v3/base/blocks.h"
#include "v3/base/diag.h"

#include "tear/tear.h"

// A body that is not the one the file was opened with.
typedef struct
{
    Node *decl; // the declaration of the file it is in
    Node *fn;   // the MethodDecl or FnLit whose body it is
    TextSpan cut, text;   // what it takes the place of, and its own (in the unit's text)
    TokenSpan was, toks;  // the same, of the tokens
    Block own_text, own_toks, own_nodes; // what it holds
} EditedBody;

typedef struct UnitEdits
{
    Unit *u;
    uint32_t file; // the diagnostics' id
    Blocks text, toks, nodes;
    Node **decls; // the declarations of the file that has them, in order, and where the name of each is
    uint32_t *names;
    uint32_t ndecls;
    VEC(EditedBody) bodies; // in the order of the file
    VEC(TextSpan) spans;    // the parts the text is made of now
} UnitEdits;

// What an edit put in the place of what.
typedef struct
{
    Node *decl, *fn;
    const Node *was, *now; // the body
    Block text, toks, nodes; // what the one before holds, until unit_edit_end
    Block fresh;             // where the nodes of the new one go, while they are made
    TokenSpan body;          // the new one's tokens
    int lines_moved;         // what is after it is on other lines, or columns, than it was
} BodyEdit;

typedef enum
{
    EDIT_NONE, // the text is the same
    EDIT_BODY, // one body changed: it is in its place
    EDIT_REST, // something else did (nothing is written: the file is to be read whole)
} EditKind;

UnitEdits *unit_edits(Unit *u, uint32_t file); // u is as it was read
// file: the descriptor of the text as it is now, of len bytes.
EditKind unit_edit(UnitEdits *e, Tear *tear, int file, size_t len, BodyEdit *out);
void unit_edit_end(UnitEdits *e, BodyEdit *b); // nobody asks about the body before: its blocks are given back

// The tokens of a declaration, from its name on, `next` being the one after it (NULL: the last): two parts
// when its body took the place of another. Returns how many.
int unit_tokens(const Unit *u, const Node *decl, const Node *next, TokenSpan out[2]);

#endif
