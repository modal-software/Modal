// check.c (v2): names, invocations and types inside bodies.
//
// Before anything can be generated, every body is resolved and typed:
//   - a name is a local, a parameter, `self`, a module-level declaration, an import binding,
//     a member reached through implicit self (when the domain enables it), or it is an error
//   - `f(args)` must name a function; the number of arguments selects the definition (any of
//     them, for an overload set) and each argument must fit its parameter
//   - `value.name` and `value.name(args)` are resolved through the type of `value`, which is
//     also where use across domains is recorded: a member another domain uses is public
//   - `T.name(args)` on a struct type calls the method on a fresh zero value (a constructor)
//   - a local takes the type of its initializer; a return must fit the declared type
//
// The results are left in two per-node tables on the unit, which is all a backend reads:
//   unit->types[node]  the type of the expression
//   unit->refs[node]   the declaration a name or an invocation resolved to
#include "v2/compiler/cx.h"
#include "v2/compiler/syntax/parser/parser.h"
#include "v2/compiler/ast/visitor.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LOCALS 256

// Functions made once per type (see specialize): the specializations and their bound names. A
// function takes any number of parameters known while compiling: each array has n entries (nt
// for the types written as values), allocated for this one (study §3.4: they were 8 at most).
typedef struct
{
    SymId fn, of;  // the specialization and the generic function
    uint32_t n;
    NameId *names;
    TypeId *types;    // a type parameter's type (T_NONE for a value)
    uint8_t *is_value;
    uint64_t *values; // a value parameter's value (`i` of field(v, i))
    NodeId *texpr;    // the signature's types written as values (`T.at(i).of`)
    TypeId *ttype;    // and the types they stand for, here
    uint32_t nt;
    SymId *fns;       // the functions it is for (those of values with is_value 2), nfns of them
    uint32_t nfns;
    uint8_t generated, queued;      // checked for the backend / waiting for its turn
    uint8_t failed;                 // a type of its signature could not be computed: reported
    uint32_t index;                 // its place: SPEC_AT(index) is this one
    uint32_t depth;                 // specializations made inside one another down to this one
    uint32_t call_unit, call_tok;   // the call that made it: where a false constant assert is shown
    uint8_t assert_told;            // (one such report for it)
    SymId next;                     // the next clause's specialization, made with its check
} Spec;
// 0 a type, 1 a value, 2 a function (its symbol in values); is_value NULL: all types.
#define SPEC_IS_VALUE(sp, i) ((sp)->is_value ? (sp)->is_value[i] : 0)
// Parameters known while compiling, as a function's signature and body give them: their place in
// the parameter list (-1: a type variable, read from the arguments) and their names. Grown as they
// are found.
typedef struct
{
    int *index;
    NameId *names;
    int cap;
} Bound;

static void *grow_or_die(void *p, size_t bytes)
{
    p = realloc(p, bytes ? bytes : 1);
    if (!p)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    return p;
}

static void bound_room(Bound *b, int need)
{
    if (need <= b->cap)
    {
        return;
    }
    int cap = b->cap ? b->cap * 2 : 16;
    while (cap < need)
    {
        cap *= 2;
    }
    b->index = (int *)grow_or_die(b->index, (size_t)cap * sizeof(int));
    b->names = (NameId *)grow_or_die(b->names, (size_t)cap * sizeof(NameId));
    b->cap = cap;
}

static void bound_free(Bound *b)
{
    free(b->index);
    free(b->names);
    memset(b, 0, sizeof(*b));
}

// No limit on how many: they are kept in blocks that never move (a binding points into one while
// a nested one is made). A chain of specializations each made inside the last deeper than
// SPEC_DEPTH_MAX is an endless recursion on values known while compiling.
#define SPEC_BLOCK 1024
#define SPEC_BLOCKS_MAX 4096 // blocks: 4M specializations
#define SPEC_DEPTH_MAX 8192 // a recursion over fields is as deep as its struct has fields
static int resolving_signature; // a parameter's or a result's type: `[N]T` may name a length to bind
static SymId result_of;         // the function whose result type is being read: `[.]T` asks its body
static TypeId inferred_result(SymId fn);
static NodeId length_name_node(const Unit *u, NodeId param);
static NameId length_bound_name(const Token *param);
static int is_length_param(SymId fn, int i, NameId name);
static int is_function_param(SymId fn, int i);
static Spec *spec_blocks[SPEC_BLOCKS_MAX];
static inline Spec *SPEC_AT(uint32_t i) // a function: its argument is read once
{
    return &spec_blocks[i / SPEC_BLOCK][i % SPEC_BLOCK];
}
static uint32_t nspecs;

// A specialization's bindings: one allocation for names, types, values and is_value.
static void spec_bindings_alloc(Spec *sp, int k)
{
    size_t n = (size_t)(k ? k : 1);
    char *m = (char *)grow_or_die(NULL, n * (sizeof(uint64_t) + sizeof(NameId) + sizeof(TypeId) + 1));
    memset(m, 0, n * (sizeof(uint64_t) + sizeof(NameId) + sizeof(TypeId) + 1));
    sp->values = (uint64_t *)m; // (first: the widest, aligned)
    sp->names = (NameId *)(m + n * sizeof(uint64_t));
    sp->types = (TypeId *)(m + n * (sizeof(uint64_t) + sizeof(NameId)));
    sp->is_value = (uint8_t *)(m + n * (sizeof(uint64_t) + sizeof(NameId) + sizeof(TypeId)));
}

static void spec_bindings_free(Spec *sp)
{
    free(sp->values);
    free(sp->texpr);
    free(sp->ttype);
    free(sp->fns);
    sp->fns = NULL;
    sp->nfns = 0;
    sp->values = NULL;
    sp->names = NULL;
    sp->types = NULL;
    sp->is_value = NULL;
    sp->texpr = NULL;
    sp->ttype = NULL;
}

// Indexes over specs, so no lookup walks the table (a walk per function or per call made the
// check and the lowering O(functions x specializations)):
// - per symbol: the specialization it is (1 + its index), how many a generic has made, and the
//   generic's entry in `generics` (1 + its index);
// - a hash of (generic, arguments known while compiling) to the specialization made for them;
// - the specializations waiting to be checked, in the order they were queued.
typedef struct
{
    uint32_t spec;    // 1 + the index in specs of the specialization this symbol is, or 0
    uint32_t generic; // 1 + the index in generics of this function's entry, or 0
    uint32_t made;    // the specializations made of this generic function
} SpecSym;
static SpecSym *spec_syms;
static size_t spec_syms_cap;
static uint32_t *spec_hash;           // 1 + an index in specs, 0 for an empty bucket
static uint32_t spec_hash_cap;        // a power of two, at most half full
static uint32_t *spec_queue;          // each specialization is queued at most once
static uint32_t spec_queue_cap, spec_queue_head, spec_queue_tail;

static SpecSym *spec_sym(SymId fn)
{
    if (fn >= spec_syms_cap)
    {
        size_t cap = spec_syms_cap ? spec_syms_cap : 1024;
        while (cap <= fn)
        {
            cap *= 2;
        }
        SpecSym *grown = (SpecSym *)realloc(spec_syms, cap * sizeof(SpecSym));
        memset(grown + spec_syms_cap, 0, (cap - spec_syms_cap) * sizeof(SpecSym));
        spec_syms = grown;
        spec_syms_cap = cap;
    }
    return &spec_syms[fn];
}

static uint32_t spec_key(SymId of, int k, const TypeId *types, const uint64_t *values)
{
    uint64_t h = 1469598103934665603ull ^ of;
    h = (h ^ (uint64_t)k) * 1099511628211ull;
    for (int j = 0; j < k; j++)
    {
        h = (h ^ types[j]) * 1099511628211ull;
        h = (h ^ values[j]) * 1099511628211ull;
        h ^= h >> 29;
    }
    return (uint32_t)(h ^ (h >> 32));
}

// The specialization of `of` made for these arguments, or NULL.
static Spec *spec_find(SymId of, int k, const TypeId *types, const uint64_t *values)
{
    for (uint32_t b = spec_key(of, k, types, values) & (spec_hash_cap - 1); spec_hash_cap;
         b = (b + 1) & (spec_hash_cap - 1))
    {
        if (!spec_hash[b])
        {
            return NULL;
        }
        Spec *s = SPEC_AT(spec_hash[b] - 1);
        if (s->of == of && s->n == (uint32_t)k && memcmp(s->types, types, (size_t)k * sizeof(TypeId)) == 0 &&
            memcmp(s->values, values, (size_t)k * sizeof(uint64_t)) == 0)
        {
            return s;
        }
    }
    return NULL;
}

static void spec_hash_put(const Spec *s)
{
    uint32_t b = spec_key(s->of, (int)s->n, s->types, s->values) & (spec_hash_cap - 1);
    while (spec_hash[b])
    {
        b = (b + 1) & (spec_hash_cap - 1);
    }
    spec_hash[b] = s->index + 1;
}

static void spec_insert(const Spec *s)
{
    if (2 * nspecs > spec_hash_cap) // grown and filled again from the blocks
    {
        spec_hash_cap = spec_hash_cap ? spec_hash_cap * 2 : 1024;
        free(spec_hash);
        spec_hash = (uint32_t *)calloc(spec_hash_cap, sizeof(uint32_t));
        for (uint32_t i = 0; i < nspecs; i++)
        {
            if (SPEC_AT(i) != s)
            {
                spec_hash_put(SPEC_AT(i));
            }
        }
    }
    spec_hash_put(s);
}

static void spec_enqueue(uint32_t index)
{
    if (spec_queue_tail == spec_queue_cap)
    {
        spec_queue_cap = spec_queue_cap ? spec_queue_cap * 2 : 256;
        spec_queue = (uint32_t *)realloc(spec_queue, spec_queue_cap * sizeof(uint32_t));
    }
    spec_queue[spec_queue_tail++] = index;
}
static const Spec *binding; // the specialization whose names resolve_type is reading under

typedef struct
{
    uint32_t tok;
    TypeId type;
    NameId name; // locals are told apart by interned name: an integer compare (LuaJIT)
    uint8_t mut;     // can be assigned to: type-first parameters and locals (`T x`)
    uint8_t context; // a context parameter (`arena: arena`)
    uint8_t param;   // a parameter, not a local declared in the body
    uint8_t bound;   // bound with `name := value`: immutable, like everywhere else (2: a `for`'s name)
    uint8_t nonzero; // inside an arm whose values exclude 0: as a divisor it needs no guard
    uint64_t below;  // inside an arm whose values are 0 .. below - 1 (0: not known): an index in range
    uint8_t frame;   // holds a reference into this function's frame (`a: *T = &T{ ... }`)
    NodeId call;     // `a := f(x)` called later as `a()`: the call, its arguments bound (0: none)
    SymId err_of;    // `n, e := f()`: e is f's error (its arms are checked against f's set)
    uint32_t key;    // study G1: what it may reach (pw_roots), 0 outside a body
    uint8_t side;    // inside an arm on its union: 1 + the side open there, which its name reads
    uint8_t heap;    // `[n]T buf` (R58): its elements are written, it is never assigned (2: a view of one)
    uint8_t moved_how; // MV_*: where its value went (an owner, R54)
    uint32_t moved;    // 1 + the token of the move (0: not moved): read again, it is an error
    uint32_t moved_to; // the token it went to (a local, a field), or the function it was passed to
    uint8_t dies;       // DIES_*: its memory is this function's, or it views such memory (0: neither)
    uint32_t dies_tok;  // the token of the array it is or views (its own: it is that array)
    uint32_t dies_base; // where the locals of that array's block start: it ends with that block
    uint32_t vt, nvt;   // what it may view through calls, or of the parameters (vw_t[vt .. vt + nvt))
    uint32_t block;     // where the locals of its block start (a parameter's and the body's: the function's)
} Local;

// Memory that ends when the function returns, or its block ends (Local.dies): a view of it is
// not kept past them (in the result, a field, a module's variable, a local declared before).
enum
{
    DIES_LOCAL = 1, // an array local (`[3]u8 a = {}`, `c := a`)
    DIES_COPY,      // a type-first array parameter: the function's own copy of its argument
    DIES_GIVEN,     // `[n]T buf` (R58): given back at the return
    DIES_STRUCT,    // a struct local or parameter (a copy) that holds an array by value (`s.arr`)
    DIES_PLACE,     // a local whose address is taken (`&h`): in VwTerm only, Local.dies is never this
};

// Where a moved local's value went (Local.moved_how; moves, R54).
enum
{
    MV_LOCAL = 1, // into a local, by its name's token
    MV_FIELD,     // into a field, by the field's token
    MV_ELEM,      // into an element
    MV_ARG,       // to a parameter: moved_to is the function
    MV_RETURN,    // the result: nothing of the body runs after it
};

typedef struct
{
    NameId name; // 0: empty
    uint32_t at;
} LocalSlot;

typedef struct
{
    Unit *u;
    SymId owner;       // struct that owns the callable being checked, 0 = the module
    int has_self;      // the callable declares `self`
    int implicit_self; // domain config: a bare member name stands for self.name
    int in_callable;
    int pretyped; // check_args: the arguments were typed already (an overload chosen by them)
    int found_nonzero; // find_name: the local found is an arm binding that excludes 0
    NodeId found_call; // find_name: the local found holds a bound call (`a := f(x)`, then `a()`)
    TypeId ret; // declared return type of the callable being checked
    int nlocals;
    int block_base; // first local of the innermost block
    SymId literal;  // the function literal being checked, 0 if none
    int fn_base;    // its first local: a local below it belongs to the function around it
    uint32_t literal_name; // `name := (...) {...}`: the name the next literal is bound to
    SymId fn;              // the function whose body is being checked (its kind's facts)
    int returning_ref;     // checking `return &point{ ... }`: built in self's storage
    int local_ref;         // checking a local's `&point{ ... }`: built in this function's frame
    int fails;             // the function being checked says `, error`: an error may go up
    int gives_nil;         // ... says `, nil`: `return nil` is its nil side
    SymId body_owner;      // the function whose body (its tokens and nodes) is being checked
    uint32_t nliterals;    // the literals of it met so far (a build's: their names across runs)
    SymId lits[16];        // the literals being checked, outermost first, and each one's first local:
    int lit_base[16];      // a local below a literal's base is one it captures (context.md §60)
    int nlits;
    NodeId handled;        // the call `n, e := f()` binds: its error is the second name's
    NodeId guard;          // and that call, a boundary: its panics come back to it
    LocalSlot *lmap;       // past LOCALS_BY_WALK locals: name -> latest local (see local_find)
    uint32_t lmap_cap, lmap_used;
    // study G1, what a body writes through its parameters: the keys of self, of the module's
    // variables and of a place reached some other way, and the parameters a local bound some
    // other way may reach (all of them)
    uint32_t pw_self, pw_global, pw_any, pw_all;
    int pw_fork; // checking a branch of a fork: its calls are held to reading what they share
    TypeId expect; // the type of the place the next expression goes (`summary s = bytes.{ ... }`)
    SymId open_var;  // inside an arm of `if g { ... }`, a module's variable: it, and
    int var_side;    // 1 + the side open there
    int match_depth; // how many matches the one being checked is inside (covers_at)
    int self_side;   // inside an arm of `if *self { ... }`: 1 + the side open there
    TypeId arm_want; // the union the next match's arms give a side of (T_NONE: not one)
    int types_too; // the next expression may name a type (an argument taken as one): check_type_name
    // moves (R54): an owner's locals, the first local of the innermost for's body (one before it
    // moved there is used again the next turn), checking an assignment's target (it revives)
    int mv_on, loop_base, mv_target, mv_for;
    int heap_on; // the body has memory of its own (Local.dies): where a view of it goes is looked at
    size_t tail_base; // tails[tail_base ..]: the body's calls that are its last act (tail_mark)
    int vw_on;   // a parameter, or self, may be viewed by the result (vw_result looks)
    int body_base; // where the locals of the function's body start (after its parameters)
    int prune; // a std file: a body main cannot reach is not checked (sema_check_bodies)
    // (not cleared: the memsets stop at `locals`) the locals: first_locals, then the arena
    // past MAX_LOCALS (a limit no more: it was an error)
    Local *locals;
    uint32_t locals_cap;
    Local first_locals[MAX_LOCALS];
} Check;
static TypeId to_body(Check *c, NodeId parent, TypeId type);
static void side_tables(Unit *u, NodeId from);
static void open_side(Check *c, NodeId id, SymId st, int side);
static TypeId give_side(Check *c, NodeId id, TypeId have, TypeId want);
static int union_type(TypeId t);
static int side_for(SymId st, TypeId have);
static TypeId read_open(Check *c, NodeId id, TypeId t, int side);

// ---- effects and error sets (guards.md §5, step 6; study C1) ------------------------------------
//
// Noted while a body is checked, for every body (--sig or not): what it does that a caller can
// see (prints, a device, a mutable module variable, the arena), the panics it can raise (a guard
// the checker cannot prove away), the errors it returns, and its calls (whether their errors and
// their panics go up from it). The closure over the calls is computed once per set of facts
// (effects_close): `--sig` prints it as the function's kind and effect card, an `if e` on a
// call's error is checked against it at the end, and a boundary whose call can raise nothing is
// no boundary.
enum
{
    EE_ERRORS = 1, // the callee's errors go up from the caller
    EE_PANICS = 2, // its panics go up too (the call is not a boundary)
    EE_CALLS = 4,  // a call (every one: what the callee uses, it uses)
    EE_GROWS = 8,  // not the caller's last act: in a recursion, the stack grows (panic.stack)
};
// What makes a function "run time" (sema_fn_kind), and the arena: its own effects.
enum
{
    FX_OUTPUT = EFFECT_PRINTS,   // print, write, std.sys.put, an `out`
    FX_DEVICE = EFFECT_DEVICE,   // a register: a field placed with `@`, or a device
    FX_MUTABLE = EFFECT_GLOBAL,  // a mutable module-level variable, read or written
    FX_ALLOC = EFFECT_ALLOCATES, // the `arena` context
    FX_SYSTEM = EFFECT_SYSTEM,   // a system call (std.sys.call)
    FX_KIND = FX_OUTPUT | FX_DEVICE | FX_MUTABLE | FX_SYSTEM,
};
// Kept small (3 bytes a symbol, 12 a call, 16 a returned error) and outside the arena, which
// a big program fills with its bodies: malloc'd tables, grown in place.
enum
{
    EF_SEEN = 1, // its body was checked
    EF_ANY = 2,  // it returns an error it holds: which one is not known
    EF_GLOBALS = 8, // it uses a mutable module variable (an arena's memory could stay reachable there)
    EF_FRAME = 16,  // it holds a struct or an array of its own: its frame may be pointed into, and
                    // then no call of it can take the frame over (a call that ends it grows the stack)
};
typedef struct
{
    SymId from, to;
    uint8_t flags;
} ErrEdge;
typedef struct
{
    SymId fn;
    uint64_t id;
} ErrId;
static uint8_t *ef_panics, *ef_flags, *ef_fx; // own: per symbol
static size_t ef_cap;
static ErrEdge *ef_edges;
static size_t ef_nedges, ef_edges_cap;
static ErrId *ef_ids;
static size_t ef_nids, ef_ids_cap;
// Where a function's first effect of each kind is (for --sig's reason): a byte offset in its
// source, since a deferred body's tokens are gone once it is checked. One entry per function and
// kind it has itself, so the table grows with the effects, not with the symbols.
typedef struct
{
    SymId fn;
    uint32_t unit, at;
    uint8_t fx;
} FxWhere;
static FxWhere *fx_where;
static size_t fx_nwhere, fx_where_cap, fx_sorted;
static size_t ef_changes; // facts noted so far: the closure is computed again when it moved
// The closure. cl_fx: its effects and those of everything it reaches; cl_panics: the panics that
// come up to it; cl_flags: EF_ANY, and 4: whole (every function it reaches is checked).
static uint8_t *cl_panics, *cl_flags, *cl_fx;
static size_t cl_changes = (size_t)-1, cl_n; // cl_n: the functions it covers
// The calls as lists, cl_to[cl_adj[f] .. cl_adj[f + 1]) with their flags in cl_fl, and each
// function's own errors as ef_ids[cl_ids[f] .. cl_ids[f + 1]) (both sorted by caller).
static uint32_t *cl_adj, *cl_ids;
static SymId *cl_to;
static uint8_t *cl_fl;
static size_t ef_seen_count;

static void *grow(void *p, size_t *cap, size_t need, size_t size)
{
    if (need <= *cap)
    {
        return p;
    }
    size_t nc = *cap ? *cap : 256;
    while (nc < need)
    {
        nc *= 2;
    }
    p = realloc(p, nc * size);
    if (!p)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    *cap = nc;
    return p;
}

static void ef_fit(SymId fn)
{
    if (fn < ef_cap)
    {
        return;
    }
    size_t old = ef_cap, cap = ef_cap;
    ef_panics = (uint8_t *)grow(ef_panics, &cap, (size_t)fn + 1, 1);
    size_t cap2 = old;
    ef_flags = (uint8_t *)grow(ef_flags, &cap2, (size_t)fn + 1, 1);
    size_t cap3 = old;
    ef_fx = (uint8_t *)grow(ef_fx, &cap3, (size_t)fn + 1, 1);
    memset(ef_panics + old, 0, cap - old);
    memset(ef_flags + old, 0, cap - old);
    memset(ef_fx + old, 0, cap - old);
    ef_cap = cap;
}

static void note_seen(SymId fn)
{
    ef_fit(fn);
    if (!(ef_flags[fn] & EF_SEEN))
    {
        ef_flags[fn] |= EF_SEEN;
        ef_seen_count++;
        ef_changes++;
    }
}

// The body makes or holds a value of type t, which is not its caller's.
static void note_frame(const Check *c, TypeId t)
{
    if (c->fn && t >= T__PRIM_COUNT && (type_kind(t) == T_STRUCT || type_kind(t) == T_ARRAY))
    {
        ef_fit(c->fn);
        ef_changes += !(ef_flags[c->fn] & EF_FRAME);
        ef_flags[c->fn] |= EF_FRAME;
    }
}

static void note_panic(Check *c, int kind)
{
    if (c->fn)
    {
        ef_fit(c->fn);
        ef_panics[c->fn] |= (uint8_t)(1u << (kind - 1));
        ef_changes++;
    }
}

static void note_any(Check *c)
{
    if (c->fn)
    {
        ef_fit(c->fn);
        ef_flags[c->fn] |= EF_ANY;
        ef_changes++;
    }
}

static void note_error_id(Check *c, uint64_t id)
{
    if (c->fn)
    {
        ef_ids = (ErrId *)grow(ef_ids, &ef_ids_cap, ef_nids + 1, sizeof(ErrId));
        ef_ids[ef_nids++] = (ErrId){c->fn, id};
        ef_changes++;
    }
}

static void note_edge(Check *c, SymId to, uint8_t flags)
{
    if (!c->fn || !to || !flags)
    {
        return;
    }
    ef_edges = (ErrEdge *)grow(ef_edges, &ef_edges_cap, ef_nedges + 1, sizeof(ErrEdge));
    ef_edges[ef_nedges++] = (ErrEdge){c->fn, to, flags};
    ef_changes++;
}

// ---- what a function writes through its parameters (study G1) ---------------------------------
//
// The branches of a fork share what they are given: a branch reads it, never writes it. A
// function writes through a parameter when its body assigns to memory the caller sees through
// it: a field of `self` (given by reference), or an element or a field behind a pointer reached
// from it (`p[0] = v` with p: *[4]u8, `p.x = v` with p: *point). A parameter given by value
// (`p: point`, `b: [4]u8`) is the function's own copy: assigning to it writes nothing of the
// caller's. The module's variables are one more such parameter, given to every function.
//
// Each local has a key, and a key reaches the parameters its values reach: a local bound to an
// expression reaches what every name in it reaches, whatever the order of the statements (`r =
// p` after `r[0] = 1` counts), and a local bound some other way (an arm's value) reaches them
// all. At the end of a body its keys are closed, and its facts become the
// function's: the parameters it writes itself, and the calls that give a parameter on (written
// when the callee writes the one it is given as). sema_forks_finish closes them over the calls.
#define PW_GLOBAL (1u << 30) // the module's variables
#define PW_SELF (1u << 31)
static uint32_t pw_bit(int i) // parameter i (`self` apart): the 30th and those after share one
{
    return 1u << (i < 29 ? i : 29);
}

typedef struct
{
    uint32_t dst, src; // dst reaches what src reaches
} PwAlias;
typedef struct
{
    uint32_t key, unit, at; // what key reaches is given to callee as its parameter `param`
    SymId callee;
    uint32_t param;
    int field; // what is given is in a field declared mutable (PwWrite)
} PwPass;
typedef struct
{
    uint32_t key, unit, at; // a write through key
    uint8_t kind; // PW_WHOLE, or what makes it less than that
} PwWrite;
// A write of the thing itself; of a field declared mutable (`u32 k`), which is written whatever
// holds it is; and no write, but the reference is given to a parameter that asks for one that
// writes (`*holder h`): what is immutable has none to give.
enum { PW_WHOLE, PW_FIELD, PW_ASKED, PW_KINDS };
// The facts of the bodies being checked, each body's on top of those of the body around it.
static uint32_t *pw_roots; // per key: the parameters it reaches (key 0: none)
static size_t pw_nkeys = 1, pw_roots_cap;
static PwAlias *pw_alias;
static size_t pw_nalias, pw_alias_cap;
static PwPass *pw_pass;
static size_t pw_npass, pw_pass_cap;
static PwWrite *pw_write;
static size_t pw_nwrite, pw_write_cap;
static int pw_depth; // the bodies being checked: facts are noted only inside one

// A function's facts, kept to the end.
typedef struct
{
    SymId fn;
    uint32_t bits, unit, at; // it writes through bits itself, first at
    uint8_t kind;            // PwWrite's
} PwOwn;
typedef struct
{
    SymId from, to;
    uint32_t bits, param, unit, at; // from gives what bits reach to `to` as `param`
    int field;
} PwEdge;
typedef struct
{
    Unit *u;
    Token at, arg; // a copy: the body's tokens are gone by the end
    SymId callee;
    uint32_t param; // 0: the call itself (what the callee does to the module, a device)
} PwFork;
static PwOwn *pw_own;
static size_t pw_nown, pw_own_cap;
static PwEdge *pw_edges;
static size_t pw_nedges, pw_edges_cap;
static PwFork *pw_forks;
static size_t pw_nforks, pw_forks_cap;
// `fill(&a)`, `xs.(push: v)`: a reference to an immutable local given to a function (the owner,
// after R51: what is declared immutable is never written, a reference included).
typedef struct
{
    Unit *u;
    Token name; // a copy: the body's tokens are gone by the end
    SymId callee;
    uint32_t param;
    uint8_t how;   // immutable_root's
    uint8_t stage; // the `&` is the stage's
    uint8_t asks;  // the parameter is `*T p`: it asks for a reference that writes
    Token pname, fname; // the parameter's and the callee's (a literal's are gone by the end)
} PwImm;
// `bump(pick(0, &w))`: a reference to an immutable given to a function whose result may be that very
// reference (R74). Where the result goes: to a parameter of `outer` (`outer` writes through it: an
// error) or to a place that keeps it or writes through it (outer 0: an error).
typedef struct
{
    Unit *u;
    Token name;
    SymId outer;
    uint32_t outerp;
    uint8_t how, ncond;
    uint8_t asks;  // outer's parameter asks for a reference that writes (PwImm)
    uint8_t field; // what is written is a field declared mutable
    struct
    {
        SymId fn;
        uint32_t param;
    } cond[6]; // the calls the reference goes through: each gives back what it is given (a chain longer is cut)
} PwRelay;
typedef struct
{
    SymId fn;
    uint32_t param;
} PwRelayCond;
static PwRelay *pw_relays;
static size_t pw_nrelays, pw_relays_cap;
static void relay_note(Check *c, NodeId expr, SymId outer, uint32_t outerp);
static void relay_walk(Check *c, NodeId expr, SymId outer, uint32_t outerp, const PwRelayCond *conds, int nconds);
static void pw_imms_finish_relays(void);
static uint32_t *vw_mask;
static SymId vw_fn;       // the function, or literal, whose body is being checked
static uint32_t *vw_own; // and those whose address itself it may give back (VwTerm.own)
static size_t vw_own_cap;
static size_t vw_mask_cap;
static PwImm *pw_imms;
static size_t pw_nimms, pw_imms_cap;
static int immutable_root(Check *c, NodeId id, NodeId *ident);
static void no_kept_write_ref(Check *c, NodeId value);

static int pw_carries(TypeId t);
// The same, at once for the numbers, bools and []u8 (most values): those cannot.
static inline int pw_may_carry(TypeId t)
{
    return (t >= T__PRIM_COUNT || t == T_NONE || t == T_EXTERN || t == T_MODULE) && pw_carries(t);
}

static uint32_t pw_key(uint32_t roots)
{
    if (!pw_depth)
    {
        return 0;
    }
    pw_roots = (uint32_t *)grow(pw_roots, &pw_roots_cap, pw_nkeys + 1, sizeof(uint32_t));
    pw_roots[pw_nkeys] = roots;
    return (uint32_t)pw_nkeys++;
}

static void pw_add_alias(uint32_t dst, uint32_t src)
{
    if (dst && src && dst != src)
    {
        pw_alias = (PwAlias *)grow(pw_alias, &pw_alias_cap, pw_nalias + 1, sizeof(PwAlias));
        pw_alias[pw_nalias++] = (PwAlias){dst, src};
    }
}

typedef struct
{
    uint32_t mark[4]; // where its facts start
    uint32_t self, global, any, all;
    int fork;
} PwBody;

// A function's body starts. Its keys of self, of the module's variables and of a place reached
// some other way are made when first needed (most bodies need none); a local bound some other way
// reaches every parameter (~0: the bits of parameters it does not have are never asked about).
static void pw_body_begin(Check *c, PwBody *b)
{
    *b = (PwBody){{(uint32_t)pw_nkeys, (uint32_t)pw_nalias, (uint32_t)pw_npass, (uint32_t)pw_nwrite},
                  c->pw_self, c->pw_global, c->pw_any, c->pw_all, c->pw_fork};
    pw_depth++;
    c->pw_all = ~0u;
    c->pw_self = c->pw_global = c->pw_any = 0;
    c->pw_fork = 0;
}

static uint32_t pw_self_key(Check *c)
{
    return c->pw_self ? c->pw_self : (c->pw_self = pw_key(PW_SELF));
}
static uint32_t pw_global_key(Check *c)
{
    return c->pw_global ? c->pw_global : (c->pw_global = pw_key(PW_GLOBAL));
}
static uint32_t pw_any_key(Check *c)
{
    return c->pw_any ? c->pw_any : (c->pw_any = pw_key(~0u));
}

// The writes and the calls noted since b started are fn's, as the parameters roots says they reach.
static void pw_body_facts(const PwBody *b, SymId fn, const uint32_t *roots)
{
    uint32_t own[PW_KINDS] = {0};
    for (size_t k = b->mark[3]; fn && k < pw_nwrite; k++)
    {
        uint8_t kind = pw_write[k].kind;
        uint32_t r = roots[pw_write[k].key] & ~own[kind];
        if (r)
        {
            pw_own = (PwOwn *)grow(pw_own, &pw_own_cap, pw_nown + 1, sizeof(PwOwn));
            pw_own[pw_nown++] = (PwOwn){fn, r, pw_write[k].unit, pw_write[k].at, kind};
            own[kind] |= r;
        }
    }
    for (size_t k = b->mark[2]; fn && k < pw_npass; k++)
    {
        const PwPass *pp = &pw_pass[k];
        uint32_t r = roots[pp->key];
        int seen = 0; // the same parameters given to the same callee's same parameter: once (as
                      // the last few edges show it)
        for (size_t e = pw_nedges; e-- > 0 && e + 32 > pw_nedges && pw_edges[e].from == fn && !seen;)
        {
            seen = pw_edges[e].to == pp->callee && pw_edges[e].param == pp->param && pw_edges[e].bits == r &&
                   pw_edges[e].field == pp->field;
        }
        if (r && !seen)
        {
            pw_edges = (PwEdge *)grow(pw_edges, &pw_edges_cap, pw_nedges + 1, sizeof(PwEdge));
            pw_edges[pw_nedges++] = (PwEdge){fn, pp->callee, r, pp->param, pp->unit, pp->at, pp->field};
        }
    }
}

// A literal inside a body ends. Its facts are the body's (it may run where that one is called), and
// what it does with its own parameters is also its own: a call gives it a reference as any function.
// params: its parameters' keys, n of them.
static void pw_literal_end(Check *c, const PwBody *b, SymId lit, const uint32_t *params, int n)
{
    uint32_t *roots = (uint32_t *)calloc(pw_nkeys + 1, sizeof(uint32_t));
    if (!roots)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t k = b->mark[0]; k < pw_nkeys; k++)
    {
        roots[k] = pw_roots[k] == ~0u ? ~0u : 0; // bound some other way: any of them
    }
    roots[c->pw_any] = c->pw_any ? ~0u : 0;
    for (int i = 0; i < n; i++)
    {
        roots[params[i]] = params[i] ? pw_bit(i) : 0;
    }
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (size_t k = b->mark[1]; k < pw_nalias; k++)
        {
            uint32_t r = roots[pw_alias[k].dst] | roots[pw_alias[k].src];
            if (r != roots[pw_alias[k].dst])
            {
                roots[pw_alias[k].dst] = r;
                changed = 1;
            }
        }
    }
    pw_body_facts(b, lit, roots);
    free(roots);
}

// It ends: its keys are closed, and its facts are fn's.
static void pw_body_end(Check *c, const PwBody *b, SymId fn)
{
    // Keys are made in the order of the text, and a value mostly names what was bound before
    // it: one pass in order closes them, and a second finds nothing new (an assignment to a
    // local declared earlier can take one more).
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (size_t k = b->mark[1]; k < pw_nalias; k++)
        {
            uint32_t r = pw_roots[pw_alias[k].dst] | pw_roots[pw_alias[k].src];
            if (r != pw_roots[pw_alias[k].dst])
            {
                pw_roots[pw_alias[k].dst] = r;
                changed = 1;
            }
        }
    }
    pw_body_facts(b, fn, pw_roots);
    pw_nkeys = b->mark[0];
    pw_nalias = b->mark[1];
    pw_npass = b->mark[2];
    pw_nwrite = b->mark[3];
    pw_depth--;
    c->pw_self = b->self;
    c->pw_global = b->global;
    c->pw_any = b->any;
    c->pw_all = b->all;
    c->pw_fork = b->fork;
}

static void pw_call(Check *c, NodeId call, SymId fn);
static void vw_stores(Check *c, NodeId call, SymId fn);
static void vw_store(Check *c, NodeId target, NodeId value, TypeId want);
static void pw_pass_expr(Check *c, NodeId expr, SymId fn, uint32_t param, NodeId call);

static uint32_t *cl_comp; // after close_over: the component each function with calls is in

// Closes val over the calls whose flags meet mask: each function gets the OR of its own value and
// of the values of every function it reaches through them. The functions of one strongly
// connected component (a recursion) reach each other, so they share one value; components are
// done callees first (iterative Tarjan), and each call is looked at once.
static void close_over(uint8_t mask, uint8_t *val, size_t n)
{
    static uint32_t *idx, *low, *stack, *frame_v, *frame_e;
    static uint8_t *on;
    static size_t cap;
    if (n > cap)
    {
        size_t c1 = cap, c2 = cap, c3 = cap, c4 = cap, c5 = cap, c6 = cap;
        idx = (uint32_t *)grow(idx, &c1, n, sizeof(uint32_t));
        low = (uint32_t *)grow(low, &c2, n, sizeof(uint32_t));
        stack = (uint32_t *)grow(stack, &c3, n, sizeof(uint32_t));
        frame_v = (uint32_t *)grow(frame_v, &c4, n, sizeof(uint32_t));
        frame_e = (uint32_t *)grow(frame_e, &c5, n, sizeof(uint32_t));
        on = (uint8_t *)grow(on, &c6, n, 1);
        cap = c1;
    }
    cl_comp = low; // (a function's `low` is not read once its component is done)
    memset(idx, 0, n * sizeof(uint32_t));
    memset(on, 0, n);
    uint32_t counter = 0, nstack = 0, nframes = 0;
    for (size_t r = 1; r < n; r++)
    {
        if (idx[r] || cl_adj[r] == cl_adj[r + 1])
        {
            continue; // done, or it calls nothing: its own value is its closure
        }
        idx[r] = low[r] = ++counter;
        stack[nstack++] = (uint32_t)r;
        on[r] = 1;
        frame_v[nframes] = (uint32_t)r;
        frame_e[nframes++] = cl_adj[r];
        while (nframes)
        {
            uint32_t v = frame_v[nframes - 1];
            uint32_t e = frame_e[nframes - 1];
            if (e < cl_adj[v + 1])
            {
                frame_e[nframes - 1]++;
                SymId w = cl_to[e];
                if (!(cl_fl[e] & mask) || w >= n)
                {
                    continue;
                }
                if (!idx[w])
                {
                    idx[w] = low[w] = ++counter;
                    stack[nstack++] = w;
                    on[w] = 1;
                    frame_v[nframes] = w;
                    frame_e[nframes++] = cl_adj[w];
                }
                else if (on[w])
                {
                    low[v] = idx[w] < low[v] ? idx[w] : low[v];
                }
                else
                {
                    val[v] |= val[w]; // a component already done
                }
                continue;
            }
            nframes--;
            if (low[v] == idx[v]) // v roots a component: its members share one value
            {
                uint8_t all = 0;
                for (uint32_t k = nstack; k-- > 0;)
                {
                    all |= val[stack[k]];
                    if (stack[k] == v)
                    {
                        break;
                    }
                }
                uint32_t m;
                do
                {
                    m = stack[--nstack];
                    val[m] = all;
                    low[m] = v;
                    on[m] = 0;
                } while (m != v);
            }
            if (nframes)
            {
                uint32_t p = frame_v[nframes - 1];
                if (on[v])
                {
                    low[p] = low[v] < low[p] ? low[v] : low[p]; // the same component as p
                }
                else
                {
                    val[p] |= val[v];
                }
            }
        }
    }
}

// The calls as lists by caller (a counting sort), each function's own errors likewise, and the
// closure of every fact over them: what each function does, the panics and unknown errors that
// come up to it, and whether every function it reaches was checked. Linear in functions and
// calls; done again only when facts were noted since.
static void effects_close(void)
{
    if (cl_changes == ef_changes)
    {
        return; // nothing new since
    }
    ef_fit((SymId)(cx.syms.size ? cx.syms.size - 1 : 0));
    size_t n = ef_cap;
    static size_t cl_cap, adj_cap, to_cap, fl_cap, ids_cap;
    size_t c1 = cl_cap, c2 = cl_cap, c3 = cl_cap;
    cl_panics = (uint8_t *)grow(cl_panics, &c1, n, 1);
    cl_flags = (uint8_t *)grow(cl_flags, &c2, n, 1);
    cl_fx = (uint8_t *)grow(cl_fx, &c3, n, 1);
    cl_cap = c1;
    size_t i1 = ids_cap;
    cl_adj = (uint32_t *)grow(cl_adj, &adj_cap, n + 1, sizeof(uint32_t));
    cl_ids = (uint32_t *)grow(cl_ids, &i1, n + 1, sizeof(uint32_t));
    ids_cap = i1;
    cl_to = (SymId *)grow(cl_to, &to_cap, ef_nedges + 1, sizeof(SymId));
    cl_fl = (uint8_t *)grow(cl_fl, &fl_cap, ef_nedges + 1, 1);
    memset(cl_adj, 0, (n + 1) * sizeof(uint32_t));
    memset(cl_ids, 0, (n + 1) * sizeof(uint32_t));
    for (size_t e = 0; e < ef_nedges; e++)
    {
        cl_adj[ef_edges[e].from + 1]++;
    }
    for (size_t k = 0; k < ef_nids; k++)
    {
        cl_ids[ef_ids[k].fn + 1]++;
    }
    for (size_t f = 0; f < n; f++) // each list's start
    {
        cl_adj[f + 1] += cl_adj[f];
        cl_ids[f + 1] += cl_ids[f];
    }
    for (size_t e = 0; e < ef_nedges; e++) // in order: each list keeps the order of its calls
    {
        uint32_t at = cl_adj[ef_edges[e].from]++;
        cl_to[at] = ef_edges[e].to;
        cl_fl[at] = ef_edges[e].flags;
    }
    if (ef_nids)
    {
        static ErrId *sorted; // the ids, stably, in the order of their functions
        static size_t sorted_cap;
        sorted = (ErrId *)grow(sorted, &sorted_cap, ef_nids + 1, sizeof(ErrId));
        for (size_t k = 0; k < ef_nids; k++)
        {
            sorted[cl_ids[ef_ids[k].fn]++] = ef_ids[k];
        }
        memcpy(ef_ids, sorted, ef_nids * sizeof(ErrId));
    }
    for (size_t f = n; f > 0; f--) // each start moved on to its end: back by one
    {
        cl_adj[f] = cl_adj[f - 1];
        cl_ids[f] = cl_ids[f - 1];
    }
    cl_adj[0] = cl_ids[0] = 0;
    cl_n = n;
    for (size_t f = 0; f < n; f++)
    {
        cl_panics[f] = ef_panics[f];
        cl_fx[f] = (uint8_t)(ef_fx[f] | (ef_flags[f] & EF_SEEN ? 0 : 0x80)); // 0x80: not whole
        cl_flags[f] = (uint8_t)(ef_flags[f] & EF_ANY);
    }
    close_over(EE_CALLS | EE_ERRORS | EE_PANICS, cl_fx, n);
    for (size_t f = 1; f < n; f++) // a recursion with a call that stays a call can fill the stack
    {
        for (uint32_t e = cl_adj[f]; e < cl_adj[f + 1]; e++)
        {
            if (((cl_fl[e] & EE_GROWS) || (ef_flags[f] & EF_FRAME)) && cl_to[e] < n && cl_adj[cl_to[e]] != cl_adj[cl_to[e] + 1] &&
                cl_comp[f] == cl_comp[cl_to[e]])
            {
                cl_panics[f] |= (uint8_t)(1u << (PANIC_STACK - 1));
            }
        }
    }
    close_over(EE_PANICS, cl_panics, n);
    close_over(EE_ERRORS, cl_flags, n);
    for (size_t f = 0; f < n; f++)
    {
        cl_flags[f] |= (uint8_t)((cl_fx[f] & 0x80 ? 0 : 4) | (cl_fx[f] & FX_MUTABLE ? EF_GLOBALS : 0));
        cl_fx[f] &= 0x7f;
    }
    cl_changes = ef_changes;
}

// The errors fn returns, its own and those its error edges bring up (a walk over them: they are
// few). At most cap are written; returns how many.
static uint32_t error_ids_of(SymId fn, uint64_t *out, uint32_t cap)
{
    SymId stack[256], seen[256];
    uint32_t ns = 0, nseen = 0, n = 0;
    stack[ns++] = fn;
    seen[nseen++] = fn;
    while (ns)
    {
        SymId f = stack[--ns];
        if (f >= cl_n)
        {
            continue;
        }
        for (uint32_t i = cl_ids[f]; i < cl_ids[f + 1]; i++)
        {
            int have = 0;
            for (uint32_t k = 0; k < n && !have; k++)
            {
                have = out[k] == ef_ids[i].id;
            }
            if (!have && n < cap)
            {
                out[n++] = ef_ids[i].id;
            }
        }
        for (uint32_t e = cl_adj[f]; e < cl_adj[f + 1]; e++)
        {
            if (!(cl_fl[e] & EE_ERRORS))
            {
                continue;
            }
            int was = 0;
            for (uint32_t k = 0; k < nseen && !was; k++)
            {
                was = seen[k] == cl_to[e];
            }
            if (!was && nseen < 256 && ns < 256)
            {
                seen[nseen++] = cl_to[e];
                stack[ns++] = cl_to[e];
            }
        }
    }
    return n;
}

// Does fn, or a function it calls, use a mutable module variable? (1 also when not known.)
static int uses_globals(SymId fn)
{
    effects_close();
    return !fn || fn >= ef_cap || !(cl_flags[fn] & 4) || (cl_flags[fn] & EF_GLOBALS);
}

static int error_set_of(SymId fn, uint8_t *panics, const uint64_t **ids, uint32_t *n, int *any);

// The errors fn returns, as one hash (a product logs it, F2: their numbers are their symbols').
uint64_t sema_error_set_hash(SymId fn)
{
    uint8_t panics;
    const uint64_t *ids;
    uint32_t n;
    int any;
    int complete = error_set_of(fn, &panics, &ids, &n, &any);
    uint64_t w[3] = {(uint64_t)complete, panics, (uint64_t)any};
    return hash_bytes(ids, n * sizeof(uint64_t), hash_bytes(w, sizeof(w), n + 1));
}

int sema_error_set(SymId fn, uint8_t *panics, const uint64_t **ids, uint32_t *n, int *any)
{
    if (product_recording())
    {
        product_log(PL_ERRSET, fn, sema_error_set_hash(fn), 0);
    }
    return error_set_of(fn, panics, ids, n, any);
}

// A call whose function, and every one it reaches, was checked, and which can neither fail nor
// panic: `n, e := f()` on it needs no boundary (e is nil).
int sema_raises_nothing(SymId fn)
{
    uint8_t panics;
    const uint64_t *ids;
    uint32_t n;
    int any;
    return fn && !sema_fn_fails(fn) && sema_error_set(fn, &panics, &ids, &n, &any) == 1 && !panics && !n && !any;
}

static int error_set_of(SymId fn, uint8_t *panics, const uint64_t **ids, uint32_t *n, int *any)
{
    static uint64_t buf[128];
    *panics = 0;
    *ids = buf;
    *n = 0;
    *any = 0;
    effects_close();
    if (!fn || fn >= ef_cap || !(ef_flags[fn] & EF_SEEN))
    {
        return 0;
    }
    *panics = cl_panics[fn];
    *n = error_ids_of(fn, buf, 128);
    *ids = buf;
    *any = (cl_flags[fn] & EF_ANY) != 0;
    return (cl_flags[fn] & 4) != 0;
}

// Every error a program can name: std's panics and the program's own (`bad_input: error`), for
// print(e). The symbols that can be one are gathered once each (a walk of every symbol per
// print was O(prints x symbols)); their values are read at each call, as they may be computed
// later. No cap: a 513th error printed as `error N` when the list held 512.
static SymId *error_syms;
static uint32_t nerror_syms, cerror_syms;
static SymId error_syms_upto = 1;
static uint64_t *error_ids;
static uint32_t cerror_ids;
static uint32_t error_syms_known; // error_syms[0 .. this) had a value: their ids are error_ids[.. stable)
static uint32_t error_ids_stable;

static const uint64_t *errors_all(uint32_t *count);

uint64_t sema_errors_hash(void)
{
    uint32_t n;
    const uint64_t *ids = errors_all(&n);
    return hash_bytes(ids, n * sizeof(uint64_t), n + 7);
}

const uint64_t *sema_errors(uint32_t *count)
{
    if (product_recording())
    {
        product_log(PL_ERRORS, 0, sema_errors_hash(), 0);
    }
    return errors_all(count);
}

static const uint64_t *errors_all(uint32_t *count)
{
    for (; error_syms_upto < cx.syms.size; error_syms_upto++)
    {
        SymId s = error_syms_upto;
        if (SYM(s)->kind == SYM_CONST && !SYM(s)->owner && SYM(s)->decl &&
            NODE(&cx.units[SYM(s)->unit], SYM(s)->decl)->kind == AST_FIELD_DECL &&
            sema_value_type(&cx.units[SYM(s)->unit], s) == T_ERROR)
        {
            if (nerror_syms == cerror_syms)
            {
                cerror_syms = cerror_syms ? cerror_syms * 2 : 64;
                error_syms = (SymId *)realloc(error_syms, cerror_syms * sizeof(SymId));
            }
            error_syms[nerror_syms++] = s;
        }
    }
    uint32_t need = (uint32_t)(PANIC_STACK - PANIC_DIVISION + 1) + nerror_syms;
    if (need > cerror_ids)
    {
        cerror_ids = need * 2;
        error_ids = (uint64_t *)realloc(error_ids, cerror_ids * sizeof(uint64_t));
    }
    if (!error_ids_stable)
    {
        for (uint64_t k = PANIC_DIVISION; k <= PANIC_STACK; k++)
        {
            error_ids[error_ids_stable++] = k;
        }
    }
    // The symbols before error_syms_known all had a value when last read: their ids stay, and
    // only the rest are read again (print(e) asks at every print: reading all was n²).
    uint32_t n = error_ids_stable;
    int prefix = 1;
    for (uint32_t i = error_syms_known; i < nerror_syms; i++)
    {
        uint64_t v;
        int known = sema_comptime_value(error_syms[i], &v);
        if (known && v >= ERROR_FIRST)
        {
            error_ids[n++] = v;
        }
        if (prefix && known)
        {
            error_syms_known = i + 1;
            error_ids_stable = n;
        }
        prefix = prefix && known;
    }
    *count = n;
    return error_ids;
}

// An error's name, for a message or --sig: `bad_input`, or `panic.division`.
int sema_error_name(uint64_t id, char *buf, size_t cap)
{
    static const char *const panics[] = {"division", "index", "assert", "anytype", "unhandled", "raised", "stack"};
    if (id >= PANIC_DIVISION && id <= PANIC_STACK)
    {
        return snprintf(buf, cap, "panic.%s", panics[id - PANIC_DIVISION]);
    }
    if (id >= ERROR_FIRST && id - ERROR_FIRST < cx.syms.size)
    {
        int len;
        const char *name = symbol_name((SymId)(id - ERROR_FIRST), &len);
        return snprintf(buf, cap, "%.*s", len, name);
    }
    return snprintf(buf, cap, "error %llu", (unsigned long long)id);
}

// `if e { ... }` on the error of a call, `n, e := f()`: its arms are checked against f's set
// once every body is checked (sema_errors_finish).
typedef struct
{
    Unit *u;
    Token at; // a copy: the body's tokens and nodes are gone by the end
    SymId callee;
    int value;
    uint32_t ntaken;
    uint64_t taken[32]; // the errors its arms take (nil is 0)
} ErrMatch;
static ErrMatch *err_matches;
static uint32_t nerr_matches, err_matches_cap;

static uint8_t *pw_check_reached(size_t *nunknown);
void sema_errors_finish(void)
{
    if (nerr_matches && opt.cache)
    {
        size_t nunknown;
        free(pw_check_reached(&nunknown)); // (what they call in a file skipped without cards)
    }
    effects_close();
    for (uint32_t m = 0; m < nerr_matches; m++)
    {
        ErrMatch *em = &err_matches[m];
        Unit *u = em->u;
        uint8_t panics;
        const uint64_t *ids;
        uint32_t n;
        int any;
        int complete = sema_error_set(em->callee, &panics, &ids, &n, &any);
        // what e can hold: nil, the errors, the panics
        uint64_t need[96];
        uint32_t nn = 0;
        need[nn++] = 0;
        for (uint32_t i = 0; i < n && nn < 96; i++)
        {
            need[nn++] = ids[i];
        }
        for (int k = 0; k < 7; k++)
        {
            if ((panics & (1u << k)) && nn < 96)
            {
                need[nn++] = (uint64_t)(PANIC_DIVISION + k);
            }
        }
        char missing[400] = "";
        size_t ml = 0;
        for (uint32_t i = 0; i < nn; i++)
        {
            int taken = 0;
            for (uint32_t t = 0; t < em->ntaken && !taken; t++)
            {
                taken = em->taken[t] == need[i];
            }
            if (!taken && ml + 40 < sizeof(missing))
            {
                char name[64];
                if (need[i])
                {
                    sema_error_name(need[i], name, sizeof(name));
                }
                else
                {
                    snprintf(name, sizeof(name), "nil");
                }
                ml += (size_t)snprintf(missing + ml, sizeof(missing) - ml, "%s%s", ml ? ", " : "", name);
            }
        }
        int len;
        const char *fname = symbol_name(em->callee, &len);
        const char *level = em->value ? "error" : "warning";
        if (!complete || any)
        {
            diag_tok(u, &em->at, level,
                    "not every error of '%.*s' is known here (%s): end with `_: ...`", len, fname,
                    any ? "it returns an error it holds" : "it calls a function not checked yet");
        }
        else if (missing[0])
        {
            diag_tok(u, &em->at, level,
                    "'%.*s' can also give %s: add arms for them, or end with `_: ...`", len, fname, missing);
        }
    }
    nerr_matches = 0;
}


// ---- function kinds (docs/comptime.md §2, step 0) --------------------------------------------
//
// A function's kind is decided over the call graph (sema_fn_kind): "compile time" when it is
// declared in mod.modal, "run time" when it or a function it calls prints, touches a device
// register or reads or writes a mutable module variable, "both" otherwise.
static int capture_mir; // check_callable hands the function to comptime_capture, not the backend

// What the bodies checked so far asked for, in order, while code is generated with the cache: the
// specializations, and the fields `==` reads (cards, below).
typedef struct
{
    SymId st;
    NodeId member;
} CardCompared;
static SymId *card_asks;
static size_t card_nasks, card_asks_cap;
static CardCompared *card_compared;
static size_t card_ncompared, card_compared_cap;

static void check_tables_reset(void);
static uint8_t *walked; // per struct: check_holds
static size_t walked_cap;

// A new compilation (modules_link): every table of the checker is emptied. Those in the arena go
// with it; those in malloc keep their storage. (--repeat compiled the same program again with the
// tables of the run before: its specializations were found already, and less was done.)
void sema_kinds_reset(void)
{
    check_tables_reset();
}

static void note_effect(Check *c, int fx, uint32_t tok)
{
    if (!c->fn)
    {
        return;
    }
    ef_fit(c->fn);
    if (!(ef_fx[c->fn] & fx))
    {
        fx_where = (FxWhere *)grow(fx_where, &fx_where_cap, fx_nwhere + 1, sizeof(FxWhere));
        fx_where[fx_nwhere++] = (FxWhere){c->fn, c->u->id, (uint32_t)(TSTART(TOK(c->u, tok)) - c->u->src),
                                          (uint8_t)fx};
        ef_fx[c->fn] |= (uint8_t)fx;
        ef_changes++;
    }
}

static NodeId *tails; // one stack for the bodies being checked (a body can start another's check)
static size_t ntails, tails_cap, tails_at;

// The calls in `id` that are the function's last act when its value is returned (or when it is a
// void function's last statement): nothing of the caller is left to do, so a recursion through
// them is a loop. Kept in tails while they are checked.
static void tail_mark(Check *c, NodeId id)
{
    const Unit *u = c->u;
    while (id && NODE(u, id)->kind == AST_PAREN_GROUP)
    {
        id = NODE(u, id)->a;
    }
    if (!id)
    {
        return;
    }
    const AstNode *n = NODE(u, id);
    if (n->kind == AST_MATCH)
    {
        for (NodeId a = n->b; a; a = NEXT(u, a))
        {
            tail_mark(c, NODE(u, a)->b);
        }
    }
    else if (n->kind == AST_IF)
    {
        tail_mark(c, NODE(u, n->b)->a);
        tail_mark(c, NODE(u, n->b)->b);
    }
    else if (n->kind == AST_BLOCK)
    {
        NodeId last = n->a;
        while (last && NEXT(u, last))
        {
            last = NEXT(u, last);
        }
        tail_mark(c, last);
    }
    else // (a call, or what the checker makes one: a stage, `x.(f)`)
    {
        tails = (NodeId *)grow(tails, &tails_cap, ntails + 1, sizeof(NodeId));
        tails[ntails++] = id;
    }
}

static int is_tail(const Check *c, NodeId id)
{
    size_t at = tails_at >= c->tail_base && tails_at < ntails ? tails_at : c->tail_base;
    for (size_t k = c->tail_base; k < ntails; k++) // from the last one found: arms come in order
    {
        if (tails[at] == id)
        {
            tails_at = at;
            return 1;
        }
        at = at + 1 < ntails ? at + 1 : c->tail_base;
    }
    return 0;
}

static int passed_in_word(TypeId t)
{
    return t == T_VOID || t == T_BOOL || (type_is_int(t) && t != T_INT_LIT);
}

// Is fn given what a literal captures, its own or that of a function it is specialized for?
static int takes_captures(SymId fn)
{
    const SymId *given;
    uint32_t n = sema_spec_functions(fn, &given), found = sema_captures(fn, NULL, 0);
    for (uint32_t k = 0; k < n && !found; k++)
    {
        found = sema_captures(given[k], NULL, 0);
    }
    return found != 0;
}

// Is the call `id` of fn, the last act of c->fn, a jump in every backend? Then a recursion through
// it is a loop. C asks the most (musttail: the same prototype, and nothing that points into the
// frame given up): what is not sure is said to grow the stack, so a card never promises less than
// what can happen. The frame itself is looked at when the body is whole (EF_FRAME).
static int tail_jumps(Check *c, NodeId id, SymId fn)
{
    Unit *u = c->u;
    if (!fn || !c->fn || !is_tail(c, id) || NODE(u, id)->kind != AST_CALL ||
        NODE(u, NODE(u, id)->a)->kind != AST_IDENT || SYM(fn)->owner || SYM(c->fn)->owner ||
        sema_fn_two(fn) || sema_fn_two(c->fn) || (SYM(c->fn)->flags & SYM_F_LOCAL_HEAP) ||
        takes_captures(fn) || takes_captures(c->fn))
    {
        return 0;
    }
    Unit *home = &cx.units[SYM(fn)->unit], *mine = &cx.units[SYM(c->fn)->unit];
    TypeId ret = sema_fn_ret(home, fn);
    if (ret != sema_fn_ret(mine, c->fn) || !passed_in_word(ret))
    {
        return 0;
    }
    NodeId p = sema_fn_params(home, fn), q = sema_fn_params(mine, c->fn), arg = NODE(u, id)->b;
    for (; p && q; p = NEXT(home, p), q = NEXT(mine, q), arg = arg ? NEXT(u, arg) : 0)
    {
        TypeId t = sema_param_type(home, fn, p);
        int own = arg && NODE(u, arg)->kind == AST_IDENT && !u->refs[arg] &&
                  (NODE(u, arg)->aux & IDENT_PARAM); // what the caller was given, unchanged
        if (t != sema_param_type(mine, c->fn, q) ||
            !(passed_in_word(t) || type_kind(t) == T_FUNC ||
              (own && (type_kind(t) == T_ARRAY || type_kind(t) == T_PTR) &&
               !(NODE(home, p)->flags & AST_F_MUT))))
        {
            return 0;
        }
    }
    return !p && !q;
}

// A call whose errors are not the caller's (a function named in an arm, a bound call): what the
// callee does and its panics are.
static void note_call(Check *c, SymId callee)
{
    note_edge(c, callee, EE_CALLS | EE_PANICS);
}

// A name that is a module-level field: a device, or a mutable variable, is an effect.
static void note_global(Check *c, SymId sym, uint32_t tok)
{
    const Symbol *s = SYM(sym);
    if ((s->kind != SYM_FIELD && s->kind != SYM_CONST) || s->owner)
    {
        return;
    }
    const Unit *home = &cx.units[s->unit];
    if (NODE(home, s->decl)->flags & AST_F_PLACED)
    {
        note_effect(c, FX_DEVICE, tok);
    }
    else if (s->flags & SYM_F_MUT)
    {
        note_effect(c, FX_MUTABLE, tok);
        if (c->fn)
        {
            ef_fit(c->fn);
            ef_flags[c->fn] |= EF_GLOBALS;
            ef_changes++;
        }
    }
}

// A field of a struct: a register (placed with `@`) is an effect.
static void note_field(Check *c, SymId field, uint32_t tok)
{
    const Symbol *s = SYM(field);
    if (s->kind == SYM_FIELD && s->owner && (NODE(&cx.units[s->unit], s->decl)->flags & AST_F_PLACED))
    {
        note_effect(c, FX_DEVICE, tok);
    }
}

typedef enum
{
    NAME_MISSING,
    NAME_LOCAL,
    NAME_SELF,
    NAME_BUILTIN,
    NAME_SYMBOL, // module-level declaration or import binding
    NAME_MEMBER, // member of the owning struct, through implicit self
    NAME_WILDCARD,
} NameKind;

static TypeId check_expr(Check *c, NodeId id);
static TypeId check_type_name(Check *c, NodeId id);
static SymId struct_of(TypeId t);
static SymId field_named(SymId s, const Token *name);
static void note_use(const Check *c, SymId member);
static int known_value(const Unit *u, NodeId e, uint64_t *v);

// ---- small helpers ---------------------------------------------------------------------------

static int text_is(const Token *t, const char *s)
{
    size_t n = strlen(s);
    return t->len == n && memcmp(TSTART(t), s, n) == 0;
}

static int is_self_node(const Unit *u, NodeId id)
{
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    return n->kind == AST_IDENT && is_self_token(TSTART(t), (int)t->len);
}

static int count_list(const Unit *u, NodeId id)
{
    int n = 0;
    for (; id; id = NEXT(u, id))
    {
        n++;
    }
    return n;
}

static Scope *struct_scope(SymId s)
{
    return scope_at(SYM(s)->scope_ref);
}

static TypeId set_type(Check *c, NodeId id, TypeId t)
{
    c->u->types[id] = t;
    return t;
}

// Can a value of type `from` be used where `to` is expected?
int sema_is_any(SymId st)
{
    if (!st || SYM(st)->kind != SYM_STRUCT || !opt.std_dir)
    {
        return 0;
    }
    int len;
    const char *name = symbol_name(st, &len);
    return len == 3 && memcmp(name, "any", 3) == 0 && strcmp(cx.domains[cx.units[SYM(st)->unit].domain], opt.std_dir) == 0;
}

static TypeId prim_type(const Token *t);

static TypeId resolve_type(Unit *u, NodeId tn, SymId owner, int loud);

// The type that s, or what it imports, is a name for (`text: []u8` at module level); T_NONE: it is
// no such name.
static TypeId alias_type(SymId s)
{
    static int depth;
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_target(s);
    }
    if (!s || SYM(s)->kind != SYM_CONST || SYM(s)->owner || !SYM(s)->decl)
    {
        return T_NONE;
    }
    Unit *home = &cx.units[SYM(s)->unit];
    const AstNode *d = NODE(home, SYM(s)->decl);
    if (d->kind != AST_TYPE_ALIAS || depth == 32) // (a name for itself: reported where it is declared)
    {
        return T_NONE;
    }
    depth++;
    TypeId t = resolve_type(home, d->a, 0, 0);
    depth--;
    return t;
}

static int is_alias(SymId s)
{
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_target(s);
    }
    return s && SYM(s)->kind == SYM_CONST && !SYM(s)->owner && SYM(s)->decl &&
           NODE(&cx.units[SYM(s)->unit], SYM(s)->decl)->kind == AST_TYPE_ALIAS;
}

// A symbol that is a type: a name for one (`text: []u8`), or a struct.
static int names_type(SymId s)
{
    return s && (is_alias(s) || SYM(s)->kind == SYM_STRUCT);
}

TypeId sema_named_type(const Unit *u, NodeId id)
{
    const AstNode *n = NODE(u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(u, id);
    }
    if (n->kind == AST_CALL && u->refs && u->refs[id] && SYM(u->refs[id])->kind == SYM_STRUCT)
    {
        return type_make(T_STRUCT, u->refs[id]); // `pair(u8)`: the struct a type function makes
    }
    if (n->kind != AST_IDENT)
    {
        return T_NONE;
    }
    TypeId prim = prim_type(TOK(u, n->tok));
    if (prim != T_NONE)
    {
        return prim;
    }
    for (uint32_t b = 0; binding && b < binding->n; b++)
    {
        if (!SPEC_IS_VALUE(binding, b) && binding->names[b] == token_name(TOK(u, n->tok)))
        {
            return binding->types[b]; // T in a specialization: the type it was made for
        }
    }
    SymId s = u->refs ? u->refs[id] : 0;
    if (is_alias(s))
    {
        return alias_type(s);
    }
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_target(s);
    }
    return s && SYM(s)->kind == SYM_STRUCT ? type_make(T_STRUCT, s) : T_NONE;
}

// Looked up once per set of loaded files: it can only appear when a file of std loads (emptied by
// check_tables_reset, as the symbols are made again).
static SymId std_type_found;
static uint32_t std_type_units = UINT32_MAX;
static size_t std_type_syms;

SymId sema_std_type(void)
{
    if (std_type_found && std_type_found < cx.syms.size)
    {
        return std_type_found;
    }
    if (std_type_units == cx.nunits && std_type_syms <= cx.syms.size && !std_type_found)
    {
        return 0;
    }
    std_type_units = cx.nunits;
    std_type_syms = cx.syms.size;
    std_type_found = 0;
    for (SymId s = 1; s < cx.syms.size && opt.std_dir; s++)
    {
        int len;
        const char *name = symbol_name(s, &len);
        if (SYM(s)->kind == SYM_STRUCT && !SYM(s)->owner && len == 4 && memcmp(name, "type", 4) == 0 &&
            strcmp(cx.domains[cx.units[SYM(s)->unit].domain], opt.std_dir) == 0)
        {
            std_type_found = s;
            return s;
        }
    }
    return 0;
}

void sema_type_desc(TypeId t, uint64_t d[4])
{
    product_refuse(); // its id is the interned type's number: this run's (the cache keeps no product)
    if (type_kind(t) == T_TYPE)
    {
        t = type_make(T_STRUCT, type_ref(t));
    }
    Layout l = type_layout(t);
    uint64_t n = 0;
    if (type_kind(t) == T_STRUCT)
    {
        SymId st = type_ref(t);
        const Unit *home = &cx.units[SYM(st)->unit];
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            n += NODE(home, m)->kind == AST_FIELD_DECL;
        }
    }
    d[0] = t; // the interned type: one number per type, the same in every backend
    d[1] = l.size;
    d[2] = l.align;
    d[3] = n;
}

int sema_typeof_desc(const Unit *u, NodeId call, uint64_t d[4])
{
    const AstNode *n = NODE(u, call);
    if (n->kind != AST_CALL || n->aux != PRIM_TYPEID || !n->b || !u->types)
    {
        return 0;
    }
    TypeId t = u->types[n->b];
    if (t == T_NONE || t == T_EXTERN || t == T_INT_LIT || sema_is_any_ref(t))
    {
        return 0; // an *any's is read at run time
    }
    sema_type_desc(t, d);
    return 1;
}

int sema_typeof_field(const Unit *u, NodeId sel, uint64_t *out)
{
    if (NODE(u, sel)->kind == AST_SELECTOR && text_is(TOK(u, NODE(u, sel)->tok), "len") && u->types &&
        NODE(u, sel)->a < u->side_cap)
    {
        TypeId bt = u->types[NODE(u, sel)->a]; // `xs.len` of an array: its length, a constant
        bt = type_kind(bt) == T_PTR && type_kind(type_ref(bt)) == T_ARRAY ? type_ref(bt) : bt;
        if (type_kind(bt) == T_ARRAY)
        {
            *out = type_len(bt);
            return 1;
        }
    }
    const AstNode *n = NODE(u, sel);
    if (n->kind != AST_SELECTOR || !u->refs)
    {
        return 0;
    }
    NodeId base = n->a;
    while (NODE(u, base)->kind == AST_PAREN_GROUP)
    {
        base = NODE(u, base)->a;
    }
    uint64_t d[4];
    SymId field = u->refs[sel];
    if (!field || SYM(field)->kind != SYM_FIELD || !sema_typeof_desc(u, base, d))
    {
        return 0;
    }
    static const char *const names[4] = {"id", "size", "align", "fields"};
    int len;
    const char *name = symbol_name(field, &len);
    for (int i = 0; i < 4; i++)
    {
        if ((size_t)len == strlen(names[i]) && memcmp(name, names[i], (size_t)len) == 0)
        {
            *out = d[i];
            return 1;
        }
    }
    return 0;
}

int sema_is_any_ref(TypeId t)
{
    return type_kind(t) == T_PTR && type_kind(type_ref(t)) == T_STRUCT && sema_is_any(type_ref(type_ref(t)));
}

static int fits(TypeId from, TypeId to)
{
    if (from == to || from == T_NONE || to == T_NONE || from == T_EXTERN || to == T_EXTERN)
    {
        return 1;
    }
    if ((from == T_INT_LIT && type_is_int(to)) || (to == T_INT_LIT && type_is_int(from)))
    {
        return 1;
    }
    if (from == T_NIL && (type_kind(to) == T_PTR || to == T_ERROR))
    {
        return 1; // nil: no reference, or no error (guards.md §5)
    }
    if (sema_is_any_ref(to) && type_kind(from) == T_PTR && !sema_is_any_ref(from))
    {
        return 1; // any reference is an *any: it takes the type of what it points to along
    }
    if (type_kind(to) == T_DYN) // `[..]T` takes an array of T, or a reference to one: its address and length
    {
        TypeId a = type_kind(from) == T_PTR ? type_ref(from) : from;
        return (type_kind(a) == T_ARRAY || type_kind(from) == T_DYN_MUT) && type_ref(a) == type_ref(to);
    }
    if (type_kind(to) == T_DYN_MUT) // `*[..]T`, a slice that writes: `&a`, or `&x[1..]`
    {
        return type_kind(from) == T_PTR && type_kind(type_ref(from)) == T_ARRAY &&
               type_ref(type_ref(from)) == type_ref(to);
    }
    return 0; // a value is never a reference by itself: `&x` makes one (and `*p` reads one)
}

// How a value is written, for a report: a name, a path of names (`p.x`), or a literal as it
// is in the source; 0 for anything longer (the report then says which argument it is).
static int value_text(const Unit *u, NodeId id, char *buf, size_t cap)
{
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    int k = 0;
    if (n->kind == AST_IDENT || n->kind == AST_NUMBER_LIT || n->kind == AST_STRING_LIT)
    {
        k = snprintf(buf, cap, "%.*s", (int)t->len, TSTART(t));
    }
    else if (n->kind == AST_SELECTOR)
    {
        char base[96];
        if (!value_text(u, n->a, base, sizeof(base)))
        {
            return 0;
        }
        k = snprintf(buf, cap, "%s.%.*s", base, (int)t->len, TSTART(t));
    }
    return k > 0 && (size_t)k < cap ? k : 0;
}

// What a value-for-reference mismatch adds: how to write what is meant, with the value's text.
static void reference_hint(TypeId from, TypeId to, const char *text, char *buf, size_t cap)
{
    buf[0] = 0;
    if (type_kind(to) == T_PTR && type_ref(to) == from)
    {
        snprintf(buf, cap, ": pass a reference to it, `&%s`", *text ? text : "x");
    }
    else if (type_kind(from) == T_PTR && type_ref(from) == to)
    {
        snprintf(buf, cap, ": it is a reference, and `*%s` is the value it points to", *text ? text : "x");
    }
    else if (sema_std_type() && to == type_make(T_STRUCT, sema_std_type()) && from != to)
    {
        snprintf(buf, cap, ": a value where a type is taken; its type is `typeof(%s)`", *text ? text : "x");
    }
}

// ---- constants: exact values and bounds (Go's rule) ---------------------------------------------
//
// An expression of literals is evaluated exactly (128 bits) and must fit the sized type it
// meets: `x: u8 = 300` and `f(256)` for an u8 parameter are errors, never a silent wrap.

typedef __int128 Exact;

static TypeId value_type(Unit *u, SymId s);

// An unsized module-level constant (`n := 5`, `k := n * 3`): its declaration's value node.
static int unsized_const(SymId s, const Unit **home, NodeId *init)
{
    if (!s || SYM(s)->kind != SYM_CONST || SYM(s)->owner)
    {
        return 0;
    }
    Unit *h = &cx.units[SYM(s)->unit];
    const AstNode *decl = NODE(h, SYM(s)->decl);
    if (decl->kind != AST_DEFINE || value_type(h, s) != T_INT_LIT)
    {
        return 0;
    }
    *home = h;
    *init = decl->a;
    return 1;
}

// The string literal a name of a constant is bound to (`target.arch`, `arch := "arm64"`): its
// token, in *home. NULL for anything else.
static const Token *const_text(const Unit *u, NodeId id, const Unit **home)
{
    const AstNode *n = NODE(u, id);
    if (n->kind == AST_STRING_LIT)
    {
        *home = u;
        return TOK(u, n->tok);
    }
    if ((n->kind != AST_IDENT && n->kind != AST_SELECTOR) || !u->refs)
    {
        return NULL;
    }
    SymId s = u->refs[id];
    if (!s || SYM(s)->kind != SYM_CONST || SYM(s)->owner || !SYM(s)->decl)
    {
        return NULL;
    }
    const Unit *h = &cx.units[SYM(s)->unit];
    const AstNode *decl = NODE(h, SYM(s)->decl);
    if (decl->kind != AST_DEFINE || !decl->a || NODE(h, decl->a)->kind != AST_STRING_LIT)
    {
        return NULL;
    }
    *home = h;
    return TOK(h, NODE(h, decl->a)->tok);
}

static int exact_value(const Unit *u, NodeId id, Exact *out)
{
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    switch (n->kind)
    {
    case AST_MATCH:
    {
        // `n := if target.arch { "arm64": 63, _: 7 }`: the arm a subject the compiler knows takes
        // (a number, or a string a constant is bound to), and that arm's value when it is exact
        if (!n->a || NEXT(u, n->a))
        {
            return 0;
        }
        Exact num = 0;
        int is_num = exact_value(u, n->a, &num);
        const Unit *th = NULL;
        const Token *text = is_num ? NULL : const_text(u, n->a, &th);
        if (!is_num && !text)
        {
            return 0;
        }
        for (NodeId arm = n->b; arm; arm = NEXT(u, arm))
        {
            const AstNode *a = NODE(u, arm);
            if (a->kind != AST_ARM || !a->a || NEXT(u, a->a) || NODE(u, a->a)->kind != AST_PATTERN)
            {
                return 0;
            }
            const AstNode *pn = NODE(u, a->a);
            const Token *pt = TOK(u, pn->tok);
            int hit;
            if (pn->aux & PAT_ANY)
            {
                hit = 1;
            }
            else if (pn->aux & (PAT_NAME | PAT_ENDS | PAT_COND | PAT_RANGE))
            {
                return 0;
            }
            else if (text)
            {
                hit = pt->kind == TOK_STRING && pt->len == text->len && memcmp(TSTART(pt), TSTART(text), pt->len) == 0;
            }
            else
            {
                uint64_t v;
                int overflow;
                if (pt->kind != TOK_NUMBER || !number_value(TSTART(pt), pt->len, &v, &overflow) || overflow)
                {
                    return 0;
                }
                hit = num == (Exact)v;
            }
            if (hit)
            {
                return a->b && exact_value(u, a->b, out);
            }
        }
        return 0;
    }
    case AST_IDENT:
    case AST_SELECTOR:
    {
        // a name of an unsized constant: its value, exactly (a cycle is reported elsewhere)
        static int depth;
        const Unit *home;
        NodeId init;
        uint64_t field;
        if (n->kind == AST_SELECTOR && sema_typeof_field(u, id, &field)) // `typeof(point).size`
        {
            *out = (Exact)field;
            return 1;
        }
        if ((n->kind == AST_IDENT || n->kind == AST_SELECTOR) && sema_bound_value(u, id, &field)) // `i`, made known by a call
        {
            *out = (Exact)(int64_t)field;
            return 1;
        }
        if (!u->refs || !unsized_const(u->refs[id], &home, &init) || depth > 64)
        {
            return 0;
        }
        depth++;
        int ok = exact_value(home, init, out);
        depth--;
        return ok;
    }
    case AST_NUMBER_LIT:
    {
        uint64_t v;
        int overflow;
        if (!number_value(TSTART(t), t->len, &v, &overflow))
        {
            return 0;
        }
        *out = overflow ? (Exact)UINT64_MAX + 1 : (Exact)v; // too large for any type
        return 1;
    }
    case AST_PAREN_GROUP:
        return exact_value(u, n->a, out);
    case AST_STRUCT_LIT: // `{}` given to a number: 0
        if (n->aux == 3 && u->types && (type_is_int(u->types[id]) || u->types[id] == T_BOOL))
        {
            *out = 0;
            return 1;
        }
        return 0;
    case AST_CALL:
    {
        uint64_t size;
        if (sema_sizeof(u, id, &size))
        {
            *out = (Exact)size;
            return 1;
        }
        return 0;
    }
    case AST_UNARY_OP:
        if (t->kind == TOK_MINUS && exact_value(u, n->a, out))
        {
            *out = -*out;
            return 1;
        }
        return 0;
    case AST_BIN_OP:
    {
        Exact a, b;
        if (u->types[id] != T_INT_LIT || !exact_value(u, n->a, &a) || !exact_value(u, n->b, &b))
        {
            return 0; // an operation of a sized type wraps in it: not a constant here
        }
        if (t->kind == TOK_PLUS)
        {
            return !__builtin_add_overflow(a, b, out);
        }
        if (t->kind == TOK_MINUS)
        {
            return !__builtin_sub_overflow(a, b, out);
        }
        if (t->kind == TOK_STAR)
        {
            return !__builtin_mul_overflow(a, b, out);
        }
        if (t->kind == TOK_SLASH && b != 0)
        {
            *out = a / b;
            return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Reports a constant that does not fit `type`. Returns 1 if it fits (or is no constant).
// Does argument `id`, if its value is known now, fit `type`'s range? (No report: choosing among
// overloads, where `u8 f` and `u64 f` both take an unsized literal and its value decides.)
static int in_bounds(const Unit *u, NodeId id, TypeId type)
{
    Exact v;
    int bits = type == T_U8 || type == T_I8 ? 8 : type == T_U16 || type == T_I16 ? 16
             : type == T_U32 || type == T_I32 || type == T_INT ? 32 : 64;
    int is_signed = type == T_I8 || type == T_I16 || type == T_I32 || type == T_INT || type == T_I64;
    if (!type_is_int(type) || type == T_INT_LIT || !exact_value((Unit *)u, id, &v))
    {
        return 1;
    }
    Exact lo = is_signed ? -((Exact)1 << (bits - 1)) : 0;
    Exact hi = is_signed ? ((Exact)1 << (bits - 1)) - 1 : ((Exact)1 << bits) - 1;
    return v >= lo && v <= hi;
}

static int check_bounds(Check *c, NodeId id, TypeId type)
{
    static const struct
    {
        TypeId type;
        int bits;
        int is_signed;
    } sizes[] = {
        {T_U8, 8, 0},  {T_U16, 16, 0}, {T_U32, 32, 0}, {T_U64, 64, 0}, {T_I8, 8, 1},
        {T_I16, 16, 1}, {T_I32, 32, 1}, {T_INT, 32, 1}, {T_I64, 64, 1},
    };
    Exact v;
    if (!id || !exact_value(c->u, id, &v))
    {
        return 1;
    }
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        if (sizes[i].type != type)
        {
            continue;
        }
        int bits = sizes[i].bits;
        Exact lo = sizes[i].is_signed ? -((Exact)1 << (bits - 1)) : 0;
        Exact hi = sizes[i].is_signed ? ((Exact)1 << (bits - 1)) - 1 : ((Exact)1 << bits) - 1;
        if (v >= lo && v <= hi)
        {
            return 1;
        }
        char name[16], value[48], from[48], to[48];
        int k = 47;
        Exact m = v < 0 ? -v : v;
        value[k] = '\0';
        do
        {
            value[--k] = (char)('0' + (int)(m % 10));
            m /= 10;
        } while (m);
        if (v < 0)
        {
            value[--k] = '-';
        }
        snprintf(from, sizeof(from), "%s%llu", sizes[i].is_signed ? "-" : "",
                 sizes[i].is_signed ? (unsigned long long)((uint64_t)1 << (bits - 1)) : 0ull);
        snprintf(to, sizeof(to), "%llu", (unsigned long long)(uint64_t)hi);
        diag_at(c->u, NODE(c->u, id)->tok, "error", "%s does not fit %s (%s to %s, %d bits)",
                value + k, type_str(type, name, sizeof(name)), from, to, bits);
        return 0;
    }
    return 1;
}

// ---- types of declarations -------------------------------------------------------------------

// The built-in type a name spells, or T_NONE. Decided from the length and two characters,
// since this runs for every type written in the program.
static TypeId prim_type(const Token *t)
{
    const char *s = TSTART(t);
    switch (t->len)
    {
    case 2:
        if (s[1] == '8')
        {
            return s[0] == 'u' ? T_U8 : s[0] == 'i' ? T_I8 : T_NONE;
        }
        return T_NONE;
    case 3:
        if (s[0] == 'i' && s[1] == 'n' && s[2] == 't')
        {
            return T_INT;
        }
        if (s[0] == 'n' && s[1] == 'i' && s[2] == 'l')
        {
            return T_VOID; // `nil f(...)`: no result (a type to write first, so it can be overloaded)
        }
        if (s[0] == 'u' || s[0] == 'i')
        {
            int is_unsigned = s[0] == 'u';
            if (s[1] == '1' && s[2] == '6')
            {
                return is_unsigned ? T_U16 : T_I16;
            }
            if (s[1] == '3' && s[2] == '2')
            {
                return is_unsigned ? T_U32 : T_I32;
            }
            if (s[1] == '6' && s[2] == '4')
            {
                return is_unsigned ? T_U64 : T_I64;
            }
        }
        return T_NONE;
    case 4:
        return memcmp(s, "bool", 4) == 0 ? T_BOOL : T_NONE;
    case 5:
        return memcmp(s, "error", 5) == 0 ? T_ERROR : T_NONE;
    default:
        return T_NONE;
    }
}

// Turns a type as written into a TypeId. `owner` gives `self` its meaning. With `loud` the
// errors are reported; signatures are resolved loudly once and quietly afterwards.
// An array's written length: a number, a module's immutable constant, or an expression of them,
// `[N + 1]T`, `[N * 2 - 1]T` (the owner, after R41: `[EXPR]T`). A type is resolved before any
// body is checked, so a name is looked up here, among the module's constants. 0 when it is not
// known now.
static int length_value(const Unit *u, NodeId id, Exact *out)
{
    const AstNode *n = NODE(u, id);
    if (exact_value(u, id, out))
    {
        return 1;
    }
    switch (n->kind)
    {
    case AST_PAREN_GROUP:
        return length_value(u, n->a, out);
    case AST_IDENT:
    {
        if (!u->scope)
        {
            return 0;
        }
        SymId s = scope_find_token(u->scope, TOK(u, n->tok));
        if (!s || SYM(s)->kind != SYM_CONST || SYM(s)->owner)
        {
            return 0;
        }
        const Unit *h = &cx.units[SYM(s)->unit];
        const AstNode *d = NODE(h, SYM(s)->decl);
        NodeId init = d->kind == AST_DEFINE ? d->a : d->kind == AST_FIELD_DECL && !(d->flags & AST_F_MUT) ? d->b : 0;
        return init && length_value(h, init, out);
    }
    case AST_BIN_OP:
    {
        Exact a, b;
        if (!length_value(u, n->a, &a) || !length_value(u, n->b, &b))
        {
            return 0;
        }
        switch (TOK(u, n->tok)->kind)
        {
        case TOK_PLUS:
            return !__builtin_add_overflow(a, b, out);
        case TOK_MINUS:
            return !__builtin_sub_overflow(a, b, out);
        case TOK_STAR:
            return !__builtin_mul_overflow(a, b, out);
        case TOK_SLASH:
            return b != 0 && (*out = a / b, 1);
        default:
            return 0;
        }
    }
    default:
        return 0;
    }
}

static int type_listed(const TypeId *types, uint32_t n, TypeId t)
{
    for (uint32_t i = 0; i < n; i++)
    {
        if (types[i] == t)
        {
            return 1;
        }
    }
    return 0;
}

static TypeId resolve_type(Unit *u, NodeId tn, SymId owner, int loud)
{
    if (!tn)
    {
        return T_VOID;
    }

    const AstNode *n = NODE(u, tn);
    switch (n->kind)
    {
    case AST_TYPE_SLICE:
    {
        TypeId elem = resolve_type(u, n->a, owner, loud);
        if (n->aux == 1) // `[..]T`: a length only the run knows
        {
            return elem == T_NONE ? T_NONE : type_make(T_DYN, elem);
        }
        return elem == T_U8 ? T_STR : elem == T_NONE ? T_NONE : type_make(T_SLICE, elem);
    }
    case AST_TYPE_PTR:
    {
        TypeId elem = resolve_type(u, n->a, owner, loud);
        if (type_kind(elem) == T_DYN) // `*[..]T`: a slice that writes the elements it views
        {
            return type_make(T_DYN_MUT, type_ref(elem));
        }
        return elem == T_NONE ? T_NONE : type_make(T_PTR, elem);
    }
    case AST_TYPE_FUNC: // `function(T): U`: a function given while compiling (the bound one, in a specialization)
        return type_make(T_FUNC, 0);
    case AST_SIDE: // a union's side word
        return T_U64;
    case AST_TYPE_EXPR: // `T.at(i).of`: what the specialization being read computed for it
        for (uint32_t i = 0; binding && i < binding->nt; i++)
        {
            if (binding->texpr[i] == tn)
            {
                return binding->ttype[i];
            }
        }
        return T_NONE;
    case AST_TYPE_ARRAY: // [N]T: N a literal or a constant, T a number or bool (for now)
    {
        TypeId elem = resolve_type(u, n->a, owner, loud);
        Exact len;
        if (elem == T_NONE)
        {
            return T_NONE;
        }
        if (!n->b) // [.]T: a function's result, as long as the array its body returns
        {
            TypeId t = result_of ? inferred_result(result_of) : T_NONE;
            if (t != T_NONE && type_ref(t) != elem)
            {
                char a[64], b[64];
                if (loud)
                {
                    diag_at(u, n->tok, "error", "the result is [.]%s, but the body returns %s",
                            type_str(elem, a, sizeof(a)), type_str(t, b, sizeof(b)));
                }
                return T_NONE;
            }
            if (t == T_NONE && loud)
            {
                diag_at(u, n->tok, "error",
                        result_of ? "[.]: the length comes from what the body returns: a local declared "
                                    "`[N]T name`, an array parameter, or a call with an array result. "
                                    "Return one, or write the length"
                                  : "[.] is a function's result only: write the length here");
            }
            return t;
        }
        int known = length_value(u, n->b, &len);
        if (!known && resolving_signature && NODE(u, n->b)->kind == AST_SELECTOR)
        {
            return T_NONE; // `[xs.len]U` in a generic signature: each call binds it
        }
        if (!known || len < 1 || len > (1 << 24))
        {
            if (loud)
            {
                diag_at(u, NODE(u, n->b)->tok, "error",
                        "an array's length is a number known now, from 1 to 16777216 (a literal, a "
                        "module-level constant, or `xs.len` of a parameter `xs: []T`)");
            }
            return T_NONE;
        }
        int struct_elem = type_kind(elem) == T_STRUCT && !sema_is_register_block(type_ref(elem)); // (context.md §62)
        if (!(type_is_int(elem) && elem != T_INT_LIT) && elem != T_BOOL && !struct_elem && elem != T_STR)
        {
            if (loud)
            {
                char got[64];
                diag_at(u, n->tok, "error", "an array of %s is not supported yet (numbers, bools and structs are)",
                        type_str(elem, got, sizeof(got)));
            }
            return T_NONE;
        }
        return type_array(elem, (uint32_t)len);
    }
    case AST_TYPE_UNION: // `: A, B, nil`
    {
        TypeId sides[8];
        NameId names[8];
        uint32_t k = 0;
        for (NodeId a = n->a; a; a = NEXT(u, a), k++)
        {
            const Token *t = TOK(u, NODE(u, a)->tok);
            TypeId at = text_is(t, "nil") ? T_NIL : resolve_type(u, a, owner, loud);
            const char *why = k == 8             ? "a result has at most 8 sides: declare the union, `name: A, B, ...`, "
                                                   "and say `: name`"
                              : at == T_ERROR    ? "`error` is the last of a result's sides"
                              : type_listed(sides, k, at)
                                  ? "two sides of one type: a side is told by its type. Give one of them a struct "
                                    "of its own"
                                  : NULL;
            if (why && loud)
            {
                diag_at(u, NODE(u, a)->tok, "error", "%s", why);
            }
            if (why || at == T_NONE)
            {
                return T_NONE;
            }
            sides[k] = at;
            names[k] = token_name(t);
        }
        SymId made = module_union(u, names, sides, k);
        return made ? type_make(T_STRUCT, made) : T_NONE;
    }
    case AST_TYPE_APPLY: // `vec(u8)`: the struct the type function makes for these types
    {
        const Token *t = TOK(u, n->tok);
        TypeId args[8];
        uint32_t na = 0;
        for (NodeId a = n->a; a; a = NEXT(u, a))
        {
            TypeId at = resolve_type(u, a, owner, loud);
            if (at == T_NONE || na == 8)
            {
                return T_NONE;
            }
            args[na++] = at;
        }
        SymId fn = scope_lookup_name(u->scope, token_name(t));
        Unit *home = !fn && u->generated ? module_type_fn_home(u) : NULL;
        if (home)
        {
            fn = scope_lookup_name(home->scope, token_name(t)); // `vec(T)` in a struct another one makes
        }
        if (fn && SYM(fn)->kind == SYM_IMPORT)
        {
            fn = module_binding_target(fn);
        }
        if (!fn || SYM(fn)->kind != SYM_TYPEFN)
        {
            if (loud)
            {
                diag_at(u, n->tok, "error", "'%.*s' is not a type function (`%.*s(T: type): struct { ... }`)",
                        t->len, TSTART(t), t->len, TSTART(t));
            }
            return T_NONE;
        }
        SymId made = module_type_fn(u, n->tok, fn, args, na);
        return made ? type_make(T_STRUCT, made) : T_NONE;
    }
    case AST_TYPE_NAME:
    {
        const Token *t = TOK(u, n->tok);
        if (n->aux)
        {
            return T_EXTERN; // a dotted path: a type of another module
        }
        TypeId made;
        if (u->generated && module_each_type(u, tn, token_name(t), &made))
        {
            return made; // `F` in a struct type.each made: the field's type in the struct it is made from
        }
        if (u->generated && module_type_fn_param(u, token_name(t), &made))
        {
            return made; // `T` in a struct a type function made: the type given
        }
        TypeId prim = prim_type(t);
        if (prim != T_NONE)
        {
            return prim;
        }
        for (uint32_t i = 0; binding && i < binding->n; i++)
        {
            if (binding->names[i] == token_name(t) && !SPEC_IS_VALUE(binding, i))
            {
                return binding->types[i]; // `v: T` in a specialization: the type T was given
            }
        }
        if (is_self_token(TSTART(t), (int)t->len))
        {
            return owner ? type_make(T_PTR, type_make(T_STRUCT, owner)) : T_MODULE;
        }
        SymId s = scope_lookup_name(owner ? struct_scope(owner) : u->scope, token_name(t));
        if (s && SYM(s)->kind == SYM_FIELD) // `text text`, or a union's side: the field is no type
        {
            s = scope_lookup_name(u->scope, token_name(t));
        }
        Unit *home = !s && u->generated ? module_type_fn_home(u) : NULL;
        if (home)
        {
            s = scope_lookup_name(home->scope, token_name(t)); // the declaring file's `point`
        }
        if (s && SYM(s)->kind == SYM_STRUCT)
        {
            return type_make(T_STRUCT, s);
        }
        if (is_alias(s)) // `text: []u8`
        {
            return alias_type(s);
        }
        if (s && SYM(s)->kind == SYM_TYPEFN)
        {
            if (loud)
            {
                diag_at(u, n->tok, "error", "'%.*s' is a type function: give it its types, `%.*s(u8)`", t->len,
                        TSTART(t), t->len, TSTART(t));
            }
            return T_NONE;
        }
        if (s && SYM(s)->kind == SYM_IMPORT) // `gpoint := import("./geo").shapes.point`: a struct
        {
            SymId target = module_binding_target(s);
            return target && SYM(target)->kind == SYM_STRUCT ? type_make(T_STRUCT, target) : T_EXTERN;
        }
        if (text_is(t, "site"))
        {
            return T_STR; // a call's place, filled by the compiler (docs/std.md §2)
        }
        if (loud)
        {
            diag_at(u, n->tok, "error", "unknown type '%.*s'", t->len, TSTART(t));
        }
        return T_NONE;
    }
    default:
        if (loud)
        {
            diag_at(u, n->tok, "error",
                    "an inline struct type cannot be used here: declare it "
                    "with a name first");
        }
        return T_NONE;
    }
}

// The function node behind a callable declaration: the method itself, or the literal bound
// by `name := (params) T { }`.
static const AstNode *callable_node(const Unit *u, NodeId decl)
{
    const AstNode *n = NODE(u, decl);
    return n->kind == AST_DEFINE ? NODE(u, n->a) : n;
}

// ---- functions made once per type (docs/comptime.md §3.2) ---------------------------------------
//
// A parameter of std's type that another parameter, or the result, takes as its type
// (`soma(T: type, v: T)`) is known while compiling: the function is made once per type given
// to it, a specialization, a symbol of its own with T bound. No marker says so: the use does.
// The generic function itself is never checked or generated, only its specializations.

static const Spec *spec_of(SymId fn);

// The function a specialization was made of (itself for any other): what has a body in the text.
SymId sema_fn_origin(SymId fn)
{
    const Spec *sp = spec_of(fn);
    return sp ? sp->of : fn;
}

static const Spec *spec_of(SymId fn)
{
    // most symbols are not one: a program with none reads one global, and one with some reads the
    // symbol (in cache, its callers read it) before the side table
    if (!nspecs || !fn || !(SYM(fn)->flags & SYM_F_SPEC))
    {
        return NULL;
    }
    return SPEC_AT(spec_syms[fn].spec - 1);
}

// Ordered bindings of a specialization. The arrays belong to the checker.
uint32_t sema_spec_bindings(SymId fn, const TypeId **types, const uint8_t **kinds, const uint64_t **values)
{
    const Spec *sp = spec_of(fn);
    if (!sp)
    {
        return 0;
    }
    *types = sp->types;
    *kinds = sp->is_value;
    *values = sp->values;
    return sp->n;
}

// The functions a specialization was made for (its `function(...)` parameters), in order.
uint32_t sema_spec_functions(SymId fn, const SymId **out)
{
    const Spec *sp = fn ? spec_of(fn) : NULL;
    *out = sp ? sp->fns : NULL;
    return sp ? sp->nfns : 0;
}

// The name a specialization keeps a capture of literal `lit` under: its own, so no local of the
// specialization meets it.
NameId sema_capture_name(SymId lit, NameId name)
{
    const Name *nm = name_at(name);
    char *text = (char *)arena_alloc(nm->len + 24);
    int n = snprintf(text, nm->len + 24, "m_cap%u_%.*s", (unsigned)lit, (int)nm->len, nm->start);
    return name_intern(text, (size_t)n);
}

TypeId sema_bound_type(SymId fn, NameId name)
{
    const Spec *sp = fn ? spec_of(fn) : NULL;
    for (uint32_t i = 0; sp && i < sp->n; i++)
    {
        if (!SPEC_IS_VALUE(sp, i) && sp->names[i] == name)
        {
            return sp->types[i];
        }
    }
    return T_NONE;
}

int sema_bound_value(const Unit *u, NodeId id, uint64_t *out)
{
    const AstNode *n = NODE(u, id);
    if (!binding)
    {
        return 0;
    }
    NameId name;
    if (n->kind == AST_SELECTOR) // `xs.len` of `xs: []T`: the length its argument has (context.md §64)
    {
        const AstNode *t = n->a ? NODE(u, n->a) : NULL;
        if (!t || t->kind != AST_IDENT || TOK(u, n->tok)->len != 3 || memcmp(TSTART(TOK(u, n->tok)), "len", 3) != 0)
        {
            return 0;
        }
        name = length_bound_name(TOK(u, t->tok));
    }
    else if (n->kind != AST_IDENT || (u->refs && u->refs[id]))
    {
        return 0;
    }
    else
    {
        name = token_name(TOK(u, n->tok));
    }
    for (uint32_t i = 0; i < binding->n; i++)
    {
        if (SPEC_IS_VALUE(binding, i) && binding->names[i] == name)
        {
            *out = binding->values[i];
            return 1;
        }
    }
    return 0;
}

// The arms a specialization takes while compiling (check_match), for the lowering and C: by
// (specialization, match node), since each specialization parses the body again.
#define TAKEN_MAX 4096
static struct
{
    SymId fn;
    NodeId match, arm;
} taken[TAKEN_MAX];
static uint32_t ntaken;

// Values computed while compiling for nodes of a specialization (a load's offset): by
// (specialization, node), as the taken arms are.
#define KNOWN_MAX 4096
static struct
{
    SymId fn;
    NodeId node;
    uint64_t value;
} known[KNOWN_MAX];
static uint32_t nknown;


static void forget_known(SymId fn)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < nknown; i++)
    {
        if (known[i].fn != fn)
        {
            known[k++] = known[i];
        }
    }
    nknown = k;
}

static void forget_taken(SymId fn)
{
    forget_known(fn);
    uint32_t k = 0;
    for (uint32_t i = 0; i < ntaken; i++)
    {
        if (taken[i].fn != fn)
        {
            taken[k++] = taken[i];
        }
    }
    ntaken = k;
}

int sema_known(SymId fn, NodeId id, uint64_t *out)
{
    for (uint32_t i = nknown; i > 0 && fn; i--)
    {
        if (known[i - 1].fn == fn && known[i - 1].node == id)
        {
            *out = known[i - 1].value;
            return 1;
        }
    }
    return 0;
}

NodeId sema_taken_arm(SymId fn, NodeId match)
{
    for (uint32_t i = ntaken; i > 0; i--)
    {
        if (taken[i - 1].fn == fn && taken[i - 1].match == match)
        {
            return taken[i - 1].arm;
        }
    }
    return 0;
}

int sema_capturing(void)
{
    return capture_mir;
}

SymId sema_spec_generic(SymId fn)
{
    const Spec *sp = spec_of(fn);
    return sp ? sp->of : 0;
}

int sema_spec_index(SymId fn)
{
    const Spec *sp = spec_of(fn);
    return sp ? (int)sp->index + 1 : 0;
}

// While reading fn's signature (or body): its bound names, if it is a specialization.
static const Spec *bind_for(SymId fn)
{
    const Spec *old = binding;
    binding = spec_of(fn);
    return old;
}

static TypeId fn_ret_type(Unit *u, SymId fn)
{
    u = &cx.units[SYM(fn)->unit];
    NodeId decl = SYM(fn)->decl;
    NodeId callable = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    if (NODE(u, callable)->kind == AST_FN_LIT && (NODE(u, callable)->flags & AST_F_ONELINE) &&
        !fn_ret_node(u, callable))
    {
        // `(k: u64): k * limit`: the expression's type, once its body is checked
        NodeId body = fn_body(u, callable);
        TypeId t = u->types && body < u->side_cap ? u->types[body] : T_NONE;
        return t == T_INT_LIT ? T_INT : t == T_NONE ? T_VOID : t;
    }
    const Spec *old = bind_for(fn);
    SymId old_result = result_of;
    result_of = fn;
    resolving_signature++;
    TypeId t = resolve_type(u, fn_ret_node(u, callable), SYM(fn)->owner, 0);
    resolving_signature--;
    result_of = old_result;
    binding = old;
    return t;
}

// ---- `[.]T` results (study, I3) ----------------------------------------------------------------
//
// The length is the array the body returns: a local declared `[N]T name` (or `name := ...` of
// one), an array parameter, or a call to another function with an array result. A call of the
// function itself gives nothing (`return find(n + 1)`: the other returns say). The body is read
// while the signature is: one not parsed yet is parsed quietly and given back. The checker then
// holds every return to the type found, as for a written length.

static void side_tables(Unit *u, NodeId from);
static SymId called_function(const Unit *u, SymId fn, const Token *name);
static int result_busy(SymId fn);

typedef struct
{
    NodeId rets[64];
    int nrets;
    NodeId decls[256]; // AST_FIELD_DECL and AST_DEFINE, in the order written
    int ndecls;
    NodeId root;
} ResultScan;

static int scan_result(Unit *u, NodeId id, uint32_t depth, void *ctx)
{
    (void)depth;
    ResultScan *r = (ResultScan *)ctx;
    const AstNode *n = NODE(u, id);
    if (n->kind == AST_FN_LIT && id != r->root)
    {
        return VISIT_SKIP; // a literal's returns are its own
    }
    if (n->kind == AST_RETURN && n->a && r->nrets < 64)
    {
        r->rets[r->nrets++] = n->a;
    }
    if ((n->kind == AST_FIELD_DECL || n->kind == AST_DEFINE) && r->ndecls < 256)
    {
        r->decls[r->ndecls++] = id;
    }
    // The walk does not know arms: a match's subject and arms, an arm's result, an if's branches.
    NodeId kids[2] = {0, 0};
    if (n->kind == AST_MATCH)
    {
        kids[0] = n->b; // the arms (a list)
    }
    else if (n->kind == AST_ARM)
    {
        kids[0] = n->b; // its result
    }
    else if (n->kind == AST_IF)
    {
        kids[0] = n->b; // an AST_ARM: a = then, b = else
    }
    for (NodeId k = kids[0]; k; k = n->kind == AST_MATCH ? NEXT(u, k) : 0)
    {
        if (n->kind == AST_IF)
        {
            const AstNode *br = NODE(u, k);
            walk_ast_iterative(u, br->a, scan_result, r);
            walk_ast_iterative(u, br->b, scan_result, r);
        }
        else
        {
            walk_ast_iterative(u, k, scan_result, r);
        }
    }
    return VISIT_CONTINUE;
}

static TypeId result_value(Unit *u, SymId fn, NodeId callable, const ResultScan *r, NodeId v, int depth)
{
    const AstNode *n = NODE(u, v);
    if (depth > 8)
    {
        return T_NONE;
    }
    if (n->kind == AST_PAREN_GROUP)
    {
        return result_value(u, fn, callable, r, n->a, depth + 1);
    }
    if (n->kind == AST_CALL && NODE(u, n->a)->kind == AST_IDENT)
    {
        SymId callee = called_function(u, fn, TOK(u, NODE(u, n->a)->tok)); // 0 for fn itself
        TypeId t = callee && !result_busy(callee) ? fn_ret_type(u, callee) : T_NONE;
        return type_kind(t) == T_ARRAY ? t : T_NONE;
    }
    if (n->kind != AST_IDENT)
    {
        return T_NONE;
    }
    NameId name = token_name(TOK(u, n->tok));
    for (int i = 0; i < r->ndecls; i++)
    {
        const AstNode *d = NODE(u, r->decls[i]);
        if (token_name(TOK(u, d->tok)) != name)
        {
            continue;
        }
        if (d->kind == AST_DEFINE)
        {
            return result_value(u, fn, callable, r, d->a, depth + 1);
        }
        if (d->a && NODE(u, d->a)->kind == AST_TYPE_ARRAY && NODE(u, d->a)->b)
        {
            TypeId t = resolve_type(u, d->a, SYM(fn)->owner, 0);
            return type_kind(t) == T_ARRAY ? t : T_NONE;
        }
        return d->a ? T_NONE : result_value(u, fn, callable, r, d->b, depth + 1);
    }
    for (NodeId p = NODE(u, callable)->a; p; p = NEXT(u, p)) // an array parameter
    {
        const AstNode *pn = NODE(u, p);
        if (pn->kind == AST_PARAM && token_name(TOK(u, pn->tok)) == name && pn->a &&
            NODE(u, pn->a)->kind == AST_TYPE_ARRAY && NODE(u, pn->a)->b)
        {
            TypeId t = resolve_type(u, pn->a, SYM(fn)->owner, 0);
            return type_kind(t) == T_ARRAY ? t : T_NONE;
        }
    }
    return T_NONE;
}

static struct
{
    SymId fn;
    TypeId t;
    uint8_t busy;
} results[256];
static int nresults;

static int result_busy(SymId fn)
{
    for (int i = 0; i < nresults; i++)
    {
        if (results[i].fn == fn)
        {
            return results[i].busy;
        }
    }
    return 0;
}

static TypeId inferred_result(SymId fn)
{
    for (int i = 0; i < nresults; i++)
    {
        if (results[i].fn == fn)
        {
            return results[i].busy ? T_NONE : results[i].t;
        }
    }
    if (nresults == 256)
    {
        return T_NONE;
    }
    int slot = nresults++;
    results[slot].fn = fn;
    results[slot].t = T_NONE;
    results[slot].busy = 1;

    Unit *u = &cx.units[SYM(fn)->unit];
    NodeId decl = SYM(fn)->decl;
    NodeId callable = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    NodeId sig = NODE(u, callable)->b;
    size_t mark = u->nodes.size, tok_mark = u->tokens.size;
    int errors = u->errors, all_errors = cx.errors, quiet_errors = cx.quiet_errors;
    NodeId body = fn_body(u, callable);
    int lazy = sig && (NODE(u, sig)->flags & AST_F_LAZY);
    if (lazy)
    {
        cx.quiet++;
        body = parse_function_body(u, body);
        cx.quiet--;
        if (cx.quiet_errors != quiet_errors)
        {
            body = 0; // its errors are reported when it is checked
        }
        else if (body)
        {
            side_tables(u, (NodeId)mark);
        }
    }
    TypeId t = T_NONE;
    if (body)
    {
        ResultScan r = {.root = callable};
        if (NODE(u, callable)->flags & AST_F_ONELINE)
        {
            r.rets[r.nrets++] = body; // `: value`
        }
        walk_ast_iterative(u, body, scan_result, &r);
        for (int i = 0; i < r.nrets && t == T_NONE; i++)
        {
            t = result_value(u, fn, callable, &r, r.rets[i], 0);
        }
    }
    if (lazy) // as it was: not parsed
    {
        u->nodes.size = mark;
        u->tokens.size = tok_mark;
        u->errors = errors;
        cx.errors = all_errors;
        cx.quiet_errors = quiet_errors;
    }
    results[slot].t = t;
    results[slot].busy = 0;
    return t;
}

// The parameters a caller supplies: everything after `self`.
static NodeId fn_params(const Unit *u, SymId fn)
{
    u = &cx.units[SYM(fn)->unit]; // a declaration is read in its own file
    NodeId params = callable_node(u, SYM(fn)->decl)->a;
    if (params &&
        is_self_token(TSTART(TOK(u, NODE(u, params)->tok)), (int)TOK(u, NODE(u, params)->tok)->len))
    {
        return NEXT(u, params);
    }
    return params;
}

// The type of a parameter. A context parameter (`arena: arena`) is a reference to the struct,
// as `self` is: the caller's value is shared, never copied.
static TypeId param_type(Unit *u, NodeId param, SymId owner, int loud)
{
    if (!NODE(u, param)->a && (NODE(u, param)->flags & AST_F_PATTERN)) // `(0..10) { ... }`: its first call's
    {
        return u->types && param < u->side_cap ? u->types[param] : T_NONE;
    }
    if (!NODE(u, param)->a && u->types && param < u->side_cap && u->types[param]) // `x: x * 2`: given by the callee
    {
        return u->types[param];
    }
    NodeId slice = length_name_node(u, param);
    if (slice) // `xs: []T`: an array, of the length the specialization was made for
    {
        NameId name = length_bound_name(TOK(u, NODE(u, param)->tok));
        for (uint32_t b = 0; binding && b < binding->n; b++)
        {
            if (SPEC_IS_VALUE(binding, b) == 1 && binding->names[b] == name)
            {
                TypeId elem = resolve_type(u, NODE(u, slice)->a, owner, loud);
                if (elem == T_NONE)
                {
                    return T_NONE;
                }
                TypeId at = type_array(elem, (uint32_t)binding->values[b]);
                return NODE(u, NODE(u, param)->a)->kind == AST_TYPE_PTR ? type_make(T_PTR, at) : at;
            }
        }
        return T_NONE; // the generic itself: each call makes its own
    }
    if (NODE(u, param)->a && (NODE(u, NODE(u, param)->a)->kind == AST_TYPE_ARRAY ||
                              NODE(u, NODE(u, param)->a)->kind == AST_TYPE_PTR))
    {
        resolving_signature++;
        TypeId at = resolve_type(u, NODE(u, param)->a, owner, loud);
        resolving_signature--;
        return at;
    }
    if (NODE(u, param)->a && NODE(u, NODE(u, param)->a)->kind == AST_TYPE_FUNC)
    {
        NameId name = token_name(TOK(u, NODE(u, param)->tok)); // the function a specialization was made for
        for (uint32_t b = 0; binding && b < binding->n; b++)
        {
            if (binding->names[b] == name && SPEC_IS_VALUE(binding, b) == 2)
            {
                return type_make(T_FUNC, (SymId)binding->values[b]);
            }
        }
        return type_make(T_FUNC, 0);
    }
    TypeId t = resolve_type(u, NODE(u, param)->a, owner, loud);
    if (!(NODE(u, param)->flags & AST_F_CONTEXT))
    {
        return t;
    }
    if (t == T_STR && text_is(TOK(u, NODE(u, param)->tok), "site"))
    {
        return T_STR; // `site: site`: the one context that is not a struct, a string by value
    }
    if (type_kind(t) != T_STRUCT)
    {
        if (loud && t != T_NONE)
        {
            const Token *n = TOK(u, NODE(u, param)->tok);
            diag_at(u, NODE(u, param)->tok, "error",
                    "'%.*s: %.*s' names a parameter after its type, which makes it a context "
                    "parameter, and a context must be a struct",
                    n->len, TSTART(n), n->len, TSTART(n));
        }
        return t;
    }
    return type_make(T_PTR, t);
}

// How many context parameters a definition has: a call may leave all of them out.
static int count_contexts(const Unit *u, SymId fn)
{
    u = &cx.units[SYM(fn)->unit];
    int n = 0;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p))
    {
        n += (NODE(u, p)->flags & AST_F_CONTEXT) != 0;
    }
    return n;
}

// The type of a field or a module-level constant.
static TypeId value_type(Unit *u, SymId s)
{
    u = &cx.units[SYM(s)->unit];
    const AstNode *decl = NODE(u, SYM(s)->decl);
    if (decl->kind == AST_FIELD_DECL)
    {
        TypeId t = resolve_type(u, decl->a, SYM(s)->owner, 0);
        // a device (`uart0: pl011 @ address`) is a reference to the registers at that address
        return (decl->flags & AST_F_PLACED) && !SYM(s)->owner ? type_make(T_PTR, t) : t;
    }
    if (decl->kind == AST_DEFINE)
    {
        const AstNode *v = NODE(u, decl->a);
        const Token *t = TOK(u, v->tok);
        if (v->kind == AST_NUMBER_LIT)
        {
            // unsized until it meets a type, as a literal is (docs/comptime.md §3.1)
            return memchr(TSTART(t), '.', t->len) ? T_INT : T_INT_LIT;
        }
        if (v->kind == AST_STRING_LIT)
        {
            return T_STR;
        }
        if (v->kind == AST_IDENT && (text_is(t, "true") || text_is(t, "false")))
        {
            return T_BOOL;
        }
        // Any other value: the type the checker gave it (`d := area(1) * 2` is an i32, `p :=
        // pt.make(1)` a pt), once
        // the declaration is checked; an unsized literal expression is an int, as a literal is.
        if (v->kind != AST_FN_LIT && !ast_import_root(u, decl->a) && u->types && decl->a < u->side_cap)
        {
            TypeId got = u->types[decl->a];
            if (got == T_INT_LIT)
            {
                return T_INT_LIT; // `k := n * 3 + 1`: still unsized
            }
            if (got == T_VOID && v->kind == AST_CALL)
            {
                return T_VOID; // `a := show(1)`: a call run while compiling for what it does, no value
            }
            if (got && got != T_NONE && got != T_EXTERN && got != T_MODULE &&
                (type_is_int(got) || got == T_BOOL || got == T_STR || type_kind(got) == T_STRUCT))
            {
                return got;
            }
        }
    }
    return T_EXTERN;
}

// `n, e := f(...)` where f takes the `arena` context: does an error give the arena back? Only when
// nothing the call allocates can stay reachable after it: its value holds no reference, no other
// argument is one, and neither f nor a function it calls uses a mutable module variable. Decided
// here, from what the compiler knows of the call; --audit says which, and why not.
static void arena_decision(Check *c, NodeId define, NodeId call, SymId callee, TypeId vt)
{
    Unit *u = c->u;
    NodeId arena = 0;
    const char *why = NULL;
    for (NodeId a = NODE(u, call)->b; a; a = NEXT(u, a))
    {
        const AstNode *an = NODE(u, a);
        TypeId at = u->types[a];
        int context = an->kind == AST_IDENT && type_kind(at) == T_PTR && type_kind(type_ref(at)) == T_STRUCT;
        if (context)
        {
            int sl;
            const char *sn = symbol_name(type_ref(type_ref(at)), &sl);
            const Token *t = TOK(u, an->tok);
            context = (int)t->len == sl && memcmp(TSTART(t), sn, (size_t)sl) == 0; // `arena`, `out`: a context
            if (context && sl == 5 && memcmp(sn, "arena", 5) == 0)
            {
                arena = a;
                continue;
            }
        }
        if (!context && (type_kind(at) == T_PTR || at == T_STR))
        {
            why = "an argument is a reference, which could keep what it allocates";
        }
    }
    if (!arena)
    {
        return;
    }
    int cl;
    const char *cn = symbol_name(callee, &cl);
    char text[300];
    if (!why && !(type_is_int(vt) || vt == T_BOOL || vt == T_ERROR || vt == T_VOID || vt == T_NONE))
    {
        why = "its value could hold a reference to what it allocates";
    }
    if (!why && uses_globals(callee))
    {
        effects_close();
        why = callee < ef_cap && (cl_flags[callee] & 4)
                  ? "it, or a function it calls, uses a mutable module variable, which could keep what it allocates"
                  : "what it does is not known here yet";
    }
    if (!why)
    {
        NODE(u, define)->aux |= DEFINE_ROLLBACK;
        snprintf(text, sizeof(text), "'%.*s': on an error the arena goes back to where it was at the call", cl, cn);
    }
    else
    {
        snprintf(text, sizeof(text), "'%.*s': the arena keeps what it allocated on an error: %s", cl, cn, why);
    }
    audit_boundary(u, NODE(u, call)->tok, text);
}

// ---- captures (context.md §60) -----------------------------------------------------------------
//
// A function literal that reads locals of the function around it takes them as parameters of its
// own, after the ones it declares, and every call passes them (lambda lifting): no closure object.
// It never escapes (a literal is only called), so a call always has them in scope. A capture is
// read, never assigned, and is one slot (a number, a bool, a string, an error, a reference).
static Capture *captures;
static uint32_t ncaptures, captures_cap;

static void note_capture(Check *c, const Token *t, const Local *l)
{
    NameId name = token_name(t);
    for (uint32_t i = 0; i < ncaptures; i++)
    {
        if (captures[i].lit == c->literal && captures[i].name == name)
        {
            return;
        }
    }
    TypeId ty = l->type;
    int one = type_is_int(ty) || ty == T_BOOL || ty == T_STR || ty == T_ERROR || type_kind(ty) == T_PTR ||
              type_kind(ty) == T_STRUCT; // a struct: its value, copied at each call
    if (!one)
    {
        char x[64];
        diag_tok(c->u, t, "error", "a literal reads '%.*s' of the function around it, a %s: a number, a bool, a "
                 "[]u8, an error, a reference or a struct can be read so, an array not yet (pass it as a parameter)",
                 t->len, TSTART(t), type_str(ty, x, sizeof(x)));
        return;
    }
    if (ncaptures == captures_cap)
    {
        captures_cap = captures_cap ? captures_cap * 2 : 16;
        captures = (Capture *)realloc(captures, captures_cap * sizeof(Capture));
    }
    captures[ncaptures++] = (Capture){c->literal, name, ty == T_INT_LIT ? T_INT : ty};
}

// A literal's captures, in order: the first `cap` into out. Returns how many it has (all of them,
// even past cap), so a caller can tell a full list from a prefix.
uint32_t sema_captures(SymId lit, Capture *out, uint32_t cap)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < ncaptures; i++)
    {
        if (captures[i].lit == lit)
        {
            if (n < cap)
            {
                out[n] = captures[i];
            }
            n++;
        }
    }
    return n;
}

// All of a literal's captures, in a buffer the caller frees: every consumer (the signature, each
// call and the lowering) reads the same complete list (study §2.5).
Capture *sema_captures_all(SymId lit, uint32_t *n)
{
    *n = sema_captures(lit, NULL, 0);
    Capture *all = (Capture *)malloc((*n ? *n : 1) * sizeof(Capture));
    if (!all)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    sema_captures(lit, all, *n);
    return all;
}

// ---- names -----------------------------------------------------------------------------------

// The latest local of a name. Past LOCALS_BY_WALK locals a function's lookups go through a map
// (NameId -> 1 + the index of the latest local of that name, 0: none), so a function with n
// locals costs n lookups, not n² steps of a walk back. An entry is exact for what was pushed
// since the map was made: a name missing from it has no local, and a push writes its entry. A
// block that ended may have taken the local an entry points to; then the walk finds the one it
// shadowed and writes it down. The one place that lowers nlocals and raises it again drops the map.
#define LOCALS_BY_WALK 32

static uint32_t *local_entry(Check *c, NameId name, int add);

static void local_map_make(Check *c, uint32_t cap)
{
    LocalSlot *old = c->lmap;
    uint32_t old_cap = c->lmap_cap;
    c->lmap = (LocalSlot *)arena_alloc((size_t)cap * sizeof(LocalSlot));
    memset(c->lmap, 0, (size_t)cap * sizeof(LocalSlot));
    c->lmap_cap = cap;
    c->lmap_used = 0;
    for (uint32_t i = 0; i < old_cap; i++)
    {
        if (old[i].name)
        {
            *local_entry(c, old[i].name, 1) = old[i].at;
        }
    }
}

// The entry of `name`, or NULL when it has none and !add.
static uint32_t *local_entry(Check *c, NameId name, int add)
{
    uint32_t mask = c->lmap_cap - 1, i = (name * 0x9e3779b1u) & mask;
    while (c->lmap[i].name)
    {
        if (c->lmap[i].name == name)
        {
            return &c->lmap[i].at;
        }
        i = (i + 1) & mask;
    }
    if (!add)
    {
        return NULL;
    }
    if ((c->lmap_used + 1) * 2 > c->lmap_cap)
    {
        local_map_make(c, c->lmap_cap * 2);
        return local_entry(c, name, 1);
    }
    c->lmap_used++;
    c->lmap[i] = (LocalSlot){name, 0};
    return &c->lmap[i].at;
}

static int local_walk(const Check *c, NameId name)
{
    int i = c->nlocals - 1;
    while (i >= 0 && c->locals[i].name != name)
    {
        i--;
    }
    return i;
}

static int local_find_map(Check *c, NameId name)
{
    if (!c->lmap)
    {
        uint32_t cap = 256;
        while (cap < (uint32_t)c->nlocals * 4)
        {
            cap *= 2;
        }
        local_map_make(c, cap);
        for (int i = 0; i < c->nlocals; i++)
        {
            *local_entry(c, c->locals[i].name, 1) = (uint32_t)i + 1;
        }
    }
    uint32_t *at = local_entry(c, name, 0);
    if (!at)
    {
        return -1; // never pushed since the map was made, and not in it then
    }
    if (*at && *at <= (uint32_t)c->nlocals && c->locals[*at - 1].name == name)
    {
        return (int)*at - 1;
    }
    int i = *at ? local_walk(c, name) : -1;
    *at = (uint32_t)(i + 1);
    return i;
}

// The index, or -1. A name is looked up at every use: the walk of a small function stays in
// place at each caller (a call per lookup cost 1.5% of the check), the map is called.
__attribute__((always_inline)) static inline int local_find(Check *c, NameId name)
{
    if (c->nlocals <= LOCALS_BY_WALK) // (the walk is always right: a map, when there is one, is kept too)
    {
        int i = c->nlocals - 1;
        while (i >= 0 && c->locals[i].name != name)
        {
            i--;
        }
        return i;
    }
    return local_find_map(c, name);
}

static int mv_owner(TypeId t);
static void push_local(Check *c, uint32_t tok, TypeId type, int mut)
{
    const Token *t = TOK(c->u, tok);
    NameId name = token_name(t);
    int previous = -1; // the latest of the name, if this block declared it
    if (c->nlocals > LOCALS_BY_WALK)
    {
        previous = local_find(c, name);
    }
    else
    {
        for (int i = c->nlocals - 1; i >= c->block_base && previous < 0; i--)
        {
            previous = c->locals[i].name == name ? i : -1;
        }
    }
    if (previous >= c->block_base)
    {
        diag_at(c->u, tok, "error", "'%.*s' is already declared in this block", t->len,
                TSTART(t));
        return;
    }
    if ((uint32_t)c->nlocals == c->locals_cap) // past first_locals: a copy in the arena, twice as big
    {
        Local *grown = (Local *)arena_alloc(2 * c->locals_cap * sizeof(Local));
        memcpy(grown, c->locals, c->locals_cap * sizeof(Local));
        c->locals = grown;
        c->locals_cap *= 2;
    }
    c->locals[c->nlocals++] = (Local){tok, type, name, (uint8_t)mut, 0, 0, 0, 0, 0, 0, 0, 0,
                                      pw_may_carry(type) ? pw_key(c->pw_all) : 0, 0};
    // (the body's own block ends with the function, as its parameters do)
    c->locals[c->nlocals - 1].block = (uint32_t)(c->block_base == c->body_base ? c->fn_base : c->block_base);
    if (!c->mv_on && type >= T__PRIM_COUNT && (type_kind(type) == T_STRUCT || type_kind(type) == T_ARRAY))
    {
        c->mv_on = mv_owner(type); // an owner: its moves are followed from here on
    }
    if (c->lmap)
    {
        *local_entry(c, name, 1) = (uint32_t)c->nlocals;
    }
}

// `a := f(x)` holds the call itself, its arguments bound, when the body calls `a()` after it:
// use decides, as for visibility (std.md §13). Read from the tokens, since the uses come after.
static int called_bare_later(const Unit *u, uint32_t name_tok)
{
    const Token *name = TOK(u, name_tok);
    int depth = 0;
    for (size_t i = name_tok + 1; i + 2 < u->tokens.size; i++)
    {
        const Token *t = TOK(u, i);
        if (t->kind == TOK_EOF)
        {
            return 0;
        }
        if (t->kind == TOK_LBRACE)
        {
            depth++;
        }
        else if (t->kind == TOK_RBRACE && --depth < 0)
        {
            return 0; // the end of the block the binding is in
        }
        else if (t->kind == TOK_IDENTIFIER && t->len == name->len && memcmp(TSTART(t), TSTART(name), t->len) == 0 &&
                 TOK(u, i - 1)->kind != TOK_DOT && TOK(u, i + 1)->kind == TOK_LPAREN &&
                 TOK(u, i + 2)->kind == TOK_RPAREN)
        {
            return 1;
        }
    }
    return 0;
}

// Is the name at name_tok read after it, before the end of its block? (`n, e := f()`: an e no
// line reads is an error no one handles.)
static int mentioned_later(const Unit *u, uint32_t name_tok)
{
    const Token *name = TOK(u, name_tok);
    int depth = 0;
    for (size_t i = name_tok + 1; i < u->tokens.size; i++)
    {
        const Token *t = TOK(u, i);
        if (t->kind == TOK_EOF || (t->kind == TOK_RBRACE && --depth < 0))
        {
            return 0;
        }
        if (t->kind == TOK_LBRACE)
        {
            depth++;
        }
        else if (t->kind == TOK_IDENTIFIER && t->len == name->len && memcmp(TSTART(t), TSTART(name), t->len) == 0 &&
                 TOK(u, i - 1)->kind != TOK_DOT)
        {
            return 1;
        }
    }
    return 0;
}

// The call `a := f(x)` can be bound: a Modal function, no primitive, and no array argument
// (an array is passed by its address, which would not be the value it had at the binding).
// 1: it can; 0: not a call to bind; -1: it cannot, reported.
static int bindable_call(Check *c, NodeId call)
{
    Unit *u = c->u;
    SymId fn = u->refs[call];
    if (NODE(u, call)->kind != AST_CALL || NODE(u, call)->aux != PRIM_NONE || !fn || SYM(fn)->kind != SYM_METHOD ||
        (NODE(u, call)->flags & AST_F_SINK))
    {
        return 0;
    }
    if (NODE(u, NODE(u, call)->a)->kind == AST_SELECTOR &&
        type_kind(u->types[NODE(u, NODE(u, call)->a)->a]) == T_TYPE)
    {
        return 0; // `T.m()`: a fresh value per call, not one bound
    }
    Unit *home = &cx.units[SYM(fn)->unit];
    for (NodeId p = sema_fn_params(home, fn); p; p = NEXT(home, p))
    {
        if (type_kind(sema_param_type(home, fn, p)) == T_ARRAY)
        {
            diag_at(u, NODE(u, call)->tok, "error",
                    "this call is bound to a name and called later, but an array is passed by its address, "
                    "not by its value at the binding: call it where it is used");
            return -1;
        }
    }
    return 1;
}

static Scope *self_scope(const Check *c)
{
    return c->owner ? struct_scope(c->owner) : c->u->scope;
}

static TypeId self_type(const Check *c)
{
    return c->owner ? type_make(T_STRUCT, c->owner) : T_MODULE;
}

static NameKind find_name(Check *c, const Token *t, SymId *sym, TypeId *type)
{
    *sym = 0;
    *type = T_EXTERN;
    c->found_call = 0;
    if (is_self_token(TSTART(t), (int)t->len))
    {
        *type = self_type(c);
        return c->has_self ? NAME_SELF : NAME_MISSING;
    }
    NameId name = token_name(t);
    for (int i = local_find(c, name); i >= 0; i = -1)
    {
        {
            if (c->literal && i < c->fn_base)
            {
                // a closure: every literal between this one and the local's own function reads it
                // (an outer one passes it on to the inner one's calls)
                SymId inner = c->literal;
                for (int j = 0; j < c->nlits; j++)
                {
                    if (i < c->lit_base[j])
                    {
                        c->literal = c->lits[j];
                        SYM(c->lits[j])->flags |= SYM_F_CAPTURES;
                        note_capture(c, t, &c->locals[i]);
                    }
                }
                c->literal = inner;
            }
            *type = c->locals[i].type;
            c->found_nonzero = c->locals[i].nonzero;
            c->found_call = c->locals[i].call;
            return NAME_LOCAL;
        }
    }
    for (uint32_t b = 0; binding && b < binding->n; b++)
    {
        if (SPEC_IS_VALUE(binding, b) == 1 && binding->names[b] == name)
        {
            *type = T_U64; // `N` of `xs: [N]T`: a number the specialization was made for
            return NAME_BUILTIN;
        }
    }
    char first = TSTART(t)[0];
    if ((first == 't' && text_is(t, "true")) || (first == 'f' && text_is(t, "false")))
    {
        *type = T_BOOL;
        return NAME_BUILTIN;
    }
    if (first == 'n' && text_is(t, "nil"))
    {
        *type = T_NIL;
        return NAME_BUILTIN;
    }
    if (t->kind == TOK_WRITE)
    {
        return NAME_BUILTIN;
    }
    if ((*sym = scope_find_token(c->u->scope, t)))
    {
        return NAME_SYMBOL;
    }
    if (c->implicit_self && c->has_self && c->owner && (*sym = scope_find_token(self_scope(c), t)))
    {
        return NAME_MEMBER;
    }
    if ((*sym = module_domain_function(c->u, t)))
    {
        return NAME_SYMBOL; // a function of the domain's mod.modal
    }
    // the language's primitives (docs/std.md §2), after every declaration: a program's own wins
    if (text_is(t, "sizeof") || text_is(t, "alignof") || text_is(t, "offsetof") || text_is(t, "fieldsof") ||
        text_is(t, "load") ||
        text_is(t, "typeof") || text_is(t, "trap") || text_is(t, "panic") || type_is_int(prim_type(t)))
    {
        return NAME_BUILTIN;
    }
    return module_wildcard_provides(c->u, TSTART(t), t->len) ? NAME_WILDCARD : NAME_MISSING;
}

// The type a declaration has when it is named as a value.
static TypeId symbol_type(Check *c, SymId s)
{
    switch (SYM(s)->kind)
    {
    case SYM_METHOD:
        return type_make(T_FUNC, s);
    case SYM_STRUCT:
        return type_make(T_TYPE, s);
    case SYM_FIELD:
    case SYM_CONST:
        if (is_alias(s)) // a name for a struct is that struct's (`pair{ ... }`, `pair.new()`)
        {
            TypeId t = alias_type(s);
            return type_kind(t) == T_STRUCT ? type_make(T_TYPE, type_ref(t)) : T_NONE;
        }
        return value_type(c->u, s);
    case SYM_IMPORT: // `point := import("./geo").shapes.point`: what it names, when that is known
    {
        SymId target = module_binding_target(s);
        return target && SYM(target)->kind != SYM_IMPORT ? symbol_type(c, target) : T_EXTERN;
    }
    default:
        return T_EXTERN;
    }
}

// If some struct of this file has a member with this name, says how to reach it.
static void report_missing(Check *c, uint32_t tok, int is_call)
{
    const Token *t = TOK(c->u, tok);

    if (is_self_token(TSTART(t), (int)t->len))
    {
        diag_at(c->u, tok, "error", "`self` is used in a function that does not declare it");
        return;
    }
    for (SymId id = 1; id < cx.syms.size; id++)
    {
        const Symbol *s = SYM(id);
        int len, tlen;
        const char *name = symbol_name(id, &len);
        if (s->unit != c->u->id || !s->owner || (uint32_t)len != t->len ||
            memcmp(name, TSTART(t), t->len) != 0)
        {
            continue;
        }
        const char *type = symbol_name(s->owner, &tlen);
        if (s->owner == c->owner && c->has_self)
        {
            diag_at(c->u, tok, "error",
                    "'%.*s' is a member of '%.*s': write `self.%.*s` (or set `implicit_self := "
                    "true` in the domain's mod.modal)",
                    len, name, tlen, type, len, name);
        }
        else
        {
            diag_at(c->u, tok, "error",
                    "'%.*s' is a member of '%.*s', not a free name: reach it through a value, "
                    "`value.%.*s`",
                    len, name, tlen, type, len, name);
        }
        return;
    }
    diag_at(c->u, tok, "error",
            is_call ? "call to undeclared function '%.*s'" : "'%.*s' is not declared", t->len,
            TSTART(t));
}

// `print := import("std").io.print`: the one std function the compiler knows. It prints its
// arguments and returns nothing.
static int is_std_path(const Unit *u, SymId s, const char *member, const char *module)
{
    if (!s || SYM(s)->kind != SYM_IMPORT || NODE(u, SYM(s)->decl)->kind != AST_DEFINE)
    {
        return 0;
    }
    const char *const path[] = {member, module};
    NodeId id = NODE(u, SYM(s)->decl)->a;
    for (int i = 0; i < 2; i++)
    {
        const AstNode *n = NODE(u, id);
        const Token *t = TOK(u, n->tok);
        if (n->kind != AST_SELECTOR || t->len != strlen(path[i]) ||
            memcmp(TSTART(t), path[i], t->len) != 0)
        {
            return 0;
        }
        id = n->a;
    }
    const Token *arg = TOK(u, NODE(u, id)->tok);
    return NODE(u, id)->kind == AST_IMPORT &&
           ((arg->len == 3 && memcmp(TSTART(arg), "std", 3) == 0) ||
            (arg->len == 5 && memcmp(TSTART(arg), "\"std\"", 5) == 0));
}

int sema_std_member(const Unit *u, SymId s)
{
    return is_std_path(u, s, "print", "io")       ? STD_PRINT
           : is_std_path(u, s, "put", "sys")      ? STD_SYS_PUT
           : is_std_path(u, s, "call", "sys")     ? STD_SYS_CALL
                                                  : STD_NONE;
}


int sema_unsized_value(const Unit *u, NodeId id, uint64_t *bits, int *negative)
{
    const Unit *home;
    NodeId init;
    Exact v;
    if (!u->refs || !unsized_const(u->refs[id], &home, &init) || !exact_value(home, init, &v) ||
        v < -(Exact)0x8000000000000000ull || v > (Exact)UINT64_MAX)
    {
        return 0;
    }
    *negative = v < 0;
    *bits = (uint64_t)v;
    return 1;
}


// The exact value of an expression the checker can compute (`64 * 1024`): 1 if it fits 64 bits.
int sema_exact_value(const Unit *u, NodeId id, uint64_t *bits, int *negative)
{
    Exact v;
    if (!exact_value(u, id, &v) || v < -(Exact)0x8000000000000000ull || v > (Exact)UINT64_MAX)
    {
        return 0;
    }
    *negative = v < 0;
    *bits = (uint64_t)v;
    return 1;
}

int sema_site_text(const Unit *u, NodeId site, char *text, size_t cap)
{
    const Token *callee = TOK(u, NODE(u, site)->tok), *open = callee + 1;
    int line, col;
    source_pos(u->src, TSTART(callee), &line, &col);
    const char *from = TSTART(callee);
    const char *to = open->kind == TOK_LPAREN && open->match ? TSTART(TOK(u, open->match)) + 1 : from + callee->len;
    int k = snprintf(text, cap, "%s:%d:%d: %.*s", u->path, line, col, (int)(to - from), from);
    return k < 0 ? 0 : k >= (int)cap ? (int)cap - 1 : k;
}

int sema_primitive(const Unit *u, NodeId call)
{
    return NODE(u, call)->kind == AST_CALL ? NODE(u, call)->aux : PRIM_NONE;
}

static int is_type_query(int prim)
{
    return prim == PRIM_SIZEOF || prim == PRIM_ALIGNOF || prim == PRIM_OFFSETOF || prim == PRIM_FIELDSOF ||
           prim == PRIM_TYPEID;
}

int sema_sizeof(const Unit *u, NodeId call, uint64_t *out)
{
    int prim = sema_primitive(u, call);
    NodeId arg = NODE(u, call)->kind == AST_CALL ? NODE(u, call)->b : 0;
    if (!is_type_query(prim) || !arg || !u->types)
    {
        return 0;
    }
    if (prim == PRIM_OFFSETOF)
    {
        SymId field = u->refs ? u->refs[arg] : 0; // check_type_query put the field there
        if (!field || SYM(field)->kind != SYM_FIELD)
        {
            return 0;
        }
        *out = field_offset_of(field);
        return 1;
    }
    TypeId t = u->types[arg]; // what it asks about (check_type_query put it there)
    if (type_kind(t) == T_TYPE)
    {
        t = type_make(T_STRUCT, type_ref(t));
    }
    if (t == T_NONE || t == T_EXTERN || t == T_INT_LIT)
    {
        return 0;
    }
    if (prim == PRIM_TYPEID)
    {
        return 0; // a `type` value, not a number (sema_typeof_desc)
    }
    if (prim == PRIM_FIELDSOF)
    {
        uint64_t n = 0;
        if (type_kind(t) == T_STRUCT)
        {
            SymId s = type_ref(t);
            const Unit *home = &cx.units[SYM(s)->unit];
            for (NodeId m = NODE(home, SYM(s)->decl)->a; m; m = NEXT(home, m))
            {
                n += NODE(home, m)->kind == AST_FIELD_DECL;
            }
        }
        *out = n;
        return 1;
    }
    Layout l = type_layout(t);
    if (!l.size)
    {
        return 0;
    }
    *out = prim == PRIM_ALIGNOF ? l.align : l.size;
    return 1;
}

// `sizeof(u32)`, `alignof(header)`, `fieldsof(p)`, `typeof(point)`, `offsetof(point.y)`: what is
// asked about is a type or a value (its type), or for offsetof a field named through its
// struct. The result is an unsized constant: nothing is left for run time, and no name is.
static TypeId check_type_query(Check *c, NodeId id, uint32_t at, int prim)
{
    static const char *const names[] = {[PRIM_SIZEOF] = "sizeof", [PRIM_ALIGNOF] = "alignof",
                                        [PRIM_OFFSETOF] = "offsetof", [PRIM_FIELDSOF] = "fieldsof",
                                        [PRIM_TYPEID] = "typeof"};
    Unit *u = c->u;
    NodeId arg = NODE(u, id)->b;
    const char *what = names[prim];
    if (!arg || NEXT(u, arg))
    {
        diag_at(u, at, "error", prim == PRIM_OFFSETOF ? "offsetof takes one field: `offsetof(T.field)`"
                                                      : "%s takes one type or value: `%s(T)`",
                what, what);
        for (NodeId a = arg; a; a = NEXT(u, a))
        {
            check_expr(c, a);
        }
        return T_NONE;
    }
    const AstNode *a = NODE(u, arg);
    if (prim == PRIM_OFFSETOF)
    {
        SymId s = a->kind == AST_SELECTOR ? struct_of(check_expr(c, a->a)) : 0;
        SymId field = s ? field_named(s, TOK(u, a->tok)) : 0;
        if (!field)
        {
            diag_at(u, a->tok, "error", "offsetof takes a field of a struct: `offsetof(T.field)`");
            return T_NONE;
        }
        u->refs[arg] = field;
        set_type(c, arg, value_type(u, field));
        return T_INT_LIT;
    }
    TypeId t = a->kind == AST_IDENT ? prim_type(TOK(u, a->tok)) : T_NONE;
    for (uint32_t b = 0; binding && a->kind == AST_IDENT && t == T_NONE && b < binding->n; b++)
    {
        if (!SPEC_IS_VALUE(binding, b) && binding->names[b] == token_name(TOK(u, a->tok)))
        {
            t = binding->types[b]; // `fieldsof(T)` in a specialization: the type T was given
        }
    }
    if (t == T_NONE)
    {
        t = check_type_name(c, arg);
        t = a->kind == AST_IDENT && is_alias(u->refs[arg]) ? alias_type(u->refs[arg]) : t; // `sizeof(text)`
    }
    set_type(c, arg, t);
    uint64_t v;
    if (t == T_NONE)
    {
        return T_NONE;
    }
    if (prim == PRIM_TYPEID)
    {
        SymId st = sema_std_type();
        if (!st)
        {
            diag_at(u, at, "error", "typeof gives std's type: bind it first, `type := import(\"std\").type`");
            return T_NONE;
        }
        if (t == T_INT_LIT)
        {
            diag_at(u, a->tok, "error", "typeof: an unsized constant has no type yet: give it one (`u8 x = 3`)");
            return T_NONE;
        }
        return type_make(T_STRUCT, st); // read from a's descriptor at run time when a is an *any
    }
    if (!sema_sizeof(u, id, &v))
    {
        char name[64];
        diag_at(u, a->tok, "error",
                t == T_INT_LIT ? "%s: an unsized constant has no type yet: give it one (`u8 x = 3`)"
                               : "%s: %s has no layout in memory",
                what, type_str(t, name, sizeof(name)));
        return T_NONE;
    }
    return T_INT_LIT;
}


// A type written as a value known while compiling (`T.at(i).of`: std's type, or a reference to
// one): the type it stands for, or T_NONE.
static TypeId sema_load_type(Check *c, NodeId e)
{
    Unit *u = c->u;
    TypeId vt = u->types[e];
    SymId st = sema_std_type();
    if (!st || !(vt == type_make(T_STRUCT, st) || vt == type_make(T_PTR, type_make(T_STRUCT, st))))
    {
        return T_NONE;
    }
    TypeId t;
    return comptime_type_value(u, e, &t) ? t : T_NONE;
}

// `load(T, p, offset)`: the T at p + offset bytes, the one primitive that reads memory as a type
// (std's reflection is written over it). T is known while compiling: a type's name, or a type a
// specialization was made for. The offset may be known when the program runs.
static TypeId check_load(Check *c, NodeId id, uint32_t at)
{
    Unit *u = c->u;
    NodeId tn = NODE(u, id)->b, p = tn ? NEXT(u, tn) : 0, off = p ? NEXT(u, p) : 0;
    if (!tn || !p || !off || NEXT(u, off))
    {
        diag_at(u, at, "error", "load takes a type, a reference and a byte offset: `load(T, p, offset)`");
        for (NodeId a = tn; a; a = NEXT(u, a))
        {
            check_expr(c, a);
        }
        return T_NONE;
    }
    check_expr(c, tn); // (a struct's name resolves here)
    TypeId t = sema_named_type(u, tn);
    if (t == T_NONE)
    {
        t = sema_load_type(c, tn);
    }
    if (t == T_NONE)
    {
        diag_at(u, NODE(u, tn)->tok, "error", "load's type is known while compiling: a type's name (`u32`, `point`)");
        check_expr(c, p);
        check_expr(c, off);
        return T_NONE;
    }
    set_type(c, tn, t);
    TypeId pt = check_expr(c, p);
    if (type_kind(pt) != T_PTR)
    {
        char name[64];
        diag_at(u, NODE(u, p)->tok, "error", "load reads through a reference, not %s",
                type_str(pt, name, sizeof(name)));
        return T_NONE;
    }
    TypeId ot = check_expr(c, off);
    if (!type_is_int(ot) && ot != T_NONE)
    {
        diag_at(u, NODE(u, off)->tok, "error", "load's offset is a number of bytes");
    }
    uint64_t k;
    if (ot != T_NONE && !known_value(u, off, &k) && c->fn && spec_of(c->fn) && nknown < KNOWN_MAX &&
        comptime_value_u64(u, off, &k)) // `T.at(i).offset` in a specialization: a constant
    {
        known[nknown].fn = c->fn;
        known[nknown].node = off;
        known[nknown++].value = k;
    }
    return t;
}

// `u8(x)`: an integer (or bool) converted to the type named, wrapping as a C cast does.
static TypeId check_convert(Check *c, NodeId id, uint32_t at, TypeId to)
{
    Unit *u = c->u;
    NodeId arg = NODE(u, id)->b;
    char name[64];
    if (!arg || NEXT(u, arg))
    {
        diag_at(u, at, "error", "a conversion takes one value: `%s(x)`", type_str(to, name, sizeof(name)));
        for (NodeId a = arg; a; a = NEXT(u, a))
        {
            check_expr(c, a);
        }
        return to;
    }
    TypeId t = check_expr(c, arg);
    if (!type_is_int(t) && t != T_BOOL && t != T_NONE && t != T_EXTERN)
    {
        char got[64];
        diag_at(u, NODE(u, arg)->tok, "error", "%s(x) converts an integer, but this is %s",
                type_str(to, name, sizeof(name)), type_str(t, got, sizeof(got)));
    }
    return to;
}

// `trap(a, b, ...)`: strings to the error output, after the program's own output, then stop.
static TypeId check_trap(Check *c, NodeId id, uint32_t at)
{
    Unit *u = c->u;
    {
        int al = 0;
        const char *an = c->fn ? symbol_name(c->fn, &al) : "";
        note_panic(c, al == 6 && memcmp(an, "assert", 6) == 0 && strstr(cx.units[SYM(c->fn)->unit].path, "std/")
                          ? PANIC_ASSERT
                          : PANIC_RAISED);
    }
    if (!NODE(u, id)->b)
    {
        diag_at(u, at, "error", "trap takes the message to stop with: `trap(\"why\")`");
    }
    for (NodeId a = NODE(u, id)->b; a; a = NEXT(u, a))
    {
        TypeId t = check_expr(c, a);
        if (t != T_STR && t != T_NONE && t != T_EXTERN)
        {
            char got[64];
            diag_at(u, NODE(u, a)->tok, "error", "trap writes strings ([]u8), but this is %s",
                    type_str(t, got, sizeof(got)));
        }
    }
    return T_VOID;
}

int sema_is_std_print(const Unit *u, SymId s)
{
    return sema_std_member(u, s) == STD_PRINT;
}

// ---- invocations -----------------------------------------------------------------------------

// How many parameters a definition takes (after `self`), read in its own file.
static int arity_of(SymId fn)
{
    const Unit *home = &cx.units[SYM(fn)->unit];
    return count_list(home, fn_params(home, fn));
}

// Picks the definition whose parameter count matches (any one, for an overload set).
// Returns 0 after reporting when none does.
static SymId select_overload(Check *c, uint32_t at, SymId first, int argc)
{
    for (SymId s = first; s; s = SYM(s)->next_overload)
    {
        int arity = arity_of(s), contexts = count_contexts(c->u, s);
        if (arity == argc || (contexts && arity - contexts == argc))
        {
            return s;
        }
    }

    // None fits: only now is the list of accepted counts written out.
    char accepted[96];
    size_t len = 0;
    int defs = 0;
    accepted[0] = '\0';
    for (SymId s = first; s; s = SYM(s)->next_overload)
    {
        int arity = arity_of(s);
        if (len < sizeof(accepted) - 8)
        {
            len += (size_t)snprintf(accepted + len, sizeof(accepted) - len, "%s%d",
                                    defs ? " or " : "", arity);
        }
        defs++;
    }

    int nlen, line, col;
    const char *name = symbol_name(first, &nlen);
    const Unit *home = &cx.units[SYM(first)->unit]; // where it is declared
    source_pos(home->src, TSTART(TOK(home, SYM(first)->tok)), &line, &col);
    diag_at(c->u, at, "error", "'%.*s' takes %s argument%s, but %d %s given (declared at %s:%d)",
            nlen, name, accepted, (defs == 1 && accepted[0] == '1' && !accepted[1]) ? "" : "s",
            argc, argc == 1 ? "is" : "are", home->path, line);
    return 0;
}

// Types the arguments and, when the definition is known, checks each against its parameter.
static int is_zero_literal(const Unit *u, NodeId e);
static void mv_take(Check *c, NodeId e, uint32_t to, int how);
static void check_args(Check *c, NodeId args, SymId fn)
{
    Unit *u = c->u;
    Unit *home = fn ? &cx.units[SYM(fn)->unit] : u; // where the parameters are declared
    NodeId param = fn ? fn_params(u, fn) : 0;
    int index = 1;

    int pretyped = c->pretyped;
    c->pretyped = 0;
    for (NodeId a = args; a; a = NEXT(u, a), index++)
    {
        if (!pretyped && param && is_zero_literal(u, a)) // `sum({})`: the parameter's zero value
        {
            const Spec *before = bind_for(fn);
            c->expect = param_type(&cx.units[SYM(fn)->unit], param, SYM(fn)->owner, 0);
            binding = before;
        }
        TypeId into = T_NONE; // the union the function takes here, given one of its sides
        if (cx.unions && param)
        {
            const Spec *was = bind_for(fn);
            into = param_type(&cx.units[SYM(fn)->unit], param, SYM(fn)->owner, 0);
            binding = was;
            into = union_type(into) ? into : T_NONE;
            c->expect = into != T_NONE && !pretyped ? into : c->expect;
        }
        if (NODE(u, a)->kind == AST_IDENT && param && sema_std_type()) // `describe(text)`
        {
            const Spec *was = bind_for(fn);
            c->types_too = param_type(&cx.units[SYM(fn)->unit], param, SYM(fn)->owner, 0) ==
                           type_make(T_STRUCT, sema_std_type());
            binding = was;
        }
        TypeId at = pretyped ? u->types[a] : check_expr(c, a);
        c->types_too = 0;
        if (pretyped && into != T_NONE && at != into && at != T_NONE && at != T_VOID && at != T_EXTERN)
        {
            at = set_type(c, a, give_side(c, a, at, into));
        }
        if (at == T_VOID)
        {
            diag_at(u, NODE(u, a)->tok, "error", "argument %d has no value", index);
        }
        if (at >= T__PRIM_COUNT && type_kind(at) == T_STRUCT)
        {
            note_frame(c, at); // given by value: a copy
        }
        if (!param)
        {
            continue;
        }
        const Spec *old_binding = bind_for(fn);
        TypeId pt = param_type(&cx.units[SYM(fn)->unit], param, SYM(fn)->owner, 0);
        binding = old_binding;
        TypeId named = sema_named_type(u, a);
        if (named != T_NONE && sema_std_type() && pt == type_make(T_STRUCT, sema_std_type()))
        {
            // `describe(point)`, `describe(u32)`: a type where std's type is taken is its
            // descriptor, a value the compiler makes (as typeof(point) is)
            set_type(c, a, pt);
            param = NEXT(home, param);
            continue;
        }
        if (fits(at, pt) && (type_kind(pt) == T_STRUCT || type_kind(pt) == T_ARRAY))
        {
            mv_take(c, a, fn, MV_ARG); // by value: an owner moves to the parameter
        }
        if (fits(at, pt) && !check_bounds(c, a, pt))
        {
            param = NEXT(home, param);
            continue;
        }
        if (!fits(at, pt))
        {
            char got[64], want[64];
            int nlen;
            const char *name = symbol_name(fn, &nlen);
            const Token *pn = TOK(home, NODE(home, param)->tok);
            if (NODE(home, param)->flags & AST_F_PATTERN) // a pattern has no name: say the type
            {
                diag_at(u, NODE(u, a)->tok, "error", "argument %d of '%.*s' is %s, but it takes %s", index, nlen,
                        name, type_str(at, got, sizeof(got)), type_str(pt, want, sizeof(want)));
                param = NEXT(home, param);
                continue;
            }
            char text[128], hint[192], what[160];
            int named = value_text(u, a, text, sizeof(text));
            reference_hint(at, pt, named ? text : "", hint, sizeof(hint));
            if (named)
            {
                snprintf(what, sizeof(what), "argument %d of '%.*s', ", index, nlen, name);
                diag_at(u, NODE(u, a)->tok, "error", "`%s` should be %s, but it is %s%s (%sparameter '%.*s')", text,
                        type_str(pt, want, sizeof(want)), type_str(at, got, sizeof(got)), hint, what, pn->len,
                        TSTART(pn));
            }
            else
            {
                diag_at(u, NODE(u, a)->tok, "error", "argument %d of '%.*s' should be %s, but it is %s%s (parameter '%.*s')",
                        index, nlen, name, type_str(pt, want, sizeof(want)), type_str(at, got, sizeof(got)), hint,
                        pn->len, TSTART(pn));
            }
        }
        param = NEXT(home, param);
    }
}

// Calls `first` (a function or an overload set) with the arguments of call node `id`.
static void side_tables(Unit *u, NodeId from);

// A call that leaves its context arguments out gets them here: each is the caller's own value
// of that name (a local or a parameter), as a plain name, so every backend sees a full call.
// The whole argument list is laid out again as consecutive nodes (the old ones are left inert).
static void fill_contexts(Check *c, NodeId id, SymId fn, uint32_t at)
{
    Unit *u = c->u;
    const Unit *home = &cx.units[SYM(fn)->unit];
    NodeId explicit_arg = NODE(u, id)->b;
    AstNode args[256];
    int n = 0;
    for (NodeId p = fn_params(home, fn); p && n < 256; p = NEXT(home, p))
    {
        if (!(NODE(home, p)->flags & AST_F_CONTEXT))
        {
            if (explicit_arg)
            {
                NodeId next = NEXT(u, explicit_arg);
                args[n++] = *NODE(u, explicit_arg);
                NODE(u, explicit_arg)->kind = AST_NONE;
                explicit_arg = next;
            }
            continue;
        }
        const Token *name = TOK(home, NODE(home, p)->tok);
        NameId want = token_name(name);
        int li = local_find(c, want);
        const Local *found = li >= 0 ? &c->locals[li] : NULL;
        if (!found && text_is(name, "site") && resolve_type((Unit *)home, NODE(home, p)->a, 0, 0) == T_STR)
        {
            args[n++] = (AstNode){.kind = AST_SITE, .tok = at}; // the compiler knows where this call is
            continue;
        }
        if (!found)
        {
            int nlen;
            const char *fname = symbol_name(fn, &nlen);
            diag_at(u, at, "error",
                    "'%.*s' needs a context '%.*s': declare `%.*s := ...` here, take "
                    "`%.*s: %.*s` as a parameter, or pass one",
                    nlen, fname, name->len, TSTART(name), name->len, TSTART(name), name->len,
                    TSTART(name), name->len, TSTART(name));
            return;
        }
        args[n++] = (AstNode){.kind = AST_IDENT, .tok = found->tok};
    }
    NodeId first = (NodeId)u->nodes.size;
    for (int i = 0; i < n; i++)
    {
        args[i].flags = (uint8_t)((args[i].flags & ~AST_F_LAST) | (i + 1 == n ? AST_F_LAST : 0));
        node_append(u, args[i]);
    }
    NODE(u, id)->b = n ? first : 0;
    side_tables(u, first); // the new nodes get their entries
}

// ---- output: print and write go to the `out` in scope --------------------------------------------
//
// The runtime is made of context parameters. A program may declare its own output: a struct
// named `out` with `put(self: out, b: u8)`. print and write then send every byte, in order, to
// the `out` in scope (a local, or the context parameter `out: out`, which every call fills in
// from its caller); a file that declares an `out` and prints where none is in scope is told so.
// Without one, bytes go to the target's system output, if it has one (TCAP_SYSOUT): on a board
// without, `out.put` is the way out (a UART). The call is rewritten with that `out` as its first
// argument and marked AST_F_SINK, and its ref is the `put` method: a backend sees an ordinary
// value and an ordinary method call.

// The `put(self: out, b: u8)` of type t (a struct `out` or a reference to one), or 0.
static SymId out_put_method(TypeId t)
{
    TypeId s = type_kind(t) == T_PTR ? type_ref(t) : t;
    if (type_kind(s) != T_STRUCT)
    {
        return 0;
    }
    SymId st = type_ref(s);
    int len;
    const char *name = symbol_name(st, &len);
    if (len != 3 || memcmp(name, "out", 3) != 0)
    {
        return 0;
    }
    for (SymId m = scope_find(scope_at(SYM(st)->scope_ref), "put", 3); m;
         m = SYM(m)->kind == SYM_METHOD ? SYM(m)->next_overload : 0)
    {
        if (SYM(m)->kind == SYM_METHOD && arity_of(m) == 1)
        {
            return m;
        }
    }
    return 0;
}

static void route_output(Check *c, NodeId id, uint32_t at)
{
    Unit *u = c->u;
    note_effect(c, FX_OUTPUT, at);
    NameId want = name_intern("out", 3);
    int li = local_find(c, want);
    const Local *found = li >= 0 ? &c->locals[li] : NULL;
    SymId declared = scope_find(u->scope, "out", 3);
    int file_has_out = declared && SYM(declared)->kind == SYM_STRUCT;
    if (!found)
    {
        if (file_has_out)
        {
            diag_at(u, at, "error",
                    "this file declares its own `out`, and output goes to the `out` in scope: "
                    "there is none here. Take the context parameter `out: out`, or declare "
                    "`out := out.new()`");
        }
        else if (!(target_get()->caps & TCAP_SYSOUT))
        {
            diag_at(u, at, "error",
                    "target %s has no system output: declare `out: struct` with "
                    "`put(self: out, b: u8)` and print through it",
                    target_get()->name);
        }
        return;
    }
    SymId put = out_put_method(found->type);
    if (!put)
    {
        TypeId s = type_kind(found->type) == T_PTR ? type_ref(found->type) : found->type;
        if (file_has_out && type_kind(s) == T_STRUCT && type_ref(s) == declared)
        {
            diag_at(u, at, "error", "`out` needs a method `put(self: out, b: u8)` to be printed to");
        }
        return; // a local that happens to be called `out`: the system output
    }
    // [out, args...], laid out again as consecutive nodes (the old ones are left inert)
    AstNode args[257];
    int n = 0;
    args[n++] = (AstNode){.kind = AST_IDENT, .tok = found->tok};
    for (NodeId a = NODE(u, id)->b; a && n < 257;)
    {
        NodeId next = NEXT(u, a);
        args[n++] = *NODE(u, a);
        NODE(u, a)->kind = AST_NONE;
        a = next;
    }
    NodeId first = (NodeId)u->nodes.size;
    for (int i = 0; i < n; i++)
    {
        args[i].flags = (uint8_t)((args[i].flags & ~AST_F_LAST) | (i + 1 == n ? AST_F_LAST : 0));
        node_append(u, args[i]);
    }
    NODE(u, id)->b = first;
    NODE(u, id)->flags |= AST_F_SINK;
    side_tables(u, first);
    u->refs[id] = put;
}

// put(b): one byte, a u8, to the system output.
static void check_sys_put(Check *c, NodeId id, uint32_t at)
{
    Unit *u = c->u;
    note_effect(c, FX_OUTPUT, at);
    NodeId args = NODE(u, id)->b;
    if (!(target_get()->caps & TCAP_SYSOUT))
    {
        diag_at(u, at, "error", "target %s has no system output for std.sys.put",
                target_get()->name);
    }
    if (!args || NEXT(u, args))
    {
        diag_at(u, at, "error", "std.sys.put takes one byte: put(b: u8)");
        check_args(c, args, 0);
        return;
    }
    TypeId t = check_expr(c, args);
    if (!fits(t, T_U8))
    {
        char buf[64];
        diag_at(u, NODE(u, args)->tok, "error", "std.sys.put takes a u8, not %s",
                type_str(t, buf, sizeof(buf)));
        return;
    }
    check_bounds(c, args, T_U8);
}

static int same_group(SymId a, SymId b);
static void pw_sys_args(Check *c, NodeId args, uint32_t at);

// `call := import("std").sys.call`, `call(n, a, ...)`: Linux's system call n with up to six
// arguments, each a number, a reference (`&buf`: its address) or a []u8 (the address of its
// bytes). Its value is what the system gives back, an i64: a negative one is -errno. It is the
// system's door, unchecked (the system reads and writes at the addresses it is given): std
// wraps it in functions that are checked.
static void check_sys_call(Check *c, NodeId id, uint32_t at)
{
    Unit *u = c->u;
    note_effect(c, FX_SYSTEM, at);
    NodeId args = NODE(u, id)->b;
    // (with no --target, the C backend builds for this machine: its own compiler says)
    if (target_get()->os == TOS_NONE || (opt.target_given && target_get()->os != TOS_LINUX))
    {
        diag_at(u, at, "error", "std.sys.call makes a Linux system call, and the target is %s: %s",
                target_get()->name,
                target_get()->os == TOS_NONE ? "bare metal has no system" : "macOS keeps its system-call numbers private");
    }
    int n = 0;
    for (NodeId a = args; a; a = NEXT(u, a))
    {
        n++;
    }
    if (n < 1 || n > 7)
    {
        diag_at(u, at, "error", "std.sys.call takes the call's number and up to six arguments: call(n, a, b, ...)");
        check_args(c, args, 0);
        return;
    }
    for (NodeId a = args; a; a = NEXT(u, a))
    {
        TypeId t = check_expr(c, a);
        TypeKind k = type_kind(t);
        if (a == args ? !type_is_int(t) : !(type_is_int(t) || k == T_PTR || t == T_STR || t == T_BOOL))
        {
            char buf[64];
            diag_at(u, NODE(u, a)->tok, "error",
                    a == args ? "a system call's number is an integer, not %s"
                              : "a system call takes numbers, references (`&buf`) and []u8, not %s",
                    type_str(t, buf, sizeof(buf)));
        }
    }
    pw_sys_args(c, args, at);
}

// Do two definitions of the set take this many arguments, of other types? Then the argument
// types choose (docs/std.md §7): the first definition, in the order written, that every argument
// fits, an unsized literal by its value too (`write(300)` skips `u8 write` for `u64 write`).
static int typed_overloads(SymId first, int argc)
{
    SymId seen = 0;
    for (SymId s = first; s; s = SYM(s)->kind == SYM_METHOD ? SYM(s)->next_overload : 0)
    {
        if (SYM(s)->kind != SYM_METHOD || arity_of(s) != argc)
        {
            continue;
        }
        if (!seen)
        {
            seen = s;
        }
        else if (!same_group(seen, s))
        {
            return 1;
        }
    }
    return 0;
}

static int group_head(SymId first, SymId s) // the first clause of its group: calls go to it
{
    for (SymId t = first; t && t != s; t = SYM(t)->next_overload)
    {
        if (SYM(t)->kind == SYM_METHOD && same_group(t, s))
        {
            return 0;
        }
    }
    return 1;
}

static void param_list_str(SymId fn, char *out, size_t cap) // "(u64, []u8)"
{
    const Unit *home = &cx.units[SYM(fn)->unit];
    size_t len = (size_t)snprintf(out, cap, "(");
    for (NodeId p = fn_params(home, fn); p && len < cap; p = NEXT(home, p))
    {
        char t[64];
        type_str(param_type((Unit *)home, p, SYM(fn)->owner, 0), t, sizeof(t));
        len += (size_t)snprintf(out + len, cap - len, "%s%s", p == fn_params(home, fn) ? "" : ", ", t);
    }
    if (len < cap)
    {
        snprintf(out + len, cap - len, ")");
    }
}

static SymId select_by_types(Check *c, uint32_t at, NodeId args, SymId first, int argc)
{
    Unit *u = c->u;
    for (NodeId a = args; a; a = NEXT(u, a))
    {
        check_expr(c, a);
    }
    c->pretyped = 1;
    for (SymId s = first; s; s = SYM(s)->next_overload)
    {
        if (SYM(s)->kind != SYM_METHOD || arity_of(s) != argc || !group_head(first, s))
        {
            continue;
        }
        const Unit *home = &cx.units[SYM(s)->unit];
        int ok = 1;
        NodeId p = fn_params(home, s);
        for (NodeId a = args; a && p && ok; a = NEXT(u, a), p = NEXT(home, p))
        {
            TypeId pt = param_type((Unit *)home, p, SYM(s)->owner, 0);
            ok = fits(u->types[a], pt) && in_bounds(u, a, pt);
        }
        if (ok)
        {
            return s;
        }
    }
    char got[160], takes[400];
    size_t len = (size_t)snprintf(got, sizeof(got), "(");
    for (NodeId a = args; a && len < sizeof(got); a = NEXT(u, a))
    {
        char t[64];
        len += (size_t)snprintf(got + len, sizeof(got) - len, "%s%s", a == args ? "" : ", ",
                                type_str(u->types[a], t, sizeof(t)));
    }
    if (len < sizeof(got))
    {
        snprintf(got + len, sizeof(got) - len, ")");
    }
    len = 0;
    takes[0] = 0;
    for (SymId s = first; s && len < sizeof(takes); s = SYM(s)->next_overload)
    {
        if (SYM(s)->kind == SYM_METHOD && arity_of(s) == argc && group_head(first, s))
        {
            char one[160];
            param_list_str(s, one, sizeof(one));
            len += (size_t)snprintf(takes + len, sizeof(takes) - len, "%s%s", len ? ", " : "", one);
        }
    }
    int nlen;
    const char *name = symbol_name(first, &nlen);
    diag_at(u, at, "error", "no definition of '%.*s' takes %s: it takes %s", nlen, name, got, takes);
    c->pretyped = 0;
    return 0;
}

// Does this type (a node of u) name `name` anywhere (`T`, `*T`, `[4]T`)?
static int type_names(const Unit *u, NodeId t, NameId name)
{
    while (t)
    {
        const AstNode *n = NODE(u, t);
        if (n->kind == AST_TYPE_UNION) // `: T, u64`
        {
            NodeId side = n->a;
            while (side && !type_names(u, side, name))
            {
                side = NEXT(u, side);
            }
            return side != 0;
        }
        if (n->kind == AST_TYPE_NAME)
        {
            return !n->aux && token_name(TOK(u, n->tok)) == name;
        }
        if (n->kind != AST_TYPE_PTR && n->kind != AST_TYPE_ARRAY && n->kind != AST_TYPE_SLICE)
        {
            return 0;
        }
        t = n->a;
    }
    return 0;
}

// Does an expression (a type written as a value) name `name`?
static int expr_names(const Unit *u, NodeId id, NameId name, int list, int depth)
{
    for (; id && depth < 128; id = list ? NEXT(u, id) : 0)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_IDENT && token_name(TOK(u, n->tok)) == name)
        {
            return 1;
        }
        uint8_t mask = n->kind < AST__COUNT ? ast_child_mask[n->kind] : 0;
        if (((mask & 1) && n->a && expr_names(u, n->a, name, 1, depth + 1)) ||
            ((mask & 2) && n->b && expr_names(u, n->b, name, 1, depth + 1)))
        {
            return 1;
        }
    }
    return 0;
}

// The types fn's signature writes as values (AST_TYPE_EXPR nodes: of its parameters, its result),
// cap at most; out NULL: only counted.
static int sig_type_exprs(SymId fn, NodeId *out, int cap)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    NodeId decl = SYM(fn)->decl;
    NodeId node = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    int k = 0;
    NodeId ret = fn_ret_node(u, node);
    for (NodeId t = ret; t && k < cap; t = NODE(u, t)->kind == AST_TYPE_PTR ? NODE(u, t)->a : 0)
    {
        if (NODE(u, t)->kind == AST_TYPE_EXPR)
        {
            if (out)
            {
                out[k] = t;
            }
            k++;
        }
    }
    for (NodeId p = fn_params(u, fn); p && k < cap; p = NEXT(u, p))
    {
        for (NodeId t = NODE(u, p)->a; t && k < cap; t = NODE(u, t)->kind == AST_TYPE_PTR ? NODE(u, t)->a : 0)
        {
            if (NODE(u, t)->kind == AST_TYPE_EXPR)
            {
                if (out)
                {
                    out[k] = t;
                }
                k++;
            }
        }
    }
    return k;
}

// Every type fn's signature writes as a value, in an array of the caller's (to free); its count.
static int sig_type_exprs_all(SymId fn, NodeId **out)
{
    int n = sig_type_exprs(fn, NULL, 1 << 30);
    *out = n ? (NodeId *)grow_or_die(NULL, (size_t)n * sizeof(NodeId)) : NULL;
    return n ? sig_type_exprs(fn, *out, n) : 0;
}

static int sig_exprs_name(SymId fn, NameId name)
{
    NodeId *te;
    int n = sig_type_exprs_all(fn, &te);
    const Unit *u = &cx.units[SYM(fn)->unit];
    int hit = 0;
    for (int i = 0; i < n && !hit; i++)
    {
        hit = expr_names(u, NODE(u, te[i])->a, name, 0, 0);
    }
    free(te);
    return hit;
}

// The parameters of fn that its signature takes as types (index into its parameter list, after
// self), and their names. 0: fn is not made once per type.
// A type variable (context.md §67): a module-level `T: type` with no value (std/type.modal has
// `T`), seen through an import too. A parameter typed by one makes its function generic, and the
// call reads the type from the argument in that place: `map(xs: []T, ...)` with `[3]u16` is u16.
static int type_variable(const Unit *u, NameId name, SymId owner)
{
    SymId s = scope_lookup_name(owner ? struct_scope(owner) : u->scope, name);
    for (int hops = 0; s && SYM(s)->kind == SYM_IMPORT && hops < 16; hops++)
    {
        s = module_binding_target(s); // (std's mod.modal binds it in turn)
    }
    if (!s || (SYM(s)->kind != SYM_CONST && SYM(s)->kind != SYM_FIELD) || SYM(s)->owner || (SYM(s)->flags & SYM_F_MUT) || !SYM(s)->decl)
    {
        return 0;
    }
    const Unit *home = &cx.units[SYM(s)->unit];
    const AstNode *d = NODE(home, SYM(s)->decl);
    if (d->kind != AST_FIELD_DECL || d->b || !d->a)
    {
        return 0;
    }
    const AstNode *t = NODE(home, d->a);
    return t->kind == AST_TYPE_NAME && !t->aux && text_is(TOK(home, t->tok), "type");
}

int sema_is_type_variable(SymId s)
{
    if (!s || !SYM(s)->decl || SYM(s)->owner)
    {
        return 0;
    }
    const Unit *u = &cx.units[SYM(s)->unit];
    return type_variable(u, token_name(TOK(u, SYM(s)->tok)), 0);
}

// The type variables a type node names, added to names[k..] once each; the new count.
static int type_vars_in(const Unit *u, NodeId t, SymId owner, Bound *b, int k, int depth)
{
    for (; t && depth < 32; depth++)
    {
        const AstNode *n = NODE(u, t);
        if (n->kind == AST_TYPE_FUNC)
        {
            for (NodeId q = n->a; q; q = NEXT(u, q))
            {
                k = type_vars_in(u, q, owner, b, k, depth + 1);
            }
            t = n->b;
            continue;
        }
        if (n->kind == AST_TYPE_APPLY || n->kind == AST_TYPE_UNION) // `vec(T)`, `: T, u64`
        {
            for (NodeId q = n->a; q; q = NEXT(u, q))
            {
                k = type_vars_in(u, q, owner, b, k, depth + 1);
            }
            return k;
        }
        if (n->kind == AST_TYPE_NAME)
        {
            NameId name = n->aux ? 0 : token_name(TOK(u, n->tok));
            int seen = 0;
            for (int j = 0; j < k && !seen; j++)
            {
                seen = b->names[j] == name;
            }
            if (name && !seen && prim_type(TOK(u, n->tok)) == T_NONE && type_variable(u, name, owner))
            {
                bound_room(b, k + 1);
                b->names[k++] = name;
            }
            return k;
        }
        if (n->kind != AST_TYPE_PTR && n->kind != AST_TYPE_ARRAY && n->kind != AST_TYPE_SLICE)
        {
            return k;
        }
        t = n->a;
    }
    return k;
}

// The type type variable `name` has in `at`, read where the parameter's type node `t` names it
// (`[]T` against `[3]u16`: u16), or T_NONE.
static TypeId infer_type_var(const Unit *u, NodeId t, TypeId at, NameId name)
{
    for (int depth = 0; t && at != T_NONE && depth < 32; depth++)
    {
        const AstNode *n = NODE(u, t);
        if (n->kind == AST_TYPE_NAME)
        {
            return !n->aux && token_name(TOK(u, n->tok)) == name ? at : T_NONE;
        }
        if (n->kind == AST_TYPE_APPLY) // `vec(T)` given a `vec(u8)`: T is what that struct was made with
        {
            const TypeId *made;
            uint32_t nm = 0;
            SymId fn = type_kind(at) == T_STRUCT ? module_type_fn_of(type_ref(at), &made, &nm) : 0;
            const Token *ft = fn ? TOK(&cx.units[SYM(fn)->unit], SYM(fn)->tok) : NULL;
            const Token *nt = TOK(u, n->tok);
            if (!fn || ft->len != nt->len || memcmp(TSTART(ft), TSTART(nt), nt->len) != 0)
            {
                return T_NONE;
            }
            uint32_t i = 0;
            for (NodeId q = n->a; q && i < nm; q = NEXT(u, q), i++)
            {
                TypeId r = infer_type_var(u, q, made[i], name);
                if (r != T_NONE)
                {
                    return r;
                }
            }
            return T_NONE;
        }
        if (n->kind == AST_TYPE_PTR && type_kind(at) == T_PTR)
        {
            at = type_ref(at);
        }
        else if ((n->kind == AST_TYPE_SLICE || n->kind == AST_TYPE_ARRAY) && type_kind(at) == T_ARRAY)
        {
            at = type_ref(at);
        }
        else if (n->kind == AST_TYPE_SLICE && n->aux == 1 && type_is_slice(at))
        {
            at = type_ref(at); // `[..]T` given a `[..]u32`
        }
        else if (n->kind == AST_TYPE_SLICE && n->aux == 1 && type_kind(at) == T_PTR && type_kind(type_ref(at)) == T_ARRAY)
        {
            at = type_ref(type_ref(at)); // `[..]T` given `&xs`
        }
        else if (n->kind == AST_TYPE_PTR && NODE(u, n->a)->kind == AST_TYPE_SLICE && type_kind(at) == T_ARRAY)
        {
            at = type_ref(at); // `out: *[]U` given `&out`: (a reference to) the array
            t = NODE(u, n->a)->a;
            continue;
        }
        else
        {
            return T_NONE;
        }
        t = n->a;
    }
    return T_NONE;
}

static int type_params(SymId fn, Bound *b)
{
    SymId st = sema_std_type();
    if (!st || SYM(fn)->kind != SYM_METHOD || spec_of(fn))
    {
        return 0;
    }
    Unit *u = &cx.units[SYM(fn)->unit];
    TypeId std_type = type_make(T_STRUCT, st);
    NodeId decl = SYM(fn)->decl;
    NodeId ret = fn_ret_node(u, NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl);
    int k = 0, i = 0;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p), i++)
    {
        const AstNode *pt = NODE(u, p)->a ? NODE(u, NODE(u, p)->a) : NULL;
        if (!pt || pt->kind != AST_TYPE_NAME || pt->aux || TOK(u, pt->tok)->len != 4 ||
            resolve_type(u, NODE(u, p)->a, SYM(fn)->owner, 0) != std_type)
        {
            continue; // (the name is read first: most parameters are not of std's type)
        }
        NameId name = token_name(TOK(u, NODE(u, p)->tok));
        int used = (ret && type_names(u, ret, name)) || sig_exprs_name(fn, name);
        for (NodeId q = fn_params(u, fn); q && !used; q = NEXT(u, q))
        {
            used = q != p && NODE(u, q)->a && type_names(u, NODE(u, q)->a, name);
        }
        if (used)
        {
            bound_room(b, k + 1);
            b->index[k] = i;
            b->names[k++] = name;
        }
    }
    // then the type variables its parameters name: no argument of their own (index -1), read
    // from the arguments at each call
    int before = k;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p))
    {
        k = NODE(u, p)->a ? type_vars_in(u, NODE(u, p)->a, SYM(fn)->owner, b, k, 0) : k;
    }
    bound_room(b, k);
    for (int j = before; j < k; j++)
    {
        b->index[j] = -1;
    }
    return k;
}

// The names of the functions whose signature makes them generic (a parameter of std's type, or a
// type written as a value): a body that names none of them gets no parameter known while
// compiling from them. Found once per set of loaded files.
static SymId *generic_names;
static uint32_t ngeneric_names, cgeneric_names;
static uint32_t generic_names_units = UINT32_MAX;
// Their names as a set (1 + an index in generic_names), so a body's text is read once: a memmem
// per generic per body was O(bodies x generics x body); 400 generics made 20,000 bodies 4x slower.
#define GENERIC_NAMES_BY_TEXT 16 // up to this many, each is searched for in the text
static uint32_t *generic_name_set;
static uint32_t generic_name_set_cap; // a power of two, at least twice ngeneric_names

static uint32_t name_text_hash(const char *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
    {
        h = (h ^ (uint8_t)p[i]) * 16777619u;
    }
    return h;
}

static int sig_generic(SymId fn)
{
    if (SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl)
    {
        return 0;
    }
    Unit *u = &cx.units[SYM(fn)->unit];
    NodeId te[1];
    if (sig_type_exprs(fn, te, 1))
    {
        return 1;
    }
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p))
    {
        const AstNode *pt = NODE(u, p)->a ? NODE(u, NODE(u, p)->a) : NULL;
        if (pt && pt->kind == AST_TYPE_NAME && !pt->aux && TOK(u, pt->tok)->len == 4 &&
            memcmp(TSTART(TOK(u, pt->tok)), "type", 4) == 0)
        {
            return 1;
        }
        if (pt && pt->kind == AST_TYPE_FUNC)
        {
            return 1; // a function given while compiling
        }
        if (length_name_node(u, p))
        {
            return 1; // `xs: [N]T`: a length given while compiling
        }
        Bound tv = {0};
        int named = pt && type_vars_in(u, NODE(u, p)->a, SYM(fn)->owner, &tv, 0, 0);
        bound_free(&tv);
        if (named)
        {
            return 1; // `a: T` of std's `T: type`: a type read from the argument
        }
    }
    return 0;
}

static int names_a_generic(const char *text, size_t len)
{
    if (generic_names_units != cx.nunits)
    {
        generic_names_units = cx.nunits;
        ngeneric_names = 0;
        for (SymId s = 1; s < cx.syms.size; s++)
        {
            if (SYM(s)->kind == SYM_METHOD && SYM(s)->decl && !(SYM(s)->flags & SYM_F_LITERAL) && sig_generic(s))
            {
                if (ngeneric_names == cgeneric_names)
                {
                    cgeneric_names = cgeneric_names ? cgeneric_names * 2 : 32;
                    generic_names = realloc(generic_names, cgeneric_names * sizeof(SymId));
                }
                generic_names[ngeneric_names++] = s;
            }
        }
        uint32_t cap = 64;
        while (cap < 2 * ngeneric_names)
        {
            cap *= 2;
        }
        if (cap > generic_name_set_cap)
        {
            generic_name_set = realloc(generic_name_set, cap * sizeof(uint32_t));
            generic_name_set_cap = cap;
        }
        memset(generic_name_set, 0, generic_name_set_cap * sizeof(uint32_t));
        for (uint32_t i = 0; i < ngeneric_names; i++)
        {
            int nlen;
            const char *name = symbol_name(generic_names[i], &nlen);
            if (!name || nlen <= 0)
            {
                continue;
            }
            uint32_t b = name_text_hash(name, (size_t)nlen) & (generic_name_set_cap - 1);
            while (generic_name_set[b])
            {
                b = (b + 1) & (generic_name_set_cap - 1);
            }
            generic_name_set[b] = i + 1;
        }
    }
    if (!ngeneric_names)
    {
        return 0;
    }
    if (ngeneric_names <= GENERIC_NAMES_BY_TEXT) // a few: memmem for each (vectorized) is faster
    {
        for (uint32_t i = 0; i < ngeneric_names; i++)
        {
            int nlen;
            const char *name = symbol_name(generic_names[i], &nlen);
            if (name && nlen > 0 && memmem(text, len, name, (size_t)nlen))
            {
                return 1;
            }
        }
        return 0;
    }
    // every name in the text (letters, digits, `_`): one that is a generic's says yes
    for (size_t i = 0; i < len;)
    {
        unsigned char ch = (unsigned char)text[i];
        if (!(ch == '_' || (ch | 32) - 'a' < 26u))
        {
            i++;
            continue;
        }
        size_t start = i;
        while (i < len && (text[i] == '_' || ((unsigned char)text[i] | 32) - 'a' < 26u ||
                           (unsigned char)text[i] - '0' < 10u))
        {
            i++;
        }
        size_t n = i - start;
        for (uint32_t b = name_text_hash(text + start, n) & (generic_name_set_cap - 1); generic_name_set[b];
             b = (b + 1) & (generic_name_set_cap - 1))
        {
            int nlen;
            const char *name = symbol_name(generic_names[generic_name_set[b] - 1], &nlen);
            if ((size_t)nlen == n && memcmp(name, text + start, n) == 0)
            {
                return 1;
            }
        }
    }
    return 0;
}

// A body's tokens (of a function whose body is not parsed yet), or 0 entries.
static int body_tokens(SymId fn, TokenVec *out)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    NodeId decl = SYM(fn)->decl;
    NodeId node = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    memset(out, 0, sizeof(*out));
    if (!(NODE(u, node)->flags & AST_F_LAZY))
    {
        return 0;
    }
    const Token *body = TOK(u, fn_body(u, node));
    if (body->kind != TOK_BODY || !names_a_generic(TSTART(body), body->len))
    {
        return 0; // (a body that names no generic function passes nothing known while compiling)
    }
    scan_quiet = 1;
    int errors = scan_span(u->path, u->src, TSTART(body), body->len, out);
    scan_quiet = 0;
    if (errors)
    {
        free(out->data);
        memset(out, 0, sizeof(*out));
        return 0;
    }
    return 1;
}

static int compile_params(SymId fn, const int **index, const NameId **names, int *types_count);

// A function a body calls by this name (in fn's file, or through an import binding), or 0.
static SymId called_function(const Unit *u, SymId fn, const Token *name)
{
    SymId s = scope_find_token(u->scope, name);
    if (!s && SYM(fn)->owner)
    {
        s = scope_find_token(struct_scope(SYM(fn)->owner), name);
    }
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_function(s);
    }
    return s && SYM(s)->kind == SYM_METHOD && s != fn ? s : 0;
}

// `g(a0, a1, ...)` in fn's body (tokens from `args` to `close`): is the name `p` alone at a
// place that g, made once per type and value, takes while compiling?
static int passes_compile_time(const Unit *u, SymId fn, const Token *callee, const Token *args,
                               const Token *close, NameId p)
{
    SymId g = called_function(u, fn, callee);
    const int *index;
    const NameId *names;
    int ntypes;
    if (!g || !sema_is_generic(g))
    {
        return 0;
    }
    int k = compile_params(g, &index, &names, &ntypes);
    int arg = 0, depth = 0;
    const Token *start = args;
    for (const Token *t = args; t <= close; t++)
    {
        if (t == close || (depth == 0 && t->kind == TOK_COMMA))
        {
            if (t - start == 1 && start->kind == TOK_IDENTIFIER && start->match == p)
            {
                for (int j = ntypes; j < k; j++)
                {
                    if (index[j] == arg && !is_length_param(g, index[j], names[j]) && !is_function_param(g, index[j]))
                    {
                        return 1; // (a length takes the argument's type, a function its own rule)
                    }
                }
            }
            arg++;
            start = t + 1;
            continue;
        }
        depth += t->kind == TOK_LPAREN || t->kind == TOK_LBRACKET || t->kind == TOK_LBRACE;
        depth -= t->kind == TOK_RPAREN || t->kind == TOK_RBRACKET || t->kind == TOK_RBRACE;
    }
    return 0;
}

// The number parameters of fn its body passes to a place known while compiling: known while
// compiling, so fn is made once per value. Appended after the type parameters; their count.
// Does a parsed body pass `name` to a place known while compiling? (A body of arms is parsed
// with its declaration.)
static SymId tree_fn; // the function whose body is walked
static int tree_indexes(const Unit *u, NodeId id, NameId name, int list, int depth)
{
    for (; id && depth < 256; id = list ? NEXT(u, id) : 0)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_CALL && NODE(u, n->a)->kind == AST_IDENT && tree_fn)
        {
            SymId g = called_function(u, tree_fn, TOK(u, NODE(u, n->a)->tok));
            const int *index = NULL;
            const NameId *names = NULL;
            int ntypes = 0;
            int k = g && sema_is_generic(g) ? compile_params(g, &index, &names, &ntypes) : 0;
            int arg = 0;
            for (NodeId a = n->b; a && k; a = NEXT(u, a), arg++)
            {
                if (NODE(u, a)->kind != AST_IDENT || token_name(TOK(u, NODE(u, a)->tok)) != name)
                {
                    continue;
                }
                for (int j = ntypes; j < k; j++)
                {
                    if (index[j] == arg && !is_length_param(g, index[j], names[j]) && !is_function_param(g, index[j]))
                    {
                        return 1; // (a length takes the argument's type, a function its own rule)
                    }
                }
            }
        }
        uint8_t mask = n->kind < AST__COUNT ? ast_child_mask[n->kind] : 0;
        if (((mask & 1) && n->a && tree_indexes(u, n->a, name, 1, depth + 1)) ||
            ((mask & 2) && n->b && tree_indexes(u, n->b, name, 1, depth + 1)))
        {
            return 1;
        }
    }
    return 0;
}

static int index_params(SymId fn, Bound *b, int k)
{
    TokenVec tv;
    Unit *u = &cx.units[SYM(fn)->unit];
    {
        // a number a type written as a value reads (`i` of `T.at(i).of`) is known while compiling
        int added = 0, i = 0;
        if (sig_type_exprs(fn, NULL, 1))
        {
            for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p), i++)
            {
                if (length_name_node(u, p))
                {
                    continue; // `xs: []T`: its length is bound, not xs
                }
                NameId name = token_name(TOK(u, NODE(u, p)->tok));
                TypeId pt = NODE(u, p)->a ? resolve_type(u, NODE(u, p)->a, SYM(fn)->owner, 0) : T_NONE;
                if (type_is_int(pt) && sig_exprs_name(fn, name))
                {
                    bound_room(b, k + added + 1);
                    b->index[k + added] = i;
                    b->names[k + added] = name;
                    added++;
                }
            }
            if (added)
            {
                return added;
            }
        }
    }
    if (!body_tokens(fn, &tv))
    {
        NodeId decl = SYM(fn)->decl;
        NodeId node = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
        NodeId body = (NODE(u, node)->flags & AST_F_LAZY) ? 0 : fn_body(u, node);
        int added = 0, i = 0;
        for (NodeId p = fn_params(u, fn); body && p; p = NEXT(u, p), i++)
        {
            if (length_name_node(u, p))
            {
                continue; // `xs: []T`: its length is bound, not xs
            }
            NameId name = token_name(TOK(u, NODE(u, p)->tok));
            tree_fn = fn;
            int hit = tree_indexes(u, body, name, 0, 0);
            tree_fn = 0;
            if (hit)
            {
                bound_room(b, k + added + 1);
                b->index[k + added] = i;
                b->names[k + added] = name;
                added++;
            }
        }
        return added;
    }
    int added = 0, i = 0;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p), i++)
    {
        if (length_name_node(u, p))
        {
            continue; // `xs: []T`: its length is bound, not xs
        }
        NameId name = token_name(TOK(u, NODE(u, p)->tok));
        const Token *t = tv.data;
        int used = 0;
        for (size_t j = 0; j + 3 < tv.size && !used; j++)
        {
            // g ( a0 , a1 , ... ): p alone at a place g takes while compiling
            if (t[j].kind == TOK_IDENTIFIER && t[j + 1].kind == TOK_LPAREN && t[j + 1].match > j + 1 &&
                t[j + 1].match < tv.size)
            {
                used = passes_compile_time(u, fn, &t[j], t + j + 2, t + t[j + 1].match, name);
            }
        }
        if (used)
        {
            bound_room(b, k + added + 1);
            b->index[k + added] = i;
            b->names[k + added] = name;
            added++;
        }
    }
    free(tv.data);
    return added;
}

// Per symbol: 0 not known yet, 1 + the number of parameters known while compiling.
static uint8_t *generic_cache;
static size_t generic_cap;

// Every parameter of fn known while compiling (types first, then field numbers): their count.
// Found once per function, from its body as written (later its body may be parsed in place).
typedef struct
{
    SymId fn;
    int k, ntypes;
    int *index;     // k each, allocated for it: they never move while generics grows
    NameId *names;
    uint32_t body_tok; // its body as written (a deferred token), 0 if it was parsed with it
} Generic;
static Generic *generics; // grown: past a fixed 1024 a generic was silently not remembered
static uint32_t ngenerics, cgenerics;

// The parameters typed `function(...)` (context.md §61): known while compiling, each a function
// given by name or as a literal; the function is made once per set of them.
static int function_params(SymId fn, Bound *b, int k)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    int added = 0, i = 0;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p), i++)
    {
        if (NODE(u, p)->a && NODE(u, NODE(u, p)->a)->kind == AST_TYPE_FUNC)
        {
            bound_room(b, k + added + 1);
            b->index[k + added] = i;
            b->names[k + added] = token_name(TOK(u, NODE(u, p)->tok));
            added++;
        }
    }
    return added;
}

static int is_function_param(SymId fn, int i)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(u, fn);
    for (int j = 0; p && j < i; j++)
    {
        p = NEXT(u, p);
    }
    return p && NODE(u, p)->a && NODE(u, NODE(u, p)->a)->kind == AST_TYPE_FUNC;
}

// The texts of those names: a name keeps its text, and the names outlive the arena's marks. Kept
// for the process (found from here, not lost), and found again by a new compilation (--repeat).
typedef struct LengthText
{
    struct LengthText *next;
    size_t len;
    char text[];
} LengthText;
static LengthText *length_texts;

// The name a parameter's length is bound under, `xs.len`: no name a program can write, so it
// never hides one.
static NameId length_bound_name(const Token *param)
{
    char text[128];
    size_t n = param->len < sizeof(text) - 4 ? param->len : sizeof(text) - 4;
    memcpy(text, TSTART(param), n);
    memcpy(text + n, ".len", 4);
    NameId id = name_find(text, n + 4);
    if (id)
    {
        return id;
    }
    LengthText *kept = length_texts;
    while (kept && (kept->len != n + 4 || memcmp(kept->text, text, n + 4) != 0))
    {
        kept = kept->next;
    }
    if (!kept)
    {
        kept = (LengthText *)grow_or_die(NULL, sizeof(LengthText) + n + 4);
        kept->next = length_texts;
        kept->len = n + 4;
        memcpy(kept->text, text, n + 4);
        length_texts = kept;
    }
    return name_intern(kept->text, n + 4);
}

// A parameter whose length its argument gives, `xs: []T` (or `out: *[]T`) with T not u8 (a
// `[]u8` is a string, its length read at run time): the argument is an array, its length known
// while compiling, read as `xs.len`; the function is made once per length (context.md §64).
// Its slice type node, or 0 when it is not one.
static NodeId length_name_node(const Unit *u, NodeId param)
{
    NodeId t = NODE(u, param)->a;
    if (t && NODE(u, t)->kind == AST_TYPE_PTR)
    {
        t = NODE(u, t)->a;
    }
    if (!t || NODE(u, t)->kind != AST_TYPE_SLICE || NODE(u, t)->aux == 1) // (`[..]T`: its length is the run's)
    {
        return 0;
    }
    const AstNode *e = NODE(u, NODE(u, t)->a);
    int is_u8 = e->kind == AST_TYPE_NAME && !e->aux && TOK(u, e->tok)->len == 2 && memcmp(TSTART(TOK(u, e->tok)), "u8", 2) == 0;
    return is_u8 ? 0 : t;
}

static int length_params(SymId fn, Bound *b, int k)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    int added = 0, i = 0;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p), i++)
    {
        NodeId len = length_name_node(u, p);
        if (!len)
        {
            continue;
        }
        NameId name = length_bound_name(TOK(u, NODE(u, p)->tok));
        int seen = 0;
        for (int j = 0; j < k + added && !seen; j++)
        {
            seen = b->names[j] == name;
        }
        if (!seen)
        {
            bound_room(b, k + added + 1);
            b->index[k + added] = i;
            b->names[k + added] = name;
            added++;
        }
    }
    return added;
}

static int is_length_param(SymId fn, int i, NameId name)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(u, fn);
    for (int j = 0; p && j < i; j++)
    {
        p = NEXT(u, p);
    }
    return p && length_name_node(u, p) && length_bound_name(TOK(u, NODE(u, p)->tok)) == name;
}

// *index and *names point at the function's own arrays (kept: they stay valid), NULL for none.
static int compile_params(SymId fn, const int **index, const NameId **names, int *types_count)
{
    uint32_t known = fn < spec_syms_cap ? spec_syms[fn].generic : 0; // a read: no growth
    if (known)
    {
        uint32_t g = known - 1;
        *index = generics[g].index;
        *names = generics[g].names;
        *types_count = generics[g].ntypes;
        return generics[g].k;
    }
    Bound b = {0};
    int k = type_params(fn, &b);
    *types_count = k;
    if (SYM(fn)->kind == SYM_METHOD && !spec_of(fn))
    {
        k += index_params(fn, &b, k);
        k += function_params(fn, &b, k);
        k += length_params(fn, &b, k);
    }
    *index = NULL;
    *names = NULL;
    if (!k)
    {
        bound_free(&b);
    }
    if (k)
    {
        if (ngenerics == cgenerics)
        {
            cgenerics = cgenerics ? cgenerics * 2 : 64;
            generics = (Generic *)realloc(generics, cgenerics * sizeof(Generic));
        }
        generics[ngenerics].fn = fn;
        generics[ngenerics].k = k;
        generics[ngenerics].ntypes = *types_count;
        generics[ngenerics].index = b.index; // (its own: compile_params made it for this one)
        generics[ngenerics].names = b.names;
        *index = b.index;
        *names = b.names;
        Unit *u = &cx.units[SYM(fn)->unit];
        NodeId decl = SYM(fn)->decl;
        NodeId node = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
        generics[ngenerics].body_tok = (NODE(u, node)->flags & AST_F_LAZY) ? fn_body(u, node) : 0;
        ngenerics++;
        spec_sym(fn)->generic = ngenerics;
    }
    return k;
}

static uint32_t generic_body_token(SymId fn)
{
    uint32_t known = fn < spec_syms_cap ? spec_syms[fn].generic : 0;
    return known ? generics[known - 1].body_tok : 0;
}

static void check_spec(Spec *sp);

// ---- function literals by the function that holds them ------------------------------------------
//
// A literal lives in the body that holds it, and so do its nodes. What the cache keeps names it by that
// function and its turn there (cache.c: hash_decl).
typedef struct
{
    SymId owner;    // a literal's: the function whose body holds it
    uint32_t turn;  // its place among that one's literals, from 1; 0: it has no name across runs
    SymId next;     // the literal of its owner named before it
    SymId last;     // a function's: the literal of its body named last
    uint8_t stands; // a literal put back with its function, whose body was not read: it has no nodes
    uint8_t lost;   // a function's: something made for a literal of it cannot be put back by the next build
} Literal;
static Literal *literals; // by symbol
static size_t literals_cap;

static Literal *literal_at(SymId s)
{
    if (s >= literals_cap)
    {
        size_t cap = literals_cap ? literals_cap : 256;
        while (cap <= s)
        {
            cap *= 2;
        }
        literals = (Literal *)grow_or_die(literals, cap * sizeof(Literal));
        memset(literals + literals_cap, 0, (cap - literals_cap) * sizeof(Literal));
        literals_cap = cap;
    }
    return &literals[s];
}

SymId sema_literal_owner(SymId lit)
{
    return lit < literals_cap ? literals[lit].owner : 0;
}

int sema_literal_place(SymId lit, SymId *owner, uint32_t *turn)
{
    if (lit >= literals_cap || !literals[lit].turn)
    {
        return 0;
    }
    *owner = literals[lit].owner;
    *turn = literals[lit].turn;
    return 1;
}

static SymId literal_of(SymId owner, uint32_t turn)
{
    SymId l = literal_at(owner)->last;
    while (l && literals[l].turn > turn) // (the last named first: a new one is found missing at once)
    {
        l = literals[l].next;
    }
    return l && literals[l].turn == turn ? l : 0;
}

// The symbol of the literal at `decl`, the turn-th of owner's body (0: one with no name). One that stood
// for it already, when the body could not be put back after all, is it: what was asked for it stays.
static SymId literal_symbol(Unit *u, SymId owner, uint32_t turn, uint32_t tok, NodeId decl)
{
    SymId was = turn ? literal_of(owner, turn) : 0;
    if (was && literals[was].stands)
    {
        literals[was].stands = 0;
        SYM(was)->tok = tok;
        SYM(was)->decl = decl;
        SYM(was)->flags = SYM_F_LITERAL;
        return was;
    }
    cx.syms_made++;
    SymId lit = symbol_new(u, SYM_METHOD, SYM_F_LITERAL, tok, 0, decl);
    literal_at(lit > owner ? lit : owner);
    literals[lit] = (Literal){.owner = owner};
    if (turn && !was)
    {
        literals[lit].turn = turn;
        literals[lit].next = literals[owner].last;
        literals[owner].last = lit;
    }
    return lit;
}

SymId sema_spec_literal(SymId fn, uint32_t *at)
{
    const Spec *sp = spec_of(fn);
    while (sp && *at < sp->n)
    {
        uint32_t k = (*at)++;
        SymId s = SPEC_IS_VALUE(sp, k) == 2 ? (SymId)sp->values[k] : 0;
        if (!SPEC_IS_VALUE(sp, k))
        {
            TypeId t = sp->types[k];
            while (t >= T__PRIM_COUNT && type_kind(t) != T_STRUCT && type_kind(t) != T_TYPE && type_kind(t) != T_FUNC)
            {
                t = type_ref(t);
            }
            s = t >= T__PRIM_COUNT && type_kind(t) == T_FUNC ? (SymId)type_ref(t) : 0;
        }
        if (s && (SYM(s)->flags & SYM_F_LITERAL))
        {
            return s;
        }
    }
    return 0;
}

// Is fn made for a literal whose body was not read? Then it can only be put back too.
static int for_unread_literal(SymId fn)
{
    SymId lit;
    for (uint32_t at = 0; (lit = sema_spec_literal(fn, &at));)
    {
        if (lit < literals_cap && literals[lit].stands)
        {
            return 1;
        }
    }
    return 0;
}

// fn's check ended, and that of what was made for its literals. A function is put back with all that was
// made for its literals, or not at all: their nodes are in its body.
static void literals_settle(SymId fn)
{
    if (fn < literals_cap && literals[fn].lost)
    {
        cache_card_drop(fn);
    }
    uint32_t at = 0;
    SymId lit = sema_spec_literal(fn, &at);
    if (!lit || cache_card_kept(fn))
    {
        return;
    }
    for (; lit; lit = sema_spec_literal(fn, &at))
    {
        literal_at(sema_literal_owner(lit))->lost = 1;
    }
}

// Is a specialization made for a literal of fn's body waiting? (It must be checked before that
// body is released; one for a literal of another body waits for that one, so two bodies of one
// file are never in memory together.)
static int literal_specs_waiting(SymId fn)
{
    for (uint32_t q = spec_queue_head; q < spec_queue_tail; q++) // only those waiting
    {
        const Spec *sp = SPEC_AT(spec_queue[q]);
        if (!sp->queued || sp->generated || sp->failed)
        {
            continue;
        }
        for (uint32_t k = 0; k < sp->n; k++)
        {
            SymId l = SPEC_IS_VALUE(sp, k) == 2 ? (SymId)sp->values[k] : 0;
            if (l && (SYM(l)->flags & SYM_F_LITERAL) && sema_literal_owner(l) == fn)
            {
                return 1;
            }
        }
    }
    return 0;
}

// The specializations made while checking, each checked (and generated) in its turn.
void sema_drain_specs(void)
{
    // in the order they were queued; one queued while another is checked joins the end (a
    // drain inside a drain takes from the same queue)
    while (spec_queue_head < spec_queue_tail)
    {
        Spec *sp = SPEC_AT(spec_queue[spec_queue_head++]);
        if (sp->queued && !sp->generated && !sp->failed)
        {
            sp->generated = 1;
            sp->queued = 0;
            check_spec(sp);
        }
    }
}

int sema_is_generic(SymId fn)
{
    if (fn >= generic_cap)
    {
        size_t cap = generic_cap ? generic_cap : 1024;
        while (cap <= fn)
        {
            cap *= 2;
        }
        generic_cache = realloc(generic_cache, cap);
        memset(generic_cache + generic_cap, 0, cap - generic_cap);
        generic_cap = cap;
    }
    if (!generic_cache[fn])
    {
        const int *index;
        const NameId *names;
        int nt;
        generic_cache[fn] = 1; // (while it is found: a call back to it says "not generic")
        generic_cache[fn] = (uint8_t)(1 + (spec_of(fn) ? 0 : compile_params(fn, &index, &names, &nt) != 0));
    }
    return generic_cache[fn] > 1;
}

static void check_callable(Check *c, NodeId fn, SymId owner, SymId sym);
static void check_decl(Check *c, NodeId decl, Scope *scope, SymId enclosing, int functions);

// Checks (and so generates, or captures for the compiler) a specialization, in its own file.
static void check_spec(Spec *sp)
{
    Unit *u = &cx.units[SYM(sp->fn)->unit];
    Check c;
    memset(&c, 0, offsetof(Check, locals));
    c.locals = c.first_locals;
    c.locals_cap = MAX_LOCALS;
    c.u = u;
    c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
    if (!u->side_cap || !u->types)
    {
        side_tables(u, 0);
        for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
        {
            c.nlocals = 0;
            c.block_base = 0;
            check_decl(&c, d, u->scope, 0, 0);
        }
        memset(&c, 0, offsetof(Check, locals));
        c.u = u;
        c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
    }
    NodeId decl = SYM(sp->fn)->decl;
    check_callable(&c, NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl, SYM(sp->fn)->owner, sp->fn);
}

static int const_value(const Unit *u, NodeId e, TypeId type, uint64_t *v);

// A value an argument has while compiling, in 64 bits as the program computes it (wrapping):
// literals, constants, a specialization's bound values, and + - * / of them.
static int known_value(const Unit *u, NodeId e, uint64_t *v)
{
    const AstNode *n = NODE(u, e);
    Exact x;
    if (n->kind == AST_PAREN_GROUP)
    {
        return known_value(u, n->a, v);
    }
    if (n->kind == AST_IDENT && sema_bound_value(u, e, v))
    {
        return 1;
    }
    if (exact_value(u, e, &x))
    {
        *v = (uint64_t)x;
        return 1;
    }
    if (n->kind == AST_IDENT)
    {
        return const_value(u, e, T_U64, v);
    }
    uint64_t a, b;
    if (n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_MINUS && known_value(u, n->a, &a))
    {
        *v = 0 - a;
        return 1;
    }
    if (n->kind != AST_BIN_OP || !known_value(u, n->a, &a) || !known_value(u, n->b, &b))
    {
        return 0;
    }
    switch (TOK(u, n->tok)->kind)
    {
    case TOK_PLUS:
        *v = a + b;
        return 1;
    case TOK_MINUS:
        *v = a - b;
        return 1;
    case TOK_STAR:
        *v = a * b;
        return 1;
    case TOK_SLASH:
        if (!b)
        {
            return 0;
        }
        *v = a / b;
        return 1;
    default:
        return 0;
    }
}

// A new specialization's types written as values (`T.at(i).of`), computed now with its bound
// names: its parameters are locals of a check of their own, and the interpreter runs each.
static void spec_type_exprs(Check *caller, Spec *sp, uint32_t at)
{
    NodeId *te;
    int n = sig_type_exprs_all(sp->of, &te);
    if (!n)
    {
        return;
    }
    sp->texpr = (NodeId *)grow_or_die(NULL, (size_t)n * sizeof(NodeId));
    sp->ttype = (TypeId *)grow_or_die(NULL, (size_t)n * sizeof(TypeId));
    Unit *u = &cx.units[SYM(sp->of)->unit];
    Check c;
    memset(&c, 0, offsetof(Check, locals));
    c.locals = c.first_locals;
    c.locals_cap = MAX_LOCALS;
    c.u = u;
    if (!u->side_cap || !u->types) // a file whose turn has not come: its declarations first
    {
        side_tables(u, 0);
        for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
        {
            c.nlocals = 0;
            c.block_base = 0;
            check_decl(&c, d, u->scope, 0, 0);
        }
        memset(&c, 0, offsetof(Check, locals));
        c.u = u;
    }
    c.owner = SYM(sp->of)->owner;
    c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
    const Spec *old = binding;
    binding = sp;
    for (NodeId p = fn_params(u, sp->of); p; p = NEXT(u, p))
    {
        const AstNode *pt = NODE(u, p)->a ? NODE(u, NODE(u, p)->a) : NULL;
        TypeId t = pt && pt->kind != AST_TYPE_EXPR ? param_type(u, p, c.owner, 0) : T_NONE;
        push_local(&c, NODE(u, p)->tok, t, 0);
        c.locals[c.nlocals - 1].param = 1;
    }
    for (int i = 0; i < n; i++)
    {
        NodeId e = NODE(u, te[i])->a;
        check_expr(&c, e);
        TypeId t;
        if (!comptime_type_value(u, e, &t))
        {
            int len;
            const char *name = symbol_name(sp->of, &len);
            diag_at(caller->u, at, "error",
                    "'%.*s' writes a type as a value that the compiler cannot compute for this call: %s", len, name,
                    comptime_type_value_why()[0] ? comptime_type_value_why() : "it cannot run while compiling");
            t = T_NONE;
            sp->failed = 1;
        }
        sp->texpr[sp->nt] = te[i];
        sp->ttype[sp->nt++] = t;
    }
    binding = old;
    free(te);
}

// A call of a function made once per type: the specialization for the types its arguments
// name (made, and checked, the first time).
// The function given to parameter `pi` of fn (`function(T): U`): a function's name, or a literal.
// A literal with a parameter of no type (`x: x * 2`) takes the signature's types, the type
// parameters bound as this call binds them, and is checked now, where it is written.
static SymId function_argument_into(Check *c, SymId fn, int pi, NodeId a, const NameId *names,
                                    TypeId *types, int ntypes, TypeId *want);

// (The signature's parameter types are read into an array of their count: `function(...)` takes
// any number.)
static SymId function_argument(Check *c, SymId fn, int pi, NodeId a, const NameId *names, TypeId *types,
                               int ntypes)
{
    Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(home, fn);
    for (int j = 0; p && j < pi; j++)
    {
        p = NEXT(home, p);
    }
    size_t n = 1;
    for (NodeId t = NODE(home, NODE(home, p)->a)->a; t; t = NEXT(home, t))
    {
        n++;
    }
    TypeId *want = (TypeId *)grow_or_die(NULL, n * sizeof(TypeId));
    SymId given = function_argument_into(c, fn, pi, a, names, types, ntypes, want);
    free(want);
    return given;
}

static SymId function_argument_into(Check *c, SymId fn, int pi, NodeId a, const NameId *names,
                                    TypeId *types, int ntypes, TypeId *want)
{
    Unit *u = c->u;
    Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(home, fn);
    for (int j = 0; p && j < pi; j++)
    {
        p = NEXT(home, p);
    }
    const AstNode *ft = NODE(home, NODE(home, p)->a);
    Spec tmp;
    memset(&tmp, 0, sizeof(tmp)); // the type parameters as this call binds them (its arrays)
    tmp.n = (uint32_t)ntypes;
    tmp.names = (NameId *)names;
    tmp.types = types;
    tmp.is_value = NULL; // all types: no values
    const Spec *old = binding;
    binding = &tmp;
    int nwant = 0;
    for (NodeId t = ft->a; t; t = NEXT(home, t))
    {
        want[nwant++] = resolve_type(home, t, SYM(fn)->owner, 0);
    }
    TypeId want_ret = ft->b ? resolve_type(home, ft->b, SYM(fn)->owner, 0) : T_VOID;
    binding = old;
    int len;
    const char *name = symbol_name(fn, &len);
    const AstNode *an = NODE(u, a);
    SymId given = 0;
    if (an->kind == AST_FN_LIT)
    {
        int i = 0;
        NodeId wt = ft->a;
        for (NodeId q = an->a; q && wt; q = NEXT(u, q), wt = NEXT(home, wt), i++)
        {
            Bound tv = {0};
            int ntv = (!NODE(u, q)->a && i < nwant && want[i] == T_NONE) ? type_vars_in(home, wt, SYM(fn)->owner, &tv, 0, 0) : 0;
            for (int v = 0; v < ntv; v++)
            {
                for (int j = 0; j < ntypes; j++)
                {
                    if (names[j] == tv.names[v] && types[j] == T_NONE)
                    {
                        const Name *nm = name_at(tv.names[v]);
                        const Token *qt = TOK(u, NODE(u, q)->tok);
                        diag_at(u, NODE(u, q)->tok, "error",
                                "'%.*s': no argument gives %.*s, which '%.*s' takes (an untyped number takes "
                                "the type the others give): say it, `u64(0)`",
                                len, name, (int)nm->len, nm->start, qt->len, TSTART(qt));
                        bound_free(&tv);
                        return 0;
                    }
                }
            }
            bound_free(&tv);
        }
        i = 0;
        for (NodeId q = an->a; q; q = NEXT(u, q), i++)
        {
            if (!NODE(u, q)->a && !(NODE(u, q)->flags & AST_F_PATTERN) && i < nwant)
            {
                u->types[q] = want[i]; // `x: ...`: x is what the signature says
            }
        }
        TypeId t = check_expr(c, a);
        given = type_kind(t) == T_FUNC ? type_ref(t) : 0;
        // (a literal that reads locals of the caller: the specialization takes them, see
        // sema_spec_functions; every call to it passes them)
    }
    else if (an->kind == AST_IDENT)
    {
        TypeId t = check_expr(c, a);
        given = type_kind(t) == T_FUNC ? type_ref(t) : 0;
        if (!given && u->refs[a] && SYM(u->refs[a])->kind == SYM_METHOD)
        {
            given = u->refs[a];
        }
        if (!given && u->refs[a] && SYM(u->refs[a])->kind == SYM_IMPORT)
        {
            given = module_binding_function(u->refs[a]);
        }
    }
    if (!given)
    {
        diag_at(u, an->tok, "error",
                "'%.*s' takes a function here (`function(...)`): name one, or write one, `x: x * 2`", len, name);
        return 0;
    }
    // its parameters and result must be the signature's
    Unit *gh = &cx.units[SYM(given)->unit];
    int i = 0;
    NodeId gp = sema_fn_params(gh, given);
    for (; gp && i < nwant; gp = NEXT(gh, gp), i++)
    {
        TypeId pt = sema_param_type(gh, given, gp);
        if (pt != want[i] && !(NODE(gh, gp)->flags & AST_F_PATTERN))
        {
            char x[64], y[64];
            diag_at(u, an->tok, "error", "the function given to '%.*s' takes %s, but its signature gives it %s",
                    len, name, type_str(pt, x, sizeof(x)), type_str(want[i], y, sizeof(y)));
            return 0;
        }
    }
    if (gp || i != nwant)
    {
        diag_at(u, an->tok, "error", "the function given to '%.*s' takes %d parameters, its signature gives %d",
                len, name, i + (gp ? 1 : 0), nwant);
        return 0;
    }
    TypeId gr = fn_ret_type(gh, given);
    if (want_ret == T_NONE && ft->b) // a type variable its result names: the function's result gives it
    {
        for (int j = 0; j < ntypes; j++)
        {
            TypeId t = types[j] == T_NONE ? infer_type_var(home, ft->b, gr == T_INT_LIT ? T_INT : gr, names[j]) : T_NONE;
            types[j] = t != T_NONE ? t : types[j];
        }
        binding = &tmp;
        memcpy(tmp.types, types, (size_t)ntypes * sizeof(TypeId));
        want_ret = resolve_type(home, ft->b, SYM(fn)->owner, 0);
        binding = old;
    }
    if (want_ret != T_VOID && !fits(gr, want_ret))
    {
        char x[64], y[64];
        diag_at(u, an->tok, "error", "the function given to '%.*s' gives %s, but its signature wants %s", len,
                name, type_str(gr, x, sizeof(x)), type_str(want_ret, y, sizeof(y)));
        return 0;
    }
    return given;
}

static SymId specialize_bound(Check *c, SymId fn, NodeId args, uint32_t at, const int *index,
                              const NameId *names, int ntypes, int k, TypeId *types, uint64_t *values);
static SymId spec_made(Check *c, SymId fn, uint32_t at, const int *index, const NameId *names, int ntypes, int k,
                       TypeId *types, uint64_t *values, uint32_t depth);
static void spec_next_clause(Check *c, SymId fn);

// Any number of parameters known while compiling: the arguments' types and values are found in
// arrays of their count, which the specialization made for them copies.
static SymId specialize(Check *c, SymId fn, NodeId args, uint32_t at)
{
    const int *index;
    const NameId *names;
    int ntypes;
    int k = compile_params(fn, &index, &names, &ntypes);
    TypeId *types = (TypeId *)grow_or_die(NULL, (size_t)(k ? k : 1) * sizeof(TypeId));
    uint64_t *values = (uint64_t *)grow_or_die(NULL, (size_t)(k ? k : 1) * sizeof(uint64_t));
    memset(values, 0, (size_t)(k ? k : 1) * sizeof(uint64_t));
    SymId made = specialize_bound(c, fn, args, at, index, names, ntypes, k, types, values);
    free(types);
    free(values);
    return made;
}

static SymId specialize_bound(Check *c, SymId fn, NodeId args, uint32_t at, const int *index,
                              const NameId *names, int ntypes, int k, TypeId *types, uint64_t *values)
{
    for (int j = ntypes; j < k; j++) // a field number: a value known while compiling
    {
        NodeId a = args;
        for (int i = 0; a && i < index[j]; i++)
        {
            a = NEXT(c->u, a);
        }
        types[j] = T_NONE;
        if (is_function_param(fn, index[j]))
        {
            continue; // a function: after the types (its literal is typed by them)
        }
        if (is_length_param(fn, index[j], names[j])) // `xs: []T`: the argument's length
        {
            TypeId at = a ? check_expr(c, a) : T_NONE;
            at = type_kind(at) == T_PTR ? type_ref(at) : at;
            if (type_kind(at) != T_ARRAY)
            {
                int len;
                const char *name = symbol_name(fn, &len);
                diag_at(c->u, a ? NODE(c->u, a)->tok : at, "error", "'%.*s' takes an array here, whose length it reads",
                        len, name);
                return 0;
            }
            values[j] = type_len(at);
            continue;
        }
        uint64_t v;
        if (a)
        {
            check_expr(c, a);
        }
        if (!a || !known_value(c->u, a, &v))
        {
            int len;
            const char *name = symbol_name(fn, &len);
            diag_at(c->u, a ? NODE(c->u, a)->tok : at, "error",
                    "'%.*s' takes this argument while compiling (its body passes it where a value known while "
                    "compiling is taken): a constant, or a value its caller knows while compiling",
                    len, name);
            return 0;
        }
        // in the parameter's width, as the program would pass it
        NodeId p = fn_params(&cx.units[SYM(fn)->unit], fn);
        for (int i = 0; p && i < index[j]; i++)
        {
            p = NEXT(&cx.units[SYM(fn)->unit], p);
        }
        TypeId pt = p ? param_type(&cx.units[SYM(fn)->unit], p, SYM(fn)->owner, 0) : T_U64;
        uint32_t w = type_layout(pt).size;
        if (w && w < 8)
        {
            v &= (1ull << (8 * w)) - 1;
        }
        values[j] = v;
    }
    Unit *fhome = &cx.units[SYM(fn)->unit];
    for (int j = 0; j < ntypes; j++)
    {
        types[j] = T_NONE;
        if (index[j] < 0) // a type variable: read from every argument whose parameter names it
        {
            NodeId a = args, from = 0;
            for (NodeId p = fn_params(fhome, fn); p && a; p = NEXT(fhome, p), a = NEXT(c->u, a))
            {
                if (!NODE(fhome, p)->a || NODE(fhome, NODE(fhome, p)->a)->kind == AST_TYPE_FUNC)
                {
                    continue; // a function: typed by the others, then its result gives one (below)
                }
                TypeId at = check_expr(c, a);
                TypeId t = at == T_INT_LIT ? T_NONE : infer_type_var(fhome, NODE(fhome, p)->a, at, names[j]);
                if (t == T_NONE)
                {
                    continue; // (an untyped literal takes the type the others give)
                }
                if (union_type(types[j]) && side_for(type_ref(types[j]), t) >= 0)
                {
                    continue; // `vs.push("x")` on a vec of a union: the union's side (check_args)
                }
                if (types[j] != T_NONE && types[j] != t)
                {
                    int len;
                    char x[64], y[64];
                    const char *name = symbol_name(fn, &len);
                    const Name *nm = name_at(names[j]);
                    diag_at(c->u, NODE(c->u, a)->tok, "error", "'%.*s': %.*s is %s here, but %s from an argument before",
                            len, name, (int)nm->len, nm->start, type_str(t, x, sizeof(x)),
                            type_str(types[j], y, sizeof(y)));
                    (void)from;
                    return 0;
                }
                types[j] = t;
                from = a;
            }
            continue; // (one no argument gives: from a function's result, or an error below)
        }
        NodeId a = args;
        for (int i = 0; a && i < index[j]; i++)
        {
            a = NEXT(c->u, a);
        }
        if (a)
        {
            check_type_name(c, a);
            types[j] = sema_named_type(c->u, a);
        }
        if (types[j] == T_NONE)
        {
            int len;
            const char *name = symbol_name(fn, &len);
            diag_at(c->u, a ? NODE(c->u, a)->tok : at, "error",
                    "'%.*s' takes this argument as a type (its signature types a parameter by it): name one, "
                    "`point` or `u32`",
                    len, name);
            return 0;
        }
    }
    for (int j = ntypes; j < k; j++) // a function: a name, or a literal typed by the signature
    {
        if (!is_function_param(fn, index[j]))
        {
            continue;
        }
        NodeId a = args;
        for (int i = 0; a && i < index[j]; i++)
        {
            a = NEXT(c->u, a);
        }
        SymId given = a ? function_argument(c, fn, index[j], a, names, types, ntypes) : 0;
        if (!given)
        {
            return 0;
        }
        values[j] = given;
    }
    for (int j = 0; j < ntypes; j++)
    {
        if (types[j] == T_NONE) // a type variable no argument gave
        {
            int len;
            const char *name = symbol_name(fn, &len);
            const Name *nm = name_at(names[j]);
            diag_at(c->u, at, "error",
                    "'%.*s': no argument gives %.*s (an untyped number takes the type the others give): "
                    "say it, `u64(1)`",
                    len, name, (int)nm->len, nm->start);
            return 0;
        }
    }
    const Spec *parent = c->fn ? spec_of(c->fn) : NULL; // made inside another: one deeper
    return spec_made(c, fn, at, index, names, ntypes, k, types, values, parent ? parent->depth + 1 : 0);
}

// A specialization of a clause goes on to the next clause made for the same bindings (`xs: []T`'s
// length, T): each is matched by its parameter, a type variable by its name.
static void spec_next_clause(Check *c, SymId fn)
{
    Spec *sp = (Spec *)spec_of(fn);
    if (!sp || sp->next)
    {
        return;
    }
    SymId next = sema_next_clause(&cx.units[SYM(sp->of)->unit], sp->of);
    const int *index, *from;
    const NameId *names, *from_names;
    int ntypes, from_types;
    int k = next ? compile_params(next, &index, &names, &ntypes) : 0;
    if (!k)
    {
        sp->next = next;
        return;
    }
    int n = compile_params(sp->of, &from, &from_names, &from_types);
    TypeId *types = (TypeId *)grow_or_die(NULL, (size_t)k * sizeof(TypeId));
    uint64_t *values = (uint64_t *)grow_or_die(NULL, (size_t)k * sizeof(uint64_t));
    int found = 1;
    for (int j = 0; j < k && found; j++)
    {
        found = 0;
        for (int i = 0; i < n && !found; i++)
        {
            found = (j < ntypes) == (i < from_types) &&
                    (index[j] < 0 ? from[i] < 0 && from_names[i] == names[j] : from[i] == index[j]);
            if (found)
            {
                types[j] = sp->types[i];
                values[j] = sp->values[i];
            }
        }
    }
    sp->next = found ? spec_made(c, next, SYM(sp->of)->tok, index, names, ntypes, k, types, values, sp->depth) : 0;
    free(types);
    free(values);
}

// The specialization of fn for these bindings: found, or made and queued (depth: how many
// specializations it is made inside).
static SymId spec_made(Check *c, SymId fn, uint32_t at, const int *index, const NameId *names, int ntypes, int k,
                       TypeId *types, uint64_t *values, uint32_t depth)
{
    Spec *sp = spec_find(fn, k, types, values);
    if (!sp && depth >= SPEC_DEPTH_MAX)
    {
        int len;
        const char *name = symbol_name(fn, &len);
        diag_at(c->u, at, "error",
                "'%.*s' is made inside a specialization made inside another, %d deep: its arms on the "
                "arguments known while compiling never end the recursion",
                len, name, SPEC_DEPTH_MAX);
        return 0;
    }
    if (!sp)
    {
        if (nspecs == SPEC_BLOCK * SPEC_BLOCKS_MAX)
        {
            diag_at(c->u, at, "error", "more than %d specializations of functions made once per type",
                    SPEC_BLOCK * SPEC_BLOCKS_MAX);
            return 0;
        }
        if (nspecs % SPEC_BLOCK == 0 && !spec_blocks[nspecs / SPEC_BLOCK]) // (kept by a new compilation)
        {
            spec_blocks[nspecs / SPEC_BLOCK] = (Spec *)malloc(SPEC_BLOCK * sizeof(Spec));
        }
        sp = SPEC_AT(nspecs);
        memset(sp, 0, sizeof(*sp));
        sp->index = nspecs++;
        sp->depth = depth;
        sp->call_unit = c->u->id;
        sp->call_tok = at;
        sp->of = fn;
        sp->n = (uint32_t)k;
        spec_bindings_alloc(sp, k);
        memcpy(sp->names, names, (size_t)k * sizeof(NameId));
        memcpy(sp->types, types, (size_t)k * sizeof(TypeId));
        memcpy(sp->values, values, (size_t)k * sizeof(uint64_t));
        for (int j = ntypes; j < k; j++)
        {
            sp->is_value[j] = is_function_param(fn, index[j]) ? 2 : 1; // 2: a function (its symbol)
            sp->nfns += sp->is_value[j] == 2;
        }
        sp->fns = sp->nfns ? (SymId *)grow_or_die(NULL, sp->nfns * sizeof(SymId)) : NULL;
        for (uint32_t j = 0, f = 0; j < sp->n; j++)
        {
            if (sp->is_value[j] == 2)
            {
                sp->fns[f++] = (SymId)sp->values[j];
            }
        }
        spec_sym(fn)->made++;
        spec_insert(sp); // found from here on, as a nested specialize found it in the table before
        spec_type_exprs(c, sp, at);
        Unit *home = &cx.units[SYM(fn)->unit];
        cx.syms_made++;
        sp->fn = symbol_new(home, SYM_METHOD, SYM(fn)->flags, SYM(fn)->tok, SYM(fn)->owner, SYM(fn)->decl);
        spec_sym(sp->fn)->spec = sp->index + 1;
        SYM(sp->fn)->flags |= SYM_F_SPEC;
    }
    if (opt.code_cache && !capture_mir)
    {
        card_asks = (SymId *)grow(card_asks, &card_asks_cap, card_nasks + 1, sizeof(SymId));
        card_asks[card_nasks++] = sp->fn; // (a body put back from the cache asks for them again)
    }
    if (!sp->generated && !sp->queued && !capture_mir)
    {
        // checked in its turn, when no body is being checked (sema_drain_specs): a body checked
        // inside another would need room for both. The backend declares it now (C: a prototype).
        // (One made while a body is checked again for the compiler is for the compiler only: it
        // lowers it when it runs it, and the program has the one made in the body's own turn.)
        sp->queued = 1;
        spec_enqueue(sp->index);
        codegen_declare(sp->fn);
    }
    return sp->fn;
}

// A literal whose parameter is a pattern alone, `f := (0..10) { ... }`, waits for its first call:
// that call's argument gives the parameter its type (use decides), and the body is checked then,
static void nil_not_taken(Check *c, uint32_t at, SymId fn);
static int call_with(Check *c, NodeId call, int (*is)(SymId));

// seeing the locals that were there where it is written.
typedef struct
{
    SymId lit;
    NodeId node;
    int nlocals; // the locals it can see
} PendingLit;
static PendingLit pending_lits[64];
static uint32_t npending_lits;

static void check_callable(Check *c, NodeId fn, SymId owner, SymId sym);
static void check_waiting_literal(Check *c, SymId lit, NodeId args)
{
    Unit *u = c->u;
    for (uint32_t i = 0; i < npending_lits; i++)
    {
        if (pending_lits[i].lit != lit)
        {
            continue;
        }
        PendingLit w = pending_lits[i];
        pending_lits[i] = pending_lits[--npending_lits];
        NodeId a = args;
        for (NodeId p = NODE(u, w.node)->a; p; p = NEXT(u, p), a = a ? NEXT(u, a) : 0)
        {
            if (NODE(u, p)->a || !(NODE(u, p)->flags & AST_F_PATTERN))
            {
                continue;
            }
            TypeId at = a ? check_expr(c, a) : T_NONE;
            u->types[p] = at == T_INT_LIT ? T_INT : at; // the argument's type is the parameter's
        }
        int saved = c->nlocals;
        c->nlocals = w.nlocals < saved ? w.nlocals : saved;
        check_callable(c, w.node, c->owner, lit);
        c->nlocals = saved;
        c->lmap = NULL; // the locals above w.nlocals were written over: made again when needed
        c->lmap_cap = c->lmap_used = 0;
        return;
    }
}

// Overloads of one count told apart by the function they are given (study, I1): a literal of
// one parameter fits `function(T)`, one of two `function(u64, T)` (`xs.each(x: ...)`,
// `xs.each((i, x): ...)`). The first definition, in the order written, every literal fits; 0
// when no argument is a literal given to a `function(...)`, or none fits (the usual way decides).
static SymId select_by_literals(Check *c, NodeId args, SymId first, int argc)
{
    Unit *u = c->u;
    int literals = 0;
    for (NodeId a = args; a; a = NEXT(u, a))
    {
        literals += NODE(u, a)->kind == AST_FN_LIT;
    }
    if (!literals || !SYM(first)->next_overload)
    {
        return 0;
    }
    for (SymId s = first; s; s = SYM(s)->kind == SYM_METHOD ? SYM(s)->next_overload : 0)
    {
        if (SYM(s)->kind != SYM_METHOD || arity_of(s) != argc)
        {
            continue;
        }
        const Unit *home = &cx.units[SYM(s)->unit];
        int ok = 1, told = 0;
        NodeId p = fn_params(home, s);
        for (NodeId a = args; a && p && ok; a = NEXT(u, a), p = NEXT(home, p))
        {
            NodeId pt = NODE(home, p)->a;
            if (NODE(u, a)->kind != AST_FN_LIT || !pt || NODE(home, pt)->kind != AST_TYPE_FUNC)
            {
                continue;
            }
            told = 1;
            ok = count_list(u, NODE(u, a)->a) == count_list(home, NODE(home, pt)->a);
        }
        if (ok && told)
        {
            return s;
        }
    }
    return 0;
}

// A default of another file (`file.read(path, &buf)` with `u64 from = 0` in std/file.modal), for
// a call in u: its token goes to u's tokens and still points at the text of its own file (a
// token's offset is from token_base, which covers every file); a `-n` takes two. Its node is the
// copy (a `-n`'s operand appended first). The tokens go where the nodes go: in a body being
// checked, both are released with it; elsewhere both stay, and the room the largest body is read
// into is kept free (module.c gives each file DEFAULT_TOKENS more). 0: no room, and the caller
// says to pass the argument.
static int copy_default(Unit *u, const Unit *home, NodeId d, AstNode *out)
{
    const AstNode *n = NODE(home, d);
    int neg = n->kind == AST_UNARY_OP;
    size_t need = neg ? 2 : 1;
    int in_body = u->tokens.size > u->decl_tokens;
    size_t keep = in_body || !u->max_body ? 1 : u->max_body + 17; // (the scanner wants one spare)
    if (u->tokens.size + need + keep > u->tokens.cap)
    {
        return 0;
    }
    if (!in_body)
    {
        u->decl_tokens += (uint32_t)need;
    }
    *out = *n;
    out->tok = (uint32_t)u->tokens.size;
    u->tokens.data[u->tokens.size++] = *TOK(home, n->tok);
    if (neg)
    {
        AstNode operand = *NODE(home, n->a);
        operand.tok = (uint32_t)u->tokens.size;
        operand.flags |= AST_F_LAST;
        u->tokens.data[u->tokens.size++] = *TOK(home, NODE(home, n->a)->tok);
        out->a = node_append(u, operand);
    }
    return 1;
}

// A call that leaves parameters out, when no definition takes that many arguments: the first
// definition whose missing parameters all have defaults gets copies of them (study, I6). A
// default is a literal of the definition's file: from another file, copy_default brings it.
static int fill_defaults(Check *c, NodeId id, uint32_t at, SymId first, int argc)
{
    Unit *u = c->u;
    for (SymId s = first; s; s = SYM(s)->kind == SYM_METHOD ? SYM(s)->next_overload : 0)
    {
        if (SYM(s)->kind != SYM_METHOD)
        {
            return 0;
        }
        int arity = arity_of(s), contexts = count_contexts(u, s);
        if (arity == argc || (contexts && arity - contexts == argc))
        {
            return 0; // one takes these arguments as they are
        }
    }
    for (SymId s = first; s; s = SYM(s)->next_overload)
    {
        const Unit *home = &cx.units[SYM(s)->unit];
        if (arity_of(s) <= argc || count_contexts(u, s))
        {
            continue;
        }
        NodeId p = fn_params(home, s);
        for (int k = 0; k < argc && p; k++)
        {
            p = NEXT(home, p);
        }
        int all = 1;
        for (NodeId q = p; q && all; q = NEXT(home, q))
        {
            all = NODE(home, q)->b && !(NODE(home, q)->flags & AST_F_PATTERN);
        }
        if (!all)
        {
            continue;
        }
        AstNode args[257];
        int n = 0;
        NodeId fresh = (NodeId)u->nodes.size; // (a `-n` from another file puts its operand first)
        size_t tok_before = u->tokens.size;
        for (NodeId a = NODE(u, id)->b; a && n < 256; a = NEXT(u, a))
        {
            args[n++] = *NODE(u, a);
        }
        for (NodeId q = p; q && n < 256; q = NEXT(home, q))
        {
            if (home == u)
            {
                args[n++] = *NODE(u, NODE(u, q)->b); // the literal, by its own token
            }
            else if (!copy_default(u, home, NODE(home, q)->b, &args[n++]))
            {
                u->tokens.size = tok_before;
                u->nodes.size = fresh;
                int len;
                const char *name = symbol_name(s, &len);
                diag_at(u, at, "error", "'%.*s' cannot fill the parameters left out here (this file has no room "
                        "for their literals): pass them", len, name);
                return 1;
            }
        }
        NodeId head = (NodeId)u->nodes.size;
        for (int i = 0; i < n; i++)
        {
            args[i].flags = (uint8_t)((args[i].flags & ~AST_F_LAST) | (i + 1 == n ? AST_F_LAST : 0));
            node_append(u, args[i]);
        }
        side_tables(u, fresh);
        int i = 0;
        for (NodeId a = NODE(u, id)->b; a && i < argc; a = NEXT(u, a), i++)
        {
            u->types[head + i] = u->types[a]; // (an argument already checked keeps its type)
            u->refs[head + i] = u->refs[a];
        }
        NODE(u, id)->b = head;
        return 0;
    }
    return 0;
}

// `assert(cond)` in the body of a function made once per type, cond known while compiling under
// what this one was made for (`assert(sizeof(B) == 1)` with B a u32): false is a compile error at
// the call that made it, which is where the wrong type came from (study, R27). (At run time the
// assert would stop the program, or a `, e` would take it as panic.assert.)
static int constant_bool(const Unit *u, NodeId id, int *out)
{
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    if (n->kind == AST_PAREN_GROUP)
    {
        return constant_bool(u, n->a, out);
    }
    if (n->kind == AST_IDENT && (text_is(t, "true") || text_is(t, "false")) && !u->refs[id])
    {
        *out = text_is(t, "true");
        return 1;
    }
    Exact a, b;
    if (n->kind != AST_BIN_OP || !exact_value(u, n->a, &a) || !exact_value(u, n->b, &b))
    {
        return 0;
    }
    switch (t->kind)
    {
    case TOK_CMP: *out = a == b; return 1;
    case TOK_NEQ: *out = a != b; return 1;
    case TOK_LT: *out = a < b; return 1;
    case TOK_GT: *out = a > b; return 1;
    case TOK_LE: *out = a <= b; return 1;
    case TOK_GE: *out = a >= b; return 1;
    default: return 0;
    }
}

static void constant_assert(Check *c, NodeId call, SymId fn)
{
    Spec *sp = c->fn ? (Spec *)spec_of(c->fn) : NULL;
    int len;
    const char *name = symbol_name(fn, &len);
    Unit *u = c->u;
    NodeId cond = NODE(u, call)->b;
    int ok;
    if (!sp || sp->assert_told || !cond || len != 6 || memcmp(name, "assert", 6) != 0 ||
        !strstr(cx.units[SYM(fn)->unit].path, "std/") || !constant_bool(u, cond, &ok) || ok)
    {
        return;
    }
    sp->assert_told = 1;
    const Token *open = TOK(u, NODE(u, call)->a ? NODE(u, NODE(u, call)->a)->tok + 1 : NODE(u, call)->tok);
    const Token *close = open->kind == TOK_LPAREN && open->match ? TOK(u, open->match) : NULL;
    const char *from = TSTART(open) + 1;
    int text = close && TSTART(close) > from ? (int)(TSTART(close) - from) : 0;
    char bound[160];
    size_t at = 0;
    bound[0] = 0;
    for (uint32_t i = 0; i < sp->n && at < sizeof(bound) - 40; i++)
    {
        if (sp->is_value[i])
        {
            continue;
        }
        char ty[64];
        const Name *nm = name_at(sp->names[i]);
        at += (size_t)snprintf(bound + at, sizeof(bound) - at, "%s%.*s is %s", at ? ", " : "", (int)nm->len,
                               nm->start, type_str(sp->types[i], ty, sizeof(ty)));
    }
    int fl, line, col;
    const char *of = symbol_name(sp->of, &fl);
    source_pos(u->src, TSTART(TOK(u, NODE(u, call)->tok)), &line, &col);
    Unit *caller = &cx.units[sp->call_unit];
    diag_at(caller, sp->call_tok, "error", "'%.*s' asserts `%.*s`, which is false for this call%s%s (%s:%d)", fl, of,
            text, from, bound[0] ? ": " : "", bound, u->path, line);
}

static void error_goes_up(Check *c, uint32_t at, SymId fn);
static void stage_by_address(Check *c, NodeId arg, SymId fn);
static TypeId call_function(Check *c, NodeId id, uint32_t at, SymId first)
{
    if (NODE(c->u, id)->flags & AST_F_STAGED)
    {
        stage_by_address(c, NODE(c->u, id)->b, first);
    }
    if (fill_defaults(c, id, at, first, count_list(c->u, NODE(c->u, id)->b)))
    {
        check_args(c, NODE(c->u, id)->b, 0);
        c->u->refs[id] = 0;
        return T_NONE;
    }
    NodeId args = NODE(c->u, id)->b;
    int argc = count_list(c->u, args);
    SymId by_literal = select_by_literals(c, args, first, argc);
    SymId fn = by_literal                      ? by_literal
               : typed_overloads(first, argc) ? select_by_types(c, at, args, first, argc)
                                              : select_overload(c, at, first, argc);
    if (!fn && c->pretyped == 0 && typed_overloads(first, argc))
    {
        c->u->refs[id] = 0;
        return T_NONE; // reported, and its arguments are typed
    }
    if (fn && c->fn && cx.units[SYM(fn)->unit].is_manifest && !cx.units[SYM(c->fn)->unit].is_manifest)
    {
        // compile time only (docs/comptime.md §2.2): a body runs in the program
        const Token *t = TOK(c->u, at);
        diag_at(c->u, at, "error",
                "'%.*s' is declared in mod.modal, so it runs only in the compiler. To use its value here, "
                "bind it at module level: `name := %.*s(...)`",
                t->len, TSTART(t), t->len, TSTART(t));
    }
    if (fn && SYM(fn)->owner && SYM(fn)->owner == sema_std_type() && text_is(TOK(cx.units + SYM(fn)->unit, SYM(fn)->tok), "each"))
    {
        // a module-level binding of it was made into a struct before checking (module.c), or
        // reported there when it could not be
        if (c->fn || !c->u->errors)
        {
            diag_at(c->u, at, "error",
                    "type.each makes a struct while compiling: bind it at module level, "
                    "`grid := type.each(point, F: [1024]F)`, and use `grid` as a type");
        }
        c->u->refs[id] = 0;
        return T_NONE;
    }
    if (fn && module_std_build_fn(fn, "embed") && !c->u->is_build && (c->fn || !c->u->errors))
    {
        // a module-level binding of it became the file's bytes before checking (module.c)
        diag_at(c->u, at, "error",
                "embed reads a file while compiling: bind it at module level, "
                "`config := embed(\"data/config.json\")`, and use `config`");
        c->u->refs[id] = 0;
        return T_NONE;
    }
    if (fn && sema_is_generic(fn))
    {
        fn = specialize(c, fn, args, at); // `soma(point, p)`: soma made for point
        if (!fn)
        {
            for (NodeId a = args; a; a = NEXT(c->u, a))
            {
                if (NODE(c->u, a)->kind != AST_FN_LIT)
                {
                    check_expr(c, a); // (a literal is typed by the call that was reported: not again)
                }
            }
            return T_NONE;
        }
    }
    if (fn && count_contexts(c->u, fn) && argc < arity_of(fn))
    {
        fill_contexts(c, id, fn, at);
        args = NODE(c->u, id)->b;
    }
    check_args(c, args, fn);
    c->u->refs[id] = fn;
    if (fn)
    {
        constant_assert(c, id, fn);
    }
    pw_call(c, id, fn);
    vw_stores(c, id, fn); // a view given to a call that keeps it (R71)
    if (fn && sema_fn_fails(fn) && c->handled != id)
    {
        error_goes_up(c, at, fn); // `n := parse(s)`: an error of parse goes up
    }
    if (fn && sema_fn_nil(fn) && c->handled != id)
    {
        nil_not_taken(c, at, fn); // `n := find(k)`: nil has nowhere to go
    }
    note_edge(c, fn, (uint8_t)((sema_fn_fails(fn) && c->handled != id ? EE_ERRORS : 0) | (c->guard != id ? EE_PANICS : 0) |
                               (tail_jumps(c, id, fn) ? 0 : EE_GROWS) | EE_CALLS));
    if (fn && c->fn && cx.sym_names[fn] == cx.sym_names[c->fn] && SYM(fn)->owner == SYM(c->fn)->owner)
    {
        SYM(c->fn)->flags |= SYM_F_LOOPS; // the lowering inlines larger bodies into it
    }
    return fn ? fn_ret_type(c->u, fn) : T_NONE;
}

// Finds `name` among the members of struct `s`. Every member is reachable; a use from another
// domain makes the member public (note_use).
//
// A field and its accessor may share a name (`u8 n1` and `u8 n1(self: T): self.n1`). Which
// one is meant follows from the use: `x.n1(...)` is the method, `x.n1` is the field.
// A member used from another domain is public: visibility follows use (std.md §10). The
// record is what --sig prints and what the layout may rely on.
static void note_use(const Check *c, SymId member)
{
    if (cx.units[SYM(member)->unit].domain != c->u->domain)
    {
        SYM(member)->flags |= SYM_F_PUBLIC;
        audit_use(member, c->u->domain);
    }
}

static SymId find_member(Check *c, SymId s, uint32_t name_tok, int is_call)
{
    const Token *name = TOK(c->u, name_tok);
    int tlen;
    const char *type = symbol_name(s, &tlen);
    SymId member = scope_find_token(struct_scope(s), name);

    if (member && !is_call && SYM(member)->kind == SYM_METHOD) // `x.n1`: the field, not its accessor
    {
        for (SymId other = SYM(member)->next; other; other = SYM(other)->next)
        {
            int olen;
            const char *oname = symbol_name(other, &olen);
            if (SYM(other)->kind == SYM_FIELD && (uint32_t)olen == name->len &&
                memcmp(oname, TSTART(name), name->len) == 0)
            {
                member = other;
                break;
            }
        }
    }
    if (!member)
    {
        diag_at(c->u, name_tok, "error", "'%.*s' has no member '%.*s'", tlen, type, name->len,
                TSTART(name));
        return 0;
    }
    note_use(c, member);
    return member;
}

// ---- array methods (study, I1) ------------------------------------------------------------------
//
// `xs.f(args)` on an array is `f(xs, args)`, f a function of std/array.modal: the methods of an
// array are written in Modal, in std, and a program reaches them when it imports std.

static int array_receiver(TypeId t)
{
    if (type_kind(t) == T_PTR)
    {
        t = type_ref(t);
    }
    return type_kind(t) == T_ARRAY || type_kind(t) == T_SLICE;
}

// std/array.modal's and std/bytes.modal's units: loaded once a compilation (unit_load also knows
// them by their path), emptied by check_tables_reset.
static uint32_t std_array_id = UINT32_MAX, std_bytes_id = UINT32_MAX;

static const Unit *std_array_unit(void)
{
    if (std_array_id == UINT32_MAX)
    {
        Unit *a = module_std_file("array");
        std_array_id = a && !a->broken && a->scope ? a->id : UINT32_MAX - 1;
    }
    return std_array_id < cx.nunits ? &cx.units[std_array_id] : NULL;
}

static SymId std_array_function(const Token *name)
{
    const Unit *a = std_array_unit();
    SymId s = a ? scope_find_token(a->scope, name) : 0;
    return s && SYM(s)->kind == SYM_METHOD ? s : 0;
}

// std/bytes.modal's: the same functions for a []u8, whose length only the run knows.
static SymId std_bytes_function(const Token *name)
{
    if (std_bytes_id == UINT32_MAX)
    {
        Unit *b = module_std_file("bytes");
        std_bytes_id = b && !b->broken && b->scope ? b->id : UINT32_MAX - 1;
    }
    const Unit *b = std_bytes_id < cx.nunits ? &cx.units[std_bytes_id] : NULL;
    SymId s = b ? scope_find_token(b->scope, name) : 0;
    return s && SYM(s)->kind == SYM_METHOD ? s : 0;
}

// The function a stage of a value of type t names (`s.(each(f))`): array.modal's for an array,
// bytes.modal's for a []u8; 0 when there is none.
// For a struct a type function made (`vec(u8)`, or a reference to one): the function `name` of the
// file that declares the type function (std/vec.modal's push), as array.modal's are an array's.
static SymId type_fn_function(TypeId t, const Token *name)
{
    t = type_kind(t) == T_PTR ? type_ref(t) : t;
    const TypeId *made;
    uint32_t n;
    SymId fn = type_kind(t) == T_STRUCT ? module_type_fn_of(type_ref(t), &made, &n) : 0;
    SymId s = fn ? scope_find_token(cx.units[SYM(fn)->unit].scope, name) : 0;
    return s && SYM(s)->kind == SYM_METHOD ? s : 0;
}

static SymId stage_function(TypeId t, const Token *name)
{
    return t == T_STR ? std_bytes_function(name) : array_receiver(t) ? std_array_function(name)
                                                                     : type_fn_function(t, name);
}

// The call's arguments laid out again as consecutive nodes, `receiver` first (the old ones are
// left inert).
static void receiver_first(Check *c, NodeId call, NodeId receiver)
{
    Unit *u = c->u;
    AstNode args[257];
    int n = 0;
    args[n++] = *NODE(u, receiver);
    for (NodeId a = NODE(u, call)->b; a && n < 257; a = NEXT(u, a))
    {
        args[n++] = *NODE(u, a);
    }
    NodeId first = (NodeId)u->nodes.size;
    for (int i = 0; i < n; i++)
    {
        args[i].flags = (uint8_t)((args[i].flags & ~AST_F_LAST) | (i + 1 == n ? AST_F_LAST : 0));
        node_append(u, args[i]);
    }
    NODE(u, call)->b = first;
    side_tables(u, first);
    u->types[first] = u->types[receiver]; // checked already
    u->refs[first] = u->refs[receiver];
}

// The struct a value of this type gives access to, or 0.
static SymId struct_of(TypeId t)
{
    TypeKind k = type_kind(t);
    if (k == T_PTR)
    {
        t = type_ref(t);
        k = type_kind(t);
    }
    return (k == T_STRUCT || k == T_TYPE) ? type_ref(t) : 0;
}

// `xs.(each(f))`: a stage that is a call, its function no free one but an array's method, is that
// method on the stage's value, `each(xs, f)` (study, I1; R19 did it for a name alone). The parser
// made `xs.(g())` a match of one `_` arm that runs g after xs; this one becomes the call.
static int stage_method(Check *c, NodeId id)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    if (n->aux || !n->a || NEXT(u, n->a) || !n->b || NEXT(u, n->b))
    {
        return 0;
    }
    const AstNode *arm = NODE(u, n->b);
    NodeId call = arm->b;
    if (NODE(u, arm->a)->kind != AST_PATTERN || NODE(u, arm->a)->aux != PAT_ANY || NODE(u, call)->kind != AST_CALL ||
        NODE(u, NODE(u, call)->a)->kind != AST_IDENT || NODE(u, call)->tok != n->tok)
    {
        return 0;
    }
    const Token *name = TOK(u, NODE(u, NODE(u, call)->a)->tok);
    SymId sym;
    TypeId type;
    if (find_name(c, name, &sym, &type) != NAME_MISSING)
    {
        return 0;
    }
    NodeId value = n->a;
    if (!stage_function(check_expr(c, value), name))
    {
        return 0;
    }
    receiver_first(c, call, value);
    AstNode *g = NODE(u, id); // the call itself, in the match's place (a `.(nil: ...)` after it sees a call)
    uint8_t last = g->flags & AST_F_LAST;
    *g = *NODE(u, call);
    g->flags = (uint8_t)((g->flags & ~AST_F_LAST) | last);
    return 1;
}

// `xs.(push: v)`: a stage of one arm whose pattern names a function, not a value, is that
// function given the stage's value and then the arm's, `push(xs, v)` (the owner, after R40; a
// name alone, `xs.(pop)`, is already `pop(xs)`). A name of a value stays a pattern:
// `n.(limit: 0)` takes n when it equals limit. The function is a free one, or std's for the
// value's type (array.modal's, bytes.modal's), as for `xs.(each(f))`.
static int stage_call_arm(Check *c, NodeId id)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    if (!(n->aux & MATCH_STAGE) || !n->a || NEXT(u, n->a) || !n->b)
    {
        return 0;
    }
    const AstNode *arm = NODE(u, n->b);
    if (arm->kind != AST_ARM || !arm->a || NEXT(u, arm->a) || !arm->b)
    {
        return 0;
    }
    const AstNode *pn = NODE(u, arm->a);
    if (pn->kind != AST_PATTERN || pn->aux != PAT_NAME || !pn->a || NODE(u, pn->a)->kind != AST_IDENT)
    {
        return 0;
    }
    const Token *name = TOK(u, NODE(u, pn->a)->tok);
    SymId sym;
    TypeId type;
    NameKind k = find_name(c, name, &sym, &type);
    if (k == NAME_SYMBOL && SYM(sym)->kind == SYM_IMPORT && module_binding_function(sym))
    {
        sym = module_binding_function(sym);
    }
    int function = (k == NAME_SYMBOL || k == NAME_MEMBER) && SYM(sym)->kind == SYM_METHOD;
    NodeId value = n->a;
    // std's, by its name alone: the value is not checked here, since an arm after it may be what
    // takes its error (`parse(s).(error: 5)`); `error` and `nil` are the patterns of those arms
    if (!function && !(k == NAME_MISSING && !text_is(name, "error") && !text_is(name, "nil") &&
                       (std_array_function(name) || std_bytes_function(name) ||
                        // `xs.(push: v)` of a `vec(u8)`: a name (or a field) is checked first, for its type
                        ((NODE(u, value)->kind == AST_IDENT || NODE(u, value)->kind == AST_SELECTOR) &&
                         type_fn_function(check_expr(c, value), name)))))
    {
        return 0;
    }
    check_expr(c, value);
    NodeId given = arm->b;
    NodeId callee = node_append(u, (AstNode){.kind = AST_IDENT, .tok = NODE(u, pn->a)->tok, .flags = AST_F_LAST});
    AstNode first = *NODE(u, value), second = *NODE(u, given);
    first.flags = (uint8_t)(first.flags & ~AST_F_LAST);
    second.flags = (uint8_t)(second.flags | AST_F_LAST);
    NodeId args = node_append(u, first);
    node_append(u, second);
    side_tables(u, callee);
    u->types[args] = u->types[value]; // checked already
    u->refs[args] = u->refs[value];
    AstNode call = {.kind = AST_CALL, .flags = AST_F_LAST | AST_F_STAGED, .tok = NODE(u, pn->a)->tok, .a = callee,
                    .b = args};
    NodeId rest = NEXT(u, n->b);
    if (rest) // `xs.(find: f).(nil: 0)`: the chain's other arms take the call's value
    {
        NodeId made = node_append(u, call);
        side_tables(u, made);
        NODE(u, id)->a = made;
        NODE(u, id)->b = rest;
        return 2;
    }
    AstNode *g = NODE(u, id); // the call, in the match's place
    call.flags = (uint8_t)((g->flags & AST_F_LAST) | AST_F_STAGED);
    *g = call;
    return 1;
}

// `xs.(push: v)`, `xs.(pop)`: when the function takes a reference first (`push(xs: *vec(T), v:
// T)`), the stage gives it the value's place, `push(&xs, v)`, as a method call would (the owner:
// the stage is how std's functions are reached, R50). Only a place (a name, a field, an element)
// of a struct or an array; a reference is given as it is.
static void stage_by_address(Check *c, NodeId arg, SymId fn)
{
    Unit *u = c->u;
    Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(u, fn);
    AstNodeKind k = arg ? NODE(u, arg)->kind : AST_NONE;
    if (!p || !NODE(home, p)->a || NODE(home, NODE(home, p)->a)->kind != AST_TYPE_PTR ||
        (k != AST_IDENT && k != AST_SELECTOR && k != AST_INDEX))
    {
        return;
    }
    TypeId at = check_expr(c, arg);
    if (type_kind(at) != T_STRUCT && type_kind(at) != T_ARRAY)
    {
        return;
    }
    AstNode copy = *NODE(u, arg);
    copy.flags |= AST_F_LAST;
    NodeId inner = node_append(u, copy);
    side_tables(u, inner);
    u->types[inner] = u->types[arg];
    u->refs[inner] = u->refs[arg];
    AstNode *w = NODE(u, arg);
    *w = (AstNode){.kind = AST_UNARY_OP, .tok = u->amp_tok, .a = inner, .flags = (uint8_t)(w->flags & AST_F_LAST)};
    u->refs[arg] = 0;
    u->types[arg] = type_make(T_PTR, at);
}

static TypeId check_call(Check *c, NodeId id)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    NodeId callee = n->a;
    NodeId args = n->b;
    const AstNode *cn = NODE(u, callee);

    cx.calls_resolved += !u->in_std; // (the ok line counts the program's files: see sema_check_bodies)

    if (cn->kind == AST_IDENT)
    {
        SymId sym;
        TypeId type;
        const Token *t = TOK(u, cn->tok);
        NameKind kind = find_name(c, t, &sym, &type);
        SymId tfn = kind == NAME_SYMBOL && SYM(sym)->kind == SYM_IMPORT ? module_binding_target(sym) : sym;
        if (kind == NAME_SYMBOL && tfn && SYM(tfn)->kind == SYM_TYPEFN)
        {
            // `sizeof(pair(u8))`: a type function given types names the struct it makes, as `point` does
            TypeId given[8];
            uint32_t ng = 0;
            for (NodeId a = args; a; a = NEXT(u, a))
            {
                check_type_name(c, a);
                TypeId at = sema_named_type(u, a);
                if (at == T_NONE || ng == 8)
                {
                    diag_at(u, NODE(u, a)->tok, "error", "a type function is given types: `%.*s(u8)`", t->len,
                            TSTART(t));
                    return T_NONE;
                }
                given[ng++] = at;
            }
            SymId made = module_type_fn(u, cn->tok, tfn, given, ng);
            if (!made)
            {
                return T_NONE;
            }
            u->refs[id] = made;
            return symbol_type(c, made);
        }

        if (kind == NAME_MISSING && args && NODE(u, args)->tok < cn->tok) // `xs.(sum)`: the stage's value first
        {
            SymId fn = stage_function(check_expr(c, args), t);
            if (fn)
            {
                u->refs[callee] = fn; // an array's method, as in `xs.sum()` (study, I1)
                set_type(c, callee, type_make(T_FUNC, fn));
                return call_function(c, id, cn->tok, fn);
            }
        }
        if (kind == NAME_MISSING)
        {
            report_missing(c, cn->tok, 1);
            check_args(c, args, 0);
            return T_NONE;
        }
        if (kind == NAME_SYMBOL || kind == NAME_MEMBER)
        {
            u->refs[callee] = sym;
            if (type_is_int(alias_type(sym))) // `id(x)`, with `id: u64`
            {
                NODE(u, id)->aux = PRIM_CONVERT;
                return check_convert(c, id, cn->tok, alias_type(sym));
            }
            SymId as = SYM(sym)->kind == SYM_STRUCT ? sym
                       : SYM(sym)->kind == SYM_IMPORT && module_binding_target(sym) &&
                               SYM(module_binding_target(sym))->kind == SYM_STRUCT
                           ? module_binding_target(sym)
                           : 0;
            if (as && args && !NEXT(u, args))
            {
                TypeId at = check_expr(c, args);
                if (sema_is_any_ref(at)) // `point(a)`: what a points to, as a point
                {
                    NODE(u, id)->aux = PRIM_UNANY;
                    note_panic(c, PANIC_ANYTYPE);
                    u->refs[id] = as;
                    set_type(c, callee, T_EXTERN);
                    return type_make(T_PTR, type_make(T_STRUCT, as));
                }
                int tl;
                const char *tn = symbol_name(as, &tl);
                diag_at(u, cn->tok, "error",
                        "'%.*s' is a type, not a function. `%.*s(a)` takes an *any and gives its *%.*s back; to "
                        "create one, write a literal `%.*s{ ... }` or call a constructor `%.*s.new()`",
                        tl, tn, tl, tn, tl, tn, tl, tn, tl, tn);
                return T_NONE;
            }
            if (SYM(sym)->kind == SYM_METHOD)
            {
                set_type(c, callee, type_make(T_FUNC, sym));
                return call_function(c, id, cn->tok, sym);
            }
            if (SYM(sym)->kind == SYM_STRUCT)
            {
                diag_at(u, cn->tok, "error",
                        "'%.*s' is a type, not a function. To create one, call a constructor "
                        "on it: `%.*s.new()`",
                        t->len, TSTART(t), t->len, TSTART(t));
                check_args(c, args, 0);
                return T_NONE;
            }
            if (SYM(sym)->kind != SYM_IMPORT && value_type(c->u, sym) != T_EXTERN)
            {
                diag_at(u, cn->tok, "error", "'%.*s' is not a function", t->len, TSTART(t));
                check_args(c, args, 0);
                return T_NONE;
            }
            if (text_is(t, "panic") && SYM(sym)->kind == SYM_IMPORT && !module_binding_function(sym))
            {
                NODE(u, id)->aux = PRIM_TRAP; // `panic := import("std").panic`: a module, and `panic("why")`
                set_type(c, callee, T_EXTERN);
                return check_trap(c, id, cn->tok);
            }
            // `assert := import("std").assert`: a binding that names a function is that function
            SymId bound = SYM(sym)->kind == SYM_IMPORT && sema_std_member(u, sym) == STD_NONE
                              ? module_binding_function(sym)
                              : 0;
            if (bound)
            {
                set_type(c, callee, type_make(T_FUNC, bound));
                return call_function(c, id, cn->tok, bound);
            }
        }
        else if (kind == NAME_LOCAL && type_kind(type) == T_FUNC && c->found_call)
        {
            SymId fn = type_ref(type); // `a := loop(u64, 1)`; `a()`: that call, with those arguments
            if (args)
            {
                diag_at(u, cn->tok, "error",
                        "'%.*s' holds a call with its arguments already given: call it with none, `%.*s()`",
                        t->len, TSTART(t), t->len, TSTART(t));
                check_args(c, args, 0);
            }
            set_type(c, callee, type);
            u->refs[id] = fn;
            NODE(u, id)->aux = PRIM_BOUND;
            note_call(c, fn);
            return fn_ret_type(u, fn);
        }
        else if (kind == NAME_LOCAL && type_kind(type) == T_FUNC)
        {
            check_waiting_literal(c, type_ref(type), args); // `(0..10) { ... }`: typed by this call
            return call_function(c, id, cn->tok, type_ref(type)); // f := double; f(1)
        }
        else if (kind == NAME_LOCAL && type != T_EXTERN && type != T_NONE)
        {
            diag_at(u, cn->tok, "error", "'%.*s' is not a function", t->len, TSTART(t));
        }
        set_type(c, callee, T_EXTERN);
        int member = kind == NAME_BUILTIN ? STD_NONE : sema_std_member(u, sym);
        NODE(u, id)->aux = PRIM_NONE;
        if (kind == NAME_BUILTIN && t->kind != TOK_WRITE)
        {
            int query = text_is(t, "sizeof")     ? PRIM_SIZEOF
                        : text_is(t, "alignof")  ? PRIM_ALIGNOF
                        : text_is(t, "offsetof") ? PRIM_OFFSETOF
                        : text_is(t, "fieldsof") ? PRIM_FIELDSOF
                        : text_is(t, "typeof")   ? PRIM_TYPEID
                                                 : PRIM_NONE;
            if (query != PRIM_NONE)
            {
                NODE(u, id)->aux = (uint8_t)query;
                return check_type_query(c, id, cn->tok, query);
            }
            if (text_is(t, "load"))
            {
                NODE(u, id)->aux = PRIM_LOAD;
                return check_load(c, id, cn->tok);
            }
            if (text_is(t, "trap") || text_is(t, "panic"))
            {
                NODE(u, id)->aux = PRIM_TRAP; // `panic("why")`: panic.raised (guards.md §5)
                return check_trap(c, id, cn->tok);
            }
            TypeId to = prim_type(t);
            if (type_is_int(to))
            {
                NODE(u, id)->aux = PRIM_CONVERT;
                return check_convert(c, id, cn->tok, to);
            }
        }
        if (member == STD_SYS_PUT)
        {
            check_sys_put(c, id, cn->tok);
            return T_VOID;
        }
        if (member == STD_SYS_CALL)
        {
            check_sys_call(c, id, cn->tok);
            return T_I64;
        }
        if (kind == NAME_BUILTIN || member == STD_PRINT) // write(...) and std's print
        {
            route_output(c, id, cn->tok);
            check_args(c, NODE(u, id)->b, 0);
            return T_VOID;
        }
        check_args(c, args, 0);
        return T_EXTERN;
    }

    if (cn->kind == AST_SELECTOR)
    {
        TypeId base = (is_self_node(u, cn->a) && c->has_self) ? set_type(c, cn->a, self_type(c))
                                                              : check_expr(c, cn->a);
        SymId s = struct_of(base);
        const Token *name = TOK(u, cn->tok);

        SymId tf = s && !scope_find_token(scope_at(SYM(s)->scope_ref), name) ? type_fn_function(base, name) : 0;
        if (tf)
        {
            // `xs.push(v)` of a `vec(u8)`: the same call as the stage `xs.(push: v)`, push(&xs, v),
            // with the function of the file that declares vec (the owner, after R51). Not a method
            // the type holds: another way to write the call.
            receiver_first(c, id, cn->a);
            AstNode *cl = NODE(u, callee);
            *cl = (AstNode){.kind = AST_IDENT, .tok = cl->tok, .flags = cl->flags};
            u->refs[callee] = tf;
            set_type(c, callee, type_make(T_FUNC, tf));
            NODE(u, id)->flags |= AST_F_STAGED;
            return call_function(c, id, NODE(u, callee)->tok, tf);
        }
        if (s)
        {
            SymId member = find_member(c, s, cn->tok, 1);
            if (member && SYM(member)->kind != SYM_METHOD)
            {
                diag_at(u, cn->tok, "error", "'%.*s' is a field, not a method", name->len,
                        TSTART(name));
                member = 0;
            }
            if (!member)
            {
                check_args(c, args, 0);
                return T_NONE;
            }
            u->refs[callee] = member;
            set_type(c, callee, type_make(T_FUNC, member));
            return call_function(c, id, cn->tok, member);
        }
        if (base == T_MODULE) // `self.f()` in a module-level function: a name of the module
        {
            SymId member = scope_find_token(u->scope, name);
            if (!member)
            {
                diag_at(u, cn->tok, "error", "'%.*s' has no member '%.*s'", u->name_len, u->name,
                        name->len, TSTART(name));
            }
            else if (SYM(member)->kind == SYM_METHOD)
            {
                u->refs[callee] = member;
                return call_function(c, id, cn->tok, member);
            }
        }
        else if (base == T_EXTERN)
        {
            // `util.twice(2)`: a function of an imported module, checked like a local one; and
            // `io.say(3)`, a name a domain's mod.modal binds to a function (`say := import(...).say`).
            SymId member = module_member(u, cn->a, cn->tok);
            if (member && SYM(member)->kind == SYM_IMPORT && sema_std_member(u, member) == STD_NONE &&
                module_binding_function(member))
            {
                member = module_binding_function(member);
            }
            if (member && SYM(member)->kind == SYM_METHOD)
            {
                u->refs[callee] = member;
                set_type(c, callee, type_make(T_FUNC, member));
                return call_function(c, id, cn->tok, member);
            }
        }
        else if (base != T_NONE && stage_function(base, name))
        {
            // The language's arrays ([N]T, []T, []u8) are raw: no methods (the owner, R39). std's
            // functions over them are reached through a stage, `xs.(each(f))`.
            char got[64];
            const Token *v = TOK(u, NODE(u, cn->a)->tok);
            diag_at(u, cn->tok, "error",
                    "%s is one of the language's arrays, which have no methods: std's '%.*s' takes it "
                    "through a stage, `%.*s.(%.*s(...))`",
                    type_str(base, got, sizeof(got)), name->len, TSTART(name), v->len, TSTART(v), name->len,
                    TSTART(name));
            cx.quiet++; // (its literal, untyped without the function: nothing more to say about it)
            check_args(c, args, 0);
            cx.quiet--;
            return T_NONE;
        }
        else if (base != T_NONE)
        {
            char got[64];
            diag_at(u, cn->tok, "error", "a value of type %s has no method '%.*s'",
                    type_str(base, got, sizeof(got)), name->len, TSTART(name));
        }
        check_args(c, args, 0);
        return base == T_NONE ? T_NONE : T_EXTERN;
    }

    check_expr(c, callee);
    check_args(c, args, 0);
    return T_EXTERN;
}

// ---- expressions and statements --------------------------------------------------------------

// `for x: xs { }`, `for i, x: xs { }`, `for i: lo..hi { }` (study, I1). A range takes lo, lo + 1,
// ... hi, both ends included as in an arm (`0..9`), and nothing when lo > hi; its name has the
// ends' type (two literals: u64, or i64 when one is negative). A collection is an array, a
// `[]T` or a []u8, read by name (it is read again each turn): its index runs from 0 to its
// length, and `x := xs[i]` binds each element. The index is the name written, or one no program
// can write; either way no caller passes it, and an array's index needs no bounds check.
static TypeId check_for(Check *c, NodeId id)
{
    Unit *u = c->u;
    NodeId head = NODE(u, id)->a;
    NodeId what = NODE(u, head)->a;
    int names = NODE(u, id)->aux;
    uint32_t for_tok = NODE(u, id)->tok, first = for_tok + 1, second = for_tok + 3;
    const AstNode *w = NODE(u, what);
    int range = w->kind == AST_BIN_OP && TOK(u, w->tok)->kind == TOK_DOTDOT;
    int saved_count = c->nlocals, saved_base = c->block_base;
    c->block_base = c->nlocals;
    if (range)
    {
        TypeId lo = check_expr(c, w->a), hi = check_expr(c, w->b), t = T_NONE;
        char a[64], b[64];
        Exact k;
        if (names == 2)
        {
            diag_at(u, second, "error", "a range gives one name, its value: `for i: 0..9 { ... }`");
        }
        if (lo == T_NONE || hi == T_NONE)
        {
            t = T_NONE;
        }
        else if (!type_is_int(lo) || !type_is_int(hi))
        {
            diag_at(u, w->tok, "error", "a range's ends are integers, not %s and %s", type_str(lo, a, sizeof(a)),
                    type_str(hi, b, sizeof(b)));
        }
        else if (lo == T_INT_LIT && hi == T_INT_LIT)
        {
            t = (exact_value(u, w->a, &k) && k < 0) || (exact_value(u, w->b, &k) && k < 0) ? T_I64 : T_U64;
        }
        else if (lo == T_INT_LIT || hi == T_INT_LIT)
        {
            t = lo == T_INT_LIT ? hi : lo;
            check_bounds(c, lo == T_INT_LIT ? w->a : w->b, t);
        }
        else if (fits(lo, hi) || ((lo == T_INT || lo == T_I32) && (hi == T_INT || hi == T_I32)))
        {
            t = lo;
        }
        else
        {
            diag_at(u, w->tok, "error", "a range's ends have one type, not %s and %s: convert one (`u64(x)`)",
                    type_str(lo, a, sizeof(a)), type_str(hi, b, sizeof(b)));
        }
        set_type(c, what, t);
        set_type(c, head, t);
        push_local(c, first, t == T_NONE ? T_U64 : t, 0);
    }
    else
    {
        TypeId xt = check_expr(c, what);
        if (sema_body_field(xt)) // `for x: xs` of a vec: its body
        {
            xt = to_body(c, head, xt);
            what = NODE(u, head)->a;
        }
        TypeId at = type_kind(xt) == T_PTR ? type_ref(xt) : xt;
        TypeId elem = at == T_STR ? T_U8
                      : type_kind(at) == T_ARRAY || type_kind(at) == T_SLICE || type_is_slice(at) ? type_ref(at)
                                                                                                         : T_NONE;
        if (xt != T_NONE && xt != T_EXTERN && elem == T_NONE)
        {
            char got[64];
            diag_at(u, w->tok, "error", "for walks an array, a []u8 or a range (`lo..hi`), not %s",
                    type_str(xt, got, sizeof(got)));
        }
        else if (elem != T_NONE && w->kind != AST_IDENT && w->kind != AST_SELECTOR)
        {
            diag_at(u, w->tok, "error", "for reads what it walks by name, each turn: bind it first "
                                        "(`xs := f()`, then `for x: xs { ... }`)");
            elem = T_NONE;
        }
        set_type(c, head, T_U64);
        uint32_t index_tok = names == 2 ? first : for_tok;
        push_local(c, index_tok, T_U64, 0);
        if (type_kind(at) == T_ARRAY)
        {
            c->locals[c->nlocals - 1].below = type_len(at); // xs[i]: in range
        }
        if (elem != T_NONE)
        {
            if (!NODE(u, head)->b) // `x := xs[i]`, made once (a body checked again keeps it)
            {
                NodeId ix = node_append(u, (AstNode){.kind = AST_IDENT, .tok = index_tok, .flags = AST_F_LAST});
                node_append(u, (AstNode){.kind = AST_INDEX, .tok = for_tok, .a = what, .b = ix, .flags = AST_F_LAST});
                node_append(u, (AstNode){.kind = AST_DEFINE, .tok = names == 2 ? second : first, .a = ix + 1,
                                         .flags = AST_F_LAST});
                side_tables(u, ix);
                NODE(u, head)->b = ix + 2;
            }
            c->mv_for = 1;
            check_expr(c, NODE(u, head)->b);
            c->mv_for = 0;
        }
    }
    for (int k = saved_count; k < c->nlocals; k++)
    {
        c->locals[k].bound = 2; // the loop's names: the loop moves them on
    }
    int saved_loop = c->loop_base;
    c->loop_base = saved_count; // a local from before the loop moved in its body: an error
    check_expr(c, NODE(u, id)->b);
    c->loop_base = saved_loop;
    c->nlocals = saved_count;
    c->block_base = saved_base;
    return T_VOID;
}


// The first field `==` of a struct cannot compare: its type, and its path (`in.name`) in path;
// T_NONE when every one is a number, a bool, a struct of those or an array of them. An owner is
// not compared (*owner 1). `==` reads every field: one nothing else reads keeps its bytes
// (std.md §10, layout.c), and the program is compiled again if it was laid out without them.
static int mv_owner(TypeId t);
static TypeId struct_eq_refusal(TypeId t, char *path, size_t size, int *owner)
{
    while (type_kind(t) == T_ARRAY)
    {
        t = type_ref(t);
    }
    if (type_is_int(t) || t == T_BOOL)
    {
        return T_NONE;
    }
    if (type_kind(t) != T_STRUCT)
    {
        return t;
    }
    SymId st = type_ref(t);
    Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL)
        {
            continue;
        }
        const Token *f = TOK(home, NODE(home, m)->tok);
        TypeId ft = sema_type_of(home, NODE(home, m)->a, st);
        char inner[200] = "";
        TypeId bad = mv_owner(ft) ? ft : struct_eq_refusal(ft, inner, sizeof(inner), owner);
        if (bad == ft && mv_owner(ft))
        {
            *owner = 1; // an owner (R60): its memory is its own, whatever two of them hold
        }
        if (bad == T_NONE)
        {
            layout_member_compared(st, m);
            if (opt.code_cache && !capture_mir)
            {
                card_compared = (CardCompared *)grow(card_compared, &card_compared_cap, card_ncompared + 1,
                                                     sizeof(CardCompared));
                card_compared[card_ncompared++] = (CardCompared){st, m};
            }
        }
        if (bad != T_NONE)
        {
            if (NODE(home, m)->aux == FIELD_BODY)
            {
                snprintf(path, size, "<body>%s%s", *inner ? "." : "", inner);
            }
            else
            {
                snprintf(path, size, "%.*s%s%s", (int)f->len, TSTART(f), *inner ? "." : "", inner);
            }
            return bad;
        }
    }
    return T_NONE;
}

static TypeId check_binary(Check *c, const AstNode *n)
{
    TypeId l = check_expr(c, n->a);
    TypeId r = check_expr(c, n->b);
    TokenKind op = (TokenKind)TOK(c->u, n->tok)->kind;
    int compare = op == TOK_CMP || op == TOK_NEQ || op == TOK_LT || op == TOK_GT || op == TOK_LE ||
                  op == TOK_GE;
    int logic = op == TOK_AND || op == TOK_OR;

    if (l == T_NONE || r == T_NONE)
    {
        return T_NONE;
    }
    if (l == T_EXTERN || r == T_EXTERN)
    {
        return (compare || logic) ? T_BOOL : T_EXTERN;
    }

    // `<` `>` `<=` `>=` order numbers; bools, strings and structs have no order.
    int order = op == TOK_LT || op == TOK_GT || op == TOK_LE || op == TOK_GE;
    // Two integers of any widths and signs compare by their values, exactly (study, «Iteração»):
    // `i32 -1 < u32 0` is true. Arithmetic and assignment stay explicit.
    int ints = type_is_int(l) && type_is_int(r);
    int ok = logic     ? (l == T_BOOL && r == T_BOOL)
             : order   ? ints
             : compare ? (ints || fits(l, r) || fits(r, l))
                       : (type_is_int(l) && type_is_int(r) && fits(l, r));
    if (!ok)
    {
        char a[64], b[64];
        const Token *t = TOK(c->u, n->tok);
        diag_at(c->u, n->tok, "error", "'%.*s' cannot be applied to %s and %s", t->len, TSTART(t),
                type_str(l, a, sizeof(a)), type_str(r, b, sizeof(b)));
        return T_NONE;
    }
    // `==` of two views (a []u8, `[..]T`, an array): equal lengths and equal bytes, so only
    // elements whose bytes are their value (numbers, bools; a struct has padding).
    if (compare && (type_is_slice(l) || type_is_slice(r) || (type_kind(l) == T_ARRAY && type_kind(r) == T_ARRAY)))
    {
        TypeId elem = type_ref(type_is_slice(l) || type_kind(l) == T_ARRAY ? l : r);
        if (!type_is_int(elem) && elem != T_BOOL)
        {
            char a[64], b[64];
            const Token *t = TOK(c->u, n->tok);
            diag_at(c->u, n->tok, "error",
                    "'%.*s' cannot be applied to %s and %s: two views are equal when their bytes are, which "
                    "holds for numbers and bools only. Compare the elements one by one (for)",
                    t->len, TSTART(t), type_str(l, a, sizeof(a)), type_str(r, b, sizeof(b)));
            return T_NONE;
        }
    }
    // `==` of two structs: field by field, when every field is a number, a bool, a struct of
    // those or an array of them (a view or an owner has no one meaning of equal).
    if (compare && type_kind(l) == T_STRUCT && type_kind(r) == T_STRUCT)
    {
        char path[200] = "", what[64], a[64];
        int owner = 0;
        TypeId bad = struct_eq_refusal(l, path, sizeof(path), &owner);
        const Token *t = TOK(c->u, n->tok);
        if (bad != T_NONE && owner)
        {
            diag_at(c->u, n->tok, "error",
                    "'%.*s' compares two %s field by field: numbers, bools, structs and arrays of those. "
                    "Its field '%s' is %s, an owner of its memory: compare the fields one by one",
                    t->len, TSTART(t), type_str(l, a, sizeof(a)), path, type_str(bad, what, sizeof(what)));
            return T_BOOL;
        }
        if (bad != T_NONE)
        {
            diag_at(c->u, n->tok, "error",
                    "'%.*s' compares two %s field by field: numbers, bools, structs and arrays of those. "
                    "Its field '%s' is %s: compare the fields one by one",
                    t->len, TSTART(t), type_str(l, a, sizeof(a)), path, type_str(bad, what, sizeof(what)));
            return T_BOOL;
        }
    }
    Exact divisor;
    if (op == TOK_SLASH && exact_value(c->u, n->b, &divisor) && divisor == 0)
    {
        diag_at(c->u, NODE(c->u, n->b)->tok, "error", "division by zero");
        return T_NONE;
    }
    if (op == TOK_SLASH && !(exact_value(c->u, n->b, &divisor) && divisor != 0) &&
        !(NODE(c->u, n->b)->kind == AST_IDENT && (NODE(c->u, n->b)->aux & IDENT_NONZERO)))
    {
        note_panic(c, PANIC_DIVISION); // a divisor the compiler cannot prove not zero
    }
    if (l == T_INT_LIT && r != T_INT_LIT)
    {
        check_bounds(c, n->a, r);
    }
    else if (r == T_INT_LIT && l != T_INT_LIT)
    {
        check_bounds(c, n->b, l);
    }
    if (compare || logic)
    {
        return T_BOOL;
    }
    return l == T_INT_LIT ? r : l;
}

// The domain's configuration (`max_ram`) and the target's facts (`target.os`) are compile-time
// values (docs/comptime.md §2.2): a module-level position reads them; a body cannot, since a
// function that did would be compile time only. The error says how to use one there.
static void compile_time_value(Check *c, SymId s, uint32_t tok)
{
    const Unit *home = &cx.units[SYM(s)->unit];
    if (!c->fn || SYM(s)->kind != SYM_CONST || (!home->provided && !home->is_manifest) ||
        cx.units[SYM(c->fn)->unit].is_manifest)
    {
        return;
    }
    const Token *t = TOK(c->u, tok);
    diag_at(c->u, tok, "error",
            "'%.*s' is %s, a compile-time value: a function body cannot read it. Give its value a "
            "name at module level (`n := ... %.*s ...`) and use that name here",
            t->len, TSTART(t), home->provided ? "a fact of the target" : "configuration of the domain",
            t->len, TSTART(t));
}

// A struct's nameless field, its body (FIELD_BODY): of t, a struct or a reference to one. 0 if none.
SymId sema_body_field(TypeId t)
{
    if (type_kind(t) == T_PTR)
    {
        t = type_ref(t);
    }
    if (type_kind(t) != T_STRUCT)
    {
        return 0;
    }
    SymId st = type_ref(t);
    const Unit *h = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(h, SYM(st)->decl)->a; m; m = NEXT(h, m))
    {
        if (NODE(h, m)->kind == AST_FIELD_DECL && NODE(h, m)->aux == FIELD_BODY)
        {
            SymId s = scope_find_token(struct_scope(st), TOK(h, NODE(h, m)->tok));
            while (s && SYM(s)->kind != SYM_FIELD)
            {
                s = SYM(s)->next;
            }
            return s;
        }
    }
    return 0;
}

// `xs` whose type is a struct with a body, where an array or a slice is read (`xs[i]`, `xs.len`,
// `xs[a..]`, `for x: xs`): the body instead. A selector is put between the node holding it (in
// parent's `a`) and it, so every backend reads the field as it reads any. Returns the body's type, or
// the value's own when it has none.
static TypeId to_body(Check *c, NodeId parent, TypeId type)
{
    Unit *u = c->u;
    SymId body = sema_body_field(type);
    if (!body)
    {
        return type;
    }
    NodeId base = NODE(u, parent)->a;
    NodeId sel = node_append(u, (AstNode){.kind = AST_SELECTOR, .tok = NODE(u, base)->tok, .a = base,
                                          .aux = SELECTOR_BODY, .flags = AST_F_LAST}); // (no sibling)
    side_tables(u, sel);
    TypeId bt = sema_value_type(&cx.units[SYM(body)->unit], body);
    u->refs[sel] = body;
    u->types[sel] = bt;
    NODE(u, parent)->a = sel;
    return bt;
}

static TypeId check_selector(Check *c, NodeId id)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    const Token *name = TOK(u, n->tok);
    if (n->aux & SELECTOR_BODY) // put by to_body: checked already
    {
        return u->types[id];
    }
    TypeId base = (is_self_node(u, n->a) && c->has_self && !c->self_side) ? set_type(c, n->a, self_type(c))
                                                         : check_expr(c, n->a);
    if ((text_is(name, "len") || text_is(name, "at")) && sema_body_field(base) && struct_of(base) &&
        !scope_find_token(scope_at(SYM(struct_of(base))->scope_ref), name))
    {
        base = to_body(c, id, base);
        n = NODE(u, id);
    }
    SymId s = struct_of(base);
    if (cx.unions && sema_is_union(s) && scope_find_token(struct_scope(s), name) &&
        SYM(scope_find_token(struct_scope(s), name))->kind == SYM_FIELD)
    {
        int len;
        const char *un = symbol_name(s, &len);
        diag_at(u, n->tok, "error", "which side of '%.*s' is there is known only when it runs: open it, "
                "`if v { %.*s: ... }`, and v is its %.*s inside that arm", len, un, name->len, TSTART(name), name->len,
                TSTART(name));
        return T_NONE;
    }
    if (text_is(name, "len") && (base == T_STR || type_kind(base) == T_ARRAY || type_is_slice(base) ||
                                 (type_kind(base) == T_PTR && type_kind(type_ref(base)) == T_ARRAY)))
    {
        return T_U64; // every collection's length (an array's: a constant)
    }
    if (text_is(name, "at") && type_is_slice(base))
    {
        return T_U64; // a slice's address (R50): where its first element is
    }

    if (s)
    {
        SymId member = find_member(c, s, n->tok, 0);
        if (!member)
        {
            return T_NONE;
        }
        u->refs[id] = member;
        if (SYM(member)->kind == SYM_METHOD)
        {
            diag_at(u, n->tok, "error", "'%.*s' is a method of '%.*s': call it, `x.%.*s(...)`", name->len,
                    TSTART(name), (int)TOK(&cx.units[SYM(s)->unit], SYM(s)->tok)->len,
                    TSTART(TOK(&cx.units[SYM(s)->unit], SYM(s)->tok)), name->len, TSTART(name));
            return T_NONE;
        }
        note_field(c, member, n->tok);
        return symbol_type(c, member);
    }
    if (base == T_MODULE)
    {
        SymId member = scope_find_token(u->scope, name);
        if (!member)
        {
            diag_at(u, n->tok, "error", "'%.*s' has no member '%.*s'", u->name_len, u->name,
                    name->len, TSTART(name));
            return T_NONE;
        }
        u->refs[id] = member;
        note_global(c, member, n->tok);
        return symbol_type(c, member);
    }
    if (base == T_EXTERN)
    {
        // `util.limit`: a constant of an imported module has its own type.
        SymId member = module_member(u, n->a, n->tok);
        if (member && SYM(member)->kind == SYM_CONST)
        {
            u->refs[id] = member;
            compile_time_value(c, member, n->tok);
            return symbol_type(c, member);
        }
    }
    if (base != T_EXTERN && base != T_NONE)
    {
        char got[64];
        diag_at(u, n->tok, "error", "a value of type %s has no member '%.*s'",
                type_str(base, got, sizeof(got)), name->len, TSTART(name));
        return T_NONE;
    }
    return base;
}

static Local *local_named(Check *c, NodeId id)
{
    const AstNode *n = NODE(c->u, id);
    if (n->kind != AST_IDENT)
    {
        return NULL;
    }
    int at = local_find(c, token_name(TOK(c->u, n->tok)));
    return at >= 0 ? &c->locals[at] : NULL;
}

// ---- moves (R54): a value that owns memory has one owner -----------------------------------------
//
// A struct with a writable slice field (`*[..]T`, named or its body) owns the memory the slice
// views, as does a struct holding one by value, and an array of them: the rule is the type's
// shape, no word says it. Copying an owner (`ys := xs`, `T ys = xs`, `ys = xs`, an argument by
// value, a literal's field) moves it: the local it came from is not read again, until it is
// assigned a new value. A reference (`&xs`) or a stage (`xs.push(v)`) moves nothing. Out of a
// place that lives on (a field, an element, a module's variable) nothing moves: two owners would
// be left. Per body, in the order it is checked: a local moved in an arm is moved after the arms
// (mv_fork), and one moved in a for's body from before it is an error (the next turn reads it).

static uint8_t *mv_memo; // per struct symbol: 0 not known yet, 1 being decided, 2 no owner, 3 owner
static size_t mv_memo_cap;

static int mv_owner(TypeId t)
{
    while (type_kind(t) == T_ARRAY)
    {
        t = type_ref(t);
    }
    if (type_kind(t) != T_STRUCT)
    {
        return 0;
    }
    SymId st = type_ref(t);
    if (st >= mv_memo_cap)
    {
        size_t cap = mv_memo_cap ? mv_memo_cap : 1024;
        while (cap <= st)
        {
            cap *= 2;
        }
        mv_memo = (uint8_t *)realloc(mv_memo, cap);
        memset(mv_memo + mv_memo_cap, 0, cap - mv_memo_cap);
        mv_memo_cap = cap;
    }
    if (mv_memo[st])
    {
        return mv_memo[st] == 3;
    }
    Unit *h = &cx.units[SYM(st)->unit];
    if (!h->nodes.data || !SYM(st)->decl)
    {
        return 0; // its file is gone (a run before this one, --repeat): nothing to read
    }
    mv_memo[st] = 1; // (a struct holding itself by value is reported elsewhere)
    int owns = 0;
    for (NodeId m = NODE(h, SYM(st)->decl)->a; m && !owns; m = NEXT(h, m))
    {
        if (NODE(h, m)->kind == AST_FIELD_DECL && !(NODE(h, m)->flags & AST_F_PLACED))
        {
            TypeId ft = resolve_type(h, NODE(h, m)->a, st, 0);
            owns = type_kind(ft) == T_DYN_MUT || mv_owner(ft);
        }
    }
    mv_memo[st] = owns ? 3 : 2;
    return owns;
}

static int line_of(const Unit *u, uint32_t at);
static int is_statement(const Unit *u, NodeId result);
static int always_returns(const Unit *u, NodeId block);

// `xs` read after it moved.
static void mv_used(Check *c, NodeId id, Local *l)
{
    Unit *u = c->u;
    const Token *name = TOK(u, NODE(u, id)->tok);
    int line = line_of(u, (uint32_t)(TSTART(TOK(u, l->moved - 1)) - u->src));
    char to[128];
    if (l->moved_how == MV_ELEM)
    {
        snprintf(to, sizeof(to), "into an element");
    }
    else if (l->moved_how == MV_ARG)
    {
        int len;
        const char *fname = symbol_name(l->moved_to, &len);
        snprintf(to, sizeof(to), "to a parameter of '%.*s'", len, fname);
    }
    else
    {
        const Token *t = TOK(u, l->moved_to);
        snprintf(to, sizeof(to), "%s '%.*s'", l->moved_how == MV_FIELD ? "into the field" : "to", (int)t->len,
                 TSTART(t));
    }
    diag_at(u, NODE(u, id)->tok, "error",
            "'%.*s' was moved %s (line %d): it has one owner. Copy it with %.*s.copy(), or pass a reference (&%.*s)",
            (int)name->len, TSTART(name), to, line, (int)name->len, TSTART(name), (int)name->len, TSTART(name));
    l->moved = 0; // said once
}

// A file of std's own.
static int mv_in_std(const Unit *u)
{
    size_t k = opt.std_dir ? strlen(opt.std_dir) : 0;
    return k && strncmp(u->path, opt.std_dir, k) == 0 && u->path[k] == '/';
}

// A place's text for a diagnostic: `b.items`, `vs[i]`, or "this value".
static void mv_text(const Unit *u, NodeId e, char *buf, size_t cap)
{
    const AstNode *n = NODE(u, e);
    if (n->kind == AST_SELECTOR && (n->aux & SELECTOR_BODY))
    {
        mv_text(u, n->a, buf, cap); // `xs` of `xs[i]`: its body
        return;
    }
    char base[96], index[64];
    if (n->kind == AST_INDEX && !(n->aux & (INDEX_FROM | INDEX_TO)))
    {
        mv_text(u, n->a, base, sizeof(base));
        if (strcmp(base, "this value") && value_text(u, n->b, index, sizeof(index)) &&
            snprintf(buf, cap, "%s[%s]", base, index) < (int)cap)
        {
            return;
        }
    }
    else if (value_text(u, e, buf, cap))
    {
        return;
    }
    snprintf(buf, cap, "this value");
}

// The value e (checked) goes to `to`: an owner named by a local moves; out of a place, an error.
static void mv_take(Check *c, NodeId e, uint32_t to, int how)
{
    Unit *u = c->u;
    // (the side a union has open is all it holds: taking it takes the union)
    while (NODE(u, e)->kind == AST_PAREN_GROUP ||
           (NODE(u, e)->kind == AST_SELECTOR && mv_owner(u->types[e]) && union_type(u->types[NODE(u, e)->a])))
    {
        e = NODE(u, e)->a;
    }
    const AstNode *n = NODE(u, e);
    if (n->kind != AST_IDENT && n->kind != AST_SELECTOR && n->kind != AST_INDEX && n->kind != AST_UNARY_OP &&
        n->kind != AST_MATCH)
    {
        return; // made here: a call's result, a literal, a number
    }
    if (n->kind == AST_MATCH) // `ys := if k { 0: xs, _: zs }`: each arm's value moves
    {
        for (NodeId arm = n->b; arm; arm = NEXT(u, arm))
        {
            if (NODE(u, arm)->kind == AST_ARM && !is_statement(u, NODE(u, arm)->b))
            {
                mv_take(c, NODE(u, arm)->b, to, how);
            }
        }
        return;
    }
    TypeId t = u->types[e];
    if ((type_kind(t) != T_STRUCT && type_kind(t) != T_ARRAY) || !mv_owner(t))
    {
        return;
    }
    int at = n->kind == AST_IDENT ? local_find(c, token_name(TOK(u, n->tok))) : -1;
    if (at < 0 && (n->kind == AST_IDENT ? !u->refs[e]
                                        : n->kind != AST_SELECTOR && n->kind != AST_INDEX &&
                                              !(n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_STAR)))
    {
        return; // made here: a call's result, a literal
    }
    Local *l = at >= 0 ? &c->locals[at] : NULL;
    if (!l && n->kind == AST_INDEX && mv_in_std(u))
    {
        return; // std's vec takes an element out as it shrinks (pop): its own word (Rust's ptr::read)
    }
    char text[128];
    mv_text(u, e, text, sizeof(text));
    if (l && l->bound == 2)
    {
        diag_at(u, n->tok, "error",
                "'%s' is a for's name, an element of what it walks, which keeps it: moving it out would leave two "
                "owners of its memory. Copy it (%s.copy()), or reach the element by its index (`for i, %s: xs`, "
                "then &xs[i])", text, text, text);
        return;
    }
    if (!l)
    {
        diag_at(u, n->tok, "error",
                "'%s' lives on (a field, an element or a module's variable): moving it out would leave two owners "
                "of its memory. Take a reference (&%s), or copy it (%s.copy())", text, text, text);
        return;
    }
    if (how == MV_RETURN)
    {
        return;
    }
    if (c->literal && at < c->fn_base)
    {
        diag_at(u, n->tok, "error", "'%s' is a local of the function around this literal: the literal reads it, "
                "and cannot move it (pass it as a parameter, or a reference, &%s)", text, text);
        return;
    }
    if (at < c->loop_base)
    {
        diag_at(u, n->tok, "error", "'%s' would move in a for's body: the next turn would read it moved. Copy it "
                "(%s.copy()), or move it after the loop", text, text);
        return;
    }
    l->moved = n->tok + 1;
    l->moved_to = to;
    l->moved_how = (uint8_t)how;
}

// The moves of a fork's arms: each arm starts from the state before them, and after them a local
// is moved if an arm that goes on moved it (or none ran, with every = 0, and it was moved).
typedef struct
{
    Local *was; // locals[0..n), as they were: only their moves are read
    uint32_t *moved, *to;
    uint8_t *how;
    int n;
} MvFork;

static void mv_fork(Check *c, MvFork *f)
{
    f->n = c->mv_on ? c->nlocals : 0;
    if (!f->n)
    {
        return;
    }
    f->was = (Local *)arena_alloc((size_t)f->n * sizeof(Local));
    memcpy(f->was, c->locals, (size_t)f->n * sizeof(Local));
    f->moved = (uint32_t *)arena_alloc((size_t)f->n * (2 * sizeof(uint32_t) + 1));
    f->to = f->moved + f->n;
    f->how = (uint8_t *)(f->to + f->n);
    memset(f->moved, 0, (size_t)f->n * (2 * sizeof(uint32_t) + 1));
}

static void mv_arm(Check *c, MvFork *f, NodeId body)
{
    if (!f->n)
    {
        return;
    }
    int goes_on = !body || !always_returns(c->u, body);
    for (int i = 0; i < f->n; i++)
    {
        Local *l = &c->locals[i];
        if (goes_on && !f->moved[i] && l->moved)
        {
            f->moved[i] = l->moved, f->to[i] = l->moved_to, f->how[i] = l->moved_how;
        }
        l->moved = f->was[i].moved, l->moved_to = f->was[i].moved_to, l->moved_how = f->was[i].moved_how;
    }
}

static void mv_join(Check *c, MvFork *f, int every)
{
    for (int i = 0; i < f->n; i++)
    {
        Local *l = &c->locals[i];
        if (f->moved[i])
        {
            l->moved = f->moved[i], l->moved_to = f->to[i], l->moved_how = f->how[i];
        }
        else if (every)
        {
            l->moved = 0;
        }
    }
}

// A view (`[..]T`, `*[..]T`, a []u8), or a reference to an array: what keeps an array's address.
static int view_type(TypeId t)
{
    return type_is_slice(t) || (type_kind(t) == T_PTR && type_kind(type_ref(t)) == T_ARRAY);
}

// e, put in a place of type want, keeps a view of memory of this function's (Local.dies): the
// local that is that memory, or holds a view of it; *at: the expression that does. A struct
// literal keeps what its fields keep. NULL: nothing such.
static int vw_carries(TypeId t);
static Local *kept_view(Check *c, NodeId e, TypeId want, NodeId *at)
{
    if (!c->heap_on)
    {
        return NULL;
    }
    Unit *u = c->u;
    const AstNode *n = NODE(u, e);
    while (n->kind == AST_PAREN_GROUP)
    {
        e = n->a;
        n = NODE(u, e);
    }
    if (n->kind == AST_STRUCT_LIT && n->aux == 0)
    {
        for (NodeId f = n->a; f; f = NEXT(u, f))
        {
            SymId field = u->refs[f];
            TypeId ft = field && SYM(field)->kind == SYM_FIELD ? symbol_type(c, field) : T_NONE;
            Local *l = NODE(u, f)->a ? kept_view(c, NODE(u, f)->a, ft, at) : NULL;
            if (l)
            {
                return l;
            }
        }
        return NULL;
    }
    if (n->kind == AST_MATCH) // `if k { 0: "x", _: a[1..] }`: it is what any arm's value is
    {
        for (NodeId arm = n->b; arm; arm = NEXT(u, arm))
        {
            Local *l = NODE(u, arm)->kind == AST_ARM && !is_statement(u, NODE(u, arm)->b)
                           ? kept_view(c, NODE(u, arm)->b, want, at)
                           : NULL;
            if (l)
            {
                return l;
            }
        }
        // (`s.("": "-")`: s itself, where no arm takes it)
        return n->aux & MATCH_PASS ? kept_view(c, n->a, want, at) : NULL;
    }
    TypeId t = u->types[e];
    NodeId root = e;
    const AstNode *r = n;
    // through `&`, a slice `x[a..]`, a field of a struct held by value (`h.b`) and an element of
    // an array held by value (`names[0]`)
    while ((r->kind == AST_UNARY_OP && TOK(u, r->tok)->kind == TOK_AMP) ||
           (r->kind == AST_INDEX && ((r->aux & (INDEX_FROM | INDEX_TO)) || type_kind(u->types[r->a]) == T_ARRAY)) ||
           r->kind == AST_PAREN_GROUP || (r->kind == AST_SELECTOR && type_kind(u->types[r->a]) == T_STRUCT))
    {
        root = r->a;
        r = NODE(u, root);
    }
    Local *l = local_named(c, root);
    if (!l || !l->dies)
    {
        return NULL;
    }
    // it views that memory (a view, or a struct or an array holding one: `r[0] = buf[..1]`)
    int holder = l->dies_tok != l->tok;
    if (view_type(want) || view_type(t) || (holder && (type_kind(t) == T_STRUCT || type_kind(t) == T_ARRAY) && vw_carries(t)))
    {
        *at = e;
        return l;
    }
    return NULL;
}

// A struct that holds an array by value, itself or in a struct it holds: a view of that array is
// of the struct's memory.
static int holds_array(TypeId t)
{
    if (type_kind(t) != T_STRUCT)
    {
        return 0;
    }
    SymId st = type_ref(t);
    Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL)
        {
            continue;
        }
        TypeId ft = sema_type_of(home, NODE(home, m)->a, st);
        if (type_kind(ft) == T_ARRAY || (type_kind(ft) == T_STRUCT && type_ref(ft) != st && holds_array(ft)))
        {
            return 1;
        }
    }
    return 0;
}

// The local just declared (or l) has memory of this function's, of this kind.
static void dies_mark(Check *c, Local *l, int kind)
{
    l->dies = (uint8_t)kind;
    l->dies_tok = l->tok;
    l->dies_base = l->block;
    c->heap_on = 1;
}

static void view_error(Check *c, Local *l, NodeId at, const char *where, const Local *place);
static void vw_bind(Check *c, Local *l, TypeId want, NodeId e, int assigned);
static void vw_kept(Check *c, NodeId e, TypeId want, const char *where);
static const char vw_the_result[11];
static Local *vw_referred(Check *c, const Local *p);

// l is bound or assigned e, in a place of type want: a view of memory of this function's makes it
// hold one too. Assigned, l must not outlive that memory's block.
static void dies_bind(Check *c, Local *l, TypeId want, NodeId e, int assigned)
{
    if (e)
    {
        vw_bind(c, l, want, e, assigned); // what it may view through a call (resolved at the end)
    }
    NodeId at = 0;
    Local *r = e ? kept_view(c, e, want, &at) : NULL;
    if (!r || r == l)
    {
        return;
    }
    if (assigned && (uint32_t)(l - c->locals) < r->dies_base)
    {
        view_error(c, r, at, NULL, l);
        return;
    }
    if (l->dies == DIES_LOCAL && type_kind(want) == T_ARRAY)
    {
        l->dies_tok = r->dies_tok; // an array of its own holding a view (`r2 = r`): it ends first
        return;
    }
    l->dies = r->dies;
    l->dies_tok = r->dies_tok;
    l->dies_base = r->dies_base;
}

// e, given to a place of type want that outlives the function (where): a view of memory of this
// function's is an error, which says what it views and why.
static void heap_kept(Check *c, NodeId e, TypeId want, const char *where)
{
    NodeId at = 0;
    Local *l = kept_view(c, e, want, &at);
    int captured = l && c->literal && l - c->locals < c->fn_base;
    if (l && !(captured && where == vw_the_result))
    {
        view_error(c, l, at, where, NULL);
    }
    else
    {
        vw_kept(c, e, want, where); // a view a call gives back: held to the same, at the end
    }
}

// The error: what `at` views (l's memory), and that it is not kept in `where` (or in the local
// place, declared before that memory's block).
static void view_error(Check *c, Local *l, NodeId at, const char *where, const Local *place)
{
    char text[128], head[256];
    int named = value_text(c->u, at, text, sizeof(text));
    const Token *r = TOK(c->u, l->dies_tok);
    if (l->dies == DIES_GIVEN && !place)
    {
        diag_at(c->u, NODE(c->u, at)->tok, "error",
                "'%s' views an array whose length is known when it runs: its memory is given back when the "
                "function returns, so it is not kept in %s. Copy its elements into memory that lives on (std's vec)",
                named ? text : "this slice", where);
        return;
    }
    const char *what = l->dies == DIES_LOCAL    ? "an array local to this function"
                       : l->dies == DIES_COPY   ? "a type-first parameter, the function's own copy of the caller's array"
                       : l->dies == DIES_STRUCT ? "a struct of this function's (a local, or a parameter given by value) "
                                                  "that holds the array"
                                                : "an array whose length is known when it runs";
    // `a` itself (`return a` as a []u8): "'a' is ...; a view of it"; else "'v' views 'a', ..."
    int itself = named && strlen(text) == r->len && !memcmp(text, TSTART(r), r->len);
    if (itself)
    {
        snprintf(head, sizeof(head), "'%.*s' is %s", r->len, TSTART(r), what);
    }
    else
    {
        const AstNode *v = NODE(c->u, at);
        int amp = v->kind == AST_UNARY_OP && TOK(c->u, v->tok)->kind == TOK_AMP;
        const char *unnamed = !amp ? "this slice" : NODE(c->u, v->a)->kind == AST_INDEX ? "this writable slice"
                                                                                       : "this reference";
        snprintf(head, sizeof(head), "%s%s%s views '%.*s', %s", named ? "'" : "", named ? text : unnamed,
                 named ? "'" : "", r->len, TSTART(r), what);
    }
    const char *it = itself ? "a view of it" : "it";
    if (place)
    {
        const Token *p = TOK(c->u, place->tok);
        diag_at(c->u, NODE(c->u, at)->tok, "error",
                "%s: its memory ends with its block, before '%.*s' does, so %s is not kept in '%.*s'. Declare "
                "'%.*s' before '%.*s', or keep a copy",
                head, p->len, TSTART(p), it, p->len, TSTART(p), r->len, TSTART(r), p->len, TSTART(p));
        return;
    }
    if (l->dies == DIES_LOCAL)
    {
        diag_at(c->u, NODE(c->u, at)->tok, "error",
                "%s: its memory ends when the function returns, so %s is not kept in %s. Keep a copy of the "
                "array, or view memory that outlives the call (a parameter `p: *[N]T`, a module's array, std's vec)",
                head, it, where);
        return;
    }
    if (l->dies == DIES_STRUCT)
    {
        diag_at(c->u, NODE(c->u, at)->tok, "error",
                "%s: its memory ends when the function returns, so %s is not kept in %s. Keep a copy of the "
                "array, or view a struct that outlives the call (a parameter `%.*s: *T`)",
                head, it, where, r->len, TSTART(r));
        return;
    }
    diag_at(c->u, NODE(c->u, at)->tok, "error",
            "%s: its memory ends when the function returns, so %s is not kept in %s. Take it in place "
            "(`%.*s: [N]T`) or by reference (`%.*s: *[N]T`) to view the caller's array",
            head, it, where, r->len, TSTART(r), r->len, TSTART(r));
}

// The local that a place (`h.b`, `h.items[i]`) is part of, held by value; NULL when the place is
// reached through a reference or a view, or is a module's variable: it outlives the function.
// Through `p := &b`, which refers to b and nothing else (p is immutable), it is b.
static Local *place_local(Check *c, NodeId target)
{
    const AstNode *n = NODE(c->u, target);
    while (n->kind == AST_PAREN_GROUP || n->kind == AST_SELECTOR || n->kind == AST_INDEX)
    {
        TypeId bt = c->u->types[n->a];
        if (n->kind != AST_PAREN_GROUP && (type_kind(bt) == T_PTR || view_type(bt)))
        {
            const Local *p = type_kind(bt) == T_PTR ? local_named(c, n->a) : NULL;
            return p && p->bound ? vw_referred(c, p) : NULL;
        }
        target = n->a;
        n = NODE(c->u, target);
    }
    return local_named(c, target);
}

// ---- study G1: the names an expression reaches, a write, a call --------------------------------

static int pw_global_var(const Unit *u, NodeId id) // a name of a module variable (or a device)
{
    SymId s = u->refs[id];
    return s && (SYM(s)->kind == SYM_FIELD || SYM(s)->kind == SYM_CONST) && !SYM(s)->owner &&
           (SYM(s)->flags & SYM_F_MUT);
}

// Can a value of type t lead to memory of the caller's? A number, a bool or a []u8 cannot (a []u8
// is read only): giving one, or binding one, notes nothing.
static int pw_carries(TypeId t)
{
    switch (type_kind(t))
    {
    case T_ARRAY:
    case T_SLICE:
        return pw_carries(type_ref(t));
    case T_PTR:
    case T_STRUCT: // (a field may be a pointer)
    case T_FUNC:
    case T_NONE:
    case T_EXTERN:
    case T_MODULE:
    case T_TYPE:
        return 1;
    default:
        return 0;
    }
}

typedef struct
{
    uint32_t keys[16];
    int n, any; // any: it names a local, self or a module variable
} PwNames;

static void pw_names_add(Check *c, PwNames *out, uint32_t key)
{
    out->any = 1;
    for (int i = 0; i < out->n; i++)
    {
        if (out->keys[i] == key)
        {
            return;
        }
    }
    if (key && out->n < 16)
    {
        out->keys[out->n++] = key;
    }
    else if (key)
    {
        out->keys[15] = pw_any_key(c); // more names than kept: what any of them may reach
    }
}

// The locals, self and module variables named anywhere in id (a function literal's body too: it
// may give back what it captured).
static void pw_names(Check *c, NodeId id, PwNames *out)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    if (n->kind == AST_IDENT)
    {
        if (is_self_node(u, id) && c->has_self)
        {
            pw_names_add(c, out, c->owner ? pw_self_key(c) : pw_global_key(c)); // a module's self: its variables
            return;
        }
        Local *l = local_named(c, id);
        if (l)
        {
            pw_names_add(c, out, l->key);
        }
        else if (pw_global_var(u, id))
        {
            pw_names_add(c, out, pw_global_key(c));
        }
        return;
    }
    uint8_t mask = ast_child_mask[n->kind];
    if (n->kind == AST_SIG && (n->flags & AST_F_LAZY))
    {
        mask &= (uint8_t)~2u; // `b` is a token index while the body is unparsed
    }
    NodeId a = n->a, b = n->b;
    for (NodeId k = (mask & 1) ? a : 0; k; k = NEXT(u, k))
    {
        pw_names(c, k, out);
    }
    for (NodeId k = (mask & 2) ? b : 0; k; k = NEXT(u, k))
    {
        pw_names(c, k, out);
    }
}

// `x := v`, `T x = v`: the local bound at tok reaches what v names, and nothing else.
static void pw_bind(Check *c, uint32_t tok, NodeId value)
{
    for (int i = c->nlocals - 1; pw_depth && i >= 0 && i >= c->nlocals - 2; i--)
    {
        if (c->locals[i].tok != tok || !c->locals[i].key)
        {
            continue;
        }
        uint32_t key = c->locals[i].key;
        pw_roots[key] = 0;
        PwNames names = {{0}, 0, 0};
        if (value && pw_carries(c->locals[i].type))
        {
            pw_names(c, value, &names);
        }
        for (int k = 0; k < names.n; k++)
        {
            pw_add_alias(key, names.keys[k]);
        }
        return;
    }
}

// What says whether the place may be written: 1 a field declared mutable (`u32 k`), 2 one that is
// not (`k: u32`), 0 no field, so the variable it is in. A field follows its own declaration,
// whatever holds it (the owner, 2026-12-15: an immutable name is never given another value, and its
// fields are as they say). An element is its array's, and a struct's nameless body is the struct's.
static int place_field(const Unit *u, NodeId place)
{
    int said = 0;
    for (const AstNode *n = NODE(u, place); said != 2; n = NODE(u, place))
    {
        if (n->kind == AST_SELECTOR)
        {
            SymId s = u->refs[place];
            if (!said && !(n->aux & SELECTOR_BODY) && s && SYM(s)->kind == SYM_FIELD && SYM(s)->owner)
            {
                said = (SYM(s)->flags & SYM_F_MUT) ? 1 : 2;
            }
        }
        else if (n->kind == AST_INDEX)
        {
            said = 0;
        }
        else if (n->kind != AST_PAREN_GROUP)
        {
            break;
        }
        place = n->a;
    }
    return said;
}

static int in_mutable_field(const Unit *u, NodeId place)
{
    return place_field(u, place) == 1;
}

// What expr gives is in such a field: `&h.inner`, or `h.inner` as a method's receiver.
static int gives_mutable_field(const Unit *u, NodeId expr)
{
    const AstNode *n = NODE(u, expr);
    while (n->kind == AST_PAREN_GROUP)
    {
        expr = n->a;
        n = NODE(u, expr);
    }
    if (n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_AMP)
    {
        return in_mutable_field(u, n->a);
    }
    return n->kind == AST_SELECTOR && type_kind(u->types[expr]) == T_STRUCT && in_mutable_field(u, expr);
}

// `target = value`: a write through what target's root reaches when the path to the place goes
// through a pointer or self, or when the root is a module variable; otherwise the root (a local
// of its own) reaches what value names.
static void pw_assign(Check *c, NodeId target, NodeId value, uint32_t tok)
{
    Unit *u = c->u;
    int through = 0;
    uint32_t key = 0;
    for (NodeId t = target;;)
    {
        const AstNode *n = NODE(u, t);
        if (n->kind == AST_INDEX || n->kind == AST_SELECTOR)
        {
            through |= type_kind(u->types[n->a]) == T_PTR;
            t = n->a;
            continue;
        }
        if (n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_STAR) // `*p = v`
        {
            through = 1;
            t = n->a;
            continue;
        }
        if (n->kind == AST_IDENT && is_self_node(u, t) && c->has_self)
        {
            key = c->owner ? pw_self_key(c) : pw_global_key(c);
            through |= t != target; // a field of self: the caller's
        }
        else if (n->kind == AST_IDENT && local_named(c, t))
        {
            const Local *l = local_named(c, t);
            key = through || pw_carries(l->type) ? l->key : 0; // a number of its own: nothing to note
        }
        else if (n->kind == AST_IDENT && pw_global_var(u, t))
        {
            key = pw_global_key(c);
            through = 1; // a module variable is everyone's
        }
        else if (n->kind != AST_IDENT)
        {
            key = pw_any_key(c); // a place reached some other way (`f().x = v`)
            through = 1;
        }
        break;
    }
    if (through && c->pw_fork)
    {
        diag_at(u, tok, "error",
                "a branch of a fork writes here, to memory it may share with the other branches: "
                "the branches only read what they share; write after the fork");
    }
    if (!pw_depth || !key)
    {
        return;
    }
    if (through)
    {
        pw_write = (PwWrite *)grow(pw_write, &pw_write_cap, pw_nwrite + 1, sizeof(PwWrite));
        pw_write[pw_nwrite++] = (PwWrite){key, u->id, (uint32_t)(TSTART(TOK(u, tok)) - u->src),
                                          in_mutable_field(u, target) ? PW_FIELD : PW_WHOLE};
        return;
    }
    PwNames names = {{0}, 0, 0};
    pw_names(c, value, &names);
    for (int k = 0; k < names.n; k++)
    {
        pw_add_alias(key, names.keys[k]);
    }
}

// The token a call is shown at: its function's name (`escreve` in `u.escreve(q)`), not its '('.
static uint32_t pw_call_tok(const Unit *u, NodeId call)
{
    const AstNode *cn = NODE(u, NODE(u, call)->a);
    return cn->kind == AST_IDENT || cn->kind == AST_SELECTOR ? cn->tok : NODE(u, call)->tok;
}

// fn's parameter `param`, as written: 0 for a bare `self`, or past the 29th (they share a bit).
static NodeId pw_param_node(SymId fn, uint32_t param)
{
    const Unit *home = &cx.units[SYM(fn)->unit];
    if (!SYM(fn)->decl || param == PW_GLOBAL || param == pw_bit(29))
    {
        return 0;
    }
    if (param == PW_SELF)
    {
        NodeId first = callable_node(home, SYM(fn)->decl)->a;
        return first && NODE(home, first)->a ? first : 0;
    }
    int i = 0;
    for (NodeId p = fn_params(home, fn); p; p = NEXT(home, p), i++)
    {
        if (pw_bit(i) == param)
        {
            return p;
        }
    }
    return 0;
}

// `*holder h`: the parameter asks for a reference that writes, whatever the body does with it. An
// immutable variable has none to give (the owner, 2026-12-15). `h: *holder` asks for one to read,
// and to write the fields declared mutable.
static int pw_param_asks(SymId fn, uint32_t param)
{
    const Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = pw_param_node(fn, param);
    return p && (NODE(home, p)->flags & AST_F_MUT) && NODE(home, p)->a &&
           NODE(home, NODE(home, p)->a)->kind == AST_TYPE_PTR;
}

// The immutable variable named at ident is given to fn by reference, as its parameter `param`.
static void pw_imm_add(Unit *u, NodeId ident, SymId fn, uint32_t param, int how, int stage)
{
    const Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = pw_param_node(fn, param);
    Token none = {0};
    pw_imms = (PwImm *)grow(pw_imms, &pw_imms_cap, pw_nimms + 1, sizeof(PwImm));
    pw_imms[pw_nimms++] = (PwImm){u, *TOK(u, NODE(u, ident)->tok), fn, param, (uint8_t)how, (uint8_t)stage,
                                  (uint8_t)pw_param_asks(fn, param), p ? *TOK(home, NODE(home, p)->tok) : none,
                                  *TOK(home, SYM(fn)->tok)};
}

// `&a` of an immutable, given to fn's parameter `param` (through the arms of a match: `f(if k { 0: &a, _: &b })`).
static void pw_imm_note(Check *c, NodeId expr, SymId fn, uint32_t param)
{
    Unit *u = c->u;
    const AstNode *en = NODE(u, expr);
    while (en->kind == AST_PAREN_GROUP)
    {
        en = NODE(u, en->a);
    }
    if (en->kind == AST_MATCH)
    {
        for (NodeId arm = en->b; arm; arm = NEXT(u, arm))
        {
            if (NODE(u, arm)->kind == AST_ARM && !is_statement(u, NODE(u, arm)->b))
            {
                pw_imm_note(c, NODE(u, arm)->b, fn, param);
            }
        }
        return;
    }
    if (en->kind == AST_CALL)
    {
        relay_note(c, expr, fn, param); // `bump(pick(0, &a))`
        return;
    }
    NodeId ident = 0;
    int how = en->kind == AST_UNARY_OP && TOK(u, en->tok)->kind == TOK_AMP ? immutable_root(c, en->a, &ident) : 0;
    if (how) // `fill(&a)` with a type-last: an error if fill writes through it (sema_forks_finish)
    {
        pw_imm_add(u, ident, fn, param, how, en->tok == u->amp_tok);
    }
}

// What expr names is given to fn as its parameter `param`, at call.
static void pw_pass_expr(Check *c, NodeId expr, SymId fn, uint32_t param, NodeId call)
{
    Unit *u = c->u;
    pw_imm_note(c, expr, fn, param);
    if ((!pw_depth && !c->pw_fork) || (param != PW_SELF && !pw_may_carry(u->types[expr])))
    {
        return; // (a number given leads nowhere)
    }
    PwNames names = {{0}, 0, 0};
    pw_names(c, expr, &names);
    uint32_t at = (uint32_t)(TSTART(TOK(u, pw_call_tok(u, call))) - u->src);
    int asked = pw_depth && names.n && type_kind(u->types[expr]) == T_PTR && !gives_mutable_field(u, expr) &&
                pw_param_asks(fn, param);
    for (int k = 0; pw_depth && k < names.n; k++)
    {
        if (asked) // `set(h)` with set(*holder h): h is asked for a reference that writes
        {
            pw_write = (PwWrite *)grow(pw_write, &pw_write_cap, pw_nwrite + 1, sizeof(PwWrite));
            pw_write[pw_nwrite++] = (PwWrite){names.keys[k], u->id, at, PW_ASKED};
        }
        pw_pass = (PwPass *)grow(pw_pass, &pw_pass_cap, pw_npass + 1, sizeof(PwPass));
        pw_pass[pw_npass++] = (PwPass){names.keys[k], u->id, at, fn, param, gives_mutable_field(u, expr)};
    }
    if (c->pw_fork && names.any)
    {
        pw_forks = (PwFork *)grow(pw_forks, &pw_forks_cap, pw_nforks + 1, sizeof(PwFork));
        pw_forks[pw_nforks++] = (PwFork){u, *TOK(u, pw_call_tok(u, call)), *TOK(u, NODE(u, expr)->tok), fn, param};
    }
}

// A system call's arguments: the system may write at every address it is given, so a reference
// passed is a write through what it points to (G1), and a branch of a fork makes none (the
// system's calls happen in an order, as a device register's touches do).
static void pw_sys_args(Check *c, NodeId args, uint32_t at)
{
    Unit *u = c->u;
    if (c->pw_fork)
    {
        diag_at(u, at, "error",
                "a system call is made in an order, and this one is in a branch of a fork: make it before or "
                "after the fork");
    }
    for (NodeId a = args; a && pw_depth; a = NEXT(u, a))
    {
        if (type_kind(u->types[a]) != T_PTR)
        {
            continue;
        }
        PwNames names = {{0}, 0, 0};
        pw_names(c, a, &names);
        for (int k = 0; k < names.n; k++)
        {
            pw_write = (PwWrite *)grow(pw_write, &pw_write_cap, pw_nwrite + 1, sizeof(PwWrite));
            pw_write[pw_nwrite++] = (PwWrite){names.keys[k], u->id, (uint32_t)(TSTART(TOK(u, at)) - u->src),
                                              gives_mutable_field(u, a) ? PW_FIELD : PW_WHOLE};
        }
    }
}

static int fn_has_self(SymId fn)
{
    const Unit *home = &cx.units[SYM(fn)->unit];
    if (!SYM(fn)->decl)
    {
        return 0;
    }
    NodeId params = callable_node(home, SYM(fn)->decl)->a;
    return params &&
           is_self_token(TSTART(TOK(home, NODE(home, params)->tok)), (int)TOK(home, NODE(home, params)->tok)->len);
}

// A call to fn: its receiver and each argument are given as its parameters; in a branch of a
// fork, the call itself is held to what it does to the module (sema_forks_finish).
static void pw_call(Check *c, NodeId call, SymId fn)
{
    Unit *u = c->u;
    if (!fn || SYM(fn)->kind != SYM_METHOD)
    {
        return;
    }
    {
        // `v.set(3)` is `set(&v, 3)`: with v immutable, an error if set writes through self (R73)
        const AstNode *rn = NODE(u, NODE(u, call)->a);
        NodeId ident = 0;
        int how = rn->kind == AST_SELECTOR && fn_has_self(fn) && struct_of(u->types[rn->a]) &&
                    type_kind(u->types[rn->a]) != T_PTR
                      ? immutable_root(c, rn->a, &ident)
                      : 0;
        SymId root = how == 5 ? u->refs[ident] : 0;
        if (root && (NODE(&cx.units[SYM(root)->unit], SYM(root)->decl)->flags & AST_F_PLACED))
        {
            how = 0; // a device at its address (`uart0: T @ a`) is written by its methods: that is what it is for
        }
        if (how)
        {
            pw_imm_add(u, ident, fn, PW_SELF, how, 0);
        }
    }
    if (!pw_depth && !c->pw_fork)
    {
        return;
    }
    if (c->pw_fork)
    {
        pw_forks = (PwFork *)grow(pw_forks, &pw_forks_cap, pw_nforks + 1, sizeof(PwFork));
        uint32_t at = pw_call_tok(u, call);
        pw_forks[pw_nforks++] = (PwFork){u, *TOK(u, at), *TOK(u, at), fn, 0};
    }
    const AstNode *cn = NODE(u, NODE(u, call)->a);
    if ((cn->kind == AST_SELECTOR || c->has_self) && fn_has_self(fn))
    {
        if (cn->kind == AST_SELECTOR && struct_of(u->types[cn->a]))
        {
            pw_pass_expr(c, cn->a, fn, PW_SELF, call); // `v.grow(4)`
        }
        else if (c->has_self && c->owner && pw_depth)
        {
            pw_pass = (PwPass *)grow(pw_pass, &pw_pass_cap, pw_npass + 1, sizeof(PwPass));
            pw_pass[pw_npass++] = (PwPass){pw_self_key(c), u->id, (uint32_t)(TSTART(TOK(u, pw_call_tok(u, call))) - u->src),
                                           fn, PW_SELF, 0}; // a bare member name: self's
        }
    }
    int j = 0;
    for (NodeId a = NODE(u, call)->b; a; a = NEXT(u, a), j++)
    {
        pw_pass_expr(c, a, fn, pw_bit(j), call);
    }
}

// ---- a view a call gives back (R69) -------------------------------------------------------------
//
// `return first(a)`, with `[]u8 first(xs: [3]u8): xs[1..]` and `a` an array local: the result
// views a. Each function's result may view what some of its parameters are given (its mask, in
// pw_bit's places, `self` as PW_SELF); a call's result views what the arguments in those places
// view, and is held to Local.dies's rules (the result, a field through a reference, a module's
// variable, a local declared before the array's block). A body's order is not its callees' (a
// recursion, a method), so what an expression may view through calls is a list of terms, each a
// source and the calls it goes through, the innermost first; at the end the masks are closed (a
// fixed point: a recursion's result may view what it gives itself) and a term whose calls all
// view what they are given, in a place that outlives it, is an error.
// Nothing is dropped: past VW_MAXC calls in a chain, one of them is taken as viewing what it
// is given (its condition left out); past VW_MAXT terms in a list, two of a kind are merged into one
// that holds when either would (vw_merge). Either way a program is refused, never let through.
//
// A reference to a local (`&h`, or `h.me()`, which takes one) is followed the same way, but a call
// given one may give back the address itself (`pick(h: *T): *T { return h }`) or what it reads
// there (`next(n: *T): *T { return n.next }`), and only the first ends with the local. So a term
// says which it is: `own`, the address itself; not own, the address or anything read through it.
// A parameter that is a reference starts with one of each, reading through a reference drops the
// own ones, and a function has a mask for each (vw_mask, vw_own). What the local held when its
// address was taken goes along, not own: `p := &b; p.r` is what b.r was.
#define VW_MAXC 255
#define VW_MAXT 256
typedef struct
{
    SymId fn;
    uint32_t param; // fn's result views what its parameter `param` is given (pw_bit, PW_SELF)
    uint32_t to;    // not 0: fn keeps what `param` is given in what its parameter `to` refers to (or PW_GLOBAL)
    uint32_t own;   // the address `param` is given itself, not what is read through it
} VwCond;
// A chain of calls: its last one, and the chain before it (0: none; else an index in vw_links, plus
// one). Each chain is there once, so two are the same when their numbers are.
typedef struct
{
    VwCond k;
    uint32_t before, n; // (n: how many, with this one)
} VwLink;
static VwLink *vw_links;
static size_t vw_nlinks, vw_links_cap;
static uint32_t *vw_link_index; // by the link's hash: its number, or 0
static size_t vw_link_index_cap;
typedef struct
{
    uint8_t kind;  // 0: a parameter of the function being checked (bit); DIES_*: memory of the function's
    uint8_t own;   // the address itself; 0: it, or what is read through it
    uint32_t bit;  // kind 0: the parameters' pw_bits (one, unless merged)
    Token arr;     // kind != 0: the array it views (Local.dies_tok; merged: the first one's)
    uint32_t base; // kind != 0: Local.dies_base (merged: the later block's, which ends first)
    uint32_t call; // the outermost call it goes through (its token)
    SymId of;      // the function whose memory, or whose parameters, these are (vw_add: the one checked)
    uint32_t calls; // the chain of calls (vw_links)
} VwTerm;
// fn's result views what its parameter bit is given when every call of the chain views what it is given
typedef struct
{
    SymId fn;
    uint32_t bit; // (pw_bits: more than one when merged)
    uint32_t calls;
    uint32_t to; // not 0: not a view of the result, a store: fn keeps what `bit` is given in what `to` refers to
    uint32_t own; // of the address itself (VwTerm.own)
} VwFact;
// A term kept where it outlives its memory: an error when its calls all view what they are given.
typedef struct
{
    Unit *u;
    Token at, arr, name, place; // a copy: the body's tokens are gone by the end
    uint8_t kind, named, has_place;
    uint8_t own;   // it is the reference itself (VwTerm.own)
    uint8_t called; // through a call (merged terms have no condition left to say which)
    uint8_t store; // given to a call that keeps it (sfn keeps its parameter sparam in what sto refers to)
    SymId sfn;
    uint32_t sparam, sto;
    char text[48]; // (store) the argument, as written
    const char *where;
    uint32_t calls;
} VwEsc;
// What a literal's result views of the function around it (`p := &h; g := (n: u64): p`): whoever calls
// the literal gets it, as a term of that function.
typedef struct
{
    SymId lit;
    VwTerm t;
} VwCapture;
static VwCapture *vw_caps;
static size_t vw_ncaps, vw_caps_cap;
static const char vw_the_result[11] = "the result"; // (the place a returned value goes: known by its address)
static VwTerm *vw_t; // the terms of the bodies being checked: Local.vt, and an expression's on top
static size_t vw_n, vw_cap;
static VwFact *vw_facts;
static size_t vw_nfacts, vw_facts_cap;
static VwEsc *vw_esc;
static size_t vw_nesc, vw_esc_cap;

// Does a field of struct st, or of one in it, hold a view or a reference? One whose fields are all
// numbers is a copy wherever it goes: `first(ps: [2]point): point { return ps[0] }` views nothing.
// Asked once per struct (1: no, 2: yes; a field whose type is not known may hold one).
static uint8_t *vw_struct;
static size_t vw_struct_cap;
static int vw_struct_carries(SymId st)
{
    if (st >= vw_struct_cap)
    {
        size_t had = vw_struct_cap;
        vw_struct = (uint8_t *)grow(vw_struct, &vw_struct_cap, cx.syms.size + 1, 1);
        memset(vw_struct + had, 0, vw_struct_cap - had);
    }
    if (vw_struct[st])
    {
        return vw_struct[st] == 2;
    }
    if (!SYM(st)->decl)
    {
        return 1;
    }
    vw_struct[st] = 1; // (one that holds itself by value: an error of its own)
    Unit *home = &cx.units[SYM(st)->unit];
    int carries = 0, known = 1;
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m && !carries; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL)
        {
            continue;
        }
        TypeId ft = sema_type_of(home, NODE(home, m)->a, st);
        TypeKind k = type_kind(ft);
        known &= k != T_NONE;
        carries = k == T_NONE || k == T_EXTERN || k == T_FUNC || vw_carries(ft);
    }
    vw_struct[st] = !known ? 0 : carries ? 2 : 1;
    return carries;
}

// Can a value of type t view memory: a view, a reference, a struct that holds one, an array of them.
static int vw_carries(TypeId t)
{
    switch (type_kind(t))
    {
    case T_SLICE:
    case T_PTR:
        return 1;
    case T_STRUCT:
        return vw_struct_carries(type_ref(t));
    case T_ARRAY:
        return vw_carries(type_ref(t));
    default:
        return type_is_slice(t);
    }
}

static int vw_same(const VwTerm *a, const VwTerm *b)
{
    return a->kind == b->kind && a->bit == b->bit && a->calls == b->calls && a->own == b->own && a->of == b->of &&
           (!a->kind || a->arr.off == b->arr.off);
}

static size_t vw_link_slot(const VwLink *l)
{
    uint64_t key = ((uint64_t)l->k.fn << 32 | l->before) ^ (uint64_t)(l->k.param ^ l->k.to * 31u ^ l->k.own << 31) << 17;
    key *= 0x9e3779b97f4a7c15ull;
    size_t h = (size_t)(key ^ key >> 32) & (vw_link_index_cap - 1);
    while (vw_link_index[h])
    {
        const VwLink *o = &vw_links[vw_link_index[h] - 1];
        if (o->k.fn == l->k.fn && o->k.param == l->k.param && o->k.to == l->k.to && o->k.own == l->k.own &&
            o->before == l->before)
        {
            break;
        }
        h = (h + 1) & (vw_link_index_cap - 1);
    }
    return h;
}

// The chain `before` with the call k after it.
static uint32_t vw_chain(uint32_t before, VwCond k)
{
    if (2 * (vw_nlinks + 1) > vw_link_index_cap)
    {
        free(vw_link_index);
        vw_link_index_cap = vw_link_index_cap ? vw_link_index_cap * 4 : 1024;
        vw_link_index = (uint32_t *)calloc(vw_link_index_cap, sizeof(uint32_t));
        if (!vw_link_index)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        for (size_t i = 0; i < vw_nlinks; i++)
        {
            vw_link_index[vw_link_slot(&vw_links[i])] = (uint32_t)i + 1;
        }
    }
    VwLink l = {k, before, before ? vw_links[before - 1].n + 1 : 1};
    size_t h = vw_link_slot(&l);
    if (!vw_link_index[h])
    {
        vw_links = (VwLink *)grow(vw_links, &vw_links_cap, vw_nlinks + 1, sizeof(VwLink));
        vw_links[vw_nlinks++] = l;
        vw_link_index[h] = (uint32_t)vw_nlinks;
    }
    return vw_link_index[h];
}

// The calls of a chain, the innermost first (out: VW_MAXC of them). Returns how many.
static int vw_chain_calls(uint32_t chain, VwCond *out)
{
    int n = chain ? (int)vw_links[chain - 1].n : 0;
    for (int i = n; chain; chain = vw_links[chain - 1].before)
    {
        out[--i] = vw_links[chain - 1].k;
    }
    return n;
}

// Does the chain hold the condition already (an AND of mask bits: once is enough)?
static int vw_has_cond(uint32_t chain, VwCond k)
{
    for (; chain; chain = vw_links[chain - 1].before)
    {
        const VwCond *o = &vw_links[chain - 1].k;
        if (o->fn == k.fn && o->param == k.param && o->to == k.to && o->own == k.own)
        {
            return 1;
        }
    }
    return 0;
}

// The chain of t goes through one call more (the innermost first): once each. Past VW_MAXC it takes
// the place of the one before it, which is taken as holding: the term holds in more programs, never
// in fewer, and the last call, the one that may let go of the view, is always asked.
static void vw_add_cond(VwTerm *t, VwCond k)
{
    if (!vw_has_cond(t->calls, k))
    {
        int full = t->calls && vw_links[t->calls - 1].n == VW_MAXC;
        t->calls = vw_chain(full ? vw_links[t->calls - 1].before : t->calls, k);
    }
}

// a becomes a term that holds whenever a or b would: the conditions both have, both sources (the
// parameters' bits joined; of two arrays, a's named, and the block that ends first).
static void vw_merge(VwTerm *a, const VwTerm *b)
{
    VwCond calls[VW_MAXC];
    int n = vw_chain_calls(a->calls, calls);
    a->calls = 0;
    for (int i = 0; i < n; i++)
    {
        if (vw_has_cond(b->calls, calls[i]))
        {
            a->calls = vw_chain(a->calls, calls[i]);
        }
    }
    a->bit |= b->bit;
    a->base = a->base > b->base ? a->base : b->base;
}

// t joins the list that starts at from (the arena's top): once. A full list makes room by merging
// two terms of a kind (of five, two are both parameters' or both arrays', both own or not): nothing
// is let go.
static void vw_add(const VwTerm *t, size_t from)
{
    VwTerm copy = *t; // (t may be in vw_t, which grows)
    copy.of = t->of ? t->of : vw_fn;
    for (size_t i = from; i < vw_n; i++)
    {
        if (vw_same(&vw_t[i], &copy))
        {
            return;
        }
    }
    for (size_t i = from; vw_n - from >= VW_MAXT && i < vw_n; i++)
    {
        for (size_t j = i + 1; j < vw_n; j++)
        {
            if ((vw_t[i].kind != 0) == (vw_t[j].kind != 0) && vw_t[i].own == vw_t[j].own &&
                vw_t[i].of == vw_t[j].of) // (among the first five, in a function that is no literal)
            {
                vw_merge(&vw_t[i], &vw_t[j]);
                vw_t[j] = vw_t[--vw_n];
                break;
            }
        }
    }
    vw_t = (VwTerm *)grow(vw_t, &vw_cap, vw_n + 1, sizeof(VwTerm));
    vw_t[vw_n++] = copy;
}

static int frame_reference(Check *c, NodeId id);
static void vw_expr(Check *c, NodeId e, int force, size_t from);
static void vw_path(Check *c, NodeId e, int addr, size_t from);

// While the arms of a match are followed: what the value it gave a name to (AST_HELD) views. The
// name's local ended with the match, so a place with that name is this list (vw_t), not a local.
static uint32_t vw_held_at, vw_held_n;
static int vw_held_on;
static int vw_is_held(const Unit *u, NodeId root)
{
    return vw_held_on && NODE(u, root)->kind == AST_IDENT && NODE(u, root)->tok == u->held_tok;
}

// The local of this function's memory that a parameter given arg sees (Local.dies): an array given
// in place or by reference, a struct by reference (`self`, `&s`), a view of either; a struct given
// by value only carries the views it holds.
static Local *vw_local(Check *c, NodeId arg, TypeId pt, int by_ref)
{
    if (!c->heap_on)
    {
        return NULL;
    }
    Unit *u = c->u;
    NodeId root = arg;
    const AstNode *r = NODE(u, root);
    while ((r->kind == AST_UNARY_OP && TOK(u, r->tok)->kind == TOK_AMP) ||
           (r->kind == AST_INDEX && (r->aux & (INDEX_FROM | INDEX_TO))) || r->kind == AST_PAREN_GROUP ||
           (r->kind == AST_SELECTOR && type_kind(u->types[r->a]) == T_STRUCT))
    {
        root = r->a;
        r = NODE(u, root);
    }
    Local *l = vw_is_held(u, root) ? NULL : local_named(c, root);
    if (!l || !l->dies)
    {
        return NULL;
    }
    int holder = l->dies_tok != l->tok; // it views that memory (a view, or a struct holding one)
    if (by_ref || type_kind(pt) == T_PTR || type_kind(pt) == T_ARRAY || view_type(pt) || view_type(u->types[arg]) ||
        (holder && vw_carries(pt)))
    {
        return l;
    }
    return NULL;
}

// The terms of what fn's parameter bit (its node p; 0: self) sees when given arg: the condition
// (fn, bit) is added to each (conds: else the terms are what arg views).
static void vw_arg(Check *c, NodeId arg, SymId fn, NodeId p, uint32_t bit, int conds)
{
    Unit *u = c->u;
    Unit *home = &cx.units[SYM(fn)->unit];
    TypeId pt = u->types[arg]; // (it fits the parameter's: a kind of its own is what is read)
    int by_ref = !p;
    if (p && type_kind(pt) == T_ARRAY && (NODE(home, p)->flags & AST_F_MUT))
    {
        TypeId taken = sema_param_type(home, fn, p); // (`[]u8 s`: a view of the array, as any slice)
        if (taken == T_NONE || type_kind(taken) == T_ARRAY)
        {
            return; // `[3]u8 a`: its own copy, nothing of the caller's
        }
    }
    if (!by_ref && !vw_carries(pt) && type_kind(pt) != T_ARRAY)
    {
        return; // a number given views nothing
    }
    size_t start = vw_n;
    if (by_ref && type_kind(pt) == T_STRUCT)
    {
        vw_path(c, arg, 1, start); // `h.me()`: the call takes h's address
    }
    else
    {
        vw_expr(c, arg, 1, start);
    }
    for (size_t i = start; !by_ref && type_kind(pt) != T_PTR && i < vw_n; i++)
    {
        vw_t[i].own = 0; // (a struct that holds the address: the function reads it there)
    }
    Local *l = vw_local(c, arg, pt, by_ref);
    if (l)
    {
        VwTerm t = {0};
        t.kind = l->dies;
        t.arr = *TOK(u, l->dies_tok);
        t.base = l->dies_base;
        vw_add(&t, start);
    }
    for (size_t i = start; conds && i < vw_n; i++)
    {
        vw_add_cond(&vw_t[i], (VwCond){fn, bit, 0, vw_t[i].own});
    }
}

// The terms of what the literal of type t (a function's) gives back of the function around it.
static void vw_captured(TypeId t, SymId lit, size_t from)
{
    lit = lit ? lit : type_kind(t) == T_FUNC ? type_ref(t) : 0;
    if (lit && (SYM(lit)->flags & SYM_F_LITERAL) && (SYM(lit)->flags & SYM_F_CAPTURES))
    {
        for (size_t k = 0; k < vw_ncaps; k++)
        {
            if (vw_caps[k].lit == lit)
            {
                vw_add(&vw_caps[k].t, from);
            }
        }
    }
}

// The terms of a call's result: what the arguments in the places of fn's mask view. Of a call that
// is no function's of the program (`holder(a)` of an *any, `load(T, p, 0)`): what any argument does.
static void vw_call(Check *c, NodeId call, size_t from)
{
    Unit *u = c->u;
    SymId fn = u->refs[call];
    if (!vw_carries(u->types[call]))
    {
        return;
    }
    if (!fn || SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl)
    {
        size_t given = vw_n;
        const Token *name = TOK(u, pw_call_tok(u, call));
        int reads = !fn && text_is(name, "load"); // (a value in memory, not its address)
        for (NodeId a = NODE(u, call)->b; a; a = NEXT(u, a))
        {
            vw_expr(c, a, 0, given);
        }
        size_t last = vw_n;
        vw_n = given;
        for (size_t k = given; k < last; k++)
        {
            VwTerm t = vw_t[k];
            if (!reads || !t.own)
            {
                vw_add(&t, from);
            }
        }
        return;
    }
    size_t start = vw_n;
    const AstNode *cn = NODE(u, NODE(u, call)->a);
    if ((cn->kind == AST_SELECTOR || c->has_self) && fn_has_self(fn))
    {
        if (cn->kind == AST_SELECTOR && struct_of(u->types[cn->a]))
        {
            vw_arg(c, cn->a, fn, 0, PW_SELF, 1); // `s.view()`
        }
        else if (cn->kind != AST_SELECTOR && c->has_self) // a bare member name: self's
        {
            VwTerm t = {0};
            size_t at = vw_n;
            t.bit = PW_SELF;
            t.calls = vw_chain(0, (VwCond){fn, PW_SELF, 0, 0});
            vw_add(&t, at);
            t.own = 1;
            t.calls = vw_chain(0, (VwCond){fn, PW_SELF, 0, 1});
            vw_add(&t, at);
        }
    }
    // each argument to the parameter it fills (a call may leave every context out: the others, in order)
    Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(home, fn);
    int nargs = 0, nparams = 0, contexts = 0;
    for (NodeId q = p; q; q = NEXT(home, q))
    {
        nparams++;
        contexts += (NODE(home, q)->flags & AST_F_CONTEXT) != 0;
    }
    for (NodeId a = NODE(u, call)->b; contexts && a; a = NEXT(u, a))
    {
        nargs++;
    }
    int skip = contexts && nargs == nparams - contexts;
    int i = 0;
    for (NodeId a = NODE(u, call)->b; a && p; a = NEXT(u, a), p = NEXT(home, p), i++)
    {
        while (skip && p && (NODE(home, p)->flags & AST_F_CONTEXT))
        {
            p = NEXT(home, p);
            i++;
        }
        if (!p)
        {
            break;
        }
        if (!(NODE(home, p)->flags & AST_F_PATTERN))
        {
            vw_arg(c, a, fn, p, pw_bit(i), 1);
        }
    }
    vw_captured(T_NONE, fn, start);
    for (NodeId a = NODE(u, call)->b; a; a = NEXT(u, a)) // `ap(n: p)`: ap may give back what it gives
    {
        vw_captured(u->types[a], 0, start);
    }
    uint32_t at = pw_call_tok(u, call);
    for (size_t k = start; k < vw_n; k++)
    {
        vw_t[k].call = at; // (the outermost call it goes through, so far)
    }
    // into the list that starts at from, once each (what is added lands below what is read)
    size_t end = vw_n;
    vw_n = start;
    for (size_t k = start; k < end; k++)
    {
        VwTerm t = vw_t[k];
        vw_add(&t, from);
    }
}

// The terms of a match's value: those of any arm's. A function an arm names (`f(x).(text: g)`) is a
// call of it: of what is matched, only what g gives back of its parameter is in the value.
static void vw_match(Check *c, const AstNode *m, int force, size_t from)
{
    Unit *u = c->u;
    NodeId subject = m->a;
    size_t given = vw_n; // what is matched, when it was given a name for the arms (hold_value)
    uint32_t outer_at = vw_held_at, outer_n = vw_held_n;
    int held = NODE(u, subject)->kind == AST_HELD;
    if (held)
    {
        vw_expr(c, NODE(u, subject)->a, 1, given);
        vw_held_at = (uint32_t)given;
        vw_held_n = (uint32_t)(vw_n - given);
        vw_held_on++;
    }
    size_t start = vw_n;
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        NodeId v = NODE(u, arm)->kind == AST_ARM ? NODE(u, arm)->b : 0;
        if (!v || is_statement(u, v))
        {
            continue;
        }
        TypeId t = u->types[v];
        SymId fn = type_kind(t) == T_FUNC ? type_ref(t) : 0;
        if ((m->aux & MATCH_ERRORS) && type_kind(t) == T_FUNC && NODE(u, v)->kind == AST_IDENT)
        {
            NodeId p = fn && SYM(fn)->kind == SYM_METHOD && SYM(fn)->decl ? sema_fn_params(u, fn) : 0;
            size_t at = vw_n;
            if (!p)
            {
                vw_expr(c, subject, 1, at); // (no body to ask: what it is given)
            }
            else if (!(NODE(&cx.units[SYM(fn)->unit], p)->flags & AST_F_PATTERN))
            {
                vw_arg(c, subject, fn, p, pw_bit(0), 1);
            }
            for (size_t k = at; k < vw_n; k++)
            {
                vw_t[k].call = NODE(u, v)->tok;
            }
        }
        else
        {
            vw_expr(c, v, force, start);
        }
        vw_captured(t, 0, start);
    }
    if (held)
    {
        vw_held_at = outer_at;
        vw_held_n = outer_n;
        vw_held_on--;
    }
    else if (m->aux & MATCH_PASS) // `f(x).(nil: "")`, `s.("": "-")`: the value itself, where no arm takes it
    {
        Local *l = vw_local(c, subject, u->types[subject], 0);
        if (l)
        {
            VwTerm t = {0};
            t.kind = l->dies;
            t.arr = *TOK(u, l->dies_tok);
            t.base = l->dies_base;
            vw_add(&t, start);
        }
        vw_expr(c, subject, 1, start);
    }
    size_t end = vw_n; // into the list that starts at from, as vw_call does
    vw_n = given;
    for (size_t k = start; k < end; k++)
    {
        VwTerm t = vw_t[k];
        vw_add(&t, from);
    }
}

// Appends to the list that starts at from what e may view through calls, or of the parameters of
// the function being checked. force: the place e goes can view (else e's type says).
static void vw_expr(Check *c, NodeId e, int force, size_t from)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, e);
    while (n->kind == AST_PAREN_GROUP)
    {
        e = n->a;
        n = NODE(u, e);
    }
    if (!force && !vw_carries(u->types[e])) // (as deep as check_expr went on the same nodes)
    {
        return;
    }
    if (n->kind == AST_STRUCT_LIT && n->aux == 0)
    {
        for (NodeId f = n->a; f; f = NEXT(u, f))
        {
            SymId field = u->refs[f];
            TypeId ft = field && SYM(field)->kind == SYM_FIELD ? symbol_type(c, field) : T_NONE;
            if (NODE(u, f)->a)
            {
                vw_expr(c, NODE(u, f)->a, vw_carries(ft), from);
            }
        }
        return;
    }
    if (n->kind == AST_MATCH)
    {
        vw_match(c, n, force, from);
        return;
    }
    vw_path(c, e, 0, from);
}

// Does the local's own memory hold the value (not the caller's: an array taken in place, `xs: [3]T`)?
static int vw_owns(const Local *l)
{
    return !(l->param && type_kind(l->type) == T_ARRAY && l->dies != DIES_COPY);
}

// The function, or the literal, that local l is declared in.
static SymId vw_local_fn(const Check *c, const Local *l)
{
    SymId fn = c->nlits ? c->body_owner : c->fn;
    for (int j = 0; j < c->nlits && l - c->locals >= c->lit_base[j]; j++)
    {
        fn = c->lits[j];
    }
    return fn;
}

// The local in scope that a term's memory is (a DIES_PLACE's), or NULL: its block has ended.
static Local *vw_place(Check *c, const VwTerm *t)
{
    for (int i = t->kind == DIES_PLACE ? c->nlocals - 1 : -1; i >= 0; i--)
    {
        if (TOK(c->u, c->locals[i].tok)->off == t->arr.off)
        {
            return &c->locals[i];
        }
    }
    return NULL;
}

// The list from start holds references to locals: what those hold now may be read through them
// (`p := &b`, then `b.r = &h`: p.r is &h), and what that refers to, in turn.
static void vw_held(Check *c, size_t start)
{
    for (size_t k = start; k < vw_n; k++)
    {
        const Local *l = vw_place(c, &vw_t[k]);
        for (uint32_t i = 0; l && i < l->nvt; i++)
        {
            VwTerm t = vw_t[l->vt + i];
            t.own = 0;
            vw_add(&t, start);
        }
        if (l && l->dies && l->dies_tok != l->tok) // a view of an array (`b.s = a[..]`)
        {
            VwTerm t = {0};
            t.kind = l->dies;
            t.arr = *TOK(c->u, l->dies_tok);
            t.base = l->dies_base;
            t.of = vw_local_fn(c, l);
            vw_add(&t, start);
        }
    }
}

// The terms of e, an expression followed through `&` and `*`, a slice or an element, a field, to what
// is named or called. addr: it is e's address that is asked (`h.me()` takes h's).
static void vw_path(Check *c, NodeId e, int addr, size_t from)
{
    Unit *u = c->u;
    NodeId root = e;
    const AstNode *r = NODE(u, root);
    int loaded = 0; // the value is read through a reference (`p.next`): not the address p holds
    for (;;)
    {
        if (r->kind == AST_UNARY_OP && TOK(u, r->tok)->kind == TOK_AMP)
        {
            TypeId t = u->types[root];
            addr = type_kind(t) == T_PTR && type_kind(type_ref(t)) != T_ARRAY; // (an array: Local.dies)
        }
        else if (r->kind == AST_SELECTOR || (r->kind == AST_UNARY_OP && TOK(u, r->tok)->kind == TOK_STAR) ||
                 r->kind == AST_INDEX)
        {
            TypeId bt = u->types[r->a];
            if (r->kind == AST_INDEX && (r->aux & (INDEX_FROM | INDEX_TO)))
            {
                addr = type_kind(bt) == T_ARRAY; // (a view of the array, where it is; or a part of a view)
                if (type_kind(bt) == T_PTR && type_kind(type_ref(bt)) != T_ARRAY)
                {
                    loaded = 1;
                }
            }
            else if (type_kind(bt) == T_PTR || view_type(bt))
            {
                loaded |= !addr;
                addr = 0; // (`&p.f`: an address in what p refers to, p's own)
            }
        }
        else if (r->kind != AST_PAREN_GROUP)
        {
            break;
        }
        root = r->a;
        r = NODE(u, root);
    }
    size_t start = vw_n;
    if (r->kind == AST_CALL)
    {
        vw_call(c, root, start);
    }
    else if ((r->kind == AST_STRUCT_LIT && r->aux == 0) || r->kind == AST_MATCH)
    {
        if (root != e)
        {
            vw_expr(c, root, 1, start); // `&T{ r: p }`, `(if k { ... }).r`
        }
    }
    else if (is_self_node(u, root) && c->has_self && !c->literal)
    {
        VwTerm t = {0};
        t.bit = PW_SELF;
        vw_add(&t, start);
        t.own = 1;
        vw_add(&t, start);
        loaded |= !addr && NODE(u, e)->kind == AST_SELECTOR; // `self.next` (self is a reference, as it is written)
        addr = 0;
    }
    else if (vw_is_held(u, root))
    {
        for (uint32_t k = 0; k < vw_held_n; k++)
        {
            VwTerm t = vw_t[vw_held_at + k];
            vw_add(&t, start);
        }
    }
    else
    {
        Local *l = local_named(c, root);
        if (!l)
        {
            return;
        }
        for (uint32_t k = 0; k < l->nvt; k++)
        {
            VwTerm t = vw_t[l->vt + k];
            vw_add(&t, start);
        }
        if (c->literal && l - c->locals < c->fn_base && l->dies && l->dies_tok != l->tok)
        {
            VwTerm t = {0}; // a capture that views an array of the function around the literal
            t.kind = l->dies;
            t.arr = *TOK(u, l->dies_tok);
            t.base = l->dies_base;
            t.of = vw_local_fn(c, l);
            vw_add(&t, start);
        }
        if (addr && vw_owns(l))
        {
            vw_n = start; // (what l holds is read through its address: vw_held)
            VwTerm t = {0};
            t.kind = DIES_PLACE;
            t.own = 1;
            t.arr = *TOK(u, l->tok);
            t.base = l->block;
            vw_add(&t, start);
            c->heap_on = 1;
        }
    }
    vw_held(c, start);
    size_t end = vw_n;
    vw_n = start;
    for (size_t k = start; k < end; k++)
    {
        VwTerm t = vw_t[k];
        if (!loaded || !t.own)
        {
            vw_add(&t, from);
        }
    }
}

// The local that p, bound once (`p := &b`), refers to: NULL when it may be another's memory.
static Local *vw_referred(Check *c, const Local *p)
{
    const VwTerm *only = NULL;
    for (uint32_t k = 0; k < p->nvt; k++)
    {
        const VwTerm *t = &vw_t[p->vt + k];
        if (t->own && (only || t->calls))
        {
            return NULL;
        }
        only = t->own ? t : only;
    }
    return only ? vw_place(c, only) : NULL;
}

// A term kept where it outlives the memory it views (where, or the local place): noted for the end.
static void vw_note(Check *c, NodeId e, const VwTerm *t, const char *where, const Local *place)
{
    Local *made = local_named(c, e);
    if (cx.quiet || (made && made->frame && t->kind == DIES_PLACE && !place))
    {
        return; // (a literal's reference: check_return says so; a body checked again for the compiler: reported in its own turn)
    }
    Unit *u = c->u;
    const AstNode *n = NODE(u, e);
    while (n->kind == AST_PAREN_GROUP)
    {
        e = n->a;
        n = NODE(u, e);
    }
    VwEsc x = {0};
    x.u = u;
    x.named = n->kind == AST_IDENT && local_named(c, e) != NULL;
    x.at = *TOK(u, x.named || !t->call ? n->tok : t->call);
    x.name = *TOK(u, n->tok);
    x.arr = t->arr;
    x.kind = t->kind;
    x.calls = t->calls;
    x.own = t->own;
    x.called = t->call != 0;
    x.where = where;
    if (place)
    {
        x.has_place = 1;
        x.place = *TOK(u, place->tok);
    }
    vw_esc = (VwEsc *)grow(vw_esc, &vw_esc_cap, vw_nesc + 1, sizeof(VwEsc));
    vw_esc[vw_nesc++] = x;
}

// e goes to a place that outlives the function (where): what it views through calls is noted.
static void vw_kept(Check *c, NodeId e, TypeId want, const char *where)
{
    size_t start = vw_n;
    vw_expr(c, e, vw_carries(want), start);
    for (size_t k = start; k < vw_n; k++)
    {
        // (a literal's result, of the function around it: it goes to who calls the literal, vw_result)
        if (vw_t[k].kind && (where != vw_the_result || vw_t[k].of == vw_fn))
        {
            vw_note(c, e, &vw_t[k], where, NULL);
        }
    }
    vw_n = start;
}

// l is bound or assigned e: it may view what e views through calls (assigned: that too, and l
// must not outlive the memory's block).
static void vw_bind(Check *c, Local *l, TypeId want, NodeId e, int assigned)
{
    size_t start = vw_n;
    vw_expr(c, e, vw_carries(want), start);
    if (frame_reference(c, e) == 1) // `a: *T = &T{ ... }`: the literal ends with a's block
    {
        VwTerm t = {0};
        t.kind = DIES_PLACE;
        t.own = 1;
        t.arr = *TOK(c->u, l->tok);
        t.base = l->block;
        vw_add(&t, start);
    }
    if (vw_n == start)
    {
        return;
    }
    uint32_t at = (uint32_t)(l - c->locals);
    if (assigned)
    {
        for (size_t k = start; k < vw_n; k++)
        {
            if (vw_t[k].kind && at < vw_t[k].base)
            {
                vw_note(c, e, &vw_t[k], NULL, l);
            }
        }
        for (uint32_t k = 0; k < l->nvt; k++) // (and what it viewed: one of the two)
        {
            VwTerm t = vw_t[l->vt + k];
            vw_add(&t, start);
        }
    }
    l->vt = (uint32_t)start;
    l->nvt = (uint32_t)(vw_n - start);
}

// The function being checked returns value: what it views of the parameters is the function's.
static void vw_result(Check *c, NodeId value)
{
    if (!c->fn || (!c->vw_on && !c->literal) || !vw_carries(c->ret))
    {
        return;
    }
    size_t start = vw_n;
    vw_expr(c, value, 1, start);
    for (size_t k = start; k < vw_n; k++)
    {
        const VwTerm *t = &vw_t[k];
        if (t->of != vw_fn) // a literal's: of the function around it
        {
            vw_caps = (VwCapture *)grow(vw_caps, &vw_caps_cap, vw_ncaps + 1, sizeof(VwCapture));
            vw_caps[vw_ncaps++] = (VwCapture){c->fn, *t};
        }
        else if (!t->kind)
        {
            vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
            VwFact *f = &vw_facts[vw_nfacts++];
            f->fn = c->fn;
            f->bit = t->bit;
            f->calls = t->calls;
            f->to = 0;
            f->own = t->own;
        }
    }
    vw_n = start;
}

// ---- a view given to a call that keeps it (R71) ----------------------------------------------------
//
// `keep(v: *holder, s: []u8) { v.b = s }`: the function keeps its parameter s in what its parameter v
// points to (a store: VwFact.to, closed at the end as the masks are). A call of it, `keep(&h, a[..])`,
// is held to that: what the argument for s views must not end before what the argument for v refers
// to does (a module's variable: PW_GLOBAL, any parameter of the function around it: they outlive it).
// Where the argument for v is not known, it is taken as the module's: a view is refused, never let by.

typedef enum { VW_D_GLOBAL, VW_D_BITS, VW_D_LOCAL } VwDstKind;
typedef struct
{
    VwDstKind kind;
    int local;     // VW_D_LOCAL: the local (its own memory, a struct held by value)
    uint32_t bits; // VW_D_BITS: the parameters of this function it refers to
} VwDst;

// A struct a type function of std made (`vec(u8)`): the buffer its `*[..]T` field holds is its own
// (it asks the system for it), so a view kept in it ends with the vec. Any other struct borrows it.
static int vw_std_owner(TypeId t)
{
    t = type_kind(t) == T_PTR ? type_ref(t) : t;
    const TypeId *made;
    uint32_t n;
    SymId fn = type_kind(t) == T_STRUCT ? module_type_fn_of(type_ref(t), &made, &n) : 0;
    return fn && cx.units[SYM(fn)->unit].in_std;
}

// What a place (the target of an assignment, a reference given with an argument) refers to. deref:
// target is a reference, and it is what that points to that is asked (`&w` is w's own memory; `w.next`
// points to what a field of w holds).
static VwDst vw_dst(Check *c, NodeId target, int deref)
{
    Unit *u = c->u;
    NodeId root = target;
    const AstNode *r = NODE(u, root);
    int through = deref; // the references to structs followed from the root to the place: `p.f`, `*p`
    while (r->kind == AST_PAREN_GROUP)
    {
        root = r->a;
        r = NODE(u, root);
    }
    if (through && r->kind == AST_UNARY_OP && TOK(u, r->tok)->kind == TOK_AMP)
    {
        through = 0; // (`&x`: x's own)
    }
    while ((r->kind == AST_UNARY_OP && (TOK(u, r->tok)->kind == TOK_AMP || TOK(u, r->tok)->kind == TOK_STAR)) ||
           r->kind == AST_INDEX || r->kind == AST_PAREN_GROUP || r->kind == AST_SELECTOR)
    {
        TypeId bt = r->kind == AST_UNARY_OP ? T_NONE : u->types[r->a];
        if (r->kind == AST_UNARY_OP ? TOK(u, r->tok)->kind == TOK_STAR
                                    : type_kind(bt) == T_PTR && type_kind(type_ref(bt)) == T_STRUCT)
        {
            through++; // (a reference to a struct: what it points to)
        }
        if (r->kind == AST_SELECTOR && type_kind(u->types[root]) == T_DYN_MUT && !vw_std_owner(u->types[r->a]))
        {
            through++; // (R73: a `*[..]T` field a struct borrows: the memory is the lender's, not known)
        }
        root = r->a;
        r = NODE(u, root);
    }
    VwDst global = {VW_D_GLOBAL, 0, 0};
    if (is_self_node(u, root) && c->has_self && !c->literal)
    {
        // (a reference held in what self refers to: what that refers to is not known)
        return through > (type_kind(u->types[root]) == T_PTR) ? global : (VwDst){VW_D_BITS, 0, PW_SELF};
    }
    Local *l = local_named(c, root);
    if (!l || (c->literal && l - c->locals < c->fn_base))
    {
        return global;
    }
    if (through > (type_kind(u->types[root]) == T_PTR || type_kind(u->types[root]) == T_DYN_MUT))
    {
        return global; // (a reference held in what a parameter refers to, or in a local: not known)
    }
    if (through && (type_kind(u->types[root]) == T_STRUCT || type_kind(u->types[root]) == T_ARRAY))
    {
        return global; // (a reference held in a local: what it refers to is not known)
    }
    if (type_kind(u->types[root]) == T_STRUCT || type_kind(u->types[root]) == T_ARRAY)
    {
        return (VwDst){VW_D_LOCAL, (int)(l - c->locals), 0}; // the local's own memory
    }
    uint32_t bits = 0; // a reference: a parameter's, if it is only that
    for (uint32_t k = 0; l->param && k < l->nvt; k++)
    {
        const VwTerm *t = &vw_t[l->vt + k];
        if (t->kind || t->calls)
        {
            return global;
        }
        bits |= t->bit;
    }
    return bits ? (VwDst){VW_D_BITS, 0, bits} : global;
}

typedef struct
{
    NodeId arg; // 0: the receiver of a bare member name (self)
    NodeId param;
    uint32_t bit;
} VwPair;

// Each argument of the call, with the parameter of fn it fills (as vw_call reads them).
static int vw_pairs(Check *c, NodeId call, SymId fn, VwPair *out)
{
    Unit *u = c->u;
    int n = 0;
    const AstNode *cn = NODE(u, NODE(u, call)->a);
    if ((cn->kind == AST_SELECTOR || c->has_self) && fn_has_self(fn))
    {
        if (cn->kind == AST_SELECTOR && struct_of(u->types[cn->a]))
        {
            out[n++] = (VwPair){cn->a, 0, PW_SELF};
        }
        else if (cn->kind != AST_SELECTOR && c->has_self)
        {
            out[n++] = (VwPair){0, 0, PW_SELF};
        }
    }
    Unit *home = &cx.units[SYM(fn)->unit];
    NodeId p = fn_params(home, fn);
    int nargs = 0, nparams = 0, contexts = 0;
    for (NodeId q = p; q; q = NEXT(home, q))
    {
        nparams++;
        contexts += (NODE(home, q)->flags & AST_F_CONTEXT) != 0;
    }
    for (NodeId a = NODE(u, call)->b; contexts && a; a = NEXT(u, a))
    {
        nargs++;
    }
    int skip = contexts && nargs == nparams - contexts;
    int i = 0;
    for (NodeId a = NODE(u, call)->b; a && p; a = NEXT(u, a), p = NEXT(home, p), i++)
    {
        while (skip && p && (NODE(home, p)->flags & AST_F_CONTEXT))
        {
            p = NEXT(home, p);
            i++;
        }
        if (!p)
        {
            break;
        }
        if (!(NODE(home, p)->flags & AST_F_PATTERN))
        {
            out[n++] = (VwPair){a, p, pw_bit(i)};
        }
    }
    return n;
}

// A term kept by a call that stores what `from` is given in `to`: noted for the end.
static void vw_note_store(Check *c, NodeId arg, const VwTerm *t, SymId fn, uint32_t from, uint32_t to)
{
    if (cx.quiet || !arg)
    {
        return;
    }
    Unit *u = c->u;
    const AstNode *n = NODE(u, arg);
    VwEsc x = {0};
    x.u = u;
    x.named = n->kind == AST_IDENT && local_named(c, arg) != NULL;
    x.at = *TOK(u, x.named || !t->call ? n->tok : t->call);
    x.name = *TOK(u, n->tok);
    x.arr = t->arr;
    x.kind = t->kind;
    x.calls = t->calls;
    x.own = t->own;
    x.called = t->call != 0;
    x.store = 1;
    x.sfn = fn;
    x.sparam = from;
    x.sto = to;
    x.has_place = !x.named && t->call; // (the argument is a call's result: said so)
    if (!value_text(u, arg, x.text, sizeof(x.text)))
    {
        snprintf(x.text, sizeof(x.text), t->kind == DIES_PLACE ? "this reference" : "this slice");
    }
    vw_esc = (VwEsc *)grow(vw_esc, &vw_esc_cap, vw_nesc + 1, sizeof(VwEsc));
    vw_esc[vw_nesc++] = x;
}

// Local l may view what the terms view too.
static void vw_taint(Local *l, const VwTerm *t, int n)
{
    size_t start = vw_n;
    for (uint32_t k = 0; k < l->nvt; k++)
    {
        VwTerm old = vw_t[l->vt + k];
        vw_add(&old, start);
    }
    for (int k = 0; k < n; k++)
    {
        vw_add(&t[k], start);
    }
    l->vt = (uint32_t)start;
    l->nvt = (uint32_t)(vw_n - start);
}

// What the terms view is stored, when fn (called at arg) stores its parameter `from` in what its
// parameter `to` refers to (callee: the call; else, an assignment in this function: arg is 0 and
// the condition is the terms' own), in dst: kept past its memory is an error; in a local, it views
// what they do.
static void vw_keep(Check *c, NodeId arg, const VwTerm *src, int ns, SymId fn, uint32_t from, uint32_t to,
                    VwDst dst)
{
    VwTerm taint[VW_MAXT];
    int nt = 0;
    for (int k = 0; k < ns; k++)
    {
        VwTerm x = src[k];
        if (fn)
        {
            vw_add_cond(&x, (VwCond){fn, from, to, x.own});
        }
        if (dst.kind == VW_D_LOCAL && (!x.kind || (uint32_t)dst.local >= x.base))
        {
            taint[nt++] = x; // (a local declared with the memory, or after: it ends with it)
        }
        else if (x.kind)
        {
            vw_note_store(c, arg, &x, fn, from, to);
        }
        else if (c->fn)
        {
            vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
            VwFact *f = &vw_facts[vw_nfacts++];
            // (a literal's capture: the store is the function's around it, in what is not known here)
            *f = (VwFact){x.of, x.bit, x.calls, dst.kind == VW_D_BITS && x.of == vw_fn ? dst.bits : PW_GLOBAL, x.own};
        }
    }
    if (nt)
    {
        vw_taint(&c->locals[dst.local], taint, nt);
    }
}

// A call of fn: what each argument views is kept by fn in what its other arguments refer to, when fn
// stores its parameter in theirs (known at the end).
static void vw_stores(Check *c, NodeId call, SymId fn)
{
    Unit *u = c->u;
    if (!fn || SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl)
    {
        return;
    }
    size_t room = 1; // (the receiver, and each argument: none is left out)
    int views = fn_has_self(fn);
    for (NodeId a = NODE(u, call)->b; a; a = NEXT(u, a))
    {
        room++;
        views |= vw_carries(u->types[a]) || type_kind(u->types[a]) == T_ARRAY;
    }
    if (!views)
    {
        return; // (numbers: nothing to keep)
    }
    VwPair few[16];
    VwPair *pr = room <= 16 ? few : (VwPair *)malloc(room * sizeof(VwPair));
    if (!pr)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    int np = vw_pairs(c, call, fn, pr);
    for (int i = 0; i < np; i++)
    {
        VwTerm src[VW_MAXT];
        int ns = 0;
        size_t start = vw_n;
        if (pr[i].arg)
        {
            vw_arg(c, pr[i].arg, fn, pr[i].param, pr[i].bit, 0);
        }
        else
        {
            VwTerm t = {0};
            t.bit = PW_SELF;
            vw_add(&t, start);
            t.own = 1;
            vw_add(&t, start);
        }
        for (size_t k = start; k < vw_n && ns < VW_MAXT; k++)
        {
            src[ns++] = vw_t[k];
        }
        vw_n = start;
        if (!ns)
        {
            continue;
        }
        vw_keep(c, pr[i].arg, src, ns, fn, pr[i].bit, PW_GLOBAL, (VwDst){VW_D_GLOBAL, 0, 0});
        for (int j = 0; j < np; j++)
        {
            if (j == i)
            {
                continue;
            }
            VwDst d;
            if (!pr[j].arg)
            {
                d = (VwDst){VW_D_BITS, 0, PW_SELF};
            }
            else if (pr[j].bit == PW_SELF || type_kind(u->types[pr[j].arg]) == T_PTR || type_kind(u->types[pr[j].arg]) == T_DYN_MUT)
            {
                d = vw_dst(c, pr[j].arg, type_kind(u->types[pr[j].arg]) != T_STRUCT);
            }
            else
            {
                continue; // (given by value: its own copy)
            }
            vw_keep(c, pr[i].arg, src, ns, fn, pr[i].bit, pr[j].bit, d);
        }
    }
    if (pr != few)
    {
        free(pr);
    }
}

// `target = value`, the target a place that outlives the function (through a reference, or a module's
// variable): what value views of the parameters is stored in what the target refers to.
static void vw_store(Check *c, NodeId target, NodeId value, TypeId want)
{
    if (!c->fn || (!c->vw_on && !c->literal) || !vw_carries(want))
    {
        return;
    }
    VwDst d = vw_dst(c, target, 0);
    if (d.kind == VW_D_LOCAL)
    {
        return; // (its own memory: dies_bind)
    }
    VwTerm src[VW_MAXT];
    int ns = 0;
    size_t start = vw_n;
    vw_expr(c, value, 1, start);
    for (size_t k = start; k < vw_n && ns < VW_MAXT; k++)
    {
        if (!vw_t[k].kind)
        {
            src[ns++] = vw_t[k];
        }
    }
    vw_n = start;
    vw_keep(c, 0, src, ns, 0, 0, 0, d);
}

// fn's next clause runs when its patterns do not match: fn's result views what that one's does.
static void vw_next_clause(SymId fn, SymId next)
{
    if (!next)
    {
        return;
    }
    // each parameter's bit (the 30th and those after share pw_bit(29): one fact for them all), and self
    const Unit *home = &cx.units[SYM(fn)->unit];
    int i = 0;
    for (NodeId p = fn_params(home, fn); p && i < 30; p = NEXT(home, p), i++)
    {
        vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
        vw_facts[vw_nfacts++] = (VwFact){fn, pw_bit(i), vw_chain(0, (VwCond){next, pw_bit(i), 0, 0}), 0, 0};
        vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
        vw_facts[vw_nfacts++] = (VwFact){fn, pw_bit(i), vw_chain(0, (VwCond){next, pw_bit(i), 0, 1}), 0, 1};
    }
    vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
    vw_facts[vw_nfacts++] = (VwFact){fn, PW_SELF, vw_chain(0, (VwCond){next, PW_SELF, 0, 0}), 0, 0};
    vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
    vw_facts[vw_nfacts++] = (VwFact){fn, PW_SELF, vw_chain(0, (VwCond){next, PW_SELF, 0, 1}), 0, 1};
}

// A reference into this function's frame: 1 for `&T{ ... }` (a literal given storage here),
// 2 for a local that holds one (`a`, after `a: *T = &T{ ... }`), 0 otherwise.
static int frame_reference(Check *c, NodeId id)
{
    const AstNode *n = NODE(c->u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(c->u, id);
    }
    if (n->kind == AST_UNARY_OP && TOK(c->u, n->tok)->kind == TOK_AMP && NODE(c->u, n->a)->kind == AST_STRUCT_LIT)
    {
        return 1;
    }
    Local *l = local_named(c, id);
    return l && l->frame ? 2 : 0;
}

// Does fn say `, error` in its result (guards.md §5)?
int sema_fn_fails(SymId fn)
{
    if (!fn || SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl)
    {
        return 0;
    }
    const Unit *u = &cx.units[SYM(fn)->unit];
    NodeId decl = SYM(fn)->decl;
    NodeId callable = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    NodeId sig = NODE(u, callable)->b;
    return sig && NODE(u, callable)->kind != AST_DEFINE && (NODE(u, sig)->aux & SIG_FAILS);
}

// Does fn say `, nil` in its result (a value or nothing)?
int sema_fn_nil(SymId fn)
{
    if (!fn || SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl)
    {
        return 0;
    }
    const Unit *u = &cx.units[SYM(fn)->unit];
    NodeId decl = SYM(fn)->decl;
    NodeId callable = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    NodeId sig = NODE(u, callable)->b;
    return sig && NODE(u, callable)->kind != AST_DEFINE && (NODE(u, sig)->aux & SIG_NIL);
}

int sema_fn_two(SymId fn)
{
    return sema_fn_fails(fn) || sema_fn_nil(fn);
}

// A call that can give nil, and nothing here takes its nil.
static void nil_not_taken(Check *c, uint32_t at, SymId fn)
{
    int len;
    const char *name = symbol_name(fn, &len);
    diag_at(c->u, at, "error",
            "'%.*s' gives a value or nil, and nothing here takes its nil: take it where it is called, "
            "`%.*s(...).(nil: ...)`, or return it from a function that says `, nil` too",
            len, name, len, name);
}

// An error that is not handled here goes up: the function must say so.
static void error_goes_up(Check *c, uint32_t at, SymId fn)
{
    if (c->fails || c->ret == T_ERROR || !c->in_callable)
    {
        return;
    }
    int len, ml = 0;
    const char *name = symbol_name(fn, &len);
    const char *mine = c->fn ? symbol_name(c->fn, &ml) : "";
    diag_at(c->u, at, "error",
            "'%.*s' can fail, and its error is not handled here: bind it, `n, e := %.*s(...)`, or say that "
            "'%.*s' can fail too (`, error` in its result)",
            len, name, len, name, ml, mine);
}

static void check_return(Check *c, NodeId id, NodeId value)
{
    const AstNode *v = value ? NODE(c->u, value) : NULL;
    c->returning_ref = v && v->kind == AST_UNARY_OP && TOK(c->u, v->tok)->kind == TOK_AMP &&
                       NODE(c->u, v->a)->kind == AST_STRUCT_LIT;
    NodeId saved_handled = c->handled;
    if (c->gives_nil && v && v->kind == AST_CALL && call_with(c, value, sema_fn_nil))
    {
        c->handled = value; // `return find(k)` in a function that says `, nil`: its nil passes through
    }
    c->expect = value ? c->ret : T_NONE;
    size_t saved_tails = ntails;
    tail_mark(c, value);
    TypeId got = value ? check_expr(c, value) : T_VOID;
    ntails = saved_tails;
    if (value)
    {
        no_kept_write_ref(c, value); // `return &w`
    }
    c->handled = saved_handled;
    c->returning_ref = 0;
    if (value)
    {
        mv_take(c, value, 0, MV_RETURN); // (out of a place: an error)
        heap_kept(c, value, c->ret, vw_the_result);
        vw_result(c, value);
    }
    if (c->gives_nil && got == T_NIL)
    {
        return; // `return nil`: the nil side
    }
    if (c->gives_nil && v && v->kind == AST_CALL && sema_fn_nil(c->u->refs[value]))
    {
        char x[64], y[64];
        if (got != c->ret)
        {
            diag_at(c->u, v->tok, "error", "this call gives %s or nil, and this function %s or nil",
                    type_str(got, x, sizeof(x)), type_str(c->ret, y, sizeof(y)));
        }
        return;
    }
    if (value && got == T_ERROR && (c->fails || c->ret == T_ERROR))
    {
        uint64_t eid;
        if (const_value(c->u, value, T_ERROR, &eid))
        {
            if (eid)
            {
                note_error_id(c, eid);
            }
        }
        else if (c->fn)
        {
            note_any(c); // an error it holds: which one is not known here
        }
    }
    if (c->fails && got == T_ERROR && c->ret != T_ERROR)
    {
        return; // `return bad_input` in `parse(...): u64, error` (guards.md §5)
    }
    if (value && sema_is_any_ref(c->ret) && type_kind(got) == T_PTR && !sema_is_any_ref(got))
    {
        diag_at(c->u, v->tok, "error",
                "an *any made here is a pair in this function's frame, which ends when it returns: return "
                "the reference itself (its type), or take an *any as a parameter and return that");
    }
    Local *made = value ? local_named(c, value) : NULL;
    if (made && made->frame && sema_is_any_ref(made->type))
    {
        const Token *t = TOK(c->u, v->tok);
        diag_at(c->u, v->tok, "error",
                "`%.*s` is an *any made in this function: its pair (address, type) ends when it returns. "
                "Return the reference itself, or take the *any as a parameter",
                (int)t->len, TSTART(t));
    }
    else if (value && frame_reference(c, value) == 2)
    {
        const Token *t = TOK(c->u, v->tok);
        diag_at(c->u, v->tok, "error",
                "`%.*s` points to a literal of this function, which ends when it returns: return the value, "
                "`*%.*s`, or build it in a constructor, `return &T{ ... }` in a method with `self: T`",
                (int)t->len, TSTART(t), (int)t->len, TSTART(t));
    }
    char a[64], b[64];

    if (!c->in_callable || c->ret == T_NONE)
    {
        return;
    }
    if (c->ret == T_VOID && value && got != T_VOID)
    {
        diag_at(c->u, NODE(c->u, id)->tok, "error",
                "this function declares no return type, but returns %s",
                type_str(got, a, sizeof(a)));
    }
    else if (c->ret != T_VOID && !fits(got, c->ret))
    {
        char text[128], hint[192];
        int named = value && value_text(c->u, value, text, sizeof(text));
        reference_hint(got, c->ret, named ? text : "", hint, sizeof(hint));
        if (named)
        {
            diag_at(c->u, NODE(c->u, id)->tok, "error", "`%s` should be %s, as the function declares, but it is %s%s",
                    text, type_str(c->ret, b, sizeof(b)), type_str(got, a, sizeof(a)), hint);
        }
        else
        {
            diag_at(c->u, NODE(c->u, id)->tok, "error", "the result should be %s, as the function declares, but it is %s%s",
                    type_str(c->ret, b, sizeof(b)), type_str(got, a, sizeof(a)), hint);
        }
    }
    else if (c->ret != T_VOID)
    {
        check_bounds(c, value, c->ret);
    }
}

static int signed_type(TypeId t);
static uint64_t type_max(TypeId t);
static int pattern_from(Unit *u, const AstNode *n, TypeId type, Pattern *out, int loud);

// ---- arms (docs/std.md §8) -----------------------------------------------------------------------
//
// What the arms above take, as sorted disjoint ranges of one subject's values (an integer or a
// bool, in the type's own order: signed types as signed), or the strings taken so far. It says
// whether an arm can still run, and whether every value is taken.
#define MAX_COVER 256
typedef struct
{
    TypeId type;
    int all;     // a name took every value
    int n;
    int nstr;
    int overflow;
    int sides; // a union's side word: how many sides there are (0: not one)
    struct
    {
        Exact lo, hi;
    } r[MAX_COVER]; // side by side: a few ranges are one page, where two arrays were two
    uint32_t str[MAX_COVER]; // string literal tokens
} Cover;

static Exact cover_value(TypeId t, uint64_t v)
{
    return signed_type(t) ? (Exact)(int64_t)v : (Exact)v;
}

static Exact cover_min(TypeId t)
{
    return t == T_BOOL ? 0 : signed_type(t) ? -(Exact)type_max(t) - 1 : 0;
}

static Exact cover_max(TypeId t)
{
    return t == T_BOOL ? 1 : (Exact)type_max(t);
}

static Exact cover_top(const Cover *cv) // the last value there is to take
{
    return cv->sides ? cv->sides - 1 : cover_max(cv->type);
}

static int cover_has(const Cover *cv, Exact lo, Exact hi) // is [lo, hi] taken already?
{
    if (cv->all)
    {
        return 1;
    }
    for (int i = 0; i < cv->n && lo <= hi; i++)
    {
        if (cv->r[i].lo <= lo && lo <= cv->r[i].hi)
        {
            lo = cv->r[i].hi + 1;
        }
    }
    return lo > hi;
}

static void cover_add(Cover *cv, Exact lo, Exact hi)
{
    if (cv->n == MAX_COVER)
    {
        cv->overflow = 1;
        return;
    }
    int at = 0;
    while (at < cv->n && cv->r[at].lo < lo)
    {
        at++;
    }
    memmove(&cv->r[at + 1], &cv->r[at], (size_t)(cv->n - at) * sizeof(cv->r[0]));
    cv->r[at].lo = lo;
    cv->r[at].hi = hi;
    cv->n++;
    int k = 0; // merge what touches
    for (int i = 1; i < cv->n; i++)
    {
        if (cv->r[i].lo <= cv->r[k].hi + 1)
        {
            cv->r[k].hi = cv->r[i].hi > cv->r[k].hi ? cv->r[i].hi : cv->r[k].hi;
        }
        else
        {
            k++;
            cv->r[k].lo = cv->r[i].lo;
            cv->r[k].hi = cv->r[i].hi;
        }
    }
    cv->n = k + 1;
}

static int same_text(const Unit *u, uint32_t a, uint32_t b)
{
    const Token *x = TOK(u, a), *y = TOK(u, b);
    return x->len == y->len && memcmp(TSTART(x), TSTART(y), x->len) == 0;
}

// The first part of [lo, hi] an arm above takes, when only part of it is taken.
static int cover_overlap(const Cover *cv, Exact lo, Exact hi, Exact *olo, Exact *ohi)
{
    for (int i = 0; i < cv->n; i++)
    {
        if (cv->r[i].lo <= hi && lo <= cv->r[i].hi)
        {
            *olo = cv->r[i].lo > lo ? cv->r[i].lo : lo;
            *ohi = cv->r[i].hi < hi ? cv->r[i].hi : hi;
            return 1;
        }
    }
    return 0;
}

static void exact_text(Exact v, char *out, size_t cap)
{
    snprintf(out, cap, v < 0 ? "%lld" : "%llu", v < 0 ? (long long)v : (unsigned long long)v);
}

// Takes one arm's pattern into the cover. 0: it adds nothing (the arms above took all of it).
// 2: part of it is taken already (arms take disjoint values: written to `overlap`).
static int cover_take(Unit *u, Cover *cv, NodeId pat, char *overlap, size_t cap)
{
    if (cv->all)
    {
        return 0;
    }
    if (NODE(u, pat)->aux & PAT_ANY)
    {
        int full = cv->type != T_STR && cover_has(cv, cover_min(cv->type), cover_top(cv));
        cv->all = 1;
        return !full;
    }
    Pattern pt;
    if (!sema_arm_pattern(u, pat, cv->type, &pt))
    {
        return 1; // an error, reported
    }
    if (pt.kind == PATTERN_TEXT)
    {
        for (int i = 0; i < cv->nstr; i++)
        {
            if (same_text(u, cv->str[i], pt.tok))
            {
                return 0;
            }
        }
        if (cv->nstr < MAX_COVER)
        {
            cv->str[cv->nstr++] = pt.tok;
        }
        return 1;
    }
    Exact lo = cover_value(cv->type, pt.lo), hi = pt.kind == PATTERN_RANGE ? cover_value(cv->type, pt.hi) : lo;
    if (cover_has(cv, lo, hi))
    {
        return 0;
    }
    Exact olo, ohi;
    if (cover_overlap(cv, lo, hi, &olo, &ohi))
    {
        char a[48], b[48];
        exact_text(olo, a, sizeof(a));
        exact_text(ohi, b, sizeof(b));
        if (olo == ohi)
        {
            snprintf(overlap, cap, "%s", cv->type == T_BOOL ? (olo ? "true" : "false") : a);
        }
        else
        {
            snprintf(overlap, cap, "%s..%s", a, b);
        }
        cover_add(cv, lo, hi);
        return 2;
    }
    cover_add(cv, lo, hi);
    return 1;
}

static int cover_full(const Cover *cv)
{
    return cv->all || (cv->type != T_STR && !cv->overflow &&
                       cover_has(cv, cover_min(cv->type), cover_top(cv)));
}

// "10..255, 300" : the values no arm takes (the first few gaps).
static void cover_gaps(const Cover *cv, char *out, size_t cap)
{
    size_t len = 0;
    int shown = 0;
    Exact at = cover_min(cv->type), end = cover_top(cv);
    out[0] = 0;
    for (int i = 0; i <= cv->n && at <= end && len < cap; i++)
    {
        Exact stop = i < cv->n ? cv->r[i].lo - 1 : end;
        if (stop >= at)
        {
            if (shown == 3)
            {
                len += (size_t)snprintf(out + len, cap - len, ", ...");
                return;
            }
            const char *sep = shown ? ", " : "";
            if (cv->type == T_BOOL)
            {
                len += (size_t)snprintf(out + len, cap - len, "%s%s", sep, at ? "true" : "false");
            }
            else if (stop == at)
            {
                len += (size_t)snprintf(out + len, cap - len, "%s%lld", sep, (long long)at);
            }
            else
            {
                char a[48], b[48];
                snprintf(a, sizeof(a), at < 0 ? "%lld" : "%llu", at < 0 ? (long long)at : (unsigned long long)at);
                snprintf(b, sizeof(b), stop < 0 ? "%lld" : "%llu", stop < 0 ? (long long)stop : (unsigned long long)stop);
                len += (size_t)snprintf(out + len, cap - len, "%s%s..%s", sep, a, b);
            }
            shown++;
        }
        if (i < cv->n)
        {
            at = cv->r[i].hi + 1;
        }
    }
}

// The subjects a match tests: its value, or (a = 0) the parameters of the function whose body
// it is, `self` and context parameters aside. Returns how many, with their types (and, for
// parameters, their nodes).
static int match_subjects(Check *c, NodeId id, TypeId *types, NodeId *params, int cap)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    if (n->a) // the values written after `if`, one column each
    {
        int k = 0;
        for (NodeId v = n->a; v && k < cap; v = NEXT(u, v), k++)
        {
            types[k] = check_expr(c, v);
            types[k] = types[k] == T_INT_LIT ? T_I64 : types[k]; // an unsized value: matched as an i64
            params[k] = 0;
        }
        return k;
    }
    if (!c->fn || !c->in_callable)
    {
        diag_at(u, n->tok, "error", "arms without a value before them match a function's parameters: "
                                    "they are a whole function body");
        return 0;
    }
    int k = 0;
    const Unit *home = &cx.units[SYM(c->fn)->unit];
    for (NodeId p = fn_params(home, c->fn); p && k < cap; p = NEXT(home, p))
    {
        const AstNode *pn = NODE(home, p);
        const Token *name = TOK(home, pn->tok);
        if ((pn->flags & AST_F_CONTEXT) || is_self_token(TSTART(name), (int)name->len))
        {
            continue;
        }
        types[k] = param_type((Unit *)home, p, SYM(c->fn)->owner, 0);
        params[k++] = p;
    }
    return k;
}

static int is_statement(const Unit *u, NodeId result)
{
    int k = NODE(u, result)->kind;
    return k == AST_BLOCK || k == AST_RETURN || k == AST_ASSIGN || k == AST_FIELD_DECL || k == AST_IF ||
           k == AST_FOR;
}

// Does code `id` assign to the local `name` (`name = ...` anywhere in it)? Then an arm's range
// fact about it does not hold for the whole arm.
static int assigns_to(const Unit *u, NodeId id, NameId name)
{
    if (!id)
    {
        return 0;
    }
    const AstNode *n = NODE(u, id);
    switch (n->kind)
    {
    case AST_FOR:
        return assigns_to(u, n->b, name);
    case AST_ASSIGN:
        if (NODE(u, n->a)->kind == AST_IDENT && token_name(TOK(u, NODE(u, n->a)->tok)) == name)
        {
            return 1;
        }
        return assigns_to(u, n->a, name) || assigns_to(u, n->b, name);
    case AST_BLOCK:
        for (NodeId s = n->a; s; s = NEXT(u, s))
        {
            if (assigns_to(u, s, name))
            {
                return 1;
            }
        }
        return 0;
    case AST_CALL:
        for (NodeId s = n->b; s; s = NEXT(u, s))
        {
            if (assigns_to(u, s, name))
            {
                return 1;
            }
        }
        return 0;
    case AST_MATCH:
        for (NodeId v = n->a; v; v = NEXT(u, v))
        {
            if (assigns_to(u, v, name))
            {
                return 1;
            }
        }
        for (NodeId s = n->b; s; s = NEXT(u, s))
        {
            if (assigns_to(u, NODE(u, s)->b, name))
            {
                return 1;
            }
        }
        return 0;
    case AST_IF:
        return assigns_to(u, n->a, name) || assigns_to(u, NODE(u, n->b)->a, name) ||
               assigns_to(u, NODE(u, n->b)->b, name);
    case AST_BIN_OP:
    case AST_INDEX:
        return assigns_to(u, n->a, name) || assigns_to(u, n->b, name);
    case AST_UNARY_OP:
    case AST_RETURN:
    case AST_DEFINE:
    case AST_SELECTOR:
    case AST_PAREN_GROUP:
        return assigns_to(u, n->a, name);
    case AST_FIELD_DECL:
        return assigns_to(u, n->b, name);
    default:
        return 0;
    }
}

static int name_pattern_value(const Unit *u, const AstNode *pn, TypeId type, uint64_t *v);
static int ends_pattern(Unit *u, const AstNode *pn, TypeId type, Pattern *out, int loud);

// A name used as a pattern: it must exist, fit the value matched, and not be that value. 1 when
// the compiler knows its value (a constant: it counts like a literal), 0 when the program does.
static int name_pattern(Check *c, const AstNode *pn, TypeId type, NameId subject)
{
    Unit *u = c->u;
    const Token *t = TOK(u, pn->tok);
    TypeId nt = check_expr(c, pn->a);
    char x[64], y[64];
    if (subject && token_name(t) == subject)
    {
        diag_at(u, pn->tok, "error", "'%.*s' is the value being matched, so this pattern takes every value: "
                                     "write `_`", t->len, TSTART(t));
        return 0;
    }
    if (nt == T_NONE || nt == T_EXTERN)
    {
        return 0;
    }
    if (!fits(nt, type) && !(type_is_int(nt) && type_is_int(type))) // integers compare by value
    {
        diag_at(u, pn->tok, "error", "the pattern '%.*s' is %s, but the value matched is %s", t->len, TSTART(t),
                type_str(nt, x, sizeof(x)), type_str(type, y, sizeof(y)));
        return 0;
    }
    uint64_t v;
    if (!name_pattern_value(u, pn, type, &v))
    {
        return 0;
    }
    if (nt != type && type_is_int(nt) && type_is_int(type)) // a constant of another width: its value must fit
    {
        int negative = 0;
        if (nt == T_INT_LIT)
        {
            sema_unsized_value(u, pn->a, &v, &negative);
        }
        else
        {
            unsigned bits = nt == T_I8 ? 8 : nt == T_I16 ? 16 : nt == T_I32 || nt == T_INT ? 32 : 64;
            if (signed_type(nt) && bits < 64 && (v >> (bits - 1) & 1))
            {
                v |= ~0ull << bits; // sign-extended, as the slot holds it
            }
            negative = signed_type(nt) && (int64_t)v < 0;
        }
        Exact val = negative ? (Exact)(int64_t)v : (Exact)v;
        int ok = val >= cover_min(type) && val <= cover_max(type);
        if (!ok)
        {
            diag_at(u, pn->tok, "error", "the pattern '%.*s' does not fit %s", t->len, TSTART(t),
                    type_str(type, y, sizeof(y)));
            return 0;
        }
    }
    return 1;
}

// In a specialization, the arm a match takes while compiling: every subject an arm tests is known
// (a value parameter, or a constant), so the first arm that matches is the only one there is.
// 0 when some arm cannot be decided.
static NodeId static_arm(Check *c, NodeId id, const TypeId *types, const NodeId *params, int ns)
{
    Unit *u = c->u;
    const AstNode *m = NODE(u, id);
    uint64_t known[16];
    int is_known[16];
    NodeId value = m->a;
    for (int k = 0; k < ns; k++, value = value ? NEXT(u, value) : 0)
    {
        is_known[k] = 0;
        Exact e;
        if (!m->a && params[k])
        {
            NameId name = token_name(TOK(u, NODE(u, params[k])->tok));
            for (uint32_t b = 0; binding && b < binding->n; b++)
            {
                if (SPEC_IS_VALUE(binding, b) && binding->names[b] == name)
                {
                    known[k] = binding->values[b];
                    is_known[k] = 1;
                }
            }
        }
        else if (value && exact_value(u, value, &e))
        {
            known[k] = (uint64_t)e;
            is_known[k] = 1;
        }
    }
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        const AstNode *a = NODE(u, arm);
        int matches = 1, k = 0;
        for (NodeId pat = a->a; pat && k < ns && matches; pat = NEXT(u, pat), k++)
        {
            const AstNode *pn = NODE(u, pat);
            if (pn->aux & PAT_ANY)
            {
                continue;
            }
            if (!is_known[k] || types[k] == T_STR || (pn->aux & PAT_COND))
            {
                return 0;
            }
            if ((pn->aux & (PAT_NAME | PAT_ENDS)) && pn->a)
            {
                check_expr(c, pn->a);
            }
            if ((pn->aux & PAT_ENDS) && pn->b)
            {
                check_expr(c, pn->b);
            }
            Pattern pt;
            if (!sema_arm_pattern(u, pat, types[k], &pt) || pt.kind == PATTERN_TEXT)
            {
                return 0;
            }
            Exact v = cover_value(types[k], known[k]), lo = cover_value(types[k], pt.lo);
            Exact hi = pt.kind == PATTERN_RANGE ? cover_value(types[k], pt.hi) : lo;
            matches = v >= lo && v <= hi;
        }
        if (matches)
        {
            return arm;
        }
    }
    return 0;
}

static int array_receiver(TypeId t);
static SymId std_array_function(const Token *name);

// Is `call` (not checked yet) a call to a function that says `, error` (or, with call_with, that
// `is` says)? Its callee is looked up by name, as check_call will.
static int call_with(Check *c, NodeId call, int (*is)(SymId))
{
    const AstNode *cn = NODE(c->u, NODE(c->u, call)->a);
    if (cn->kind == AST_SELECTOR) // `b.grow(4)`: a method of the receiver's struct, or a function (UFCS)
    {
        Local *l = NODE(c->u, cn->a)->kind == AST_IDENT ? local_named(c, cn->a) : NULL;
        TypeId rt = l ? l->type : T_NONE;
        if (type_kind(rt) == T_PTR)
        {
            rt = type_ref(rt);
        }
        if (type_kind(rt) != T_STRUCT)
        {
            return 0;
        }
        SymId m = scope_find_token(struct_scope(type_ref(rt)), TOK(c->u, cn->tok));
        if (m)
        {
            return SYM(m)->kind == SYM_METHOD && is(m);
        }
    }
    else if (cn->kind != AST_IDENT)
    {
        return 0;
    }
    SymId sym;
    TypeId type;
    NameKind k = find_name(c, TOK(c->u, cn->tok), &sym, &type);
    if (k == NAME_SYMBOL && SYM(sym)->kind == SYM_IMPORT)
    {
        sym = module_binding_function(sym);
    }
    NodeId first = NODE(c->u, call)->b;
    if (k == NAME_MISSING && first && NODE(c->u, first)->tok < cn->tok) // `xs.(find(f))`: stage_method's
    {
        k = NAME_SYMBOL;
        TypeId ft = c->u->types[first];
        sym = stage_function(ft, TOK(c->u, cn->tok)); // (its value, checked: the copy has its type)
    }
    for (SymId f = (k == NAME_SYMBOL || k == NAME_MEMBER) ? sym : 0; f; f = SYM(f)->next_overload)
    {
        if (SYM(f)->kind == SYM_METHOD && is(f))
        {
            return 1;
        }
    }
    return 0;
}

static int call_fails(Check *c, NodeId call)
{
    return call_with(c, call, sema_fn_fails) || call_with(c, call, sema_fn_nil);
}

// What an arm of a stage on a call that can fail tests (guards.md §5): a type as a pattern says
// which side, an error's name one error, anything else the value.
int sema_error_arm(const Unit *u, NodeId pat, TypeId value_type, uint64_t *id)
{
    const AstNode *p = NODE(u, pat);
    *id = 0;
    if (p->aux & PAT_ANY)
    {
        return EARM_ANY;
    }
    if (!(p->aux & PAT_NAME) || !p->a || (NODE(u, p->a)->kind != AST_IDENT && NODE(u, p->a)->kind != AST_SELECTOR))
    {
        return EARM_VALUE;
    }
    const Token *t = TOK(u, NODE(u, p->a)->tok);
    if (NODE(u, p->a)->kind == AST_SELECTOR) // `panic.division`: a module's error
    {
        SymId s = u->refs ? u->refs[p->a] : 0;
        uint64_t v;
        if (s && SYM(s)->kind == SYM_CONST && sema_comptime_value(s, &v))
        {
            *id = v;
            return EARM_NAME;
        }
        return EARM_VALUE;
    }
    if (text_is(t, "error"))
    {
        return EARM_ERROR;
    }
    if (text_is(t, "nil"))
    {
        return EARM_NAME; // no error: 0
    }
    TypeId prim = prim_type(t);
    if (prim != T_NONE && prim != T_VOID)
    {
        (void)value_type;
        return EARM_VALUE_TYPE;
    }
    SymId s = u->refs ? u->refs[p->a] : 0;
    uint64_t v;
    if (names_type(s))
    {
        return EARM_VALUE_TYPE; // `text: ...`, as a union's arm names its side
    }
    if (s && SYM(s)->kind == SYM_CONST && sema_value_type((Unit *)&cx.units[SYM(s)->unit], s) == T_ERROR &&
        sema_comptime_value(s, &v))
    {
        *id = v;
        return EARM_NAME;
    }
    return EARM_VALUE;
}

// A match or stage that is an arm's whole result was parsed as a statement (MATCH_STATEMENT: it may
// give nothing); in a match that is a value, it is the arm's value (`_: step(k).(error: acc, _:
// f(k))`, `_: if acc { 0: ..., _: ... }`), and so are its own arms.
static void arm_stages_are_values(Unit *u, NodeId id)
{
    if (NODE(u, id)->aux & MATCH_STATEMENT)
    {
        return;
    }
    for (NodeId arm = NODE(u, id)->b; arm; arm = NEXT(u, arm))
    {
        AstNode *r = NODE(u, NODE(u, arm)->b);
        if (r->kind == AST_MATCH)
        {
            r->aux &= (uint16_t)~MATCH_STATEMENT;
        }
    }
}

// A stage on a call that can fail: its value and its error, each arm on one side. What no arm
// takes goes on: a value passes (it must fit the arms), an error goes up (or to `n, e :=`).
static TypeId check_error_match(Check *c, NodeId id)
{
    Unit *u = c->u;
    AstNode *m = NODE(u, id);
    TypeId arm_want = c->arm_want;
    c->arm_want = T_NONE;
    arm_stages_are_values(u, id);
    NodeId subject = m->a;
    NodeId saved = c->handled;
    c->handled = subject; // the stage takes the call's error
    TypeId vt = check_expr(c, subject);
    c->handled = saved;
    SymId fn = u->refs[subject];
    int errors_taken = 0, values_taken = 0, value_arms = 1;
    int gives_nil = fn && sema_fn_nil(fn); // `find(k).(u64: ..., nil: 0)`: the other side is nil
    TypeId result = T_NONE;
    char x[64], y[64];
    MvFork fork;
    mv_fork(c, &fork);
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        const AstNode *a = NODE(u, arm);
        NodeId pat = a->a;
        if (NEXT(u, pat))
        {
            diag_at(u, a->tok, "error", "an arm on a call that can fail takes one pattern");
            continue;
        }
        const AstNode *pn = NODE(u, pat);
        if (pn->aux & PAT_COND)
        {
            diag_at(u, pn->tok, "error", "a condition is not a pattern of a call that can fail yet: take the "
                                         "value (`u64: ...`) and test it inside the arm");
            continue;
        }
        if ((pn->aux & PAT_NAME) && pn->a && NODE(u, pn->a)->kind == AST_SELECTOR)
        {
            check_expr(c, pn->a); // `panic.division`
        }
        if ((pn->aux & PAT_NAME) && pn->a && NODE(u, pn->a)->kind == AST_IDENT)
        {
            const Token *t = TOK(u, NODE(u, pn->a)->tok);
            SymId sym;
            TypeId is;
            int type_name = prim_type(t) == T_NONE && find_name(c, t, &sym, &is) == NAME_SYMBOL && names_type(sym);
            if (union_type(vt) && (prim_type(t) != T_NONE || type_name))
            {
                diag_at(u, pn->tok, "error", "this call gives %s, or an error: take the error first, `v, e := f(...)`, "
                        "and open v", type_str(vt, x, sizeof(x)));
                mv_join(c, &fork, 0);
                return T_NONE;
            }
            if (type_name)
            {
                check_type_name(c, pn->a); // the value's side, by its type
            }
            else if (!text_is(t, "error") && !text_is(t, "nil") && prim_type(t) == T_NONE)
            {
                check_expr(c, pn->a); // a name: it must exist (an error, or a value)
            }
        }
        uint64_t eid;
        int cls = sema_error_arm(u, pat, vt, &eid);
        Pattern pt;
        if (gives_nil && (cls == EARM_ERROR || (cls == EARM_NAME && eid)))
        {
            int len;
            const char *name = symbol_name(fn, &len);
            diag_at(u, pn->tok, "error", "'%.*s' gives a value or nil, never an error: its other side is `nil:`",
                    len, name);
            continue;
        }
        if (gives_nil && cls == EARM_NAME)
        {
            errors_taken = 1; // `nil:`
        }
        else if (cls == EARM_ANY)
        {
            errors_taken = values_taken = 1;
        }
        else if (cls == EARM_ERROR)
        {
            errors_taken = 1;
        }
        else if (cls == EARM_VALUE_TYPE)
        {
            const Token *t = TOK(u, NODE(u, pn->a)->tok);
            if ((prim_type(t) != T_NONE ? prim_type(t) : sema_named_type(u, pn->a)) != vt)
            {
                diag_at(u, pn->tok, "error", "'%.*s' is not the value's type, %s", t->len, TSTART(t),
                        type_str(vt, x, sizeof(x)));
            }
            values_taken = 1;
        }
        else if (cls == EARM_VALUE && !sema_arm_pattern(u, pat, vt, &pt) && !sema_arm_name(u, pat, vt))
        {
            diag_at(u, pn->tok, "error", "this pattern does not fit the value, %s, nor is it an error",
                    type_str(vt, x, sizeof(x)));
        }
        NodeId r = a->b;
        c->expect = arm_want;
        TypeId t = check_expr(c, r);
        a = NODE(u, arm);
        mv_arm(c, &fork, r);
        if (type_kind(t) == T_FUNC && NODE(u, r)->kind == AST_IDENT) // `u64: double`: given the value
        {
            SymId f = type_ref(t);
            NodeId p = sema_fn_params(u, f);
            if (!p || NEXT(&cx.units[SYM(f)->unit], p) ||
                !fits(vt, sema_param_type(&cx.units[SYM(f)->unit], f, p)))
            {
                diag_at(u, NODE(u, r)->tok, "error", "a function named in an arm is given the value, %s: it "
                        "takes one parameter of that type", type_str(vt, x, sizeof(x)));
            }
            note_call(c, f);
            pw_pass_expr(c, subject, f, pw_bit(0), r); // given the call's value
            t = fn_ret_type(u, f);
        }
        if (is_statement(u, r) || t == T_VOID)
        {
            value_arms = 0;
            continue;
        }
        if (result == T_NONE || result == T_INT_LIT)
        {
            result = t == T_NONE ? result : t;
        }
        else if (!fits(t, result) && t != T_NONE)
        {
            diag_at(u, a->tok, "error", "this arm gives %s, but the arms above give %s",
                    type_str(t, x, sizeof(x)), type_str(result, y, sizeof(y)));
        }
    }
    mv_join(c, &fork, 0);
    NODE(u, id)->aux |= MATCH_ERRORS | (gives_nil ? MATCH_NIL : 0);
    if (gives_nil && !errors_taken && c->handled != id)
    {
        int len;
        const char *name = symbol_name(fn, &len);
        diag_at(u, m->tok, "error", "'%.*s' can give nil, and no arm takes it: add `nil: ...` (or `_: ...`)",
                len, name);
    }
    else if (!gives_nil && !errors_taken && c->handled != id && fn)
    {
        error_goes_up(c, m->tok, fn);
        note_edge(c, fn, EE_ERRORS);
    }
    if (!value_arms || (m->aux & MATCH_STATEMENT))
    {
        return T_VOID;
    }
    if (result == T_INT_LIT && (!values_taken || type_is_int(vt)))
    {
        result = vt; // (`_: 5` on a text: a number, of the type wanted here)
    }
    if (!values_taken)
    {
        if (!fits(vt, result))
        {
            diag_at(u, m->tok, "error", "a value no arm takes goes on, but it is %s and the arms give %s: add "
                    "`%s: ...` or `_: ...`", type_str(vt, x, sizeof(x)), type_str(result, y, sizeof(y)),
                    type_str(vt, x, sizeof(x)));
        }
        NODE(u, id)->aux |= MATCH_PASS;
    }
    return result;
}

// ---- unions (study, U2) ------------------------------------------------------------------------
//
// `valor: u64, text, nil` is a struct with a field per side and, last, the side word (parse_union).
// Nothing below the checker knows more than that: a value given where a union is expected becomes
// the literal that writes its field and the word (give_side), and a match on a union becomes a
// match on the word whose arms read the field (open_union). What follows values through structs
// (moves, views, the write rules, the two backends, the evaluator) follows them here unchanged.
int sema_is_union(SymId s)
{
    if (!s || SYM(s)->kind != SYM_STRUCT || !SYM(s)->decl)
    {
        return 0;
    }
    const AstNode *d = NODE(&cx.units[SYM(s)->unit], SYM(s)->decl);
    return d->kind == AST_STRUCT_DECL && (d->aux & DECL_UNION) != 0;
}

static int union_type(TypeId t)
{
    return cx.unions && type_kind(t) == T_STRUCT && sema_is_union(type_ref(t));
}

static int union_nil(SymId st) // nil's number, or -1
{
    return UNION_NIL(NODE(&cx.units[SYM(st)->unit], SYM(st)->decl)->aux);
}

// The field of side number `side` (0 for nil's), and how many sides there are in *count. The side
// word is asked for as number -1.
static SymId union_field(SymId st, int side, int *count)
{
    const Unit *home = &cx.units[SYM(st)->unit];
    int nil = union_nil(st), k = 0;
    SymId found = 0;
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        int word = NODE(home, NODE(home, m)->a)->kind == AST_SIDE;
        k += !word && k == nil;
        if (word ? side == -1 : side == k)
        {
            found = scope_find_token(struct_scope(st), TOK(home, NODE(home, m)->tok));
        }
        k += !word;
    }
    if (count)
    {
        *count = k + (k == nil);
    }
    return found;
}

static int union_sides(SymId st)
{
    int n;
    union_field(st, -2, &n);
    return n;
}

static TypeId side_type(SymId st, int side) // T_NIL for nil's
{
    SymId f = union_field(st, side, NULL);
    return f ? value_type(&cx.units[SYM(f)->unit], f) : T_NIL;
}

static void side_text(SymId st, int side, char *buf, size_t cap) // as it is written: `u64`, `text`, `nil`
{
    SymId f = union_field(st, side, NULL);
    int len = 3;
    const char *name = f ? symbol_name(f, &len) : "nil";
    snprintf(buf, cap, "%.*s", len, name);
}

static void sides_list(SymId st, const char *last, char *buf, size_t cap)
{
    int n = union_sides(st);
    size_t len = 0;
    buf[0] = 0;
    for (int k = 0; k < n && len < cap; k++)
    {
        char one[64];
        side_text(st, k, one, sizeof(one));
        len += (size_t)snprintf(buf + len, cap - len, "%s%s", !k ? "" : k == n - 1 ? last : ", ", one);
    }
}

static void sides_text(SymId st, char *buf, size_t cap) // `u64, text or nil`
{
    sides_list(st, " or ", buf, cap);
}

void sema_union_str(SymId st, char *buf, size_t cap)
{
    sides_list(st, ", ", buf, cap);
}

// The declaration: each side a type, all different.
static void check_union(Check *c, NodeId decl, SymId st)
{
    Unit *u = c->u;
    const Token *name = TOK(u, NODE(u, decl)->tok);
    int n = union_sides(st);
    TypeId seen[MAX_SIDES + 1];
    if (n < 2)
    {
        diag_at(u, NODE(u, decl)->tok, "error", "'%.*s' has one side: a union has two or more", name->len, TSTART(name));
    }
    for (int k = 0; k < n && k <= MAX_SIDES; k++)
    {
        SymId f = union_field(st, k, NULL);
        TypeId t = side_type(st, k);
        seen[k] = t;
        uint32_t tok = f ? SYM(f)->tok : NODE(u, decl)->tok;
        char is[64];
        if (t == T_VOID || t == T_ERROR)
        {
            diag_at(u, tok, "error", "%s is not a side of a union yet: a result says it, `f(...): T, error`",
                    type_str(t, is, sizeof(is)));
        }
        for (int j = 0; j < k && t != T_NONE; j++)
        {
            if (seen[j] == t)
            {
                char a[64], b[64];
                side_text(st, j, a, sizeof(a));
                side_text(st, k, b, sizeof(b));
                diag_at(u, tok, "error", "'%.*s' has two sides of one type: %s and %s are %s, and a side is told by "
                        "its type. Give one of them a struct of its own", name->len, TSTART(name), a, b,
                        type_str(t, is, sizeof(is)));
            }
        }
    }
}

// The local `tok`, of type `type`, that holds `value` (checked): `name := value`.
static void bind_value(Check *c, uint32_t tok, NodeId value, TypeId type, int frame)
{
    NodeId at;
    Local *viewed = kept_view(c, value, type, &at);
    int view = viewed && viewed->dies == DIES_GIVEN;
    note_frame(c, type);
    push_local(c, tok, type, 0); // immutable, as at module level; visible after its value
    c->locals[c->nlocals - 1].heap = (uint8_t)(view ? 2 : 0);
    if (type_kind(type) == T_ARRAY) // `c := a`: a copy, this function's (and what its elements view)
    {
        dies_mark(c, &c->locals[c->nlocals - 1], DIES_LOCAL);
        dies_bind(c, &c->locals[c->nlocals - 1], type, value, 0);
    }
    else
    {
        dies_bind(c, &c->locals[c->nlocals - 1], type, value, 0);
        if (!c->locals[c->nlocals - 1].dies && holds_array(type)) // `s := box{ ... }`: s.arr is its own
        {
            dies_mark(c, &c->locals[c->nlocals - 1], DIES_STRUCT);
        }
    }
    pw_bind(c, tok, value);
    c->locals[c->nlocals - 1].bound = 1;
    c->locals[c->nlocals - 1].frame = (uint8_t)(frame != 0);
}

// Puts `.field` between node id and what it was, in place (id keeps its place in a list).
static void select_field(Check *c, NodeId id, SymId field)
{
    Unit *u = c->u;
    AstNode inner = *NODE(u, id);
    inner.flags |= AST_F_LAST; // (no sibling)
    NodeId of = node_append(u, inner);
    side_tables(u, of);
    u->types[of] = u->types[id];
    u->refs[of] = u->refs[id];
    uint8_t last = NODE(u, id)->flags & AST_F_LAST;
    *NODE(u, id) = (AstNode){.kind = AST_SELECTOR, .tok = NODE(u, of)->tok, .a = of, .aux = SELECTOR_BODY, .flags = last};
    u->refs[id] = field;
    u->types[id] = value_type(&cx.units[SYM(field)->unit], field);
}

// id, of union st, read where side number `side` is open: that side's value. nil has none. When id
// is a reference to the union (`if *b { ... }`), it is one to the side, in place, unless the side is
// itself a reference or a slice: then it is that.
static void open_side(Check *c, NodeId id, SymId st, int side)
{
    Unit *u = c->u;
    SymId f = union_field(st, side, NULL);
    if (!f)
    {
        return;
    }
    int by_ref = type_kind(u->types[id]) == T_PTR;
    select_field(c, id, f);
    TypeId t = u->types[id];
    if (by_ref && type_kind(t) != T_PTR && !type_is_slice(t) && t != T_STR)
    {
        AstNode field = *NODE(u, id);
        field.flags |= AST_F_LAST;
        NodeId of = node_append(u, field);
        side_tables(u, of);
        u->types[of] = t;
        u->refs[of] = u->refs[id];
        *NODE(u, id) = (AstNode){.kind = AST_UNARY_OP, .tok = u->amp_tok, .a = of,
                                 .flags = NODE(u, id)->flags & AST_F_LAST};
        u->refs[id] = 0;
        u->types[id] = type_make(T_PTR, t);
    }
}

// The name id, of type t (the union, or a reference to it), in an arm that has side `side` open.
// Returns its type there.
static TypeId read_open(Check *c, NodeId id, TypeId t, int side)
{
    Unit *u = c->u;
    TypeId un = type_kind(t) == T_PTR ? type_ref(t) : t;
    if (!union_type(un))
    {
        return t;
    }
    u->types[id] = t;
    open_side(c, id, type_ref(un), side);
    return NODE(u, id)->kind == AST_UNARY_OP ? check_expr(c, id) : u->types[id]; // (`&`: as if written)
}

// The side of st a value of type `have` is: the one of its type, or the only one it fits. -1: none,
// -2: several (an unsized number and two integer sides).
static int side_for(SymId st, TypeId have)
{
    int n = union_sides(st), found = -1;
    for (int k = 0; k < n; k++)
    {
        if (side_type(st, k) == have)
        {
            return k;
        }
    }
    for (int k = 0; k < n && have != T_NIL; k++)
    {
        TypeId t = side_type(st, k);
        if (t != T_NIL && t != T_NONE && fits(have, t))
        {
            found = found == -1 ? k : -2;
        }
    }
    return found;
}

// Node id, a value of type `have`, where the union `want` is expected: the literal with that side.
// Returns the node's type then.
static TypeId give_side(Check *c, NodeId id, TypeId have, TypeId want)
{
    Unit *u = c->u;
    SymId st = type_ref(want);
    int side = side_for(st, have);
    if (side < 0)
    {
        char is[64], sides[256];
        sides_text(st, sides, sizeof(sides));
        int len;
        const char *name = symbol_name(st, &len);
        if (side == -2)
        {
            diag_at(u, NODE(u, id)->tok, "error", "'%.*s' is %s, and this number could be more than one of them: say "
                    "which, `u64(5)`", len, name, sides);
        }
        else
        {
            diag_at(u, NODE(u, id)->tok, "error", "'%.*s' is %s, and this value is %s", len, name, sides,
                    type_str(have, is, sizeof(is)));
        }
        return T_NONE;
    }
    SymId field = union_field(st, side, NULL), word = union_field(st, -1, NULL);
    uint32_t tok = NODE(u, id)->tok;
    AstNode inner = *NODE(u, id);
    inner.flags |= AST_F_LAST;
    NodeId value = node_append(u, inner);
    NodeId number = node_append(u, (AstNode){.kind = AST_SIDE, .tok = tok, .aux = (uint16_t)side, .flags = AST_F_LAST});
    NodeId inits = (NodeId)u->nodes.size;
    if (field)
    {
        node_append(u, (AstNode){.kind = AST_FIELD_INIT, .tok = tok, .a = value});
    }
    NodeId last = node_append(u, (AstNode){.kind = AST_FIELD_INIT, .tok = tok, .a = number, .flags = AST_F_LAST});
    side_tables(u, value);
    u->types[value] = have;
    u->refs[value] = u->refs[id];
    u->types[number] = T_U64;
    u->refs[inits] = field ? field : word;
    u->refs[last] = word;
    *NODE(u, id) = (AstNode){.kind = AST_STRUCT_LIT, .tok = tok, .a = inits, .flags = NODE(u, id)->flags & AST_F_LAST};
    u->refs[id] = 0;
    note_use(c, st);
    if (field)
    {
        no_kept_write_ref(c, value);
        mv_take(c, value, tok, MV_FIELD);
        check_bounds(c, value, side_type(st, side));
    }
    return want;
}

// A literal give_side made: checked, whatever checks it again.
static int is_side_literal(const Unit *u, const AstNode *n)
{
    for (NodeId f = n->a; f; f = NEXT(u, f))
    {
        if (NODE(u, NODE(u, f)->a)->kind == AST_SIDE)
        {
            return 1;
        }
    }
    return 0;
}

// A copy of a place that gives the same value however many times it is read (`v`, `p.v`, `*p`,
// `xs[i]`); 0 for anything else.
static NodeId held_name(Unit *u, TypeId type);

static NodeId copy_place(Unit *u, NodeId id)
{
    AstNode n = *NODE(u, id);
    NodeId a = 0, b = 0;
    if (n.kind == AST_HELD) // named already, for an arm above
    {
        return held_name(u, u->types[n.a]);
    }
    if (n.kind == AST_SELECTOR || n.kind == AST_PAREN_GROUP ||
        (n.kind == AST_UNARY_OP && TOK(u, n.tok)->kind == TOK_STAR) ||
        (n.kind == AST_INDEX && !(n.aux & (INDEX_FROM | INDEX_TO))))
    {
        a = copy_place(u, n.a);
        b = n.kind == AST_INDEX ? copy_place(u, n.b) : 0;
        if (!a || (n.kind == AST_INDEX && !b))
        {
            return 0;
        }
    }
    else if (n.kind != AST_IDENT && n.kind != AST_NUMBER_LIT)
    {
        return 0;
    }
    n.a = a;
    n.b = b;
    n.flags |= AST_F_LAST;
    NodeId at = node_append(u, n);
    side_tables(u, at);
    u->types[at] = u->types[id];
    u->refs[at] = u->refs[id];
    return at;
}

static NodeId held_name(Unit *u, TypeId type)
{
    NodeId name = node_append(u, (AstNode){.kind = AST_IDENT, .tok = u->held_tok, .flags = AST_F_LAST});
    side_tables(u, name);
    u->types[name] = type;
    return name;
}

// Node value, a match's union st with no name of its own, becomes AST_HELD: it is bound once, and
// what is matched is that name's side word.
static void hold_value(Check *c, NodeId value, SymId st)
{
    Unit *u = c->u;
    AstNode inner = *NODE(u, value);
    inner.flags |= AST_F_LAST;
    NodeId of = node_append(u, inner);
    side_tables(u, of);
    TypeId type = u->types[value];
    u->types[of] = type;
    u->refs[of] = u->refs[value];
    int frame = frame_reference(c, of);
    mv_take(c, of, u->held_tok, MV_LOCAL);
    bind_value(c, u->held_tok, of, type, frame);
    NodeId word = held_name(u, type);
    select_field(c, word, union_field(st, -1, NULL));
    *NODE(u, value) = (AstNode){.kind = AST_HELD, .tok = u->held_tok, .a = of, .b = word,
                                .flags = NODE(u, value)->flags & AST_F_LAST};
    u->types[value] = T_U64;
    u->refs[value] = 0;
}

// The side an arm's pattern names, by its type; -1 after an error.
static int side_named(Check *c, NodeId pat, SymId st)
{
    Unit *u = c->u;
    const AstNode *pn = NODE(u, pat);
    char sides[256];
    sides_text(st, sides, sizeof(sides));
    int len;
    const char *name = symbol_name(st, &len);
    if (pn->aux != PAT_NAME || !pn->a || NODE(u, pn->a)->kind != AST_IDENT)
    {
        diag_at(u, pn->tok, "error", "an arm on '%.*s' names a side, %s: test the side's value inside its arm", len,
                name, sides);
        return -1;
    }
    const Token *t = TOK(u, NODE(u, pn->a)->tok);
    TypeId type = text_is(t, "nil") ? T_NIL : prim_type(t);
    SymId sym;
    TypeId found;
    if (type == T_NONE && find_name(c, t, &sym, &found) == NAME_MISSING)
    {
        // a name of the union's file that this one did not bind: the side is written so there
        SymId f = scope_find_token(struct_scope(st), t);
        type = f && SYM(f)->kind == SYM_FIELD ? value_type(&cx.units[SYM(f)->unit], f) : T_NONE;
    }
    else if (type == T_NONE)
    {
        check_type_name(c, pn->a);
        type = sema_named_type(u, pn->a);
    }
    for (int k = 0, n = union_sides(st); k < n && type != T_NONE; k++)
    {
        if (side_type(st, k) == type)
        {
            return k;
        }
    }
    diag_at(u, pn->tok, "error", "'%.*s' is not a side of '%.*s', which is %s", t->len, TSTART(t), len, name, sides);
    return -1;
}

#define OPEN_SELF -2
#define OPEN_VAR -3
// A match on a union, whose value was checked: its arms name sides from here on, the value is the
// side word, and a function an arm names (`u64: double`) is called with the side's value. The local
// the value is the name of is in *local (-1: none, OPEN_SELF: self,
// OPEN_VAR: a module's variable). Returns the union, 0 when the value is not one.
static SymId open_union(Check *c, NodeId id, int ns, TypeId *types, int *local, SymId *var)
{
    Unit *u = c->u;
    *local = -1;
    int at = -1;
    for (int k = 0; k < ns && at < 0; k++)
    {
        at = union_type(types[k]) ? k : -1;
        if (type_kind(types[k]) == T_PTR && union_type(type_ref(types[k])) && NODE(u, id)->a)
        {
            diag_at(u, NODE(u, NODE(u, id)->a)->tok, "error", "this is a reference to a union: open what it refers to, "
                    "`if *v { ... }`");
            types[k] = T_NONE;
        }
    }
    if (at < 0)
    {
        return 0;
    }
    SymId st = type_ref(types[at]);
    if (ns != 1 || !NODE(u, id)->a)
    {
        diag_at(u, NODE(u, id)->tok, "error", NODE(u, id)->a ? "a union is opened alone: one match for it, and the "
                "other values inside its arms" : "a union is opened by name: `if v { ... }`");
        types[at] = T_NONE;
        return 0;
    }
    NodeId value = NODE(u, id)->a;
    NodeId name = value;
    while (NODE(u, name)->kind == AST_PAREN_GROUP ||
           (NODE(u, name)->kind == AST_UNARY_OP && TOK(u, NODE(u, name)->tok)->kind == TOK_STAR))
    {
        name = NODE(u, name)->a; // `if *b { ... }`: b is a reference to the side, inside its arm
    }
    if (NODE(u, name)->kind == AST_IDENT && !u->refs[name])
    {
        *local = is_self_node(u, name) && c->has_self ? OPEN_SELF
                                                      : local_find(c, token_name(TOK(u, NODE(u, name)->tok)));
    }
    else if (NODE(u, name)->kind == AST_IDENT && SYM(u->refs[name])->kind == SYM_CONST)
    {
        *local = OPEN_VAR;
        *var = u->refs[name];
    }
    for (NodeId arm = NODE(u, id)->b; arm; arm = NEXT(u, arm))
    {
        NodeId pat = NODE(u, arm)->a, r = NODE(u, arm)->b;
        int side = -1;
        if (NODE(u, arm)->aux || !pat || NEXT(u, pat))
        {
            continue; // (`else:`, or several patterns: reported below, as for any match)
        }
        if (!(NODE(u, pat)->aux & PAT_ANY))
        {
            side = side_named(c, pat, st);
            NODE(u, pat)->aux = (uint16_t)(PAT_SIDE | (side < 0 ? 0 : side) << PAT_SIDE_SHIFT);
            NODE(u, pat)->a = 0;
            NODE(u, pat)->b = 0;
        }
        SymId sym;
        TypeId type;
        if (NODE(u, r)->kind != AST_IDENT)
        {
            continue;
        }
        NameKind k = find_name(c, TOK(u, NODE(u, r)->tok), &sym, &type);
        if (k == NAME_SYMBOL && SYM(sym)->kind == SYM_IMPORT && module_binding_function(sym))
        {
            sym = module_binding_function(sym);
        }
        if ((k != NAME_SYMBOL && k != NAME_MEMBER) || SYM(sym)->kind != SYM_METHOD || side == union_nil(st))
        {
            continue;
        }
        NodeId given = copy_place(u, value);
        if (!given) // `f(x).(u64: double)`: the value gets a name, and double is given that name's side
        {
            hold_value(c, value, st);
            given = held_name(u, types[at]);
        }
        if (side >= 0)
        {
            open_side(c, given, st, side);
        }
        AstNode callee = *NODE(u, r);
        callee.flags |= AST_F_LAST;
        NodeId fn = node_append(u, callee);
        side_tables(u, fn);
        *NODE(u, r) = (AstNode){.kind = AST_CALL, .tok = callee.tok, .a = fn, .b = given,
                                .flags = callee.flags & NODE(u, r)->flags};
    }
    if (NODE(u, value)->kind != AST_HELD)
    {
        select_field(c, value, union_field(st, -1, NULL));
    }
    types[0] = T_U64;
    return st;
}

// The covers of a match's subjects (16). A match inside an arm of another has its own: the outer
// one goes on counting after it.
static Cover *covers_at(int depth)
{
    static Cover **levels;
    static size_t cap;
    if ((size_t)depth >= cap)
    {
        size_t had = cap;
        levels = (Cover **)grow(levels, &cap, (size_t)depth + 1, sizeof(Cover *));
        memset(levels + had, 0, (cap - had) * sizeof(Cover *));
    }
    if (!levels[depth])
    {
        levels[depth] = (Cover *)grow_or_die(NULL, 16 * sizeof(Cover));
    }
    return levels[depth];
}

static TypeId check_match(Check *c, NodeId id)
{
    Unit *u = c->u;
    AstNode *m = NODE(u, id);
    TypeId arm_want = c->arm_want;
    c->arm_want = T_NONE;
    arm_stages_are_values(u, id);
    TypeId types[16];
    NodeId params[16];
    int ns = match_subjects(c, id, types, params, 16);
    int open_local;
    SymId open_var = 0;
    SymId opened = cx.unions ? open_union(c, id, ns, types, &open_local, &open_var) : 0;
    m = NODE(u, id);
    int on_params = m->a == 0;
    NodeId only = ns && binding && c->fn && spec_of(c->fn) ? static_arm(c, id, types, params, ns) : 0;
    if (only)
    {
        // known while compiling: the other arms are not part of this specialization (not checked,
        // not generated), which is what ends a recursion over a field number
        if (ntaken < TAKEN_MAX)
        {
            taken[ntaken++].fn = c->fn;
            taken[ntaken - 1].match = id;
            taken[ntaken - 1].arm = only;
        }
        NodeId r = NODE(u, only)->b;
        int saved = c->nlocals, saved_base = c->block_base;
        c->block_base = c->nlocals;
        TypeId t;
        if (on_params && !is_statement(u, r) && c->ret != T_VOID)
        {
            check_return(c, only, r);
            t = T_VOID;
        }
        else
        {
            t = check_expr(c, r);
        }
        c->nlocals = saved;
        c->block_base = saved_base;
        return on_params || (m->aux & MATCH_STATEMENT) ? T_VOID : t;
    }
    if (!ns)
    {
        MvFork fork;
        mv_fork(c, &fork);
        for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
        {
            check_expr(c, NODE(u, arm)->b);
            mv_arm(c, &fork, NODE(u, arm)->b);
        }
        mv_join(c, &fork, 0);
        return T_NONE;
    }
    // One cover per subject; an arm adds to the subject it tests when the others are names
    // (one column decides). With several literal columns only the last arm is followed.
    Cover *covers = covers_at(c->match_depth);
    for (int s = 0; s < ns; s++)
    {
        // the counts only: lo, hi and str are read below n and nstr (a whole Cover is 9 KB, and
        // zeroing it touched three pages per subject)
        Cover *cv = &covers[s];
        cv->type = types[s];
        cv->all = cv->n = cv->nstr = cv->overflow = 0;
        cv->sides = opened ? union_sides(opened) : 0;
    }
    // The local each subject is (a name matched, or a parameter): its range fact in an arm.
    int subj_local[16];
    NameId subj_name[16];
    for (int k = 0; k < ns; k++)
    {
        subj_local[k] = -1;
        subj_name[k] = 0;
        NodeId value = m->a;
        for (int j = 0; value && j < k; j++)
        {
            value = NEXT(u, value);
        }
        uint32_t name_tok = on_params ? (params[k] && SYM(c->fn)->unit == u->id ? NODE(u, params[k])->tok : 0)
                          : value && NODE(u, value)->kind == AST_IDENT ? NODE(u, value)->tok : 0;
        if (!name_tok)
        {
            continue;
        }
        NameId want = token_name(TOK(u, name_tok));
        subj_name[k] = want;
        subj_local[k] = local_find(c, want);
    }
    TypeId result = T_NONE;
    int value_arms = 1, index = 0, all_names_last = 0;
    uint32_t takes_all = 0; // the arm with `_` in each place (or `else:`): an arm after it never runs
    NodeId last_arm = 0;
    MvFork fork;
    mv_fork(c, &fork);
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm), index++)
    {
        last_arm = arm;
        const AstNode *a = NODE(u, arm);
        int saved = c->nlocals, saved_base = c->block_base;
        c->block_base = c->nlocals;
        int np = 0, literal_col = -1, literals = 0, runtime = 0;
        int lone_any = !a->aux && NODE(u, a->a)->kind == AST_PATTERN && (NODE(u, a->a)->aux & PAT_ANY) &&
                       !NEXT(u, a->a);
        for (NodeId pat = a->a; pat; pat = NEXT(u, pat), np++)
        {
            const AstNode *pn = NODE(u, pat);
            if (np >= ns || (pn->aux & PAT_ANY))
            {
                continue;
            }
            if (pn->aux & PAT_COND)
            {
                char x[64];
                TypeId ct = check_expr(c, pn->a);
                if (ct != T_BOOL && ct != T_NONE)
                {
                    diag_at(u, pn->tok, "error", "a condition as a pattern is a bool; this one is %s",
                            type_str(ct, x, sizeof(x)));
                }
                runtime++; // tested when the program runs, in its place: it takes no values the compiler counts
                continue;
            }
            if (pn->aux & PAT_NAME)
            {
                if (!name_pattern(c, pn, types[np], subj_name[np]))
                {
                    runtime++; // compared when the program runs: it adds nothing the compiler can count
                    continue;
                }
            }
            else if (pn->aux & PAT_ENDS)
            {
                for (NodeId e = pn->a; e; e = e == pn->a ? pn->b : 0)
                {
                    check_expr(c, e);
                }
                Pattern pt;
                if (!ends_pattern(u, pn, types[np], &pt, 1))
                {
                    literals = 2; // reported: no cover from this arm
                }
            }
            else
            {
                Pattern pt;
                pattern_from(u, pn, types[np], &pt, 1);
            }
            literals++;
            literal_col = np;
        }
        if (lone_any)
        {
            np = ns; // `_` alone: every value of every parameter
        }
        else if (ns > 1 && !a->aux)
        {
            diag_at(u, a->tok, "error", "this match has %d values: write one pattern for each, in parentheses "
                                        "(`(0, _): ...`), or `_` alone for all of them",
                    ns);
            np = ns;
            literals = 2; // reported: no cover
        }
        if (np != ns)
        {
            diag_at(u, a->tok, "error", "this arm has %d pattern%s, but the match has %d value%s (%s)", np,
                    np == 1 ? "" : "s", ns, ns == 1 ? "" : "s",
                    on_params ? "one per parameter" : "one per value after `if`");
        }
        else if (all_names_last)
        {
            const Token *all = TOK(u, takes_all);
            int line, col;
            source_pos(u->src, TSTART(all), &line, &col);
            diag_at(u, a->tok, "error", "this arm never runs: the arm at line %d (%s) takes every value. "
                                        "Move it above that arm, or remove it",
                    line, all->kind == TOK_ELSE ? "`else:`" : "`_` in each place");
        }
        else if (runtime)
        {
            // A value known only at run time: the arm is tested in its place, first wins, and the
            // compiler counts nothing from it (neither coverage nor overlap).
        }
        else if (literals <= 1)
        {
            int col = literals ? literal_col : 0;
            NodeId pat = a->a;
            for (int k = 0; k < col; k++)
            {
                pat = NEXT(u, pat);
            }
            if (literals == 0)
            {
                all_names_last = 1;
                takes_all = a->tok;
                int full = ns == 1 && cover_full(&covers[0]);
                if (full)
                {
                    diag_at(u, a->tok, "error", "this arm never runs: the arms above already take every "
                                                "value. Remove it");
                }
            }
            else
            {
                char overlap[100];
                int took = cover_take(u, &covers[col], pat, overlap, sizeof(overlap));
                if (!took)
                {
                    diag_at(u, a->tok, "error", "this arm never runs: the arms above already take every "
                                                "value it takes. Move it above them, or remove it");
                }
                else if (took == 2)
                {
                    diag_at(u, a->tok, "error", "this arm overlaps an arm above on %s: arms take disjoint "
                                                "values, so what each takes is what it says. Leave %s out of "
                                                "this one", overlap, overlap);
                }
            }
        }
        // Inside the arm, the value keeps its name and is known to be in the arm's values: when
        // those exclude 0 and the arm does not assign to it, a division by it needs no guard.
        NodeId r = a->b;
        int fact = -1, fact_below = -1;
        if (literals == 1 && literal_col >= 0 && subj_local[literal_col] >= 0)
        {
            NodeId pat = a->a;
            for (int k = 0; k < literal_col; k++)
            {
                pat = NEXT(u, pat);
            }
            Pattern pt;
            if (sema_arm_pattern(u, pat, types[literal_col], &pt) && pt.kind != PATTERN_TEXT &&
                types[literal_col] != T_BOOL)
            {
                Exact lo = cover_value(types[literal_col], pt.lo);
                Exact hi = pt.kind == PATTERN_RANGE ? cover_value(types[literal_col], pt.hi) : lo;
                const Local *lc = &c->locals[subj_local[literal_col]];
                int unchanged = !assigns_to(u, r, lc->name);
                if ((lo > 0 || hi < 0) && !lc->nonzero && unchanged)
                {
                    fact = subj_local[literal_col];
                    c->locals[fact].nonzero = 1;
                }
                if (lo >= 0 && !lc->below && unchanged) // an index below hi + 1 needs no bounds check
                {
                    fact_below = subj_local[literal_col];
                    c->locals[fact_below].below = (uint64_t)hi + 1;
                }
            }
        }
        TypeId t;
        if (on_params && !is_statement(u, r) && c->ret != T_VOID)
        {
            check_return(c, arm, r);
            t = c->ret;
        }
        else
        {
            int side = opened && np == 1 && (NODE(u, a->a)->aux & PAT_SIDE) && open_local != -1
                           ? 1 + PAT_SIDE_OF(NODE(u, a->a)->aux)
                           : 0;
            int self_side = c->self_side, var_side = c->var_side;
            SymId var = c->open_var;
            if (side && open_local == OPEN_SELF)
            {
                c->self_side = side;
            }
            else if (side && open_local == OPEN_VAR)
            {
                c->open_var = open_var;
                c->var_side = side;
            }
            else if (side)
            {
                c->locals[open_local].side = (uint8_t)side;
            }
            c->expect = arm_want;
            t = check_expr(c, r);
            c->self_side = self_side;
            c->open_var = var;
            c->var_side = var_side;
            if (side && open_local >= 0)
            {
                c->locals[open_local].side = 0;
            }
            a = NODE(u, arm);
            m = NODE(u, id);
            if (is_statement(u, r) || t == T_VOID)
            {
                value_arms = 0;
            }
        }
        mv_arm(c, &fork, on_params ? 0 : r);
        if (value_arms && !on_params)
        {
            char x[64], y[64];
            if (result == T_NONE || result == T_INT_LIT)
            {
                if (result == T_INT_LIT && !fits(T_INT_LIT, t) && t != T_NONE)
                {
                    diag_at(u, a->tok, "error", "this arm gives %s, but the arms above give a number",
                            type_str(t, x, sizeof(x)));
                }
                result = t == T_NONE ? result : t;
            }
            else if (!fits(t, result) && t != T_NONE)
            {
                diag_at(u, a->tok, "error", "this arm gives %s, but the arms above give %s: every arm of a "
                                            "match used as a value gives the same type",
                        type_str(t, x, sizeof(x)), type_str(result, y, sizeof(y)));
            }
        }
        if (fact >= 0)
        {
            c->locals[fact].nonzero = 0;
        }
        if (fact_below >= 0)
        {
            c->locals[fact_below].below = 0;
        }
        c->nlocals = saved;
        c->block_base = saved_base;
    }
    mv_join(c, &fork, 0);
    // Every value must be taken: `_` last, or literals that cover the whole type.
    int full = all_names_last;
    for (int s = 0; s < ns && !full; s++)
    {
        full = ns == 1 && cover_full(&covers[s]);
    }
    // A statement may leave values untaken (it does nothing for them): a warning. A value, or a
    // body that returns one, takes them all.
    const char *level = opened ? "error" : (m->aux & MATCH_STATEMENT) || (on_params && c->ret == T_VOID) ? "warning" : "error";
    SymId err_callee = 0; // `if e { ... }` with `n, e := f()`: checked against f's set, at the end
    if (!full && ns == 1 && types[0] == T_ERROR && m->a && NODE(u, m->a)->kind == AST_IDENT &&
        !(m->aux & MATCH_PARTIAL))
    {
        NameId en = token_name(TOK(u, NODE(u, m->a)->tok));
        int at = local_find(c, en);
        if (at >= 0)
        {
            err_callee = c->locals[at].err_of;
        }
    }
    if (err_callee)
    {
        if (nerr_matches == err_matches_cap)
        {
            uint32_t nc = err_matches_cap ? err_matches_cap * 2 : 16;
            ErrMatch *grown = (ErrMatch *)arena_alloc(nc * sizeof(ErrMatch));
            if (nerr_matches)
            {
                memcpy(grown, err_matches, nerr_matches * sizeof(ErrMatch));
            }
            err_matches = grown;
            err_matches_cap = nc;
        }
        ErrMatch *em = &err_matches[nerr_matches++];
        *em = (ErrMatch){u, *TOK(u, m->tok), err_callee, !(m->aux & MATCH_STATEMENT) && value_arms, 0, {0}};
        for (NodeId arm = m->b; arm && em->ntaken < 32; arm = NEXT(u, arm))
        {
            Pattern pt;
            if (sema_arm_pattern(u, NODE(u, arm)->a, T_ERROR, &pt) && pt.kind == PATTERN_VALUE)
            {
                em->taken[em->ntaken++] = pt.lo;
            }
        }
    }
    else if (!full && opened) // every side, also in a statement or a stage: a side left out is not seen
    {
        char gaps[256] = "", one[64];
        size_t len = 0;
        for (int k = 0, n = union_sides(opened); k < n && len < sizeof(gaps); k++)
        {
            if (!cover_has(&covers[0], k, k))
            {
                side_text(opened, k, one, sizeof(one));
                len += (size_t)snprintf(gaps + len, sizeof(gaps) - len, "%s%s", len ? ", " : "", one);
            }
        }
        int nlen;
        const char *name = symbol_name(opened, &nlen);
        diag_at(u, m->tok, level, "not every side of '%.*s' is taken: no arm takes %s. Add it, or end with `_: ...`, "
                                  "which takes the rest", nlen, name, gaps);
    }
    else if (!full && (m->aux & MATCH_PARTIAL)) // a pipe stage: what no arm takes goes on (std.md §14)
    {
        if (value_arms && result != T_NONE && !(m->aux & MATCH_STATEMENT))
        {
            char x[64], y[64];
            if (ns != 1 || !(fits(types[0], result) || (types[0] == T_INT_LIT && fits(T_INT_LIT, result))))
            {
                diag_at(u, m->tok, "error",
                        "the values no arm takes go on as the stage's value, but they are %s and the arms give "
                        "%s: end with `_: ...`",
                        type_str(types[0], x, sizeof(x)), type_str(result, y, sizeof(y)));
            }
            NODE(u, id)->aux |= MATCH_PASS;
        }
    }
    else if (!full)
    {
        char gaps[160] = "";
        if (ns == 1 && types[0] != T_STR && type_is_int(types[0]) | (types[0] == T_BOOL))
        {
            cover_gaps(&covers[0], gaps, sizeof(gaps));
        }
        if (gaps[0])
        {
            diag_at(u, m->tok, level, "not every value is taken: no arm takes %s. Add arms for them, or end "
                                      "with `_: ...`, which takes the rest", gaps);
        }
        else
        {
            diag_at(u, m->tok, level, "not every value is taken: end with `_: ...`, which takes the rest");
        }
    }
    else if (!all_names_last && last_arm)
    {
        NODE(u, id)->aux |= MATCH_LAST_FREE; // literals that cover the type: the last one needs no test
    }
    if (on_params)
    {
        return T_VOID;
    }
    return value_arms ? (result == T_NONE ? T_NONE : result) : T_VOID;
}

// Makes sure the per-node tables cover every node, and clears the entries of [from, size).
static void side_tables(Unit *u, NodeId from)
{
    if (u->nodes.size > u->side_cap)
    {
        // Sized like the node array, which already has room for the largest body.
        size_t cap = u->nodes.cap > u->nodes.size ? u->nodes.cap : u->nodes.size;
        TypeId *types = (TypeId *)arena_alloc(cap * sizeof(TypeId));
        SymId *refs = (SymId *)arena_alloc(cap * sizeof(SymId));
        if (u->side_cap)
        {
            memcpy(types, u->types, u->side_cap * sizeof(TypeId));
            memcpy(refs, u->refs, u->side_cap * sizeof(SymId));
        }
        u->types = types;
        u->refs = refs;
        u->side_cap = cap;
    }
    memset(u->types + from, 0, (u->nodes.size - from) * sizeof(TypeId));
    memset(u->refs + from, 0, (u->nodes.size - from) * sizeof(SymId));
}

// Checks one function. `fn` is a method declaration or a function literal; `sym` is its
// symbol when it is a declared function (0 for a literal inside another body).
//
// This is where memory is kept small. A deferred body is tokenized and parsed here, into
// the tails of the token and node arrays; its module paths and types are checked; the
// backend, if one is running, emits the function while the body is in memory; then both
// tails are cut off again. At any moment the compiler holds the declarations of the file
// plus the tokens and tree of one function.
// Does every way through `block` end in a `return`? Without conditionals or loops there is one
// way: a `return` among its statements, or in a block among them.
static int always_returns(const Unit *u, NodeId block)
{
    const AstNode *n = NODE(u, block);
    if (n->kind == AST_RETURN)
    {
        return 1;
    }
    if (n->kind == AST_IF) // both branches return
    {
        const AstNode *br = NODE(u, n->b);
        return br->b && always_returns(u, br->a) && always_returns(u, br->b);
    }
    if (n->kind == AST_MATCH) // every arm returns: on parameters, a value is the return
    {
        for (NodeId arm = n->b; arm; arm = NEXT(u, arm))
        {
            NodeId r = NODE(u, arm)->b;
            if (!(n->a == 0 && !is_statement(u, r)) && !always_returns(u, r))
            {
                return 0;
            }
        }
        return 1;
    }
    if (n->kind != AST_BLOCK)
    {
        return 0;
    }
    for (NodeId s = n->a; s; s = NEXT(u, s))
    {
        if (always_returns(u, s))
        {
            return 1;
        }
    }
    return 0;
}

// The `arena` context's type (a struct named arena, or a reference to one).
static int is_arena(TypeId t)
{
    if (type_kind(t) == T_PTR)
    {
        t = type_ref(t);
    }
    if (type_kind(t) != T_STRUCT)
    {
        return 0;
    }
    int len;
    const char *name = symbol_name(type_ref(t), &len);
    return len == 5 && memcmp(name, "arena", 5) == 0;
}

// `{}`: the zero value of the type it is given (the owner, after R42)
static int is_zero_literal(const Unit *u, NodeId e)
{
    return NODE(u, e)->kind == AST_STRUCT_LIT && NODE(u, e)->aux == 3;
}

// `[..]T` is, for now, the type of an immutable parameter only: a view of the caller's array,
// read in place. A local, a result or a field of it waits for the std types array and vec.
// A slice that is, for now, a parameter's or an immutable local's only. Not a []u8 ([..]u8): a
// result, a module variable, a mutable local or parameter of it are built (one rebinds the view;
// its bytes stay read only).
static int dyn_only(TypeId t)
{
    return type_is_slice(t) && t != T_STR;
}

static void dyn_only_param(Unit *u, uint32_t tok)
{
    diag_at(u, tok, "error",
            "a slice ([..]T) is, for now, an immutable parameter's or local's type (`xs: [..]u32`, `ys := xs[2..]`): "
            "it reads an array in place. A result, a field or a mutable one is not built yet");
}

// `xs[a..]`, `xs[..n]`: a slice, as in Rust (the owner, after R43), of an array, of what a
// pointer to one points to, or of another slice: a [..]T over the same elements. A bound the
// compiler knows is checked against an array's length now; any other, when it runs.
static TypeId check_slice(Check *c, NodeId id, TypeId base)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    if (type_kind(base) == T_PTR && type_kind(type_ref(base)) == T_ARRAY)
    {
        base = type_ref(base);
    }
    if (type_kind(base) != T_ARRAY && !type_is_slice(base))
    {
        char got[64];
        diag_at(u, n->tok, "error",
                base == T_STR ? "a []u8 cannot be sliced yet: it keeps the string's representation (R40)"
                              : "only an array or a slice can be sliced, not %s",
                type_str(base, got, sizeof(got)));
        return T_NONE;
    }
    Exact k;
    int known = exact_value(u, n->b, &k);
    // a start may be the length (an empty slice); an end is an element's index, taken
    Exact past = (n->aux & INDEX_FROM) ? (Exact)type_len(base) : (Exact)type_len(base) - 1;
    if (known && type_kind(base) == T_ARRAY && (k < 0 || k > past))
    {
        char got[64];
        diag_at(u, NODE(u, n->b)->tok, "error", "%s %lld is past the end of %s (0 to %lld)",
                (n->aux & INDEX_FROM) ? "the slice's start" : "the slice's end", (long long)k,
                type_str(base, got, sizeof(got)), (long long)past);
    }
    if (!known || type_is_slice(base))
    {
        note_panic(c, PANIC_INDEX);
    }
    return type_make(type_kind(base) == T_DYN_MUT ? T_DYN_MUT : T_DYN, type_ref(base)); // a writing one's slices write
}

// `&a`, `&q.inner`, `&a[2]`: the local or parameter a reference is taken of, reached by fields and
// elements without a reference on the way (through one, the place is the pointee's). Its name's
// node in *ident, and how it is immutable: 1 bound (`a := ...`), 2 a type-last local, 3 a type-last
// parameter, 4 a bound module variable (`g := ...`), 5 a type-last one (`g: T = ...`); 0 when it
// may be written (type-first), or is no variable. A field follows its own declaration (place_field):
// 0 in a mutable one, 6 in a type-last one, whose node is then in *ident. But what is in a module
// variable of 4 or 5 is as it: that one is a constant, with no memory of its own.
static int immutable_root(Check *c, NodeId id, NodeId *ident)
{
    Unit *u = c->u;
    int field = place_field(u, id);
    NodeId of = id; // the type-last field the place is in
    while (field == 2 && !(NODE(u, of)->kind == AST_SELECTOR && !(NODE(u, of)->aux & SELECTOR_BODY) && u->refs[of] &&
                           SYM(u->refs[of])->kind == SYM_FIELD))
    {
        of = NODE(u, of)->a;
    }
    const AstNode *n = NODE(u, id);
    for (;;) // (each step goes down the tree: it ends, however long the chain)
    {
        int field = n->kind == AST_SELECTOR &&
                    ((n->aux & SELECTOR_BODY) || (u->refs[id] && SYM(u->refs[id])->kind == SYM_FIELD));
        int element = n->kind == AST_INDEX && !(n->aux & (INDEX_FROM | INDEX_TO));
        if (n->kind == AST_PAREN_GROUP)
        {
            id = n->a;
        }
        else if ((field || element) && type_kind(u->types[n->a]) != T_PTR && !type_is_slice(u->types[n->a]) &&
                 u->types[n->a] != T_STR)
        {
            id = n->a;
        }
        else
        {
            break;
        }
        n = NODE(u, id);
    }
    *ident = of;
    if (n->kind != AST_IDENT || (c->has_self && is_self_node(u, id)))
    {
        return field == 2 ? 6 : 0;
    }
    int k = local_find(c, token_name(TOK(u, n->tok)));
    if (k < 0)
    {
        SymId s = u->refs[id];
        if (!s || SYM(s)->kind != SYM_CONST || (SYM(s)->flags & SYM_F_MUT) || SYM(s)->owner || !SYM(s)->decl)
        {
            return field == 2 ? 6 : 0;
        }
        const Unit *du = &cx.units[SYM(s)->unit];
        int kind = NODE(du, SYM(s)->decl)->kind;
        if (kind != AST_DEFINE && kind != AST_FIELD_DECL)
        {
            return 0;
        }
        *ident = id;
        return kind == AST_DEFINE ? 4 : 5;
    }
    if (field == 2)
    {
        return 6;
    }
    // (a for's name is a copy of an element, gone at the end of the turn: a write there is lost)
    if (c->locals[k].mut || c->locals[k].context || (field && c->locals[k].bound != 2))
    {
        return 0;
    }
    *ident = id;
    return c->locals[k].bound ? 1 : c->locals[k].param ? 3 : 2;
}

// `&x[1..]`: a slice that writes (as Rust's `&mut y[1..]`), of an array the function may change:
// a mutable local or parameter (type-first), what a pointer points to, or a slice that writes.
// 0 after saying why not.
static int writable_slice(Check *c, NodeId id)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(u, id);
    }
    if (n->kind != AST_INDEX || !(n->aux & (INDEX_FROM | INDEX_TO)))
    {
        diag_at(u, n->tok, "error", "`&` makes a slice that writes from a slice expression, `&x[1..]`: "
                "a slice that reads cannot be made one that writes");
        return 0;
    }
    id = n->a;
    n = NODE(u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(u, id);
    }
    TypeId base = u->types[id];
    if (type_kind(base) == T_DYN_MUT || (type_kind(base) == T_PTR && type_kind(type_ref(base)) == T_ARRAY))
    {
        return 1;
    }
    if (n->kind == AST_INDEX && (n->aux & (INDEX_FROM | INDEX_TO)))
    {
        return writable_slice(c, id); // `&x[1..][..2]`: x's
    }
    if (type_kind(base) == T_ARRAY && n->kind == AST_IDENT)
    {
        int at = local_find(c, token_name(TOK(u, n->tok)));
        if (at >= 0 && c->locals[at].mut)
        {
            return 1;
        }
        const Token *name = TOK(u, n->tok);
        diag_at(u, n->tok, "error", "'%.*s' is immutable: a slice that writes needs an array declared type-first, "
                "`[N]T %.*s`", name->len, TSTART(name), name->len, TSTART(name));
        return 0;
    }
    diag_at(u, n->tok, "error", "a slice that writes is of a local or parameter array, of what a pointer points to, "
            "or of another slice that writes");
    return 0;
}

static void card_note(SymId fn, SymId owner, int literal);
static int body_put_back(Check *c, SymId sym);
// Where each table of facts was when the check of a body began: the card of that body is what it noted
// after (card_keep).
enum
{
    CR_EDGES, CR_IDS, CR_WHERE, CR_OWN, CR_GIVES, CR_VIEWS, CR_TABLES
};
typedef struct
{
    size_t from[CR_TABLES];
    size_t asks, compared, types;
    uint32_t nunits, outputs;
    int warnings, ran; // ran: the compiler ran it before, and some effects of it are noted already
} CardMark;
static CardMark card_begin(SymId fn);
static void card_keep(SymId fn, const CardMark *from, uint32_t nliterals);
static void check_callable(Check *c, NodeId fn, SymId owner, SymId sym)
{
    Unit *u = c->u;
    if (sym && SYM(sym)->kind == SYM_METHOD && !spec_of(sym) && sema_is_generic(sym))
    {
        return; // made once per type at its calls (specialize): never on its own
    }
    // A specialization reads its bound names (T, i) in its signature and body; any other function
    // reads none (a function literal keeps the binding of the body it is in).
    const Spec *saved_binding = binding;
    if (sym && spec_of(sym))
    {
        binding = spec_of(sym);
        forget_taken(sym);
    }
    else if (sym && SYM(sym)->kind == SYM_METHOD)
    {
        binding = NULL;
    }
    // Copies, not a pointer: parsing the body may move the node array.
    uint8_t flags = NODE(u, fn)->flags;
    uint8_t kind = NODE(u, fn)->kind;
    int records = sym && kind != AST_FN_LIT && !capture_mir && !u->is_manifest && SYM(sym)->kind == SYM_METHOD;
    int carded = records && opt.code_cache && !cx.quiet;
    CardMark card_from = {0};
    if (carded && body_put_back(c, sym))
    {
        if (sym < literals_cap && literals[sym].last && literal_specs_waiting(sym))
        {
            sema_drain_specs(); // in their turn, as after its check
        }
        binding = saved_binding;
        return; // its card and its code, as the last build left them (CACHE-03)
    }
    if (carded && for_unread_literal(sym))
    {
        diag_again();
        binding = saved_binding;
        return;
    }
    if (records)
    {
        codegen_check_begin(u, sym); // its product's log, from its check (the cache, F2)
    }
    if (carded)
    {
        card_from = card_begin(sym);
    }
    NodeId params = NODE(u, fn)->a;
    NodeId ret_node = fn_ret_node(u, fn);
    NodeId body = fn_body(u, fn);
    uint32_t deferred_tok = body;
    size_t mark = u->nodes.size;
    size_t tok_mark = u->tokens.size;
    // A specialization checked while another of the same function is (soma for i + 1 inside soma
    // for i): that one's body is parsed in the declaration, so this one parses its own copy, and
    // gives the declaration back as it found it.
    int nested = 0;
    NodeId outer_body = 0;
    uint8_t outer_flags = 0, outer_sig_flags = 0;
    if (sym && spec_of(sym) && !(flags & AST_F_LAZY) && generic_body_token(spec_of(sym)->of))
    {
        nested = 1;
        outer_body = body;
        outer_flags = flags;
        outer_sig_flags = NODE(u, NODE(u, fn)->b)->flags;
        deferred_tok = body = generic_body_token(spec_of(sym)->of);
        flags |= AST_F_LAZY;
    }

    if (flags & AST_F_LAZY)
    {
        uint64_t t = opt.timing ? clock_ns() : 0;
        Span was = span_enter(SPAN_PARSE);
        body = parse_function_body(u, deferred_tok);
        span_leave(was);
        if (opt.timing)
        {
            phase_end(PHASE_PARSE, t);
        }
        if (!body)
        {
            u->nodes.size = mark; // errors inside, already reported
            u->tokens.size = tok_mark;
            if (sym)
            {
                note_seen(sym); // (not read again for what it keeps or returns, nor taken for the worst)
            }
            if (nested)
            {
                fn_set_body(u, fn, outer_body);
                NODE(u, fn)->flags = outer_flags;
                NODE(u, NODE(u, fn)->b)->flags = outer_sig_flags;
            }
            binding = saved_binding;
            return;
        }
        fn_set_body(u, fn, body);
        NODE(u, fn)->flags = (uint8_t)(flags & ~AST_F_LAZY);
        NODE(u, NODE(u, fn)->b)->flags &= (uint8_t)~AST_F_LAZY;
        side_tables(u, (NodeId)mark);
        module_body_nodes(u, (NodeId)mark);
    }

    // Only the scalars are saved: the locals stay where they are, which is also what lets a
    // nested function literal see the enclosing ones.
    SymId saved_owner = c->owner;
    int saved_self = c->has_self, saved_in = c->in_callable, saved_base = c->block_base;
    int saved_locals = c->nlocals;
    TypeId saved_ret = c->ret;
    SymId saved_literal = c->literal;
    SymId saved_fn = c->fn;
    int saved_fn_base = c->fn_base;
    int saved_mv_on = c->mv_on, saved_loop = c->loop_base, saved_heap_on = c->heap_on;
    size_t vw_mark = vw_n; // (its locals' terms end with it)
    int saved_vw_on = c->vw_on;
    c->mv_on = kind == AST_FN_LIT ? c->mv_on : 0; // (a literal moves none of the locals around it)
    c->heap_on = kind == AST_FN_LIT ? c->heap_on : 0;
    c->loop_base = 0;
    c->fn = vw_fn = sym;
    if (sym)
    {
        note_seen(sym); // its body: what it can raise is noted as it is checked
    }
    if (sym && SYM(sym)->kind == SYM_METHOD)
    {
        // A pattern that does not match goes on to the next clause: what it does, raises and lets
        // fail, the call does.
        spec_next_clause(c, sym);
        note_edge(c, sema_next_clause(u, sym), EE_ERRORS | EE_PANICS | EE_CALLS);
        vw_next_clause(sym, sema_next_clause(u, sym)); // and what its result views
    }
    c->literal = kind == AST_FN_LIT ? sym : 0;
    c->fn_base = c->nlocals;
    SymId saved_body_owner = c->body_owner;
    uint32_t saved_nliterals = c->nliterals;
    if (kind != AST_FN_LIT)
    {
        c->nliterals = 0;
        c->body_owner = sym;
    }
    int pushed_lit = kind == AST_FN_LIT && c->nlits < 16;
    if (pushed_lit)
    {
        c->lits[c->nlits] = sym;
        c->lit_base[c->nlits++] = c->nlocals;
    }

    c->owner = owner;
    c->has_self = (flags & AST_F_SELF) ? 1 : (kind == AST_FN_LIT && saved_self);
    c->vw_on = c->has_self;
    c->in_callable = 1;
    // a literal's facts are its function's: it may run where that one is called (pw_literal_end)
    int pw_inner = kind == AST_FN_LIT && pw_depth;
    uint32_t pw_params[29];
    PwBody pw_body = {{(uint32_t)pw_nkeys, (uint32_t)pw_nalias, (uint32_t)pw_npass, (uint32_t)pw_nwrite}, 0, 0, 0, 0, 0};
    if (!pw_inner)
    {
        pw_body_begin(c, &pw_body);
    }
    SymId outer_result = result_of;
    result_of = kind == AST_FN_LIT ? 0 : sym; // `[.]T`: what the body returns
    c->ret = resolve_type(u, ret_node, owner, 1);
    result_of = outer_result;
    if (dyn_only(c->ret))
    {
        dyn_only_param(u, ret_node ? NODE(u, ret_node)->tok : NODE(u, fn)->tok);
        c->ret = T_NONE;
    }
    int saved_fails = c->fails, saved_gives_nil = c->gives_nil;
    {
        NodeId sig = NODE(u, fn)->b;
        c->fails = sig && (NODE(u, sig)->aux & SIG_FAILS);
        c->gives_nil = sig && (NODE(u, sig)->aux & SIG_NIL);
    }
    c->block_base = c->nlocals;

    int param_at = 0, pw_nparams = 0; // its place among the parameters, `self` apart
    for (NodeId p = params; p; p = NEXT(u, p))
    {
        const Token *name = TOK(u, NODE(u, p)->tok);
        if (NODE(u, p)->flags & AST_F_PATTERN)
        {
            uint64_t value;
            sema_pattern(u, p, owner, &value, 1); // a pattern binds no name: only its fit is checked
            param_at++;
            continue;
        }
        if (!is_self_token(TSTART(name), (int)name->len))
        {
            TypeId pt = param_type(u, p, owner, 1);
            if (dyn_only(pt) && (NODE(u, p)->flags & AST_F_MUT))
            {
                dyn_only_param(u, NODE(u, p)->tok); // `[..]u32 xs`: the view is read, never written
            }
            if (NODE(u, p)->flags & AST_F_MUT)
            {
                note_frame(c, pt); // the body's own copy
            }
            push_local(c, NODE(u, p)->tok, pt, (NODE(u, p)->flags & AST_F_MUT) != 0);
            if (!pw_inner && c->locals[c->nlocals - 1].key)
            {
                pw_roots[c->locals[c->nlocals - 1].key] = pw_bit(param_at); // (a literal's: what any may reach)
            }
            for (; pw_nparams < param_at && pw_nparams < 29; pw_nparams++)
            {
                pw_params[pw_nparams] = 0; // (a pattern)
            }
            if (param_at < 29)
            {
                pw_params[pw_nparams++] = c->locals[c->nlocals - 1].key;
            }
            param_at++;
            c->locals[c->nlocals - 1].param = 1;
            if ((NODE(u, p)->flags & AST_F_MUT) && type_kind(pt) == T_ARRAY) // `[3]u8 a`: its own copy
            {
                dies_mark(c, &c->locals[c->nlocals - 1], DIES_COPY);
            }
            else if (holds_array(pt)) // a struct given by value: its arrays are the function's copy
            {
                dies_mark(c, &c->locals[c->nlocals - 1], DIES_STRUCT);
            }
            if (c->locals[c->nlocals - 1].dies != DIES_COPY && (vw_carries(pt) || type_kind(pt) == T_ARRAY))
            {
                VwTerm t = {0}; // what it views is the caller's: a result that views it, the function's mask
                t.bit = pw_bit(param_at - 1);
                Local *given = &c->locals[c->nlocals - 1];
                given->vt = (uint32_t)vw_n;
                vw_add(&t, given->vt);
                if (type_kind(pt) == T_PTR)
                {
                    t.own = 1; // (the address it is given)
                    vw_add(&t, given->vt);
                }
                given->nvt = (uint32_t)(vw_n - given->vt);
                c->vw_on = 1;
            }
            if (NODE(u, p)->flags & AST_F_CONTEXT)
            {
                c->locals[c->nlocals - 1].context = 1;
                if (is_arena(c->locals[c->nlocals - 1].type))
                {
                    note_effect(c, FX_ALLOC, NODE(u, p)->tok); // it can allocate
                }
            }
        }
    }

    int saved_body_base = c->body_base;
    c->body_base = c->nlocals;
    size_t saved_tails = ntails, saved_tail_base = c->tail_base;
    c->tail_base = ntails;
    if (c->ret == T_VOID || (flags & AST_F_ONELINE))
    {
        tail_mark(c, body);
    }
    if ((flags & AST_F_ONELINE) && NODE(u, fn)->kind == AST_FN_LIT && !ret_node)
    {
        TypeId made = check_expr(c, body); // `(k: u64): k * limit`: its result's type is the expression's
        TypeId declared = c->ret;
        c->ret = made; // (what it views of its parameters is its function's, as a `return` of it would)
        heap_kept(c, body, made, vw_the_result);
        vw_result(c, body);
        c->ret = declared;
    }
    else if (flags & AST_F_ONELINE)
    {
        check_return(c, body, body); // `T name(params): expr` returns the expression
    }
    else
    {
        check_expr(c, body);
        if (c->ret != T_VOID && c->ret != T_NONE && !always_returns(u, body))
        {
            const Token *at = TOK(u, NODE(u, fn)->tok);
            int len = (int)at->len;
            const char *name = TSTART(at);
            if (sym) // a literal is named by its binding, not by its '('
            {
                name = symbol_name(sym, &len);
            }
            char t[64];
            diag_at(u, NODE(u, fn)->tok, "error",
                    "'%.*s' returns %s, but its body can reach its end without `return`", len,
                    name, type_str(c->ret, t, sizeof(t)));
        }
    }

    c->body_base = saved_body_base;
    ntails = saved_tails;
    c->tail_base = saved_tail_base;
    if (pw_inner)
    {
        pw_literal_end(c, &pw_body, sym, pw_params, pw_nparams);
    }
    else
    {
        pw_body_end(c, &pw_body, sym);
    }
    c->literal = saved_literal;
    if (pushed_lit)
    {
        c->nlits--;
    }
    c->fn = vw_fn = saved_fn;
    c->fn_base = saved_fn_base;
    c->mv_on = saved_mv_on;
    c->heap_on = saved_heap_on;
    vw_n = vw_mark;
    c->vw_on = saved_vw_on;
    for (int i = 0; i < saved_locals && i < c->nlocals; i++)
    {
        if (c->locals[i].vt + c->locals[i].nvt > vw_n)
        {
            c->locals[i].nvt = 0; // (given terms in a literal, which cannot assign them: none)
        }
    }
    c->loop_base = saved_loop;
    c->owner = saved_owner;
    c->has_self = saved_self;
    c->in_callable = saved_in;
    c->block_base = saved_base;
    c->nlocals = saved_locals;
    c->ret = saved_ret;
    c->fails = saved_fails;
    c->gives_nil = saved_gives_nil;

    if (sym)
    {
        if (capture_mir)
        {
            comptime_capture(u, sym); // the compiler is going to run it
        }
        else if (!u->is_manifest) // a function of mod.modal runs only in the compiler: never generated
        {
            codegen_function(u, sym);
        }
    }
    if (records)
    {
        codegen_check_end(sym);
    }
    if (carded && (!c->nliterals || (flags & AST_F_LAZY)))
    {
        // (a body written in its declaration stays, and its literals with it: what the compiler runs
        // later finds them there, so it is read by every build)
        card_keep(sym, &card_from, c->nliterals);
    }
    c->body_owner = saved_body_owner;
    c->nliterals = kind == AST_FN_LIT ? c->nliterals : saved_nliterals;
    if (kind != AST_FN_LIT && !capture_mir && literal_specs_waiting(sym))
    {
        // a specialization made for a literal of this body (`apply(u64, 5, x: x * limit)`) is
        // checked now, while the literal's nodes are here: once the body is released they are gone
        sema_drain_specs();
    }
    if (opt.cache && sym && !capture_mir)
    {
        card_note(sym, c->body_owner, kind == AST_FN_LIT); // its facts are its file's, kept for the next run
    }
    if ((opt.cache || opt.code_cache) && sym && kind != AST_FN_LIT && body)
    {
        // the functions this body names (cache.c): the reach of a checked file, and the edges of
        // the call graph a function's machine code is kept under (a callee's body can be in its
        // code: inlined, or run by the optimizer for a call it folds)
        cache_note_body(u, body, sema_fn_origin(sym));
    }
    if (carded)
    {
        literals_settle(sym);
    }
    if (flags & AST_F_LAZY)
    {
        fn_set_body(u, fn, deferred_tok); // back to "not parsed": its tokens and nodes are gone
        NODE(u, fn)->flags = flags;
        NODE(u, NODE(u, fn)->b)->flags |= AST_F_LAZY;
        u->nodes.size = mark;
        u->tokens.size = tok_mark;
    }
    if (nested) // the outer specialization's body, as it was
    {
        fn_set_body(u, fn, outer_body);
        NODE(u, fn)->flags = outer_flags;
        NODE(u, NODE(u, fn)->b)->flags = outer_sig_flags;
    }
    binding = saved_binding;
}

// Depth is bounded by the parser's nesting limit, so this recursion is too.
// The field `name` of struct s (a field and its accessor may share a name), or 0.
static SymId field_named(SymId s, const Token *name)
{
    for (SymId m = scope_find_token(struct_scope(s), name); m; m = SYM(m)->next)
    {
        int len;
        const char *text = symbol_name(m, &len);
        if (SYM(m)->kind == SYM_FIELD && SYM(m)->owner == s && (uint32_t)len == name->len &&
            memcmp(text, TSTART(name), name->len) == 0)
        {
            return m;
        }
    }
    return 0;
}

// A branch of a fork that is a name alone (parse_fork made `crc: crc32(bytes)` of it): when the
// name is no free function but a method of the value's struct (`grow(self: buffer)`), the
// branch is that method on the value, `bytes.grow()`. (A call written in the braces stays as it
// is: its argument is after the struct's name; the one parse_fork gave is the value, before it.)
static void fork_method(Check *c, NodeId value, uint32_t lit_tok)
{
    Unit *u = c->u;
    const AstNode *call = NODE(u, value);
    NodeId fn = call->a, recv = call->b;
    if (call->kind != AST_CALL || !recv || NODE(u, fn)->kind != AST_IDENT || NODE(u, recv)->kind != AST_IDENT ||
        NODE(u, recv)->tok >= lit_tok)
    {
        return;
    }
    SymId sym;
    TypeId type;
    if (find_name(c, TOK(u, NODE(u, fn)->tok), &sym, &type) != NAME_MISSING)
    {
        return;
    }
    const Local *l = local_named(c, recv);
    SymId st = l ? struct_of(l->type) : 0;
    SymId m = st ? scope_find_token(struct_scope(st), TOK(u, NODE(u, fn)->tok)) : 0;
    if (m && SYM(m)->kind == SYM_METHOD)
    {
        NODE(u, fn)->kind = AST_SELECTOR; // `grow(bytes)` becomes `bytes.grow()`
        NODE(u, fn)->a = recv;
        NODE(u, value)->b = 0;
    }
}

// `point{ x, y: e }`. Every field is given (no field starts at a value nobody wrote), each once.
// It is built where point's fields are seen: in its methods, or anywhere when its face shows
// every field.
static TypeId check_struct_lit(Check *c, NodeId id, TypeId want)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    SymId s;
    int tl; // the struct's name, for the messages
    const char *tn;
    if (n->aux == 2) // `bytes.{ crc: crc32 }`: the struct of the place it goes
    {
        s = type_kind(want) == T_STRUCT ? type_ref(want) : 0;
        if (!s)
        {
            char w[64];
            if (want == T_NONE)
            {
                diag_at(u, n->tok, "error",
                        "this fork has no struct to make: it makes the struct of the place it goes, and no "
                        "type is known here. Give one, `summary s = bytes.{ ... }`, or write it, "
                        "`bytes.summary{ ... }`");
            }
            else
            {
                diag_at(u, n->tok, "error",
                        "this fork makes the struct of the place it goes, and that is %s here, not a "
                        "struct: write the struct, `bytes.summary{ ... }`",
                        type_str(want, w, sizeof(w)));
            }
            return T_NONE;
        }
        tn = symbol_name(s, &tl);
    }
    else if (n->b) // `pair(u8){ ... }`: the struct the type function makes
    {
        TypeId t = resolve_type(u, n->b, c->owner, 1);
        s = type_kind(t) == T_STRUCT ? type_ref(t) : 0;
        if (!s)
        {
            return T_NONE;
        }
        tn = symbol_name(s, &tl);
    }
    else
    {
        const Token *tname = TOK(u, n->tok);
        TypeId found;
        NameKind kind = find_name(c, tname, &s, &found);
        if (kind == NAME_MISSING)
        {
            report_missing(c, n->tok, 0);
            return T_NONE;
        }
        if (type_kind(alias_type(s)) == T_STRUCT) // `pair: point`, or `pair: vec(u8)`
        {
            s = type_ref(alias_type(s));
        }
        if (s && SYM(s)->kind == SYM_IMPORT) // `point := import("./geo").shapes.point`
        {
            s = module_binding_target(s);
        }
        if (!s || SYM(s)->kind != SYM_STRUCT)
        {
            diag_at(u, n->tok, "error", "'%.*s' is not a struct: a literal `name{ ... }` builds a struct",
                    tname->len, TSTART(tname));
            return T_NONE;
        }
        tn = TSTART(tname);
        tl = (int)tname->len;
    }
    if (sema_is_union(s))
    {
        char sides[256];
        sides_text(s, sides, sizeof(sides));
        diag_at(u, n->tok, "error", "'%.*s' is a union: it is made by the value of one side (%s), `%.*s v = ...`", tl,
                tn, sides, tl, tn);
        return T_NONE;
    }
    const Unit *home = &cx.units[SYM(s)->unit];
    int fork = n->aux != 0; // `bytes.summary{ crc: crc32 }`, `bytes.{ crc: crc32 }` (parse_fork)
    for (NodeId f = n->a; f; f = NEXT(u, f))
    {
        const AstNode *fn = NODE(u, f);
        const Token *fname = TOK(u, fn->tok);
        SymId field = fn->aux == 2 ? sema_body_field(type_make(T_STRUCT, s)) : field_named(s, fname);
        if (fn->aux == 2 && !field)
        {
            diag_at(u, fn->tok, "error", "a value without a name is a struct's nameless field, and '%.*s' has none: "
                    "give the field's name, `name: value`", tl, tn);
            check_expr(c, fn->a);
            continue;
        }
        if (fork)
        {
            fork_method(c, fn->a, n->tok);
        }
        c->pw_fork += fork; // a branch: it only reads what it shares
        c->expect = field ? symbol_type(c, field) : T_NONE; // `outer{ inner: v.{ ... } }`
        TypeId vt = check_expr(c, fn->a);
        no_kept_write_ref(c, fn->a); // `h{ p: &w }`
        c->pw_fork -= fork;
        if (!field)
        {
            diag_at(u, fn->tok, "error", "'%.*s' has no field '%.*s'", tl, tn, fname->len, TSTART(fname));
            continue;
        }
        for (NodeId g = n->a; g != f; g = NEXT(u, g))
        {
            if (u->refs[g] == field)
            {
                diag_at(u, fn->tok, "error", "'%.*s' is given twice", fname->len, TSTART(fname));
            }
        }
        u->refs[f] = field;
        note_use(c, field);
        mv_take(c, fn->a, fn->tok, MV_FIELD);
        TypeId ft = symbol_type(c, field); // (a view in it: where the literal goes decides, kept_view)
        char a[64], b[64];
        if (vt != T_NONE && vt != T_EXTERN && !fits(vt, ft))
        {
            diag_at(u, fn->tok, "error", "'%.*s' is %s, but this value is %s", fname->len, TSTART(fname),
                    type_str(ft, a, sizeof(a)), type_str(vt, b, sizeof(b)));
        }
        else if (vt == T_INT_LIT)
        {
            check_bounds(c, fn->a, ft); // `point{ x: 300 }` with a u8 x
        }
    }
    for (NodeId m = NODE(home, SYM(s)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL || NODE(home, m)->aux == FIELD_BODY)
        {
            continue; // (the nameless field may be left out: an empty body)
        }
        SymId field = field_named(s, TOK(home, NODE(home, m)->tok));
        int given = 0;
        for (NodeId f = n->a; f && !given; f = NEXT(u, f))
        {
            given = u->refs[f] == field;
        }
        if (!given)
        {
            const Token *missing = TOK(home, NODE(home, m)->tok);
            diag_at(u, n->tok, "error", "'%.*s' is not given: a literal gives every field (`%.*s{ ..., %.*s: 0 }`)",
                    missing->len, TSTART(missing), tl, tn, missing->len, TSTART(missing));
        }
    }
    return type_make(T_STRUCT, s);
}

// std/local.modal's local_take or local_give, loading the file (no import names it).
static int local_heap_used;

int sema_local_heap_used(void)
{
    return local_heap_used;
}

SymId sema_local_heap(int give)
{
    Unit *v = module_std_file("local");
    if (!v || v->broken || !v->scope)
    {
        return 0;
    }
    SymId s = scope_find(v->scope, give ? "local_give" : "local_take", give ? 10 : 10);
    return s && SYM(s)->kind == SYM_METHOD ? s : 0;
}

// `[n]u8 buf`, n known when it runs (the owner, after R57: its memory is a vec's, the system's):
// buf is a `*[..]T` over n zeroed elements, given back when the function returns or the block
// ends. Declared type-first (its elements are written), with no value (it starts zero).
static TypeId check_runtime_array(Check *c, NodeId id)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    const AstNode *tn = NODE(u, n->a);
    const Token *name = TOK(u, n->tok);
    TypeId elem = resolve_type(u, tn->a, c->owner, 1);
    c->expect = T_U64;
    TypeId lt = check_expr(c, tn->b);
    if (!type_is_int(lt) && lt != T_INT_LIT && lt != T_NONE)
    {
        char got[64];
        diag_at(u, NODE(u, tn->b)->tok, "error", "an array's length is a number, not %s", type_str(lt, got, sizeof(got)));
        elem = T_NONE;
    }
    if (n->b)
    {
        diag_at(u, NODE(u, n->b)->tok, "error", "'%.*s' starts zero, as `[N]T %.*s` does: it takes no value", name->len,
                TSTART(name), name->len, TSTART(name));
    }
    if (!(n->flags & AST_F_MUT))
    {
        diag_at(u, n->tok, "error", "an array whose length is known when it runs is declared type-first, `[n]T %.*s`",
                name->len, TSTART(name));
    }
    SymId take = sema_local_heap(0), give = sema_local_heap(1);
    if (!take || !give)
    {
        diag_at(u, n->tok, "error", "'%.*s': an array whose length is known when it runs takes its memory from "
                "std/local.modal (local_take), and std was not found", name->len, TSTART(name));
        elem = T_NONE;
    }
    TypeId t = elem == T_NONE ? T_NONE : type_make(T_DYN_MUT, elem);
    if (t != T_NONE)
    {
        if (!local_heap_used)
        {
            // the first: the prototypes were written without them (C; a second one is harmless)
            local_heap_used = 1;
            codegen_declare(take);
            codegen_declare(give);
        }
        NODE(u, id)->aux |= FIELD_RUNTIME;
        note_call(c, take);
        note_call(c, give);
        cache_note_call(c->fn, take); // (in its reach, though no name says so)
        cache_note_call(c->fn, give);
        if (c->fn)
        {
            SYM(c->fn)->flags |= SYM_F_LOCAL_HEAP;
        }
    }
    push_local(c, n->tok, t, 0); // its elements are written through it; it is never assigned
    if (c->nlocals && c->locals[c->nlocals - 1].tok == n->tok)
    {
        c->locals[c->nlocals - 1].heap = 1;
        dies_mark(c, &c->locals[c->nlocals - 1], DIES_GIVEN);
    }
    return t;
}

// The value of call (through parentheses and arms) is given to a parameter of outer, or kept (outer 0):
// each `&w` of an immutable given to it, in a place the callee may return, is held to where the result goes.
static void relay_note(Check *c, NodeId expr, SymId outer, uint32_t outerp)
{
    relay_walk(c, expr, outer, outerp, NULL, 0);
}

static void relay_walk(Check *c, NodeId expr, SymId outer, uint32_t outerp, const PwRelayCond *conds, int nconds)
{
    Unit *u = c->u;
    const AstNode *en = NODE(u, expr);
    while (en->kind == AST_PAREN_GROUP)
    {
        expr = en->a;
        en = NODE(u, expr);
    }
    if (en->kind == AST_MATCH)
    {
        for (NodeId arm = en->b; arm; arm = NEXT(u, arm))
        {
            if (NODE(u, arm)->kind == AST_ARM && !is_statement(u, NODE(u, arm)->b))
            {
                relay_walk(c, NODE(u, arm)->b, outer, outerp, conds, nconds);
            }
        }
        return;
    }
    if (en->kind != AST_CALL)
    {
        return;
    }
    SymId fn = u->refs[expr];
    if (!fn || SYM(fn)->kind != SYM_METHOD)
    {
        return;
    }
    const Unit *home = &cx.units[SYM(fn)->unit];
    int contexts = 0;
    for (NodeId q = fn_params(home, fn); q; q = NEXT(home, q))
    {
        contexts += (NODE(home, q)->flags & AST_F_CONTEXT) != 0;
    }
    int j = 0;
    for (NodeId a = en->b; a; a = NEXT(u, a), j++)
    {
        PwRelayCond next[6];
        int nn = nconds < 5 ? nconds : 5; // (past the list's end a call's condition is left out: more refused)
        for (int m = 0; m < nn; m++)
        {
            next[m] = conds[m];
        }
        next[nn] = (PwRelayCond){fn, contexts ? ~0u : pw_bit(j)};
        nn++;
        const AstNode *an = NODE(u, a);
        while (an->kind == AST_PAREN_GROUP)
        {
            an = NODE(u, an->a);
        }
        if (an->kind == AST_CALL || an->kind == AST_MATCH)
        {
            relay_walk(c, a, outer, outerp, next, nn); // `pick(0, pick(0, &w))`: the inner one's result goes the same way
            continue;
        }
        NodeId ident = 0;
        int how = an->kind == AST_UNARY_OP && TOK(u, an->tok)->kind == TOK_AMP ? immutable_root(c, an->a, &ident) : 0;
        if (how)
        {
            pw_relays = (PwRelay *)grow(pw_relays, &pw_relays_cap, pw_nrelays + 1, sizeof(PwRelay));
            PwRelay *r = &pw_relays[pw_nrelays++];
            *r = (PwRelay){u, *TOK(u, NODE(u, ident)->tok), outer, outerp, (uint8_t)how, (uint8_t)nn,
                           (uint8_t)(outer && pw_param_asks(outer, outerp)), 0, {{0, 0}}};
            for (int m = 0; m < nn; m++)
            {
                r->cond[m].fn = next[m].fn;
                r->cond[m].param = next[m].param;
            }
        }
    }
}

// `&w` with w immutable is legal only as a direct argument of a call, where R52 holds it to what the
// callee writes. Kept in a variable (`p := &w`, `p = &w`), in a literal (`h{ p: &w }`) or in a result
// (`return &w`), the reference would be a way to write w (`p.k = 5`): refused (R73).
static void no_kept_write_ref(Check *c, NodeId value)
{
    Unit *u = c->u;
    const AstNode *v = NODE(u, value);
    while (v->kind == AST_PAREN_GROUP)
    {
        v = NODE(u, v->a);
    }
    if (v->kind == AST_MATCH) // `if k { 0: &w, _: &w }`: each arm's value
    {
        for (NodeId arm = v->b; arm; arm = NEXT(u, arm))
        {
            if (NODE(u, arm)->kind == AST_ARM && !is_statement(u, NODE(u, arm)->b))
            {
                no_kept_write_ref(c, NODE(u, arm)->b);
            }
        }
        return;
    }
    if (v->kind == AST_CALL) // `p := pick(0, &w)`: the result may be the reference
    {
        relay_note(c, value, 0, 0);
        return;
    }
    NodeId ident = 0;
    if (v->kind != AST_UNARY_OP || TOK(u, v->tok)->kind != TOK_AMP || NODE(u, v->a)->kind == AST_STRUCT_LIT ||
        type_is_slice(u->types[v->a]))
    {
        return;
    }
    int how = immutable_root(c, v->a, &ident);
    if (how)
    {
        const Token *rn = TOK(u, NODE(u, ident)->tok);
        diag_at(u, v->tok, "error",
                "'%.*s' is immutable (%s): a reference to it kept in a variable, a literal or a result could write it. Declare it "
                "type-first, `T %.*s`, or give `&%.*s` to the call that uses it",
                (int)rn->len, TSTART(rn),
                how == 1 || how == 4 ? "bound with `:=`" : "declared name-first, `x: T`", (int)rn->len, TSTART(rn),
                (int)rn->len, TSTART(rn));
    }
}

// An expression where a type's name is one too (`sizeof(text)`, `map(id, ...)`).
static TypeId check_type_name(Check *c, NodeId id)
{
    c->types_too = 1;
    return check_expr(c, id);
}

static TypeId check_expr(Check *c, NodeId id)
{
    TypeId want = c->expect; // for this expression only, not for those inside it
    int types_too = c->types_too;
    c->expect = T_NONE;
    c->types_too = 0;
    if (!id)
    {
        return T_VOID;
    }
    Unit *u = c->u;
    const AstNode *n = NODE(u, id);
    TypeId type = T_VOID;

    switch (n->kind)
    {
    case AST_NUMBER_LIT:
        type = T_INT_LIT;
        break;
    case AST_SITE:
        type = T_STR;
        break;
    case AST_STRING_LIT:
    {
        const Token *t = TOK(u, n->tok);
        for (uint32_t i = 1; i + 1 < t->len; i++) // the escapes a string may contain
        {
            if (TSTART(t)[i] == '\\')
            {
                char esc = TSTART(t)[++i];
                if (!strchr("ntr0\\\"", esc) || esc == '\0')
                {
                    diag_at(u, n->tok, "error",
                            "unknown escape '\\%c' in a string (known: \\n \\t \\r \\0 \\\\ \\\")",
                            esc);
                    break;
                }
            }
        }
        type = T_STR;
        break;
    }
    case AST_IDENT:
    {
        SymId sym;
        c->found_nonzero = 0;
        NameKind kind = find_name(c, TOK(u, n->tok), &sym, &type);
        cx.names_resolved += !u->in_std;
        if (kind == NAME_LOCAL && c->found_nonzero)
        {
            NODE(u, id)->aux |= IDENT_NONZERO; // the arm's test proved it: no divisor guard
        }
        if (kind == NAME_LOCAL)
        {
            Local *l = local_named(c, id);
            if (l && l->param && !l->mut && !l->frame)
            {
                NODE(u, id)->aux |= IDENT_PARAM; // what the caller gave, unchanged (a tail call passes it on)
            }
            if (l && l->moved && !c->mv_target)
            {
                mv_used(c, id, l);
            }
            if (l && l->side) // in an arm that opened it: the side's value
            {
                type = read_open(c, id, type, l->side - 1);
                n = NODE(u, id);
                break;
            }
        }
        if (kind == NAME_SELF && c->self_side)
        {
            type = read_open(c, id, type, c->self_side - 1);
            n = NODE(u, id);
            break;
        }
        if (kind == NAME_MISSING)
        {
            report_missing(c, n->tok, 0);
            type = T_NONE;
        }
        else if (kind == NAME_SYMBOL || kind == NAME_MEMBER)
        {
            u->refs[id] = sym;
            type = symbol_type(c, sym);
            if (c->open_var == sym && sym)
            {
                note_global(c, sym, n->tok);
                type = read_open(c, id, type, c->var_side - 1);
                n = NODE(u, id);
                break;
            }
            if (is_alias(sym) && type == T_NONE && !types_too)
            {
                const Token *t = TOK(u, n->tok);
                char is[64];
                TypeId at = alias_type(sym);
                diag_at(u, n->tok, "error", "'%.*s' is a name for a type%s%s, not a value (a constant is given its "
                        "value, `%.*s: T = v`)", t->len, TSTART(t), at == T_NONE ? "" : ", ",
                        at == T_NONE ? "" : type_str(at, is, sizeof(is)), t->len, TSTART(t));
            }
            compile_time_value(c, sym, n->tok);
            note_global(c, sym, n->tok);
            note_field(c, sym, n->tok); // a bare member name (implicit_self)
        }
        else if (TOK(u, n->tok)->kind == TOK_WRITE)
        {
            diag_at(u, n->tok, "error", "`write` can only be called: write(...)");
            type = T_NONE;
        }
        break;
    }
    case AST_CALL:
        type = check_call(c, id);
        break;
    case AST_SELECTOR:
        type = check_selector(c, id);
        break;
    case AST_BIN_OP:
        type = check_binary(c, n);
        break;
    case AST_UNARY_OP:
    {
        TypeId operand = check_expr(c, n->a);

        TokenKind op = (TokenKind)TOK(u, n->tok)->kind;
        // printf("debug: aa %s\noutput: ", TSTART(u->tokens.data));
        if (operand == T_VOID)
        {
            diag_at(u, n->tok, "error", "the operand has no value");
            type = T_NONE;
        }
        else if (operand == T_NONE || operand == T_EXTERN)
        {
            type = operand;
        }
        else if (op == TOK_AMP && type_is_slice(operand))
        {
            type = writable_slice(c, n->a) ? type_make(T_DYN_MUT, type_ref(operand)) : T_NONE;
        }
        else if (op == TOK_AMP)
        {
            type = type_make(T_PTR, operand);
            if (NODE(u, n->a)->kind == AST_STRUCT_LIT &&
                !(c->returning_ref && c->has_self && operand == type_make(T_STRUCT, c->owner)) && !c->local_ref)
            {
                diag_at(u, n->tok, "error",
                        "a reference to a literal is a local's value, `p: *%.*s = &%.*s{ ... }` (it lives in "
                        "this function's frame), or a constructor's result, `return &%.*s{ ... }` in a method "
                        "with `self: %.*s` (built in self's storage)",
                        TOK(u, NODE(u, n->a)->tok)->len, TSTART(TOK(u, NODE(u, n->a)->tok)),
                        TOK(u, NODE(u, n->a)->tok)->len, TSTART(TOK(u, NODE(u, n->a)->tok)),
                        TOK(u, NODE(u, n->a)->tok)->len, TSTART(TOK(u, NODE(u, n->a)->tok)),
                        TOK(u, NODE(u, n->a)->tok)->len, TSTART(TOK(u, NODE(u, n->a)->tok)));
            }
        }
        else if (op == TOK_STAR)
        {
            type = type_kind(operand) == T_PTR ? type_ref(operand) : T_NONE;
            if (type == T_NONE)
            {
                diag_at(u, n->tok, "error", "only a pointer can be dereferenced");
            }
        }
        else if ((op == TOK_MINUS && !type_is_int(operand)) ||
                 (op == TOK_BANG && operand != T_BOOL))
        {
            char got[64];
            diag_at(u, n->tok, "error", "'%c' cannot be applied to %s", op == TOK_MINUS ? '-' : '!',
                    type_str(operand, got, sizeof(got)));
            type = T_NONE;
        }
        else
        {
            type = operand;
        }
        break;
    }
    case AST_PAREN_GROUP:
        c->expect = want;
        type = check_expr(c, n->a);
        break;
    case AST_SIDE:
        type = T_U64;
        break;
    case AST_STRUCT_LIT:
        if (cx.unions && is_side_literal(u, n))
        {
            type = u->types[id];
            break;
        }
        if (n->aux == 3) // `{}`: the zero value of the type of the place it goes (R57)
        {
            if (type_is_int(want) || want == T_BOOL || type_kind(want) == T_STRUCT || type_is_slice(want))
            {
                type = want; // `p = {}`, `f({})`, `return {}`
                break;
            }
            char w[64];
            if (want == T_NONE)
            {
                diag_at(u, n->tok, "error", "`{}` is the zero value of the type of the place it goes, and no type is "
                        "known here: give one, `T x = {}`");
            }
            else
            {
                diag_at(u, n->tok, "error", "`{}` is the zero value of a number, a bool, a struct or a slice; here it "
                        "would be %s%s", type_str(want, w, sizeof(w)),
                        type_kind(want) == T_ARRAY ? " (an array is not assigned whole: `T a = {}` declares one zero)" : "");
            }
            type = T_NONE;
            break;
        }
        type = check_struct_lit(c, id, want);
        break;
    case AST_MATCH:
        int arm_call = stage_method(c, id) ? 1 : stage_call_arm(c, id);
        if (arm_call == 1)
        {
            type = check_expr(c, id);
            break;
        }
        n = NODE(u, id); // (the arm's call may have been put in it, in nodes that moved)
        if (n->a && NODE(u, n->a)->kind == AST_MATCH)
        {
            stage_method(c, n->a); // `xs.(find(f)).(nil: 0)`: the value is a call, seen as one
        }
        c->arm_want = union_type(want) ? want : T_NONE; // `valor v = if k { 0: 5, _: nil }`: each arm a side
        int saved_locals = c->nlocals;
        c->match_depth++;
        type = (n->aux & MATCH_STAGE) && n->a && !NEXT(u, n->a) && NODE(u, n->a)->kind == AST_CALL &&
                       call_fails(c, n->a)
                   ? check_error_match(c, id)
                   : check_match(c, id);
        c->match_depth--;
        c->nlocals = saved_locals; // (a name given to its value: AST_HELD)
        break;
    case AST_HELD: // made by open_union, checked again: the name, then what is matched of it
    {
        int frame = frame_reference(c, n->a);
        TypeId held = check_expr(c, n->a);
        n = NODE(u, id);
        bind_value(c, n->tok, n->a, held, frame);
        type = check_expr(c, n->b);
        break;
    }
    case AST_FOR:
        type = check_for(c, id);
        break;
    case AST_IF: // if cond then [else other]: a statement
    {
        TypeId cond = check_expr(c, n->a);
        if (cond != T_BOOL && cond != T_NONE && cond != T_EXTERN)
        {
            char got[64];
            diag_at(u, NODE(u, n->a)->tok, "error", "an if's condition is a bool, not %s",
                    type_str(cond, got, sizeof(got)));
        }
        const AstNode *br = NODE(u, n->b);
        NodeId then = br->a, other = br->b;
        MvFork fork;
        mv_fork(c, &fork);
        check_expr(c, then);
        mv_arm(c, &fork, then);
        if (other)
        {
            check_expr(c, other);
            mv_arm(c, &fork, other);
        }
        mv_join(c, &fork, other != 0);
        type = T_VOID;
        break;
    }
    case AST_INDEX: // a[i]: an array's element, or a []u8's byte (read only)
    {
        TypeId base = check_expr(c, n->a);
        if (sema_body_field(base)) // `xs[i]` of a vec: its body's element
        {
            base = to_body(c, id, base);
            n = NODE(u, id);
        }
        TypeId index = check_expr(c, n->b);
        if (base == T_NONE || base == T_EXTERN)
        {
            type = base;
            break;
        }
        if (!type_is_int(index))
        {
            char got[64];
            diag_at(u, NODE(u, n->b)->tok, "error", "an index is an integer, not %s",
                    type_str(index, got, sizeof(got)));
            type = T_NONE;
            break;
        }
        if (n->aux & (INDEX_FROM | INDEX_TO))
        {
            type = check_slice(c, id, base);
            break;
        }
        if (base == T_STR)
        {
            note_panic(c, PANIC_INDEX);
            type = T_U8;
            break;
        }
        if (type_is_slice(base)) // `xs[i]` of a `[..]T`: its length is checked when it runs
        {
            note_panic(c, PANIC_INDEX);
            type = type_ref(base);
            break;
        }
        if (type_kind(base) == T_PTR && type_kind(type_ref(base)) == T_ARRAY)
        {
            base = type_ref(base); // `p: *[24]u8`: p[i] is the array's element, in place
        }
        if (type_kind(base) != T_ARRAY)
        {
            char got[64];
            diag_at(u, n->tok, "error", "only an array or a []u8 can be indexed, not %s",
                    type_str(base, got, sizeof(got)));
            type = T_NONE;
            break;
        }
        const AstNode *ix = NODE(u, n->b);
        if (ix->kind == AST_IDENT && !u->refs[n->b])
        {
            NameId name = token_name(TOK(u, ix->tok));
            for (int i = local_find(c, name); i >= 0; i = -1)
            {
                {
                    if (c->locals[i].below && c->locals[i].below <= type_len(base))
                    {
                        NODE(u, id)->aux |= INDEX_SAFE; // an arm took it in range: no bounds check
                    }
                    break;
                }
            }
        }
        Exact k;
        if (exact_value(u, n->b, &k) && (k < 0 || k >= (Exact)type_len(base)))
        {
            char got[64];
            diag_at(u, NODE(u, n->b)->tok, "error", "index %lld is out of range for %s (0 to %u)",
                    (long long)k, type_str(base, got, sizeof(got)), type_len(base) - 1);
        }
        if (!(NODE(u, id)->aux & INDEX_SAFE) && !(exact_value(u, n->b, &k) && k >= 0 && k < (Exact)type_len(base)))
        {
            note_panic(c, PANIC_INDEX);
        }
        type = type_ref(base);
        break;
    }
    case AST_ASSIGN:
    {
        c->mv_target = NODE(u, n->a)->kind == AST_IDENT; // `xs = ys` revives a moved xs
        TypeId target = check_expr(c, n->a);
        c->mv_target = 0;
        c->expect = target;
        TypeId value = check_expr(c, n->b);
        no_kept_write_ref(c, n->b);
        pw_assign(c, n->a, n->b, n->tok);
        const AstNode *t = NODE(u, n->a);
        if (t->kind == AST_INDEX)
        {
            mv_take(c, n->b, t->tok, MV_ELEM); // `vs[i] = xs`
        }
        if (t->kind == AST_IDENT || t->kind == AST_SELECTOR)
        {
            mv_take(c, n->b, t->tok, t->kind == AST_IDENT ? MV_LOCAL : MV_FIELD);
            Local *revived = local_named(c, n->a);
            if (revived && revived->mut)
            {
                revived->moved = 0;
            }
            if (t->kind == AST_IDENT && !revived)
            {
                heap_kept(c, n->b, target, "a module's variable");
                vw_store(c, n->a, n->b, target); // (and what it views of the parameters)
            }
            else if (t->kind == AST_IDENT)
            {
                dies_bind(c, revived, target, n->b, 1); // `t = a[..1]`: t views a now
            }
        }
        if (t->kind == AST_SELECTOR || t->kind == AST_INDEX)
        {
            Local *whole = place_local(c, n->a); // `h.b = v` of a local h: h holds the view now
            if (whole)
            {
                dies_bind(c, whole, target, n->b, 1);
            }
            else
            {
                heap_kept(c, n->b, target, t->kind == AST_SELECTOR ? "a field" : "an element that outlives the function");
                vw_store(c, n->a, n->b, target);
            }
        }
        if (t->kind == AST_UNARY_OP && TOK(u, t->tok)->kind == TOK_STAR)
        {
            heap_kept(c, n->b, target, "what a reference points to");
            vw_store(c, n->a, n->b, target); // `*h = holder{ b: s }`
            mv_take(c, n->b, t->tok, MV_FIELD);
        }
        {
            NodeId base = n->a; // `pick(0, &w).k = 9`: written through what a call gives back
            for (;;)
            {
                const AstNode *bn = NODE(u, base);
                if (bn->kind == AST_SELECTOR || bn->kind == AST_INDEX || bn->kind == AST_PAREN_GROUP ||
                    bn->kind == AST_UNARY_OP)
                {
                    base = bn->a;
                }
                else
                {
                    break;
                }
            }
            if (NODE(u, base)->kind == AST_CALL)
            {
                size_t first = pw_nrelays;
                relay_note(c, base, 0, 0);
                for (size_t k = first; k < pw_nrelays; k++)
                {
                    pw_relays[k].field = (uint8_t)in_mutable_field(u, n->a);
                }
            }
        }
        SymId field = t->kind == AST_SELECTOR ? u->refs[n->a] : 0;

        const Local *local = NULL;
        // a[i] = v: the element of an array named by a local or a parameter, which must be
        // mutable (type-first). A []u8 is read only.
        const AstNode *named = t->kind == AST_INDEX ? NODE(u, t->a) : t;
        if (named->kind == AST_IDENT)
        {
            NameId name = token_name(TOK(u, named->tok));
            int at = local_find(c, name);
            local = at >= 0 ? &c->locals[at] : NULL;
            if (local && c->literal && local - c->locals < c->fn_base)
            {
                const Token *nt = TOK(u, named->tok);
                diag_at(u, n->tok, "error",
                        "'%.*s' is a local of the function around this literal: the literal reads it, and "
                        "cannot assign to it (give it as a parameter, or return the new value)",
                        nt->len, TSTART(nt));
            }
        }
        TypeId through = t->kind == AST_INDEX ? u->types[t->a] : T_NONE;
        int by_pointer = (type_kind(through) == T_PTR && type_kind(type_ref(through)) == T_ARRAY) ||
                         type_kind(through) == T_DYN_MUT; // `parte[0] = 99`: the array it views is written
        // `g.x[i] = v`: an element of an array field, written as the field itself would be (`g.n = v`)
        SymId afield = t->kind == AST_INDEX && named->kind == AST_SELECTOR ? u->refs[t->a] : 0;
        afield = afield && SYM(afield)->kind == SYM_FIELD && type_kind(through) == T_ARRAY ? afield : 0;
        // `v.k = 7`, `w.h.k = 7`, `c[0].k = 7`: a field or element of a variable that is immutable
        // (bound, type-last, or a parameter) is as immutable as the variable (R73)
        NodeId root = 0;
        int root_how = t->kind == AST_SELECTOR || (t->kind == AST_INDEX && named->kind != AST_IDENT)
                           ? immutable_root(c, n->a, &root)
                           : 0;
        if (root_how == 6)
        {
            root_how = 0; // `k: u32`: the field itself is not written, whatever holds it (said below)
        }
        if (root_how)
        {
            const Token *rn = TOK(u, NODE(u, root)->tok);
            const char *what = root_how == 1   ? "bound with `%.*s := ...`"
                               : root_how == 3 ? "a parameter declared `%.*s: T`"
                               : root_how == 4 ? "a module variable bound with `%.*s := ...`"
                                               : "declared `%.*s: T`";
            char how[128];
            snprintf(how, sizeof(how), what, (int)rn->len, TSTART(rn));
            diag_at(u, n->tok, "error",
                    "'%.*s' is immutable (%s). Declare it type-first, `T %.*s`, to assign to its fields and elements",
                    (int)rn->len, TSTART(rn), how, (int)rn->len, TSTART(rn));
        }
        else if (afield)
        {
            const Token *name = TOK(u, named->tok);
            if (!(SYM(afield)->flags & SYM_F_MUT))
            {
                diag_at(u, n->tok, "error",
                        "'%.*s' is immutable (declared `%.*s: T`). Declare it type-first, `T %.*s`, "
                        "to assign to its elements",
                        name->len, TSTART(name), name->len, TSTART(name), name->len, TSTART(name));
            }
            else if (!fits(value, target))
            {
                char a[64], b[64];
                diag_at(u, n->tok, "error", "cannot assign %s to %s", type_str(value, a, sizeof(a)),
                        type_str(target, b, sizeof(b)));
            }
            else
            {
                check_bounds(c, n->b, target);
            }
        }
        else if (t->kind == AST_SELECTOR && type_is_slice(u->types[t->a]) &&
                 (text_is(TOK(u, t->tok), "len") || text_is(TOK(u, t->tok), "at")))
        {
            // `xs.len = n`, `xs.at = a` (R50): the words of a slice a field holds, as std's vec
            // grows and shrinks its body. Nothing checks them: the struct keeps its own bounds.
            const AstNode *sl = NODE(u, t->a);
            SymId sf = sl->kind == AST_SELECTOR ? u->refs[t->a] : 0;
            if (!sf || SYM(sf)->kind != SYM_FIELD)
            {
                diag_at(u, n->tok, "error",
                        "only a slice a field holds has its `.len` and `.at` assigned (std's vec: `xs.len = n`); "
                        "slice it instead, `xs[..n]`");
            }
            else if (!(SYM(sf)->flags & SYM_F_MUT))
            {
                const Token *fname = TOK(&cx.units[SYM(sf)->unit], SYM(sf)->tok);
                diag_at(u, n->tok, "error", "'%.*s' is immutable (declared `%.*s: T`). Declare it type-first, to "
                        "assign to its `.len` and `.at`", (int)fname->len, TSTART(fname), (int)fname->len, TSTART(fname));
            }
            else if (!fits(value, T_U64))
            {
                char a[64];
                diag_at(u, n->tok, "error", "cannot assign %s to a slice's %.*s (a u64)", type_str(value, a, sizeof(a)),
                        (int)TOK(u, t->tok)->len, TSTART(TOK(u, t->tok)));
            }
        }
        else if (by_pointer)
        {
            // `p[i] = v` with p: *[N]T: the array p points at is written, as the caller asked by
            // passing `&a` (the pointer itself is not changed)
            if (!fits(value, target))
            {
                char a[64], b[64];
                diag_at(u, n->tok, "error", "cannot assign %s to %s", type_str(value, a, sizeof(a)),
                        type_str(target, b, sizeof(b)));
            }
        }
        else if (t->kind == AST_INDEX && (named->kind != AST_IDENT || !local ||
                                     type_kind(u->types[t->a]) != T_ARRAY))
        {
            diag_at(u, n->tok, "error",
                    u->types[t->a] == T_STR ? "a []u8 is read only: its bytes cannot be assigned"
                    : type_is_slice(u->types[t->a])
                        ? "a slice ([..]T) is read only: `&x[1..]` makes one that writes x (a *[..]T)"
                        : "only the elements of an array local, parameter or field can be assigned");
        }
        else if (t->kind == AST_INDEX)
        {
            if (!local->mut)
            {
                const Token *name = TOK(u, named->tok);
                diag_at(u, n->tok, "error",
                        "%s '%.*s' is immutable (declared `%.*s: T`). Declare it type-first, `T %.*s`, "
                        "to assign to its elements",
                        local->param ? "parameter" : "local", name->len, TSTART(name), name->len,
                        TSTART(name), name->len, TSTART(name));
            }
            else if (!fits(value, target))
            {
                char a[64], b[64];
                diag_at(u, n->tok, "error", "cannot assign %s to %s", type_str(value, a, sizeof(a)),
                        type_str(target, b, sizeof(b)));
            }
            else
            {
                check_bounds(c, n->b, target);
            }
        }
        else if (type_kind(target) == T_ARRAY)
        {
            diag_at(u, n->tok, "error", "an array is not assigned whole: assign its elements (`a[i] = v`)");
        }
        else if (t->kind == AST_UNARY_OP && TOK(u, t->tok)->kind == TOK_STAR && target != T_NONE)
        {
            // `*p = v`: what p refers to is written whole, as the caller asked by passing `&w`
            if (!fits(value, target))
            {
                char a[64], b[64];
                diag_at(u, n->tok, "error", "cannot assign %s to %s", type_str(value, a, sizeof(a)),
                        type_str(target, b, sizeof(b)));
            }
            else
            {
                check_bounds(c, n->b, target);
            }
        }
        else if (t->kind != AST_IDENT && t->kind != AST_SELECTOR)
        {
            diag_at(u, n->tok, "error", "only a local, a field or what a reference refers to (`*p = v`) is assigned to");
        }
        else if (!local && t->kind == AST_IDENT && u->refs[n->a] && SYM(u->refs[n->a])->kind == SYM_CONST &&
                 !(SYM(u->refs[n->a])->flags & SYM_F_MUT))
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "'%.*s' is immutable (declared `%.*s: T`). Declare it type-first, "
                    "`T %.*s`, to assign to it",
                    name->len, TSTART(name), name->len, TSTART(name), name->len, TSTART(name));
        }
        else if (local && local->context)
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "'%.*s' is a context parameter: it cannot be reassigned. To use another one "
                    "from here on, declare `%.*s := ...` in a block, or pass it to the call",
                    name->len, TSTART(name), name->len, TSTART(name));
        }
        else if (local && local->bound == 2)
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "'%.*s' is a for's name: the loop gives it each value. To change a value, keep it in "
                    "a local of your own (`T y = %.*s`)",
                    name->len, TSTART(name), name->len, TSTART(name));
        }
        else if (local && local->bound)
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "'%.*s' is immutable (bound with `%.*s := ...`). Declare it type-first, "
                    "`T %.*s = ...`, to assign to it",
                    name->len, TSTART(name), name->len, TSTART(name), name->len, TSTART(name));
        }
        else if (local && local->heap)
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "'%.*s' is an array whose length is known when it runs: its elements are written "
                    "(`%.*s[i] = v`), and it is never assigned",
                    name->len, TSTART(name), name->len, TSTART(name));
        }
        else if (local && !local->mut)
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "%s '%.*s' is immutable (declared `%.*s: T`). Declare it type-first, "
                    "`T %.*s`, to assign to it",
                    local->param ? "parameter" : "local", name->len, TSTART(name), name->len,
                    TSTART(name), name->len, TSTART(name));
        }
        else if (field && SYM(field)->kind == SYM_FIELD && !(SYM(field)->flags & SYM_F_MUT))
        {
            const Token *name = TOK(u, t->tok);
            diag_at(u, n->tok, "error",
                    "'%.*s' is immutable (declared `%.*s: T`). Declare it type-first, "
                    "`T %.*s`, to assign to it",
                    name->len, TSTART(name), name->len, TSTART(name), name->len, TSTART(name));
        }
        else if (!fits(value, target))
        {
            char a[64];
            char b[64];
            diag_at(u, n->tok, "error", "cannot assign %s to %s", type_str(value, a, sizeof(a)),
                    type_str(target, b, sizeof(b)));
        }
        else
        {
            check_bounds(c, n->b, target);
        }
        type = T_VOID;
        break;
    }
    case AST_DEFINE:
    {
        const Token *name = TOK(u, n->tok);
        c->literal_name = NODE(u, n->a)->kind == AST_FN_LIT ? n->tok : 0;
        int frame = frame_reference(c, n->a);
        c->local_ref = frame == 1;
        NodeId saved_handled = c->handled;
        NodeId saved_guard = c->guard;
        if (n->b && (NODE(u, n->a)->kind == AST_CALL || NODE(u, n->a)->kind == AST_MATCH))
        {
            c->handled = n->a; // `n, e := f()`: f's error is e's (also through a stage on f)
            c->guard = NODE(u, n->a)->kind == AST_CALL ? n->a : 0;
        }
        type = check_expr(c, n->a);
        no_kept_write_ref(c, n->a);
        c->handled = saved_handled;
        c->guard = saved_guard;
        c->local_ref = 0;

        if (n->b) // the value, then the error (guards.md §5)
        {
            const Token *second = TOK(u, n->b);
            SymId callee = NODE(u, n->a)->kind == AST_CALL ? u->refs[n->a]
                           : NODE(u, n->a)->kind == AST_MATCH && (NODE(u, n->a)->aux & MATCH_ERRORS)
                               ? u->refs[NODE(u, n->a)->a]
                               : 0;
            if (!callee || SYM(callee)->kind != SYM_METHOD)
            {
                diag_at(u, n->b, "error", "'%.*s' would be the error of a call: `n, e := f(...)`", second->len,
                        TSTART(second));
            }
            else if (sema_fn_nil(callee))
            {
                int len;
                const char *fname = symbol_name(callee, &len);
                diag_at(u, n->b, "error", "'%.*s' gives a value or nil, not an error: `, %.*s` would be nothing to "
                        "take. Take its nil where it is called, `%.*s(...).(nil: ...)`",
                        len, fname, second->len, TSTART(second), len, fname);
            }
            else if (type == T_ERROR && !sema_fn_fails(callee))
            {
                diag_at(u, n->b, "error", "this call gives only an error: bind it alone, `%.*s := ...`",
                        second->len, TSTART(second));
            }
            if (type == T_INT_LIT)
            {
                type = T_INT;
            }
            note_frame(c, type);
            push_local(c, n->tok, type == T_VOID ? T_NONE : type, 0);
            c->locals[c->nlocals - 1].bound = 1;
            dies_bind(c, &c->locals[c->nlocals - 1], type, n->a, 0);
            pw_bind(c, n->tok, n->a);
            push_local(c, n->b, T_ERROR, 0);
            c->locals[c->nlocals - 1].bound = 1;
            c->locals[c->nlocals - 1].err_of = NODE(u, n->a)->kind == AST_CALL ? callee : 0;
            if (!mentioned_later(u, n->b))
            {
                NODE(u, id)->aux |= DEFINE_UNREAD; // an error that reaches it stops the program (panic.unhandled)
            }
            if (callee && NODE(u, n->a)->kind == AST_CALL)
            {
                arena_decision(c, id, n->a, callee, type);
            }
            int nothing = 0; // what the call can raise, when it is known already
            if (callee && NODE(u, n->a)->kind == AST_CALL && !sema_fn_fails(callee))
            {
                uint8_t pn;
                const uint64_t *ids;
                uint32_t ni;
                int any;
                nothing = sema_error_set(callee, &pn, &ids, &ni, &any) == 1 && !pn && !ni && !any;
            }
            if (nothing)
            {
                int cl;
                const char *cn = symbol_name(callee, &cl);
                diag_at(u, n->b, "warning", "'%.*s' is always nil: '%.*s' can neither fail nor panic", second->len,
                        TSTART(second), cl, cn);
            }
            else if (NODE(u, id)->aux & DEFINE_UNREAD)
            {
                note_panic(c, PANIC_UNHANDLED);
            }
            break;
        }
        NodeId bound_call = 0;
        int bindable = type != T_NONE && NODE(u, n->a)->kind == AST_CALL && called_bare_later(u, n->tok)
                           ? bindable_call(c, n->a)
                           : 0;
        if (bindable == 1)
        {
            bound_call = n->a; // `a := loop(u64, 1)`, then `a()`: the call, its arguments computed now
            type = type_make(T_FUNC, u->refs[n->a]);
        }
        else if (bindable < 0)
        {
            type = T_NONE;
        }
        if (type == T_VOID || type == T_NIL)
        {
            diag_at(u, n->tok, "error", "'%.*s' cannot be bound: the expression has no value",
                    name->len, TSTART(name));
            type = T_NONE;
        }
        else if (type == T_INT_LIT)
        {
            type = T_INT; // an integer literal on its own is an int
        }
        check_bounds(c, n->a, type); // `x := 3000000000` does not fit the int it becomes
        if (!c->mv_for) // (a for's `x := xs[i]`: its name is an element, which never moves)
        {
            mv_take(c, n->a, n->tok, MV_LOCAL);
        }
        bind_value(c, n->tok, n->a, type, frame);
        c->locals[c->nlocals - 1].call = bound_call;
        break;
    }
    case AST_FIELD_DECL: // a local with its type: `name: T = v`, `T name [= v]` (parse_local)
    {
        Exact known_len;
        const AstNode *tn = NODE(u, n->a);
        if (tn->kind == AST_TYPE_ARRAY && tn->b && !length_value(u, tn->b, &known_len) &&
            !(resolving_signature && NODE(u, tn->b)->kind == AST_SELECTOR))
        {
            type = check_runtime_array(c, id);
            break;
        }
        TypeId declared = resolve_type(u, n->a, c->owner, 1);
        if (dyn_only(declared) && (n->flags & AST_F_MUT))
        {
            dyn_only_param(u, n->tok); // `[..]u32 ys = xs`: a slice that writes waits (`ys: [..]u32 = xs` reads)
            declared = T_NONE;
        }
        if (n->b && is_zero_literal(u, n->b)) // `c: [3]u16 = {}`: the zero value, as `[3]u16 c` starts
        {
            NODE(u, id)->b = 0;
        }
        if (declared == T_VOID || declared == T_NIL)
        {
            const Token *name = TOK(u, n->tok);
            diag_at(u, n->tok, "error", "'%.*s' cannot be declared with a type that has no value",
                    name->len, TSTART(name));
            declared = T_NONE;
        }
        int frame = n->b ? frame_reference(c, n->b) : 0;
        if (n->b)
        {
            c->local_ref = frame == 1;
            c->expect = declared;
            TypeId init = check_expr(c, n->b);
            no_kept_write_ref(c, n->b);
            c->local_ref = 0;
            if (!fits(init, declared))
            {
                char a[64];
                char b[64];
                char text[128], hint[192];
                int named = value_text(u, n->b, text, sizeof(text));
                TypeId wanted = sema_is_any_ref(declared) && type_kind(init) == T_STRUCT
                                    ? type_make(T_PTR, init) // `c: *any = p`: the fix is &p as for *T
                                    : declared;
                reference_hint(init, wanted, named ? text : "", hint, sizeof(hint));
                diag_at(u, NODE(u, n->b)->tok, "error", "cannot initialize %s with %s%s",
                        type_str(declared, b, sizeof(b)), type_str(init, a, sizeof(a)), hint);
            }
            else
            {
                check_bounds(c, n->b, declared);
            }
            mv_take(c, n->b, n->tok, MV_LOCAL);
        }
        note_frame(c, declared);
        push_local(c, n->tok, declared, (n->flags & AST_F_MUT) != 0); // after its own value
        if (c->nlocals && c->locals[c->nlocals - 1].tok == n->tok && c->fn)
        {
            if (type_kind(declared) == T_ARRAY) // `[3]u8 a = {}`: this function's memory
            {
                dies_mark(c, &c->locals[c->nlocals - 1], DIES_LOCAL);
                dies_bind(c, &c->locals[c->nlocals - 1], declared, n->b, 0); // (what its elements view)
            }
            else
            {
                dies_bind(c, &c->locals[c->nlocals - 1], declared, n->b, 0); // `[]u8 v = a`
                if (!c->locals[c->nlocals - 1].dies && holds_array(declared)) // `box s`: s.arr is its own
                {
                    dies_mark(c, &c->locals[c->nlocals - 1], DIES_STRUCT);
                }
            }
        }
        pw_bind(c, n->tok, n->b);
        // an *any made here (`a: *any = &p`) is a pair in this frame, as a literal's reference is
        int made_any = n->b && sema_is_any_ref(declared) && !sema_is_any_ref(u->types[n->b]);
        c->locals[c->nlocals - 1].frame = (uint8_t)(frame != 0 || made_any);
        type = declared;
        break;
    }
    case AST_RETURN:
        check_return(c, id, n->a);
        break;
    case AST_BLOCK:
    {
        int saved_count = c->nlocals, saved_base = c->block_base;
        c->block_base = c->nlocals;
        for (NodeId s = n->a; s; s = NEXT(u, s))
        {
            TypeId st = check_expr(c, s);
            if (st == T_ERROR && NODE(u, s)->kind == AST_CALL && u->refs[s] && !sema_fn_fails(u->refs[s]))
            {
                error_goes_up(c, NODE(u, s)->tok, u->refs[s]); // `run()` alone: its error goes up
                note_edge(c, u->refs[s], EE_ERRORS);
            }
        }
        c->nlocals = saved_count; // a block's locals end with the block
        c->block_base = saved_base;
        break;
    }
    case AST_FN_LIT:
    {
        // A literal is a function of its own: it gets a symbol, so calls to it are checked like
        // any other, and it is generated now, while the body around it is in memory.
        uint32_t name_tok = c->literal_name ? c->literal_name : n->tok; // named by its binding
        c->literal_name = 0;
        if (u->refs[id] && SYM(u->refs[id])->kind == SYM_METHOD && (SYM(u->refs[id])->flags & SYM_F_LITERAL))
        {
            type = type_make(T_FUNC, u->refs[id]); // checked already (an argument checked again)
            break;
        }
        // (one of a body checked for the compiler to run is that run's only)
        uint32_t turn = opt.code_cache && c->body_owner && !capture_mir && !cx.quiet ? ++c->nliterals : 0;
        SymId lit = literal_symbol(u, c->body_owner, turn, name_tok, id);
        u->refs[id] = lit;
        type = type_make(T_FUNC, lit);
        int bare = 0; // a pattern alone as a parameter: typed by the first call, checked then
        for (NodeId p = n->a; p && !bare; p = NEXT(u, p))
        {
            bare = !NODE(u, p)->a && (NODE(u, p)->flags & AST_F_PATTERN);
            if (!NODE(u, p)->a && !(NODE(u, p)->flags & AST_F_PATTERN) && !u->types[p])
            {
                diag_at(u, NODE(u, p)->tok, "error", "'%.*s' needs a type: `(%.*s: u64): ...`, or give the literal to "
                        "a parameter whose `function(...)` types it", TOK(u, NODE(u, p)->tok)->len,
                        TSTART(TOK(u, NODE(u, p)->tok)), TOK(u, NODE(u, p)->tok)->len, TSTART(TOK(u, NODE(u, p)->tok)));
            }
        }
        if (bare && npending_lits < 64)
        {
            pending_lits[npending_lits++] = (PendingLit){lit, id, c->nlocals};
            break;
        }
        check_callable(c, id, c->owner, lit);
        break;
    }
    default: // import chains: checked by the module linker
        type = T_EXTERN;
        break;
    }

    // A part of what another function holds (`xs[i]`, `p.at`, a parameter, a module's variable) is
    // no value of this frame until it is copied: a local (check_stmt) or an argument (check_args).
    if (type >= T__PRIM_COUNT && n->kind != AST_INDEX && n->kind != AST_SELECTOR &&
        !(n->kind == AST_IDENT && (u->refs[id] || (n->aux & IDENT_PARAM))))
    {
        note_frame(c, type);
    }
    if (union_type(want) && type != want && type != T_NONE && type != T_ERROR && type != T_EXTERN && type != T_VOID)
    {
        type = give_side(c, id, type, want);
    }
    return set_type(c, id, type);
}

// ---- declarations ----------------------------------------------------------------------------

// The struct a top-level callable attaches to through `self: T`, or 0 for the module.
static SymId attached_owner(const Unit *u, NodeId params)
{
    if (!params || !NODE(u, params)->a)
    {
        return 0;
    }
    const Token *name = TOK(u, NODE(u, params)->tok);
    const AstNode *type = NODE(u, NODE(u, params)->a);
    if (!is_self_token(TSTART(name), (int)name->len) || type->kind != AST_TYPE_NAME || type->aux)
    {
        return 0;
    }
    const Token *t = TOK(u, type->tok);
    SymId s = scope_find_token(u->scope, t);
    return (s && SYM(s)->kind == SYM_STRUCT) ? s : 0;
}

// ---- placement: register blocks and devices ------------------------------------------------------
//
// `u32 dr @ 0x00` gives a field its offset; a struct whose fields all have one is a register
// block: its layout is exactly what it says, whatever the ABI, and every access to one of its
// fields is a real load or store of that field's width (volatile). `uart0: pl011 @ 0x0900_0000`
// places a register block at an address: a device. Mutability is the usual rule, so a read-only
// register is a type-last field (`fr: u32 @ 0x18`) and cannot be assigned.

static int place_value(const Unit *u, NodeId n, uint64_t *v)
{
    const Token *t = TOK(u, NODE(u, n)->tok);
    int overflow = 0;
    return number_value(TSTART(t), t->len, v, &overflow) && !overflow;
}

static SymId placed_owner; // check_register's count of the fields with an offset, of this struct
static NodeId placed_body;
static int placed_count;

static void check_register(Check *c, NodeId decl, SymId owner, TypeId declared)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, decl);
    char buf[64];
    // all or none: the fields of a register block each say where they are. The count is taken
    // once per struct, not once per field (n² in a struct of n fields).
    NodeId body = NODE(&cx.units[SYM(owner)->unit], SYM(owner)->decl)->a;
    if (placed_owner != owner || placed_body != body)
    {
        placed_owner = owner;
        placed_body = body;
        placed_count = 0;
        for (NodeId m = body; m; m = NEXT(u, m))
        {
            placed_count += NODE(u, m)->kind == AST_FIELD_DECL && (NODE(u, m)->flags & AST_F_PLACED);
        }
    }
    int placed = placed_count;
    if (!(n->flags & AST_F_PLACED))
    {
        if (placed)
        {
            const Token *fname = TOK(u, n->tok);
            diag_at(u, n->tok, "error",
                    "the other fields of this struct have offsets: give '%.*s' one too "
                    "(`%.*s: T @ offset`)",
                    fname->len, TSTART(fname), fname->len, TSTART(fname));
        }
        return;
    }
    if (!(type_is_int(declared) && declared != T_INT_LIT && declared != T_INT) && declared != T_BOOL)
    {
        diag_at(u, n->tok, "error", "a field with an offset is a register: a sized number or bool, not %s",
                type_str(declared, buf, sizeof(buf)));
        return;
    }
    uint64_t off;
    if (!place_value(u, n->b, &off) || off > 0xffffffffu)
    {
        diag_at(u, NODE(u, n->b)->tok, "error", "an offset is a whole number below 4 GB");
        return;
    }
    Layout l = type_layout(declared);
    if (off % l.align)
    {
        diag_at(u, NODE(u, n->b)->tok, "error", "offset %llu is not a multiple of %u, the alignment of %s",
                (unsigned long long)off, l.align, type_str(declared, buf, sizeof(buf)));
        return;
    }
    // in order, without overlap: where the field before this one ends
    uint64_t end = 0;
    for (NodeId m = body; m && m != decl; m = NEXT(u, m))
    {
        const AstNode *f = NODE(u, m);
        uint64_t at;
        if (f->kind == AST_FIELD_DECL && (f->flags & AST_F_PLACED) && place_value(u, f->b, &at))
        {
            Layout fl = type_layout(resolve_type(u, f->a, owner, 0));
            end = at + fl.size;
        }
    }
    if (off < end)
    {
        diag_at(u, NODE(u, n->b)->tok, "error",
                "offset %llu overlaps the register before it, which ends at %llu (registers are "
                "listed in the order of their offsets)",
                (unsigned long long)off, (unsigned long long)end);
    }
}

static void check_device(Check *c, NodeId decl, TypeId declared)
{
    Unit *u = c->u;
    const AstNode *n = NODE(u, decl);
    const Token *name = TOK(u, n->tok);
    char buf[64];
    if (n->flags & AST_F_MUT)
    {
        diag_at(u, n->tok, "error",
                "a device stays at its address: declare it type-last, `%.*s: T @ address`",
                name->len, TSTART(name));
        return;
    }
    if (type_kind(declared) != T_STRUCT)
    {
        diag_at(u, n->tok, "error",
                "only a register block can be placed at an address: a struct whose fields have "
                "offsets, not %s",
                type_str(declared, buf, sizeof(buf)));
        return;
    }
    if (!sema_is_register_block(type_ref(declared)))
    {
        diag_at(u, n->tok, "error",
                "'%s' is placed at an address, so it is a device: give each field of %s its "
                "offset (`u32 dr @ 0x00`)",
                type_str(declared, buf, sizeof(buf)), type_str(declared, buf, sizeof(buf)));
        return;
    }
    uint64_t at;
    Layout l = type_layout(declared);
    if (!place_value(u, n->b, &at) || at == 0)
    {
        diag_at(u, NODE(u, n->b)->tok, "error", "a device's address is a whole number other than 0");
    }
    else if (at % l.align)
    {
        diag_at(u, NODE(u, n->b)->tok, "error", "address 0x%llx is not a multiple of %u, the alignment of %s",
                (unsigned long long)at, l.align, type_str(declared, buf, sizeof(buf)));
    }
    else if (target_get()->ptr_size < 8 && at >> (8 * target_get()->ptr_size))
    {
        diag_at(u, NODE(u, n->b)->tok, "error", "address 0x%llx is beyond the %u-bit address space of %s",
                (unsigned long long)at, 8 * target_get()->ptr_size, target_get()->name);
    }
}

int sema_is_register_block(SymId s)
{
    return (SYM(s)->flags & SYM_F_REGISTERS) != 0; // set as its fields are declared
}

uint64_t sema_device_address(SymId s)
{
    const Unit *home = &cx.units[SYM(s)->unit];
    const AstNode *decl = NODE(home, SYM(s)->decl);
    uint64_t at = 0;
    if (decl->kind == AST_FIELD_DECL && (decl->flags & AST_F_PLACED) && !SYM(s)->owner)
    {
        place_value(home, decl->b, &at);
    }
    return at;
}

static void check_field(Check *c, NodeId decl, SymId owner)
{
    TypeId declared = resolve_type(c->u, NODE(c->u, decl)->a, owner, 1);
    if (NODE(c->u, decl)->b && is_zero_literal(c->u, NODE(c->u, decl)->b)) // `u64 total = {}`
    {
        NodeId z = NODE(c->u, decl)->b;
        if (!(NODE(c->u, decl)->flags & AST_F_MUT) && (type_is_int(declared) || declared == T_BOOL))
        {
            c->u->types[z] = declared; // `count: u64 = {}`: a constant, 0 (exact_value)
            return;
        }
        NODE(c->u, decl)->b = 0;
    }
    const AstNode *n = NODE(c->u, decl);
    if (NODE(c->u, decl)->aux == FIELD_BODY && owner)
    {
        // the nameless field: the struct's body, an array or a slice, and only one
        if (declared != T_NONE && !type_is_slice(declared) && type_kind(declared) != T_ARRAY)
        {
            char got[64];
            diag_at(c->u, NODE(c->u, decl)->tok, "error", "a struct's nameless field is its body, an array or a "
                    "slice (`*[..]T`, `[N]T`), not %s: give this field a name", type_str(declared, got, sizeof(got)));
        }
        if (sema_body_field(type_make(T_STRUCT, owner)) && sema_body_field(type_make(T_STRUCT, owner)) !=
            scope_find_token(struct_scope(owner), TOK(c->u, NODE(c->u, decl)->tok)))
        {
            diag_at(c->u, NODE(c->u, decl)->tok, "error", "a struct has one nameless field, its body: name the others");
        }
    }
    if (dyn_only(declared) && !owner) // a module variable of it: a field holds one (the std's vec)
    {
        dyn_only_param(c->u, n->tok);
        return;
    }
    if (owner)
    {
        check_register(c, decl, owner, declared);
    }
    if (n->flags & AST_F_PLACED)
    {
        if (!owner)
        {
            check_device(c, decl, declared);
        }
        return;
    }
    if (n->b)
    {
        c->expect = union_type(declared) ? declared : T_NONE; // `start: valor = 7`: its side
        TypeId init = check_expr(c, n->b);
        if (!fits(init, declared))
        {
            char a[64];
            char b[64];
            diag_at(c->u, NODE(c->u, n->b)->tok, "error", "cannot initialize %s with %s",
                    type_str(declared, b, sizeof(b)), type_str(init, a, sizeof(a)));
        }
        else
        {
            check_bounds(c, n->b, declared);
        }
    }
}

// The symbol a callable declaration created: looked up by name in the scope that owns it,
// then matched by declaration among the overloads and any field sharing the name.
// Clauses are declared and checked in the same order, so the one after the last found is
// tried first: n clauses cost n lookups, not n² steps (sema_check_bodies resets it per unit).
static SymId decl_last_first, decl_last;

static SymId decl_symbol(const Unit *u, SymId owner, NodeId decl, uint32_t name_tok)
{
    const Token *name = TOK(u, name_tok);
    const Scope *scope = owner ? struct_scope(owner) : u->scope;
    SymId first = scope_find_token(scope, name);

    if (first && first == decl_last_first && SYM(decl_last)->kind == SYM_METHOD)
    {
        SymId next = SYM(decl_last)->next_overload;
        if (next && SYM(next)->decl == decl)
        {
            decl_last = next;
            return next;
        }
    }
    while (first)
    {
        for (SymId o = first; o; o = SYM(o)->kind == SYM_METHOD ? SYM(o)->next_overload : 0)
        {
            if (SYM(o)->decl == decl)
            {
                if (SYM(o)->kind == SYM_METHOD)
                {
                    decl_last_first = first;
                    decl_last = o;
                }
                return o;
            }
        }
        // the same name further down the bucket: an accessor sharing its field's name
        SymId s = SYM(first)->next;
        for (; s; s = SYM(s)->next)
        {
            int len;
            const char *other = symbol_name(s, &len);
            if ((uint32_t)len == name->len && memcmp(other, TSTART(name), name->len) == 0)
            {
                break;
            }
        }
        first = s;
    }
    return 0;
}

// A struct that holds itself by value has no size: each is walked once (walked: 1 being walked, 2
// done), and a field that leads back to one being walked closes the circle.
static void walked_fit(void)
{
    size_t had = walked_cap;
    walked = (uint8_t *)grow(walked, &walked_cap, cx.syms.size, 1);
    memset(walked + had, 0, walked_cap - had);
}

static void check_holds(SymId st)
{
    walked_fit();
    if (walked[st])
    {
        return;
    }
    walked[st] = 1;
    const Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL)
        {
            continue;
        }
        const Token *name = TOK(home, NODE(home, m)->tok);
        SymId f = field_named(st, name);
        TypeId t = f ? value_type((Unit *)home, f) : T_NONE;
        while (type_kind(t) == T_ARRAY)
        {
            t = type_ref(t);
        }
        if (type_kind(t) != T_STRUCT)
        {
            continue;
        }
        SymId in = type_ref(t);
        walked_fit(); // (reading a field's type can make a struct: a type function's)
        if (walked[in] == 1)
        {
            int len;
            const char *s = symbol_name(in, &len);
            diag_at(home, NODE(home, m)->tok, "error", "this holds a '%.*s' inside a '%.*s', which has no end: hold a "
                    "reference to it, `*%.*s`", len, s, len, s, len, s);
            continue;
        }
        check_holds(in);
    }
    walked[st] = 2;
}

// Is a chain of names for types, from the one declared at decl, longer than any that ends? (`a: b`, `b: a`)
static int alias_names(const Unit *u, NodeId decl)
{
    for (int hops = 0; hops < 32; hops++)
    {
        const AstNode *t = NODE(u, NODE(u, decl)->a);
        SymId s = t->kind == AST_TYPE_NAME && !t->aux ? scope_lookup_name(u->scope, token_name(TOK(u, t->tok))) : 0;
        if (!is_alias(s))
        {
            return 0;
        }
        s = SYM(s)->kind == SYM_IMPORT ? module_binding_target(s) : s;
        u = &cx.units[SYM(s)->unit];
        decl = SYM(s)->decl;
    }
    return 1;
}

// Declarations are checked in two sweeps. First everything that is not a function (fields,
// constants, module-level statements), so the backend can emit types, globals and
// prototypes; then the functions, one at a time.
static void check_decl(Check *c, NodeId decl, Scope *scope, SymId enclosing, int functions)
{
    Unit *u = c->u;
    uint8_t kind = NODE(u, decl)->kind;
    uint32_t tok = NODE(u, decl)->tok;
    NodeId a = NODE(u, decl)->a;

    switch (kind)
    {
    case AST_METHOD_DECL:
        if (functions)
        {
            SymId owner = enclosing ? enclosing : attached_owner(u, a);
            SymId sym = decl_symbol(u, owner, decl, tok);
            if (!c->prune || !sym || module_reachable(sym))
            {
                check_callable(c, decl, owner, sym);
            }
        }
        break;
    case AST_DEFINE:
        if (NODE(u, a)->kind == AST_FN_LIT)
        {
            if (functions)
            {
                SymId owner = enclosing ? enclosing : attached_owner(u, NODE(u, a)->a);
                SymId sym = decl_symbol(u, owner, decl, tok);
                if (!c->prune || !sym || module_reachable(sym))
                {
                    check_callable(c, a, owner, sym);
                }
            }
        }
        else if (!functions)
        {
            check_expr(c, a);
            Exact v;
            if (!enclosing && u->types[a] == T_INT_LIT && !u->is_manifest &&
                (!exact_value(u, a, &v) || v < -(Exact)0x8000000000000000ull || v > (Exact)UINT64_MAX))
            {
                const Token *name = TOK(u, tok);
                diag_at(u, tok, "error",
                        "'%.*s' is too large for any integer type (from -2^63 to 2^64 - 1)", name->len,
                        TSTART(name));
            }
        }
        break;
    case AST_FIELD_DECL:
        if (!functions)
        {
            check_field(c, decl, enclosing);
        }
        break;
    case AST_STRUCT_DECL:
    {
        const Token *name = TOK(u, tok);
        SymId self = scope_find_token(scope, name);
        if (self && SYM(self)->kind == SYM_STRUCT)
        {
            for (NodeId m = a; m; m = NEXT(u, m))
            {
                check_decl(c, m, struct_scope(self), self, functions);
            }
            if (!functions && sema_is_union(self))
            {
                check_union(c, decl, self);
            }
            if (!functions)
            {
                check_holds(self);
            }
        }
        break;
    }
    case AST_TYPE_ALIAS:
        if (!functions && resolve_type(u, a, 0, 1) == T_NONE && alias_names(u, decl))
        {
            const Token *name = TOK(u, tok);
            diag_at(u, tok, "error", "'%.*s' is a name for itself: its type is written here", name->len,
                    TSTART(name));
        }
        break;
    case AST_VAL_DECL:
    case AST_STRUCT_LIT: // `point{ x, y }` alone: the struct's face (sema_declare took it)
        break;
    default:
        if (!functions)
        {
            check_expr(c, decl); // a top-level statement such as write("...")
        }
        break;
    }
}

// ---- clauses (literal patterns) ----------------------------------------------------------------

// The value a pattern parameter matches, as its type holds it. `loud`: report a literal that
// does not fit the type. Returns 0 if `param` is not a pattern (or does not fit).
// One number of a pattern, at token `tok` (negative: a `-` before it), checked against the
// parameter's type. 0 after reporting (loud) when it does not fit.
static int pattern_number(Unit *u, uint32_t tok, int negative, TypeId type, uint64_t *value, int loud)
{
    const Token *t = TOK(u, tok);
    uint64_t v = 0;
    int overflow = 0;
    if (t->kind != TOK_NUMBER || !number_value(TSTART(t), t->len, &v, &overflow))
    {
        overflow = 1;
    }
    static const struct
    {
        TypeId type;
        uint64_t max; // the largest magnitude a positive value may have
        uint64_t min; // the largest magnitude a negative value may have (0: unsigned)
    } ranges[] = {
        {T_U8, 0xff, 0},        {T_U16, 0xffff, 0},           {T_U32, 0xffffffffu, 0},
        {T_U64, UINT64_MAX, 0}, {T_I8, 0x7f, 0x80},           {T_I16, 0x7fff, 0x8000},
        {T_I32, 0x7fffffff, 0x80000000u}, {T_INT, 0x7fffffff, 0x80000000u},
        {T_I64, 0x7fffffffffffffffull, 0x8000000000000000ull},
    };
    for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
    {
        if (ranges[i].type != type)
        {
            continue;
        }
        if (overflow || (negative ? v > ranges[i].min : v > ranges[i].max))
        {
            if (loud)
            {
                char name[32];
                diag_at(u, tok, "error", "the pattern %s%.*s does not fit %s", negative ? "-" : "",
                        t->len, TSTART(t), type_str(type, name, sizeof(name)));
            }
            return 0;
        }
        *value = negative ? 0 - v : v;
        return 1;
    }
    if (loud && type != T_NONE)
    {
        char name[32];
        diag_at(u, tok, "error", "a number pattern needs an integer value to match, not %s",
                type_str(type, name, sizeof(name)));
    }
    return 0;
}

static int signed_type(TypeId t)
{
    return t == T_I8 || t == T_I16 || t == T_I32 || t == T_INT || t == T_I64;
}

static uint64_t type_max(TypeId t)
{
    return t == T_U8 ? 0xff : t == T_U16 ? 0xffff : t == T_U32 ? 0xffffffffu : t == T_U64 ? UINT64_MAX
         : t == T_I8 ? 0x7f : t == T_I16 ? 0x7fff : t == T_I32 || t == T_INT ? 0x7fffffff
                                                   : 0x7fffffffffffffffull;
}

static int pattern_from(Unit *u, const AstNode *n, TypeId type, Pattern *out, int loud);

int sema_pattern_of(Unit *u, NodeId param, SymId owner, Pattern *out, int loud)
{
    const AstNode *n = NODE(u, param);
    if (!(n->flags & AST_F_PATTERN))
    {
        return 0;
    }
    TypeId t = n->a ? resolve_type(u, n->a, owner, 0) : u->types && param < u->side_cap ? u->types[param] : T_NONE;
    return t == T_NONE ? 0 : pattern_from(u, n, t, out, loud);
}

static int const_value(const Unit *u, NodeId e, TypeId type, uint64_t *v);
static int ends_pattern(Unit *u, const AstNode *pn, TypeId type, Pattern *out, int loud);

// A range with a name at an end: both ends must be known now and fit the type, low <= high.
static int ends_pattern(Unit *u, const AstNode *pn, TypeId type, Pattern *out, int loud)
{
    *out = (Pattern){.kind = PATTERN_RANGE, .tok = pn->tok};
    char y[32];
    if (!type_is_int(type) || type == T_INT_LIT)
    {
        if (loud)
        {
            diag_at(u, pn->tok, "error", "a range pattern needs an integer value to match, not %s",
                    type_str(type, y, sizeof(y)));
        }
        return 0;
    }
    NodeId ends[2] = {pn->a, pn->b};
    for (int e = 0; e < 2; e++)
    {
        uint64_t v;
        if (!ends[e])
        {
            out->hi = cover_max(type) < 0 ? 0 : (uint64_t)cover_max(type); // open: the type's last value
            continue;
        }
        if (!const_value(u, ends[e], type, &v))
        {
            if (loud)
            {
                const Token *t = TOK(u, NODE(u, ends[e])->tok);
                diag_at(u, NODE(u, ends[e])->tok, "error", "'%.*s' is not known while compiling: a range's ends are "
                        "literals or constants", t->len, TSTART(t));
            }
            return 0;
        }
        Exact x = signed_type(type) ? (Exact)(int64_t)v : (Exact)v; // (a negative end on an unsigned value: too large)
        if (x < cover_min(type) || x > cover_max(type))
        {
            if (loud)
            {
                diag_at(u, NODE(u, ends[e])->tok, "error", "this end of the range does not fit %s",
                        type_str(type, y, sizeof(y)));
            }
            return 0;
        }
        if (e == 0)
        {
            out->lo = (uint64_t)x;
        }
        else
        {
            out->hi = (uint64_t)x;
        }
    }
    int empty = signed_type(type) ? (int64_t)out->hi < (int64_t)out->lo : out->hi < out->lo;
    if (empty)
    {
        if (loud)
        {
            diag_at(u, pn->tok, "error", "this range takes no value: its high end is below its low end");
        }
        return 0;
    }
    return 1;
}

// A name pattern's value when the compiler knows it (a constant, sized or not).
static int name_pattern_value(const Unit *u, const AstNode *pn, TypeId type, uint64_t *v)
{
    return const_value(u, pn->a, type, v);
}

// The value of a pattern's expression the compiler knows: a literal, a negative one, or a
// constant's name.
static int const_value(const Unit *u, NodeId e, TypeId type, uint64_t *v)
{
    int negative;
    Exact x;
    if (type == T_STR)
    {
        return 0;
    }
    if (NODE(u, e)->kind == AST_UNARY_OP && NODE(u, NODE(u, e)->a)->kind == AST_IDENT) // `-limit`
    {
        if (!const_value(u, NODE(u, e)->a, type, v))
        {
            return 0;
        }
        *v = 0 - *v;
        return 1;
    }
    if (NODE(u, e)->kind == AST_SELECTOR && u->refs && u->refs[e] && SYM(u->refs[e])->kind == SYM_CONST)
    {
        return sema_comptime_value(u->refs[e], v); // `panic.division`: a module's constant
    }
    if (NODE(u, e)->kind != AST_IDENT)
    {
        if (!exact_value(u, e, &x))
        {
            return 0;
        }
        *v = (uint64_t)x;
        return 1;
    }
    if (sema_unsized_value(u, e, v, &negative))
    {
        return 1;
    }
    if (type == T_ERROR && text_is(TOK(u, NODE(u, e)->tok), "nil") && !(u->refs && u->refs[e]))
    {
        *v = 0; // no error
        return 1;
    }
    SymId s = u->refs ? u->refs[e] : 0;
    if (!s || SYM(s)->owner || (NODE(&cx.units[SYM(s)->unit], SYM(s)->decl)->flags & AST_F_MUT) ||
        SYM(s)->kind == SYM_METHOD)
    {
        return 0; // a local, a parameter, a field, a mutable module variable: known when it runs
    }
    if (SYM(s)->kind == SYM_CONST) // `limit: u8 = 50`: its value, exactly
    {
        const Unit *h = &cx.units[SYM(s)->unit];
        const AstNode *d = NODE(h, SYM(s)->decl);
        NodeId init = d->kind == AST_DEFINE ? d->a : d->kind == AST_FIELD_DECL ? d->b : 0;
        Exact e;
        if (init && exact_value(h, init, &e))
        {
            *v = (uint64_t)e;
            return 1;
        }
    }
    return s && sema_comptime_value(s, v); // one the compiler computed (`fact(5)`)
}

int sema_params_overlap(Unit *u, NodeId a, NodeId b, SymId owner)
{
    Pattern pa, pb;
    if (!sema_pattern_of(u, a, owner, &pa, 0) || !sema_pattern_of(u, b, owner, &pb, 0))
    {
        return 1; // a parameter without a pattern takes every value
    }
    if (pa.kind == PATTERN_TEXT || pb.kind == PATTERN_TEXT)
    {
        if (pa.kind != pb.kind)
        {
            return 0;
        }
        static uint8_t x[4096], y[4096];
        size_t nx = sema_pattern_text(u, pa.tok, x, sizeof(x)), ny = sema_pattern_text(u, pb.tok, y, sizeof(y));
        return nx == ny && memcmp(x, y, nx < sizeof(x) ? nx : sizeof(x)) == 0;
    }
    TypeId t = resolve_type(u, NODE(u, a)->a, owner, 0);
    Exact alo = cover_value(t, pa.lo), ahi = pa.kind == PATTERN_RANGE ? cover_value(t, pa.hi) : alo;
    Exact blo = cover_value(t, pb.lo), bhi = pb.kind == PATTERN_RANGE ? cover_value(t, pb.hi) : blo;
    return alo <= bhi && blo <= ahi;
}

// What a pattern parameter takes as an interval of order keys (the value as 64 bits, with the
// sign bit flipped for a signed type, so unsigned order is the value's order). 1: a number or a range,
// 2: a string (its literal in pat->tok), 0: no pattern, or one that does not fit (reported loud
// by the check of the clause).
int sema_pattern_span(Unit *u, NodeId param, SymId owner, Pattern *pat, uint64_t *lo, uint64_t *hi)
{
    const AstNode *n = NODE(u, param);
    TypeId t = !(n->flags & AST_F_PATTERN) ? T_NONE
             : n->a ? resolve_type(u, n->a, owner, 0) : u->types && param < u->side_cap ? u->types[param] : T_NONE;
    if (t == T_NONE || !pattern_from(u, n, t, pat, 0))
    {
        return 0;
    }
    if (pat->kind == PATTERN_TEXT)
    {
        return 2;
    }
    uint64_t flip = signed_type(t) ? 1ull << 63 : 0;
    *lo = pat->lo ^ flip;
    *hi = (pat->kind == PATTERN_RANGE ? pat->hi : pat->lo) ^ flip;
    return 1;
}

// An arm's pattern known while compiling (a literal, or a name of a constant), for a subject of
// `type`. 0 for `_`, a name known only when the program runs, or an error.
int sema_arm_pattern(Unit *u, NodeId pat, TypeId type, Pattern *out)
{
    const AstNode *pn = NODE(u, pat);
    if (pn->kind != AST_PATTERN || (pn->aux & (PAT_ANY | PAT_COND)))
    {
        return 0;
    }
    if (pn->aux & PAT_NAME)
    {
        *out = (Pattern){.kind = PATTERN_VALUE, .tok = pn->tok};
        return name_pattern_value(u, pn, type, &out->lo);
    }
    if (pn->aux & PAT_ENDS)
    {
        return ends_pattern(u, pn, type, out, 0);
    }
    return pattern_from(u, pn, type, out, 0);
}

NodeId sema_arm_cond(Unit *u, NodeId pat)
{
    const AstNode *pn = NODE(u, pat);
    return pn->kind == AST_PATTERN && (pn->aux & PAT_COND) ? pn->a : 0;
}

NodeId sema_arm_name(Unit *u, NodeId pat, TypeId type)
{
    const AstNode *pn = NODE(u, pat);
    uint64_t v;
    return pn->kind == AST_PATTERN && (pn->aux & PAT_NAME) && !name_pattern_value(u, pn, type, &v) ? pn->a : 0;
}

// What a literal pattern takes (a parameter's or an arm's: the literal token and PAT_* in aux).
static int pattern_from(Unit *u, const AstNode *n, TypeId type, Pattern *out, int loud)
{
    const Token *t = TOK(u, n->tok);
    *out = (Pattern){.kind = PATTERN_VALUE, .tok = n->tok};
    if (n->aux & PAT_SIDE)
    {
        out->lo = PAT_SIDE_OF(n->aux);
        return 1;
    }
    if (n->aux & PAT_TEXT)
    {
        if (type != T_STR)
        {
            if (loud)
            {
                diag_at(u, n->tok, "error", "a string pattern needs a []u8 value to match");
            }
            return 0;
        }
        out->kind = PATTERN_TEXT;
        return 1;
    }
    if (t->kind == TOK_IDENTIFIER) // true / false
    {
        if (type != T_BOOL)
        {
            if (loud)
            {
                diag_at(u, n->tok, "error", "the pattern '%.*s' is a bool, but the value matched is not",
                        t->len, TSTART(t));
            }
            return 0;
        }
        out->lo = t->len == 4;
        return 1;
    }
    if (!pattern_number(u, n->tok, (n->aux & PAT_NEG) != 0, type, &out->lo, loud))
    {
        return 0;
    }
    if (!(n->aux & PAT_RANGE))
    {
        return 1;
    }
    out->kind = PATTERN_RANGE;
    out->hi = signed_type(type) ? type_max(type) : type_max(type);
    if (!(n->aux & PAT_OPEN))
    {
        uint32_t hi_tok = n->tok + 2 + ((n->aux & PAT_NEG_HI) ? 1 : 0);
        if (!pattern_number(u, hi_tok, (n->aux & PAT_NEG_HI) != 0, type, &out->hi, loud))
        {
            return 0;
        }
    }
    int empty = signed_type(type) ? (int64_t)out->hi < (int64_t)out->lo : out->hi < out->lo;
    if (empty)
    {
        if (loud)
        {
            diag_at(u, n->tok, "error", "this range takes no value: its high end is below its low end");
        }
        return 0;
    }
    return 1;
}

// The value of a single-value pattern (a range: its low end; a string: 0).
int sema_pattern(Unit *u, NodeId param, SymId owner, uint64_t *value, int loud)
{
    Pattern pat;
    if (!sema_pattern_of(u, param, owner, &pat, loud))
    {
        return 0;
    }
    *value = pat.lo;
    return 1;
}

size_t sema_pattern_text(const Unit *u, uint32_t tok, uint8_t *out, size_t cap)
{
    const Token *t = TOK(u, tok);
    size_t n = 0;
    for (uint32_t i = 1; i + 1 < t->len; i++, n++)
    {
        char ch = TSTART(t)[i];
        if (ch == '\\' && i + 2 < t->len)
        {
            char e = TSTART(t)[++i];
            ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? '\0' : e;
        }
        if (n < cap)
        {
            out[n] = (uint8_t)ch;
        }
    }
    return n;
}

static int clause_arity(const Unit *u, SymId fn)
{
    (void)u;
    return arity_of(fn);
}

// One clause group: as many parameters, of the same types (patterns aside).
static int same_group(SymId a, SymId b)
{
    const Unit *ua = &cx.units[SYM(a)->unit], *ub = &cx.units[SYM(b)->unit];
    NodeId pa = fn_params(ua, a), pb = fn_params(ub, b);
    for (; pa && pb; pa = NEXT(ua, pa), pb = NEXT(ub, pb))
    {
        if (param_type((Unit *)ua, pa, SYM(a)->owner, 0) != param_type((Unit *)ub, pb, SYM(b)->owner, 0))
        {
            return 0;
        }
    }
    return pa == pb;
}

// The clause tried after `fn` when its patterns do not match: the next definition with as many
// parameters. 0 if `fn` has no patterns (it takes every value).
SymId sema_next_clause(Unit *u, SymId fn)
{
    const Spec *sp = spec_of(fn);
    if (sp)
    {
        return sp->next; // (made with its check: spec_next_clause)
    }
    int patterns = 0;
    for (NodeId p = fn_params(u, fn); p; p = NEXT(u, p))
    {
        patterns |= (NODE(u, p)->flags & AST_F_PATTERN) != 0;
    }
    if (!patterns)
    {
        return 0;
    }
    for (SymId s = SYM(fn)->next_overload; s; s = SYM(s)->next_overload)
    {
        if (SYM(s)->kind == SYM_METHOD && same_group(fn, s))
        {
            return s;
        }
    }
    return 0;
}

// Its place among the clauses with as many parameters: 0 for the first, which calls go to.
int sema_clause_index(Unit *u, SymId fn)
{
    SymId first = scope_find_token(SYM(fn)->owner ? struct_scope(SYM(fn)->owner) : u->scope,
                                   TOK(u, SYM(fn)->tok));
    int n = clause_arity(u, fn), index = 0;
    for (SymId s = first; s && s != fn; s = SYM(s)->next_overload)
    {
        index += SYM(s)->kind == SYM_METHOD && clause_arity(u, s) == n;
    }
    return index;
}

TypeId sema_fn_ret(Unit *u, SymId fn)
{
    return fn_ret_type(u, fn);
}

TypeId sema_param_type(Unit *u, SymId fn, NodeId param)
{
    u = &cx.units[SYM(fn)->unit];
    const Spec *old = bind_for(fn);
    TypeId t = param_type(u, param, SYM(fn)->owner, 0);
    binding = old;
    return t;
}

TypeId sema_type_of(Unit *u, NodeId type_node, SymId owner)
{
    return resolve_type(u, type_node, owner, 0);
}

TypeId sema_value_type(Unit *u, SymId field_or_const)
{
    return value_type(u, field_or_const);
}

NodeId sema_fn_params(const Unit *u, SymId fn)
{
    return fn_params(u, fn);
}

// A file whose declarations did not parse is not checked, but the syntax errors inside its
// function bodies are still worth reporting in the same run.
void sema_syntax_only(Unit *u)
{
    size_t decls = u->nodes.size, toks = u->tokens.size;
    for (NodeId id = 1; id < decls; id++)
    {
        // (a function's signature node carries AST_F_LAZY too; its body is reached from the function)
        int kind = NODE(u, id)->kind;
        if ((NODE(u, id)->flags & AST_F_LAZY) && (kind == AST_METHOD_DECL || kind == AST_FN_LIT))
        {
            parse_function_body(u, fn_body(u, id));
            u->nodes.size = decls;
            u->tokens.size = toks;
        }
    }
}

// ---- the order bodies are checked in (context.md §58) -------------------------------------------
//
// Callees first: a function's body is checked, and generated, after the bodies of the functions of
// its file that it calls. When its turn comes, what they can raise is known (a boundary on a call
// that can raise nothing is no boundary) and they are lowered (a small one is inlined), whatever
// order they are written in. A cycle (recursion) keeps the order it is written in. The calls are
// read from the bodies' text before they are parsed: a name followed by `(`.
typedef struct
{
    uint32_t hash; // of the declaration's name, as text
    uint32_t idx;  // the first declaration with that name: its index + 1 (0: empty); the others
                   // follow `next` from it, as written
} OrderSlot;
typedef struct
{
    Unit *u;
    NodeId *decls;    // the file's declarations, as written
    uint32_t n;
    uint8_t *state;   // 0 not visited, 1 in progress, 2 placed
    NodeId *out;
    uint32_t nout;
    OrderSlot *slots; // the functions by their names' text: one slot per name (one probe per call)
    uint32_t mask;
    uint32_t *next;   // the next declaration with the same name (index + 1, 0: none)
    uint32_t *last;   // by a name's first declaration: its last one (index + 1)
} Order;

static int is_function_decl(const Unit *u, NodeId d)
{
    const AstNode *n = NODE(u, d);
    return n->kind == AST_METHOD_DECL || (n->kind == AST_DEFINE && NODE(u, n->a)->kind == AST_FN_LIT);
}

static uint32_t text_hash(const char *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
    {
        h = (h ^ (uint8_t)p[i]) * 16777619u;
    }
    return h | 1u; // never 0
}

// The first declaration (index + 1) of the functions named by the text w[0..n): the others follow
// `next` from it (overloads and clauses share a name). 0: none, or a single one placed already.
static uint32_t order_find(const Order *o, const char *w, size_t n)
{
    uint32_t h = text_hash(w, n);
    for (uint32_t k = h & o->mask;; k = (k + 1) & o->mask)
    {
        const OrderSlot *sl = &o->slots[k];
        if (!sl->idx)
        {
            return 0;
        }
        if (sl->hash != h || (o->state[sl->idx - 1] && (!o->next || !o->next[sl->idx - 1])))
        {
            continue; // (a single definition placed already: nothing to compare)
        }
        const Token *t = TOK(o->u, NODE(o->u, o->decls[sl->idx - 1])->tok);
        if (t->len == n && memcmp(TSTART(t), w, n) == 0)
        {
            return sl->idx;
        }
    }
}

static int ident_byte(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
}

// The next name a body not tokenized yet calls, from *pp: the identifier before a `(`. Each `(` is
// found with memchr (most of a body is not calls); one in a string or a comment only adds an edge,
// which moves a function earlier, never changes what it means. *pp is left after that `(`.
static int order_next_call(const char *start, const char *end, const char **pp, const char **w_out, size_t *n_out)
{
    const char *p = *pp;
    while (p < end && (p = memchr(p, '(', (size_t)(end - p))) != NULL)
    {
        const char *w = p;
        while (w > start && (w[-1] == ' ' || w[-1] == '\t'))
        {
            w--;
        }
        const char *e = w;
        while (w > start && ident_byte(w[-1]))
        {
            w--;
        }
        p++;
        if (e > w && !(*w >= '0' && *w <= '9'))
        {
            *pp = p;
            *w_out = w;
            *n_out = (size_t)(e - w);
            return 1;
        }
    }
    *pp = end;
    return 0;
}

// One declaration being visited. The visit is a depth-first walk with its own stack (a chain of
// functions calling each other can be as long as the file: the C stack is not used).
typedef struct
{
    uint32_t i;     // the declaration
    uint32_t t, to; // the next token to read, and where its tokens end
    uint32_t chain; // the declarations still to visit of the name last found (index + 1, 0: none)
    const char *p, *pend, *pstart; // the body being read (p == NULL: none)
} OrderFrame;

static void order_push(Order *o, OrderFrame *stack, uint32_t *sp, uint32_t i)
{
    Unit *u = o->u;
    OrderFrame *f = &stack[(*sp)++];
    o->state[i] = 1;
    f->i = i;
    f->chain = 0;
    f->p = NULL;
    f->t = f->to = 0;
    if (is_function_decl(u, o->decls[i]))
    {
        // its tokens: up to the next declaration's first (a body not parsed yet is one token)
        f->t = NODE(u, o->decls[i])->tok + 1;
        f->to = i + 1 < o->n ? NODE(u, o->decls[i + 1])->tok : (uint32_t)u->tokens.size;
    }
}

static void order_visit(Order *o, OrderFrame *stack, uint32_t root)
{
    Unit *u = o->u;
    uint32_t sp = 0;
    order_push(o, stack, &sp, root);
    while (sp)
    {
        OrderFrame *f = &stack[sp - 1];
        if (f->chain)
        {
            uint32_t c = f->chain;
            f->chain = o->next ? o->next[c - 1] : 0;
            if (!o->state[c - 1])
            {
                order_push(o, stack, &sp, c - 1);
            }
            continue;
        }
        if (f->p)
        {
            const char *w;
            size_t wn;
            if (order_next_call(f->pstart, f->pend, &f->p, &w, &wn))
            {
                f->chain = order_find(o, w, wn);
                continue;
            }
            f->p = NULL;
        }
        if (f->t < f->to && f->t < u->tokens.size)
        {
            uint32_t t = f->t++;
            const Token *k = TOK(u, t);
            if (k->kind == TOK_EOF)
            {
                f->t = f->to;
            }
            else if (k->kind == TOK_BODY)
            {
                f->pstart = f->p = TSTART(k);
                f->pend = f->pstart + k->len;
            }
            else if (k->kind == TOK_IDENTIFIER && t + 1 < f->to && TOK(u, t + 1)->kind == TOK_LPAREN)
            {
                f->chain = order_find(o, TSTART(k), k->len);
            }
            continue;
        }
        o->state[f->i] = 2;
        o->out[o->nout++] = o->decls[f->i];
        sp--;
    }
}

// The file's declarations in checking order (out holds n): callees first.
static uint32_t check_order(Unit *u, NodeId **out)
{
    Order o = {u, NULL, 0, NULL, NULL, 0, NULL, 0, NULL, NULL};
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        o.n++;
    }
    uint32_t cap = 16;
    while (cap < o.n * 2 + 2)
    {
        cap *= 2;
    }
    o.mask = cap - 1;
    o.decls = (NodeId *)malloc((o.n + 1) * sizeof(NodeId));
    o.out = (NodeId *)malloc((o.n + 1) * sizeof(NodeId));
    o.state = (uint8_t *)calloc(o.n + 1, 1);
    o.slots = (OrderSlot *)calloc(cap, sizeof(OrderSlot));
    if (!o.decls || !o.out || !o.state || !o.slots)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    uint32_t i = 0;
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d), i++)
    {
        o.decls[i] = d;
        if (is_function_decl(u, d))
        {
            const Token *t = TOK(u, NODE(u, d)->tok);
            uint32_t h = text_hash(TSTART(t), t->len), k = h & o.mask;
            while (o.slots[k].idx)
            {
                const Token *f = TOK(u, NODE(u, o.decls[o.slots[k].idx - 1])->tok);
                if (o.slots[k].hash == h && f->len == t->len && memcmp(TSTART(f), TSTART(t), t->len) == 0)
                {
                    break; // another definition of the name: chained after the last
                }
                k = (k + 1) & o.mask;
            }
            if (o.slots[k].idx && !o.next) // the first name defined twice: the chains are made now
            {
                o.next = (uint32_t *)calloc(2 * (o.n + 1), sizeof(uint32_t));
                if (!o.next)
                {
                    fprintf(stderr, "fatal: out of memory\n");
                    exit(2);
                }
                o.last = o.next + o.n + 1;
                for (uint32_t j = 0; j < i; j++)
                {
                    o.last[j] = j + 1; // each name so far: defined once, at j
                }
            }
            if (o.slots[k].idx)
            {
                uint32_t first = o.slots[k].idx - 1;
                o.next[o.last[first] - 1] = i + 1;
                o.last[first] = i + 1;
            }
            else
            {
                o.slots[k] = (OrderSlot){h, i + 1};
                if (o.last)
                {
                    o.last[i] = i + 1;
                }
            }
        }
    }
    static int off = -1;
    if (off < 0)
    {
        const char *env = getenv("MODAL_ORDER"); // 0: as written (for measuring)
        off = env && env[0] == '0';
    }
    OrderFrame *stack = off ? NULL : (OrderFrame *)malloc((o.n + 1) * sizeof(OrderFrame));
    if (!off && !stack)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (i = 0; i < o.n; i++)
    {
        if (off)
        {
            o.out[o.nout++] = o.decls[i];
        }
        else if (o.state[i] == 0)
        {
            order_visit(&o, stack, i);
        }
    }
    free(stack);
    free(o.decls);
    free(o.state);
    free(o.slots);
    free(o.next);
    *out = o.out;
    return o.nout;
}

void sema_check_decls(Unit *u)
{
    placed_owner = 0; // (SymIds of another compilation)
    placed_body = 0;
    // One type and one resolved declaration per node (8 bytes), which is all a backend
    // reads. They cover the declarations now and grow to fit the largest body later.
    side_tables(u, 0);

    // The checker state is a few KB of locals: it lives on the C stack.
    Check c;
    memset(&c, 0, offsetof(Check, locals)); // the locals array needs no clearing
    c.locals = c.first_locals;
    c.locals_cap = MAX_LOCALS;
    c.u = u;
    c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        c.nlocals = 0;
        c.block_base = 0;
        check_decl(&c, d, u->scope, 0, 0);
    }
}

void sema_check_bodies(Unit *u)
{
    decl_last_first = decl_last = 0;
    Check c;
    memset(&c, 0, offsetof(Check, locals));
    c.locals = c.first_locals;
    c.locals_cap = MAX_LOCALS;
    c.u = u;
    c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
    if (!u->valued)
    {
        u->valued = 1;
        if (!u->errors)
        {
            comptime_unit(u); // its declarations are checked: the compiler computes what it must
        }
    }
    codegen_begin(u); // everything a signature can mention is checked by now
    // A file of std checks only the bodies main can reach (module_reachable, from the program's
    // text, found before any body was checked): a program reaches a few of std's functions, and
    // checking the others was most of the check of a program that loads std whole. What a reached
    // body can call is reached too, so the facts of every function a checked body calls (its
    // errors, effects, writes) are still found. A file of the program is checked whole: its errors
    // are reported wherever they are. --sig and --audit print every function's facts: they check
    // all, and so does --cache, which keeps a file as checked for every program that loads it. The
    // ok line counts the calls and names resolved in the program's own files, the same whatever
    // part of std was checked, or skipped by the cache.
    c.prune = u->in_std && !u->is_manifest && !opt.kinds && !opt.audit && !opt.cache && !opt.eager &&
              module_reachable_known();
    NodeId *order;
    uint32_t n = check_order(u, &order); // the bodies: callees first
    for (uint32_t i = 0; i < n; i++)
    {
        c.nlocals = 0;
        c.block_base = 0;
        check_decl(&c, order[i], u->scope, 0, 1);
        sema_drain_specs(); // the specializations its body made, now that it is done
    }
    free(order);
}

void sema_check(Unit *u)
{
    sema_check_decls(u);
    sema_check_bodies(u);
}

// The compiler is about to run fn: its body is checked again, without reports (it is checked
// and reported in its own turn), and lowered for the interpreter instead of the backend.
int sema_lower_for_comptime(SymId fn)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    if (SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl)
    {
        return 0;
    }
    NodeId decl = SYM(fn)->decl;
    NodeId node = NODE(u, decl)->kind == AST_DEFINE ? NODE(u, decl)->a : decl;
    Check c;
    memset(&c, 0, offsetof(Check, locals));
    c.locals = c.first_locals;
    c.locals_cap = MAX_LOCALS;
    c.u = u;
    c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
    int saved = capture_mir, errors = cx.quiet_errors;
    uint32_t names = cx.names_resolved, calls = cx.calls_resolved;
    cx.quiet++;
    if (!u->side_cap || !u->types)
    {
        // A file whose turn has not come (a mod.modal, a module further on): its declarations
        // are checked first, quietly, so the body can be (they are checked again in its turn).
        side_tables(u, 0);
        for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
        {
            c.nlocals = 0;
            c.block_base = 0;
            check_decl(&c, d, u->scope, 0, 0);
        }
        memset(&c, 0, offsetof(Check, locals));
        c.u = u;
        c.implicit_self = domain_config_bool(u->domain, "implicit_self", 0);
        errors = cx.quiet_errors; // what the declarations say is reported in their turn
    }
    capture_mir = 1;
    check_callable(&c, node, SYM(fn)->owner, fn);
    cx.quiet--;
    capture_mir = saved;
    cx.names_resolved = names; // (counted when it is checked in its turn)
    cx.calls_resolved = calls;
    return cx.quiet_errors == errors;
}

// ---- function kinds and effect cards: over the call graph -------------------------------------

static int fx_where_order(const void *a, const void *b)
{
    const FxWhere *x = (const FxWhere *)a, *y = (const FxWhere *)b;
    return x->fn != y->fn ? (x->fn < y->fn ? -1 : 1) : (x->fx > y->fx) - (x->fx < y->fx);
}

// Where fn's own first effect fx is: sorted by function once per set of entries, then a search.
static const FxWhere *where_of(SymId fn, int fx)
{
    if (fx_sorted != fx_nwhere)
    {
        qsort(fx_where, fx_nwhere, sizeof(FxWhere), fx_where_order);
        fx_sorted = fx_nwhere;
    }
    size_t lo = 0, hi = fx_nwhere;
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (fx_where[mid].fn < fn || (fx_where[mid].fn == fn && fx_where[mid].fx < fx))
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid;
        }
    }
    return lo < fx_nwhere && fx_where[lo].fn == fn && fx_where[lo].fx == fx ? &fx_where[lo] : NULL;
}

// The line of a byte offset in u's source: where each line starts is found once per file (a
// scan from the start for each function --sig prints was O(functions x file)).
static int line_of(const Unit *u, uint32_t at)
{
    static uint32_t *starts;
    static size_t cap, n;
    static const char *src;
    static size_t len;
    if (src != u->src || len != u->len)
    {
        n = 0;
        starts = (uint32_t *)grow(starts, &cap, 1, sizeof(uint32_t));
        starts[n++] = 0;
        for (size_t k = 0; k < u->len; k++)
        {
            if (u->src[k] == '\n')
            {
                starts = (uint32_t *)grow(starts, &cap, n + 1, sizeof(uint32_t));
                starts[n++] = (uint32_t)(k + 1);
            }
        }
        src = u->src;
        len = u->len;
    }
    size_t lo = 0, hi = n; // the lines that start at or before `at`
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (starts[mid] <= at)
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid;
        }
    }
    return (int)lo;
}

// The function nearest fn (breadth first over the calls that carry it) that has effect fx itself,
// and the callee of fn the chain goes through (0: fn has it itself). A panic follows the calls
// whose panics come up, an error those whose errors do; the other effects every call.
static SymId effect_source(SymId fn, int fx, SymId *through)
{
    int mask = fx == EFFECT_STOPS ? EE_PANICS : fx == EFFECT_ERROR ? EE_ERRORS : EE_CALLS | EE_ERRORS | EE_PANICS;
#define OWN(h)                                                                                     \
    (fx == EFFECT_STOPS   ? ef_panics[h] != 0                                                     \
     : fx == EFFECT_ERROR ? (cl_ids[(h) + 1] > cl_ids[h] || (ef_flags[h] & EF_ANY))                 \
                          : (ef_fx[h] & fx) != 0)
    *through = 0;
    if (OWN(fn))
    {
        return fn;
    }
    static SymId *queue, *first;
    static uint32_t *stamp, gen;
    static size_t cap;
    if (cl_n > cap)
    {
        size_t c1 = cap, c2 = cap, c3 = cap;
        queue = (SymId *)grow(queue, &c1, cl_n, sizeof(SymId));
        first = (SymId *)grow(first, &c2, cl_n, sizeof(SymId));
        stamp = (uint32_t *)grow(stamp, &c3, cl_n, sizeof(uint32_t));
        memset(stamp + cap, 0, (c3 - cap) * sizeof(uint32_t));
        cap = c1;
    }
    if (++gen == 0) // (a seen mark per search, without clearing the table each time)
    {
        memset(stamp, 0, cap * sizeof(uint32_t));
        gen = 1;
    }
    size_t head = 0, tail = 0;
    stamp[fn] = gen;
    queue[tail++] = fn;
    first[fn] = 0;
    while (head < tail)
    {
        SymId g = queue[head++];
        for (uint32_t e = cl_adj[g]; e < cl_adj[g + 1]; e++)
        {
            SymId h = cl_to[e];
            if (h >= cl_n || stamp[h] == gen || !(cl_fl[e] & mask))
            {
                continue;
            }
            stamp[h] = gen;
            first[h] = g == fn ? h : first[g];
            if (OWN(h))
            {
                *through = first[h];
                return h;
            }
            queue[tail++] = h;
        }
    }
#undef OWN
    return fn;
}

// Why fn has effect fx, as --sig and a limit say it: "prints, util.modal:8", or "a mutable module
// variable, through 'count', util.modal:19". The place is the effect's own (the function's, for
// an error or a panic).
int sema_effect_reason(SymId fn, int fx, char *buf, size_t size)
{
    effects_close();
    if (fn >= cl_n)
    {
        return snprintf(buf, size, "?");
    }
    SymId through;
    SymId at = effect_source(fn, fx, &through);
    const FxWhere *w = fx & (FX_KIND | FX_ALLOC) ? where_of(at, fx) : NULL;
    const char *what = fx == EFFECT_PRINTS     ? "prints"
                       : fx == EFFECT_DEVICE   ? "a device register"
                       : fx == EFFECT_GLOBAL   ? "a mutable module variable"
                       : fx == EFFECT_ERROR    ? "an error can come back"
                       : fx == EFFECT_STOPS    ? "a panic can stop the program"
                       : fx == EFFECT_SYSTEM   ? "a system call"
                                               : "takes the arena";
    const Unit *u = &cx.units[w ? w->unit : SYM(at)->unit];
    uint32_t off = 0;
    if (w)
    {
        off = w->at;
    }
    else if (SYM(at)->decl)
    {
        off = (uint32_t)(TSTART(TOK(u, NODE(u, SYM(at)->decl)->tok)) - u->src);
    }
    int line = line_of(u, off);
    const char *base = strrchr(u->path, '/');
    int len;
    const char *name = symbol_name(through, &len);
    if (!through)
    {
        return snprintf(buf, size, "%s, %s:%d", what, base ? base + 1 : u->path, line);
    }
    return snprintf(buf, size, "%s, through '%.*s', %s:%d", what, len, name, base ? base + 1 : u->path, line);
}

// ---- study G1: the branches of a fork only read what they share -------------------------------

static uint32_t *pw_cl; // per function: the parameters it writes through, itself or by its calls
static size_t pw_cl_cap;
static uint32_t *pw_cw; // the same, but for the fields declared mutable: what an immutable forbids
static size_t pw_cw_cap;

// Does fn write through `param` what an immutable of `how` (immutable_root's) does not let it?
static int pw_writes_immutable(SymId fn, uint32_t param, int how)
{
    return fn < pw_cl_cap && ((how == 4 || how == 5 ? pw_cl : pw_cw)[fn] & param) != 0;
}

static int pw_seen(SymId fn)
{
    return fn < ef_cap && (ef_flags[fn] & EF_SEEN);
}

// The facts closed over the calls: a function writes what it gives a callee that writes it, and
// the module's variables when anything it calls writes them.
static void pw_close(const uint8_t *unknown, size_t nunknown)
{
    size_t n = cx.syms.size + 1;
    pw_cl = (uint32_t *)grow(pw_cl, &pw_cl_cap, n, sizeof(uint32_t));
    memset(pw_cl, 0, n * sizeof(uint32_t));
    pw_cw = (uint32_t *)grow(pw_cw, &pw_cw_cap, pw_cl_cap, sizeof(uint32_t));
    memset(pw_cw, 0, pw_cw_cap * sizeof(uint32_t));
    for (size_t k = 0; k < pw_nown; k++)
    {
        pw_cl[pw_own[k].fn] |= pw_own[k].kind == PW_ASKED ? 0 : pw_own[k].bits;
        pw_cw[pw_own[k].fn] |= pw_own[k].kind == PW_FIELD ? 0 : pw_own[k].bits;
    }
    for (size_t f = 0; unknown && f < n && f < nunknown; f++)
    {
        pw_cl[f] |= unknown[f] ? ~0u : 0; // not checked: it may write anything it is given
        pw_cw[f] |= unknown[f] ? ~0u : 0;
    }
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (size_t e = 0; e < pw_nedges; e++)
        {
            const PwEdge *pe = &pw_edges[e];
            if ((pw_cl[pe->to] & pe->param) && (pw_cl[pe->from] | pe->bits) != pw_cl[pe->from])
            {
                pw_cl[pe->from] |= pe->bits;
                changed = 1;
            }
            if (!pe->field && (pw_cw[pe->to] & pe->param) && (pw_cw[pe->from] | pe->bits) != pw_cw[pe->from])
            {
                pw_cw[pe->from] |= pe->bits;
                changed = 1;
            }
        }
        for (size_t e = 0; e < ef_nedges; e++)
        {
            const ErrEdge *ee = &ef_edges[e];
            if ((ee->flags & EE_CALLS) && (pw_cl[ee->to] & PW_GLOBAL) && !(pw_cl[ee->from] & PW_GLOBAL))
            {
                pw_cl[ee->from] |= PW_GLOBAL;
                changed = 1;
            }
        }
    }
}

// The functions the forks and the `if e`s call, and those they call in turn, that no check saw (a file the cache
// skipped): checked now, quietly, for their facts. Those that cannot be are unknown[f].
static uint8_t *pw_check_reached(size_t *nunknown)
{
    uint8_t *unknown = NULL;
    *nunknown = 0;
    for (int round = 0; round < 64; round++)
    {
        size_t n = cx.syms.size + 1; // (checking a body can make symbols: a specialization)
        uint8_t *reach = (uint8_t *)calloc(n, 1);
        unknown = (uint8_t *)realloc(unknown, n);
        if (!reach || !unknown)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        memset(unknown + *nunknown, 0, n - *nunknown);
        *nunknown = n;
        for (size_t k = 0; k < pw_nforks; k++)
        {
            reach[pw_forks[k].callee] = 1;
        }
        for (uint32_t k = 0; k < nerr_matches; k++)
        {
            reach[err_matches[k].callee] = 1;
        }
        for (int changed = 1; changed;)
        {
            changed = 0;
            for (size_t e = 0; e < pw_nedges; e++)
            {
                if (reach[pw_edges[e].from] && !reach[pw_edges[e].to])
                {
                    reach[pw_edges[e].to] = changed = 1;
                }
            }
            for (size_t e = 0; e < ef_nedges; e++)
            {
                if ((ef_edges[e].flags & EE_CALLS) && reach[ef_edges[e].from] && !reach[ef_edges[e].to])
                {
                    reach[ef_edges[e].to] = changed = 1;
                }
            }
        }
        int checked = 0;
        for (SymId f = 1; f < n; f++)
        {
            if (!reach[f] || pw_seen(f) || SYM(f)->kind != SYM_METHOD || unknown[f])
            {
                continue;
            }
            if (SYM(f)->decl && !sema_is_generic(f) && sema_lower_for_comptime(f) && pw_seen(f))
            {
                checked++;
            }
            else
            {
                unknown[f] = 1;
            }
        }
        free(reach);
        if (!checked)
        {
            break;
        }
    }
    return unknown;
}

static const char *pw_param_name(SymId fn, uint32_t bit, int *len)
{
    if (bit == PW_SELF)
    {
        *len = 4;
        return "self";
    }
    const Unit *home = &cx.units[SYM(fn)->unit];
    int i = 0;
    for (NodeId p = fn_params(home, fn); p; p = NEXT(home, p), i++)
    {
        if (pw_bit(i) == bit)
        {
            const Token *t = TOK(home, NODE(home, p)->tok);
            *len = (int)t->len;
            return TSTART(t);
        }
    }
    *len = 1;
    return "?";
}

// Where fn writes through `bit`: its own write, or one of a function it gives it to ("through
// 'g'"). A walk over (function, parameter): only an error needs it.
static void pw_source(SymId fn, uint32_t bit, int whole, char *buf, size_t size)
{
    const uint32_t *writes = whole ? pw_cw : pw_cl; // whole: but for the fields declared mutable
    enum { MAX_STATES = 256 };
    SymId fns[MAX_STATES], first[MAX_STATES];
    uint32_t bits[MAX_STATES];
    int n = 0;
    fns[n] = fn, bits[n] = bit, first[n++] = 0;
    for (int at = 0; at < n; at++)
    {
        for (size_t k = 0; k < pw_nown; k++)
        {
            if (pw_own[k].fn == fns[at] && (pw_own[k].bits & bits[at]) && pw_own[k].kind != (whole ? PW_FIELD : PW_ASKED))
            {
                const Unit *u = &cx.units[pw_own[k].unit];
                const char *base = strrchr(u->path, '/');
                int len;
                const char *name = first[at] ? symbol_name(first[at], &len) : "";
                if (first[at] && (SYM(first[at])->flags & SYM_F_LITERAL)) // (its name is gone with its body)
                {
                    name = "a function literal";
                    len = (int)strlen(name);
                }
                if (first[at])
                {
                    snprintf(buf, size, "through '%.*s', %s:%d", len, name, base ? base + 1 : u->path,
                             line_of(u, pw_own[k].at));
                }
                else
                {
                    snprintf(buf, size, "%s:%d", base ? base + 1 : u->path, line_of(u, pw_own[k].at));
                }
                return;
            }
        }
        for (size_t e = 0; e < pw_nedges + ef_nedges && n < MAX_STATES; e++)
        {
            SymId from = e < pw_nedges ? pw_edges[e].from : ef_edges[e - pw_nedges].from;
            SymId to = e < pw_nedges ? pw_edges[e].to : ef_edges[e - pw_nedges].to;
            uint32_t param = e < pw_nedges ? pw_edges[e].param : PW_GLOBAL;
            int gives = e < pw_nedges ? (pw_edges[e].bits & bits[at]) != 0 && !(whole && pw_edges[e].field)
                                      : bits[at] == PW_GLOBAL && (ef_edges[e - pw_nedges].flags & EE_CALLS);
            if (from != fns[at] || !gives || !(writes[to] & param))
            {
                continue;
            }
            int was = 0;
            for (int k = 0; k < n && !was; k++)
            {
                was = fns[k] == to && bits[k] == param;
            }
            if (!was)
            {
                fns[n] = to, bits[n] = param, first[n++] = first[at] ? first[at] : to;
            }
        }
    }
    snprintf(buf, size, "it was not checked here");
}

static int pw_fork_order(const void *a, const void *b)
{
    const PwFork *x = (const PwFork *)a, *y = (const PwFork *)b;
    if (x->u != y->u)
    {
        return x->u->id < y->u->id ? -1 : 1;
    }
    if (x->at.off != y->at.off)
    {
        return x->at.off < y->at.off ? -1 : 1;
    }
    if (x->param != y->param)
    {
        return x->param < y->param ? -1 : 1;
    }
    return (x->callee > y->callee) - (x->callee < y->callee);
}

// Once every body is checked: no branch of a fork writes what the branches share (study G1). A
// branch is given the fork's value, and the module's variables are everyone's; a device register
// is touched in an order, so a branch touches none.
static void pw_imms_finish(const uint8_t *unknown, size_t nunknown);
void sema_forks_finish(void)
{
    if (!pw_nforks && !pw_nimms && !pw_nrelays)
    {
        return;
    }
    size_t nunknown;
    uint8_t *unknown = pw_check_reached(&nunknown);
    effects_close();
    pw_close(unknown, nunknown);
    if (pw_nforks) // (qsort is not given NULL, even for none)
    {
        qsort(pw_forks, pw_nforks, sizeof(PwFork), pw_fork_order);
    }
    for (size_t k = 0; k < pw_nforks; k++)
    {
        const PwFork *f = &pw_forks[k];
        if (k && pw_fork_order(f, &pw_forks[k - 1]) == 0)
        {
            continue; // a body checked twice (for the compiler too): its fork once
        }
        if (f->callee < nunknown && unknown[f->callee] && cx.units[SYM(f->callee)->unit].errors)
        {
            continue; // its body did not check: that is reported already
        }
        int len;
        const char *name = symbol_name(f->callee, &len);
        char where[300];
        if (f->param && (pw_cl[f->callee] & f->param))
        {
            int pl;
            const char *param = pw_param_name(f->callee, f->param, &pl);
            pw_source(f->callee, f->param, 0, where, sizeof(where));
            diag_tok(f->u, &f->at, "error",
                     "the branches of a fork only read what they share, and '%.*s' writes through '%.*s' "
                     "(its parameter '%.*s', %s): give this branch a copy of its own, or write after the fork",
                     len, name, (int)f->arg.len, TSTART(&f->arg), pl, param, where);
        }
        else if (!f->param && (pw_cl[f->callee] & PW_GLOBAL))
        {
            pw_source(f->callee, PW_GLOBAL, 0, where, sizeof(where));
            diag_tok(f->u, &f->at, "error",
                     "the branches of a fork only read what they share, and '%.*s' writes a module variable "
                     "(%s): write it after the fork",
                     len, name, where);
        }
        else if (!f->param && f->callee < cl_n && (cl_fx[f->callee] & FX_DEVICE))
        {
            sema_effect_reason(f->callee, EFFECT_DEVICE, where, sizeof(where));
            const char *said = "a device register, "; // (what the reason starts with)
            const char *place = strncmp(where, said, strlen(said)) == 0 ? where + strlen(said) : where;
            diag_tok(f->u, &f->at, "error",
                     "a device register is touched in an order, and '%.*s' touches one in a branch of a fork "
                     "(%s): touch it before or after the fork",
                     len, name, place);
        }
        else if (!f->param && f->callee < cl_n && (cl_fx[f->callee] & FX_SYSTEM))
        {
            sema_effect_reason(f->callee, EFFECT_SYSTEM, where, sizeof(where));
            const char *said = "a system call, "; // (what the reason starts with)
            const char *place = strncmp(where, said, strlen(said)) == 0 ? where + strlen(said) : where;
            diag_tok(f->u, &f->at, "error",
                     "a system call is made in an order, and '%.*s' makes one in a branch of a fork (%s): make "
                     "it before or after the fork",
                     len, name, place);
        }
    }
    pw_imms_finish(unknown, nunknown);
    free(unknown);
    pw_nforks = 0;
}

// Each reference to an immutable local given to a function that writes through it is an error.
static int pw_imm_order(const void *a, const void *b)
{
    const PwImm *x = (const PwImm *)a, *y = (const PwImm *)b;
    if (x->u != y->u)
    {
        return x->u->id < y->u->id ? -1 : 1;
    }
    if (x->name.off != y->name.off)
    {
        return x->name.off < y->name.off ? -1 : 1;
    }
    return (x->callee > y->callee) - (x->callee < y->callee);
}

static void pw_imms_finish(const uint8_t *unknown, size_t nunknown)
{
    if (pw_nimms)
    {
        qsort(pw_imms, pw_nimms, sizeof(PwImm), pw_imm_order);
    }
    for (size_t k = 0; k < pw_nimms; k++)
    {
        const PwImm *f = &pw_imms[k];
        int writes = pw_writes_immutable(f->callee, f->param, f->how);
        if ((k && pw_imm_order(f, &pw_imms[k - 1]) == 0) || (!writes && !f->asks) ||
            (f->callee < nunknown && unknown[f->callee] && cx.units[SYM(f->callee)->unit].errors))
        {
            continue; // (a body checked twice: once; one that did not check: reported already)
        }
        int len, pl, nl = (int)f->name.len;
        const char *name = symbol_name(f->callee, &len), *ns = TSTART(&f->name);
        if (SYM(f->callee)->flags & SYM_F_LITERAL)
        {
            name = TSTART(&f->fname);
            len = (int)f->fname.len;
        }
        const char *param = "self";
        pl = 4;
        if (f->pname.len)
        {
            param = TSTART(&f->pname);
            pl = (int)f->pname.len;
        }
        else if (f->param != PW_SELF)
        {
            param = pw_param_name(f->callee, f->param, &pl);
        }
        char where[300];
        if (writes)
        {
            pw_source(f->callee, f->param, f->how != 4 && f->how != 5, where, sizeof(where));
        }
        char fix[200];
        if (f->how == 1 || f->how == 4 || f->how == 5)
        {
            snprintf(fix, sizeof(fix), "declare it type-first, `T %.*s = ...`", nl, ns);
        }
        else
        {
            snprintf(fix, sizeof(fix), "declare it type-first, `T %.*s`%s", nl, ns,
                     f->stage ? " (`vec(u8) xs = {}`)" : "");
        }
        char said[120];
        snprintf(said, sizeof(said), f->how == 1 || f->how == 4 ? "bound with `%.*s := ...`" : "declared `%.*s: T`",
                 nl, ns);
        if (!writes)
        {
            diag_tok(f->u, &f->name, "error",
                     "%s'%.*s' is immutable (%s), and '%.*s' asks for a reference that writes (its parameter '%.*s' is "
                     "type-first, `*T %.*s`): %s, or the parameter name-first, `%.*s: *T`",
                     f->how == 3 ? "parameter " : f->how == 2 ? "local " : f->how == 6 ? "field " : f->how >= 4 ? "module variable " : "", nl, ns,
                     said, len, name, pl, param, pl, param, fix, pl, param);
            continue;
        }
        diag_tok(f->u, &f->name, "error",
                 "%s'%.*s' is immutable (%s), and '%.*s' writes through %s (its parameter '%.*s', %s): %s",
                 f->how == 3 ? "parameter " : f->how == 2 ? "local " : f->how == 6 ? "field " : f->how >= 4 ? "module variable " : "", nl, ns,
                 said, len, name,
                 f->stage ? "the reference the call takes of it" : "the reference", pl, param, where, fix);
    }
    pw_nimms = 0;
}

// After the masks are closed: a relayed reference is an error when the callee may return the parameter
// it was given as, and the result is kept or written through (outer 0) or given to a parameter outer writes.
static void pw_imms_finish_relays(void)
{
    size_t nreported = 0;
    for (size_t k = 0; k < pw_nrelays; k++)
    {
        PwRelay *r = &pw_relays[k];
        int skip = r->outer ? !r->asks && !pw_writes_immutable(r->outer, r->outerp, r->how) : r->field && r->how != 4 && r->how != 5;
        for (int m = 0; m < r->ncond && !skip; m++)
        {
            skip = r->cond[m].fn >= vw_mask_cap || !(vw_mask[r->cond[m].fn] & r->cond[m].param);
        }
        for (size_t m = 0; m < nreported && !skip; m++) // (a body checked twice, a name once)
        {
            skip = pw_relays[m].u == r->u && pw_relays[m].name.off == r->name.off;
        }
        if (skip)
        {
            continue;
        }
        pw_relays[nreported++] = *r; // (the reported ones, first)
        int nl = (int)r->name.len, len;
        const char *ns = TSTART(&r->name), *name = symbol_name(r->cond[r->ncond - 1].fn, &len);
        diag_tok(r->u, &r->name, "error",
                 "'%.*s' is immutable (%s), and '%.*s' may give back the reference it is given: it could be "
                 "kept or written through. Declare it type-first, `T %.*s`",
                 nl, ns, r->how == 1 || r->how == 4 ? "bound with `:=`" : "declared name-first, `x: T`", len, name, nl, ns);
    }
    pw_nrelays = 0;
}

// ---- a view a call gives back, at the end (R69) ---------------------------------------------------

// vw_mask, per function: the parameters its result may view (pw_bit, PW_SELF)

// The stores of each function (R71), closed with the masks: its parameters (pw_bit) kept in what
// others refer to (a pw_bit, or PW_GLOBAL). Merged bits (more than one) hold for each of them.
typedef struct
{
    uint32_t from, to, own, next; // (own: the address itself; next: the function's next one, plus one)
} VwStore;
static VwStore *vw_st;
static size_t vw_nst, vw_st_cap;
static uint32_t *vw_st_head; // per function: its first store, plus one
static size_t vw_st_head_cap;

// Does fn keep what its parameter `from` is given in what its `to` refers to? An unknown function
// may keep anything anywhere.
static int vw_stores_has(SymId fn, uint32_t from, uint32_t to, uint32_t own)
{
    if (vw_mask[fn] == ~0u)
    {
        return 1;
    }
    for (uint32_t k = vw_st_head[fn]; k; k = vw_st[k - 1].next)
    {
        if ((vw_st[k - 1].from & from) && (vw_st[k - 1].to & to) && vw_st[k - 1].own == own)
        {
            return 1;
        }
    }
    return 0;
}

static int vw_holds(uint32_t chain)
{
    for (; chain; chain = vw_links[chain - 1].before)
    {
        const VwCond *k = &vw_links[chain - 1].k;
        if (k->to ? !vw_stores_has(k->fn, k->param, k->to, k->own) : !((k->own ? vw_own : vw_mask)[k->fn] & k->param))
        {
            return 0;
        }
    }
    return 1;
}

static int vw_esc_order(const void *a, const void *b)
{
    const VwEsc *x = (const VwEsc *)a, *y = (const VwEsc *)b;
    if (x->u != y->u)
    {
        return x->u->id < y->u->id ? -1 : 1;
    }
    if (x->at.off != y->at.off)
    {
        return x->at.off < y->at.off ? -1 : 1;
    }
    if (x->arr.off != y->arr.off)
    {
        return x->arr.off < y->arr.off ? -1 : 1;
    }
    return (x->kind > y->kind) - (x->kind < y->kind); // (an array's message before a local's)
}

// Two notes of one place about one local: said once.
static int vw_esc_same(const VwEsc *a, const VwEsc *b)
{
    return a->u == b->u && a->at.off == b->at.off && a->arr.off == b->arr.off;
}

// A fact adds its bits to its function's mask when its calls all view what they are given: the
// function is queued, to look again at the facts that have a call of it.
static void vw_apply(const VwFact *f, SymId *queue, size_t *tail)
{
    if (f->to)
    {
        if (vw_mask[f->fn] != ~0u && !vw_stores_has(f->fn, f->bit, f->to, f->own) && vw_holds(f->calls))
        {
            vw_st = (VwStore *)grow(vw_st, &vw_st_cap, vw_nst + 1, sizeof(VwStore));
            vw_st[vw_nst] = (VwStore){f->bit, f->to, f->own, vw_st_head[f->fn]};
            vw_st_head[f->fn] = (uint32_t)++vw_nst;
            queue[(*tail)++] = f->fn;
        }
        return;
    }
    uint32_t *mask = f->own ? vw_own : vw_mask;
    if ((mask[f->fn] & f->bit) != f->bit && vw_holds(f->calls))
    {
        mask[f->fn] |= f->bit;
        queue[(*tail)++] = f->fn;
    }
}

// The functions the noted views' calls reach, through the facts too, that no check saw (a file the
// cache skipped): checked now, quietly, for their facts. Each round checks a function no round
// tried before, and the symbols grow only by specializations, whose nesting is bounded
// (SPEC_DEPTH_MAX): the rounds end. What was not seen still is unknown[f].
static uint8_t *vw_check_reached(size_t *nunknown)
{
    size_t n = 0;
    uint8_t *tried = NULL, *reach = NULL;
    for (int checked = 1; checked;)
    {
        size_t was = n;
        n = cx.syms.size + 1; // (checking a body can make symbols: a specialization)
        tried = (uint8_t *)realloc(tried, n);
        reach = (uint8_t *)realloc(reach, n);
        if (!tried || !reach)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        memset(tried + was, 0, n - was);
        memset(reach, 0, n);
        // the facts by function (counted, then placed), and a worklist: each function once, its facts' calls after it
        uint32_t *first = (uint32_t *)calloc(n + 1, sizeof(uint32_t));
        uint32_t *by = (uint32_t *)malloc((vw_nfacts + 1) * sizeof(uint32_t));
        SymId *todo = (SymId *)malloc((n + 1) * sizeof(SymId));
        if (!first || !by || !todo)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        for (size_t k = 0; k < vw_nfacts; k++)
        {
            first[vw_facts[k].fn + 1]++;
        }
        for (size_t f = 0; f < n; f++)
        {
            first[f + 1] += first[f];
        }
        for (size_t k = 0; k < vw_nfacts; k++)
        {
            by[first[vw_facts[k].fn]++] = (uint32_t)k;
        }
        for (size_t f = n; f > 0; f--)
        {
            first[f] = first[f - 1]; // (placed: each start is where the last one ended)
        }
        first[0] = 0;
        size_t head = 0, tail = 0;
        for (size_t k = 0; k < vw_nesc; k++)
        {
            for (uint32_t l = vw_esc[k].calls; l; l = vw_links[l - 1].before)
            {
                SymId g = vw_links[l - 1].k.fn;
                if (!reach[g])
                {
                    reach[g] = 1;
                    todo[tail++] = g;
                }
            }
        }
        while (head < tail)
        {
            SymId f = todo[head++];
            for (uint32_t r = first[f]; r < first[f + 1]; r++)
            {
                for (uint32_t l = vw_facts[by[r]].calls; l; l = vw_links[l - 1].before)
                {
                    SymId g = vw_links[l - 1].k.fn;
                    if (!reach[g])
                    {
                        reach[g] = 1;
                        todo[tail++] = g;
                    }
                }
            }
        }
        free(first);
        free(by);
        free(todo);
        checked = 0;
        for (SymId f = 1; f < n; f++)
        {
            if (reach[f] && !tried[f] && !pw_seen(f) && SYM(f)->kind == SYM_METHOD && SYM(f)->decl &&
                !sema_is_generic(f))
            {
                tried[f] = 1;
                sema_lower_for_comptime(f);
                checked = 1;
            }
        }
    }
    for (SymId f = 1; f < n; f++)
    {
        reach[f] = reach[f] && !pw_seen(f); // (what is reached and was not seen: unknown)
    }
    free(tried);
    *nunknown = n;
    return reach;
}

// The masks, closed over the facts by a worklist (a recursion's result views what it gives
// itself); the facts are found by the functions their calls are of (counted, then placed). An
// unknown function's result may view any parameter.
static void vw_close(const uint8_t *unknown, size_t nunknown)
{
    size_t n = cx.syms.size + 1;
    vw_mask = (uint32_t *)grow(vw_mask, &vw_mask_cap, n, sizeof(uint32_t));
    memset(vw_mask, 0, n * sizeof(uint32_t));
    vw_own = (uint32_t *)grow(vw_own, &vw_own_cap, n, sizeof(uint32_t));
    memset(vw_own, 0, n * sizeof(uint32_t));
    vw_st_head = (uint32_t *)grow(vw_st_head, &vw_st_head_cap, n, sizeof(uint32_t));
    memset(vw_st_head, 0, n * sizeof(uint32_t));
    vw_nst = 0;
    for (size_t f = 0; f < n && f < nunknown; f++)
    {
        vw_mask[f] = vw_own[f] = unknown[f] ? ~0u : 0;
    }
    uint32_t *first = (uint32_t *)calloc(n + 1, sizeof(uint32_t)), nrefs = 0;
    for (size_t k = 0; k < vw_nfacts; k++)
    {
        for (uint32_t l = vw_facts[k].calls; l; l = vw_links[l - 1].before)
        {
            first[vw_links[l - 1].k.fn + 1]++;
            nrefs++;
        }
    }
    uint32_t *refs = (uint32_t *)malloc((nrefs + 1) * sizeof(uint32_t));
    uint32_t *fill = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
    SymId *queue = (SymId *)malloc((vw_nfacts + 1) * sizeof(SymId)); // (a fact adds its bits once)
    if (!first || !refs || !fill || !queue)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t f = 0; f < n; f++)
    {
        first[f + 1] += first[f];
    }
    memcpy(fill, first, (n + 1) * sizeof(uint32_t));
    for (size_t k = 0; k < vw_nfacts; k++)
    {
        for (uint32_t l = vw_facts[k].calls; l; l = vw_links[l - 1].before)
        {
            refs[fill[vw_links[l - 1].k.fn]++] = (uint32_t)k;
        }
    }
    size_t head = 0, tail = 0;
    for (size_t k = 0; k < vw_nfacts; k++)
    {
        vw_apply(&vw_facts[k], queue, &tail);
    }
    while (head < tail)
    {
        SymId g = queue[head++];
        for (uint32_t r = first[g]; r < first[g + 1]; r++)
        {
            vw_apply(&vw_facts[refs[r]], queue, &tail);
        }
    }
    free(first);
    free(refs);
    free(fill);
    free(queue);
}

// A function as a message names it: 'name', or "the function literal" for one that has no name.
static void vw_fn_text(SymId fn, char *out, size_t cap)
{
    int len;
    const char *name = symbol_name(fn, &len);
    if (len)
    {
        snprintf(out, cap, "'%.*s'", len, name);
    }
    else
    {
        snprintf(out, cap, "the function literal");
    }
}

// The error for a view given to a call that keeps it in what outlives the view's memory.
static void vw_report_store(const VwEsc *e, const char *chain)
{
    char via[460] = "", head[160], keeps[200], what[160];
    if (chain)
    {
        snprintf(via, sizeof(via), " (%s)", chain);
    }
    int pl, ql;
    char callee[120];
    vw_fn_text(e->sfn, callee, sizeof(callee));
    const char *param = pw_param_name(e->sfn, e->sparam, &pl);
    const char *place = pw_param_name(e->sfn, e->sto, &ql);
    if (e->named)
    {
        snprintf(head, sizeof(head), "'%.*s'", (int)e->name.len, TSTART(&e->name));
    }
    else if (e->has_place)
    {
        snprintf(head, sizeof(head), "the result of '%.*s'", (int)e->at.len, TSTART(&e->at));
    }
    else
    {
        snprintf(head, sizeof(head), strncmp(e->text, "this ", 5) ? "'%s'" : "%s", e->text);
    }
    snprintf(keeps, sizeof(keeps), e->sto == PW_GLOBAL ? "in a module's variable"
                                   : e->sto == PW_SELF ? "in 'self'"
                                                       : "in what its parameter '%.*s' refers to",
             ql, place);
    const char *a = TSTART(&e->arr);
    int al = (int)e->arr.len;
    snprintf(what, sizeof(what), "%s",
             e->kind == DIES_LOCAL    ? "an array local to this function"
             : e->kind == DIES_COPY   ? "a type-first parameter, the function's own copy of the caller's array"
             : e->kind == DIES_GIVEN  ? "an array whose length is known when it runs"
             : e->kind == DIES_PLACE  ? "a local of this function"
                                      : "a struct of this function's (a local, or a parameter given by value) "
                                        "that holds the array");
    int itself = e->named && e->name.len == e->arr.len && !memcmp(TSTART(&e->name), a, e->arr.len);
    char verb[40];
    snprintf(verb, sizeof(verb), itself ? "is" : "views '%.*s',", al, a);
    diag_tok(e->u, &e->at, "error",
             "%s %s %s%s: its memory ends when the function returns, but %s keeps its parameter "
             "'%.*s' %s, which outlives it. Give %s something declared after '%.*s' (it ends with it), or "
             "memory that lives on (a copy, std's vec)",
             head, verb, what, via, callee, pl, param, keeps, callee, al, a);
}

// The error for a reference to a local kept past the local (`return &h`, `p := pick(0, &h)`).
static void vw_report_place(const VwEsc *e, const VwCond *calls, int ncalls)
{
    char head[200], via[200] = "", callee[120];
    const char *a = TSTART(&e->arr);
    int al = (int)e->arr.len;
    if (e->named && e->name.len == e->arr.len && !memcmp(TSTART(&e->name), a, e->arr.len))
    {
        snprintf(head, sizeof(head), "'%.*s' holds a reference to itself", al, a);
    }
    else if (e->named)
    {
        snprintf(head, sizeof(head), "'%.*s' holds a reference to '%.*s'", (int)e->name.len, TSTART(&e->name), al, a);
    }
    else if (ncalls)
    {
        snprintf(head, sizeof(head), "the result of '%.*s' may hold a reference to '%.*s'", (int)e->at.len,
                 TSTART(&e->at), al, a);
    }
    else
    {
        snprintf(head, sizeof(head), e->own ? "this is a reference to '%.*s'" : "this may be a reference to '%.*s'", al, a);
    }
    if (ncalls)
    {
        const VwCond *k = &calls[0];
        int pl;
        const char *param = pw_param_name(k->fn, k->param, &pl);
        vw_fn_text(k->fn, callee, sizeof(callee));
        if (k->param == PW_SELF)
        {
            snprintf(via, sizeof(via), " (%s %s its 'self')", callee, k->to ? "keeps" : "may give back");
        }
        else
        {
            snprintf(via, sizeof(via), " (%s %s its parameter '%.*s')", callee, k->to ? "keeps" : "may give back", pl,
                     param);
        }
    }
    if (e->has_place)
    {
        const char *p = TSTART(&e->place);
        int pl = (int)e->place.len;
        diag_tok(e->u, &e->at, "error",
                 "%s%s: '%.*s' ends with its block, before '%.*s' does, so the reference is not kept in '%.*s'. "
                 "Declare '%.*s' before '%.*s', or keep the value",
                 head, via, al, a, pl, p, pl, p, al, a, pl, p);
        return;
    }
    diag_tok(e->u, &e->at, "error",
             "%s, a local of this function%s: it ends when the function returns, so the reference is not kept in "
             "%s. Give the value itself, or refer to something that outlives the call (a parameter `p: *T`)",
             head, via, e->where);
}

// The error for a view kept past its memory through the calls of e.
static void vw_report(const VwEsc *e)
{
    VwCond calls[VW_MAXC];
    int ncalls = vw_chain_calls(e->calls, calls);
    if (e->kind == DIES_PLACE && !e->store)
    {
        vw_report_place(e, calls, ncalls);
        return;
    }
    // what each call gives back: "'first' returns a view of its parameter 'xs'", innermost first
    char chain[400];
    snprintf(chain, sizeof(chain), e->called ? "the calls here may give back a view of it"
                                            : "read through a reference to what holds it");
    int used = 0, shown = 0;
    for (int i = 0; i < ncalls && used < (int)sizeof(chain) - 1; i++)
    {
        if (calls[i].to && e->store)
        {
            continue; // (the call that keeps it: said apart)
        }
        int pl, ql;
        char name[120];
        vw_fn_text(calls[i].fn, name, sizeof(name));
        const char *param = pw_param_name(calls[i].fn, calls[i].param, &pl);
        char which[120];
        if (calls[i].to) // a call that keeps what it is given in what another refers to
        {
            const char *place = pw_param_name(calls[i].fn, calls[i].to, &ql);
            snprintf(which, sizeof(which), calls[i].to == PW_GLOBAL ? "a module's variable"
                                           : calls[i].to == PW_SELF ? "'self'"
                                                                      : "what its parameter '%.*s' refers to",
                     ql, place);
            int w = snprintf(chain + used, sizeof(chain) - (size_t)used,
                             shown++ ? ", and %s keeps its parameter '%.*s' in %s"
                                     : "%s keeps its parameter '%.*s' in %s",
                             name, pl, param, which);
            used += w > 0 ? w : 0;
            continue;
        }
        snprintf(which, sizeof(which), calls[i].param == PW_SELF ? "'self'" : "its parameter '%.*s'", pl, param);
        int w = snprintf(chain + used, sizeof(chain) - (size_t)used,
                         shown++ ? ", and %s of %s" : "%s returns a view of %s", name, which);
        used += w > 0 ? w : 0;
    }
    if (e->store)
    {
        vw_report_store(e, shown ? chain : NULL);
        return;
    }
    // the outermost call: named where the view is (its function's name), else the last one followed
    int ol = 8;
    const char *outer = !e->named ? TSTART(&e->at) : ncalls ? symbol_name(calls[ncalls - 1].fn, &ol) : "the call";
    ol = !e->named ? (int)e->at.len : ol;
    char head[200], callee[160];
    snprintf(callee, sizeof(callee), !e->named || ncalls ? "'%.*s'" : "%.*s", ol, outer);
    int stored = ncalls && calls[ncalls - 1].to; // it is in what a call kept it in
    if (e->named)
    {
        snprintf(head, sizeof(head), "'%.*s'", (int)e->name.len, TSTART(&e->name));
    }
    else if (stored || !e->called)
    {
        snprintf(head, sizeof(head), "this value");
    }
    else
    {
        snprintf(head, sizeof(head), "the result of %s", callee);
    }
    const char *a = TSTART(&e->arr);
    int al = (int)e->arr.len;
    if (e->has_place)
    {
        const char *p = TSTART(&e->place);
        int pl = (int)e->place.len;
        diag_tok(e->u, &e->at, "error",
                 "%s views '%.*s' (%s): its memory ends with its block, before '%.*s' does, so it is not "
                 "kept in '%.*s'. Declare '%.*s' before '%.*s', or keep a copy",
                 head, al, a, chain, pl, p, pl, p, al, a, pl, p);
        return;
    }
    if (e->kind == DIES_GIVEN)
    {
        diag_tok(e->u, &e->at, "error",
                 "%s views '%.*s', an array whose length is known when it runs (%s): its memory is given back "
                 "when the function returns, so it is not kept in %s. Copy its elements into memory that "
                 "lives on (std's vec)",
                 head, al, a, chain, e->where);
        return;
    }
    const char *what = e->kind == DIES_LOCAL ? "an array local to this function"
                       : e->kind == DIES_COPY ? "a type-first parameter, the function's own copy of the caller's array"
                                              : "a struct of this function's (a local, or a parameter given by value) "
                                                "that holds the array";
    char fix[300];
    if (stored)
    {
        snprintf(fix, sizeof(fix), "Keep a copy of the array, or give the call something that ends with '%.*s' "
                 "(declared after it) to keep it in", al, a);
    }
    else if (e->kind == DIES_LOCAL)
    {
        snprintf(fix, sizeof(fix), "Keep a copy of what %s returns, or give it memory that outlives the "
                 "call (a parameter `p: *[N]T`, a module's array, std's vec)", callee);
    }
    else if (e->kind == DIES_COPY)
    {
        snprintf(fix, sizeof(fix), "Take '%.*s' in place (`%.*s: [N]T`) or by reference (`%.*s: *[N]T`) to "
                 "give %s the caller's array", al, a, al, a, al, a, callee);
    }
    else
    {
        snprintf(fix, sizeof(fix), "Keep a copy of what %s returns, or give it a struct that outlives "
                 "the call (a parameter `%.*s: *T`)", callee, al, a);
    }
    diag_tok(e->u, &e->at, "error",
             "%s views '%.*s', %s (%s): its memory ends when the function returns, so it is not kept in %s. %s",
             head, al, a, what, chain, e->where, fix);
}

// Once every body is checked: the masks closed over the calls, and each view kept past its memory
// through calls that all give back a view of what they are given is an error (once per place and
// array, among those that hold: one that does not hold hides none that does).
void sema_views_finish(void)
{
    if (vw_nesc || pw_nrelays)
    {
        size_t nunknown;
        uint8_t *unknown = vw_check_reached(&nunknown);
        vw_close(unknown, nunknown);
        free(unknown);
        pw_imms_finish_relays();
        if (vw_nesc) // (qsort is not given NULL, even for none)
        {
            qsort(vw_esc, vw_nesc, sizeof(VwEsc), vw_esc_order);
        }
        const VwEsc *last = NULL;
        for (size_t k = 0; k < vw_nesc; k++)
        {
            const VwEsc *e = &vw_esc[k];
            if (vw_holds(e->calls) && !(last && vw_esc_same(e, last)))
            {
                vw_report(e);
                last = e;
            }
        }
    }
    vw_nesc = 0;
    vw_nfacts = 0;
    vw_ncaps = 0;
    vw_nst = 0;
    if (vw_nlinks) // (the chains are those lists')
    {
        vw_nlinks = 0;
        memset(vw_link_index, 0, vw_link_index_cap * sizeof(uint32_t));
    }
}

// The kind of a function, as `--sig` prints it: "both", "run time  (prints, at util.modal:8)",
// "compile time  (declared in mod.modal)", or "" when its body was not checked here.
const char *sema_fn_kind(SymId fn, char *buf, size_t size)
{
    const Symbol *s = SYM(fn);
    if (s->kind != SYM_METHOD)
    {
        return "";
    }
    if (cx.units[s->unit].is_manifest)
    {
        return "compile time  (declared in mod.modal)";
    }
    effects_close();
    if (fn >= cl_n || !(ef_flags[fn] & EF_SEEN))
    {
        return "";
    }
    uint8_t k = cl_fx[fn] & FX_KIND;
    if (!k)
    {
        return "both";
    }
    // The reason given: output first, then a device, then a system call, then a variable.
    int fx = k & FX_OUTPUT ? FX_OUTPUT : k & FX_DEVICE ? FX_DEVICE : k & FX_SYSTEM ? FX_SYSTEM : FX_MUTABLE;
    char why[300];
    sema_effect_reason(fn, fx, why, sizeof(why));
    snprintf(buf, size, "run time  (%s)", why);
    return buf;
}

// The calls from a function outside `domain` into one of its functions, from position *at in the
// calls on: 1 with the next one, 0 when there are no more. (The same call can come more than
// once: a body checked again for the compiler notes its calls again.)
int sema_call_into(uint32_t domain, size_t *at, SymId *caller, SymId *callee)
{
    for (; *at < ef_nedges; (*at)++)
    {
        SymId f = ef_edges[*at].from, g = ef_edges[*at].to;
        if (cx.units[SYM(g)->unit].domain == domain && cx.units[SYM(f)->unit].domain != domain &&
            SYM(g)->kind == SYM_METHOD)
        {
            *caller = f;
            *callee = g;
            (*at)++;
            return 1;
        }
    }
    return 0;
}

// What print shows for a function value (std.md §13): its name and its signature as made,
// `function loop(type, u64): u64`. The name is in the binary only because the program printed it.
size_t sema_fn_text(Unit *u, SymId fn, char *buf, size_t cap)
{
    (void)u;
    Unit *home = &cx.units[SYM(fn)->unit];
    int len;
    const char *name = symbol_name(fn, &len);
    size_t n = 0;
#define ADD(...)                                                                                   \
    do                                                                                             \
    {                                                                                              \
        int k_ = snprintf(buf + n, n < cap ? cap - n : 0, __VA_ARGS__);                            \
        n += k_ > 0 ? (size_t)k_ : 0;                                                              \
    } while (0)
    char t[128];
    ADD("function ");
    if (sema_is_generic(fn)) // not made yet: as declared, `T loop(T: type, n: T)`
    {
        char sig[256];
        ADD("%s", ast.sig_str(home, SYM(fn)->decl, sig, sizeof(sig)));
#undef ADD
        return n < cap ? n : cap ? cap - 1 : 0;
    }
#define ADD(...)                                                                                   \
    do                                                                                             \
    {                                                                                              \
        int k_ = snprintf(buf + n, n < cap ? cap - n : 0, __VA_ARGS__);                            \
        n += k_ > 0 ? (size_t)k_ : 0;                                                              \
    } while (0)
    if (SYM(fn)->owner)
    {
        int ol;
        const char *on = symbol_name(SYM(fn)->owner, &ol);
        ADD("%.*s.", ol, on);
    }
    ADD("%.*s(", len, name);
    int first = 1;
    for (NodeId p = sema_fn_params(home, fn); p; p = NEXT(home, p))
    {
        ADD("%s%s", first ? "" : ", ", type_str(sema_param_type(home, fn, p), t, sizeof(t)));
        first = 0;
    }
    ADD(")");
    TypeId ret = sema_fn_ret(home, fn);
    if (ret != T_VOID)
    {
        ADD(": %s", type_str(ret, t, sizeof(t)));
    }
#undef ADD
    return n < cap ? n : cap ? cap - 1 : 0;
}

// ---- cards: the facts of checked bodies, kept by the cache (study §5.3, R106) --------------------
//
// A file the cache skips has no body checked, so nothing is known of what its functions do: what they
// can raise, print or allocate, whom they call, what they write through their parameters and what
// their results view. Those facts are asked about at the end, when an `if e` is held to the errors
// of a call, a fork to what its branches write, and a domain to its limit. A card is a body's own
// facts (never its callees': the closure over the calls is made again in every run), kept with its
// file's entry and put back when the file is skipped and something will ask.
//
// A card is a sequence of words. Functions and errors are named by their declarations; a
// specialization, which a skipped file does not make, by its declaration and bindings; and what has
// no name that outlives the run (a literal, a specialization for one) by its place in the cards.
// The last two are put back as symbols that only carry facts. A place in the text is kept as a
// distance from the declaration: a comment above it moves both. What cannot be named refuses the
// file's cards as a whole, and the file is checked where they are needed.
enum
{
    CARD_DECL, // a declaration: its file, node and kind
    CARD_SPEC, // a specialization: its file, its generic's node, and the hash of both and its bindings
    CARD_OWN,  // a literal, or a specialization made for one: its file and the declaration it is in
    CARD_REF_WORDS = 8,
    CARD_HEAD_WORDS = 3,
};
#define CARD_NONE UINT32_MAX

// The bodies checked in this run, outside the compiler's own evaluation, in order.
typedef struct
{
    SymId fn, base; // base: the declaration its text is in (itself; for a literal, the function's)
    uint32_t maker; // the file being checked when it was
} CardFn;
static CardFn *card_fns;
static size_t card_nfns, card_fns_cap;

static void card_note(SymId fn, SymId owner, int literal)
{
    card_fns = (CardFn *)grow(card_fns, &card_fns_cap, card_nfns + 1, sizeof(CardFn));
    CacheRef r;
    SymId base = literal && !cache_ref_of(fn, &r) ? owner : fn;
    card_fns[card_nfns++] = (CardFn){fn, base, cache_maker()};
}

// Is there something to hold to the facts, once every body is checked (but for the limits)?
int sema_facts_asked(void)
{
    return nerr_matches || pw_nforks || pw_nimms || pw_nrelays || vw_nesc;
}

// The rows of one table by function, in the order noted: the first of each, and the next of each row.
typedef struct
{
    uint32_t *first, *next; // plus one; 0: none
} CardRows;

static CardRows card_rows(const void *rows, size_t n, size_t size)
{
    CardRows r = {(uint32_t *)calloc(cx.syms.size + 1, sizeof(uint32_t)),
                  (uint32_t *)malloc((n + 1) * sizeof(uint32_t))};
    if (!r.first || !r.next)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t k = n; k-- > 0;)
    {
        SymId fn; // (the first field of every one of them)
        memcpy(&fn, (const uint8_t *)rows + k * size, sizeof(fn));
        r.next[k] = r.first[fn];
        r.first[fn] = (uint32_t)k + 1;
    }
    return r;
}

static void card_rows_free(CardRows *r)
{
    free(r->first);
    free(r->next);
}

typedef struct
{
    uint32_t *w;
    size_t n, cap;
} Words;

static void word(Words *o, uint32_t v)
{
    o->w = (uint32_t *)grow(o->w, &o->cap, o->n + 1, sizeof(uint32_t));
    o->w[o->n++] = v;
}

static void word2(Words *o, uint64_t v)
{
    word(o, (uint32_t)v);
    word(o, (uint32_t)(v >> 32));
}

// The cards being made: the names used, the cards, and the functions they are of.
static struct
{
    Words refs, body;
    uint32_t *ref_of;  // per symbol: its reference, plus one
    size_t ref_cap;
    uint32_t *row_of;  // per symbol: its row in card_fns, plus one
    SymId *named;      // the symbols with a reference (ref_of is emptied through it)
    size_t nnamed, named_cap;
    SymId *todo;       // the functions whose cards are made
    size_t ntodo, todo_cap;
    uint8_t *taken;    // per symbol: it is in todo
    int refused;
} cards;

static void card_want(SymId fn)
{
    if (!cards.taken[fn])
    {
        cards.taken[fn] = 1;
        cards.todo = (SymId *)grow(cards.todo, &cards.todo_cap, cards.ntodo + 1, sizeof(SymId));
        cards.todo[cards.ntodo++] = fn;
    }
}

// The reference to s. A specialization or a literal has its card here too, whichever file made it: the
// one that did may not be there, or make it, in the run that reads this.
static uint32_t card_ref(SymId s)
{
    if (!s)
    {
        return CARD_NONE;
    }
    if (cards.ref_of[s])
    {
        return cards.ref_of[s] - 1;
    }
    const Symbol *y = SYM(s);
    CacheRef r;
    int named = cache_ref_of(s, &r) && r.kind == CREF_DECL;
    int spec = (y->flags & SYM_F_SPEC) != 0, kind = spec ? CARD_SPEC : CARD_DECL;
    SymId base = spec ? sema_fn_origin(s) : s;
    if (!named)
    {
        uint32_t row = cards.row_of ? cards.row_of[s] : 0;
        kind = CARD_OWN;
        base = row ? sema_fn_origin(card_fns[row - 1].base) : 0;
        if (!(spec || (y->flags & SYM_F_LITERAL)) || !base || !cache_ref_of(base, &r))
        {
            cards.refused = 1; // no name, or a body that was not checked here
            return CARD_NONE;
        }
    }
    uint8_t flags = y->flags & (SYM_F_LITERAL | SYM_F_MUT);
    word(&cards.refs, (uint32_t)kind);
    word(&cards.refs, y->kind);
    word(&cards.refs, flags);
    // (a named literal's node moves with the order the bodies are read in, and its name does without it)
    word(&cards.refs, named && (y->flags & SYM_F_LITERAL) ? 0 : SYM(base)->decl);
    word2(&cards.refs, r.path);
    word2(&cards.refs, r.id);
    cards.named = (SymId *)grow(cards.named, &cards.named_cap, cards.nnamed + 1, sizeof(SymId));
    cards.named[cards.nnamed++] = s;
    cards.ref_of[s] = (uint32_t)cards.nnamed;
    if (kind != CARD_DECL && cards.taken && pw_seen(s))
    {
        card_want(s);
    }
    return (uint32_t)cards.nnamed - 1;
}

static uint32_t decl_start(SymId base)
{
    const Unit *u = &cx.units[SYM(base)->unit];
    return (uint32_t)(TSTART(TOK(u, NODE(u, SYM(base)->decl)->tok)) - u->src);
}

// A place in a body of `base`'s text, as a distance from its declaration (modulo 2^32).
static uint32_t card_place(uint32_t unit, uint32_t at, SymId base)
{
    cards.refused |= unit != SYM(base)->unit;
    return at - decl_start(base);
}

// Where the rows of the body whose card is made start (with no rows by function).
static CardMark card_mark;

// The next row of fn in table t after row k (0: the first), plus one; 0: no more.
static uint32_t card_row(const CardRows *rows, int t, SymId fn, uint32_t k)
{
    if (rows)
    {
        return k ? rows[t].next[k - 1] : rows[t].first[fn];
    }
    size_t n = t == CR_EDGES   ? ef_nedges
               : t == CR_IDS   ? ef_nids
               : t == CR_WHERE ? fx_nwhere
               : t == CR_OWN   ? pw_nown
               : t == CR_GIVES ? pw_nedges
                               : vw_nfacts;
    for (size_t i = k ? k : card_mark.from[t]; i < n; i++)
    {
        SymId of = t == CR_EDGES   ? ef_edges[i].from
                   : t == CR_IDS   ? ef_ids[i].fn
                   : t == CR_WHERE ? fx_where[i].fn
                   : t == CR_OWN   ? pw_own[i].fn
                   : t == CR_GIVES ? pw_edges[i].from
                                   : vw_facts[i].fn;
        if (of == fn)
        {
            return (uint32_t)i + 1;
        }
    }
    return 0;
}

// fn's card: its facts in the rows by function, or (rows NULL) in those noted since card_mark.
static void card_of(SymId fn, const CardRows *rows)
{
    Words *o = &cards.body;
    uint32_t row = cards.row_of ? cards.row_of[fn] : 0;
    SymId owner = opt.code_cache ? sema_literal_owner(fn) : 0; // (a literal's places are its function's)
    SymId base = row ? card_fns[row - 1].base : sema_fn_origin(owner ? owner : fn);
    if (!base || !SYM(base)->decl)
    {
        cards.refused = 1;
        return;
    }
    word(o, card_ref(fn));
    size_t length = o->n;
    word(o, 0);
    word(o, (uint32_t)ef_panics[fn] | (uint32_t)ef_flags[fn] << 8 | (uint32_t)ef_fx[fn] << 16 |
                (uint32_t)(SYM(fn)->flags & (owner ? SYM_F_LOOPS | SYM_F_CAPTURES : SYM_F_LOOPS)) << 24);
    size_t counts = o->n;
    for (int t = 0; t < CR_TABLES; t++)
    {
        word(o, 0);
    }
#define EACH(t, k) for (uint32_t k = card_row(rows, t, fn, 0); k && ++o->w[counts + (t)]; k = card_row(rows, t, fn, k))
    EACH(CR_EDGES, k)
    {
        word(o, card_ref(ef_edges[k - 1].to));
        word(o, ef_edges[k - 1].flags);
    }
    EACH(CR_IDS, k)
    {
        uint64_t id = ef_ids[k - 1].id;
        word(o, id >= ERROR_FIRST);
        word(o, id >= ERROR_FIRST ? card_ref((SymId)(id - ERROR_FIRST)) : (uint32_t)id);
    }
    EACH(CR_WHERE, k)
    {
        word(o, card_place(fx_where[k - 1].unit, fx_where[k - 1].at, base));
        word(o, fx_where[k - 1].fx);
    }
    EACH(CR_OWN, k)
    {
        word(o, pw_own[k - 1].bits);
        word(o, card_place(pw_own[k - 1].unit, pw_own[k - 1].at, base));
        word(o, pw_own[k - 1].kind);
    }
    EACH(CR_GIVES, k)
    {
        word(o, card_ref(pw_edges[k - 1].to));
        word(o, pw_edges[k - 1].bits);
        word(o, pw_edges[k - 1].param);
        word(o, card_place(pw_edges[k - 1].unit, pw_edges[k - 1].at, base));
        word(o, (uint32_t)pw_edges[k - 1].field);
    }
    EACH(CR_VIEWS, k)
    {
        const VwFact *f = &vw_facts[k - 1];
        VwCond calls[VW_MAXC];
        int n = vw_chain_calls(f->calls, calls);
        word(o, f->bit);
        word(o, f->to);
        word(o, f->own);
        word(o, (uint32_t)n);
        for (int i = 0; i < n; i++)
        {
            word(o, card_ref(calls[i].fn));
            word(o, calls[i].param);
            word(o, calls[i].to);
            word(o, calls[i].own);
        }
    }
#undef EACH
    o->w[length] = (uint32_t)(o->n - length - 1);
}

static void *card_table(size_t size)
{
    void *p = calloc(cx.syms.size + 1, size);
    if (!p)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    return p;
}

// Every body is checked: the cards of each file recorded as checked in this run go to its entry.
// (A file with no body has none of them: that is kept too, so it is known.)
void sema_cards_keep(void)
{
    CardRows rows[CR_TABLES] = {
        [CR_EDGES] = card_rows(ef_edges, ef_nedges, sizeof(ErrEdge)),
        [CR_IDS] = card_rows(ef_ids, ef_nids, sizeof(ErrId)),
        [CR_WHERE] = card_rows(fx_where, fx_nwhere, sizeof(FxWhere)),
        [CR_OWN] = card_rows(pw_own, pw_nown, sizeof(PwOwn)),
        [CR_GIVES] = card_rows(pw_edges, pw_nedges, sizeof(PwEdge)),
        [CR_VIEWS] = card_rows(vw_facts, vw_nfacts, sizeof(VwFact)),
    };
    free(cards.ref_of);
    cards.ref_of = (uint32_t *)card_table(sizeof(uint32_t));
    cards.ref_cap = cx.syms.size + 1;
    cards.row_of = (uint32_t *)card_table(sizeof(uint32_t));
    cards.taken = (uint8_t *)card_table(1);
    for (size_t k = 0; k < card_nfns; k++)
    {
        cards.row_of[card_fns[k].fn] = (uint32_t)k + 1;
    }
    uint32_t *first = (uint32_t *)calloc((size_t)cx.nunits + 1, sizeof(uint32_t)); // the bodies by maker
    uint32_t *next = (uint32_t *)malloc((card_nfns + 1) * sizeof(uint32_t));
    if (!first || !next)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t k = card_nfns; k-- > 0;)
    {
        uint32_t m = card_fns[k].maker < cx.nunits ? card_fns[k].maker : cx.nunits;
        next[k] = first[m];
        first[m] = (uint32_t)k + 1;
    }
    for (uint32_t m = 0; m < cx.nunits; m++)
    {
        if (!cache_cards_wanted(&cx.units[m]))
        {
            continue;
        }
        cards.refs.n = cards.body.n = cards.nnamed = cards.ntodo = 0;
        cards.refused = 0;
        for (uint32_t k = first[m]; k; k = next[k - 1])
        {
            card_want(card_fns[k - 1].fn);
        }
        for (size_t k = 0; k < cards.ntodo && !cards.refused; k++)
        {
            card_of(cards.todo[k], rows);
        }
        if (!cards.refused)
        {
            uint32_t head[CARD_HEAD_WORDS] = {(uint32_t)cards.nnamed, (uint32_t)cards.ntodo, (uint32_t)cards.body.n};
            cache_cards_put(&cx.units[m], head, sizeof(head), cards.refs.w, cards.refs.n * sizeof(uint32_t),
                            cards.body.w, cards.body.n * sizeof(uint32_t));
        }
        for (size_t k = 0; k < cards.nnamed; k++)
        {
            cards.ref_of[cards.named[k]] = 0;
        }
        for (size_t k = 0; k < cards.ntodo; k++)
        {
            cards.taken[cards.todo[k]] = 0;
        }
    }
    for (int t = 0; t < CR_TABLES; t++)
    {
        card_rows_free(&rows[t]);
    }
    free(first);
    free(next);
    free(cards.row_of);
    free(cards.taken);
    cards.row_of = NULL;
    cards.taken = NULL;
}

// The symbols put back for specializations, by their hash: one for every card that names it.
typedef struct
{
    uint64_t path, id;
    SymId fn;
} CardGhost;
static CardGhost *ghosts;
static size_t nghosts, ghosts_cap;

static SymId card_sym(const uint32_t *r)
{
    CacheRef ref = {r[4] | (uint64_t)r[5] << 32, r[6] | (uint64_t)r[7] << 32, CREF_DECL, r[1]};
    SymId s = r[0] == CARD_OWN ? 0 : cache_ref_sym(&ref);
    for (uint32_t k = 0; !s && r[0] == CARD_DECL && k <= SYM_TYPEFN; k++)
    {
        ref.aux = k; // (what a name is bound to is decided by the check of its file's declarations)
        s = cache_ref_sym(&ref);
    }
    uint32_t unit;
    if (s || r[0] == CARD_DECL || opt.code_cache || !cache_unit_of(ref.path, &unit))
    {
        return s; // (where code is generated, a specialization is made, not stood for)
    }
    for (size_t k = 0; r[0] == CARD_SPEC && k < nghosts; k++)
    {
        if (ghosts[k].id == ref.id && ghosts[k].path == ref.path)
        {
            return ghosts[k].fn;
        }
    }
    Unit *u = &cx.units[unit];
    if (!r[3] || r[3] >= u->nodes.size)
    {
        return 0;
    }
    // (no SYM_F_SPEC: it has no bindings, and nothing but its facts is asked of it)
    cx.syms_made++;
    s = symbol_new(u, (SymKind)r[1], (uint8_t)r[2], NODE(u, r[3])->tok, 0, r[3]);
    if (r[0] == CARD_SPEC)
    {
        ghosts = (CardGhost *)grow(ghosts, &ghosts_cap, nghosts + 1, sizeof(CardGhost));
        ghosts[nghosts++] = (CardGhost){ref.path, ref.id, s};
    }
    return s;
}

// The words of a card being read: 0 past the end.
typedef struct
{
    const uint32_t *at, *end;
    SymId *syms;
    uint32_t nsyms;
    const uint32_t *refs; // where a symbol not found yet is looked for again (one made meanwhile); NULL: no
} CardReader;

static uint32_t next_word(CardReader *r)
{
    return r->at < r->end ? *r->at++ : 0;
}

static SymId next_sym(CardReader *r)
{
    uint32_t v = next_word(r);
    if (v < r->nsyms && !r->syms[v] && r->refs)
    {
        r->syms[v] = card_sym(r->refs + v * CARD_REF_WORDS);
    }
    return v < r->nsyms ? r->syms[v] : 0;
}

// One function's facts, as check_callable noted them.
static void card_put(CardReader *r, SymId fn)
{
    uint32_t own = next_word(r), count[CR_TABLES], unit = SYM(fn)->unit;
    uint32_t start = decl_start(fn); // (a literal's is the declaration it is in)
    for (int t = 0; t < CR_TABLES; t++)
    {
        count[t] = next_word(r);
    }
    uint8_t had = fn < ef_cap ? ef_fx[fn] : 0; // (what the compiler ran of it was noted then)
    note_seen(fn);
    SYM(fn)->flags |= (uint8_t)(own >> 24);
    ef_panics[fn] |= (uint8_t)own;
    ef_flags[fn] |= (uint8_t)(own >> 8);
    ef_fx[fn] |= (uint8_t)(own >> 16);
    for (uint32_t i = 0; i < count[CR_EDGES] && r->at < r->end; i++)
    {
        ErrEdge e = {.from = fn, .to = next_sym(r)};
        e.flags = (uint8_t)next_word(r);
        ef_edges = (ErrEdge *)grow(ef_edges, &ef_edges_cap, ef_nedges + 1, sizeof(ErrEdge));
        ef_edges[ef_nedges++] = e;
    }
    for (uint32_t i = 0; i < count[CR_IDS] && r->at < r->end; i++)
    {
        uint64_t id = next_word(r) ? ERROR_FIRST + (uint64_t)next_sym(r) : next_word(r);
        ef_ids = (ErrId *)grow(ef_ids, &ef_ids_cap, ef_nids + 1, sizeof(ErrId));
        ef_ids[ef_nids++] = (ErrId){fn, id};
    }
    for (uint32_t i = 0; i < count[CR_WHERE] && r->at < r->end; i++)
    {
        FxWhere w = {.fn = fn, .unit = unit, .at = start + next_word(r)};
        w.fx = (uint8_t)next_word(r);
        if (had & w.fx)
        {
            continue;
        }
        fx_where = (FxWhere *)grow(fx_where, &fx_where_cap, fx_nwhere + 1, sizeof(FxWhere));
        fx_where[fx_nwhere++] = w;
    }
    for (uint32_t i = 0; i < count[CR_OWN] && r->at < r->end; i++)
    {
        PwOwn w = {.fn = fn, .unit = unit, .bits = next_word(r)};
        w.at = start + next_word(r);
        w.kind = (uint8_t)next_word(r);
        pw_own = (PwOwn *)grow(pw_own, &pw_own_cap, pw_nown + 1, sizeof(PwOwn));
        pw_own[pw_nown++] = w;
    }
    for (uint32_t i = 0; i < count[CR_GIVES] && r->at < r->end; i++)
    {
        PwEdge e = {.from = fn, .unit = unit, .to = next_sym(r)};
        e.bits = next_word(r);
        e.param = next_word(r);
        e.at = start + next_word(r);
        e.field = (int)next_word(r);
        pw_edges = (PwEdge *)grow(pw_edges, &pw_edges_cap, pw_nedges + 1, sizeof(PwEdge));
        pw_edges[pw_nedges++] = e;
    }
    for (uint32_t i = 0; i < count[CR_VIEWS] && r->at < r->end; i++)
    {
        VwFact f = {.fn = fn, .bit = next_word(r)};
        f.to = next_word(r);
        f.own = next_word(r);
        for (uint32_t n = next_word(r); n && r->at < r->end; n--)
        {
            VwCond k = {.fn = next_sym(r)};
            k.param = next_word(r);
            k.to = next_word(r);
            k.own = next_word(r);
            f.calls = vw_chain(f.calls, k);
        }
        vw_facts = (VwFact *)grow(vw_facts, &vw_facts_cap, vw_nfacts + 1, sizeof(VwFact));
        vw_facts[vw_nfacts++] = f;
    }
    ef_changes++;
}

// The cards of a skipped file, put back. 0: one names what this program does not have, and nothing was
// put back (the file must be checked).
int sema_cards_put(const uint32_t *w, size_t n)
{
    if (n < CARD_HEAD_WORDS || w[0] > n / CARD_REF_WORDS || w[2] != n - CARD_HEAD_WORDS - w[0] * CARD_REF_WORDS)
    {
        return 0;
    }
    uint32_t nrefs = w[0], ncards = w[1];
    const uint32_t *refs = w + CARD_HEAD_WORDS;
    SymId *syms = (SymId *)grow_or_die(NULL, (nrefs + 1) * sizeof(SymId));
    for (uint32_t k = 0; k < nrefs; k++)
    {
        syms[k] = card_sym(refs + k * CARD_REF_WORDS);
        if (!syms[k])
        {
            free(syms);
            return 0;
        }
    }
    CardReader r = {refs + nrefs * CARD_REF_WORDS, w + n, syms, nrefs, NULL};
    while (ncards-- && r.at < r.end)
    {
        SymId fn = next_sym(&r);
        uint32_t len = next_word(&r);
        const uint32_t *next = len <= (size_t)(r.end - r.at) ? r.at + len : r.end;
        if (fn && !pw_seen(fn)) // (seen: a specialization another file's cards gave, or made in this run)
        {
            card_put(&r, fn);
        }
        r.at = next;
    }
    free(syms);
    return 1;
}

// ---- a body put back from the cache (study §6, stage F: CACHE-03, R107) --------------------------
//
// Where code is generated, a function's card is kept with its machine code, in its product: under the
// key of what the function reaches, with the log of what its check and its lowering asked (registry.c).
// When both hold, its body is not read: its facts are noted, what it asked the checker to do is asked
// again (the specializations it uses, in its order; the fields its `==` read; its calls in the graph
// the keys are made of), and its code is put. What was held to its facts at the end held then (an
// `if e`, a fork, a view): the key covers everything those asked. After the card come those requests.
//
// A struct a type function makes (`vec([]u8)`), or a result's union, may not be there yet when the body
// is put back: the first type of a card that names one says what it is made from, and it is made there,
// in its turn among the types.
#define CARD_MAKE 0x100u // with a type's kind: what its struct is made from follows

static void card_type(Words *o, TypeId t);

static void card_made(Words *o, const MadeFrom *from)
{
    word(o, card_ref(from->fn));
    word(o, from->n);
    for (uint32_t i = 0; i < from->n; i++)
    {
        card_type(o, from->types[i]);
    }
    if (from->fn)
    {
        return;
    }
    cards.refused |= cx.units[from->home].made != 0; // (a file with no name of its own)
    word2(o, cx.units[from->home].path_hash);
    for (uint32_t i = 0; i < from->n; i++)
    {
        const Name *side = name_at(from->names[i]);
        word(o, side->len);
        for (uint32_t k = 0; k < side->len; k += 4)
        {
            uint32_t part = 0;
            memcpy(&part, side->start + k, side->len - k < 4 ? side->len - k : 4);
            word(o, part);
        }
    }
}

static void card_type(Words *o, TypeId t)
{
    for (; t >= T__PRIM_COUNT; t = type_ref(t))
    {
        TypeKind kind = type_kind(t);
        if (kind == T_STRUCT || kind == T_TYPE || kind == T_FUNC)
        {
            SymId s = (SymId)type_ref(t);
            MadeFrom from;
            int first = !cards.ref_of[s] && kind != T_FUNC && module_made_from(&cx.units[SYM(s)->unit], &from);
            word(o, first ? kind | CARD_MAKE : kind);
            word(o, card_ref(s));
            if (first && !cards.refused)
            {
                card_made(o, &from);
            }
            return;
        }
        word(o, kind);
        word(o, kind == T_ARRAY ? type_len(t) : 0);
    }
    word(o, t);
}

static TypeId next_type(CardReader *r, int depth);

// The struct described next (card_made), found or made. 0: it cannot be.
static SymId next_made(CardReader *r, int depth)
{
    uint32_t has_fn = r->at < r->end && *r->at != CARD_NONE, n;
    SymId fn = next_sym(r);
    TypeId types[8];
    int ok = fn || !has_fn;
    n = next_word(r);
    if (n > 8)
    {
        r->at = r->end;
        return 0;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        types[i] = next_type(r, depth + 1);
        ok &= types[i] != T_NONE;
    }
    if (has_fn)
    {
        return ok && SYM(fn)->kind == SYM_TYPEFN ? module_type_fn(&cx.units[SYM(fn)->unit], SYM(fn)->tok, fn, types, n)
                                                 : 0;
    }
    uint64_t path = next_word(r);
    path |= (uint64_t)next_word(r) << 32;
    NameId names[8];
    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t len = next_word(r), words = len / 4 + (len % 4 != 0);
        if (words > (size_t)(r->end - r->at))
        {
            r->at = r->end;
            return 0;
        }
        char *side = (char *)arena_alloc(len + 1); // (a name's text stays where it is)
        memcpy(side, r->at, len);
        names[i] = name_intern(side, len);
        r->at += words;
    }
    uint32_t home;
    return ok && cache_unit_of(path, &home) ? module_union(&cx.units[home], names, types, n) : 0;
}

static TypeId next_type(CardReader *r, int depth)
{
    uint32_t kind = next_word(r);
    if (kind < T__PRIM_COUNT || depth > 64)
    {
        return (TypeId)kind;
    }
    if (kind & CARD_MAKE)
    {
        uint32_t v = next_word(r);
        SymId s = next_made(r, depth);
        if (v < r->nsyms)
        {
            r->syms[v] = s;
        }
        return s ? type_make((TypeKind)(kind & ~CARD_MAKE), s) : T_NONE;
    }
    if (kind == T_STRUCT || kind == T_TYPE || kind == T_FUNC)
    {
        SymId s = next_sym(r);
        return s ? type_make((TypeKind)kind, s) : T_NONE;
    }
    uint32_t len = next_word(r);
    TypeId of = next_type(r, depth + 1);
    return of == T_NONE ? T_NONE : kind == T_ARRAY ? type_array(of, len) : type_make((TypeKind)kind, of);
}

static CardMark card_begin(SymId fn)
{
    size_t gives = pw_nedges; // (pw_body_facts does not note again what the compiler's own check of it just noted)
    while (gives && pw_nedges - gives < 32 && pw_edges[gives - 1].from == fn)
    {
        gives--;
    }
    return (CardMark){.from = {ef_nedges, ef_nids, fx_nwhere, pw_nown, gives, vw_nfacts},
                      .asks = card_nasks,
                      .compared = card_ncompared,
                      .types = types_touched_begin(),
                      .nunits = module_files(),
                      .outputs = cache_outputs(),
                      .warnings = cx.warnings,
                      .ran = fn < ef_cap && ef_fx[fn]};
}

// The card of fn, whose check just ended, as words (*out; they stay until the next one). 0: it did what
// cannot be asked again (it reported, or printed while compiling; it brought in a file), or names what has
// no name that outlives the run.
static size_t card_finish(SymId fn, uint32_t nliterals, const uint32_t **out)
{
    if (cx.warnings != card_mark.warnings || module_files() != card_mark.nunits || cache_outputs() != card_mark.outputs ||
        (SYM(fn)->flags & SYM_F_LOCAL_HEAP)) // (a `[n]T` local has the backend declare std's local_take)
    {
        return 0;
    }
    if (cards.ref_cap <= cx.syms.size)
    {
        size_t cap = cx.syms.size * 2;
        cards.ref_of = (uint32_t *)grow_or_die(cards.ref_of, cap * sizeof(uint32_t));
        memset(cards.ref_of + cards.ref_cap, 0, (cap - cards.ref_cap) * sizeof(uint32_t));
        cards.ref_cap = cap;
    }
    cards.refs.n = cards.body.n = cards.nnamed = 0;
    cards.refused = 0;
    for (uint32_t k = 0; k < CARD_HEAD_WORDS; k++)
    {
        word(&cards.refs, 0);
    }
    for (size_t k = card_mark.ran ? card_mark.from[CR_WHERE] : 0; k-- > 0;)
    {
        if (fx_where[k].fn == fn)
        {
            card_mark.from[CR_WHERE] = k; // the compiler ran it first: where its effects are was noted then
        }
    }
    Words *o = &cards.body;
    card_of(fn, NULL);
    uint32_t left = nliterals;
    for (SymId lit = left ? literal_at(fn)->last : 0; lit && left && pw_seen(lit); lit = literals[lit].next, left--)
    {
        card_of(lit, NULL);
    }
    cards.refused |= left != 0; // (one has no name, or was never called and its parameter's type is not known)
    size_t at = o->n;
    word(o, 0);
    for (TypeId t; (t = types_touched(card_mark.types + o->w[at])) != T_NONE; o->w[at]++)
    {
        card_type(o, t);
    }
    at = o->n;
    word(o, 0);
    for (size_t k = card_mark.asks; k < card_nasks; k++)
    {
        const Spec *sp = spec_of(card_asks[k]);
        int asked = 0;
        for (size_t j = card_mark.asks; j < k && !asked; j++)
        {
            asked = card_asks[j] == card_asks[k];
        }
        if (asked)
        {
            continue;
        }
        o->w[at]++;
        word(o, card_ref(sp->of));
        word(o, sp->depth);
        word(o, sp->n);
        for (uint32_t i = 0; i < sp->n; i++)
        {
            uint32_t kind = SPEC_IS_VALUE(sp, i);
            word(o, kind);
            if (kind == 1)
            {
                word2(o, sp->values[i]);
            }
            else if (kind == 2)
            {
                word(o, card_ref((SymId)sp->values[i]));
            }
            else
            {
                card_type(o, sp->types[i]);
            }
        }
    }
    word(o, (uint32_t)(card_ncompared - card_mark.compared));
    for (size_t k = card_mark.compared; k < card_ncompared; k++)
    {
        word(o, card_ref(card_compared[k].st));
        word(o, card_compared[k].member);
    }
    for (size_t k = 0; k < cards.nnamed; k++)
    {
        cards.ref_of[cards.named[k]] = 0;
    }
    if (cards.refused)
    {
        return 0;
    }
    Words *w = &cards.refs; // the head and the names, then the rest
    w->w[0] = (uint32_t)cards.nnamed;
    w->w[1] = 1 + nliterals; // the functions with facts here
    w->w[2] = (uint32_t)o->n;
    w->w = (uint32_t *)grow(w->w, &w->cap, w->n + o->n, sizeof(uint32_t));
    memcpy(w->w + w->n, o->w, o->n * sizeof(uint32_t));
    *out = w->w;
    return w->n + o->n;
}

static void card_keep(SymId fn, const CardMark *from, uint32_t nliterals)
{
    const uint32_t *words;
    card_mark = *from;
    size_t n = cx.errors ? 0 : card_finish(fn, nliterals, &words);
    if (n)
    {
        codegen_card_keep(fn, words, n);
    }
}

// The specializations a card asks for, found or made and queued as its body's check did. 0: one
// names what this program does not have.
static int card_ask_specs(Check *c, CardReader *r)
{
    uint32_t tok = NODE(c->u, SYM(c->fn)->decl)->tok;
    for (uint32_t n = next_word(r); n; n--)
    {
        SymId of = next_sym(r);
        uint32_t depth = next_word(r), k = next_word(r);
        const int *index;
        const NameId *names;
        int ntypes;
        if (!of || k > (size_t)(r->end - r->at) || (uint32_t)compile_params(of, &index, &names, &ntypes) != k)
        {
            return 0;
        }
        TypeId *types = (TypeId *)grow_or_die(NULL, (k + 1) * sizeof(TypeId));
        uint64_t *values = (uint64_t *)grow_or_die(NULL, (k + 1) * sizeof(uint64_t));
        for (uint32_t i = 0; i < k; i++)
        {
            uint32_t kind = next_word(r);
            types[i] = T_NONE;
            values[i] = 0;
            if (kind == 1)
            {
                values[i] = next_word(r);
                values[i] |= (uint64_t)next_word(r) << 32;
            }
            else if (kind == 2)
            {
                values[i] = next_sym(r);
            }
            else
            {
                types[i] = next_type(r, 0);
            }
        }
        SymId made = spec_made(c, of, tok, index, names, ntypes, (int)k, types, values, depth);
        free(types);
        free(values);
        if (!made)
        {
            return 0;
        }
    }
    return 1;
}

// sym's body, about to be checked, put back instead. 0: it has no product that holds, and what was asked
// already (its specializations) is what its check asks, in the same order.
static int body_put_back(Check *c, SymId sym)
{
    const uint32_t *w;
    size_t n = codegen_card(c->u, sym, &w);
    if (n < CARD_HEAD_WORDS || w[0] > n / CARD_REF_WORDS || w[2] != n - CARD_HEAD_WORDS - w[0] * CARD_REF_WORDS ||
        !w[1] || w[1] > w[2])
    {
        return 0;
    }
    uint32_t nrefs = w[0], nliterals = w[1] - 1;
    if (nliterals && opt.read_literals)
    {
        return 0;
    }
    const uint32_t *refs = w + CARD_HEAD_WORDS;
    for (uint32_t k = 1; k <= nliterals; k++) // its literals stand for what its body holds
    {
        SymId lit = literal_symbol(c->u, sym, k, NODE(c->u, SYM(sym)->decl)->tok, SYM(sym)->decl);
        literals[lit].stands = 1;
    }
    SymId *syms = (SymId *)grow_or_die(NULL, (nrefs + 1) * sizeof(SymId));
    for (uint32_t k = 0; k < nrefs; k++)
    {
        syms[k] = refs[k * CARD_REF_WORDS] == CARD_DECL ? card_sym(refs + k * CARD_REF_WORDS) : 0;
    }
    CardReader card = {refs + nrefs * CARD_REF_WORDS, w + n, syms, nrefs, refs};
    CardReader asks = card;
    for (uint32_t k = 0; k <= nliterals; k++) // past its facts, and its literals'
    {
        next_word(&asks);
        uint32_t len = next_word(&asks);
        asks.at = len <= (size_t)(asks.end - asks.at) ? asks.at + len : asks.end;
    }
    card.end = asks.at;
    CardReader types = asks;
    for (uint32_t k = next_word(&asks); k; k--)
    {
        next_type(&asks, 0); // in its order: their numbers are that order
    }
    SymId saved = c->fn;
    c->fn = sym;
    spec_next_clause(c, sym);
    int ok = card_ask_specs(c, &asks);
    c->fn = saved;
    for (uint32_t k = next_word(&types); k; k--)
    {
        next_type(&types, 0); // (one of a specialization just made)
    }
    for (uint32_t k = 0; k < nrefs && ok; k++) // the specializations are there now
    {
        syms[k] = syms[k] ? syms[k] : card_sym(refs + k * CARD_REF_WORDS);
        ok = syms[k] != 0;
    }
    if (ok)
    {
        for (uint32_t k = 0; k <= nliterals; k++)
        {
            SymId of = next_sym(&card);
            next_word(&card);
            card_put(&card, of);
        }
        // (before its code: the log may ask for the errors it gives)
        ok = codegen_put_back(sym);
    }
    if (ok)
    {
        for (uint32_t k = next_word(&asks); k; k--)
        {
            SymId st = next_sym(&asks);
            layout_member_compared(st, next_word(&asks));
        }
    }
    free(syms);
    return ok;
}

// A specialization put back by a card, and made after it by a file that was checked: one function, so
// the calls of both are the made one's (a limit names each function it refuses once).
void sema_cards_settle(void)
{
    for (size_t k = 0; k < nghosts; k++)
    {
        CacheRef ref = {ghosts[k].path, ghosts[k].id, CREF_DECL, SYM(ghosts[k].fn)->kind};
        SymId made = cache_ref_sym(&ref);
        for (size_t e = 0; made && e < ef_nedges; e++)
        {
            ef_edges[e].to = ef_edges[e].to == ghosts[k].fn ? made : ef_edges[e].to;
        }
        ef_changes += made != 0;
    }
    nghosts = 0;
}

static void check_tables_reset(void)
{
    if (mv_memo) // the symbols are made again: what is an owner is decided again
    {
        memset(mv_memo, 0, mv_memo_cap);
    }
    if (walked)
    {
        memset(walked, 0, walked_cap);
    }
    if (vw_struct)
    {
        memset(vw_struct, 0, vw_struct_cap);
    }
    for (uint32_t i = 0; i < nspecs; i++) // the blocks stay allocated; their bindings go
    {
        spec_bindings_free(SPEC_AT(i));
    }
    nspecs = 0;
    for (uint32_t g = 0; g < ngenerics; g++)
    {
        free(generics[g].index);
        free(generics[g].names);
    }
    ngenerics = 0;
    if (spec_syms)
    {
        memset(spec_syms, 0, spec_syms_cap * sizeof(SpecSym));
    }
    if (spec_hash)
    {
        memset(spec_hash, 0, spec_hash_cap * sizeof(uint32_t));
    }
    spec_queue_head = spec_queue_tail = 0;
    if (ef_cap)
    {
        memset(ef_panics, 0, ef_cap);
        memset(ef_flags, 0, ef_cap);
        memset(ef_fx, 0, ef_cap);
    }
    ef_nedges = ef_nids = 0;
    card_nfns = nghosts = card_nasks = card_ncompared = 0;
    ef_seen_count = 0;
    fx_nwhere = fx_sorted = 0;
    ef_changes++;
    nerror_syms = 0;
    error_syms_upto = 1;
    error_syms_known = error_ids_stable = 0;
    err_matches = NULL; // (in the arena)
    nerr_matches = err_matches_cap = 0;
    pw_nown = pw_nedges = pw_nforks = 0;
    ntaken = nknown = 0;
    ncaptures = 0;
    ngeneric_names = 0;
    generic_names_units = 0xffff;
    if (generic_cache)
    {
        memset(generic_cache, 0, generic_cap);
    }
    if (literals)
    {
        memset(literals, 0, literals_cap * sizeof(Literal));
    }
    npending_lits = 0;
    placed_owner = 0;
    placed_body = 0;
    decl_last_first = decl_last = 0;
    std_array_id = std_bytes_id = UINT32_MAX; // std's files are loaded again, maybe in another order
    std_type_found = 0;
    std_type_units = UINT32_MAX;
    std_type_syms = 0;
    nresults = 0;        // `[.]T` results: of the symbols made again
    local_heap_used = 0; // `[n]T`: the backend declares local_take and local_give again
    layout_reset();
}

// The effect card of a function: its effects and those of everything it calls, and whether an
// error or a panic can come back from it (what a boundary `n, e := f()` handles does not).
int sema_effects(SymId fn)
{
    effects_close();
    if (!fn || SYM(fn)->kind != SYM_METHOD || fn >= cl_n || !(ef_flags[fn] & EF_SEEN))
    {
        return -1;
    }
    int fx = cl_fx[fn] & (FX_KIND | FX_ALLOC);
    uint8_t panics;
    const uint64_t *ids;
    uint32_t n;
    int any;
    sema_error_set(fn, &panics, &ids, &n, &any);
    if (n || any)
    {
        fx |= EFFECT_ERROR;
    }
    if (panics)
    {
        fx |= EFFECT_STOPS;
    }
    return fx;
}
