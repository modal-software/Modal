// lower.h (v3): the checked program to MIR (docs/v3.md §3 items 6-8). The lowering reads what the
// check knows through typed.h and writes the program of mir.h: every function reachable from
// `main`, the data its strings and module variables need, and the messages of its stops.
//
// It writes what the program says and nothing less: what is known, repeated or not needed goes when
// the gate reads the tape (gate.h). `fold` is a mask: LOWER_GATE has each function go by the gate,
// and with LOWER_COPY that one reads short functions in the place of their calls; 0 leaves the
// plain code, which is what the others are compared with.
#ifndef MODAL_V3_LOWER_H
#define MODAL_V3_LOWER_H

#include "v3/mir/mir.h"
#include "v3/sema/typed.h"

enum
{
    LOWER_GATE = 1,
    LOWER_COPY = 2,
    LOWER_ALL = LOWER_GATE | LOWER_COPY,
};

typedef struct
{
    uint32_t funcs;   // functions of the program: those main reaches, and the init function
    uint32_t insts;   // MIR instructions of the whole program, at the end
    uint32_t reached; // functions main reaches
    Sym *const *syms; // the function of each index of the program (NULL: the init function); --audit reads it
} LowerStats;

// Lowers the program a check_set checked (typed_open of its checker). Returns 0 and fills *out; or 1 when the program
// holds a construct the lowering does not cover yet, with *why naming it (nothing is written).
// The functions are jobs of `tear`; the program is the same with any number of workers.
int lower_program(const Typed *t, int fold, Tear *tear, MirProgram *out, LowerStats *stats, const char **why);

// The same, of a program that is kept open (serve.c): what an edit changes in it is lowered again,
// and takes the place of what was there. NULL: *why.
typedef struct Lowered Lowered;
Lowered *lower_open(const Typed *t, int fold, Tear *tear, const char **why);
const MirProgram *lowered(const Lowered *l); // (always the same one, as it is now)

typedef struct
{
    Sym *const *edited; // whose text is another
    Sym *const *told;   // what the check says of them is another
    Sym *const *faces;  // something of them is another that who calls them is lowered with
    uint32_t nedited, ntold, nfaces;
    int lines_moved; // in the program's file
} LowerEdit;
typedef struct
{
    const uint32_t *fns; // the functions of the program that are another, or new in it
    uint32_t n, asked;   // asked: how many of them for something their text does not say
    const char *why;     // not NULL: the program is to be compiled from nothing
} LowerAgain;
LowerAgain lower_again(Lowered *l, Tear *tear, const LowerEdit *e);
void lowered_facts(const Lowered *l); // MODAL3_FACTS, of the program as it is now

// The compiler's own run (docs/comptime.md §1): `expr`, a module-level initializer or statement of
// unit `home`, as a program of its own that the interpreter (vm.c) runs: function 0 gives its value
// (a number as register 0; a struct or a string in m_bss at result_off), the init function (when
// there is one) runs first. `type` is the value's type (T_VOID: only what the run does). Only what
// the expression reaches is lowered, and the bodies it reaches must be checked. Returns 0, or 1 with
// *why naming what the lowering does not cover. Everything lives in the regions: the caller marks
// REGION_EMIT and REGION_LOWER before and releases them after it is done with the program.
typedef struct
{
    MirProgram prog;
    uint32_t result_off;
    Sym *const *syms; // the function of each index of prog.funcs (NULL: the expression, the init)
    int reads_line, reads_type; // the number of a line, or of a type, is in what it computes
} LowerCt;
int lower_comptime(const Typed *t, const Mod *home, const Node *expr, TypeId type, LowerCt *out,
                   const char **why);

// The kind of the stop (MirProgram.kinds) of a run that read a module variable it has no value of.
#define LOWER_CT_STOP_VARIABLE 100

#endif
