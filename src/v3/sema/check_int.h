// check_int.h (v3): what the parts of the checker share (check.c, decls.c, constant.c, sig.c).
#ifndef MODAL_V3_CHECK_INT_H
#define MODAL_V3_CHECK_INT_H

#include "v3/sema/check.h"
#include "v3/sema/layout.h"
#include "v3/sema/types.h"

#define CHECK (&regions[REGION_CHECK])

typedef __int128 Exact;

typedef struct
{
    uint32_t tok; // the name's token (in the unit being checked)
    TypeId type;
    uint8_t mut;     // can be assigned to: type-first parameters and locals (`T x`)
    uint8_t context; // a context parameter (`arena: arena`)
    uint8_t param;   // a parameter, not a local declared in the body
    uint8_t bound;   // bound with `name := value`: immutable (2: a `for`'s name)
    uint64_t below;  // an index in range: a `for` over an array of this many (0: not known)
} Local;

// What a checked node is known by (the tables of v2's unit->types and unit->refs, only for the
// nodes that are read again): kept in a hash from the node's address.
typedef struct
{
    const Node *node;
    Sym *ref;
    TypeId type;
    int64_t value; // a size query (sizeof...): the number it is, when known
    uint8_t known;
} NodeInfo;

typedef struct Ck Ck;
extern Ck *ck_result; // the checker of the last check_set, for typed.c
struct Ck
{
    ModuleSet *ms;
    Types ts;
    LayoutEnv lay;
    Mod *m;            // the unit being checked
    Sym *owner;        // the struct that owns the callable being checked (NULL: the module)
    Sym *fn;           // the function whose body is checked
    int has_self;      // the callable declares `self`
    int implicit_self; // domain config: a bare member name stands for self.name
    int in_body;       // inside a function (locals are looked up)
    TypeId ret;        // declared result of the callable being checked
    int fails, gives_nil;
    VEC(Local) locals;
    uint32_t block_base; // first local of the innermost block
    TypeId expect;       // the type of the place the next expression goes (for this one only)
    uint32_t out;        // OUT_*: what was met that this stage does not cover
    int errors;
    int resolving_signature;
    // the node table
    NodeInfo *info;
    uint32_t info_cap, info_used;
    // domain configuration read once per module
    uint32_t depth;
};

// ---- diagnostics
void ck_error(Ck *c, DiagCode code, uint32_t tok, const char *a0, const char *a1, const char *a2,
              const char *a3);
const char *ck_text(const Mod *m, uint32_t tok); // the token's text, NUL-terminated
const char *ck_type(Ck *c, TypeId t);
const char *ck_text_n(const char *s, uint32_t len); // a type's spelling, NUL-terminated
static inline const Token *ck_tok(const Mod *m, uint32_t tok)
{
    return &m->unit.toks[tok];
}
int ck_tok_is(const Mod *m, uint32_t tok, const char *word);

// ---- node table
NodeInfo *ck_info(Ck *c, const Node *n, int add);

// ---- types of declarations (decls.c)
TypeId prim_type(const Mod *m, uint32_t tok);
void layout_env_init(Ck *c);
TypeId resolve_type(Ck *c, Mod *home, const Node *tn, Sym *owner, int loud);
TypeId alias_type(Ck *c, Sym *s);
int is_alias(Ck *c, Sym *s);
TypeId param_type(Ck *c, Mod *home, const Node *param, Sym *owner, int loud);
TypeId value_type(Ck *c, Sym *s);      // the type of a field or module-level value
TypeId symbol_type(Ck *c, Sym *s);     // a declaration named as a value
TypeId fn_ret_type(Ck *c, Sym *fn);    // a function's result
Sym *struct_of(Ck *c, TypeId t);       // the struct of a struct or a pointer to one; else NULL
Sym *resolve_target(Ck *c, Sym *s);    // an import binding's target (or s itself)
const Node *fn_node(const Sym *fn);    // the MethodDecl or FnLit of a callable
Node *fn_params(Ck *c, const Sym *fn); // its parameters after `self`
int fn_is_generic(Ck *c, Sym *fn);     // a signature that names a type a call gives
int fits(Ck *c, TypeId from, TypeId to);
int is_any_ref(Ck *c, TypeId t); // `*any`: any reference is one
const char *fn_name(const Sym *s);
void check_field_decl(Ck *c, Node *decl, Sym *owner);

// ---- constants (constant.c)
int exact_value(Ck *c, Mod *home, const Node *n, Exact *out);
int in_bounds(Ck *c, const Node *n, TypeId type);
int check_bounds(Ck *c, const Node *n, TypeId type);
int length_value(Ck *c, Mod *home, const Node *n, Exact *out);
int type_range(TypeId t, Exact *lo, Exact *hi, int *bits);

// ---- the check
TypeId check_expr(Ck *c, Node *n);
void check_callable(Ck *c, Node *decl, Sym *owner, Sym *sym);
void ck_note_out(Ck *c, uint32_t category);

// ---- --sig
void sig_print(Ck *c);
int sig_type_of(Ck *c, const Node *decl, char *buf, size_t cap);

#endif
