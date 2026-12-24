// effects.h (v3): the graph of calls, for the files that close it: effects.c, whole, and
// effects_again.c, where an edit reaches.
#ifndef MODAL_V3_EFFECTS_H
#define MODAL_V3_EFFECTS_H

#include "v3/base/blocks.h"
#include "v3/sema/check_int.h"

enum
{
    EF_SEEN = 1,    // its body was checked
    EF_ANY = 2,     // it returns an error it holds: which one is not known
    EF_FRAME = 16,  // it holds a struct or an array of its own: a call that ends it grows the stack
    EF_GLOBALS = 32 // it uses a mutable module variable
};
enum
{
    FXC_NOTWHOLE = 1, // it, or a function it reaches, has no body checked
    FXC_STD = 2,      // ... and one of those is std's
    FXC_ANY = 4,
    FXC_GLOBALS = 8, // it, or a function it reaches, uses a mutable module variable
    FXC_FAILS = 16,  // an error comes up from it: one of its own, or of a function it calls
};

typedef struct
{
    Sym *sym;
    uint8_t flags, panics;
    uint8_t own; // its own kind effects (FX_* bits)
} FxFn;
// Where a function's first effect of each kind is (for --sig's reason).
typedef struct
{
    uint32_t fn;
    uint8_t fx;
    const Mod *m;
    uint32_t off; // a byte offset in the file
} FxWhere;
typedef struct
{
    uint32_t fn;
    uint64_t id;
    const Sym *name; // NULL for a panic
} FxId;
typedef struct
{
    Mod *m;
    uint32_t tok;
    Sym *callee;
    uint8_t value; // the match is a value: what it leaves out is an error, not a warning
    uint32_t ntaken;
    uint64_t taken[32];
} FxMatch;

// `n, e := f()`: is e always nil?
typedef struct
{
    Mod *m;
    uint32_t tok; // e
    Sym *callee;
} FxNil;

typedef struct
{
    const Node *define;
    Sym *callee;
    uint8_t blocked; // something already says the arena stays as the call leaves it: 1 an argument
                     // is a reference, 2 the value could be
    const Mod *m;    // where the call is (--audit says it)
    uint32_t tok;
} FxArena;

typedef struct
{
    Mod *m;
    DiagCode code;
    uint32_t tok;
    const char *arg[4];
} FxLate;

typedef struct
{
    uint32_t domain;
    int allowed; // FX_ bits
} FxLimit;

// The graph of a program kept open, as it stays between one edit and the next (effects_again.c):
// the arrays of the closure (struct Fx) are in memory of its own, with room for more, and these go
// with them.
typedef struct
{
    uint32_t from, next,
        prev; // who makes a call (by its place), and the others that call the same function
} FxIn;
typedef struct
{
    Region mem;
    uint32_t room; // functions, and groups, there is place for (0: there is no graph)
    int whole;     // it cannot follow the edit: the next closing makes everything again
    uint32_t n, ngroups;
    uint32_t facts;  // Fx.facts, when it was last what the lists say
    uint8_t *panics; // (Fx.panics is NULL while the graph is not closed)
    FxIn *in;
    uint32_t *last;         // a call of each function (FX_NONE: nobody calls it)
    uint32_t *first, *mate; // the first function of a group (Fx.comp), and by function the next one
    Blocks calls, ids;      // the places in Fx.to and Fx.sorted
    uint8_t *seen;          // zero: by group, of a walk
    uint8_t *noted;         // by function: it is in `edited`
    uint32_t *count;        // zero: by function
    uint32_t *edited, nedited; // the functions whose answer may be another
    uint32_t *made, nmade; // those whose answer was made again, the last time (nmade FX_NONE: all)
    uint32_t *heap;
} FxLive;
#define FX_NONE UINT32_MAX

typedef struct Fx
{
    VEC(FxFn) fns;
    VEC(FxEdge) edges;
    VEC(FxId) ids;
    VEC(FxMatch) matches;
    VEC(FxNil) nils;
    VEC(FxLate) late;
    VEC(FxArena) arenas;
    VEC(FxWhere) where;
    VEC(FxLimit) limits;
    uint32_t *slot, slots; // (a job's) by the function's address: 1 + its number in this body
    uint32_t facts;        // noted so far
    uint32_t closed;       // the facts the closure was made from
    // the closure
    uint32_t n;
    uint32_t *adj, *end; // the calls of function f: to[adj[f] .. end[f])
    uint32_t *to;
    uint8_t *fl;
    uint32_t *radj; // (while it is closed whole) the callers of g: from[radj[g] .. radj[g + 1]),
                    // with the flags of the call
    uint32_t *from;
    uint8_t *rfl;
    uint32_t *idx, *idx_end; // the errors of function f: sorted[idx[f] .. idx_end[f])
    FxId *sorted;
    uint8_t *panics; // what comes up to f
    uint8_t *val;    // FXC_*
    uint8_t *kfx;    // the kind effects of f and of everything it reaches
    uint32_t
        *comp;   // the strongly connected component of f: that of whom it calls has a lower number
    FxLive live; // (of a program kept open)
} Fx;

// What a body noted, taken from the job that checked it.
struct FxLog
{
    FxFn *fns; // joined: their numbers, in the same memory (fx_number)
    const FxEdge *edges;
    const FxId *ids;
    const FxMatch *matches;
    const FxNil *nils;
    const FxArena *arenas;
    const FxWhere *where;
    uint32_t nfns, nedges, nids, nmatches, nnils, narenas, nwhere;
};

// What f has of its own, before what comes up from whom it calls (FXC_*).
uint8_t fx_own_val(const Ck *c, const Fx *x, uint32_t f);
// Can an error or a panic come back from f?
static inline int fx_comes_back(const Fx *x, uint32_t f)
{
    return x->panics[f] || (x->val[f] & (FXC_FAILS | FXC_NOTWHOLE));
}

void fx_close(Ck *c); // whole, or where the edits reach

// (effects_again.c)
void fx_live_make(Fx *x, uint32_t calls,
                  uint32_t ids); // of a graph closed whole, with places for so many
int fx_close_again(Ck *c);       // the graph kept is closed. 0: it is to be closed whole

#endif
