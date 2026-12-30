// read.h: one reading of a text by one strand. What is read goes straight to the tape: no tree is
// made. All its memory is of the step (tear_temp_bytes), and the first thing that is wrong ends it
// (read_wrong): there is one message for each function, and a compile has all of them.
#ifndef V4_BODY_READ_H
#define V4_BODY_READ_H

#include "tear/tape/gate.h"
#include "v4/program.h"

#include <setjmp.h>

// A literal, where it is written: its text, and the names around it that it says. Its type is known
// when those of its parameters are: when it is read, or at its first call, or by where it goes.
typedef struct
{
    uint32_t at; // its `(`, or its one name: `x: x + 1`
    uint32_t np; // its parameters; the first that has no type (np: they all have), and its name
    uint32_t waits;
    uint32_t wait_at, wait_len;
    uint32_t *name; // which of reader->name it says
    uint32_t nname;
    const Type *t; // NULL: not known yet
} Literal;

// Where something is: in memory, or in variables of the tape, one for each of its values.
typedef struct
{
    GateVal at; // (GATE_NOTHING: in the variables from var on)
    uint32_t var;
    int32_t up;     // how far above `at`
    uint32_t block; // it ends with this one (0: not in this function)
    uint32_t name;  // 1 + which name of the reader it is of (0: of none)
    uint32_t fixed; // where the name is, that may not change (0: it may)
} Place;

// What an expression is.
typedef struct
{
    enum
    {
        EXPR_VALUE,    // v
        EXPR_NUMBER,   // n: a number written here, that has no type yet
        EXPR_TEXT,     // "...": the word at n
        EXPR_PARTS,    // t, part[t->values]: a value of more than one part
        EXPR_PLACE,    // t, place: what is there was not read yet (only until the path ends)
        EXPR_ARRAY,    // a
        EXPR_FUNCTION, // t; or l, that has no type yet. v[...]: what it reads
        EXPR_NOTHING,  // a call that gives nothing
    } kind : 8;        // (an expression goes about by value: it is kept small)
    uint8_t writes;    // a slice of what may be written: `&` makes one that writes
    uint8_t element;   // it is one of an array of the module, and nothing more
    uint32_t at;       // where a message about it points
    uint32_t len;      // of the text of it, when it is one word (0: it is not)
    uint32_t sees;     // it is, or has, the address of what ends with this block (0: of none)
    uint32_t fixed;    // it is the address of a name that may not change: where that is (0: no)
    const Type *t;
    union
    {
        GateVal v;
        __int128 n;
        GateArray a;
        Place place;
        struct
        {
            Literal *l;
            const GateVal *part; // of t->values
        };
    };
} Expr;

typedef struct
{
    uint64_t hash;
    uint32_t at, before; // where it was declared; 1 + the one this one hides (0: none)
    uint32_t block;      // in which block
    enum
    {
        IS_VALUE,    // `x := ...`: v
        IS_TYPED,    // `x: T = ...`: v
        IS_PARAM,    // `x: T`: v
        IS_READ,     // in a literal, a name of the function around it: v
        IS_TURN,     // the name of a `for`: v
        IS_VARIABLE, // `T x = ...`: var
        IS_FUNCTION, // f
        IS_TYPE,     // t: a name for a type
        IS_FAR,      // t: an array of the function around, that a literal may not read
        IS_ARRAY,    // `[n]T x`: a, that may be written
        IS_FIXED,    // `x := map(...)`: a
    } kind;
    uint32_t var;
    const Type *t;       // (NULL: a scalar, that v or var has)
    const GateVal *part; // of a value of t (of a variable: they are var, var + 1...)
    int held;            // it has a place, whatever it is: t, and `where` or var
    int far;             // (that is not of this function)
    GateVal where;       // (GATE_NOTHING: it is not in memory)
    int32_t up;          // ... how far above `where`
    uint32_t sees;       // as of Expr
    int told;            // a literal reads it
    GateVal v;
    GateArray a;
    Expr f;
} Name;

#define SHORT_TEXT 240 // a body of more bytes is not looked at, to be copied

// Why a program may stop (GateSite.why).
enum
{
    STOP_DIVISION = 1,
    STOP_INDEX, // number: how many there are; 0: not known, of a text; -1: of others
    STOP_START, // of a slice
    STOP_END,
};

// Each level is some frames of the worker's stack, and the answer must be the same with any stack.
#define READ_DEEP 2000

#define NAME_SLOTS 128 // (it is cleaned for each function: most have few names)

typedef struct Reader
{
    Scan s;
    Gate *g;
    TearAt *at;
    const Program *p;
    uint32_t self; // the item being read, or the one a literal is written in
    uint64_t who;  // ... as whom it is called
    const Face *face;
    enum
    {
        READ_BODY,
        READ_SHORT, // only if it calls nobody: read_leave ends it
        READ_VALUE, // the value of a variable of the module: only numbers
        READ_FACE   // only types: nobody comes here
    } how;
    uint32_t deep;       // what is open, one inside the other: see READ_DEEP
    uint32_t paren;      // brackets that are open: a line may end inside
    uint32_t head;       // 1 + those that were when the head of an `if` or a `for` began: the `{`
                         // after it is of its body (0: no head is being read)
    uint32_t literal;    // functions written in place that are being read
    int open;            // a type that was read has something that only who calls says
    uint64_t unbound;    // ... the last name of one that nobody said yet
    uint32_t unbound_at; // (where it is)
    const Type *want;    // where the value goes, for who has none of its own (NULL: not known;
                         // &type_nothing: nowhere)
    Expr *gives;         // the statement that is read next is what an arm gives: its value
    const Type *gives_want;
    int gives_last;
    int last;          // the value that is read next is what the function gives: arms give it back
    int ends;          // the expression that was read always gives back
    int whole;         // the block that is read next is all the body of a function
    int target;        // the path that is read next: 1: it is not read if a `=` is after it;
                       // 2: only where it is, is wanted
    uint32_t loop;     // the block of the innermost loop that is open (0: none)
    uint64_t taken[4]; // of the names whose address somebody takes in this body, by their hash
    uint32_t looked;   // ... of the body that begins here
    int within;        // the statement that is read next is what an `if` does: an `else` after it
                       // is of that `if`
    GateVal result;    // where to write what the function gives, if it has more than one part
    int closed;        // the `)` of a stage was read with what goes on in its arm
    Expr *caught;      // the next call gives its error here: `n, e := f()` (NULL: it goes up)
    Caught *catches;   // those that did
    uint32_t ncatches, catches_cap;
    int caught_stops;   // ... and what stops in it too
    uint32_t caught_at; // ... and what is after that call
    Expr *failed;       // the error of the call that was just read, for the arms at failed_at
    Expr *failed_to;    // ... that is of this name, if they do not take it (NULL: it goes up)
    uint32_t failed_at;
    int acts;             // what was read may stop the program or change something
    int reads;            // (READ_VALUE) ... or needs a variable of the module
    int ways;             // ... or has a jump
    const TearTape *same; // this function itself, to be opened where it calls itself (or NULL)
    int calls_itself;
    Name *name;
    uint32_t nname, name_cap, block, blocks;
    uint32_t slot[NAME_SLOTS]; // 1 + the last name of each hash (0: none)
    jmp_buf out;
    const Fault *fault;
} Reader;

// ---- read.c -------------------------------------------------------------------------------------
_Noreturn void read_wrong(Reader *r, uint32_t at, const char *text, ...);
_Noreturn void read_not_yet(Reader *r, const char *what); // at the word in hand
_Noreturn void read_leave(Reader *r);                     // with no message
void read_deeper(Reader *r); // who calls it takes one from r->deep after
void read_expect(Reader *r, uint32_t kind);
int read_accept(Reader *r, uint32_t kind);
const Name *read_name(const Reader *r, uint64_t hash); // of a local (NULL: none)
Name *read_bind(Reader *r, uint64_t hash, uint32_t at, int kind);
void read_forget(Reader *r, uint32_t names); // all but the first so many
const Face *read_face(Reader *r, uint32_t item);
const Face *read_face_of(Reader *r, const Type *f); // of a function
void reader_begin(Reader *r, TearAt *a, const Program *p, Gate *g, int how);

// ---- types.c ------------------------------------------------------------------------------------
const Type *read_type_word(Reader *r); // the type the word in hand names (NULL: it is none)
// The type that is written, to after it. NULL: it is not known yet, and r->unbound says why.
const Type *read_type(Reader *r);
const Type *read_ref_of(Reader *r, const Type *t); // what a reference is to
int read_is_std(const Reader *r, int which);       // the word in hand is this name of std
// What is written is the type t: the names in it that nobody said yet are bound. 0: it cannot be.
int read_type_is(Reader *r, const Type *t);
// The types of the parameters of a `function(T, U): V`, from after its `(` to after its `)`. How
// many; those that are not known are NULL.
uint32_t read_signature(Reader *r, const Type **arg, uint32_t most);
const char *read_type_says(Reader *r, const Type *t); // for a message
const Type *read_expr_type(const Expr *e);            // NULL: it has none of its own
const char *read_expr_says(Reader *r, const Expr *e); // its type, for a message

// ---- expr.c -------------------------------------------------------------------------------------
#define READ_ONE 100
// What binds more than `above`: 0: all of it; READ_ONE: no sign at all.
Expr read_expr(Reader *r, int above);
Expr read_expr_for(Reader *r, int above, const Type *want); // that goes where a `want` does
void read_operators(Reader *r, Expr *a, int above);         // the signs after a, and their values
int read_is_operator(uint32_t kind);
void read_operation(Reader *r, Expr *a, int op, uint32_t at, uint32_t len, const Expr *b);
Expr read_loaded(Reader *r, Expr e); // an EXPR_PLACE becomes what is there
Expr read_name_value(Reader *r, const Name *n, uint32_t at, uint32_t len);
// e as a value of the type ty; if it is not one, the message is `why`.
typedef enum
{
    GOES_FIRST,  // T x = e
    GOES_ASSIGN, // x = e
    GOES_RETURN,
} Goes;
GateVal read_as(Reader *r, Expr e, const Type *t, Goes why, uint32_t at);
_Noreturn void read_does_not_go(Reader *r, Expr e, const Type *t, Goes why, uint32_t at);
GateVal read_value(Reader *r, Expr e);          // of its own type: a number with none is an int
Expr read_index(Reader *r, const Expr *a);      // from its `[`
void read_store(Reader *r, const GateArray *a); // a[...] = e, from its `[` (or a[...] alone)
uint32_t read_condition(Reader *r); // gives the label of `false`, that is not placed yet

// ---- parts.c ------------------------------------------------------------------------------------
// A value is its parts: one number, or an address and a length, and so on.
const GateVal *read_parts(Reader *r, const Expr *e);
Expr read_of_parts(const Type *t, const GateVal *part, uint32_t at);
const GateVal *read_parts_as(Reader *r, Expr e, const Type *t, Goes why, uint32_t at);
GateVal read_where(Reader *r, TearRef place); // the address of an array
GateVal read_element(Reader *r, const Type *t, const GateVal *v, GateVal i); // of a slice: inside
int read_goes(const Expr *e,
              const Type *t); // has it a value of this type, as it is? (not a number)
uint32_t read_new_vars(Reader *r, const Type *t, const GateVal *first); // NULL: at zero
void read_set_vars(Reader *r, uint32_t var, const Type *t, const GateVal *v);
const GateVal *read_get_vars(Reader *r, uint32_t var, const Type *t);
const GateVal *read_fixed(Reader *r, const Type *t, const GateVal *v); // that nobody changes
void read_give_parts(Reader *r, const Type *t, const GateVal *v);      // return them
// The bytes of the word of a text.
const char *read_text(Reader *r, uint32_t word, uint32_t *n);
GateVal read_same_text(Reader *r, const GateVal *a, const GateVal *b);
int read_is_slice(const Expr *e);
Expr read_of_slice(Reader *r, Expr e); // e[i], e[a..b], e.len: from the sign
Expr read_array_slice(Reader *r, const GateArray *a, const Expr *lo, uint32_t at); // at the `..`

// ---- union.c ------------------------------------------------------------------------------------
#define SIDES_MOST 32
int read_word_is(const Scan *s, const char *word);
// After the first type of a list, its others: `, text, nil`. fails: where to say that `error` is
// one of them (NULL: then it is a side).
const Type *read_sides(Reader *r, const Type *first, int *fails);
const char *read_side_name(Reader *r, const Type *t, uint32_t which, int *len);
const char *read_sides_say(Reader *r, const Type *t);
int read_side_of(const Expr *e, const Type *t); // the side of t that e is (< 0: none, or many)
const GateVal *read_as_side(Reader *r, Expr e, const Type *t, uint32_t at);
GateVal read_tag(Reader *r, const Expr *e);               // which side it is now
Expr read_side(Reader *r, const Expr *e, uint32_t which); // what e is, if it is that side
// ... as the name; far: what was matched is `*name`, and the name is a reference to that side
void read_named_side(Reader *r, uint64_t hash, const Expr *e, uint32_t which, int far);
Expr read_error(Reader *r, int64_t number, uint32_t at);
int read_is_error(const Expr *e);
// If there is an error, the function gives it back. at: the name of who gave it.
void read_goes_up(Reader *r, GateVal error, uint32_t at, int sure); // sure: there is one

// ---- place.c ------------------------------------------------------------------------------------
void read_look(Reader *r, uint32_t body, uint32_t end); // for r->taken
// The name is t, and begins with v (NULL: with zero): it has a place if it is a struct, or if
// somebody takes its address. 0: it has none, and nothing was done.
int read_hold(Reader *r, Name *n, const Type *t, const GateVal *v);
Expr read_held(const Reader *r, const Name *n, uint32_t at,
               uint32_t len);                         // a name that has a place, as an EXPR_PLACE
const GateVal *read_at(Reader *r, const Expr *place); // its values
void read_put(Reader *r, const Expr *place, const GateVal *v);
void read_assign(Reader *r, const Expr *place, uint32_t sign); // place = ..., after the `=`
Expr read_area(Reader *r, const Type *t, const GateVal *v);    // a new place of this block
GateVal read_address(Reader *r, const Expr *place);
void read_copy_array(Reader *r, const Expr *to, const Expr *from); // two places, of one type
Expr read_one_of(Reader *r, Expr e, GateVal i);      // of an array that is somewhere: i is inside
Expr read_refer(Reader *r, Expr e, uint32_t at);     // &e
Expr read_ref(Reader *r, Expr e, uint32_t at);       // *e
int read_has_member(const Reader *r, const Expr *e); // is the word in hand something of it?
Expr read_body(Reader *r, Expr e);                   // what a `for` goes over
Expr read_member(Reader *r, Expr e);                 // from the `.` or the `[`
// `{ x: 1 }`, at the `{`, whose type is t. from: the `v` of `v.t{ f, x: g }`, that is f(v), g(v).
Expr read_struct(Reader *r, const Type *t, const Expr *from);
int read_is_from(const Reader *r);           // `.t{`, `.{`, at the `.`?
Expr read_from(Reader *r, const Expr *from); // ... from the `.`
Expr read_struct_name(Reader *r, uint32_t item,
                      uint32_t at); // `point{...}`, `point.new()`: after it
Expr read_of_bytes(Reader *r, const Type *t, const uint8_t *from, uint32_t at); // (NULL: zero)
Expr read_zero(Reader *r, const Type *t, uint32_t at);
GateVal read_same(Reader *r, const Expr *a, const Expr *b, uint32_t at); // of two structs
int type_views(const Type *t);                                           // has it an address in it?
// e goes to a place that ends with `block`, or with none: does what it sees end before?
void read_kept(Reader *r, const Expr *e, uint32_t block);

// ---- call.c -------------------------------------------------------------------------------------
Expr read_call(Reader *r, const Expr *f, uint32_t open_at); // f(...), after the `(`
int read_is_called(const Reader *r, uint64_t name);         // is it the name of a function?
// After its `(`; alone: as of read_stage_call.
Expr read_method(Reader *r, uint32_t item, Expr self, const Scan *name, int alone);
// `e.(f)`, `e.(f: a)`: f(e, a), from the f to after `)`. alone: only f is written.
Expr read_stage_call(Reader *r, Expr e, int alone);
// v has room for one more.
Expr read_called(Reader *r, const Type *who, const Face *f, GateVal *v, uint32_t n, uint32_t at);

// ---- literal.c ----------------------------------------------------------------------------------
int read_is_literal(const Reader *r); // at a `(`
Expr read_literal(Reader *r);         // at its `(` or its one name; to after it
// Its type, for parameters of these types (those that are written may be NULL).
void read_literal_made(Reader *r, Expr *e, const Type *const *arg);
void read_function_parts(Reader *r, Expr *e); // e->part: what it reads, as it is now

// ---- stmt.c -------------------------------------------------------------------------------------
int read_statement(Reader *r);  // 1: what is after it never runs
int read_block(Reader *r);      // from its `{`. 1: it always gives back before its end
void read_block_end(Reader *r); // at its `}`
// What an arm gives: a statement, or an expression, whose value is e.
int read_statement_value(Reader *r, Expr *e, const Type *want, int last);
void read_give_back(Reader *r, Expr e, uint32_t at); // return e
int read_gives_back(const Reader *r, const Expr *e); // may it, as it is?
const Type *read_wants(const Face *f);               // what a `return` gives: a value, or an error

// ---- arms.c -------------------------------------------------------------------------------------
int read_takes_arms(const Reader *r);  // is a stage of arms what is in hand?
int read_arm_at(const Scan *s);        // does an arm begin here?
int read_if_is_match(const Reader *r); // after an `if`: has it arms?
// `if v { arms }`, from after the `if`. `statement`: nobody takes a value of it. ends: as
// read_block. last: as r->last.
Expr read_match(Reader *r, const Type *want, int statement, int last, int *ends);
int read_is_last(const Reader *r);      // nothing comes after this `if`, or after these stages
int read_arms_of_parameters(Reader *r); // a body that is arms; as read_block
// The clauses of a function, from the values of its parameters: they are arms too. read_clause:
// the patterns of one, that is written at `at`. Gives the label of who comes next.
typedef struct Match Match;
Match *read_clauses(Reader *r, const Face *f, const GateVal *const *v);
uint32_t read_clause(Reader *r, Match *m, const Face *f, uint32_t at);
// The stages after e, whose name is `name` (0: it is not one).
Expr read_stages(Reader *r, Expr e, uint64_t name, const Type *want, int statement, int last,
                 int *ends);
void read_stages_on(Reader *r, Expr *e, const Type *want); // those that go on from an arm

// ---- array.c: after the `(` of each -------------------------------------------------------------
Expr read_fold(Reader *r, uint32_t at);
Expr read_map(Reader *r, uint32_t at);
GateArray read_array_named(Reader *r, uint64_t hash, GateArray a); // `hash` := a
void read_hides(Reader *r, uint64_t hash); // the name means another thing from here on

// ---- print.c ------------------------------------------------------------------------------------
void read_print(Reader *r, const Expr *e); // after its `(`; or only e, that was read

// ---- body.c -------------------------------------------------------------------------------------
uint64_t read_who(const Reader *r, const Type *f);      // as a CALL says it
TearStrand *read_strand(const Reader *r, uint64_t who); // of whom a CALL calls
// The names of a function, for its body: what a literal reads, and the parameters.
// Gives the values of each parameter. (Of one with clauses, the parameters have no name yet.)
const GateVal *const *read_names(Reader *r, const Type *is, const Face *f);
// What a literal of one line gives, whose type is not written.
const Type *read_line_type(Reader *r, uint32_t body);
// The value of a constant, or the first of a variable, whose text begins at item->open.
void read_module_value(Reader *r, const Item *it, Face *f);

static inline void read_made(Reader *r, Expr *e) // a comparison becomes a value
{
    if (e->kind == EXPR_VALUE && e->v.kind == GATE_COMPARE)
    {
        e->v = gate_made(r->g, e->v);
    }
}

static inline Expr read_made_expr(Reader *r, int above)
{
    Expr e = read_expr(r, above);
    read_made(r, &e);
    return e;
}

static inline Expr expr_value(GateVal v, uint32_t at)
{
    return (Expr){.kind = EXPR_VALUE, .at = at, .v = v};
}

#endif
