// resolve.h (v3): the declaration pass. Turns the declarations of one file into symbols and
// scopes (a port of v2's sema_declare):
//   - a struct is a domain: its fields and methods live in its own scope
//   - a top-level callable whose first parameter is `self: T` belongs to struct T of this file;
//     with a bare `self` (or `self: <module>`) it belongs to the module itself
//   - `name(...): T { }` and `name := (...) T { }` are defined once
//   - `T name(...)` may be defined again with other parameter types (an overload set); with the
//     same types, the definitions are clauses, tried in order, and they take disjoint values
// Bodies are not resolved here: that needs types.
#ifndef MODAL_V3_RESOLVE_H
#define MODAL_V3_RESOLVE_H

#include "v3/ast/ast.h"
#include "v3/base/diag.h"
#include "v3/base/vec.h"
#include "v3/sema/scope.h"

#include <string.h>

// `show(self: grid)` with `grid := type.each(...)` in this file: the struct is made later, from
// the other files, and the method is attached to it then.
typedef struct
{
    Node *method, *binding;
} EachMethod;

typedef struct ClauseEntry ClauseEntry;
typedef struct ModuleSet ModuleSet;

typedef struct
{
    const Unit *u;
    ModuleSet *ms;      // the set it is a unit of (NULL: declared alone)
    uint32_t unit;      // its index in the set
    uint32_t file;      // the diagnostics' id of the file
    const char *domain; // the folder's name: `self: <folder>` is the module too
    uint32_t domain_len;
    Scope *scope;    // the module's
    VEC(Sym *) syms; // every symbol, in order of declaration
    VEC(Sym *) names; // those of errors (SYM_F_ERROR)
    VEC(EachMethod) each_methods;
    int errors; // how many errors were reported
    // the index of the names defined more than once (clause.c)
    ClauseEntry *clauses;
    uint32_t clauses_cap, clauses_used;
    VEC(Sym *) groups; // the first definition of those, and of what has a literal for a parameter
    uint8_t each;      // the file binds a struct of `type.each`: 0 not asked, 1 no, 2 yes
} Resolver;

#define RESOLVE_NO_FILE UINT32_MAX // declared before it has an id: nobody will see its messages
// Declares the file `u` (diagnostics file id `file`) into the REGION_CHECK region; returns the
// number of errors reported.
int resolve_unit(Resolver *r, const Unit *u, uint32_t file, ModuleSet *ms, uint32_t unit,
                 const char *domain, uint32_t domain_len);
// A file declared before its place in the set was known (front.c) takes it. Nothing else that
// resolve_unit makes depends on it.
void resolve_place(Resolver *r, const Unit *u, uint32_t file, ModuleSet *ms, uint32_t unit);

// ---- a big file, declared by several workers (front.c)
//
// What resolve_unit makes of a file with nothing wrong in it. The unit needs its tree only at the
// end. Each step is for all the pieces, or parts, before the next:
//   resolve_piece    a job for each piece: the symbols of its declarations
//   resolve_pieces   once: the number each piece begins at, and the module's table
//   resolve_listed   a job for each piece: its symbols in the list of the file's } at the
//   resolve_part     a job for each part of the table: the names that are there  } same time
//   resolve_end      once. 0: something is wrong, or rare: the file is to be declared in order
enum
{
    RESOLVE_PART_BITS = 4,
    RESOLVE_PARTS = 1 << RESOLVE_PART_BITS
};

typedef struct
{
    Sym *first, *last; // chained by `next`, as they are not in a scope yet
} SymLine;

typedef struct
{
    Resolver structs, rest; // the symbols of its structs, with all that is in them; and the others
    uint32_t structs_at, rest_at;
    // by the part of the table their name is in, and, for a method written outside its struct, the
    // struct's name
    SymLine names[RESOLVE_PARTS], methods[RESOLVE_PARTS];
} ResolvePiece;

typedef struct
{
    _Alignas(64) Resolver r;
    Scope table;     // the module's, as this part sees it
    VEC(Sym *) left; // methods whose `self` is not a struct of the file
} ResolvePart;

void resolve_piece(ResolvePiece *p, const Unit *u, Node *decls);
void resolve_pieces(Resolver *r, const Unit *u, const char *domain, uint32_t domain_len,
                    ResolvePiece *p, uint32_t n, ResolvePart *part);
void resolve_listed(Resolver *r, const ResolvePiece *p);
void resolve_part(ResolvePart *part, uint32_t k, const ResolvePiece *p, uint32_t n);
int resolve_end(Resolver *r, const ResolvePiece *p, uint32_t n, const ResolvePart *part);

// ---- shared by resolve.c and clause.c
void resolve_error(Resolver *r, DiagCode code, uint32_t tok, const char *a0, const char *a1);
void resolve_warning(Resolver *r, DiagCode code, uint32_t tok, const char *a0, const char *a1);
const char *resolve_text(const Resolver *r, uint32_t tok); // the token's text, NUL-terminated
const char *resolve_line(const Resolver *r, uint32_t tok); // the token's line, as text
static inline const Token *res_tok(const Resolver *r, uint32_t tok)
{
    return &r->u->toks[tok];
}
static inline const char *res_chars(const Resolver *r, uint32_t tok)
{
    return r->u->src + r->u->toks[tok].start;
}
static inline int is_self_name(const Resolver *r, uint32_t tok)
{
    const Token *t = res_tok(r, tok);
    return t->len == 4 && memcmp(r->u->src + t->start, "self", 4) == 0;
}

// The struct a type function gives (typefn.c); the symbol is returned, its members declared.
Sym *resolve_made_struct(Resolver *r, uint32_t name_tok, Node *decl);

// A method written outside any struct, `show(self: grid)`, attached to the struct `grid := type.each(...)` made.
void resolve_attach(Resolver *r, Sym *made, Node *method);

// The parameters of a callable declaration (a method, or `name := (params) T { }`).
Node *callable_params(const Node *decl);
// The result type of a callable declaration; NULL when it has none.
Node *callable_ret(const Node *decl);

// A number's value (decimal or hex, `_` allowed); 0 when it is not one. `*overflow` says it does
// not fit 64 bits (constant.c).
int number_value(const char *s, uint32_t len, uint64_t *out, int *overflow);

// ---- clause.c
int clause_has_patterns(const Node *params);
// Would a definition with parameters `mine` repeat one of the group that starts at `first`?
enum
{
    CLAUSE_NEW,      // no: it is another overload, or a clause
    CLAUSE_SAME,     // the same types and patterns as `*other`
    CLAUSE_SHADOWED, // `*other` takes every value of these types, so this one would never run
};
int clause_conflict(Resolver *r, Sym *first, Node *mine, Sym **other);
// `added`, a definition with parameters `mine`, joins the group of `first`.
void clause_link(Resolver *r, Sym *first, Sym *added, Node *mine);
// After the declarations: every group of clauses ends with one that takes every value, and the
// clauses with patterns take disjoint values.
void clause_check(Resolver *r);

#endif
