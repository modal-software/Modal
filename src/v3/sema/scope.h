// scope.h (v3): symbols and the scopes that hold them. A scope is a hash table of chains, sized
// once from the number of declarations it will hold and cut from the phase's region; a lookup
// compares the name's text, so no name is interned. The newest symbol of a name is found first.
#ifndef MODAL_V3_SCOPE_H
#define MODAL_V3_SCOPE_H

#include "v3/ast/ast.h"
#include "v3/base/region.h"

typedef enum
{
    SYM_NONE,
    SYM_STRUCT,
    SYM_FIELD,
    SYM_METHOD, // a function: callable, the first of its overloads
    SYM_CONST,  // a value, or a name for a type (`text: []u8`)
    SYM_IMPORT,
    SYM_TYPEFN, // `vec(T: type): struct { ... }`: a function that gives a type
} SymKind;

enum
{
    SYM_F_MUT = 1u << 0, // a mutable field or variable; for a method, type-first: overloadable
    SYM_F_REGISTERS = 1u << 1, // a struct with a field placed at an offset (`u32 dr @ 0x00`)
    SYM_F_PUBLIC = 1u << 2,    // another domain uses it: it is part of its domain's face
    SYM_F_LITERAL = 1u << 3,   // a function literal, written in a body (fnlit.c)
    SYM_F_CAPTURES = 1u << 4,  // a literal that reads locals of the function around it
    SYM_F_SPEC = 1u << 5,      // a function made once per type: its bindings are in Ck.specs
    SYM_F_PATTERNS = 1u << 6,  // a function with a literal among its parameters: `fact(u64 0)`
    SYM_F_ERROR = 1u << 7,     // the name of an error: `bad: error` (`error last` is a variable)
};

typedef struct Scope Scope;
typedef struct Sym Sym;

struct Sym
{
    uint8_t kind; // SymKind
    uint8_t flags;
    uint8_t carries;  // the check: 0 not known, 1 no field holds a view or a reference, 2 one does
    uint8_t owns;     // the check: 0 not known, 1 being decided, 2 no owner, 3 owner (R54)
    uint32_t id;      // the order of declaration
    uint32_t unit;    // the unit (ModuleSet index) it is declared in
    uint32_t tok;     // the token that names it
    uint32_t hash;    // of the name
    const char *name; // in the source, not NUL-terminated
    uint32_t len;
    Sym *owner; // the struct it is a member of
    Node *decl;
    Scope *members;     // a struct's scope
    Sym *next;          // in its bucket
    Sym *next_overload; // the next definition of the same name (of one `T name(...)`)
    // what the check learns (types.h): 1 + the index of a struct in the type table (0: none yet);
    // the type of a module-level value (vstate 0: not read yet, 1: being read, 2: read), or of the
    // result of a function when nobody wrote it (2: found, 3: it depends on itself, see inferred.c)
    uint32_t tref;
    uint32_t vtype;
    uint8_t vstate;
    uint8_t generic; // its signature names a type a call gives: 0 not asked ahead, 1 no, 2 yes (fn_is_generic)
    uint32_t fx;   // 1 + its number among the functions the call graph knows (0: none yet)
    uint32_t gen;  // generic.c: 0 not asked, 1 not generic, else 2 + its index in Ck.generics
    uint32_t each; // module.c: 1 + the index in ModuleSet.each of the `type.each` struct this is (0: none)
    uint32_t made; // typefn.c: 1 + the index in Ck.made of the type function's struct this is (0: none)
    uint32_t spec; // generic.c: 1 + the index in Ck.specs of the specialization this is (0: none)
    uint32_t home_spec; // a literal's: the spec_id of the body that holds it (what it knows is kept there)
};

struct Scope
{
    Sym *owner;
    Sym **buckets;  // 1 << (32 - shift): a name's is at the top bits of its hash
    uint32_t shift; // (so the names that begin a hash alike are together: resolve_part)
    uint32_t count;
};

uint64_t sym_hash(const void *data, size_t len, uint64_t seed);
int sym_order(const void *a, const void *b); // qsort of a Sym * array by the order of declaration

// A scope starts with a power of two at least nbuckets and grows (doubling) when it holds twice as
// many symbols: methods attached from outside a struct are not counted by it. What it is made of is
// cut from REGION_CHECK of the thread that adds to it: one worker declares a file, another attaches
// more to it.
Scope *scope_new(Sym *owner, uint32_t nbuckets);
// A body reaches the rest of the program by the names in it, and every name is looked up here: while the
// check of one is noted on this thread, so is each question (checked.c).
extern _Thread_local struct Checked *checking;
void scope_told(const Scope *in, const char *name, uint32_t len);
Sym *scope_find(const Scope *s, const char *name, uint32_t len);
Sym *scope_same(const Scope *s, const Sym *sym); // the one that has the name of `sym`
void scope_insert(Scope *s, Sym *sym);

#endif
