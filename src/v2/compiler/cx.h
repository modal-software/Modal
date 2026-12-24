// cx.h (v2): compilation context. One growable arena for everything, one Unit per source file.
#ifndef MODAL_V2_CX_H
#define MODAL_V2_CX_H

#include "v2/compiler/ast/ast.h"
#include "v2/compiler/ast/symbol.h"
#include "v2/compiler/sema/types.h"
#include "v2/compiler/syntax/scanner.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>

// Compiler phases, for `--time` (the same idea as `go tool compile -bench`).
typedef enum
{
    PHASE_SCAN,
    PHASE_PARSE,
    PHASE_DECLARE,
    PHASE_LINK,
    PHASE_CHECK,
    PHASE_EMIT,
    PHASE__COUNT,
} Phase;

// A region is one reserved range of address space that is filled from the start, like a
// stack. Reserving costs nothing but address space: the system supplies a page only when it is
// first written, so a small program touches a few pages and a large one never pays for a
// realloc copy. An array that is the last thing in its region grows in place and never moves.
// (The technique of Zig's and Jai's allocators, the RAD debugger, and Go's heap arenas.)
//
// A small program would still touch one page per region (16 pages of 16 KB on arm64 macOS)
// for a few KB of data. So the regions whose users already expect their arrays to move (every
// array in them is reached through a pointer that region_grow_array reassigns) start in a slice
// of one shared page, and move once, to their own reservation, when they outgrow it: at most
// one copy of at most the slice. The others never move: code keeps pointers into them.
typedef struct
{
    char *base;      // NULL until first used
    size_t used;     // bytes handed out, from base
    size_t peak;     // the most ever handed out (since base was set)
    size_t reserved; // size of the reservation (of the slice, while shared)
    int shared;      // base is a slice of the shared page
} Region;

typedef enum
{
    REGION_ARENA,  // general allocations: sources, strings, scopes, side tables
    REGION_TOKENS, // the token arrays of every file, one after another
    REGION_NODES,  // the node arrays of every file, one after another
    REGION_SYMS,   // cx.syms
    REGION_TYPES,  // cx.types
    REGION_SCOPES, // cx.scopes
    REGION_NAMES,  // cx.names: the interned names
    REGION_SYMNAMES, // cx.sym_names: the name of each symbol, parallel to cx.syms
    REGION_CODE,   // machine code being generated (backend native)
    REGION_MIR,    // the MIR of the function being generated: emptied for each function
    // The native backend's lists, each growing in place (doubling in the arena would leave
    // every old copy behind): functions, calls, runtime calls, C library calls, branches.
    REGION_FNS,
    REGION_CALLS,
    REGION_RTCALLS,
    REGION_EXTERNS,
    REGION_JUMPS,
    REGION_STAGE, // list elements being parsed, before they are laid out consecutively
    REGION__COUNT,
} RegionId;

typedef struct
{
    size_t used;
} ArenaMark;

// A build's files: their table is reserved once (address space, MAP_NORESERVE) and its pages are
// touched only as files load, so the ceiling costs nothing until it is used. A unit's id is 20 bits
// in a Symbol (it stays 24 bytes), 32 elsewhere. Found by path, inode and domain through indexes
// that grow with the build, so its work grows with its files, not their square (study §3.3: the
// limit was 1024 files, then 16,384 with 16-bit ids).
#define MAX_UNITS (1u << 20)
#define MAX_REPORTED 20 // errors printed in full; the rest are only counted
#define DEFAULT_TOKENS 64 // room per file for literals of other files' defaults (check.c, copy_default)
#define MAX_DOMAINS MAX_UNITS // one per folder: at most one per file

// A source file. The file is also a module: `example/john.modal` is module `john` in domain
// (folder) `example`, and `example/mod.modal` is the domain's public face.
struct Unit
{
    const char *path;  // as shown in diagnostics
    const char *canon; // absolute, lexically normalized path: identity for the module cache
    uint64_t dev, ino; // the file's identity on disk, which also catches a path through a link
    const char *src;
    size_t len;
    const char *name; // module name: file stem, or the folder name for mod.modal
    int name_len;
    TokenVec tokens;
    NodeVec nodes;
    NodeId root;
    Scope *scope;
    TypeId *types;   // per node: the type of each expression, filled by the checker
    SymId *refs;     // per node: the declaration a name or invocation resolved to
    size_t side_cap; // entries allocated in types and refs
    uint32_t id;
    uint32_t domain;
    size_t max_body;     // bytes of the largest deferred body: a bound on its tokens and nodes
    uint32_t amp_tok;    // a `&` after the EOF, for an `&xs` the checker makes (`xs.(push: v)`)
    uint32_t held_tok;   // after it, the name of a match's value that has none (AST_HELD)
    uint32_t decl_tokens; // tokens that stay: the declarations', and defaults copied outside a body
    uint32_t nimports;   // import(...) expressions in this file
    uint32_t module_imports; // of them, those outside bodies (counted before any body is parsed)
    uint8_t is_manifest; // this file is a mod.modal
    uint8_t provided;    // made by the compiler, not read from disk: import("target")
    uint8_t bound;       // the domain's mod.modal binds this module: it is part of the face
    uint8_t is_build;    // the build.modal beside the entry: run while compiling, never generated
    uint8_t generated;   // made by the compiler: the struct a module-level type.each binds
    uint32_t made;       // the struct a type function or a result's union made: its row in module.c, plus one
    uint8_t broken;      // did not scan, parse or declare cleanly: later phases skip it
    uint8_t valued;      // its module-level values were computed (comptime_unit)
    uint8_t cached;      // --cache: its bodies were checked in an earlier run; skipped now
    uint8_t in_std;      // a file of std's folder that is not the entry (its bodies: only those main reaches)
    uint64_t src_hash;   // --cache: the whole file
    uint64_t path_hash;  // --cache: its canonical path (the entry it has in the cache)
    uint64_t inputs_hash; // --cache: the files its module-level embed(...) read (0: none)
    int errors;
};

// The machine the program is compiled for. Every size, alignment and byte order the compiler
// needs is read from here (sema/layout.c), never assumed from the host.
typedef enum
{
    TCPU_ARM64,
    TCPU_X86_64,
} TargetCpu;

typedef enum
{
    TOS_MACOS, // Mach-O, the C library for system calls
    TOS_LINUX, // static ELF, system calls made directly
    TOS_NONE,  // bare metal: an ELF image at the memory map's flash, no system at all
} TargetOs;

typedef struct
{
    const char *name;
    uint8_t cpu;        // TargetCpu
    uint8_t os;         // TargetOs
    uint8_t ptr_size;   // bytes in a pointer
    uint8_t word_size;  // bytes in a general register
    uint8_t align_i64;  // alignment of u64/i64 (4 on some 32-bit ABIs)
    uint8_t big_endian;
    uint8_t has_64;     // 64-bit arithmetic is native (otherwise done in pairs of registers)
    uint8_t caps;       // TargetCaps: what the system gives the program
} MachineTarget;

// What a target's system provides (revo's comptime Caps, Zig's builtin.os): known when the
// program is compiled, so a program that needs what the target lacks is an error at the line
// that needs it, never at run time.
typedef enum
{
    TCAP_SYSOUT = 1u << 0, // a byte output (stdout): print without an `out`, std.sys.put
    TCAP_EXIT = 1u << 1,   // a process that ends with a status (main's result)
} TargetCaps;

typedef struct
{
    uint32_t size; // 0: the type has no layout (yet)
    uint32_t align;
} Layout;

// What the command line asked for, and where std is: set once by the driver, before the first
// compilation, and kept by context_reset (a compilation done again, --repeat). Out of `context`, so
// a reset cannot forget one.
typedef struct
{
    uint8_t eager;  // parse every body up front and keep the whole tree (--eager, --ast)
    uint8_t timing; // --time: measure the per-function phases too
    uint8_t spans;  // --spans: where the whole process's time goes (span_enter)
    uint8_t cache;  // --cache: skip checking the bodies of files that have not changed
    uint8_t code_cache; // --cache with -o or --run (native): each function's machine code is a product (F2)
    uint8_t read_literals; // but those that hold function literals (diag_again)
    uint8_t put_back;   // and a body whose product holds is not read: its card and code are put back (CACHE-03)
    uint8_t show_mir; // --mir: print each function's MIR as it is generated
    const char *std_dir; // where std's .modal files are ($MODAL_STD, or std/ next to the compiler); NULL: none
    uint8_t kinds;    // --sig: note what each function does, for its kind (sema/check.c)
    uint8_t stats;    // --stats: backends report what they produced (sizes, memory)
    uint8_t warn;     // --warn: print warnings (otherwise they are only counted, in warnings)
    uint8_t audit;    // --audit: record dependencies, reach and run-time stops (sema/audit.c)
    uint8_t trap_codes; // a binary written with -o: guards say `trap N`, the place is in <out>.traps
    const MachineTarget *target; // see target_get()
    uint8_t target_given;        // --target named it
} Options;

extern Options opt;

// Where a compilation writes what it prints while it runs (a print run while compiling, --mir,
// its reports): stdout and stderr, or streams the driver holds in memory while the compilation
// may still be done again (main.c), written out once it is the last.
extern FILE *compile_out, *compile_err;
// What a compile-time evaluation under way has printed, not yet published (comptime.c): a signal
// that stops the compiler writes it after the held output (main.c).
extern char *volatile ct_journal;
extern volatile size_t ct_journal_len;
extern int diag_quiet_warnings; // 1: warnings are counted, not printed (the second compilation)
#define COMPILE_OUT (compile_out ? compile_out : stdout)
#define COMPILE_ERR (compile_err ? compile_err : stderr)

typedef struct
{
    Region regions[REGION__COUNT];
    uint32_t nunits;
    uint32_t std_demand; // files module_std_file brought in (std/array.modal for an array's method),
                         // and the structs type functions made (`pair(u8)`)
    uint32_t linked;                  // units whose imports and manifest have been processed
    uint32_t ndomains;
    SymVec syms;    // slot 0 is reserved as "no symbol"
    TypeVec types;  // the type table (see sema/types.h)
    Scope **scopes; // scope table: a 24-byte Symbol refers to its member scope by index
    Name *names;         // interned names; slot 0 is "no name"
    size_t nnames, names_cap;
    uint64_t *name_table; // open addressing: hash << 32 | NameId, 0 = empty; a power of two
    size_t name_table_cap;
    NameId *sym_names; // per symbol: its name (kept out of Symbol so that stays 24 bytes)
    size_t sym_names_cap;
    uint32_t nscopes;
    uint32_t scopes_cap;
    int errors;
    int quiet;        // > 0: diagnostics are counted in quiet_errors, not reported (comptime)
    int quiet_errors;
    uint64_t phase_ns[PHASE__COUNT]; // time spent per phase
    uint32_t names_resolved;         // names and invocations the body checker led to a declaration
    uint32_t syms_made; // symbols checking a body made (specializations, literals): no declaration of the text
    uint32_t calls_resolved;
    uint8_t ok;
    uint8_t unions;                  // a file declares a union: values are given to sides (give_side)
    int warnings;
    // The tables of files and domains, MAX_UNITS and MAX_DOMAINS entries each, in space reserved
    // by context_init and kept by context_reset (which empties what a compilation used).
    Unit *units;
    const char **domains;      // canonical folder paths
    const char **domain_names; // their last component, computed once
    uint8_t *domain_manifest;  // 0: not looked for yet, 1: looked for (loaded or none)
    uint32_t *manifest_unit;   // 1 + the index of the domain's loaded mod.modal; 0: none
} context;

extern context cx;

// ---- regions and the arena ---------------------------------------------------------------

void *region_push(RegionId r, size_t bytes); // `bytes` more at the end; never returns NULL
void region_set_end(RegionId r, const void *end); // give back everything after `end`
void *region_end(RegionId r);                     // where the next push will land
// region_end(), after checking that `bytes` more would fit. Nothing is handed out: the caller
// writes there and then claims what it wrote with region_set_end.
void *region_room(RegionId r, size_t bytes);
// Makes room for `need` items of `elem` bytes in an array of the region holding `size` items
// in `*cap` slots. The array grows in place when it ends where the region ends, which is the
// normal case; otherwise it is moved to the end, like realloc. Returns the array.
void *region_grow_array(RegionId r, void *data, size_t elem, size_t *cap, size_t need);
size_t regions_used(void);    // bytes handed out, all regions
size_t regions_touched(void); // pages the system has supplied at peak, in bytes
void regions_print(FILE *out); // per region (--stats)

// Everything the compiler allocates without its own region comes from the arena and is
// freed at once at the end. Allocations never move, so pointers into it stay valid.
void *arena_alloc(size_t sz); // 8-byte aligned; never returns NULL: exits on exhaustion
ArenaMark arena_mark(void);
void arena_release(ArenaMark mark); // frees everything allocated after the mark
// Gives back the tail of the most recent allocation (no-op if it is not the most recent).
void arena_shrink(void *ptr, size_t old_size, size_t new_size);
// Doubles an array of `elem`-sized items: returns the new storage, updates *cap.
void *arena_grow(void *data, size_t elem, size_t *cap);
void arena_drop(void);
// A fresh context for another compilation in the same process: every region is emptied but
// keeps its address space and pages.
void context_reset(void);
// Reserves the tables of files and domains: once, before the first compilation.
void context_init(void);

static inline int arena_mark_equal(ArenaMark a, ArenaMark b)
{
    return a.used == b.used;
}

// ---- nodes -----------------------------------------------------------------------------------

void node_array_grow(Unit *u); // the rare case, out of line

// Appends a node: inlined into the parser (a call through the `ast` table cannot be).
static inline NodeId node_new(Unit *u, AstNodeKind kind, uint32_t tok, NodeId a, NodeId b)
{
    if (u->nodes.size == u->nodes.cap)
    {
        node_array_grow(u);
    }
    // A node is a list of one until a list lays it out with others (see list_finish).
    u->nodes.data[u->nodes.size] =
        (AstNode){.kind = (uint8_t)kind, .flags = AST_F_LAST, .tok = tok, .a = a, .b = b};
    return (NodeId)u->nodes.size++;
}

// Appends a whole node (a list element being laid out, see list_finish).
// The value of an integer literal: decimal, or hexadecimal after 0x, with `_` allowed between
// digits (0x4000_0000, 1_000_000). Returns 0 if the text is not one (a fraction); *overflow is
// set when it does not fit 64 bits (the value is then meaningless).
static inline int number_value(const char *s, uint32_t len, uint64_t *out, int *overflow)
{
    uint64_t v = 0;
    int over = 0, base = 10, any = 0;
    uint32_t i = 0;
    if (len > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        base = 16;
        i = 2;
    }
    for (; i < len; i++)
    {
        char ch = s[i];
        int d = ch >= '0' && ch <= '9'   ? ch - '0'
                : base == 16 && ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                : base == 16 && ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                       : -1;
        if (ch == '_')
        {
            continue;
        }
        if (d < 0)
        {
            return 0;
        }
        over |= v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base;
        v = v * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    *out = v;
    if (overflow)
    {
        *overflow = over;
    }
    return any;
}

static inline NodeId node_append(Unit *u, AstNode n)
{
    if (u->nodes.size == u->nodes.cap)
    {
        node_array_grow(u);
    }
    u->nodes.data[u->nodes.size] = n;
    return (NodeId)u->nodes.size++;
}

// A function (AST_METHOD_DECL or AST_FN_LIT) has three parts but a node two children: its
// parameters, and a signature node holding the return type and the body.
static inline NodeId node_new_fn(Unit *u, AstNodeKind kind, uint32_t tok, NodeId params,
                                 NodeId ret, NodeId body)
{
    NodeId sig = node_new(u, AST_SIG, tok, ret, body);
    return node_new(u, kind, tok, params, sig);
}

static inline NodeId fn_ret_node(const Unit *u, NodeId fn) // 0: no return type
{
    NodeId sig = u->nodes.data[fn].b;
    return sig ? u->nodes.data[sig].a : 0;
}

static inline NodeId fn_body(const Unit *u, NodeId fn) // or the TOK_BODY token, if AST_F_LAZY
{
    NodeId sig = u->nodes.data[fn].b;
    return sig ? u->nodes.data[sig].b : 0;
}

static inline void fn_set_body(Unit *u, NodeId fn, NodeId body)
{
    u->nodes.data[u->nodes.data[fn].b].b = body;
}

// ---- timing ----------------------------------------------------------------------------------

uint64_t clock_ns(void);

// phase_end(PHASE_X, start) adds the time since `start` to the phase and returns "now", so
// consecutive phases chain: t = phase_end(A, t); ...; t = phase_end(B, t);
static inline uint64_t phase_end(Phase phase, uint64_t start)
{
    uint64_t now = clock_ns();
    cx.phase_ns[phase] += now - start;
    return now;
}

// --spans (study START-01): the whole process, from main to its exit, each moment in one span. The
// time is exclusive: what a span enters (the check lowers a function, the lowering runs the VM) is
// the inner one's, so the spans add up to the process's. A program compiled again (layout_recompile)
// adds to the same spans. Without --spans, entering one is a test of a flag; in a stable version,
// which does not have the option (MODAL_NIGHTLY), nothing.
typedef enum
{
    SPAN_DRIVER,   // the options, the regions, the files opened to write: what is none of the others
    SPAN_READ,     // the source files read
    SPAN_PARSE,    // scanned, parsed and declared, as --time's
    SPAN_CHECK,    // imports linked, bodies checked
    SPAN_VM,       // run by the compiler
    SPAN_LOWER,    // AST to MIR
    SPAN_OPTIMIZE, // MIR to MIR
    SPAN_EMIT,     // MIR to machine code, or the AST to C; the executable's bytes
    SPAN_CACHE,    // --cache read and looked up; the C backend's kept executables
    SPAN_CC,       // the external C compiler, waited for
    SPAN_LOAD,     // the code copied into fresh memory, its calls resolved
    SPAN_PROTECT,  // that memory made read-execute
    SPAN_THREAD,   // the program's thread made, its signals set, and joined
    SPAN_RUN,      // the program (in this process, or a process of its own, waited for)
    SPAN_PUBLISH,  // the cache written (cache_save)
    SPAN__COUNT,
} Span;

extern Span span_now;

// The clock goes to the span given until the next call; returns the one it was on, to go back to.
Span span_switch(Span to);
static inline Span span_enter(Span to)
{
    return MODAL_NIGHTLY && opt.spans ? span_switch(to) : SPAN_DRIVER;
}
static inline void span_leave(Span was)
{
    if (MODAL_NIGHTLY && opt.spans)
    {
        span_switch(was);
    }
}
void span_start(uint64_t at); // at: clock_ns() when main was entered
void span_print(void);        // on stderr, at the very end

// ---- diagnostics ---------------------------------------------------------------------------

// Prints `level [file:line:col]: message`, the source line and a caret under the token.
// level "error" also bumps the unit's and the global error counters.
void diag_vat(Unit *u, uint32_t tok, const char *level, const char *fmt, va_list ap);
void diag_at(Unit *u, uint32_t tok, const char *level, const char *fmt, ...);
void diag_tok(Unit *u, const Token *t, const char *level, const char *fmt, ...);
void diag_vtok(Unit *u, const Token *t, const char *level, const char *fmt, va_list ap);

// ---- pipeline ------------------------------------------------------------------------------

// module.c
Unit *unit_load(const char *path); // read + scan + parse + declare; cached by canonical path
Unit *module_std_file(const char *name); // std/<name>.modal, loaded and linked (array methods)
void modules_link(void);           // load imports, read mod.modal, check visibility and bodies
// A function body was just parsed into nodes [from, size): resolve the imports written in it
// and check its module paths.
void module_body_nodes(Unit *u, NodeId from);
// Module-path checks over the nodes [from, to) of a file.
void module_check_paths(Unit *u, NodeId from, NodeId to);
void contract_print(void); // derived public signatures of every loaded domain
SymId module_member(Unit *u, NodeId base, uint32_t name_tok); // `base.name` through imports
SymId module_binding_function(SymId binding); // the function `f := import(x).f` names, or 0
SymId module_binding_target(SymId binding);   // what `x := import(y).x` names, or 0
const char *domain_name(uint32_t domain);

// What a mod.modal says for a domain; `fallback` when it does not say.
int domain_config_bool(uint32_t domain, const char *key, int fallback);
uint64_t domain_config_int(uint32_t domain, const char *key, uint64_t fallback);
// Could a wildcard import of this file (`import(x).*`) supply `name`?
int module_wildcard_provides(Unit *u, const char *name, size_t len);
SymId module_domain_function(const Unit *u, const Token *name); // declared in the domain's mod.modal
Unit *module_target_unit(void); // import("target"): made by the compiler
// In a unit type.each made, the type its rule's parameter (`F`) stands for at the type node tn
// (that field's type in the struct it was made from); 0 when tn is not that parameter.
int module_each_type(const Unit *u, NodeId tn, NameId name, TypeId *out);
SymId module_type_fn(Unit *at, uint32_t tok, SymId fn, const TypeId *types, uint32_t n); // `vec(u8)`: its struct
SymId module_union(const Unit *at, const NameId *names, const TypeId *types, uint32_t n); // `: A, B`: its union
int module_union_unnamed(SymId st); // is union st one module_union made?
int module_type_fn_param(const Unit *u, NameId name, TypeId *out); // T, in a struct a type function made
SymId module_type_fn_of(SymId s, const TypeId **types, uint32_t *n); // the type function s was made by, or 0
Unit *module_type_fn_home(const Unit *u); // a made unit's: the file that declares its type function
// What the struct of a made unit came from: what names it in every run, and makes it again (cache.c).
typedef struct
{
    SymId fn;      // the type function; 0: a result's union
    uint32_t home; // the file it is seen as part of
    uint32_t n;
    const TypeId *types;
    const NameId *names; // a union: how its sides are named
} MadeFrom;
int module_made_from(const Unit *u, MadeFrom *out); // 0: u is not a made unit
uint32_t module_files(void); // the units loaded, without the made ones
SymId sema_local_heap(int give); // std/local.modal's local_take (0) or local_give (1), for `[n]T` locals
int sema_local_heap_used(void);  // a `[n]T` local was checked: the program calls them
// A method of u whose self names `binding` (`grid := type.each(...)` in u): attached once it is made.
void module_each_method(Unit *u, NodeId method, NodeId binding);
void sema_declare_method(Unit *u, NodeId decl, SymId owner); // resolve.c
void sema_method_self_error(Unit *u, NodeId decl);
int module_std_build_fn(SymId fn, const char *name); // std's build.modal function of that name

// cache.c: Go's build cache, at the granularity of a file. Check-only runs.
uint64_t hash_bytes(const void *data, size_t len, uint64_t seed);
void cache_unit_loaded(Unit *u);   // after declarations: computes the unit's hashes
void cache_open(const char *entry); // reads the cache of this program, if any
void cache_compiler(const char *argv0); // where this compiler is, if the system cannot say
void cache_trim(const char *dir, const char *keep, int run); // a cache folder back under its size (F4)
int cache_lookup(Unit *u);          // 1: unchanged and checked clean before; counters replayed
void cache_note_body(Unit *u, NodeId body, SymId fn); // fn's body was checked: the functions it names
void cache_note_call(SymId fn, SymId to);             // fn calls `to`, which its text does not name
void cache_note_std(const Unit *u);  // a method was looked for in u, a file of std checking loads by itself
void cache_note_unit(Unit *u);       // u was checked (clean or not): what its declarations name
// Declarations in load order, entry values, then bodies in dependency order.
typedef enum { CACHE_DECLS, CACHE_ENTRY, CACHE_BODIES, CACHE_PHASES } CachePhase;
void cache_note_begin(Unit *u, CachePhase phase);
void cache_output(const char *bytes, size_t n); // only the VM's committed attempt
void cache_replay(const Unit *u, CachePhase phase);
uint32_t sema_spec_bindings(SymId fn, const TypeId **types, const uint8_t **kinds, const uint64_t **values);
SymId sema_fn_origin(SymId fn);      // a specialization's generic function (fn for any other)
void cache_record(Unit *u, uint32_t names, uint32_t calls); // checked clean just now
void cache_save(void);              // writes the cache back if it changed
// The whole program (START-03): 1 when the last build read what this one would and left its
// output as it is (nothing to do); then what this build reads, and what it wrote, or that it
// leaves no record (it printed more than its last line).
int cache_program_reuse(int argc, char **argv, const char *entry);
void cache_read_seen(const char *path, const char *bytes, size_t len); // bytes NULL: not there
void cache_output_add(const void *p, size_t n); // the executable's bytes, as they are written
void cache_program_made(const char *exe, const char *map);
void cache_program_none(void);
// The cards of a file's functions (check.c): kept with its entry, and put back when it is skipped and
// what they say is asked. cache_need_cards: a limit of build.modal will ask, so a file whose entry
// has none is checked. cache_cards_replay: 0 when it has none, or they cannot be put back.
void cache_need_cards(void);
int cache_cards_wanted(const Unit *u);
void cache_cards_put(const Unit *u, const void *head, size_t nhead, const void *refs, size_t nrefs,
                     const void *body, size_t nbody);
int cache_cards_replay(const Unit *u);
void cache_unhit(Unit *u); // a hit undone: u is checked after all
int cache_unit_of(uint64_t path, uint32_t *unit); // the loaded file of that path hash
uint32_t cache_maker(void);                       // the file being checked (UINT32_MAX: none)
void sema_cards_keep(void);
int sema_cards_put(const uint32_t *words, size_t n);
void sema_cards_settle(void);
int sema_facts_asked(void); // an `if e`, a fork or a view waits for the end of the checking
void cache_forget(const Unit *u);   // u had errors after its record: it is checked again next time
// Does u's text say `import` more times than its declarations import (one in a body, or in a
// block comment)? Its bodies may then depend on files its declarations do not name.
int module_body_imports(const Unit *u);
int module_global_unwritten(SymId s); // nothing in the program writes this module-level variable (module.c)
// A function literal's name across runs: the function whose body holds it, and its turn among that one's
// literals. 0: it has none (made outside a body, or for the compiler to run).
int sema_literal_place(SymId lit, SymId *owner, uint32_t *turn);
SymId sema_literal_owner(SymId lit);
// The literals fn is specialized for, one a call: *at starts at 0. 0: no more.
SymId sema_spec_literal(SymId fn, uint32_t *at);
void cache_restart(void); // the program is compiled again in this process (main.c)
uint64_t sema_error_set_hash(SymId fn); // check.c: the errors fn returns, hashed (F2)
uint64_t sema_errors_hash(void);        // every error of the program, hashed (F2)
// lower.c: the output routines the compiler makes, named for the cache (F2)
int mir_routine_info(SymId h, SymId *put, int *kind); // 1: h is one, of that put method and kind
SymId mir_routine(SymId put, int kind);              // the routine (made now if not yet)
uint32_t mir_global_slot(SymId s);                   // a module-level variable's slot (given now if not yet)
uint64_t mir_inline_hash(SymId fn);                  // the hash of fn's kept body (0: none)
size_t mir_inline_export(SymId fn, uint8_t **out);   // fn's kept body as bytes (0: none; *out malloc'd)
int mir_inline_import(SymId fn, const uint8_t *bytes, size_t len); // kept again, as when it was lowered

// cache.c, products (study §5.3, F2): a function's machine code, kept under a key made of what
// generating it read. The key is a Merkle hash over the graph of calls checking saw: the function's
// own body, declarations and place, and the same of every function it reaches (a cycle: one node).
// What generating it asked of the whole program (a global's slot, a trap's number, a constant's
// value, a struct's layout, an inlined body) is logged with the answer and asked again before the
// product is used (registry.c). Symbols are written as their file and declaration (CacheRef).
typedef struct
{
    uint64_t path, id; // a declaration: its file (path hash) and node or specialization hash; a routine: its put's (0: none)
    uint32_t kind;     // CREF_*
    uint32_t aux;      // CREF_DECL: the symbol's kind; CREF_ROUTINE: the routine's kind
} CacheRef;
enum
{
    CREF_NONE,
    CREF_DECL,    // a function, global, constant, field or struct, by its declaration
    CREF_ROUTINE, // an output routine the compiler makes (lower.c), by its put method and kind
};
int cache_ref_of(SymId s, CacheRef *out);       // 0: s has no name that outlives this run
SymId cache_ref_sym(const CacheRef *r);         // CREF_DECL only; 0: not in this program
// fn's product, if one was kept under the key fn has now: its symbols and its bytes. 0: none.
int cache_product_find(SymId fn, const CacheRef **refs, uint32_t *nrefs, const uint8_t **blob,
                       size_t *len);
// Keeps fn's product, made in this run (symbols: as SymIds, written as CacheRefs at the save).
void cache_product_keep(SymId fn, const SymId *syms, uint32_t nsyms, const uint8_t *blob, size_t len);
void cache_product_used(SymId fn); // found and used: written back
// fn's card (check.c), kept in its product; a function main does not reach has a product that is only a
// card. Found under the key fn has now: its words, and whether there is code with it.
void cache_card_keep(SymId fn, const uint32_t *words, size_t n);
int cache_card_kept(SymId fn);  // the next build can put its body back
void cache_card_drop(SymId fn); // it must read it
size_t cache_card_find(SymId fn, const uint32_t **words, int *code);
void cache_body_kept(SymId fn); // fn's body was put back: the graph keeps what it reaches as it was
uint32_t cache_outputs(void);   // how many times something was printed while compiling

// resolve.c
void sema_declare(Unit *u);
NodeId sema_callable_params(const Unit *u, NodeId decl);

// backend/registry.c: code generation is streamed, one checked function at a time.
struct Backend;
void codegen_start(const struct Backend *backend, void *out_file, const char *path);
void codegen_restart(void); // compiled again from the start (a field `==` reads: main.c)
void codegen_begin(Unit *u);              // declarations are checked: types, prototypes
void codegen_function(Unit *u, SymId fn); // one function is checked and still in memory
void codegen_declare(SymId fn);            // fn will be generated later (a specialization)
int codegen_finish(void);                 // returns the number of errors the backend reported
int codegen_run(void); // started with no output: run the program in memory (Backend.run)
// Why `fn` could not be generated, if it could not: reported when the program needs it.
typedef struct
{
    Unit *unit;
    Token at;         // where (a copy: the body it came from may be gone)
    const char *what; // what cannot be generated yet
    const char *name; // the function's name, into the source
    int name_len;
} CodegenFailure;
// What generating a function read of the whole program (registry.c; F2): logged while a product
// is being made, and asked again before it is used. Each query's own module logs it.
enum
{
    PL_GLOBAL,    // sym: a module-level variable; a: its slot (lower.c, global_index)
    PL_TRAP,      // text: a guard's place; a: its code (trap_place)
    PL_ROUTINE,   // sym: a put method (0: the system); a: the routine's kind (lower.c)
    PL_VALUE,     // sym: a constant; a: 1 if known, b: its value (sema_comptime_value)
    PL_AGGREGATE, // sym: a constant aggregate; a: the hash of its bytes (0: none)
    PL_FIELD,     // sym: a field; a: its use (layout_field_use), b: its value
    PL_STRUCT,    // sym: a struct; a: the hash of its layout (layout_struct_digest)
    PL_INLINE,    // sym: a function; a: the hash of its kept body (0: none: a call)
    PL_ERRSET,    // sym: a function; a: the hash of the errors it returns (sema_error_set)
    PL_ERRORS,    // a: the hash of every error of the program (sema_errors)
};
int product_recording(void);
void product_log(int kind, SymId sym, uint64_t a, uint64_t b);
void product_log_text(int kind, const char *text, size_t len, uint64_t a);
void product_refuse(void); // it read something that cannot be asked again: no product
void codegen_product_counts(uint32_t *reused, uint32_t *made, uint32_t *refused);
uint32_t codegen_products_differ(void); // MODAL_CACHE_VERIFY: products unlike a fresh one
// The check of a function's body starts and ends: its product's log covers what it asks.
void codegen_check_begin(Unit *u, SymId fn);
void codegen_check_end(SymId fn);
// fn's card, when fn can be put back without its body being read (0: none); then that: its code goes in
// (0: it cannot, its body is checked). bodies: how many were checked, and how many put back.
size_t codegen_card(Unit *u, SymId fn, const uint32_t **words);
int codegen_put_back(SymId fn);
// What was made for a literal of a body put back cannot be put back (its machine code asked something that is
// answered otherwise now), and that body was not read: the program is compiled again, and this time every body
// that holds a literal is.
void diag_again(void);
void codegen_card_keep(SymId fn, const uint32_t *words, size_t n);
void codegen_body_counts(uint32_t *checked, uint32_t *back);
// An error came after a body was put back: not printed, and the program is compiled again. 0: no.
#define DIAG_REDO_LITERALS 2 // (for a literal: diag_again)
extern int diag_redo;
// Other products recorded the same way (a module-level value, F1): begin (0: not now), the index
// of a symbol in the product, finish (keep 0: drop it; the blob is malloc'd), and a kept one
// accepted (its log holds: its symbols by product_sym, its value and kept bodies returned).
int product_begin(void);
uint32_t product_sym_index(SymId s);
size_t product_finish(int keep, const void *value, size_t nvalue, const void *kept, size_t nkept, uint8_t **out,
                      const SymId **syms, uint32_t *nsyms);
int product_accept(const CacheRef *refs, uint32_t nrefs, const uint8_t *blob, size_t len, const uint8_t **value,
                   size_t *nvalue, const uint8_t **kept, size_t *nkept);
SymId product_sym(uint32_t i);
int product_verifying(void);
void product_differs(void);
void codegen_value_counts(uint32_t *reused, uint32_t *made, uint32_t *refused);
int cache_comptime_find(const Unit *u, NodeId d, const CacheRef **refs, uint32_t *nrefs, const uint8_t **blob,
                        size_t *len);
void cache_comptime_used(const Unit *u, NodeId d);
void cache_comptime_keep(const Unit *u, NodeId d, const SymId *syms, uint32_t nsyms, const uint8_t *blob,
                         size_t len);
// The values a file's module level computed, as a hash (0: not computed yet in this run).
uint64_t comptime_unit_hash(uint32_t unit);
uint32_t comptime_units_done(void); // how many files' module levels are computed so far
uint64_t layout_struct_digest(SymId s); // a struct's size, alignment and members' places and uses
const CodegenFailure *codegen_failure(SymId fn);
void codegen_failure_clear(SymId fn);

// check.c
// What a backend asks about a declaration, beyond the per-node tables.
TypeId sema_fn_ret(Unit *u, SymId fn);                   // declared return type (T_VOID if none)
TypeId sema_param_type(Unit *u, SymId fn, NodeId param); // type of one of its parameters
TypeId sema_value_type(Unit *u, SymId field_or_const);
SymId sema_body_field(TypeId t); // a struct's nameless field (its body: `*[..]T` in a vec), or 0
NodeId sema_fn_params(const Unit *u, SymId fn);      // its parameters after `self`
int sema_is_std_print(const Unit *u, SymId binding); // `x := import("std").io.print`
// Which std function a binding names: `import("std").io.print`, `import("std").sys.put`.
typedef enum
{
    STD_NONE,
    STD_PRINT,
    STD_SYS_PUT, // one byte to the system output
    STD_SYS_CALL, // a system call: its number and up to six arguments, its result (Linux)
} StdMember;
int sema_std_member(const Unit *u, SymId binding);
// The language's primitives (docs/std.md §2): predeclared names, never keywords. The checker marks
// a call to one in the call node's aux.
enum
{
    PRIM_NONE,
    PRIM_SIZEOF,  // sizeof(T or value)
    PRIM_CONVERT, // u8(x): to the call's type, wrapping
    PRIM_TRAP,    // trap(a, b, ...): its strings to the error output, then stop
    // Type queries (std.md §11): constants of the target's layout, folded where they are used.
    PRIM_ALIGNOF,  // alignof(T or value)
    PRIM_OFFSETOF, // offsetof(T.field)
    PRIM_FIELDSOF, // fieldsof(T or value): how many fields (0: not a struct)
    PRIM_TYPEID,   // typeof(T or value): a number per type of the program, no name
    PRIM_UNANY,    // T(a) with a: *any: a's *T back, checked at run time (refs[call] = T)
    PRIM_LOAD,     // load(T, p, offset): the T at p + offset bytes (the call's type is T)
    PRIM_BOUND,    // a(), with `a := f(x)`: f with the arguments computed at the binding (refs[call] = f)
};
// The text print gives a function value: `function name(param types): result`. Its length.
size_t sema_fn_text(Unit *u, SymId fn, char *buf, size_t cap);
// What the optimizer's folds (calls with every argument known, run while compiling) came to for
// fn: FOLD_NOTE_* bits; *budget is the steps one fold may take.
enum
{
    FOLD_NOTE_DONE = 1,    // a call was computed while compiling
    FOLD_NOTE_BUDGET = 2,  // a call took more steps than a fold may: left to run time
    FOLD_NOTE_REFUSED = 4, // a call did what the compiler does not run (output, a trap, ...)
    FOLD_NOTE_VALUE = 8,   // it ran to compute a value while compiling (`a := loop(u64, 1)`)
};
int comptime_fold_notes(SymId fn, uint32_t *budget);
// std's `any` (std/any.modal): a reference that carries the type of what it points to.
int sema_is_any(SymId strct);
int sema_is_type_variable(SymId s); // a module-level `T: type` with no value: no value at run time (§67)
int sema_is_generic(SymId fn);   // made once per type (docs/comptime.md §3.2): never generated itself
int sema_spec_index(SymId fn);   // a specialization's number (1 on), or 0
SymId sema_spec_generic(SymId fn); // the generic a specialization was made of, or 0
int module_reachable(SymId fn);    // can the entry reach fn, from the program's text (module.c)
void module_reachable_reset(void); // a new program: found again
int module_reachable_known(void);   // found, and good for every file loaded (module.c)
void module_tables_reset(void);    // a new compilation: what type functions and type.each made
void module_reachable_prepare(void); // found now (codegen_begin)
TypeId sema_bound_type(SymId fn, NameId name); // in specialization fn, the type `name: type` is bound to (or T_NONE)
// The functions a specialization is for (given to its `function(...)` parameters), as many as it
// takes: *out points at them, valid while the specialization lives (NULL for none); their count.
uint32_t sema_spec_functions(SymId fn, const SymId **out);
NameId sema_capture_name(SymId lit, NameId name); // a specialization's own name for a capture of lit
void sema_drain_specs(void);     // check the specializations waiting for their turn
int sema_capturing(void);        // lowering a function for the compiler to run (comptime.c)
int comptime_type_value(Unit *u, NodeId expr, TypeId *out); // the type a `type` value names, now
const char *comptime_type_value_why(void); // why the last one could not be computed
int comptime_value_u64(Unit *u, NodeId expr, uint64_t *out);
// A value the checker computed while compiling for node `id` of fn (a load's offset), or 0.
int sema_known(SymId fn, NodeId id, uint64_t *out);
// In a specialization: the value a parameter made known while compiling has (`i` of field(v, i)).
int sema_bound_value(const Unit *u, NodeId ident, uint64_t *out);
// The arm of a match a specialization takes while compiling (its subjects are known), or 0.
NodeId sema_taken_arm(SymId fn, NodeId match);
int sema_is_any_ref(TypeId t); // *any
// std's `type` (std/type.modal): what `typeof` gives. Its fields, in order: id, size, align, fields.
SymId sema_std_type(void);    // 0 when std's type is not loaded
TypeId sema_named_type(const Unit *u, NodeId id); // the type a name (`point`, `u32`) names, or T_NONE
int sema_typeof_desc(const Unit *u, NodeId call, uint64_t desc[4]); // a typeof known while compiling
int sema_typeof_field(const Unit *u, NodeId selector, uint64_t *out); // `typeof(point).size`
void sema_type_desc(TypeId t, uint64_t desc[4]);                     // the descriptor of a type
int sema_primitive(const Unit *u, NodeId call);
// The text of a `site` (AST_SITE at node id): `file:line:col: <the call as written>`.
int sema_site_text(const Unit *u, NodeId site, char *text, size_t cap);
// A type query at node `call` (sizeof, alignof, offsetof, fieldsof, typeof): its value (an
// unsized constant). 0 if call is not one.
int sema_sizeof(const Unit *u, NodeId call, uint64_t *out);
// `assert(cond)` at node `call`: 1 if call is one.
// `n` naming an unsized module-level constant (`n := 5`, docs/comptime.md §3.1): its exact value as
// 64 bits, and whether it is negative. 0 if id names no such constant.
int sema_unsized_value(const Unit *u, NodeId id, uint64_t *bits, int *negative);
void sema_check(Unit *u);
void sema_check_decls(Unit *u);  // its declarations (every file's first, context.md §63)
void sema_check_bodies(Unit *u); // its module-level values, then its bodies, callees first
void sema_kinds_reset(void); // a fresh compilation: no function facts yet
// Compile time (sema/comptime.c, docs/comptime.md step 1): module-level initializers the compiler
// runs. comptime_unit evaluates those of u (after its declarations, before its bodies).
void comptime_reset(void);
void layout_reset(void); // a new compilation: the layout caches go with the arena
void comptime_unit(Unit *u);
int sema_comptime_value(SymId s, uint64_t *out); // the value the compiler computed for s
// A string or struct value the compiler computed: its slots in the target's C layout, and for
// each slot that holds a string, its bytes (str[j] NULL: slot j is plain bytes).
typedef struct
{
    uint32_t n;
    const uint64_t *slots;
    const uint8_t *const *str;
    const uint32_t *len;
} ComptimeAggregate;
const ComptimeAggregate *sema_comptime_aggregate(SymId s); // NULL: none
uint64_t sema_comptime_aggregate_hash(SymId s);           // 0: none (products, F2)
// Checks fn's body again (quietly) and lowers it for the compiler to run; 0 if that failed.
int sema_lower_for_comptime(SymId fn);
void comptime_capture(Unit *u, SymId fn); // check.c hands it the function it just checked
// A function's kind (docs/comptime.md §2): "both", "run time  (why, where)", "compile time  (...)",
// or "" when its body was not checked. Written into buf when it says why.
const char *sema_fn_kind(SymId fn, char *buf, size_t size);
// A function's effect card (study C1): what it, or anything it calls, does that a caller can
// see. Collected for every checked body, with or without --sig. -1: its body was not checked here.
enum
{
    EFFECT_PRINTS = 1,    // print, write, std.sys.put, an `out`
    EFFECT_DEVICE = 2,    // a device register
    EFFECT_GLOBAL = 4,    // a mutable module-level variable, read or written
    EFFECT_ALLOCATES = 8, // it takes the `arena` context
    EFFECT_ERROR = 16,    // an error can come back from it
    EFFECT_STOPS = 32,    // a panic can end the program from it (division, index, assert, ...)
    EFFECT_SYSTEM = 64,   // a system call (std.sys.call): anything the system does
};
int sema_effects(SymId fn);
// Why fn has effect fx (one EFFECT_ bit): "prints, util.modal:8", "..., through 'log', ...".
int sema_effect_reason(SymId fn, int fx, char *buf, size_t size);
// The calls from outside `domain` into its functions, one at a time from *at (0 to start).
int sema_call_into(uint32_t domain, size_t *at, SymId *caller, SymId *callee);
// build.modal (study C2): the effects a domain's limit allows (EFFECT_ bits), or -1: no limit.
int module_domain_limit(uint32_t domain);
uint64_t build_config_int(const char *key, uint64_t fallback); // a setting of build.modal
#define FORK_MESSAGE_ALL UINT64_MAX
uint64_t build_fork_message(void); // `fork_message`: bytes of a branch's message a fork keeps, or "all"
int sema_exact_value(const Unit *u, NodeId id, uint64_t *bits, int *negative); // `64 * 1024`
int module_build_struct(SymId st); // a struct of std/build.modal: the compiler reads its values
void audit_use(SymId member, uint32_t domain); // --audit: `domain` uses `member` (another domain's)
void audit_print(void);
void audit_reset(void); // a program compiled again: nothing recorded
// The place a guard names (`path:line:col`, or a call as written): with trap_codes, "trap N" goes
// in the program instead and the text in the map. Writes what the program carries into out.
size_t trap_place(const char *text, size_t len, char *out, size_t cap);
const char *trap_code_text(uint32_t n); // the text of trap N, or NULL
int trap_codes_write(const char *path); // <out>.traps; 0 when there are none
void audit_call(SymId from, SymId to); // --audit: a call, inlined or not
void audit_comptime(SymId fn);         // --audit: the compiler ran fn
void audit_boundary(Unit *u, uint32_t tok, const char *text); // --audit: a boundary and its arena
// Clauses (literal patterns: `u8 fact(u8 0): 1`).
int sema_pattern(Unit *u, NodeId param, SymId owner, uint64_t *value, int loud);
// What a pattern parameter matches: one value, a range (both ends included, in the parameter's
// variant), or a string (its literal token; the bytes from sema_pattern_text).
enum
{
    PATTERN_VALUE = 1,
    PATTERN_RANGE,
    PATTERN_TEXT,
};
typedef struct
{
    int kind;
    uint64_t lo, hi; // PATTERN_VALUE: lo. PATTERN_RANGE: lo .. hi (an open range: hi is the max)
    uint32_t tok;    // PATTERN_TEXT: the string literal
} Pattern;
int sema_pattern_of(Unit *u, NodeId param, SymId owner, Pattern *out, int loud);
// Do two parameters of clauses with the same types take a value in common? (no pattern: all)
int sema_params_overlap(Unit *u, NodeId a, NodeId b, SymId owner);
int sema_pattern_span(Unit *u, NodeId param, SymId owner, Pattern *pat, uint64_t *lo, uint64_t *hi);
int sema_is_union(SymId s); // a union's struct (DECL_UNION)
void sema_union_str(SymId st, char *buf, size_t cap); // its sides, as a result writes them
int sema_arm_pattern(Unit *u, NodeId pat, TypeId type, Pattern *out); // an arm's (0: `_`, a run-time name)
NodeId sema_arm_name(Unit *u, NodeId pat, TypeId type); // a run-time name pattern: its AST_IDENT (else 0)
NodeId sema_arm_cond(Unit *u, NodeId pat);              // a condition pattern (`k > a.len:`): its expression (else 0)
// AST_MATCH aux: MATCH_LAST_FREE: the arms above cover every value but the last arm's, so the
// last needs no test (the compiler proved it).
#define MATCH_LAST_FREE 1
// MATCH_STATEMENT: written as a statement (`if c { ... }` on its own line): it may leave values
// untaken, and then does nothing for them (a warning with --warn). A value match takes them all.
#define MATCH_STATEMENT 2
// Pipe stages (std.md §14): MATCH_STAGE: made by `value.(arms)`, so a later arms stage of the
// same chain adds its arms here (every pattern stage tests the chain's head); bits 8..15 hold how
// many arms the last stage opened (a stage without a pattern continues that arm). MATCH_PARTIAL: a
// stage need not take every value. MATCH_PASS (the checker): a value stage whose untaken values go
// on as the match's value.
// AST_SIG aux: SIG_FAILS, the result says `, error` (`parse(...): u64, error`, guards.md §5).
#define SIG_FAILS 1
// SIG_NIL: the result says `, nil` (`find(...): u64, nil`): a value or nothing, the first of the
// general unions (study.md). Its representation is the one of `, error`: the value, then a word,
// 0 for the value and 1 for nil; nothing about it goes up.
#define SIG_NIL 2
// AST_DEFINE aux: DEFINE_UNREAD, `n, e := f()` with an e no line reads.
#define DEFINE_UNREAD 1
// DEFINE_ROLLBACK: a boundary whose call takes the `arena` context and lets nothing it allocates
// stay reachable: on an error the arena is put back as it was (guards.md §5 step 7).
#define DEFINE_ROLLBACK 2
int sema_fn_fails(SymId fn); // the result says `, error`
int sema_fn_nil(SymId fn);   // the result says `, nil`
int sema_fn_two(SymId fn);   // either: the result is the value, then one more word
// The errors fn can give its caller (guards.md §5 step 6): the panics (bit kind - 1), the errors it
// returns, and whether one is not known (it returns one it holds). Returns 1 when every function
// it reaches was checked (the set is whole).
int sema_error_set(SymId fn, uint8_t *panics, const uint64_t **ids, uint32_t *n, int *any);
int sema_raises_nothing(SymId fn); // no error comes out of it, and no panic
int sema_error_name(uint64_t id, char *buf, size_t cap); // `bad_input`, `panic.division`
const uint64_t *sema_errors(uint32_t *count); // every error the program can name (print(e)); no cap
void sema_errors_finish(void); // every body is checked: `if e` on a call's error against its set
void sema_forks_finish(void);  // and no branch of a fork writes what the branches share (study G1)
void sema_views_finish(void);  // and no view a call gives back outlives what it views (R69)
// A function literal's captures (context.md §60): locals of the function around it that it reads,
// passed by every call after its declared arguments.
typedef struct
{
    SymId lit;
    NameId name;
    TypeId type;
} Capture;
uint32_t sema_captures(SymId lit, Capture *out, uint32_t cap); // returns the full count
Capture *sema_captures_all(SymId lit, uint32_t *n);             // the whole list: free() it
#define MATCH_STAGE 4
#define MATCH_PARTIAL 8
#define MATCH_PASS 16
// MATCH_ERRORS: a stage on a call that can fail, `parse(s).(u64: double, error: 0)`: each arm tests
// its value or its error (sema_error_arm); what no arm takes goes on (a value passes, an error up).
#define MATCH_ERRORS 32
// MATCH_NIL (with MATCH_ERRORS): the call gives a value or nil (`find(k).(u64: ..., nil: 0)`): the
// word is the side, and `nil:` tests it as `error:` would; nothing goes up.
#define MATCH_NIL 64
enum
{
    EARM_ANY,        // `_`: everything
    EARM_ERROR,      // `error:`: any error
    EARM_NAME,       // `bad_input:` (or `nil:`): that error (*id)
    EARM_VALUE_TYPE, // `u64:` (the value's type): no error
    EARM_VALUE,      // a pattern of the value (a literal, a range, a name): no error, and it matches
};
int sema_error_arm(const Unit *u, NodeId pat, TypeId value_type, uint64_t *id);
// The panics (guards.md §5): bugs, each an error of a number of its own (std/panic.modal names
// them). A program's own errors are numbered from ERROR_FIRST on, so they never meet these.
enum
{
    PANIC_DIVISION = 1,
    PANIC_INDEX = 2,
    PANIC_ASSERT = 3,
    PANIC_ANYTYPE = 4,
    PANIC_UNHANDLED = 5,
    PANIC_RAISED = 6,
    PANIC_STACK = 7,
    ERROR_FIRST = 16,
};
// How many arms the last pattern stage of a pipe opened, in aux's high byte: 0, 1, or 2 for
// several. Only these three states decide what the next stage continues, so the count saturates
// (a raw count kept in 8 bits read 256 arms as none and 257 as one).
#define MATCH_OPEN(aux) (((aux) >> 8) & 0xff)
#define MATCH_OPEN_AUX(count) ((uint16_t)(((count) > 1 ? 2 : (count)) << 8))
// A string literal's bytes, escapes decoded; returns the length (at most cap are written).
size_t sema_pattern_text(const Unit *u, uint32_t tok, uint8_t *out, size_t cap);
SymId sema_next_clause(Unit *u, SymId fn); // tried when fn's patterns do not match; 0: none
int sema_clause_index(Unit *u, SymId fn);  // 0 for the first clause, which calls go to
TypeId sema_type_of(Unit *u, NodeId type_node, SymId owner); // a written type, quietly
int sema_is_register_block(SymId s);  // a struct whose fields have offsets (`u32 dr @ 0x00`)
uint64_t sema_device_address(SymId s); // `uart0: pl011 @ address`: the address; 0 if not a device
void sema_syntax_only(Unit *u); // for a file that is not checked: parse its bodies for errors //
                                // every name and invocation in a body leads to a declaration

// layout.c
extern const MachineTarget *const targets[]; // NULL-terminated
const MachineTarget *target_find(const char *name); // NULL if unknown
void target_set(const MachineTarget *t);
const MachineTarget *target_get(void);  // the target set, or the host's
const MachineTarget *target_host(void);              // the machine the compiler runs on
const MachineTarget *target_host_for(TargetCpu cpu); // that CPU on this machine's system
Layout type_layout(TypeId t);    // C's layout on the target
uint32_t field_offset_of(SymId field);
uint32_t layout_member_offset(SymId strct, NodeId member); // a field declaration's offset
// What the program does with a field (std.md §10): FIELD_KEPT, FIELD_UNREAD (nothing reads it: it
// has no bytes, its writes are dropped) or FIELD_CONSTANT (always *value: reads are the constant).
enum { FIELD_KEPT, FIELD_UNREAD, FIELD_CONSTANT };
int layout_field_use(SymId field, uint64_t *value);
int layout_member_gone(SymId strct, NodeId member); // that field declaration has no bytes
int layout_member_unread(SymId strct, NodeId member); // no bytes, as nothing reads it
int layout_member_compared(SymId strct, NodeId member); // `==` reads it: 1 if laid out without it already
int layout_recompile(void); // a field `==` reads was laid out without its bytes: compile again

#endif // MODAL_V2_CX_H
