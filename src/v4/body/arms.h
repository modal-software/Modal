// arms.h: a match as its arms are read: what is matched, what the arms above took, and what they
// give. (body/arm_at.c says where an arm is, takes.c what it takes, arms.c what it gives.)
#ifndef V4_BODY_ARMS_H
#define V4_BODY_ARMS_H

#include "v4/body/cover.h"
#include "v4/body/number.h"

#define VALUES_MOST 16 // `if a, b, c { ... }`

typedef struct
{
    uint32_t label, at;
    __int128 n;
} Later;

typedef struct
{
    uint32_t at, which;
    __int128 lo, hi;
} Clause;

struct Match
{
    Reader *r;
    uint32_t at; // of the match, for messages
    uint32_t n;  // values that are matched
    int stage, on_params;
    int last;          // what an arm gives is what the function does
    int gives;         // it is a value, so far
    const Type *t;     // of what the arms give (NULL: nobody said yet)
    const Type *want;  // where it goes
    int returns;       // with last: 1 an arm returned a value, 2 an error
    int from_want;     // t is that
    uint32_t var, end; // where the value is; after all the arms
    uint32_t sees;     // as of Expr, of the value
    Later *later;
    uint32_t nlater, later_cap;
    uint32_t all;   // the arm that takes every value (0: none yet)
    int full, ends; // no value is left; every arm so far gives back
    Clause *clause; // that take only some values of one parameter, for messages
    uint32_t nclause, clause_cap;
    int fails;           // the value is of a call that can fail, and this is its error
    int valued, errored; // ... no value, no error is left for the arms below
    GateVal error;
    int bound;                  // ... has a name, that receives it whoever takes it (or it goes up)
    uint32_t called;            // ... the name that was called
    int statement;              // nobody takes a value of it
    Expr value[VALUES_MOST];    // (from here on, only of the n are written)
    GateVal tag[VALUES_MOST];   // which side a union is, or which error it is
    uint8_t far[VALUES_MOST];   // `if *x`: the value is what the name refers to
    int side[VALUES_MOST];      // that the arm in hand takes (-1: it does not say one)
    uint64_t name[VALUES_MOST]; // of each, when it is a name
    Cover cover[VALUES_MOST + 1]; // (the last is of clauses with many patterns: each is a number)
};

typedef struct
{
    enum
    {
        TAKES_ANY,
        TAKES_KNOWN,  // lo..hi
        TAKES_RUNNING // only the program knows
    } kind;
    __int128 lo, hi;
} Takes;

// ---- arm_at.c (each `over` goes to after it, or says 0) -----------------------------------------
int arm_is_any(const Scan *s); // `_`
int arm_is_bool(const Scan *s);
int arm_over(Scan *s, uint32_t kind);
int arm_over_end(Scan *s);       // of a range
int arm_over_pattern(Scan *s);   // what one value is
int arm_over_condition(Scan *s); // what is only a question

// ---- takes.c ------------------------------------------------------------------------------------
void match_begin(Match *m, Reader *r, uint32_t at);
// From the start of an arm to after its `:`. Goes to the label it gives if the arm is not it.
uint32_t match_patterns(Match *m);
#define SIDE_WHOLE (-2) // in Match.side: a function named in the arm receives the whole value
int match_type(const Expr *e);                       // NIL: not a number or a bool
const Type *match_sides(const Match *m, uint32_t i); // of the value i (NULL: it is not a union)
int match_fits(__int128 n, int ty);

#endif
