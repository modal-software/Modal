// check.h (v3): the checker of bodies. Types, layout and constants live in types.h, layout.h and
// constant.c; this is what main.c and the tests call.
#ifndef MODAL_V3_CHECK_H
#define MODAL_V3_CHECK_H

#include "tear/tear.h"
#include "v3/sema/module.h"

// What stage 3a does not cover, by what the tree holds (docs/v3.md §7): a program that has one is
// "out" for check_diff. The names are the categories of its report.
#define CHECK_OUT(X)                                                                               \
    X(ARMS, "arms")                                                                                \
    X(UNIONS, "unions")                                                                            \
    X(CLAUSES, "clauses-patterns")                                                                 \
    X(PLACEMENT, "placement")                                                                      \
    X(VIEWS, "views/moves")                                                                        \
    X(FNLITS, "fn-literals/captures")                                                              \
    X(RESULT_ARRAYS, "result-arrays")                                                              \
    X(TYPEFNS, "type-functions")                                                                   \
    X(ARRAY_METHODS, "array-methods")                                                              \
    X(COMPTIME_CALL, "comptime-call")                                                              \
    X(TYPE_EACH, "type.each")                                                                      \
    X(ERROR_SETS, "error-sets")                                                                    \
    X(FORK_CALLS, "fork-calls")                                                                    \
    X(ORACLE, "v2-eager") /* covered: it is v2 that refuses it when it is asked with --eager */

enum
{
#define X(id, name) OUT_##id##_BIT_,
    CHECK_OUT(X)
#undef X
    OUT__COUNT,
};
enum
{
#define X(id, name) OUT_##id = 1u << OUT_##id##_BIT_,
    CHECK_OUT(X)
#undef X
};

// The categories the tree of the program's own units (not std's) holds, as a mask of OUT_*.
uint32_t classify_set(const ModuleSet *ms);
// Prints the categories of `mask`, space separated, in one line ("-" when there are none).
void classify_print(uint32_t mask);
// Says on stderr that the program was checked only in part, when something in `mask` is not covered
// and the check found no error. Returns whether something is not.
int classify_left(uint32_t mask);

// Checks the declarations and then the bodies of every unit of the set. Returns the errors
// reported; *out_mask gets the categories met while checking that the stage does not cover.
// With --sig (sig 1), the contract is printed after; with --audit (sig 2), std's bodies are checked (in
// silence) for the effects they bring in, and nothing is printed. *checked is the checker: what typed_open reads.
typedef struct Ck Ck;
int check_set(ModuleSet *ms, uint32_t *out_mask, int sig, Tear *tear, Ck **checked);
uint32_t check_out(const Ck *checked); // that mask, as it is now (a program kept open: checked again)

#endif
