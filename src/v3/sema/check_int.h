// check_int.h (v3): what the parts of the checker share (check.c, decls.c, constant.c, sig.c).
#ifndef MODAL_V3_CHECK_INT_H
#define MODAL_V3_CHECK_INT_H

#include "v3/sema/check.h"
#include "v3/sema/layout.h"
#include "v3/sema/typed.h"
#include "v3/sema/types.h"
#include "tear/tear.h"

#include <string.h>

#define CHECK (&regions[REGION_CHECK])

typedef __int128 Exact;

typedef struct
{
    uint32_t tok; // the name's token (in the unit being checked)
    TypeId type;
    uint8_t mut;     // can be assigned to: type-first parameters and locals (`T x`)
    uint8_t context; // a context parameter (`arena: arena`)
    uint8_t param;   // a parameter, not a local declared in the body
    uint8_t nonzero; // inside an arm whose values exclude 0: as a divisor it needs no guard
    uint8_t bound;   // bound with `name := value`: immutable (2: a `for`'s name)
    uint64_t below;  // an index in range: a `for` over an array of this many (0: not known)
    uint8_t side;    // inside an arm that opened this union: 1 + the side that is open (0: none)
    Sym *err_of;     // `n, e := f()`: the function whose error `e` holds
    uint8_t frame;   // holds a reference into this function's frame (`a: *T = &T{ ... }`)
    uint8_t heap; // `[n]T buf` (R58): its elements are written, never assigned (2: a view of one)
    uint8_t moved_how; // MV_*: where its value went (an owner, R54)
    uint8_t dies;   // DIES_*: its memory is this function's, or it views such memory (0: neither)
    uint32_t moved; // 1 + the token of the move (0: not moved): read again, it is an error
    uint32_t moved_to;  // the token it went to (a local, a field), or the function it was passed to
    uint32_t dies_tok;  // the token of the array it is or views (its own: it is that array)
    uint32_t dies_base; // where the locals of that array's block start: it ends with that block
    uint32_t block;     // where the locals of its block start (the parameters' and the body's: the
                        // function's)
    uint32_t refers;    // 1 + the local it refers to, bound once with `p := &b` (0: not known)
    Sym *moved_fn;      // MV_ARG: the function it was passed to
    uint8_t call;       // `a := f(x)`, called later as `a()`: holds that call, its arguments bound
    uint32_t key;       // G1: what it reaches among the parameters (forks.c)
    uint32_t vt, nvt; // what it may view through calls, or of the parameters (Vw.t[vt .. vt + nvt))
} Local;

// Memory that ends when the function returns, or its block ends (Local.dies): a view of it is not
// kept past them (in the result, a field, a module's variable, a local declared before).
enum
{
    DIES_LOCAL = 1, // an array local (`[3]u8 a = {}`, `c := a`)
    DIES_COPY,      // a type-first array parameter: the function's own copy of its argument
    DIES_GIVEN,     // `[n]T buf` (R58): given back at the return
    DIES_STRUCT,    // a struct local or parameter (a copy) that holds an array by value (`s.arr`)
};

// Where a moved local's value went (Local.moved_how; moves, R54).
enum
{
    MV_LOCAL = 1, // into a local, by its name's token
    MV_FIELD,     // into a field, by the field's token
    MV_ELEM,      // into an element
    MV_ARG,       // to a parameter: moved_fn is the function
    MV_RETURN,    // the result: nothing of the body runs after it
};

// What a checked node is known by (the tables of v2's unit->types and unit->refs, only for the
// nodes that are read again). They lie in the order the nodes were checked, which is the order the
// lowering reads them in, and a node finds its own by where it is in the parse region (check.c).
typedef struct
{
    Sym *ref;
    Node *made;    // the call this node is, as it reads (`push(&xs, v)`: the AST is as parsed)
    Sym *body;     // the node's target is read through its struct's nameless field, this one
    int64_t value; // a size query (sizeof...): the number it is, when known
    TypeId type;
    uint8_t known;
    int8_t side;      // a value given where a union is expected, or an arm's pattern: 1 + its side
    int8_t open;      // a name read where a side is open: 1 + that side (its field is `ref`)
    uint8_t rollback; // `n, e := f()`: the arena the call takes goes back on an error (DEFINE_ROLLBACK)
} NodeInfo;

// The infos of the body of a specialization: each has its own for the same node, so they are found
// by both, in a hash.
typedef struct
{
    const Node *node; // NULL: the slot is free
    uint32_t spec, at;
} SpecInfo;

// Functions made once per type (generic.c, docs/comptime.md §3.2)
typedef struct Spec Spec;
typedef struct GenericInfo GenericInfo;
typedef struct InferredSet InferredSet; // inferred.c
typedef struct
{
    Sym *fn;
    GenericInfo *g;
} OwnGeneric;

// What a struct's declaration says of it, kept in its symbol the first time it is asked (Sym.owns,
// Sym.carries). A job keeps what it is the first to ask, and the union writes it in the symbol.
typedef enum
{
    FACT_OWNS,
    FACT_CARRIES,
} Fact;
typedef struct
{
    Sym *st;
    uint8_t fact, value;
} OwnFact;

// A struct a type function made for one set of types (typefn.c)
typedef struct TypeMade TypeMade;

// A local of the function around a literal that the literal reads: it takes it as a parameter of
// its own after the ones it declares, and every call passes it (lambda lifting: no closure object).
typedef struct
{
    Sym *lit;
    uint32_t tok;
    TypeId type;
    uint32_t next; // 1 + the literal's next one (0: the last)
} FnCapture;
#define LITERAL_ID 0x400000u // the id of the first literal: the others follow

// A literal whose parameter is a pattern alone (`(0..10) { ... }`) is typed by its first call and
// checked then, seeing the locals that were there where it is written.
typedef struct
{
    Sym *lit;
    Node *node;
    uint32_t nlocals;
} PendingLit;

#define CK_COVER_LEVELS 32
typedef struct ResultUnion ResultUnion;
typedef struct
{
    Sym *fn;
    TypeId type;
    uint8_t busy;
} ResultSlot; // `[.]T`: what a function's body returns (resarr.c)

typedef struct Ck Ck;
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
    uint32_t units_done; // the units of ms below this have been checked: later ones came on demand
    int type_arg; // the identifier checked is a type a call gives (`same(id, 5)`: a name of a type is fine)
    int quiet; // an expression checked only for its type: what it reports is reported again later
    int resolving_signature;
    // the node table: infos[1 ..], and which one a node has: node_at[its place in the parse region]
    NodeInfo *infos;
    uint32_t *node_at;
    const char *nodes;
    SpecInfo *spec_at;
    uint32_t spec_cap, spec_used;
    VEC(ResultUnion *) anon_unions; // the unions results made (unions.c)
    // placement (stage 3b)
    Sym *placed_owner; // check_register's count of the fields with an offset, of this struct
    int placed_count;
    // arms and unions (stage 3b)
    TypeId arm_want;               // the union a match that is a value is expected to give
    void *covers[CK_COVER_LEVELS]; // the covers of the matches being checked, by depth
    int match_depth;               // matches inside arms of matches
    const Node *handled;           // the call whose error (or nil) the construct around it takes
    int self_side;                 // in an arm of `if *self { ... }`: 1 + the side open
    int var_side;                  // in an arm that opened a module's variable: 1 + the side open
    Sym *open_var;                 // that variable
    // moves (R54): an owner's locals, the first local of the innermost for's body (one before it
    // moved there is used again the next turn), checking an assignment's target (it revives)
    int mv_on, mv_target, mv_for;
    uint32_t loop_base;
    int heap_on; // the body has memory of its own (Local.dies): where a view of it goes is looked
                 // at
    int returning_ref;  // checking `return &point{ ... }`: built in self's storage
    int local_ref;      // checking a local's `&point{ ... }`: built in this function's frame
    uint32_t body_base; // where the locals of the function's body start (after its parameters)
    uint32_t fn_base;   // its first local
    int pw_fork;        // checking a branch of a fork: it only reads what it shares (G1)
    int vw_on;          // a parameter, or self, may be viewed by the result (vw_result looks)
    int relays_pending; // a reference to an immutable was given to a call that may give it back
    uint32_t pw_self, pw_global, pw_any, pw_all; // G1: the keys of self, the module, any place
    struct Pw *pw;                               // what bodies write through parameters (forks.c)
    struct Vw *vw;                               // what results view and calls keep (flow.h)
    // the facts over the call graph (effects.c): noted as the bodies are checked, closed after them
    struct Fx *fx;
    const Node *guard;       // the call `n, e := f()` binds: f's panics are `e`'s
    VEC(const Node *) tails; // the calls that are their body's last act (tail_mark)
    uint32_t tail_base;      // tails[tail_base ..] are the body being checked's
    // function literals and captures (fnlit.c)
    Sym *literal;          // the literal whose body is being checked (NULL: none)
    uint32_t literal_name; // the token of the binding that names the literal about to be checked
    int nlits;             // the literals being checked, outermost first
    Sym *lits[16];
    uint32_t lit_base[16]; // the first local of each (what is below it is the function around)
    VEC(FnCapture) captures;
    VEC(uint32_t) capture_of; // of each literal, by its number: 1 + its first capture (0: none)
    VEC(PendingLit) pending;
    uint32_t nliterals;
    // functions made once per type: what is known of each generic, each specialization made, the
    // one whose names are being read (binding) and whose body is being checked (spec_id, 1 + index)
    VEC(GenericInfo *) generics;
    InferredSet *inferred;     // the functions whose result has no type written (NULL: there are none)
    Sym *result_of;            // the function whose result type is being read: `[.]T` asks its body
    VEC(ResultSlot) results;   // resarr.c
    VEC(Sym *) done; // the functions whose body is checked, in the order the checks end (--audit lists by it)
    VEC(Spec *) specs;
    uint32_t *spec_tab, spec_tab_cap; // by what each is made for: 1 + its index in specs, 0 empty
    // in a job: the ones its body is the first to ask for, numbered after the program's, and the
    // functions its body is the first to ask about (generic.c)
    VEC(Spec *) own_specs;
    VEC(OwnGeneric) own_generics;
    VEC(OwnFact) own_facts;
    const Spec *binding;
    VEC(TypeMade *) made; // the structs type functions made, each once for its types
    uint32_t made_head;   // the ones before it have their fields checked
    uint32_t each_head;   // type.each's structs (ModuleSet.each) before it have their fields checked
    const EachMade *each_bind; // while a rule of type.each is applied: its parameter (F) is each_type
    TypeId each_type;
    int each_loud;        // the rule of type.each reports (once per struct: while its fields are checked)
    uint32_t spec_id, spec_head;
    // the values the compiler computed (comptime.c)
    struct CtStore *ct;
    // domain configuration read once per module
    uint32_t depth;
    Tear *tear;           // who runs the jobs
    struct Bodies *bodies; // the rounds of bodies (jobs.c)
    struct StdReach *reach; // the functions of std that the program names (NULL: all are checked)
    struct Open *open;      // the program is kept open (again.c); NULL: it is checked once
    int note_checks;       // MODAL3_CHECKS: what each body read and gave is asked for (reads.c)
    struct BodyWork *job; // this is the fork of a worker, checking a body as a job (jobs.c); NULL: alone
};

typedef enum
{
    NAME_MISSING,
    NAME_LOCAL,
    NAME_SELF,
    NAME_BUILTIN,
    NAME_SYMBOL,
    NAME_MEMBER,
    NAME_WILDCARD,
} NameKind;

// ---- diagnostics
void ck_error(Ck *c, DiagCode code, uint32_t tok, const char *a0, const char *a1, const char *a2,
              const char *a3); // (a code whose status is 0 is a warning: it is not counted)
const char *ck_text(const Mod *m, uint32_t tok); // the token's text, NUL-terminated
const char *ck_type(Ck *c, TypeId t);
const char *value_text(Ck *c, const Node *n); // how a value is written, NULL if longer than a path
const char *ck_text_n(const char *s, uint32_t len); // a type's spelling, NUL-terminated
static inline const Token *ck_tok(const Mod *m, uint32_t tok)
{
    return tok_at(m->unit.toks, tok);
}
// Is the token this word? (here, so that the length and the comparison of a word written in the
// call are known while compiling: a few bytes at once, no call)
static inline __attribute__((always_inline)) int ck_tok_is(const Mod *m, uint32_t tok, const char *word)
{
    const Token *t = ck_tok(m, tok);
    size_t n = strlen(word);
    return t->len == n && memcmp(m->unit.src + t->start, word, n) == 0;
}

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
int fn_writes_param(Ck *c, const Sym *fn, uint32_t tok); // reads.c: typed_fn_writes
int fn_is_generic(Ck *c, Sym *fn);     // a signature that names a type a call gives
int fits(Ck *c, TypeId from, TypeId to);
int is_any_ref(Ck *c, TypeId t); // `*any`: any reference is one
const char *fn_name(const Sym *s);
void check_field_decl(Ck *c, Node *decl, Sym *owner);

// ---- constants (constant.c)
Exact cv_value(TypeId t, uint64_t v); // clauses_check.c: a value as a cover orders it
Exact cv_min(TypeId t);
Exact cv_max(TypeId t);
int exact_value(Ck *c, Mod *home, const Node *n, Exact *out);
int in_bounds(Ck *c, const Node *n, TypeId type);
int check_bounds(Ck *c, const Node *n, TypeId type);
int length_value(Ck *c, Mod *home, const Node *n, Exact *out);
int type_range(TypeId t, Exact *lo, Exact *hi, int *bits);

// ---- names and locals (check.c), for the parts of the check kept in their own files
NameKind find_name(Ck *c, uint32_t tok, Sym **sym, TypeId *type);
int local_find(Ck *c, uint32_t tok);
void push_local(Ck *c, uint32_t tok, TypeId type, int mut);
TypeId set_type(Ck *c, const Node *n, TypeId t);
int same_text(const Mod *m, uint32_t a, uint32_t b);
TypeId self_type(Ck *c);
int fn_fails(Sym *fn); // the result says `, error`
int fn_nil(Sym *fn);   // the result says `, nil`
void ck_note_use(Ck *c, Sym *member);
void check_return(Ck *c, const Node *at, Node *value);
TypeId define_with_error(Ck *c, Node *define, TypeId type);
void error_goes_up(Ck *c, uint32_t at, Sym *fn);

#define OPEN_SELF -2 // a match opened `self` (the local's index otherwise; -1: none)
#define OPEN_VAR -3  // a match opened a module's variable

// ---- slices, a struct's body, `==` of structs, the types that own memory (slices.c)
int type_owns(Ck *c,
              TypeId t); // R54: a struct holding a writable slice, or one that does, or an array
#define SYM_ID_UNION 0x800000u // from here on: the unions results made, and their fields (unions.c)
Sym *field_of_decl(Ck *c, Sym *st, const Node *decl);
TypeId member_type(Ck *c, Sym *st, const Node *decl);
Sym *body_field(Ck *c, TypeId t); // the nameless field of a struct (or of what a pointer points to)
TypeId to_body(Ck *c, const Node *parent, TypeId type); // the body's type; the fact kept on parent
TypeId body_step(Ck *c, const Node *n);                 // ... that `x[i]` reads; T_NONE: x itself is indexed
void check_body_decl_field(Ck *c, Node *decl, Sym *owner, TypeId declared);
TypeId check_slice(Ck *c, Node *n, TypeId base);
int writable_slice(Ck *c, Node *n);
// The structs a walk over fields is inside of. One that holds itself has an error of its own
// (check_holds) and no end: the walk stops where it comes back.
typedef struct Within
{
    const Sym *st;
    const struct Within *out;
} Within;
static inline int is_within(const Within *w, const Sym *st)
{
    for (; w && w->st != st; w = w->out)
    {
    }
    return w != NULL;
}
TypeId struct_eq_refusal(Ck *c, TypeId t, char *path, size_t size, int *owner);

// ---- moves, R54 (moves.c)
typedef struct
{
    Local *was; // locals[0..n), as they were: only their moves are read
    uint32_t *moved, *to;
    Sym **fn;
    uint8_t *how;
    int n;
} MvFork;
void mv_take(Ck *c, const Node *e, uint32_t to, int how, Sym *fn);
void mv_used(Ck *c, const Node *id, Local *l);
void mv_fork(Ck *c, MvFork *f);
void mv_arm(Ck *c, MvFork *f, const Node *body);
void mv_join(Ck *c, MvFork *f, int every);
int always_returns(const Node *n);

// ---- views of memory that ends, and references into the frame (views.c)
extern const char the_result[]; // the place a returned value goes
Local *local_named(Ck *c, const Node *id);
int holds_array(Ck *c, TypeId t);
int vw_carries_type(Ck *c, TypeId t); // a view, a reference, or a struct that holds one
void dies_mark(Ck *c, Local *l, int kind);
void dies_bind(Ck *c, Local *l, TypeId want, const Node *e, int assigned);
void heap_kept(Ck *c, const Node *e, TypeId want, const char *where);
Local *place_local(Ck *c, const Node *target);
int frame_reference(Ck *c, const Node *e);
Local *kept_view_of(Ck *c, const Node *e, TypeId want, const Node **at);
TypeId check_runtime_array(Ck *c, Node *decl);
Sym *std_stage_function(Ck *c, TypeId t, uint32_t tok); // std's array.modal / bytes.modal function a stage reaches
TypeId result_array(Ck *c, TypeId elem, const Node *tn, int loud); // `[.]T` (resarr.c)

// ---- places: what may be written (places.c)
int place_field(Ck *c, const Node *place);
int immutable_root(Ck *c, const Node *id, const Node **ident);
void no_kept_write_ref(Ck *c, const Node *value);
int check_immutable_target(Ck *c, Node *assign, const Node *target);
void fork_assign(Ck *c, const Node *target, uint32_t tok); // G1: a write in a branch of a fork
void fork_sys_call(Ck *c, uint32_t at);                    // G1: a system call in a branch

// ---- unions, U2 (unions.c)
int union_sym(const Sym *s);
int union_type(Ck *c, TypeId t);
int union_nil(const Sym *st);
Sym *union_field(Ck *c, Sym *st, int side, int *count);
int union_sides(Ck *c, Sym *st);
TypeId side_type(Ck *c, Sym *st, int side);
void side_text(Ck *c, Sym *st, int side, char *buf, size_t cap);
void sides_text(Ck *c, Sym *st, char *buf, size_t cap); // `u64, text or nil`
int side_for(Ck *c, Sym *st, TypeId have);
int check_side(Ck *c, const Node *n, TypeId have, TypeId want);
TypeId default_type(const Node *v); // of a parameter's default, a literal
void check_union_decl(Ck *c, const Node *decl, Sym *st);
#define MAX_RESULT_SIDES 8
TypeId resolve_result_union(Ck *c, Mod *home, const Node *tn, Sym *owner, int loud);
TypeId give_side(Ck *c, Node *n, TypeId have, TypeId want);
TypeId read_open(Ck *c, Node *n, TypeId t, int side);
Sym *open_union(Ck *c, Node *match, int ns, TypeId *types, int *local, Sym **var);
int side_named(Ck *c, const Node *pat, Sym *st);
int is_named_type(Ck *c, const Node *n, TypeId *type); // a name of a type, as a pattern writes it

// ---- arms (arms.c)
TypeId check_arms(Ck *c, Node *n, TypeId want); // a match, a stage, or what a stage is
TypeId check_match(Ck *c, Node *n);
int is_statement(const Node *result); // a block, a return, an assignment, a declaration, a loop
int call_gives_nil(Ck *c, const Node *call);
TypeId check_error_match(Ck *c, Node *n);
int call_fails(Ck *c,
               Node *call); // a call (not checked yet) of a function that says `, error`/`, nil`

// ---- patterns (clauses_check.c)
typedef struct
{
    enum
    {
        PATTERN_VALUE = 1,
        PATTERN_RANGE,
        PATTERN_TEXT,
    } kind;
    uint64_t lo, hi;
    uint32_t tok;
} CkPattern;
int pattern_check_param(Ck *c, const Node *param, TypeId type); // a clause's pattern, loud
int arm_pattern(Ck *c, const Node *pat, TypeId type, CkPattern *out);
int arm_pattern_loud(Ck *c, const Node *pat, TypeId type, CkPattern *out);
int ends_pattern(Ck *c, const Node *pn, TypeId type, CkPattern *out, int loud);
int pattern_const(Ck *c, const Node *e, TypeId type, uint64_t *v);
int ty_signed(TypeId t);
uint64_t ty_max(TypeId t);

// ---- placement (placement.c)
void check_register(Ck *c, const Node *decl, Sym *owner, TypeId declared);
void check_device(Ck *c, const Node *decl, TypeId declared);

// ---- function literals and captures (fnlit.c)
TypeId fnlit_expr(Ck *c, Node *n);                    // a literal written in a body: its type
void fnlit_read_outer(Ck *c, uint32_t tok, int at);   // a local of the function around is read
void fnlit_call_waiting(Ck *c, Sym *lit, Node *args); // the first call types a pattern-only literal
void fnlit_enter(Ck *c, Sym *lit);                    // check_callable of a literal begins ...
void fnlit_leave(Ck *c);                              // ... and ends
// checked.c: a message of the body this thread checks says a line: of its own text, of where s is written
void reads_std_type(void);
void reads_own_place(void);
void reads_beyond(uint32_t tok, int member); // a name nothing declares: is it a member of some struct, may `.*` bring it
int wildcard_provides(Ck *c, uint32_t tok);
const Sym *member_named(const Ck *c, uint32_t tok);
void reads_found(const Sym *s); // what the check found of s was asked for
void reads_place_of(const Sym *s);
int fn_is_literal(const Sym *fn);

// ---- functions made once per type (generic.c)
GenericInfo *generic_of(Ck *c, Sym *fn); // NULL: not (yet) one made once per type at its calls
const Spec *spec_of(const Ck *c, const Sym *fn); // the specialization a symbol is, or NULL
int spec_bound_len(Ck *c, const Mod *home, const Node *target, uint64_t *out);
uint32_t spec_clause(const Ck *c, uint32_t i);
Sym *spec_sym(const Ck *c, uint32_t i); // the i-th specialization made, in the order they were
Sym *specialize(Ck *c, Sym *fn, GenericInfo *g, Node *args, uint32_t at); // for this call's types
uint32_t spec_nfunctions(const Spec *sp); // the functions it was made for
Sym *spec_function(const Spec *sp, uint32_t i);
int fn_takes_captures(Ck *c, const Sym *fn); // it, or a function it was made for, reads locals around it
int spec_type_param(const Spec *sp, const Node *param); // the parameter is a type the call gave
Sym *spec_function_param(const Spec *sp, const Mod *home, const Node *param); // `f: function(T)`: the one given
int spec_length_param(const Spec *sp, const Mod *home, const Node *param); // `xs: []T`: an array of its length
TypeId length_param_type(Ck *c, const Spec *sp, Mod *home, const Node *param, Sym *owner,
                         int loud);
void specs_drain(Ck *c); // check the specializations made, each once
TypeId bound_type(Ck *c, const Mod *home, uint32_t tok); // T of the specialization being read
int bound_number(Ck *c, const Mod *home, const Node *n, uint64_t *out); // a number a call gave
TypeId sym_param_type(Ck *c, Sym *fn, const Node *param); // a parameter, under fn's bindings
void begin_unit(Ck *c, Mod *m);
int type_variable(Ck *c, const Mod *home, const Node *tn); // a name of std's `T: type`
int type_has_variable(Ck *c, const Mod *home, const Node *t); // a type that names one
int type_left_open(Ck *c, const Mod *home, Sym *fn, const Node *t); // ... or whatever else only a call says

// ---- types made by type functions (typefn.c)
TypeId typefn_apply(Ck *c, Mod *home, const Node *tn, Sym *owner, int loud); // `pair(u8)`
TypeId typefn_bound(Ck *c, const Mod *home, Sym *owner, uint32_t tok);   // T in a struct it made
const Sym *typefn_made(const Ck *c, uint32_t i); // the i-th struct a type function gave (NULL: no more)
Sym *typefn_of(Ck *c, TypeId t, const TypeId **types, uint32_t *n); // the function, if made by one
TypeId typefn_call(Ck *c, Sym *fn, const Node *call); // `pair(u8)` as a value: the type it makes
TypeId argument_type(Ck *c, const Node *a); // generic.c: the type a call's argument names
Sym *typefn_function(Ck *c, TypeId t, uint32_t name); // its file's function `name`, or NULL
TypeId typefn_method_call(Ck *c, Node *call, Sym *fn, TypeId base); // `xs.push(v)`: push(&xs, v)
int typefn_stage_call(Ck *c, Node *call, TypeId *type); // `xs.(pop)`: pop of the type function's file
void stage_by_address(Ck *c, Node *made, Sym *fn, TypeId known); // `&xs` for a `*T` first parameter
TypeId call_function(Ck *c, Node *call, uint32_t at, Sym *first);
Node *copy_node(const Node *n); // arms.c: a node with the same children, in no list
void typefn_drain(Ck *c); // the fields of the structs made, checked once
// type.each (module.c): the type of the field a declaration of a struct it made stands for, the rule
// applied to the type of the field of the struct it is made from. 0: tn is not one of them.
int each_field_type(Ck *c, Sym *owner, const Node *tn, TypeId *out);
void each_drain(Ck *c);                 // the fields of the structs made, checked once
int each_binding(const Ck *c, const Node *decl); // a `grid := type.each(...)`: no value of its own

// ---- the compiler's own run of module-level values and statements (comptime.c)
int ct_ran(const Ck *c, const Sym *fn); // a run for a value reached it
int ct_unsure(const Ck *c); // something was not run, for what the lowering does not cover
int ct_placed(const Ck *c); // something that was run has the number of a line
int ct_numbers_types(const Ck *c);           // ... or of a type
int ct_ran_same(const Ck *c, const Sym *fn); // ... it, or another clause of the same function
void ct_release(Ck *c); // writes the output the programs made while the compiler ran them
void ct_unit(Ck *c, Mod *m); // after the bodies are checked: what unit m's module level computes
int ct_find(const Ck *c, const Sym *s, TypedConst *out); // a value computed (typed_const)
// a limit of build.modal (std's `build.limit`) computed: its domain's name and what it allows (FX_ bits)
int ct_limit(Ck *c, Sym *s, const char **domain, uint32_t *dlen, int *allowed);

// ---- the bodies as jobs (jobs.c)
// What comes next writes, or asks, what is not settled while the jobs run: a job gives its body up
// here (it does not return), and the body is checked again in its turn, alone.
#define ck_alone(c) ck_alone_at(c, __FILE__, __LINE__) // (MODAL3_JOBS_WHY says which line)
void ck_alone_at(Ck *c, const char *file, int line);
uint8_t fact_known(const Ck *c, const Sym *st, Fact fact); // 0: not asked yet
void fact_keep(Ck *c, Sym *st, Fact fact, uint8_t value);
// Units in order, callees' first. `listed`: what the bodies create is to be listed, as v2 does.
void bodies_check(Ck *c, Mod *const *mods, uint32_t nmods, int listed);
// The tree is about to be written at `at`, `size` bytes (8 at most): put back if the body is given
// up. A body is its job's, tree and all; the tree of a function made once per type is of all that
// are made of it, so a job that checks one of those gives it up here.
void job_writes(Ck *c, void *at, size_t size);
void job_result(Ck *c, Sym *fn, TypeId t);
void job_placed(Ck *c, uint32_t place);
int job_loud(const Ck *c); // what is wrong with the body is kept, and it goes on (bodies.h)
void job_beside(Ck *c, const Node *n, uint32_t spec, uint32_t at);
const Ck *job_program(const Ck *c); // the check a job's is a fork of
void specs_check(Ck *c, uint32_t from, uint32_t to); // the bodies of these specializations
// check.c
void ck_info_start(Ck *c);
void ck_info_beside(Ck *c, const Node *n, uint32_t spec, uint32_t at); // infos[at] is n's, in that specialization
uint32_t *ck_info_place(const Ck *c, const Node *n); // which one it has (NULL: it is not of the parse region)
void ck_info_forget(Ck *c, const void *nodes, size_t bytes); // of the nodes that are, or were, there
#define CK_MAX_REPORTED 20 // the errors a program is told, at most (v2's MAX_REPORTED)
void check_body(Ck *c, Node *decl, Sym *in); // in: the struct it is a member of (NULL: of the file)
int has_body(const Node *decl);
int std_newly_reached(const Ck *c, const Mod *m, TokenSpan t);
uint32_t body_order(Ck *c, Node ***out);
void generic_ahead(Ck *c, Sym *fn); // generic.c: is fn made once per type? found, and kept in it
const Sym *spec_generic(const Spec *sp);
#define SPEC_GIVEN 8 // the most things one is made for
int spec_given(const Spec *sp, uint32_t i, TypeId *t, uint32_t *len, const Sym **fn); // the i-th thing it was made for (0: no more)
const Spec *spec_by_id(const Ck *c, uint32_t id); // 1 + its index
Mod *spec_home(const Ck *c, uint32_t id);
void spec_check(Ck *c, uint32_t id); // its body, as a job or alone
// the specializations a job's body asked for first, joined to the program's with the body's types:
// from here on spec_now(c, s) is the program's own for one of them (or s itself)
void specs_join(Ck *c, Spec *const *own, uint32_t n, const OwnGeneric *asked, uint32_t nasked, TypesJoin *types);
Sym *spec_now(const Ck *c, Sym *s);
// The lists of the program that what the bodies leave is put in, one body after the other. How many
// each job's body has for each, and then where in the list they go.
typedef enum
{
    AT_EDGES, AT_IDS, AT_MATCHES, AT_NILS, AT_ARENAS,        // effects.c
    AT_OWN, AT_PW_EDGES, AT_FORKS, AT_IMMS, AT_RELAYS,       // forks.c
    AT_LINKS, AT_FACTS, AT_ESC,                              // vterms.c
    AT_LISTS,
} AtList;
// A job's facts of the call graph: taken (n: how many for each list), let go, and joined in two steps.
// In the order of the bodies, one after the other: its functions have their numbers in the program,
// which is what it gives (num: the log has no use for them after). When all have them and there is
// room, each body puts its own in their places, any number of them at once.
// n more in a list, and n is where they begin.
#define ROOM(v, n)                                                                                 \
    do                                                                                             \
    {                                                                                              \
        uint32_t first = (v)->len;                                                                 \
        VEC_EXTEND(CHECK, (v), (n));                                                               \
        (n) = first;                                                                               \
    } while (0)
// One of these lists, whatever it is of; and all of them, for who replaces what one body left (again.c).
typedef struct
{
    void **data;
    uint32_t *len, *cap;
    size_t elem;
} AnyList;
typedef struct
{
    AnyList at[AT_LISTS];
    uint32_t *late; // how many messages wait for the end (they are only of bodies that are never replaced)
} Lists;
#define LISTED(v) ((AnyList){(void **)&(v)->data, &(v)->len, &(v)->cap, sizeof(*(v)->data)})
typedef struct FxLog FxLog;
const FxLog *fx_take(Ck *c, uint32_t *n);
void fx_drop(Ck *c);
uint32_t *fx_number(Ck *c, const FxLog *l);
void fx_room(Ck *c, uint32_t *n); // n more in each list; n: the place of the first of them
void fx_put(const Ck *c, const FxLog *l, const uint32_t *num, const uint32_t *at);
// (again.c) How many things a log has for each list. What the program has of a function's own body: taken out,
// to be put again. Whether two logs, both joined, leave the same but for where it is written: what was asked
// of the program after the bodies has then the same answer.
void fx_counts(const FxLog *l, uint32_t *n);
uint32_t fx_functions(const FxLog *l); // how many it speaks of
void fx_lists(Ck *c, Lists *l);
typedef struct
{
    uint8_t flags, panics, own;
} FxOwn;
FxOwn fx_own(Ck *c, const Sym *fn);
void fx_own_clear(Ck *c, const Sym *fn);
int fx_log_same(const FxLog *a, const uint32_t *anum, const FxLog *b, const uint32_t *bnum);
void fx_open_again(Ck *c, int closed); // before fx_finish is run again; closed: the graph was, before it
int fx_is_closed(Ck *c);
// (effects_again.c) A body takes the place of another: before anything of it is noted, and once it
// was joined (was: NULL, when what it leaves is the same). The graph follows, and is closed again
// where that reaches.
void fx_edit(Ck *c);
void fx_edited(Ck *c, const FxLog *was, const uint32_t *wnum, const FxLog *is, const uint32_t *num);
uint32_t fx_made(const Ck *c,
                 const uint32_t **which); // whose answer the last closing made (NULL: that of all)
const char *fx_graph_wrong(Ck *c);        // a check: NULL, or what of it is not what the lists say
// What the end of the check says of the others that a function's code is made with: does it always
// come back (fx_returns)? By arena, in memory of r: does it go back on an error?
int fx_returns_at(const Ck *c, uint32_t f);
uint8_t *fx_rolls(Ck *c, Region *r, uint32_t *n);

// ---- the check
TypeId check_expr(Ck *c, Node *n);
void check_callable(Ck *c, Node *decl, Sym *owner, Sym *sym);
int is_std_type(Ck *c, TypeId t); // std's `type`: a type as a value (generic.c)
int type_param_used(const Mod *home, Sym *fn, const Node *p, Ck *c); // generic.c
void spec_constant_assert(Ck *c, const Node *call, const Sym *fn); // generic.c
void ck_note_out_at(Ck *c, uint32_t category, const char *f, int l);
#define ck_note_out(c, k) ck_note_out_at(c, k, __FILE__, __LINE__)

// ---- facts over the call graph, settled after the last body (effects.c, docs/v3-resultados.md 3f)
// What a body does that its callers inherit: a call (and whether the callee's errors and panics go
// up from it, and whether it grows the stack), the errors it returns, the panics it can raise. The
// graph is built once, here, and the passes that follow read it: fx_error_set now, and the writes
// and the views of the functions (forks.c, views_finish.c) walk the same calls.
enum
{
    EE_ERRORS = 1, // the callee's errors go up from the caller
    EE_PANICS = 2, // its panics go up too (the call is not a boundary)
    EE_CALLS = 4,  // a call (every one: what the callee uses, it uses)
    EE_GROWS = 8,  // not the caller's last act: in a recursion, the stack grows (panic.stack)
    EE_UNREAD = 16 // nobody reads the error it gives: one that comes back stops the program
};
enum
{
    PANIC_DIVISION = 1,
    PANIC_INDEX,
    PANIC_ASSERT,
    PANIC_ANYTYPE,
    PANIC_UNHANDLED,
    PANIC_RAISED,
    PANIC_STACK,
};
typedef struct
{
    uint32_t from, to; // function numbers (Sym.fx - 1)
    uint8_t flags;
} FxEdge;
void fx_seen(Ck *c, Sym *fn);   // its body is checked here
void fx_panic(Ck *c, int kind); // the function being checked can raise it
void fx_any(Ck *c);             // it returns an error it holds: which one is not known
void fx_error(Ck *c, uint64_t id,
              const Sym *name); // it returns this error (name: NULL for a panic)
void fx_edge(Ck *c, Sym *to, uint8_t flags);
void fx_frame(Ck *c, TypeId t); // it holds a struct or an array of its own
void fx_tail_mark(Ck *c, const Node *value);
int fx_tail_jumps(Ck *c, const Node *call, Sym *fn);
typedef struct
{
    uint8_t panics; // a mask of 1 << (PANIC_* - 1)
    int any;        // it returns an error it holds
    uint32_t n;     // the errors, in the order they are found
    const uint64_t *ids;
    const Sym *const *names;
    int whole;      // every function it reaches has its body checked
    int std_unseen; // ... and one of those that has not is std's: its facts are not here
} FxSet;
void fx_error_set(Ck *c, Sym *fn, FxSet *out);
// the arena given back on an error (results.c notes the call, effects.c decides once the graph is
// closed: does the callee, or one it calls, use a mutable module variable?)
void fx_global(Ck *c); // the function being checked reads or writes a mutable module variable
void fx_arena_note(Ck *c, const Node *define, Sym *callee, int blocked, uint32_t tok);
int fx_boundary(Ck *c, uint32_t k, const Mod **m, uint32_t *tok, char *text, size_t cap); // --audit
// the kind effects (docs/comptime.md §2): what a function does that its callers do too
enum
{
    FX_PRINTS = 1,    // print, write, std.sys.put, an `out`
    FX_DEVICE = 2,    // a device register
    FX_GLOBAL = 4,    // a mutable module-level variable, read or written
    FX_ALLOCATES = 8, // it takes the `arena` context
    FX_ERROR = 16,    // an error can come back from it
    FX_STOPS = 32,    // a panic can end the program from it
    FX_SYSTEM = 64,   // a system call (std.sys.call)
    FX_KIND = FX_PRINTS | FX_DEVICE | FX_GLOBAL | FX_SYSTEM,
};
void fx_note(Ck *c, int fx, uint32_t tok);   // the function being checked has it, first met here
int fx_kinds(Ck *c, Sym *fn);                // its kind effects and its callees', -1: not checked here
int fx_effects(Ck *c, Sym *fn);              // ... and the errors and panics that come back
uint64_t ct_steps(Ck *c);                    // ... `comptime_steps` and `comptime_depth`
uint64_t ct_depth(Ck *c);
const uint8_t *ct_said(const Ck *c, size_t *n); // what ct_release wrote (of a compile that is once)
uint64_t ct_stack(Ck *c);                       // build.modal's `stack`
uint64_t ct_fork_message(Ck *c);             // build.modal's `fork_message` (UINT64_MAX: "all")
int fx_returns(const Ck *c, const Sym *fn);  // it always comes back: no panic goes up from it
const char *fx_names_of(int fx);             // "prints, error" or "none"
const char *fx_reason(Ck *c, Sym *fn, int fx); // "prints, util.modal:8"

// Asked by a body and answered when the last one is checked. `n, e := f()`, where f says it cannot
// fail: is e always nil? (`tok`: e; unread: nobody reads it, so one that comes stops the program.)
void fx_nil(Ck *c, uint32_t tok, Sym *callee, int unread);
// `if e { ... }` on the error of `f`'s call: do its arms take all that can come back?
void fx_match(Ck *c, uint32_t tok, Sym *callee, int value, const uint64_t *taken, uint32_t ntaken);
void ck_error_late(Ck *c, DiagCode code, uint32_t tok, const char *a0, const char *a1);
int fx_domain_limit(Ck *c, uint32_t domain); // what its limit in build.modal allows (FX_ bits), -1: none
void fx_finish(Ck *c); // the call graph is settled: the passes over it (errors, writes, views)

// ---- --sig
void sig_print(Ck *c);
int sig_type_of(Ck *c, const Node *decl, char *buf, size_t cap);

#endif
