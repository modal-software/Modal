// gate.h: the gate: every line of a tape enters through here. Who reads a language calls these
// functions in the order of its text, and gets a tape in which what needed no line has none: a sum
// of numbers is a number, the same thing asked twice is asked once, a short function is copied to
// where it is called, and what does not change in a loop is before it.
//
// It reads what is already on the tape and nothing else, so its answers are those of the past of
// the function. What it writes is memory of the step it runs in (tear_temp_bytes): nobody gives it
// back by hand, and tear_tape_keep makes a copy that stays.
#ifndef TEAR_TAPE_GATE_H
#define TEAR_TAPE_GATE_H

#include "tear/tape/line.h"
#include "tear/work/strand.h"

// What an expression gives. A comparison is not made until somebody keeps it (gate_made): most are
// for a jump.
typedef struct
{
    enum
    {
        GATE_NOTHING,
        GATE_NUMBER, // n
        GATE_REF,    // a
        GATE_COMPARE // a cc n (imm) or a cc the ref n; ty: of what is compared
    } kind : 8;
    uint8_t ty, cc, imm;
    TearRef a;
    int64_t n;
} GateVal;

// Where the program may stop, and what it says then: numbers of the guest, that the finish gives
// back to it.
typedef struct
{
    uint32_t why, place;
    int32_t number;
} GateSite;

// Each thing the gate does to make the code better can be left out: the program does the same.
enum
{
    GATE_NO_FOLD = 1,   // numbers, and what was asked before
    GATE_NO_COPY = 2,   // short functions
    GATE_NO_OPEN = 4,   // a function in itself, once
    GATE_NO_LIFT = 8,   // what does not change in a loop
    GATE_NO_LANES = 16, // four elements at once
    GATE_NO_AGAIN = 32, // its last call to itself is a jump
    GATE_NO_FUSE = 64,  // an array that feeds one loop is not written
    GATE_PLAIN = 127,   // all of them
};

// What the gate says it kept the same when it left a line out, for who does not trust it
// (tear/prove). It is said as it is done, and not made again from the result.
typedef struct
{
    enum
    {
        CLAIM_VALUE, // op of a and b, of the type ty, is r
        CLAIM_SAME,  // at the line `at`, op of a and b is what line r gave, and nothing changed it
        CLAIM_INSIDE // at the line `at`, the value a is under b
    } kind : 8;
    uint8_t op, ty;
    uint32_t at;
    int64_t a, b, r;
} TearClaim;

typedef struct
{
    uint32_t head, n, cap, id, around; // around: how many the loop outside kept when it began
    uint32_t *keep;
} GateLoop;

typedef struct Gate Gate;

// What gives the element of an array that was promised and not written: `x` is the element of the
// array it reads.
typedef GateVal GatePromiseItem(void *ctx, Gate *g, const void *how, GateVal x);

// An array: in memory (place), or a promise.
typedef struct
{
    TearRef place;
    uint32_t promise; // 1 + which (0: it is at `place`)
    uint32_t count;
    uint8_t ty;
} GateArray;

typedef struct
{
    GateArray from, now; // what it reads; where it is, once it was written
    GatePromiseItem *item;
    const void *how;
    uint32_t count;
    uint8_t ty, open;
    uint8_t alone; // its element takes a jump: no other promise is kept inside its loop
} GatePromise;

typedef struct
{
    uint64_t lines, copied, opened, lifted, laned, fused, stored;
} GateStats;

struct Gate
{
    TearAt *at;
    TearTape t;
    uint32_t without; // GATE_NO_...
    int dead;         // nobody comes here: nothing is written
    uint32_t depth;   // loops around this place
    void *ctx;        // the guest's, for the promises
    GateStats stats;
    TearClaim *claim;
    uint32_t nclaim;
    // of the gate:
    uint32_t cap, var_cap, call_cap, area_cap, text_cap, label_cap, loop_cap, promise_cap,
        claim_cap;
    uint32_t *stamp, *var_stamp; // the last loop that said it keeps it; the low bit: it crosses
    uint8_t *aimed;              // of each label: how many jump to it (255: or more)
    uint32_t *first;             // ... and the line of the first that does
    uint32_t barrier;            // what is above it was not made on every way to here
    uint32_t last_call, loop_ids;
    uint32_t twice_from, twice_to; // the condition of a loop, that is written at its end too
    GateLoop *loop;
    GatePromise *promise;
    uint32_t npromise;
};

// ---- gate.c -------------------------------------------------------------------------------------
void gate_open(Gate *g, TearAt *at, uint32_t without, void *ctx);
void gate_close(Gate *g);            // the last line was written
GateVal gate_param(Gate *g, int ty); // all of them, in order, before anything else

GateVal gate_number(int ty, int64_t n);
GateVal gate_ref(int ty, TearRef r);
GateVal gate_op(Gate *g, int op, int ty, GateVal a, GateVal b); // not DIV
GateVal gate_div(Gate *g, int ty, GateVal a, GateVal b, GateSite by_zero);
GateVal gate_not(Gate *g, GateVal v);
GateVal gate_made(Gate *g, GateVal v);       // a comparison becomes a value
GateVal gate_to(Gate *g, int ty, GateVal v); // the same number in another type, cut to it
void gate_bound(Gate *g, GateVal i, uint32_t count, GateSite outside);   // i < count, or it stops
void gate_bound_by(Gate *g, GateVal i, GateVal count, GateSite outside); // both of 64 bits

uint32_t gate_var(Gate *g, int ty, GateVal first); // a new variable
void gate_set(Gate *g, uint32_t var, GateVal v);
GateVal gate_get(Gate *g, uint32_t var);

uint32_t gate_label(Gate *g); // a new one, not placed
void gate_place(Gate *g, uint32_t label);
void gate_jump(Gate *g, uint32_t label);
void gate_jump_false(Gate *g, GateVal c, uint32_t label);

TearRef gate_area(Gate *g, uint32_t bytes); // of the frame
void gate_zero(Gate *g, TearRef area);
GateVal gate_load(Gate *g, int ty, GateVal at, int32_t up);
void gate_store(Gate *g, int ty, GateVal at, int32_t up, GateVal v);
GateVal gate_load_at(Gate *g, int ty, TearRef place, GateVal index);
void gate_store_at(Gate *g, int ty, TearRef place, GateVal index, GateVal v);
GateVal gate_address(Gate *g, TearRef place, int32_t up);
GateVal gate_text(Gate *g, const char *bytes, uint32_t n); // its address
GateVal gate_function(Gate *g, uint64_t who);              // its address

GateVal gate_call(Gate *g, int ty, uint64_t who, const GateVal *arg, uint32_t n);
GateVal gate_system(Gate *g, const GateVal *arg, uint32_t n); // arg[0]: which call
GateVal gate_wait(Gate *g, int ty, uint64_t who, const GateVal *arg, uint32_t n);
void gate_return(Gate *g, GateVal v); // GATE_NOTHING: it gives nothing

// ---- copy.c -------------------------------------------------------------------------------------
#define COPY_LINES 40 // a function of up to so many lines is copied to where it is called
// Can t be copied? `self`: calls are taken too, for a function that is to be opened in itself.
int tear_tape_short(const TearTape *t, int self);
GateVal gate_copy(Gate *g, const TearTape *t, const GateVal *arg);
// `return f(...)` in f: when v is what the call above gave, the parameters change and the body
// begins again.
int gate_again(Gate *g, GateVal v, uint64_t self);

// ---- loops.c, lanes.c ---------------------------------------------------------------------------
typedef struct
{
    uint32_t var, out;
    GateVal from, to;
    uint8_t ty, open;
} GateCount;
// for var: from..to, both ends in. What is between the two is the body.
void gate_count(Gate *g, GateCount *c, int ty, GateVal from, GateVal to);
void gate_count_end(Gate *g, GateCount *c);

typedef struct
{
    uint32_t head, out;
    uint8_t open;
} GateWhile;
// A loop with a condition: begin; what makes the condition; `out` is where it goes when it is
// false; body; what the body is; end.
void gate_while(Gate *g, GateWhile *c);
void gate_while_body(Gate *g, GateWhile *c, uint32_t out);
void gate_while_end(Gate *g, GateWhile *c);

// ---- promise.c ----------------------------------------------------------------------------------
// The array that `item` makes of each element of `from`. It is written when somebody needs it in
// memory, and maybe never. `now`: it is written here (what the item does cannot wait).
GateArray gate_promise(Gate *g, GateArray from, int ty, GatePromiseItem *item, const void *how,
                       int alone, int now);
GateVal gate_element(Gate *g, const GateArray *from, GateVal index); // that is known to be inside
GateArray gate_kept(Gate *g, GateArray a);                           // in memory from here on
void gate_keep_all(Gate *g);           // something it may read is about to change
void gate_taken(Gate *g, GateArray a); // nobody else will read it: who asks now takes the promise

#endif
