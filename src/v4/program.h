// program.h: what every strand of a compile may read: the text, its items, and who is who. The
// items are found once (text/skim.c), before any strand runs, and nothing here changes after that.
//
// A strand is a function or a variable of the module (its number is its place in the text), a door
// (say/doors.c, after them), or what is made by types (a child: its name is the code of a type,
// type/type.h): a function made for some, or a literal and what it reads. Its steps:
//   STEP_FACE    what it is for those who name it: types, and the value of a constant
//   STEP_SHORT   its tape, if it is short enough to be copied to where it is called
//   STEP_BODY    its tape and its machine code
#ifndef V4_PROGRAM_H
#define V4_PROGRAM_H

#include "tear/back/back.h"
#include "tear/tape/gate.h"
#include "v4/text/scan.h"
#include "v4/type/type.h"

enum
{
    STEP_FACE,
    STEP_SHORT,
    STEP_BODY,
    STEPS
};

// Something is wrong, or is not read yet, and where. text NULL: another one is, and it says so.
typedef struct
{
    uint32_t at;
    int unsupported;
    const char *text;
} Fault;

typedef enum
{
    ITEM_FUNCTION,
    ITEM_VARIABLE, // `T name = ...`: the program writes it
    ITEM_CONSTANT, // `name := ...`, `name: T = ...`
    ITEM_TYPE,     // `K: type`: who calls says which
    ITEM_NAMED,    // `text: []u8`: a name for a type
    ITEM_STRUCT,   // `point: struct { ... }`: open is after its `{`
    ITEM_ERROR,    // `empty: error`
    ITEM_STD,      // a name for something of std: `which`
} ItemKind;

typedef enum
{
    STD_PRINT = 1,
    STD_MAP,
    STD_FOLD,
    STD_TYPE,
    STD_T,
} StdName;

typedef struct
{
    uint64_t hash;
    uint32_t from;       // where it begins (its type, or its name)
    uint32_t name, len;  // of the name
    uint64_t of;         // of a method, `f(self: point)`: the hash of `point` (0: it is not one).
                         // Its hash is of the two names (program_method)
    uint32_t open;       // after the `(` of a function; the value of a variable (0: none)
    uint32_t body, end;  // of a function: after its `{` or `:`, and its last `}` or the end
    uint8_t kind, which; // which: a StdName
    uint8_t type_first;  // `T name(...)`
    uint8_t line;        // of a function: its body is one expression, `: x + 1`
    uint8_t literal;     // `name := (...) ...`: it may not say what it gives
    // `T name(...)` may be written many times. Those that take the same types are the clauses of
    // one function, which is the first of them: the others have no strand of their own to run.
    uint32_t head;   // that first one (itself, almost always)
    uint32_t clause; // the next clause of it (0: none)
    uint32_t next;   // of a first one: the next function with this name, that takes others
} Item;

typedef struct
{
    const char *file, *text;
    uint32_t len, nitem;
    Item *item;
    uint64_t *slot;           // 1 + the item with each name, and above it half of its hash: who
    uint32_t mask;            // looks for a name does not go to items that have another
    uint32_t *line_at, nline; // where each line begins (NULL: nobody asked program_lines yet)
    uint32_t methods;         // how many there are
    uint32_t main;            // the item; UINT32_MAX: there is none
    uint32_t without, back;   // GATE_NO_..., BACK_...
    int tells;                // what was done is kept, to be shown
    int checks;               // only what is wrong is asked: no machine code is written
    Fault fault;              // of the skim (text NULL: none)
    char says[160];
} Program;

// A parameter of a function.
typedef struct
{
    uint64_t hash;
    uint32_t at, len;
    uint32_t type_at;            // where its type is written (0: nowhere)
    uint32_t pattern, first;     // where its pattern is, that has no name; and the value of who
                                 // calls and does not say it (0: none)
    uint8_t written, open, type; // written: `T x`, that the body may change. open: its type comes
                                 // from who calls. type: `T: type`
    uint8_t place;               // `self`, of a method that may change it: what goes is where it is
    const Type *t;               // (NULL: open, in the face of the function itself)
} Param;

typedef struct
{
    const Fault *fault; // (then nothing else is here)
    const Type *gives;  // of a variable, its type; of a function, of what it gives
    uint8_t literal;    // a constant with no type of its own: a number
    uint8_t known;      // there is a value: of a constant, or the first of a variable
    uint8_t fails;      // it may give an error, and then what it gives is not there
    uint8_t open;       // a function that is made for the types of each call
    uint8_t line;       // as in Item
    uint8_t patterns;   // a parameter has one, and it takes only some values
    uint32_t body, np;
    uint32_t least; // how few arguments a call may have
    const Param *param;
    uint32_t ntype; // the names of types that its body may say: `T`, and which it is
    const TypeReads *type;
    const uint8_t *first; // of a variable that is not a number: its bytes, and of a text then those
    uint32_t nfirst;      // it is made of. NULL: all zero
    const uint32_t (*inside)[2]; // where in it the address of another of its bytes goes, and which
    uint32_t ninside;
    __int128 value; // (of a text: where its word is)
} Face;

typedef struct // `n, e := f()`: who is called, and where
{
    uint64_t who;
    uint32_t at;
} Caught;

typedef struct
{
    const Fault *fault;
    const Caught *caught;
    uint32_t ncaught;
    const TearPiece *piece; // NULL: it has none (it is not a function, or it is wrong)
    const TearTape *tape;   // (these two only when program->tells)
    const GateStats *stats;
} Body;

typedef struct
{
    const TearTape *tape;   // all of it; NULL: it is not short
    const GateStats *stats; // (as in Body)
} Short;

// text/skim.c
void program_skim(Program *p);
uint32_t program_find(const Program *p, uint64_t hash); // the item (UINT32_MAX: none)
uint64_t program_method(uint64_t name, uint64_t of);    // the hash of a method
void program_free(Program *p);
void program_lines(Program *p); // makes program_place fast, for who asks many times
void program_place(const Program *p, uint32_t at, uint32_t *line, uint32_t *column);

// face/face.c, body/body.c
// type/who.c
#define STRAND_TAPE 0xff // before the code: only the tape of it is made (its STEP_SHORT), whole
const Type *strand_type(TearAt *a, const Program *p, const TearStrand *s); // of a function
// The item that it is made of, or is written in, and where a literal begins (0: it is not one). 1:
// it is only a tape, for who computes now.
int strand_made_of(const TearStrand *s, uint32_t *item, uint32_t *at);
// The name of a function, for a message: of a literal, the name it is bound to.
const char *strand_name(const Program *p, const Type *f, uint32_t *len);
const Face *face_step(TearAt *a, const Program *p, TearStrand *s);
const Short *short_step(TearAt *a, const Program *p, TearStrand *s, int plain);
const Body *body_step(TearAt *a, const Program *p, TearStrand *s, int plain);

// The number of an error is of its item. Those below are of who stops the program.
#define ERROR_OF(item) (16 + (int64_t)(item))

#endif
