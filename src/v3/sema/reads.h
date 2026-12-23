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

#include "v3/sema/check_int.h"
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

#endif
