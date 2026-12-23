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
    VEC(EachMethod) each_methods;
    int errors; // how many errors were reported
    // the index of the names defined more than once (clause.c)
    ClauseEntry *clauses;
    uint32_t clauses_cap, clauses_used;
} Resolver;

#define RESOLVE_NO_FILE UINT32_MAX // declared before it has an id: nobody will see its messages
// Declares the file `u` (diagnostics file id `file`) into the REGION_CHECK region; returns the
// number of errors reported.
int resolve_unit(Resolver *r, const Unit *u, uint32_t file, ModuleSet *ms, uint32_t unit,
                 const char *domain, uint32_t domain_len);
// A file declared before its place in the set was known (front.c) takes it. Nothing else that
// resolve_unit makes depends on it.
void resolve_place(Resolver *r, const Unit *u, uint32_t file, ModuleSet *ms, uint32_t unit);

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
