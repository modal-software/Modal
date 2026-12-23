// reads.h (v3): what a job reads of the rest of the program, written down by whoever gives it out.
//
// A job reads its own text and, of the others, only what the door (typed.h) hands it: a declaration, a
// type, the answer to a question. The door notes each one here, so the list is whole without the code of
// the job saying a word. What a job may see of a declaration is its face: how it is written but for its
// body, the types it says, its layout or value, and the facts the check found of it. The key of a job
// is its own text and the faces of what it read, in the order it met them: with the same key the job
// gives the same result (tests/keys_diff.py), so a result that is kept may be used again.
//
// Nothing is noted unless a job asks for it (typed_reads): a compile that keeps nothing pays a test.
#ifndef MODAL_V3_READS_H
#define MODAL_V3_READS_H

#include "v3/sema/flow.h"
#include "v3/sema/typed.h"

// `own`: it is what the check says of a node of the job's own text, and goes in the answers too
void reads_sym(Reads *r, const Sym *s, int own);          // a declaration was given (NULL: none was)
void reads_type(Reads *r, const Types *ts, TypeId t, int own); // a type was: and the declarations in it
void reads_answer(Reads *r, uint64_t v);                  // a number or a yes was
void reads_name(Reads *r, const Mod *m, const Sym *st, const char *name, uint32_t len); // looked up, in a
                                                          // struct or in a module: what is found is a sym
void reads_number(Reads *r, TypeId t);                    // the number of a type was, as it is
void reads_errors(Reads *r);                              // every error the program declares was
void reads_place(Reads *r);                               // where the job's own text is in its file was


ReadsKey reads_key(Ck *c, const Reads *r, Sym *fn);

// ---- the faces, for whoever makes a key ---------------------------------------------------------

static inline uint64_t mix(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

static inline uint64_t mix_text(uint64_t h, const char *s, size_t n)
{
    return mix(mix(h, n), sym_hash(s, n, h));
}

typedef struct
{
    const Node *leave; // (not read: a function's body, when its face is wanted)
    uint32_t from, to; // the tokens
    uint64_t shape;    // what a token does not say: `mut`, `error`, the kind of a node
} Extent;

Extent extent_of(const Node *n, const Node *leave);
uint64_t mix_source(uint64_t h, const Mod *m, const Node *n, const Node *leave);
uint64_t mix_place(uint64_t h, const Mod *m, uint32_t tok); // the line and the column
uint64_t mix_type(Ck *c, uint64_t h, TypeId t);
uint64_t mix_name(Ck *c, uint64_t h, const Sym *s);
uint64_t mix_fn(Ck *c, uint64_t h, Sym *fn);
uint64_t face(Ck *c, Sym *s);

// The faces a check may see are wider than the lowering's: while one of these is set, on this thread.
typedef struct
{
    const Checked *own;      // what is found of this body is not told
    int grows;               // the structs a face speaks of go in `more`, and what a generic's names stand for
    VEC(const Sym *) more;
} Faces;
void faces_of(Faces *f); // (NULL: the lowering's again)

#endif
