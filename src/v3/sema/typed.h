// typed.h (v3): what the check knows, read by the lowering. Read only: nothing here reports an
// error or changes a type; a question the check cannot answer says so (T_NONE, NULL, 0).
#ifndef MODAL_V3_TYPED_H
#define MODAL_V3_TYPED_H

#include "v3/sema/module.h"
#include "v3/sema/types.h"

typedef struct Typed Typed;

// The result of a check_set (which reported nothing): c is the checker it gave back.
typedef struct Ck Ck;
Typed *typed_open(Ck *c);
// Several threads may read what the check knows: each through a fork of its own (what a question
// changes for a while, as typed_enter, is in it), all over the same tables, which are frozen while
// they do: nothing is added to them. With TEAR_FREEZE in the environment the memory they are in is
// read-only from typed_freeze(1) to typed_freeze(0), so a write is a fault at the line that makes it.
Typed *typed_fork(const Typed *t);
// Everything the door gives from here on is noted in r (reads.h); NULL: no more.
typedef struct Reads Reads;
Reads *typed_reads_new(void);
void typed_reads(Typed *t, Reads *r);
// After the round, when what the check knows is whole: `key` is of the text of fn and of what the
// declarations in r show to others; `answers` is of what was answered about the nodes of fn, which is
// what the check made of its body.
typedef struct
{
    uint64_t key, answers;
} ReadsKey;
ReadsKey typed_reads_key(const Typed *t, const Reads *r, Sym *fn);
void typed_freeze(int on);

const Types *typed_types(const Typed *t);
const ModuleSet *typed_set(const Typed *t);
const Mod *typed_mod(const Typed *t, uint32_t unit);

// ---- nodes
TypeId typed_type(const Typed *t, const Node *n); // T_NONE: not recorded
int typed_rollback(const Typed *t, const Node *define); // `n, e := f()` gives its arena back on an error
Sym *typed_ref(const Typed *t, const Node *n);    // the declaration a name or a member names
const Node *typed_made(const Typed *t, const Node *n); // the call a stage or `xs.push(v)` is, as it
                                                       // reads (`push(&xs, v)`): n when it is none
int typed_known(const Typed *t, const Node *n, int64_t *value); // a size query that was answered

// ---- clauses and patterns
typedef struct
{
    enum
    {
        TP_VALUE = 1,
        TP_RANGE,
        TP_TEXT,
    } kind;
    uint64_t lo,
        hi; // a value as a register holds it (negative: two's complement); a range, both included
} TypedPattern;
// What a literal pattern (a clause's parameter, an arm's pattern) takes, for a subject of `type`
// read in the unit `home`. 0: not a pattern known while compiling.
int typed_pattern(const Typed *t, const Mod *home, const Node *pat, TypeId type, TypedPattern *out);
// The clause tried after `fn` when its patterns do not match (the next definition of the same
// name with the same parameter types); NULL: the last.
Sym *typed_next_clause(const Typed *t, Sym *fn);

// 1 + the side of a union that a pattern or a value given to a union names; 0: none
int typed_side(const Typed *t, const Node *n);
int typed_default_side(const Typed *t, const Node *v, TypeId type); // the same of a default, of a parameter of `type`

// ---- results that can fail
int typed_fn_fails(Sym *fn);           // the result says `, error`
int typed_fn_nil(Sym *fn);             // the result says `, nil`
int typed_fn_returns(const Typed *t, const Sym *fn); // nothing it reaches stops, or fills the stack
uint64_t typed_comptime_steps(const Typed *t);       // what the compiler may run (build.modal)
uint64_t typed_comptime_depth(const Typed *t);
const uint8_t *typed_said(const Typed *t, size_t *n); // what the programs it ran wrote
uint64_t typed_stack(const Typed *t); // how many bytes a recursion may take (`stack`, build.modal)
uint64_t typed_fork_message(const Typed *t); // how much of a failed branch's message a fork keeps (UINT64_MAX: all)
uint32_t typed_error_id(const Typed *t, const Sym *s); // the number of an error's name (module.h)
int typed_named_type(const Typed *t, const Mod *home, const Node *n, TypeId *type);

// A name read where a side of a union is open (an arm of a match on it): 1 + the side; its field
// is typed_ref. 0: none.
int typed_opened(const Typed *t, const Node *n);
// The target of this node is read through its struct's nameless field: that field. NULL: it is not.
Sym *typed_body(const Typed *t, const Node *n);
// The nameless field of a struct type (a literal's nameless value goes there), or NULL.
Sym *typed_body_field(const Typed *t, TypeId type);
// A union is a struct with a field per side (nil has none) and, last, the side word.
int typed_is_union(const Typed *t, TypeId type);
int typed_union_index(const Typed *t, Sym *st, int side); // side -1: the word; -1: nil's (none)

// ---- declarations
const Node *typed_fn_node(const Sym *fn);             // the MethodDecl or FnLit
Node *typed_fn_params(const Typed *t, const Sym *fn); // after `self`
// Does the body of fn write what its parameter named by `tok` holds? A struct given by value is the
// function's own, though its name is immutable (R82): `h.k = 1` writes the copy, and so does a method
// of it that writes `self`. A parameter nobody writes may be passed as it is.
int typed_fn_writes(const Typed *t, const Sym *fn, uint32_t tok);
// A name looked up by its text, in a module or in a struct (NULL: it is not there).
Sym *typed_declared(const Typed *t, const Mod *m, const char *name, uint32_t len);
Sym *typed_member(const Typed *t, const Sym *st, const char *name, uint32_t len);
// Where a byte of a unit is, in lines: what a `site` says of a call.
void typed_position(const Typed *t, const Mod *m, uint32_t off, uint32_t *line, uint32_t *col);
// The index-th local of the function around that the literal `lit` reads (a parameter of its own,
// after the declared ones): its name's token and type. 0: no more.
int typed_capture(const Typed *t, const Sym *lit, uint32_t index, uint32_t *tok, TypeId *type);
// What every call of `fn` passes after its written arguments: the captures of fn itself (a literal),
// then those of each function fn was made for (`map(xs, x: x + base)`: map's specialization takes
// `base` too, and gives it to the literal). The index-th, or 0.
typedef struct
{
    const Sym *lit; // the literal that reads it
    uint32_t tok;   // its name there
    TypeId type;
} TypedHidden;
int typed_hidden(const Typed *t, const Sym *fn, uint32_t index, TypedHidden *out);
// The function a parameter `f: function(...)` of a specialization stands for (NULL: no such
// parameter). It is known while compiling, so it is not passed.
Sym *typed_param_function(const Typed *t, const Sym *fn, const Node *param);
int typed_fn_is_generic(const Typed *t, Sym *fn); // a generic as written (not its specializations)
// Reading the body of a specialization: the facts of its nodes are kept under it. typed_enter
// makes `fn` the one read (a function that is not a specialization: the nodes as written) and
// gives back what to restore; typed_leave restores it. Calls nest.
typedef struct
{
    uint32_t spec_id;
    const void *binding;
    int in_body;
} TypedMark;
TypedMark typed_mark(const Typed *t); // (to leave a body whose reading stops in the middle)
TypedMark typed_enter(const Typed *t, const Sym *fn);
void typed_leave(const Typed *t, TypedMark mark);
// A parameter of a specialization that its call gave as a type (`T: type`): known while
// compiling, so it is not passed.
// The type that a name stands for in the specialization entered (its `T`); T_NONE: it is no such name.
TypeId typed_bound(const Typed *t, const Mod *home, uint32_t tok);
int typed_param_is_type(const Typed *t, const Sym *fn, const Node *param);
TypeId typed_ret_type(const Typed *t, Sym *fn);
// A function as a value reads: `function span.width(): i32`. 0: a generic, which has no one signature.
size_t typed_fn_text(const Typed *t, Sym *fn, char *buf, size_t cap);
TypeId typed_param_type(const Typed *t, Sym *fn, const Node *param);
TypeId typed_value_type(const Typed *t, Sym *s); // a field or a module-level value
TypeId typed_resolve(const Typed *t, const Mod *home, const Node *type_node, Sym *owner);
Sym *typed_target(const Typed *t, Sym *s);         // through an import binding
Sym *typed_struct_of(const Typed *t, TypeId type); // a struct, or a pointer to one
TypeId typed_struct_type(const Typed *t,
                         Sym *st); // the type of a struct (it exists: the check made it)
int typed_is_std(const Typed *t, Sym *s, const char *module, const char *member); // std.io.print

// ---- values the compiler computed (comptime.c, docs/comptime.md §1): a module-level value or
// variable whose initializer the compiler ran. The program gets the result, as data.
typedef struct
{
    uint32_t off, len;   // a slice inside the value: its address word is at `off`, its length at off + 8
    const uint8_t *text; // the bytes it views (a copy: the compiler's memory is gone)
} TypedText;
typedef struct
{
    int64_t number;       // a number, a bool or an error, as a register holds it (bytes == NULL)
    const uint8_t *bytes; // a struct or a string, as it lies in memory (the slices' words are zero)
    uint32_t size;
    const TypedText *texts;
    uint32_t ntexts;
} TypedConst;
int typed_const(const Typed *t, const Sym *s, TypedConst *out); // 0: not computed

// ---- layout and constants
uint32_t typed_size(const Typed *t, TypeId type); // 0: no layout
uint32_t typed_align(const Typed *t, TypeId type);
// The number of a type as the program holds it (`typeof(x).id`): the order they were made in, so a type
// made elsewhere may change it.
int64_t typed_type_number(const Typed *t, TypeId type);
uint32_t typed_nfields(const Typed *t, Sym *st);
TypeId typed_field_type(const Typed *t, Sym *st, uint32_t index);
int typed_field_index(const Typed *t, Sym *st, const Sym *field); // -1: not a field of it
uint32_t typed_field_offset(const Typed *t, Sym *st, uint32_t index);
// The exact value of a constant expression (Go's rule); 0 when it is not one or does not fit
// 64 bits (*neg_big: it is above INT64_MAX, so it is meant as unsigned).
int typed_exact(const Typed *t, const Mod *home, const Node *n, int64_t *value, int *above_i64);
// The text of a token of a unit.
const char *typed_text(const Typed *t, const Mod *m, uint32_t tok, uint32_t *len);
int typed_tok_is(const Typed *t, const Mod *m, uint32_t tok, const char *word);

#endif
