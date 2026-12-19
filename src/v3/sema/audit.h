// audit.h (v3): `--audit`, what a program depends on and where it can stop (v2's sema/audit.c).
// It is made of what the lowering left (the final MIR of every function, after the optimizer, and
// the Sym each one came from) and of what the check knows (the compiler's own runs, the layout).
#ifndef MODAL_V3_AUDIT_H
#define MODAL_V3_AUDIT_H

#include "v3/mir/mir.h"
#include "v3/sema/module.h"

typedef struct Ck Ck;

// Prints the "== audit" report of the program `p` the check `c` checked; syms[i] is the function
// of p->funcs[i] (NULL: the init function).
void audit_print(Ck *c, const MirProgram *p, Sym *const *syms);

#endif
