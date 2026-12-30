// lower.c (v3): the checked syntax tree to MIR (see lower.h).
//
// What a value is in MIR: a number, a bool or a pointer is a register that holds it widened to
// 64 bits (a u8 is zero-extended, an i32 sign-extended, so a result goes back into its type with
// one sext/zext); a struct, an array or a slice is memory, and its register holds its address (a
// slice is two words, the address and the length). Locals that are numbers live in registers, the
// others, and the arguments being passed, in the function's frame. Everything a call needs is in
// the argument area (`arg`) and the result register.
//
// The registers are in SSA form (docs/v3-resultados.md 4j), built here with Braun et al.'s
// algorithm: a variable that is written again is a new register, a read finds the one that reaches
// it through the blocks, and a phi joins the values where paths meet. The phis are taken out
// (ssa.c) when the function is done, so nothing past the lowering sees one. r0, the result, is the
// exception: it is written where the function returns, once for each return.
//
// A function is lowered when one that calls it is reached, from `main` on: its job walks its body,
// for what it calls, and lowers it. Nothing else is lowered, and so nothing is emitted for it. The
// jobs run in any order; the numbers are given when all are done (lower_all).
#include "v3/mir/lower.h"
#include "v3/mir/gate.h"
#include "v3/mir/known.h"

#include "v3/base/blocks.h"
#include "v3/base/diag.h"
#include "v3/base/ptime.h"
#include "v3/base/region.h"
#include "v3/base/vec.h"

#include <setjmp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOWER (&regions[REGION_LOWER])
#define PROG (&regions[REGION_EMIT])
#define CHECK (&regions[REGION_CHECK])     // (what a worker's copy of the check makes)
#define LOG(w) ((w)->local ? LOWER : PROG) // (a log is copied out, tight, when its function is done)

// ---- the SSA form (docs/v3-resultados.md 4j) ----------------------------------------------------
// Braun et al. 2013: a variable (a register that more than one instruction writes) is read through
// the blocks, and a phi is made where the paths that bring it meet. A block is a run of code that
// is entered at its start and left at its end by a jump or a branch; it has its predecessors, the
// edges that enter it, and it is sealed when they are all known (a loop head is, after its back
// edge). The code is a flat array as before: a block is where it starts, and an edge is the
// instruction (the jump or the branch) that takes it. The phis live beside the code until the
// function is finished (materialize), and mir_ssa_exit takes them out of the code (ssa.c).

typedef struct Edge Edge;
struct Edge
{
    Edge *next;
    int64_t pc;   // the jump or branch that takes the edge (-1: a fall through after a branch)
    uint32_t blk; // the block it leaves
};

typedef struct Phi Phi;
typedef struct PhiUse PhiUse;
struct PhiUse
{
    Phi *phi; // a phi that has the register as an operand
    PhiUse *next;
};
struct Phi
{
    uint32_t reg, var, blk;
    uint8_t removed, filling;
    VEC(uint32_t) ops; // one for each edge of the block, in the order of its predecessors
};

typedef struct
{
    uint32_t var, reg; // the register a variable holds at the end of the block
} Def;

typedef struct
{
    uint32_t start; // the first instruction
    Edge *preds, *last;
    uint32_t npreds;
    uint8_t sealed;
    VEC(Def) defs;
    VEC(Phi *) phis;
    VEC(Phi *) incomplete; // phis made before the block was sealed
} Blk;

typedef struct
{
    int64_t pos;    // the instruction it stands at (-1: not placed yet)
    int64_t chain;  // the last instruction that names it, each holding the one before in k
    uint32_t nrefs; // how many instructions jump to it
    Edge *edges, *edges_last; // those jumps, before it is placed
    uint32_t blk;   // the block it starts, once it is placed
    uint8_t open;   // placed as a loop head: more edges come, and then seal_label
    uint8_t has_blk;
} Label;

typedef struct
{
    uint8_t var;      // written more than once: a variable, read through the blocks
    uint32_t ndefs;   // how many times it has been written (a variable: the first write is itself)
    uint32_t defblk1; // the block of its first write, plus 1
    uint32_t fwd1;    // a phi that was removed: the register that stands for it, plus 1
    uint16_t defop;   // the instruction that wrote it (a call is not renamed into r0)
    PhiUse *uses;     // the phis that read it
} RegInfo;

// What a call is given: a register, and the type of the value in memory the callee takes as its own
// (T_NONE: a number, or memory it only reads).
typedef struct
{
    uint32_t reg;
    TypeId copy;
} Given;

typedef struct // `a := f(x)`, then `a()`: f's arguments, as they were at the binding
{
    uint32_t n;
    Given given[];
} Kept;

typedef struct
{
    uint32_t tok;
    TypeId type;
    uint32_t reg; // a number: the register; anything in memory: the register of its address
    uint8_t mem;
    uint8_t mut;
    uint8_t own;   // its memory is in this function's frame
    uint8_t param; // a parameter (what it is or points to is the caller's)
    Sym *fn;       // a name bound to a function literal (`add := (x: u8): x + 1`): the literal
    const Sym *cap_of; // a capture: the literal that reads it
    uint8_t passed;    // only passed on to that literal: its name is of no use here
    const Kept *kept;  // a call bound to the name: what `a()` gives fn
} Var;

typedef struct
{
    TypeId type;
    uint32_t reg;
    uint8_t fresh; // a value in memory that only this expression holds: it may be taken, not copied
} Val;

typedef struct
{
    uint8_t reg; // 1: a variable in a register (reg); 0: memory at reg + off
    uint32_t r;
    int64_t off;
    TypeId type;
} Place;

typedef struct
{
    Sym *sym;
    TypeId type;
    uint32_t off;   // in m_bss
    uint8_t inited; // its initial value is in the init function (lower_init)
} Global;

typedef struct Trap Trap;
struct Trap
{
    Label l;
    uint32_t msg;
    Trap *next;
};

// The branch of a fork being lowered, when it may stop: where the first failure is kept, and where a
// failure of this branch goes, for the next one to run.
typedef struct
{
    uint32_t rec; // the register with the address of the record (mir.def, callf)
    int fails;    // an error can be what it keeps
    Label done;
} Branch;

// What a function gives back: a value, or the value beside a word (`T, error`: 0 or the error;
// `T, nil`: 0 or 1) in a block the caller owns: the value, then the word at `eoff`.
typedef struct
{
    TypeId ret;  // the value's type (T_VOID: none; T_ERROR: the function gives just an error)
    uint8_t two; // value and word
    uint8_t fails, nil;
    uint32_t eoff, size; // of the block
} Shape;

typedef struct
{
    const Mod *m; // the unit the body is in
    Sym *sym;
    Sym *owner;
    TypeId ret;
    VEC(MirInst) code;
    VEC(RegInfo) regs;
    VEC(Blk) blks;
    uint32_t cur;   // the block being filled
    uint32_t undef; // the register of a value nothing wrote (0: none made)
    VEC(Var) vars;
    uint32_t scope_base;
    uint32_t nframe, fp, nargs, nouts, sret;
    int dead; // what follows cannot run: nothing is emitted
    Label end;
    Trap *traps;
    Branch *branch; // of a fork, when it may stop (NULL: none)
    Shape sh;              // what this function gives back
    const Node *handled;   // the call whose error the construct around it takes (no going up)
    const Node *guard;     // the call that is a boundary: a stop below comes back as its error
    const Node *def_stage; // the stage that is the value of `n, e := ...`
    uint32_t last_block, last_e; // of the call just lowered: its block, its word
    uint32_t stage_e;            // the error of the stage just lowered
    const Node *sided;           // the node being given as a side of a union (not wrapped twice)
    struct Held *held;           // the place being found has parts that are computed once (or NULL)
    uint32_t
        result_into; // the call being lowered is a tail: its result goes to this sret (0: none)
    uint32_t last_d; // the register the last call's value came in
    VEC(uint32_t)
    boxed; // tokens of names whose address is taken (`&n`): a number there lives in memory
} Fn;

// A function is lowered by one worker, with nothing written that another one reads: what it adds to
// the program (texts, variables, messages) goes to a log of its own, and its code names them by
// their place in the log, as it does the functions it calls. The union (lower_all) walks the logs
// in the order of the functions and gives each its place in the program, the same whoever ran what,
// and when; `fix` says which instructions hold such a name.
typedef struct
{
    const uint8_t *bytes;
    uint32_t len;
    uint32_t off; // in m_data, after the union
} Text;

typedef struct
{
    const MirMsg *msgs; // (those of its own file: from the start of the function, as its place may change)
    const uint8_t *kinds;
    Text *texts;
    Global *vars; // (off: in m_bss, after the union)
    uint32_t *fix;
    uint32_t nmsgs, ntexts, nvars, nfix;
    uint32_t msg0; // where its messages start, after the union
    uint32_t file, at; // where the function is written
    uint32_t call0;    // where the ones it calls are among the edges of a program kept open
    uint8_t reads_line, reads_type; // a line, or the number of a type, is in it
    uint8_t names_errors;           // it has an err_name
    uint32_t insts;
    const char *why; // what is not covered (NULL: all is)
} FnLog;

// What a function lowered again owns (it is in its own memory, and goes away with it).
typedef struct
{
    Region mem;
    Block texts; // in m_data: those the program had not
} Own;

// A function the program reaches: made, with its job, by the first who calls it.
typedef struct Reached Reached;
typedef union
{
    Reached *fn;
    uint32_t id; // after the union
} Called;

struct Reached
{
    Sym *sym;
    Reached *next; // in its bucket
    uint32_t id;   // its number in the program, after the union (UINT32_MAX: none yet)
    // The others it calls, in the order its body does: its code names each as 1 + its place here.
    uint32_t ncalls;
    Called *calls;
    uint8_t walked; // (0: what stopped the walk of its body is in log.why)
    FnLog log;
    MirFunc mf;
    Reads *reads; // what its job read of the rest of the program (NULL: nobody asked)
    Own *own;     // (NULL: it was lowered with the whole program, and is in its memory)
    uint8_t asked; // it is to be lowered again
    uint8_t lined; // it is among those with the number of a line (Lowered.lines)
    uint32_t nread; // those whose tape the gate looked at, for this one (of a program kept open)
    uint32_t *read;
};

typedef struct Lw Lw;
typedef struct
{
    Lw *w;                      // the program's: read by the jobs, written after them
    const char *facts;          // MODAL3_FACTS: what each job read and gave is written there
    _Atomic(Reached *) *bucket; // every function reached, by its symbol
    uint32_t mask;
    Reached **order; // by number, after the union
    MirFunc *funcs;  // of the program, by number too
    Sym **syms;
    struct Lowered *kept; // the program is kept open
    int again; // ... and some of its functions are lowered again: `more`, after the first
    Reached **more;
    uint32_t nmore;
    Lw *own[TEAR_MAX_WORKERS]; // (each worker makes its own, in its own memory)
} LowerJobs;

struct Lw
{
    const Typed *t;
    const Types *ts;
    const ModuleSet *ms;
    int fold;
    int local; // a worker's: the lists below are the log of the function being lowered
    VEC(Text) texts;
    VEC(uint32_t) fix;
    jmp_buf bail;
    const char *why;
    // A job lowers a program of one function: these are that function and what it calls. The whole
    // program's are in `jobs`; the compiler's own run (lower_comptime) has them here.
    VEC(Sym *) fns;
    uint32_t *fh, fhcap; // 1 + the index of a function, by its symbol
    const LowerJobs *jobs;
    VEC(Global) globals;
    uint32_t bss_len;
    VEC(uint8_t) data;
    MirText
        *data_tab; // the texts in `data`, by hash (open addressing, a power of two; len 0: free)
    uint32_t data_cap, data_used;
    VEC(MirMsg) msgs;
    VEC(uint8_t) kinds; // of each stop in msgs
    uint32_t decl_file, decl_at; // where the function being lowered is written
    uint8_t reads_line, reads_type, names_errors; // (FnLog)
    Region *prog; // the program's memory, when what a function owns is in another
    Fn f;
    uint32_t insts;
    uint32_t done; // functions this worker walked
    uint32_t init_any;
    // the compiler's own run (lower_comptime): the program is one expression and what it reaches
    int ct;
    const Mod *ct_home;
    uint64_t fork_text; // how many bytes of a failed branch's message a fork keeps
};

typedef struct
{
    uint32_t by, to; // one function calls another (to: NOBODY, in a place nobody has)
} CallOf;
#define NOBODY UINT32_MAX

// A program kept open: what an edit needs to take the place, in it, of what was there
// (lower_again).
struct Lowered
{
    Lw w;
    LowerJobs jobs;
    MirProgram prog;
    Region order, funcs, syms, msgs, kinds, calls,
        data;                        // the tables by number, each in memory of its own
    Blocks msg_at, call_at, text_at; // the places of the last ones
    Region init;                     // of the init function, once it was made again
    uint32_t nglobals;               // whose first value it gives
    VEC(uint32_t) lines;             // the functions with the number of a line in them
    VEC(uint32_t) list;              // those that are lowered again
    const char *stuck;               // why the program is always to be lowered from nothing
};

static CallOf *kept_calls(Lowered *l)
{
    return (CallOf *)(void *)l->calls.base;
}

static void kept_notes(Lowered *l, Reached *f)
{
    if (f->log.reads_line && !f->lined)
    {
        f->lined = 1;
        VEC_PUSH(PROG, &l->lines, f->id);
    }
    l->stuck = f->log.reads_type ? "the program has the number of a type" : l->stuck;
}

static Region *prog_of(const Lw *w)
{
    return w->prog ? w->prog : PROG;
}

// ---- stopping at what is not covered ------------------------------------------------------------

static _Noreturn void unsupported(Lw *w, const char *what)
{
    w->why = what;
    longjmp(w->bail, 1);
}

// The same, naming the kind of the node that is not covered ("a statement: Match").
static _Noreturn void unsupported_node(Lw *w, const char *what, const Node *n)
{
    char *text = REGION_NEW(PROG, char, 96);
    snprintf(text, 96, "%s: %s", what, ast_kinds[n->kind].name);
    unsupported(w, text);
}

// ---- types --------------------------------------------------------------------------------------

static int is_mem(const Lw *w, TypeId t)
{
    if (t == T_STR)
    {
        return 1;
    }
    TypeKind k = type_kind(w->ts, t);
    return k == T_STRUCT || k == T_ARRAY || k == T_SLICE || k == T_DYN || k == T_DYN_MUT;
}

static int is_slice(const Lw *w, TypeId t)
{
    return t == T_STR || type_kind(w->ts, t) == T_DYN || type_kind(w->ts, t) == T_DYN_MUT ||
           type_kind(w->ts, t) == T_SLICE;
}

static int is_scalar(const Lw *w, TypeId t)
{
    return (type_is_int(t) && t != T_INT_LIT) || t == T_BOOL || t == T_ERROR ||
           type_kind(w->ts, t) == T_PTR;
}

static int is_signed(TypeId t)
{
    return t == T_I8 || t == T_I16 || t == T_I32 || t == T_I64 || t == T_INT;
}

static int bits_of(TypeId t)
{
    switch (t)
    {
    case T_BOOL:
    case T_U8:
    case T_I8:
        return 8;
    case T_U16:
    case T_I16:
        return 16;
    case T_U32:
    case T_I32:
    case T_INT:
        return 32;
    default:
        return 64;
    }
}

static uint32_t size_of(Lw *w, TypeId t)
{
    uint32_t n = typed_size(w->t, t);
    if (!n && type_kind(w->ts, t) != T_STRUCT) // (an empty struct is a type of no bytes)
    {
        unsupported(w, "a type with no size");
    }
    return n;
}

// ---- the function being built -------------------------------------------------------------------

static uint32_t reg_new(Lw *w)
{
    VEC_PUSH(LOWER, &w->f.regs, ((RegInfo){0}));
    return w->f.regs.len - 1;
}

// The register that stands for `r`: a phi that was removed is the value it was found to be.
static uint32_t resolve(const Lw *w, uint32_t r)
{
    while (w->f.regs.data[r].fwd1)
    {
        r = w->f.regs.data[r].fwd1 - 1;
    }
    return r;
}

// ---- blocks, variables and phis -----------------------------------------------------------------

static uint32_t blk_new(Lw *w, int sealed)
{
    Blk b = {0};
    b.start = w->f.code.len;
    b.sealed = (uint8_t)sealed;
    VEC_PUSH(LOWER, &w->f.blks, b);
    return w->f.blks.len - 1;
}

// An edge into `blk` from block `from`, taken by the instruction at `pc` (-1: a fall through).
static void blk_edge(Lw *w, uint32_t blk, int64_t pc, uint32_t from)
{
    Edge *e = REGION_NEW(LOWER, Edge, 1);
    *e = (Edge){NULL, pc, from};
    Blk *b = &w->f.blks.data[blk];
    if (b->last)
    {
        b->last->next = e;
    }
    else
    {
        b->preds = e;
    }
    b->last = e;
    b->npreds++;
}

static int def_find(const Blk *b, uint32_t var, uint32_t *reg)
{
    for (uint32_t i = b->defs.len; i-- > 0;)
    {
        if (b->defs.data[i].var == var)
        {
            *reg = b->defs.data[i].reg;
            return 1;
        }
    }
    return 0;
}

static void write_var(Lw *w, uint32_t var, uint32_t blk, uint32_t reg)
{
    Blk *b = &w->f.blks.data[blk];
    for (uint32_t i = b->defs.len; i-- > 0;)
    {
        if (b->defs.data[i].var == var)
        {
            b->defs.data[i].reg = reg;
            return;
        }
    }
    VEC_PUSH(LOWER, &b->defs, ((Def){var, reg}));
}

// The register for a value nothing wrote (the path is one the program cannot take, or it reads a
// variable it never gave a value): materialize makes it a const 0 at the entry.
static uint32_t undef_reg(Lw *w)
{
    if (!w->f.undef)
    {
        w->f.undef = reg_new(w);
    }
    return w->f.undef;
}

static void add_use(Lw *w, uint32_t reg, Phi *p)
{
    PhiUse *u = REGION_NEW(LOWER, PhiUse, 1);
    *u = (PhiUse){p, w->f.regs.data[reg].uses};
    w->f.regs.data[reg].uses = u;
}

static Phi *phi_new(Lw *w, uint32_t blk, uint32_t var)
{
    Phi *p = REGION_ZNEW(LOWER, Phi, 1);
    p->reg = reg_new(w);
    p->var = var;
    p->blk = blk;
    VEC_PUSH(LOWER, &w->f.blks.data[blk].phis, p);
    return p;
}

static uint32_t read_var(Lw *w, uint32_t var, uint32_t blk);

// A phi whose operands are all one value (or itself) is that value (Braun et al., 2013, 3.2.1).
// When they are different registers that all hold the same constant, the phi is that constant.
// Returns the register that stands for the phi.
static uint32_t phi_trivial(Lw *w, Phi *p)
{
    if (p->removed)
    {
        return resolve(w, p->reg);
    }
    if (p->filling) // its operands are still being read: it is not known yet what it is
    {
        return p->reg;
    }
    uint32_t same = UINT32_MAX;
    int trivial = 1;
    for (uint32_t i = 0; i < p->ops.len && trivial; i++)
    {
        uint32_t o = resolve(w, p->ops.data[i]);
        if (o == p->reg || o == same)
        {
            continue;
        }
        if (same != UINT32_MAX)
        {
            trivial = 0;
        }
        same = o;
    }
    if (!trivial)
    {
        return p->reg;
    }
    if (same == UINT32_MAX)
    {
        same = undef_reg(w);
    }
    p->removed = 1;
    w->f.regs.data[p->reg].fwd1 = same + 1;
    // the phis that read it read `same` now, and may have become trivial
    uint32_t n = 0;
    for (PhiUse *u = w->f.regs.data[p->reg].uses; u; u = u->next)
    {
        n++;
    }
    Phi **users = REGION_NEW(LOWER, Phi *, n + 1);
    n = 0;
    for (PhiUse *u = w->f.regs.data[p->reg].uses, *next; u; u = next)
    {
        next = u->next;
        if (u->phi != p && !u->phi->removed)
        {
            users[n++] = u->phi;
            u->next = w->f.regs.data[same].uses;
            w->f.regs.data[same].uses = u;
        }
    }
    w->f.regs.data[p->reg].uses = NULL;
    for (uint32_t i = 0; i < n; i++)
    {
        phi_trivial(w, users[i]);
    }
    return resolve(w, same);
}

// The operands of a phi in a sealed block: the variable as each predecessor has it.
static uint32_t phi_complete(Lw *w, Phi *p)
{
    p->filling = 1;
    for (const Edge *e = w->f.blks.data[p->blk].preds; e; e = e->next)
    {
        uint32_t o = read_var(w, p->var, e->blk);
        VEC_PUSH(LOWER, &p->ops, o);
        add_use(w, o, p);
    }
    p->filling = 0;
    return phi_trivial(w, p);
}

// What the variable `var` holds at the end of block `blk`. A run of blocks with one predecessor
// each is walked, not recursed into, and every block of it remembers the answer.
static uint32_t read_var(Lw *w, uint32_t var, uint32_t blk)
{
    uint32_t b = blk, val;
    for (;;)
    {
        uint32_t r;
        if (def_find(&w->f.blks.data[b], var, &r))
        {
            val = resolve(w, r);
            break;
        }
        const Blk *B = &w->f.blks.data[b];
        if (!B->sealed) // the predecessors are not all known: a phi to be completed at the seal
        {
            Phi *p = phi_new(w, b, var);
            VEC_PUSH(LOWER, &w->f.blks.data[b].incomplete, p);
            val = p->reg;
            write_var(w, var, b, val);
            break;
        }
        if (B->npreds == 0)
        {
            val = undef_reg(w);
            break;
        }
        if (B->npreds == 1)
        {
            b = B->preds->blk;
            continue;
        }
        Phi *p = phi_new(w, b, var);
        write_var(w, var, b, p->reg); // (a loop back to this block finds the phi)
        val = phi_complete(w, p);
        break;
    }
    for (uint32_t x = blk; x != b; x = w->f.blks.data[x].preds->blk)
    {
        write_var(w, var, x, val);
    }
    write_var(w, var, b, val);
    return val;
}

static void seal_block(Lw *w, uint32_t b)
{
    for (uint32_t i = 0; i < w->f.blks.data[b].incomplete.len; i++)
    {
        Phi *p = w->f.blks.data[b].incomplete.data[i];
        uint32_t v = phi_complete(w, p);
        if (v != p->reg)
        {
            write_var(w, p->var, b, v);
        }
    }
    w->f.blks.data[b].sealed = 1;
}

// A register that more than one instruction writes is a variable: a write makes it a new register
// (its first, itself), and a read is the one that reaches the block (read_var).
static void reg_mut(Lw *w, uint32_t r)
{
    RegInfo *ri = &w->f.regs.data[r];
    if (!ri->var)
    {
        ri->var = 1;
        if (ri->ndefs > 0) // what it already holds (a parameter, a value computed) is its first
        {
            write_var(w, r, ri->defblk1 - 1, r);
        }
    }
}

// The register an instruction that writes `d` writes.
static uint32_t def(Lw *w, uint32_t d)
{
    Fn *f = &w->f;
    if (d == 0) // the result register is written where the function returns, as many times as it returns
    {
        return 0;
    }
    if (!f->regs.data[d].var && f->regs.data[d].ndefs > 0)
    {
        reg_mut(w, d); // written a second time: from now on it is read through the blocks
    }
    if (!f->regs.data[d].var)
    {
        f->regs.data[d].ndefs = 1;
        f->regs.data[d].defblk1 = f->cur + 1;
        return d;
    }
    uint32_t n = d;
    if (f->regs.data[d].ndefs > 0)
    {
        n = reg_new(w);
    }
    if (!f->regs.data[d].ndefs)
    {
        f->regs.data[d].defblk1 = f->cur + 1;
    }
    f->regs.data[d].ndefs++;
    write_var(w, d, f->cur, n);
    return n;
}

// The register that holds `r` here: a variable's current value, a removed phi's replacement.
static uint32_t use(Lw *w, uint32_t r)
{
    if (w->f.regs.data[r].var && !w->f.dead)
    {
        return read_var(w, r, w->f.cur);
    }
    return resolve(w, r);
}

static int64_t emit(Lw *w, MirOp op, uint32_t d, uint32_t a, uint32_t b, int64_t k)
{
    if (w->f.dead)
    {
        return -1;
    }
    const MirInfo *mi = &mir_info[op];
    if (mi->role[1] == MIR_ROLE_R)
    {
        a = use(w, a);
    }
    if (mi->role[2] == MIR_ROLE_R)
    {
        b = use(w, b);
    }
    if (mi->role[0] == MIR_ROLE_W)
    {
        d = def(w, d);
        w->f.regs.data[d].defop = (uint16_t)op;
    }
    VEC_PUSH(LOWER, &w->f.code, ((MirInst){(uint16_t)op, (int32_t)d, (int32_t)a, (int32_t)b, k}));
    return (int64_t)w->f.code.len - 1;
}

static uint32_t konst(Lw *w, int64_t v)
{
    uint32_t d = reg_new(w);
    emit(w, MIR_const, d, 0, 0, v);
    return d;
}

// A value computed by `op` from registers.
static uint32_t op_val(Lw *w, MirOp op, uint32_t a, uint32_t b, int64_t k)
{
    uint32_t d = reg_new(w);
    emit(w, op, d, a, b, k);
    return d;
}

// Writes `src` into the variable `dst`: from here on it holds the register `src` holds (no code).
static void assign(Lw *w, uint32_t dst, uint32_t src)
{
    if (w->f.dead || dst == src)
    {
        return;
    }
    if (dst == 0) // the result: a write at the return
    {
        emit(w, MIR_move, 0, src, 0, 0);
        return;
    }
    uint32_t s = use(w, src);
    reg_mut(w, dst);
    RegInfo *ri = &w->f.regs.data[dst];
    if (!ri->ndefs)
    {
        ri->defblk1 = w->f.cur + 1;
    }
    ri->ndefs++;
    write_var(w, dst, w->f.cur, s);
}

static void label_init(Label *l)
{
    *l = (Label){0};
    l->pos = -1;
    l->chain = -1;
}

static void label_ref(Lw *w, Label *l, int64_t at)
{
    if (at < 0)
    {
        return;
    }
    l->nrefs++;
    if (l->pos >= 0) // a back edge: the label is a loop head that is still open
    {
        if (!l->has_blk || !l->open)
        {
            unsupported(w, "an edge back to a label that is not an open loop head");
        }
        blk_edge(w, l->blk, at, w->f.cur);
        w->f.code.data[at].k = l->pos;
        return;
    }
    Edge *e = REGION_NEW(LOWER, Edge, 1);
    *e = (Edge){NULL, at, w->f.cur};
    if (l->edges_last)
    {
        l->edges_last->next = e;
    }
    else
    {
        l->edges = e;
    }
    l->edges_last = e;
    w->f.code.data[at].k = l->chain;
    l->chain = at;
}

static void jump(Lw *w, Label *l)
{
    label_ref(w, l, emit(w, MIR_jump, 0, 0, 0, 0));
    w->f.dead = 1;
}

// A branch on registers, to `l`.
static void branch(Lw *w, MirOp op, uint32_t a, uint32_t b, Label *l)
{
    int64_t at = emit(w, op, 0, a, b, 0);
    if (at < 0)
    {
        return;
    }
    label_ref(w, l, at);
    uint32_t from = w->f.cur, next = blk_new(w, 1); // what follows is a block of its own
    blk_edge(w, next, -1, from);
    w->f.cur = next;
}

// Here the label's position is set, and a block starts if any jump comes to it. A loop head is
// left open (more edges come): seal_label closes it after its back edge.
static void place_as(Lw *w, Label *l, int loop)
{
    Fn *f = &w->f;
    if (!f->dead && (l->nrefs > 0 || loop))
    {
        jump(w, l); // the way in from above is a jump like the others (ssa.c drops it if it is the next)
    }
    l->pos = f->code.len;
    for (int64_t c = l->chain; c >= 0;)
    {
        int64_t next = f->code.data[c].k;
        f->code.data[c].k = l->pos;
        c = next;
    }
    l->chain = -1;
    if (l->nrefs > 0)
    {
        uint32_t b = blk_new(w, !loop);
        Blk *B = &f->blks.data[b];
        B->preds = l->edges;
        B->last = l->edges_last;
        B->npreds = l->nrefs;
        l->edges = l->edges_last = NULL;
        l->blk = b;
        l->has_blk = 1;
        l->open = (uint8_t)loop;
        f->cur = b;
        f->dead = 0;
    }
}

static void place(Lw *w, Label *l)
{
    place_as(w, l, 0);
}

// The edges into a loop head are all there: its phis get their operands.
static void seal_label(Lw *w, Label *l)
{
    if (l->has_blk && l->open)
    {
        seal_block(w, l->blk);
        l->open = 0;
    }
}

// A stop: the check jumps to a stub at the end of the function that says why.
static Label *trap_label(Lw *w, int kind,
                         MirMsg text) // kind: 1 division, 2 index, 5 unhandled
{
    Trap *t = REGION_NEW(LOWER, Trap, 1);
    label_init(&t->l);
    t->msg = w->msgs.len;
    VEC_PUSH(LOG(w), &w->msgs, text);
    VEC_PUSH(LOG(w), &w->kinds, (uint8_t)kind);
    t->next = w->f.traps;
    w->f.traps = t;
    return &t->l;
}

// "path:line:col: what\n" for the token `tok` of the unit being lowered.
static MirMsg site_text(const Lw *w, uint32_t tok, const char *what)
{
    const Mod *m = w->f.m;
    return (MirMsg){what, m->file, tok_at(m->unit.toks, tok)->start};
}

// The number of a type: it comes from the order in which all the types of the program were made.
static int64_t type_number(Lw *w, TypeId t)
{
    w->reads_type = 1;
    return typed_type_number(w->t, t);
}

// A text made in memory of the caller: a message is read long after it is gone.
static const char *kept_text(const char *s)
{
    size_t n = strlen(s) + 1;
    return memcpy(REGION_NEW(PROG, char, n), s, n);
}

static MirMsg plain_text(const char *what)
{
    return (MirMsg){what, MIR_NO_PLACE, 0};
}

static uint32_t frame_alloc(Lw *w, uint32_t size, uint32_t align)
{
    Fn *f = &w->f;
    if (align < 1)
    {
        align = 1;
    }
    f->nframe = (f->nframe + align - 1) / align * align;
    uint32_t off = f->nframe;
    f->nframe += size;
    if (f->nframe >= 0x7fffffffu)
    {
        unsupported(w, "a frame over 2 GB");
    }
    return off;
}

// The address of a new slot of the frame for a value of `type`.
static uint32_t slot_addr(Lw *w, TypeId type)
{
    uint32_t off = frame_alloc(w, size_of(w, type), typed_align(w->t, type));
    return op_val(w, MIR_addi, w->f.fp, 0, off);
}

// ---- data ---------------------------------------------------------------------------------------

static uint32_t data_hash(const uint8_t *p, uint32_t n)
{
    uint64_t h = 1469598103934665603ULL; // FNV-1a
    for (uint32_t i = 0; i < n; i++)
    {
        h = (h ^ p[i]) * 1099511628211ULL;
    }
    return (uint32_t)(h ^ (h >> 32));
}

// The slot of a text, or the free one where it would be.
static uint32_t data_slot(const Lw *w, const uint8_t *bytes, uint32_t len)
{
    uint32_t k = data_hash(bytes, len) & (w->data_cap - 1);
    while (w->data_tab[k].len &&
           (w->data_tab[k].len != len || memcmp(w->data.data + w->data_tab[k].off, bytes, len)))
    {
        k = (k + 1) & (w->data_cap - 1);
    }
    return k;
}

static uint32_t data_add(Lw *w, const uint8_t *bytes, uint32_t len);

// The offset in m_data of a text; the same text twice is kept once.
static uint32_t data_intern(Lw *w, const uint8_t *bytes, uint32_t len)
{
    if (len == 0)
    {
        return 0; // an empty text has no bytes to keep: any offset serves
    }
    if (w->local)
    {
        uint8_t *kept = REGION_NEW(PROG, uint8_t, len); // (the caller's may be a buffer of its own)
        memcpy(kept, bytes, len);
        VEC_PUSH(LOWER, &w->texts, ((Text){kept, len, 0}));
        return w->texts.len; // 1 + its place in the log
    }
    if (w->data_used * 2 >= w->data_cap) // grow, and place the texts again
    {
        uint32_t cap = w->data_cap ? w->data_cap * 2 : 64;
        MirText *tab = REGION_NEW(prog_of(w), MirText, cap);
        memset(tab, 0, sizeof(MirText) * cap);
        for (uint32_t i = 0; i < w->data_cap; i++)
        {
            MirText s = w->data_tab[i];
            if (s.len)
            {
                uint32_t k = data_hash(w->data.data + s.off, s.len) & (cap - 1);
                while (tab[k].len)
                {
                    k = (k + 1) & (cap - 1);
                }
                tab[k] = s;
            }
        }
        w->data_tab = tab;
        w->data_cap = cap;
    }
    uint32_t k = data_slot(w, bytes, len);
    if (w->data_tab[k].len)
    {
        return w->data_tab[k].off;
    }
    uint32_t at = data_add(w, bytes, len);
    w->data_tab[k] = (MirText){at, len};
    w->data_used++;
    return at;
}

// ---- values -------------------------------------------------------------------------------------

static MirOp load_op(TypeId t)
{
    switch (t)
    {
    case T_BOOL:
    case T_U8:
        return MIR_ld8u;
    case T_I8:
        return MIR_ld8s;
    case T_U16:
        return MIR_ld16u;
    case T_I16:
        return MIR_ld16s;
    case T_U32:
        return MIR_ld32u;
    case T_I32:
    case T_INT:
        return MIR_ld32s;
    default:
        return MIR_load;
    }
}

static MirOp store_op(uint32_t size)
{
    return size == 1 ? MIR_st8 : size == 2 ? MIR_st16 : size == 4 ? MIR_st32 : MIR_store;
}

// A result computed in 64 bits, put back in its type.
static uint32_t fit_to(Lw *w, uint32_t r, TypeId t)
{
    int bits = bits_of(t);
    if (bits >= 64 || !type_is_int(t))
    {
        return r;
    }
    return op_val(w, is_signed(t) ? MIR_sext : MIR_zext, r, 0, bits);
}

static Place place_reg(uint32_t r, TypeId t)
{
    return (Place){1, r, 0, t};
}

static Place place_mem(uint32_t r, int64_t off, TypeId t)
{
    return (Place){0, r, off, t};
}

static uint32_t place_addr(Lw *w, Place p)
{
    if (p.reg)
    {
        unsupported(w, "the address of a variable in a register");
    }
    return p.off ? op_val(w, MIR_addi, p.r, 0, p.off) : p.r;
}

static void check_offset(Lw *w, int64_t off)
{
    if (off < -0x7fffffff || off > 0x7fffffff)
    {
        unsupported(w, "an offset over 2 GB");
    }
}

static Val place_load(Lw *w, Place p)
{
    if (p.reg)
    {
        return (Val){p.type, use(w, p.r), 0};
    }
    if (is_mem(w, p.type))
    {
        return (Val){p.type, place_addr(w, p), 0};
    }
    check_offset(w, p.off);
    uint32_t d = reg_new(w);
    emit(w, load_op(p.type), d, p.r, 0, p.off);
    return (Val){p.type, d, 0};
}

static void copy_mem(Lw *w, uint32_t dst, uint32_t src, uint32_t size)
{
    if (size)
    {
        emit(w, MIR_copy, 0, dst, src, size);
    }
}

// An array (or a pointer to one) given where a slice is taken: the slice over it.
static Val coerce_to(Lw *w, Val v, TypeId want)
{
    if (want == T_NONE || !is_slice(w, want) || is_slice(w, v.type))
    {
        return v;
    }
    TypeId at = v.type;
    if (type_kind(w->ts, at) == T_PTR)
    {
        at = (TypeId)type_ref(w->ts, at);
    }
    if (type_kind(w->ts, at) != T_ARRAY)
    {
        return v;
    }
    uint32_t slot = slot_addr(w, T_STR);
    emit(w, MIR_store, 0, slot, v.reg, 0);
    emit(w, MIR_store, 0, slot, konst(w, type_len(w->ts, at)), 8);
    return (Val){want, slot, 1};
}

static void place_store(Lw *w, Place p, Val v)
{
    v = coerce_to(w, v, p.type);
    if (p.reg)
    {
        assign(w, p.r, v.reg);
        return;
    }
    if (is_mem(w, p.type))
    {
        copy_mem(w, place_addr(w, p), v.reg, size_of(w, p.type));
        return;
    }
    check_offset(w, p.off);
    emit(w, store_op(size_of(w, p.type)), 0, p.r, v.reg, p.off);
}

static Val void_val(void)
{
    return (Val){T_VOID, 0, 0};
}

// ---- names --------------------------------------------------------------------------------------

static int same_tok(Lw *w, const Mod *m, uint32_t a, uint32_t b)
{
    uint32_t la, lb;
    const char *x = typed_text(w->t, m, a, &la), *y = typed_text(w->t, m, b, &lb);
    return la == lb && !memcmp(x, y, la);
}

static Var *var_find(Lw *w, uint32_t tok)
{
    for (int i = (int)w->f.vars.len - 1; i >= 0; i--)
    {
        if (!w->f.vars.data[i].passed && same_tok(w, w->f.m, w->f.vars.data[i].tok, tok))
        {
            return &w->f.vars.data[i];
        }
    }
    return NULL;
}

// The value here of what a literal captures: what this function was given to pass on, or (where the
// literal is written) the local of that name.
static Var *var_hidden(Lw *w, const TypedHidden *h)
{
    for (uint32_t i = 0; i < w->f.vars.len; i++)
    {
        Var *v = &w->f.vars.data[i];
        if (v->cap_of == h->lit && v->tok == h->tok)
        {
            return v;
        }
    }
    return h->lit->unit == w->f.m->id ? var_find(w, h->tok) : NULL;
}

// A parameter its function was made for (a type, a function): known while compiling, not passed.
static int param_is_known(const Lw *w, const Sym *fn, const Node *p)
{
    return typed_param_is_type(w->t, fn, p) || typed_param_function(w->t, fn, p) != NULL;
}

static int is_word(Lw *w, uint32_t tok, const char *word)
{
    return typed_tok_is(w->t, w->f.m, tok, word);
}

static Var *var_push(Lw *w, uint32_t tok, TypeId type, uint32_t reg, int mem, int mut)
{
    VEC_PUSH(LOWER, &w->f.vars,
             ((Var){.tok = tok, .type = type, .reg = reg, .mem = (uint8_t)mem, .mut = (uint8_t)mut, .own = (uint8_t)mem}));
    // A parameter that is written: who copied it keeps what it was, so its name is not the register
    // it came in.
    if (mut && !mem && reg && reg <= w->f.nargs)
    {
        const uint32_t var = reg_new(w);
        assign(w, var, reg);
        w->f.vars.data[w->f.vars.len - 1].reg = var;
    }
    else if (mut)
    {
        reg_mut(w, reg);
    }
    return &w->f.vars.data[w->f.vars.len - 1];
}

// ---- constants ----------------------------------------------------------------------------------

typedef struct
{
    const Mod *m;
    int found;
} Fraction;

static unsigned fraction_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Fraction *f = ctx;
    const Token *t = n->kind == AST_NumberLit ? tok_at(f->m->unit.toks, n->tok) : NULL;
    f->found |= t && memchr(f->m->unit.src + t->start, '.', t->len) != NULL;
    return 0;
}

// A constant whose value is not an integer of 64 bits.
static _Noreturn void not_exact(Lw *w, const Node *n)
{
    Fraction f = {w->f.m, 0};
    ast_walk(n, fraction_visit, &f);
    unsupported(w, f.found ? "a fractional number" : "an unsized constant over 64 bits");
}

static Val konst_val(Lw *w, int64_t v, TypeId t)
{
    return (Val){t, konst(w, v), 0};
}

// The value of an expression the check typed as an unsized constant, as the type it is used as.
static Val const_expr(Lw *w, const Node *n, TypeId want)
{
    int64_t v;
    int above = 0;
    if (!typed_exact(w->t, w->f.m, n, &v, &above))
    {
        not_exact(w, n);
    }
    TypeId t = want;
    if (!type_is_int(t) || t == T_INT_LIT)
    {
        t = above ? T_U64 : T_I64;
    }
    return konst_val(w, v, t);
}

// The text of a string literal as bytes (escapes read), in the region of the program.
static uint8_t *string_bytes(Lw *w, const Node *n, uint32_t *len)
{
    uint32_t tl;
    const char *s = typed_text(w->t, w->f.m, n->tok, &tl);
    uint8_t *out = REGION_NEW(PROG, uint8_t, tl + 1);
    uint32_t k = 0;
    for (uint32_t i = 1; i + 1 < tl; i++)
    {
        char c = s[i];
        if (c == '\\' && i + 2 < tl + 1)
        {
            char e = s[++i];
            c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? 0 : e;
        }
        out[k++] = (uint8_t)c;
    }
    *len = k;
    return out;
}

static uint32_t data_addr(Lw *w, uint32_t off)
{
    uint32_t d = reg_new(w);
    emit(w, MIR_data, d, 0, 0, off);
    return d;
}

static uint32_t bss_addr(Lw *w, uint32_t off)
{
    uint32_t d = reg_new(w);
    emit(w, MIR_bss, d, 0, 0, off);
    return d;
}

// A string literal as a slice in a new slot of the frame.
static Val bytes_val(Lw *w, const uint8_t *bytes, uint32_t len)
{
    uint32_t off = data_intern(w, bytes, len);
    uint32_t slot = slot_addr(w, T_STR);
    emit(w, MIR_store, 0, slot, data_addr(w, off), 0);
    emit(w, MIR_store, 0, slot, konst(w, len), 8);
    return (Val){T_STR, slot, 1};
}

// The place of a call as text, `path:line:col: f(args)`: what the compiler gives a `site` parameter.
static Val site_val(Lw *w, const Node *call)
{
    const Mod *m = w->f.m;
    uint32_t tok = call->Call.callee->tok;
    const Token *t = &m->unit.toks[tok];
    const char *from = m->unit.src + t->start, *to = from + t->len;
    const Token *open = t + 1;
    if (open->kind == TOK_LPAREN && open->match)
    {
        to = m->unit.src + m->unit.toks[open->match].start + 1;
    }
    uint32_t line, col;
    w->reads_line = 1;
    typed_position(w->t, m, t->start, &line, &col);
    size_t n = strlen(m->unit.path) + (size_t)(to - from) + 32;
    char *s = REGION_NEW(PROG, char, n);
    int k = snprintf(s, n, "%s:%u:%u: %.*s", m->unit.path, line, col, (int)(to - from), from);
    return bytes_val(w, (const uint8_t *)s, (uint32_t)k);
}

static Val string_val(Lw *w, const Node *n)
{
    uint32_t len;
    uint8_t *bytes = string_bytes(w, n, &len);
    return bytes_val(w, bytes, len);
}

// ---- the functions the program holds ------------------------------------------------------------

static uint32_t fn_slot(const Lw *w, const Sym *s)
{
    uint32_t h = (uint32_t)(((uint64_t)(uintptr_t)s >> 4) * 0x9E3779B97F4A7C15ull >> 32) & (w->fhcap - 1);
    while (w->fh[h] && w->fns.data[w->fh[h] - 1] != s)
    {
        h = (h + 1) & (w->fhcap - 1);
    }
    return h;
}

static _Atomic(Reached *) *bucket_of(const LowerJobs *j, const Sym *s)
{
    uint64_t h = ((uint64_t)(uintptr_t)s >> 4) * 0x9E3779B97F4A7C15ull;
    return &j->bucket[(uint32_t)(h >> 32) & j->mask];
}

// The function's record, made if it is not there (*fresh: by this call, and its job is still to be
// run). Two workers may ask for the same function, and the exchange lets one of them make it.
static Reached *reached(const LowerJobs *j, Region *prog, Sym *s, int *fresh)
{
    _Atomic(Reached *) *at = bucket_of(j, s);
    Reached *first = atomic_load_explicit(at, memory_order_acquire), *seen = NULL, *made = NULL;
    for (*fresh = 0;;)
    {
        for (Reached *f = first; f != seen; f = f->next)
        {
            if (f->sym == s)
            {
                return f;
            }
        }
        if (!made)
        {
            made = REGION_ZNEW(prog, Reached, 1);
            made->sym = s;
            made->id = UINT32_MAX;
            made->reads = j->facts && !j->again ? typed_reads_new() : NULL;
        }
        made->next = seen = first;
        if (atomic_compare_exchange_weak_explicit(at, &first, made, memory_order_release,
                                                  memory_order_acquire))
        {
            *fresh = 1;
            return made;
        }
    }
}

static Reached *reached_by(const LowerJobs *j, const Sym *s)
{
    Reached *f = atomic_load_explicit(bucket_of(j, s), memory_order_relaxed);
    while (f && f->sym != s)
    {
        f = f->next;
    }
    return f;
}

static uint32_t fn_index(Lw *w, Sym *s)
{
    if (w->jobs) // (the init function's calls: every function has its number)
    {
        const Reached *f = reached_by(w->jobs, s);
        return f ? f->id : UINT32_MAX;
    }
    uint32_t at = w->fhcap ? w->fh[fn_slot(w, s)] : 0;
    return at ? at - 1 : UINT32_MAX;
}

static uint32_t fn_add(Lw *w, Sym *s)
{
    uint32_t i = fn_index(w, s);
    if (i != UINT32_MAX)
    {
        return i;
    }
    VEC_PUSH(LOG(w), &w->fns, s);
    if (w->fns.len * 2 > w->fhcap)
    {
        free(w->fh);
        w->fhcap = w->fhcap ? w->fhcap * 2 : 64;
        w->fh = calloc(w->fhcap, sizeof(uint32_t));
        for (uint32_t k = 0; k < w->fns.len; k++)
        {
            if (w->fns.data[k])
            {
                w->fh[fn_slot(w, w->fns.data[k])] = k + 1;
            }
        }
    }
    else
    {
        w->fh[fn_slot(w, s)] = w->fns.len;
    }
    return w->fns.len - 1;
}

static int count_nodes(const Node *n)
{
    int k = 0;
    for (; n; n = n->next)
    {
        k++;
    }
    return k;
}

static int least_args(const Node *params)
{
    int n = 0, k = 0;
    for (const Node *p = params; p; p = p->next)
    {
        k++;
        if (!p->Param.deflt || (p->flags & AST_F_PATTERN))
        {
            n = k;
        }
    }
    return n;
}

static int takes_count(Lw *w, Sym *fn, int argc)
{
    const Node *params = typed_fn_params(w->t, fn);
    int arity = count_nodes(params);
    return argc == arity || (argc < arity && argc >= least_args(params));
}

// The definition a call names: the one the check chose (it told them apart by their types), or
// the only one of its overloads that takes that many arguments.
static Sym *pick_overload(Lw *w, const Node *call, Sym *first, int argc)
{
    Sym *chosen = typed_ref(w->t, call);
    if (chosen && chosen->kind == SYM_METHOD)
    {
        return chosen;
    }
    Sym *found = NULL;
    for (Sym *s = first; s; s = s->next_overload)
    {
        if (s->kind == SYM_METHOD && takes_count(w, s, argc))
        {
            if (found)
            {
                unsupported(w, "overloads told apart by their types");
            }
            found = s;
        }
    }
    return found;
}

typedef enum
{
    CALL_FN,
    CALL_PRINT,
    CALL_WRITE,
    CALL_CONVERT,
    CALL_SYSPUT,
    CALL_ASSERT, // the compiler's own run: std's assert, as a stop
    CALL_SYSCALL, // std.sys.call
    CALL_ANYCAST, // `point(a)` of an *any
    CALL_TYPEOF, // `typeof(x)`: x's descriptor
    CALL_LOAD,   // `load(T, p, offset)`: the T that many bytes past p
    CALL_TRAP,   // `trap(...)` and `panic(...)`: strings to the error output, then a stop
    CALL_OTHER
} CallKind;

typedef struct
{
    CallKind kind;
    Sym *fn;
    const Node *recv; // the value a method is called on (NULL: a function)
    TypeId to;        // a conversion: the type
    int on_type;      // `rec.fill(x)`: called on a struct's name, its `self` is the zero value
    const Kept *kept; // `a()` of `a := f(x)`: its arguments
} Callee;

static TypeId int_type_named(Lw *w, uint32_t tok)
{
    static const struct
    {
        const char *name;
        TypeId t;
    } names[] = {{"u8", T_U8},   {"u16", T_U16}, {"u32", T_U32}, {"u64", T_U64}, {"i8", T_I8},
                 {"i16", T_I16}, {"i32", T_I32}, {"i64", T_I64}, {"int", T_INT}};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
        if (is_word(w, tok, names[i].name))
        {
            return names[i].t;
        }
    }
    return T_NONE;
}

// The kind of the token a node is named by (the `&` the checker makes for `xs.push(v)` has none of
// the file's: tok_at).
static TokenKind tok_kind(const Lw *w, uint32_t tok)
{
    return (TokenKind)tok_at(w->f.m->unit.toks, tok)->kind;
}

static int is_any_ptr(Lw *w, TypeId t);

// What a call is: one place decides it, for the reach pass and for the lowering alike.
static Callee callee_of(Lw *w, const Node *call)
{
    call = typed_made(w->t, call); // `xs.push(v)`: push(&xs, v)
    const Node *c = call->Call.callee;
    int argc = count_nodes(call->Call.args);
    Callee r = {CALL_OTHER, NULL, NULL, T_NONE, 0, NULL};
    if (c->kind == AST_Ident)
    {
        if (w->f.m->unit.toks[c->tok].kind == TOK_WRITE)
        {
            r.kind = CALL_WRITE;
            return r;
        }
        Sym *s = typed_ref(w->t, c);
        if (!s)
        {
            Var *held = var_find(w, c->tok);
            Sym *lit = typed_ref(w->t, call); // (the reach pass holds no locals)
            if (held) // a local: a call to the function it names, or nothing this stage covers
            {
                r.fn = held->fn && !(held->fn->flags & SYM_F_LITERAL) && lit ? lit : held->fn;
                r.kind = r.fn ? CALL_FN : CALL_OTHER;
                r.kept = held->kept;
                return r;
            }
            if (lit && lit->kind == SYM_METHOD)
            {
                r.fn = lit;
                r.kind = CALL_FN;
                return r;
            }
            r.to = int_type_named(w, c->tok);
            if (r.to != T_NONE)
            {
                r.kind = CALL_CONVERT;
            }
            else if (is_word(w, c->tok, "trap") || is_word(w, c->tok, "panic"))
            {
                r.kind = CALL_TRAP;
            }
            else if (is_word(w, c->tok, "typeof"))
            {
                r.kind = CALL_TYPEOF;
            }
            else if (is_word(w, c->tok, "load"))
            {
                r.kind = CALL_LOAD;
            }
            return r;
        }
        if (is_word(w, c->tok, "panic") && s->kind == SYM_IMPORT && !typed_target(w->t, s))
        {
            r.kind = CALL_TRAP; // `panic := import("std").panic`
            return r;
        }
        if (typed_is_std(w->t, s, "io", "print"))
        {
            r.kind = CALL_PRINT;
            return r;
        }
        if (typed_is_std(w->t, s, "sys", "put"))
        {
            r.kind = CALL_SYSPUT;
            return r;
        }
        if (typed_is_std(w->t, s, "sys", "call"))
        {
            r.kind = CALL_SYSCALL;
            return r;
        }
        Sym *target = typed_target(w->t, s);
        if (((s->kind == SYM_STRUCT) || (target && target->kind == SYM_STRUCT)) && argc == 1 &&
            is_any_ptr(w, typed_type(w->t, call->Call.args)))
        {
            r.kind = CALL_ANYCAST;
            return r;
        }
        if (argc == 1 && (!target || target->kind != SYM_METHOD) &&
            typed_named_type(w->t, w->f.m, c, &r.to) && type_is_int(r.to))
        {
            r.kind = CALL_CONVERT; // `id(n)`, with `id: u64`
            return r;
        }
        if (target && target->kind == SYM_METHOD && target->len == 6 &&
            !memcmp(target->name, "assert", 6) && typed_mod(w->t, target->unit)->in_std)
        {
            r.kind = CALL_ASSERT;
            return r;
        }
        if (target && target->kind == SYM_METHOD)
        {
            r.fn = pick_overload(w, call, target, argc);
            r.kind = r.fn ? CALL_FN : CALL_OTHER;
        }
        return r;
    }
    if (c->kind == AST_Selector)
    {
        Sym *s = typed_ref(w->t, c);
        if (s && s->kind == SYM_METHOD)
        {
            r.fn = pick_overload(w, call, s, argc);
            r.kind = r.fn ? CALL_FN : CALL_OTHER;
            if (r.fn && r.fn->owner && (typed_fn_node(r.fn)->flags & AST_F_SELF))
            {
                r.recv = c->Selector.target;
                const Node *tg = c->Selector.target;
                Sym *ts = tg->kind == AST_Ident ? typed_ref(w->t, tg) : NULL;
                Sym *tt = ts ? typed_target(w->t, ts) : NULL;
                r.on_type = tt && tt->kind == SYM_STRUCT && !var_find(w, tg->tok);
            }
        }
    }
    return r;
}

// The `put(self: out, b: u8)` of a struct `out` (or a pointer to one): where print's bytes go.
static Sym *out_put_method(Lw *w, TypeId t)
{
    if (t == T_NONE || t == T_EXTERN)
    {
        return NULL;
    }
    Sym *st = typed_struct_of(w->t, t);
    if (!st || st->len != 3 || memcmp(st->name, "out", 3))
    {
        return NULL;
    }
    for (Sym *m = typed_member(w->t, st, "put", 3); m;
         m = m->kind == SYM_METHOD ? m->next_overload : NULL)
    {
        if (m->kind == SYM_METHOD && count_nodes(typed_fn_params(w->t, m)) == 1)
        {
            return m;
        }
    }
    return NULL;
}

// ---- results that can fail ----------------------------------------------------------------------

static Shape shape_of(Lw *w, Sym *fn)
{
    Shape sh = {typed_ret_type(w->t, fn), 0, typed_fn_fails(fn) != 0, typed_fn_nil(fn) != 0, 0, 0};
    if (sh.ret == T_NONE) // `(a, b: u8): a + b`: the type of its body (3d)
    {
        const Node *f = typed_fn_node(fn);
        const Node *body = f->kid[1] ? f->kid[1]->Sig.body : NULL;
        if (body && f->kind == AST_FnLit && (f->flags & AST_F_ONELINE))
        {
            TypeId bt = typed_type(w->t, body);
            sh.ret = bt == T_INT_LIT ? T_NONE : bt;
        }
    }
    if (sh.ret == T_NIL)
    {
        sh.ret = T_VOID; // `nil f()`: nothing is given
    }
    if (typed_is_union(w->t, sh.ret)) // nil is one of its sides, an error is the word after it
    {
        sh.nil = 0;
    }
    sh.two = (sh.fails || sh.nil) && sh.ret != T_ERROR && sh.ret != T_NONE && sh.ret != T_EXTERN;
    if (sh.two)
    {
        uint32_t size = sh.ret == T_VOID ? 0 : size_of(w, sh.ret);
        sh.eoff = (size + 7) & ~7u;
        sh.size = sh.eoff + 8;
    }
    return sh;
}

// The word of a result that can fail, read from its block.
static uint32_t block_word(Lw *w, Shape sh, uint32_t block)
{
    uint32_t e = reg_new(w);
    emit(w, MIR_load, e, block, 0, sh.eoff);
    return e;
}

// An error that is not taken here goes up: this function ends with it as its own.
static void propagate(Lw *w, uint32_t e)
{
    Fn *f = &w->f;
    Label ok;
    label_init(&ok);
    branch(w, MIR_br_ifz, e, 0, &ok);
    if (f->branch) // of a fork: kept, when it is the first, and the next branch runs
    {
        uint32_t held = reg_new(w);
        emit(w, MIR_load, held, f->branch->rec, 0, 0);
        branch(w, MIR_br_if, held, 0, &f->branch->done);
        emit(w, MIR_store, 0, f->branch->rec, konst(w, MIR_REC_ERROR), 0);
        emit(w, MIR_store, 0, f->branch->rec, e, 16);
        f->branch->fails = 1;
        jump(w, &f->branch->done);
        place(w, &ok);
        return;
    }
    if (f->sh.two && f->sh.fails)
    {
        emit(w, MIR_zero, 0, f->sret, 0, f->sh.eoff);
        emit(w, MIR_store, 0, f->sret, e, f->sh.eoff);
    }
    else if (f->sh.ret == T_ERROR)
    {
        assign(w, 0, e);
    }
    else if (w->ct) // nowhere to go: the run stops, as an unhandled error does
    {
        uint32_t msg = w->msgs.len;
        VEC_PUSH(LOG(w), &w->msgs,
                 plain_text("gets an error from a call, and nothing here handles it (at module level there "
                            "is no `, e`)"));
        VEC_PUSH(LOG(w), &w->kinds, (uint8_t)5);
        emit(w, MIR_trap, 0, 0, 0, msg);
    }
    else
    {
        unsupported(w, "an error that goes up from a function that cannot fail");
    }
    jump(w, &f->end);
    place(w, &ok);
}

// ---- what a body calls --------------------------------------------------------------------------

enum
{
    BATCH = 16, // functions that are walked, and then lowered, together
    FRESH = 32, // ... found for the first time that are given to the others together
    ALONE = 64, // ... that the first worker does before it calls the others for less than a batch
};

typedef struct
{
    Lw *w;    // (what is called is added to its functions, in the order it is met)
    Sym *put; // the put of the `out` the function holds (a local or a parameter), once seen
    // a job's:
    const LowerJobs *jobs;
    TearGrow *g;
    uint32_t worker, nfresh;
    void *fresh[FRESH];
    VEC(Called) calls;
} ReachCtx;

static void give_fresh(ReachCtx *rc)
{
    tear_found(rc->g, rc->worker, rc->fresh, rc->nfresh);
    rc->nfresh = 0;
}

// The body calls s. Who is called for the first time in the program is a job from here on, that
// another worker may run while this body is still walked.
static void called(ReachCtx *rc, Sym *s)
{
    uint32_t before = rc->w->fns.len;
    fn_add(rc->w, s);
    if (rc->jobs && rc->w->fns.len != before)
    {
        int fresh;
        Reached *f = reached(rc->jobs, prog_of(rc->w), s, &fresh);
        VEC_PUSH(LOWER, &rc->calls, (Called){.fn = f});
        rc->fresh[rc->nfresh] = f;
        rc->nfresh += (uint32_t)fresh;
        if (rc->nfresh == FRESH)
        {
            give_fresh(rc);
        }
    }
}

static unsigned reach_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    ReachCtx *rc = ctx;
    Lw *w = rc->w;
    if (n->kind == AST_Define && is_word(w, n->tok, "out"))
    {
        Sym *put = out_put_method(w, typed_type(w->t, n));
        rc->put = put ? put : rc->put;
    }
    else if (n->kind == AST_FieldDecl && is_word(w, n->tok, "out"))
    {
        Sym *put = out_put_method(w, typed_resolve(w->t, w->f.m, n->FieldDecl.type, NULL));
        rc->put = put ? put : rc->put;
    }
    if (n->kind == AST_Arm && n->Arm.result->kind == AST_Ident) // `u64: double`
    {
        Sym *r = typed_ref(w->t, n->Arm.result);
        Sym *target = r ? typed_target(w->t, r) : NULL;
        if (target && target->kind == SYM_METHOD && !n->Arm.result->next)
        {
            called(rc, target);
        }
    }
    if (n->kind == AST_Match && typed_made(w->t, n) != n) // a stage that is a call
    {
        ast_walk(typed_made(w->t, n), reach_visit, rc);
    }
    if (n->kind == AST_Call)
    {
        Callee c = callee_of(w, n);
        if (c.kind == CALL_FN)
        {
            called(rc, c.fn);
        }
        else if ((c.kind == CALL_PRINT || c.kind == CALL_WRITE) && rc->put)
        {
            called(rc, rc->put);
        }
    }
    return 0;
}

// What the function calls: its body is walked, and nothing is lowered.
static void reach_one(ReachCtx *rc, Sym *s)
{
    Lw *w = rc->w;
    const Node *f = typed_fn_node(s);
    if (!f->kid[1])
    {
        return;
    }
    Sym *nx = typed_next_clause(w->t, s); // (the clause a miss goes to)
    if (nx)
    {
        called(rc, nx);
    }
    w->f.m = typed_mod(w->t, s->unit);
    TypedMark mark = typed_enter(w->t, s);
    memset(&w->f.vars, 0, sizeof(w->f.vars));
    for (const Node *p = typed_fn_params(w->t, s); p; p = p->next)
    {
        Sym *given = typed_param_function(w->t, s, p); // `f(x)` in its body is a call to it
        if (given)
        {
            var_push(w, p->tok, T_NONE, 0, 0, 0)->fn = given;
            continue;
        }
        if (p->Param.type && is_word(w, p->tok, "out"))
        {
            Sym *put = out_put_method(w, typed_param_type(w->t, s, p));
            rc->put = put ? put : rc->put;
        }
    }
    ast_walk(f->kid[1], reach_visit, rc);
    memset(&w->f.vars, 0, sizeof(w->f.vars));
    typed_leave(w->t, mark);
}

// ---- expressions --------------------------------------------------------------------------------

static Val lower_expr(Lw *w, const Node *n, TypeId want);
static Val lower_match(Lw *w, const Node *n, TypeId want, int statement);
static Place lower_place(Lw *w, const Node *n);
static void lower_jump(Lw *w, const Node *cond, int when, Label *l);

static Val coerce_literal(Lw *w, const Node *n, TypeId want)
{
    return const_expr(w, n, want);
}

static Global *global_of(Lw *w, Sym *s)
{
    for (uint32_t i = 0; i < w->globals.len; i++)
    {
        if (w->globals.data[i].sym == s)
        {
            return &w->globals.data[i];
        }
    }
    TypeId t = typed_value_type(w->t, s);
    if (t == T_NONE || t == T_EXTERN || t == T_VOID || t == T_INT_LIT || t == T_MODULE)
    {
        unsupported(w, "a module-level value that is not a variable");
    }
    uint32_t size = size_of(w, t), align = typed_align(w->t, t);
    if (w->local)
    {
        uint32_t at = w->globals.len; // (its place in the log)
        VEC_PUSH(LOWER, &w->globals, ((Global){s, t, at, 0}));
        return &w->globals.data[at];
    }
    w->bss_len = (w->bss_len + align - 1) / align * align;
    VEC_PUSH(prog_of(w), &w->globals, ((Global){s, t, w->bss_len, 0}));
    w->bss_len += size;
    return &w->globals.data[w->globals.len - 1];
}

// A module-level name read or written: where it lives.
// What the program writes where the declaration says the value is: a number, a string or a name
// that is a plain literal (the compiler computes the rest).
static const Node *global_init(const Sym *s)
{
    return s->decl->kind == AST_FieldDecl ? s->decl->FieldDecl.init
           : s->decl->kind == AST_Define  ? s->decl->Define.value
                                          : NULL;
}

static int is_literal_init(Lw *w, const Node *init)
{
    if (!init)
    {
        return 1; // zero
    }
    if (init->kind == AST_NumberLit || init->kind == AST_StringLit ||
        (init->kind == AST_StructLit && init->aux == 3))
    {
        return 1;
    }
    return init->kind == AST_Ident && (typed_tok_is(w->t, w->f.m, init->tok, "true") ||
                                       typed_tok_is(w->t, w->f.m, init->tok, "false"));
}

// The kind of the stop that says a run of the compiler read or wrote a module variable it has no
// value of (the compiler has only a variable's first value).
#define CT_STOP_VARIABLE LOWER_CT_STOP_VARIABLE

static Place global_place(Lw *w, Sym *s)
{
    TypedConst k;
    if (w->ct && ((s->flags & SYM_F_MUT) || (!typed_const(w->t, s, &k) &&
                                              !is_literal_init(w, global_init(s)))))
    {
        TypeId t = typed_value_type(w->t, s);
        if (t == T_NONE || t == T_EXTERN || t == T_VOID || t == T_INT_LIT || t == T_MODULE)
        {
            unsupported(w, "a module-level value that is not a variable");
        }
        uint32_t msg = w->msgs.len;
        VEC_PUSH(LOG(w), &w->msgs, plain_text("uses a module variable (in the compiler it has only its first value)"));
        VEC_PUSH(LOG(w), &w->kinds, (uint8_t)CT_STOP_VARIABLE);
        emit(w, MIR_trap, 0, 0, 0, msg);
        return place_mem(konst(w, 0), 0, t);
    }
    Global *g = global_of(w, s);
    return place_mem(bss_addr(w, g->off), 0, g->type);
}

// An immutable module-level number or bool with a literal value is that value, not memory.
static int global_literal(Lw *w, Sym *s, Val *out)
{
    const Node *init = s->decl->kind == AST_FieldDecl ? s->decl->FieldDecl.init
                       : s->decl->kind == AST_Define  ? s->decl->Define.value
                                                      : NULL;
    if (!init || (s->flags & SYM_F_MUT) || s->owner)
    {
        return 0;
    }
    TypeId t = typed_value_type(w->t, s);
    TypedConst k;
    if (is_scalar(w, t) && type_kind(w->ts, t) != T_PTR && typed_const(w->t, s, &k) && !k.bytes)
    {
        *out = konst_val(w, k.number, t); // the compiler computed it
        return 1;
    }
    if (t == T_INT_LIT) // unsized: its exact value, as a literal's
    {
        const Mod *home = typed_mod(w->t, s->unit);
        int64_t v;
        int above;
        if (typed_exact(w->t, home, init, &v, &above))
        {
            *out = konst_val(w, v, above ? T_U64 : T_I64);
            return 1;
        }
        return 0;
    }
    if (!is_scalar(w, t) || type_kind(w->ts, t) == T_PTR)
    {
        return 0;
    }
    const Mod *home = typed_mod(w->t, s->unit);
    int64_t v;
    int above;
    if (init->kind == AST_NumberLit && typed_exact(w->t, home, init, &v, &above))
    {
        *out = konst_val(w, v, t);
        return 1;
    }
    return 0;
}

// ---- unions: a struct with a field per side and the side word (study U2) ---------------------

// Where side `side` of the union `st` lies in the struct at `base`; the word when side is -1.
static Place union_place(Lw *w, uint32_t base, Sym *st, int side)
{
    int idx = typed_union_index(w->t, st, side);
    if (idx < 0)
    {
        unsupported(w, "a union side with no field");
    }
    uint32_t off = typed_field_offset(w->t, st, (uint32_t)idx);
    TypeId ft = side < 0 ? T_U64 : typed_field_type(w->t, st, (uint32_t)idx);
    if (off == UINT32_MAX || ft == T_NONE || (side < 0 && typed_size(w->t, T_U64) != 8))
    {
        unsupported(w, "a union side with no layout");
    }
    return place_mem(base, off, ft);
}

// The type of a side's value; T_NONE for nil's, which has none.
static TypeId side_value_type(Lw *w, TypeId ut, int side)
{
    Sym *st = typed_struct_of(w->t, ut);
    int idx = typed_union_index(w->t, st, side);
    return idx < 0 ? T_NONE : typed_field_type(w->t, st, (uint32_t)idx);
}

// A union value of type `ut` holding side `side` (v: its value; nil has none).
static Val union_make(Lw *w, TypeId ut, int side, Val v)
{
    Sym *st = typed_struct_of(w->t, ut);
    uint32_t slot = slot_addr(w, ut);
    emit(w, MIR_zero, 0, slot, 0, size_of(w, ut));
    if (typed_union_index(w->t, st, side) >= 0)
    {
        place_store(w, union_place(w, slot, st, side), v);
    }
    if (side)
    {
        place_store(w, union_place(w, slot, st, -1), konst_val(w, side, T_U64));
    }
    return (Val){ut, slot, 1};
}

// The place of a name read where a side is open, in the union the name is.
static Place open_place(Lw *w, const Node *n, Sym *field)
{
    Sym *st = field->owner;
    int side = typed_opened(w->t, n) - 1;
    uint32_t base;
    Var *v = var_find(w, n->tok);
    if (v)
    {
        base = v->reg;
        if (v->mem && !is_mem(w, v->type))
        {
            base = place_load(w, place_mem(v->reg, 0, v->type)).reg;
        }
    }
    else // a module's variable
    {
        uint32_t tl;
        const char *name = typed_text(w->t, w->f.m, n->tok, &tl);
        Sym *g = typed_declared(w->t, w->f.m, name, tl);
        Sym *target = g ? typed_target(w->t, g) : NULL;
        if (!target || target->kind != SYM_CONST || target->owner)
        {
            unsupported(w, "a union that is not a variable");
        }
        base = place_addr(w, global_place(w, target));
    }
    return union_place(w, base, st, side);
}

// What a name holds: a number is its register, anything in memory its address (a number whose
// address is taken lives in memory, and is read from there).
static Val var_value(Lw *w, const Var *v)
{
    if (v->mem && !is_mem(w, v->type))
    {
        return place_load(w, place_mem(v->reg, 0, v->type));
    }
    return (Val){v->type, use(w, v->reg), 0};
}

static int is_descriptor(Lw *w, TypeId t);
static int typed_param_name_is_type(Lw *w, const Node *id, TypeId *type);
static Val lower_typeof_value(Lw *w, TypeId t, TypeId result);

static Val lower_ident(Lw *w, const Node *n, TypeId want)
{
    if (typed_opened(w->t, n))
    {
        Sym *f = typed_ref(w->t, n);
        if (f && f->kind == SYM_FIELD && f->owner)
        {
            return place_load(w, open_place(w, n, f));
        }
    }
    Var *v = var_find(w, n->tok);
    if (v)
    {
        return var_value(w, v);
    }
    if (is_word(w, n->tok, "true") || is_word(w, n->tok, "false"))
    {
        return konst_val(w, is_word(w, n->tok, "true"), T_BOOL);
    }
    (void)want;
    if (is_word(w, n->tok, "nil"))
    {
        return konst_val(w, 0, T_NIL);
    }
    TypeId named;
    if (is_descriptor(w, want) && (typed_param_name_is_type(w, n, &named) ||
                                   typed_named_type(w->t, w->f.m, n, &named)))
    {
        return lower_typeof_value(w, named, want); // `size_of(u32)`: the type as a value
    }
    Sym *s = typed_ref(w->t, n);
    if (!s)
    {
        unsupported(w, "a name the check did not resolve");
    }
    Sym *target = typed_target(w->t, s);
    if (target && (target->flags & SYM_F_ERROR))
    {
        return konst_val(w, (int64_t)typed_error_id(w->t, target), T_ERROR); // an error's name
    }
    if (!target || (target->kind != SYM_CONST && target->kind != SYM_FIELD))
    {
        unsupported(w, "a function or a type used as a value");
    }
    if (target->owner)
    {
        unsupported(w, "a bare member name (implicit self)");
    }
    Val lit;
    if (global_literal(w, target, &lit))
    {
        return lit;
    }
    return place_load(w, global_place(w, target));
}

static TypeId elem_type(Lw *w, TypeId base)
{
    if (type_kind(w->ts, base) == T_PTR)
    {
        base = (TypeId)type_ref(w->ts, base);
    }
    if (base == T_STR)
    {
        return T_U8;
    }
    return (TypeId)type_ref(w->ts, base);
}

// The address of the struct a member is taken from: the struct itself, or what a pointer holds.
static Place struct_base(Lw *w, const Node *target)
{
    TypeId tt = typed_type(w->t, target);
    if (type_kind(w->ts, tt) == T_PTR)
    {
        Val p = lower_expr(w, target, T_NONE);
        return place_mem(p.reg, 0, (TypeId)type_ref(w->ts, tt));
    }
    return lower_place(w, target);
}

static int body_of(Lw *w, const Node *parent, const Node *target, Place *out, TypeId *base);

static Place field_place(Lw *w, const Node *n)
{
    Sym *field = typed_ref(w->t, n);
    Place bp;
    TypeId base;
    if (!field && body_of(w, n, n->Selector.target, &bp, &base) && is_slice(w, base) &&
        (is_word(w, n->tok, "len") || is_word(w, n->tok, "at")))
    {
        // `xs.len = n`, `xs.at = p`: a word of the slice a struct's body holds
        return place_mem(place_addr(w, bp), is_word(w, n->tok, "len") ? 8 : 0, T_U64);
    }
    if (!field || field->kind != SYM_FIELD || !field->owner)
    {
        unsupported(w, "a member that is not a field");
    }
    Place b = struct_base(w, n->Selector.target);
    int idx = typed_field_index(w->t, field->owner, field);
    if (idx < 0)
    {
        unsupported(w, "a field the struct does not hold");
    }
    uint32_t off = typed_field_offset(w->t, field->owner, (uint32_t)idx);
    TypeId ft = typed_field_type(w->t, field->owner, (uint32_t)idx);
    if (off == UINT32_MAX || ft == T_NONE)
    {
        unsupported(w, "a field with no layout");
    }
    if (b.reg)
    {
        unsupported(w, "a field of a variable in a register");
    }
    return place_mem(b.r, b.off + off, ft);
}

// `parent` reads its target (a struct) through the nameless field: where that field is, and the
// type of what it holds (the slice or the array, not a reference to it).
static int body_of(Lw *w, const Node *parent, const Node *target, Place *out, TypeId *base)
{
    Sym *b = typed_body(w->t, parent);
    if (!b)
    {
        return 0;
    }
    int idx = typed_field_index(w->t, b->owner, b);
    uint32_t off = idx < 0 ? UINT32_MAX : typed_field_offset(w->t, b->owner, (uint32_t)idx);
    TypeId ft = idx < 0 ? T_NONE : typed_field_type(w->t, b->owner, (uint32_t)idx);
    Place s = struct_base(w, target);
    if (off == UINT32_MAX || ft == T_NONE || s.reg)
    {
        unsupported(w, "a struct's body with no layout");
    }
    *out = place_mem(s.r, s.off + off, ft);
    *base = ft;
    if (type_kind(w->ts, ft) == T_PTR && is_slice(w, (TypeId)type_ref(w->ts, ft)))
    {
        *base = (TypeId)type_ref(w->ts, ft); // (a reference to a slice is the slice's two words)
    }
    return 1;
}

// The length of an array, a slice or a string, and the address its elements start at.
typedef struct
{
    uint32_t ptr, len;
    int len_known; // the length is a constant: len_const
    uint64_t len_const;
    TypeId elem;
    const char *what; // for the message of a stop
} Elems;

static Elems elems_of(Lw *w, const Node *parent, const Node *target)
{
    TypeId tt = typed_type(w->t, target);
    Elems e = {0, 0, 0, 0, T_NONE, NULL};
    TypeId base = tt;
    if (type_kind(w->ts, tt) == T_PTR)
    {
        base = (TypeId)type_ref(w->ts, tt);
    }
    Place bp;
    int in_body = body_of(w, parent, target, &bp, &base);
    e.elem = elem_type(w, base);
    if (type_kind(w->ts, base) == T_ARRAY)
    {
        Place p;
        if (in_body)
        {
            p = bp;
        }
        else if (base == tt)
        {
            p = lower_place(w, target);
        }
        else
        {
            Val v = lower_expr(w, target, T_NONE);
            p = place_mem(v.reg, 0, base);
        }
        e.ptr = place_addr(w, p);
        e.len_known = 1;
        e.len_const = type_len(w->ts, base);
        e.len = konst(w, (int64_t)e.len_const);
        e.what = NULL;
        return e;
    }
    if (is_slice(w, base))
    {
        Place p;
        if (in_body)
        {
            p = bp;
        }
        else if (base == tt)
        {
            p = lower_place(w, target);
        }
        else
        {
            Val v = lower_expr(w, target, T_NONE);
            p = place_mem(v.reg, 0, base);
        }
        uint32_t d = place_addr(w, p);
        e.ptr = reg_new(w);
        emit(w, MIR_load, e.ptr, d, 0, 0);
        e.len = reg_new(w);
        emit(w, MIR_load, e.len, d, 0, 8);
        e.what = base == T_STR ? "index out of range (past the string's end)"
                               : "index out of range (past the array's length)";
        return e;
    }
    unsupported(w, "indexing a value of this type");
}

// `xs[a..]` and `xs[..b]`: the two words of a new slice (a is checked against the length, b is an
// element, and the slice is b + 1 long), as v2 does.
static Val slice_val(Lw *w, const Node *n)
{
    TypeId st = typed_type(w->t, n);
    if (st == T_NONE || !is_slice(w, st))
    {
        unsupported(w, "a slice of this type");
    }
    Elems e = elems_of(w, n, n->Index.target);
    Val k = lower_expr(w, n->Index.index, T_U64);
    int from = (n->aux & INDEX_FROM) != 0;
    Label *stop = trap_label(w, 2,
                             site_text(w, n->tok,
                                       from ? "slice out of range (its start is past the end)"
                                            : "slice out of range (its end is past the end)"));
    uint32_t ptr = e.ptr, len;
    if (from)
    {
        branch(w, MIR_br_ifz, op_val(w, MIR_leu, k.reg, e.len, 0), 0, stop);
        uint32_t esize = size_of(w, e.elem);
        uint32_t off = esize == 1 ? k.reg : op_val(w, MIR_mul, k.reg, konst(w, esize), 0);
        ptr = op_val(w, MIR_add, e.ptr, off, 0);
        len = op_val(w, MIR_sub, e.len, k.reg, 0);
    }
    else
    {
        branch(w, MIR_br_geu, k.reg, e.len, stop);
        len = op_val(w, MIR_addi, k.reg, 0, 1);
    }
    uint32_t slot = slot_addr(w, T_STR);
    emit(w, MIR_store, 0, slot, ptr, 0);
    emit(w, MIR_store, 0, slot, len, 8);
    return (Val){st, slot, 1};
}

static Place index_place(Lw *w, const Node *n)
{
    Elems e = elems_of(w, n, n->Index.target);
    Val i = lower_expr(w, n->Index.index, T_U64);
    char what[96];
    const char *text = e.what;
    if (!text)
    {
        snprintf(what, sizeof(what), "index out of range (0 to %llu)",
                 (unsigned long long)e.len_const - 1);
        text = kept_text(what);
    }
    // (an unsigned compare: a negative index is a huge one)
    Label *stop = trap_label(w, 2, site_text(w, n->tok, text));
    branch(w, MIR_br_geu, i.reg, e.len, stop);
    uint32_t esize = size_of(w, e.elem);
    uint32_t scaled = esize == 1 ? i.reg : op_val(w, MIR_mul, i.reg, konst(w, esize), 0);
    uint32_t addr = op_val(w, MIR_add, e.ptr, scaled, 0);
    return place_mem(addr, 0, e.elem);
}

static Place lower_place(Lw *w, const Node *n)
{
    switch (n->kind)
    {
    case AST_ParenGroup:
        return lower_place(w, n->ParenGroup.expr);
    case AST_Ident:
    {
        if (typed_opened(w->t, n))
        {
            Sym *f = typed_ref(w->t, n);
            if (f && f->kind == SYM_FIELD && f->owner)
            {
                return open_place(w, n, f); // writing it writes that side
            }
        }
        Var *v = var_find(w, n->tok);
        if (v)
        {
            return v->mem ? place_mem(v->reg, 0, v->type) : place_reg(v->reg, v->type);
        }
        Sym *s = typed_ref(w->t, n);
        Sym *target = s ? typed_target(w->t, s) : NULL;
        if (!target || (target->kind != SYM_CONST && target->kind != SYM_FIELD) || target->owner)
        {
            unsupported(w, "a place that is not a variable");
        }
        return global_place(w, target);
    }
    case AST_Selector:
    {
        Sym *ref = typed_ref(w->t, n);
        if (ref && ref->kind == SYM_CONST && !ref->owner) // `util.counter`: another module's
        {
            return global_place(w, ref);
        }
        return field_place(w, n);
    }
    case AST_Index:
        if (!(n->aux & (INDEX_FROM | INDEX_TO))) // (`xs[a..]` is a value: the default below)
        {
            return index_place(w, n);
        }
        break;
    case AST_UnaryOp:
        if (tok_kind(w, n->tok) == TOK_STAR)
        {
            Val p = lower_expr(w, n->UnaryOp.operand, T_NONE);
            TypeId pt = typed_type(w->t, n);
            return place_mem(p.reg, 0, pt);
        }
        break;
    default:
        break;
    }
    Val v = lower_expr(w, n, T_NONE);
    if (!is_mem(w, v.type))
    {
        unsupported(w, "a place that is not memory");
    }
    return place_mem(v.reg, 0, v.type);
}

static Val zero_value(Lw *w, TypeId t)
{
    if (is_scalar(w, t))
    {
        return konst_val(w, 0, t);
    }
    if (!is_mem(w, t))
    {
        unsupported(w, "a zero value of this type");
    }
    uint32_t slot = slot_addr(w, t);
    emit(w, MIR_zero, 0, slot, 0, size_of(w, t));
    return (Val){t, slot, 1};
}

// May what a branch of a fork computes stop or fail? (An answer of "no" is exact, "yes" may not be.)
typedef struct
{
    Lw *w;
    int found;
} MayStop;

static unsigned may_stop_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    MayStop *m = ctx;
    switch (n->kind)
    {
    case AST_Call:
    {
        Callee c = callee_of(m->w, n);
        m->found |= c.kind == CALL_FN ? !typed_fn_returns(m->w->t, c.fn) || typed_fn_fails(c.fn)
                                      : c.kind != CALL_CONVERT && c.kind != CALL_PRINT && c.kind != CALL_WRITE;
        break;
    }
    case AST_BinOp:
        m->found |= tok_kind(m->w, n->tok) == TOK_SLASH;
        break;
    case AST_Index:
    case AST_Match:
        m->found = 1;
        break;
    default:
        break;
    }
    return 0;
}

// A fork with branches that may stop (study G2 to G4, R88): every branch runs, in the order written,
// and the first failure in the text goes on after the last one, as it would have gone without the fork:
// a stop with its text, or an error. It is kept meanwhile in a record of the frame.
static uint32_t fork_open(Lw *w)
{
    w->fork_text = typed_fork_message(w->t); // (asked again here: it is this function that reads it)
    if (!w->fork_text || w->fork_text > 65536)
    {
        unsupported(w, "a fork that keeps no text of a failure, or all of it (`fork_message`)");
    }
    uint32_t rec = op_val(w, MIR_addi, w->f.fp, 0, frame_alloc(w, MIR_REC_TEXT + (uint32_t)w->fork_text, 8));
    emit(w, MIR_store, 0, rec, konst(w, 0), 0);
    emit(w, MIR_store, 0, rec, konst(w, (int64_t)w->fork_text), 8);
    emit(w, MIR_store, 0, rec, konst(w, 0), 16);
    return rec;
}

// The end of the branch b: the stops written in it are kept here, and what follows runs either way.
static void branch_end(Lw *w, Branch *b, Trap *around)
{
    Fn *f = &w->f;
    if (!f->dead)
    {
        jump(w, &b->done);
    }
    for (Trap *t = f->traps; t; t = t->next)
    {
        place(w, &t->l);
        emit(w, MIR_hold, 0, b->rec, 0, t->msg);
        jump(w, &b->done);
    }
    f->traps = around;
    place(w, &b->done);
}

static void fork_close(Lw *w, uint32_t rec, int fails)
{
    Fn *f = &w->f;
    Label ok;
    label_init(&ok);
    uint32_t kind = reg_new(w);
    emit(w, MIR_load, kind, rec, 0, 0);
    branch(w, MIR_br_ifz, kind, 0, &ok);
    if (fails)
    {
        Label stop;
        label_init(&stop);
        branch(w, MIR_br_ifz, op_val(w, MIR_eq, kind, konst(w, MIR_REC_ERROR), 0), 0, &stop);
        uint32_t e = reg_new(w);
        emit(w, MIR_load, e, rec, 0, 16);
        propagate(w, e);
        place(w, &stop);
    }
    if (f->branch) // this fork is in the branch of another: what it keeps is handed over
    {
        uint32_t held = reg_new(w);
        emit(w, MIR_load, held, f->branch->rec, 0, 0);
        branch(w, MIR_br_if, held, 0, &f->branch->done);
        copy_mem(w, f->branch->rec, rec, MIR_REC_TEXT + (uint32_t)w->fork_text);
        jump(w, &f->branch->done);
    }
    else
    {
        emit(w, MIR_raise, 0, rec, 0, 0);
        f->dead = 1;
    }
    place(w, &ok);
}

static Val lower_struct_lit(Lw *w, const Node *n, TypeId t)
{
    Sym *st = type_kind(w->ts, t) == T_STRUCT ? typed_struct_of(w->t, t) : NULL;
    if (!st)
    {
        unsupported(w, "a struct literal of this kind");
    }
    // a fork (`v.T{ a: f, b: g }`): its branches run in the order written, which is what every
    // executor must give (study G6)
    int fork = n->aux == 1 || n->aux == 2, fails = 0;
    uint32_t rec = 0;
    uint32_t slot = slot_addr(w, t);
    emit(w, MIR_zero, 0, slot, 0, size_of(w, t));
    for (const Node *f = n->StructLit.inits; f; f = f->next)
    {
        // the field named by the token, among the struct's own; a nameless value is the body's
        uint32_t tl;
        const char *name = typed_text(w->t, w->f.m, f->tok, &tl);
        Sym *field = NULL;
        if (f->aux == 2)
        {
            field = typed_body_field(w->t, t);
        }
        for (Sym *x = f->aux == 2 ? NULL : typed_member(w->t, st, name, tl); x; x = x->next)
        {
            if (x->kind == SYM_FIELD && x->owner == st && x->len == tl &&
                !memcmp(x->name, name, tl))
            {
                field = x;
                break;
            }
        }
        int idx = field ? typed_field_index(w->t, st, field) : -1;
        if (idx < 0)
        {
            unsupported(w, "a field the check did not find");
        }
        uint32_t off = typed_field_offset(w->t, st, (uint32_t)idx);
        TypeId ft = typed_field_type(w->t, st, (uint32_t)idx);
        MayStop m = {w, 0};
        if (fork)
        {
            ast_walk(f->FieldInit.value, may_stop_visit, &m);
        }
        Branch b = {.rec = rec}, *around = w->f.branch;
        Trap *traps = w->f.traps;
        if (m.found)
        {
            b.rec = rec = rec ? rec : fork_open(w);
            label_init(&b.done);
            w->f.branch = &b;
            w->f.traps = NULL;
        }
        Val v = lower_expr(w, f->FieldInit.value, ft);
        place_store(w, place_mem(slot, off, ft), v);
        if (m.found)
        {
            w->f.branch = around;
            branch_end(w, &b, traps);
            fails |= b.fails;
        }
    }
    if (rec)
    {
        fork_close(w, rec, fails);
    }
    return (Val){t, slot, 1};
}

static Val lower_unary(Lw *w, const Node *n, TypeId want)
{
    TokenKind op = tok_kind(w, n->tok);
    TypeId t = typed_type(w->t, n);
    if (op == TOK_MINUS)
    {
        Val x = lower_expr(w, n->UnaryOp.operand, t != T_NONE ? t : want);
        uint32_t zero = konst(w, 0);
        return (Val){x.type, fit_to(w, op_val(w, MIR_sub, zero, x.reg, 0), x.type), 0};
    }
    if (op == TOK_BANG)
    {
        Val x = lower_expr(w, n->UnaryOp.operand, T_BOOL);
        return (Val){T_BOOL, op_val(w, MIR_not, x.reg, 0, 0), 0};
    }
    if (op == TOK_STAR)
    {
        Val p = lower_expr(w, n->UnaryOp.operand, T_NONE);
        if (t == T_NONE)
        {
            unsupported(w, "a dereference of unknown type");
        }
        return place_load(w, place_mem(p.reg, 0, t));
    }
    if (op == TOK_AMP) // the address of memory (a number in a register has none)
    {
        const Node *x = n->UnaryOp.operand;
        TypeId xt = typed_type(w->t, x);
        if (t == T_NONE)
        {
            unsupported(w, "a reference of unknown type");
        }
        if (xt != T_NONE && is_slice(w, xt)) // `&xs[1..]`: the same two words, now one that writes
        {
            Val s = lower_expr(w, x, T_NONE);
            return (Val){t, s.reg, s.fresh};
        }
        Place p = lower_place(w, x);
        if (p.reg)
        {
            unsupported(w, "taking a reference (&) to a number variable");
        }
        return (Val){t, place_addr(w, p), 0};
    }
    unsupported(w, "this unary operator");
}

// A condition as a value, 0 or 1.
static Val bool_value(Lw *w, const Node *n)
{
    uint32_t r = reg_new(w);
    reg_mut(w, r);
    Label no, end;
    label_init(&no);
    label_init(&end);
    lower_jump(w, n, 0, &no);
    emit(w, MIR_const, r, 0, 0, 1);
    jump(w, &end);
    place(w, &no);
    emit(w, MIR_const, r, 0, 0, 0);
    place(w, &end);
    return (Val){T_BOOL, r, 0};
}

// A u64 against a signed number, by value: a negative number is below every u64.
static uint32_t compare_u64_signed(Lw *w, TokenKind op, Val l, Val r)
{
    int swap = op == TOK_GT || op == TOK_GE; // `a > b` is `b < a`
    Val x = swap ? r : l, y = swap ? l : r;
    int x_u64 = x.type == T_U64;
    int equal = op == TOK_LE || op == TOK_GE;
    uint32_t sreg = x_u64 ? y.reg : x.reg;
    uint32_t neg = op_val(w, MIR_lts, sreg, konst(w, 0), 0);
    uint32_t base;
    if (op == TOK_CMP || op == TOK_NEQ)
    {
        base = op_val(w, MIR_eq, x.reg, y.reg, 0);
        uint32_t same = op_val(w, MIR_mul, op_val(w, MIR_not, neg, 0, 0), base, 0);
        return op == TOK_CMP ? same : op_val(w, MIR_not, same, 0, 0);
    }
    base = op_val(w, equal ? MIR_leu : MIR_ltu, x.reg, y.reg, 0);
    if (x_u64) // u64 < signed: false when the signed one is negative
    {
        return op_val(w, MIR_mul, op_val(w, MIR_not, neg, 0, 0), base, 0);
    }
    // signed < u64: true when the signed one is negative
    return op_val(w, MIR_ne, op_val(w, MIR_add, neg, base, 0), konst(w, 0), 0);
}

// `==` of two structs of one type, field by field (docs: struct_equal.modal): numbers, bools,
// structs in them and arrays of those, each compared where it lies; the first that differs jumps
// to `differ`. Padding is never read.
static void equal_fields(Lw *w, uint32_t la, uint32_t ra, uint32_t off, TypeId t, Label *differ)
{
    TypeKind k = type_kind(w->ts, t);
    if (k == T_STRUCT)
    {
        Sym *st = type_symbol(w->ts, t);
        if (typed_is_union(w->t, t))
        {
            unsupported(w, "== or != on two views or structs");
        }
        uint32_t n = typed_nfields(w->t, st);
        for (uint32_t i = 0; i < n; i++)
        {
            equal_fields(w, la, ra, off + typed_field_offset(w->t, st, i),
                         typed_field_type(w->t, st, i), differ);
        }
        return;
    }
    if (k == T_ARRAY)
    {
        TypeId et = (TypeId)type_ref(w->ts, t);
        uint32_t len = type_len(w->ts, t), size = size_of(w, et);
        if (len > 64)
        {
            unsupported(w, "== or != on two views or structs");
        }
        for (uint32_t i = 0; i < len; i++)
        {
            equal_fields(w, la, ra, off + i * size, et, differ);
        }
        return;
    }
    if (!is_scalar(w, t) || k == T_PTR)
    {
        unsupported(w, "== or != on two views or structs");
    }
    Val a = place_load(w, place_mem(la, off, t)), b = place_load(w, place_mem(ra, off, t));
    branch(w, MIR_br_if, op_val(w, MIR_ne, a.reg, b.reg, 0), 0, differ);
}

static Val lower_struct_equal(Lw *w, TokenKind op, const Node *ln, const Node *rn, TypeId t)
{
    Val l = lower_expr(w, ln, t), r = lower_expr(w, rn, t);
    uint32_t res = reg_new(w);
    reg_mut(w, res);
    Label differ, end;
    label_init(&differ);
    label_init(&end);
    equal_fields(w, l.reg, r.reg, 0, t, &differ);
    emit(w, MIR_const, res, 0, 0, op == TOK_CMP);
    jump(w, &end);
    place(w, &differ);
    emit(w, MIR_const, res, 0, 0, op != TOK_CMP);
    place(w, &end);
    return (Val){T_BOOL, res, 0};
}

// 1 when the views at slots `l` and `r` (pointer, length) have the same length and the same bytes;
// each element is `esize` bytes.
static uint32_t view_equal_regs(Lw *w, uint32_t lr, uint32_t rr, uint32_t esize)
{
    uint32_t res = reg_new(w);
    reg_mut(w, res);
    Label differ, end, loop, done;
    label_init(&differ);
    label_init(&end);
    label_init(&loop);
    label_init(&done);
    uint32_t nl = reg_new(w), nr = reg_new(w);
    emit(w, MIR_load, nl, lr, 0, 8);
    emit(w, MIR_load, nr, rr, 0, 8);
    branch(w, MIR_br_if, op_val(w, MIR_ne, nl, nr, 0), 0, &differ);
    uint32_t pl = reg_new(w), pr = reg_new(w);
    emit(w, MIR_load, pl, lr, 0, 0);
    emit(w, MIR_load, pr, rr, 0, 0);
    uint32_t total = op_val(w, MIR_mul, nl, konst(w, esize), 0);
    uint32_t i = reg_new(w);
    reg_mut(w, i);
    emit(w, MIR_const, i, 0, 0, 0);
    place_as(w, &loop, 1);
    branch(w, MIR_br_geu, i, total, &done);
    uint32_t a = reg_new(w), b = reg_new(w);
    emit(w, MIR_ld8u, a, op_val(w, MIR_add, pl, i, 0), 0, 0);
    emit(w, MIR_ld8u, b, op_val(w, MIR_add, pr, i, 0), 0, 0);
    branch(w, MIR_br_if, op_val(w, MIR_ne, a, b, 0), 0, &differ);
    assign(w, i, op_val(w, MIR_addi, i, 0, 1));
    jump(w, &loop);
    seal_label(w, &loop);
    place(w, &done);
    emit(w, MIR_const, res, 0, 0, 1);
    jump(w, &end);
    place(w, &differ);
    emit(w, MIR_const, res, 0, 0, 0);
    place(w, &end);
    return res;
}


static TypeId view_elem(const Lw *w, TypeId t)
{
    return t == T_STR ? T_U8 : (TypeId)type_ref(w->ts, t);
}

// What a view compares by: the type under a reference, and for a slice or an array its element.
static TypeId view_base(const Lw *w, TypeId t)
{
    return type_kind(w->ts, t) == T_PTR ? (TypeId)type_ref(w->ts, t) : t;
}

static int is_view_or_array(const Lw *w, TypeId t)
{
    t = view_base(w, t);
    return t == T_STR || type_kind(w->ts, t) == T_ARRAY || is_slice(w, t);
}

// `==` of two views, or of a view and an array (or two arrays that are not of one type): equal
// lengths and equal bytes, both sides evaluated left to right (docs: bytes_equal.modal).
static Val lower_view_equal(Lw *w, TokenKind op, const Node *ln, const Node *rn, TypeId lt,
                            TypeId rt)
{
    TypeId bl = view_base(w, lt), br = view_base(w, rt);
    TypeId elem = T_NONE;
    TypeId sides[2] = {bl, br};
    for (int i = 0; i < 2; i++)
    {
        TypeId t = sides[i], e = T_U8;
        if (t != T_STR)
        {
            e = (TypeId)type_ref(w->ts, t);
        }
        if (!is_scalar(w, e) || type_kind(w->ts, e) == T_PTR || e == T_ERROR)
        {
            unsupported(w, "== or != on two views or structs");
        }
        if (elem != T_NONE && size_of(w, e) != size_of(w, elem))
        {
            unsupported(w, "== or != on two views or structs");
        }
        elem = elem == T_NONE ? e : elem;
    }
    Val l = lower_expr(w, ln, lt);
    l = is_slice(w, bl) ? (Val){bl, l.reg, 1} : coerce_to(w, l, T_STR);
    Val r = lower_expr(w, rn, rt);
    r = is_slice(w, br) ? (Val){br, r.reg, 1} : coerce_to(w, r, T_STR);
    uint32_t eq = view_equal_regs(w, l.reg, r.reg, size_of(w, elem));
    return (Val){T_BOOL, op == TOK_CMP ? eq : op_val(w, MIR_not, eq, 0, 0), 0};
}

static Val lower_binary(Lw *w, const Node *n, TypeId want)
{
    TokenKind op = tok_kind(w, n->tok);
    if (op == TOK_AND || op == TOK_OR)
    {
        return bool_value(w, n);
    }
    const Node *ln = n->BinOp.left, *rn = n->BinOp.right;
    TypeId lt = typed_type(w->t, ln), rt = typed_type(w->t, rn);
    int compare = op == TOK_CMP || op == TOK_NEQ || op == TOK_LT || op == TOK_GT || op == TOK_LE ||
                  op == TOK_GE;
    TypeId lw = compare ? (lt == T_INT_LIT ? rt : lt) : (want != T_NONE ? want : T_NONE);
    TypeId rw = compare ? (rt == T_INT_LIT ? lt : rt) : lw;
    if (!compare)
    {
        TypeId result = typed_type(w->t, n);
        lw = rw = result;
    }
    else if (lt == T_INT_LIT && rt == T_INT_LIT) // two unsized constants: compared exactly
    {
        int64_t a, b;
        int above_a = 0, above_b = 0;
        if (!typed_exact(w->t, w->f.m, ln, &a, &above_a) ||
            !typed_exact(w->t, w->f.m, rn, &b, &above_b))
        {
            not_exact(w, n);
        }
        __int128 x = above_a ? (__int128)(uint64_t)a : (__int128)a;
        __int128 y = above_b ? (__int128)(uint64_t)b : (__int128)b;
        int r = op == TOK_CMP   ? x == y
                : op == TOK_NEQ ? x != y
                : op == TOK_LT  ? x < y
                : op == TOK_GT  ? x > y
                : op == TOK_LE  ? x <= y
                                : x >= y;
        return konst_val(w, r, T_BOOL);
    }
    if ((op == TOK_CMP || op == TOK_NEQ) && lw == rw && type_kind(w->ts, lw) == T_STRUCT)
    {
        return lower_struct_equal(w, op, ln, rn, lw);
    }
    if ((op == TOK_CMP || op == TOK_NEQ) && is_view_or_array(w, lt) && is_view_or_array(w, rt))
    {
        return lower_view_equal(w, op, ln, rn, lt, rt);
    }
    if ((compare && (is_mem(w, lw) || is_mem(w, rw))) || lw == T_STR)
    {
        unsupported(w, "== or != on two views or structs");
    }
    Val l = lower_expr(w, ln, lw), r = lower_expr(w, rn, rw);
    if (compare)
    {
        int uns = !is_signed(l.type) && !is_signed(r.type);
        if ((l.type == T_U64 || r.type == T_U64) && !uns)
        {
            return (Val){T_BOOL, compare_u64_signed(w, op, l, r), 0};
        }
        if (type_kind(w->ts, l.type) == T_PTR || l.type == T_NIL)
        {
            unsupported(w, "comparing references");
        }
        MirOp lt_op = uns ? MIR_ltu : MIR_lts, le_op = uns ? MIR_leu : MIR_les;
        uint32_t d;
        switch (op)
        {
        case TOK_CMP:
            d = op_val(w, MIR_eq, l.reg, r.reg, 0);
            break;
        case TOK_NEQ:
            d = op_val(w, MIR_ne, l.reg, r.reg, 0);
            break;
        case TOK_LT:
            d = op_val(w, lt_op, l.reg, r.reg, 0);
            break;
        case TOK_GT:
            d = op_val(w, lt_op, r.reg, l.reg, 0);
            break;
        case TOK_LE:
            d = op_val(w, le_op, l.reg, r.reg, 0);
            break;
        default:
            d = op_val(w, le_op, r.reg, l.reg, 0);
            break;
        }
        return (Val){T_BOOL, d, 0};
    }
    TypeId t = l.type;
    uint32_t d;
    switch (op)
    {
    case TOK_PLUS:
        d = op_val(w, MIR_add, l.reg, r.reg, 0);
        break;
    case TOK_MINUS:
        d = op_val(w, MIR_sub, l.reg, r.reg, 0);
        break;
    case TOK_STAR:
        d = op_val(w, MIR_mul, l.reg, r.reg, 0);
        break;
    case TOK_SLASH:
    {
        Label *stop = trap_label(w, 1, site_text(w, n->tok, "division by zero"));
        branch(w, MIR_br_ifz, r.reg, 0, stop);
        d = op_val(w, is_signed(t) ? MIR_divs : MIR_divu, l.reg, r.reg, 0);
        break;
    }
    default:
        unsupported(w, "this operator");
    }
    return (Val){t, fit_to(w, d, t), 0};
}

// A name that stands for a type given to the specialization being lowered (its `T`).
static int typed_param_name_is_type(Lw *w, const Node *id, TypeId *type)
{
    return w->f.sym && w->f.sym->spec && (*type = typed_bound(w->t, w->f.m, id->tok)) != T_NONE;
}

// ---- type descriptors: `typeof(x)` (std.type) ---------------------------------------------------

// Is `t` std's `*any`: a reference that carries the descriptor of what it points to?
static int is_any_ptr(Lw *w, TypeId t)
{
    if (type_kind(w->ts, t) != T_PTR)
    {
        return 0;
    }
    Sym *st = typed_struct_of(w->t, t);
    return st && st->name && st->len == 3 && !memcmp(st->name, "any", 3) && typed_mod(w->t, st->unit)->in_std;
}

// Is `t` std's `type`: the descriptor of a type, given as a value (`size_of(u32)`)?
static int is_descriptor(Lw *w, TypeId t)
{
    Sym *st = type_kind(w->ts, t) == T_STRUCT || type_kind(w->ts, t) == T_PTR ? typed_struct_of(w->t, t) : NULL;
    return st && st->name && st->len == 4 && !memcmp(st->name, "type", 4) && typed_mod(w->t, st->unit)->in_std;
}

// Is `n` (parens skipped) a `typeof(x)` of a type known while compiling? Then `*t` is that type: x's
// type, or the type x names. (An *any's is read at run time: not here.)
static int typeof_static(Lw *w, const Node *n, TypeId *t)
{
    while (n->kind == AST_ParenGroup)
    {
        n = n->ParenGroup.expr;
    }
    if (n->kind != AST_Call || n->Call.callee->kind != AST_Ident || !n->Call.args || n->Call.args->next ||
        !is_word(w, n->Call.callee->tok, "typeof") || typed_ref(w->t, n->Call.callee) ||
        var_find(w, n->Call.callee->tok))
    {
        return 0;
    }
    const Node *arg = n->Call.args;
    TypeId at = typed_type(w->t, arg), given;
    if (arg->kind == AST_Ident && !var_find(w, arg->tok) && typed_param_name_is_type(w, arg, &given))
    {
        at = given; // `typeof(T)`: the type the call gave
    }
    else if (type_kind(w->ts, at) == T_TYPE)
    {
        at = type_find(w->ts, T_STRUCT, type_ref(w->ts, at)); // (the check made it)
    }
    if (at == T_NONE || at == T_EXTERN || at == T_INT_LIT || is_any_ptr(w, at))
    {
        return 0; // an *any's descriptor is read at run time
    }
    *t = at;
    return 1;
}

// A descriptor of type `t` and of every type its fields reach, written into the frame: five words
// (id, size, align, fields, the members) and a (offset, descriptor) pair for each field, as std's
// `type` and `member` lay them out. The id is the interned type: one number per type.
enum { DESC_MAX = 64 };

typedef struct
{
    TypeId type[DESC_MAX];
    uint32_t word[DESC_MAX]; // where each one starts, in words
    uint32_t n, words;
} Descs;

static uint32_t desc_fields(Lw *w, TypeId t)
{
    Sym *st = type_kind(w->ts, t) == T_STRUCT ? typed_struct_of(w->t, t) : NULL;
    return st ? typed_nfields(w->t, st) : 0;
}

static int desc_find(const Descs *d, TypeId t)
{
    for (uint32_t i = 0; i < d->n; i++)
    {
        if (d->type[i] == t)
        {
            return (int)i;
        }
    }
    return -1;
}

static void desc_collect(Lw *w, Descs *d, TypeId t)
{
    if (desc_find(d, t) >= 0)
    {
        return;
    }
    if (d->n >= DESC_MAX)
    {
        unsupported(w, "a descriptor that reaches more than 64 types");
    }
    uint32_t me = d->n++;
    d->type[me] = t;
    d->word[me] = d->words;
    uint32_t nf = desc_fields(w, t);
    d->words += 5 + 2 * nf;
    Sym *st = nf ? typed_struct_of(w->t, t) : NULL;
    for (uint32_t k = 0; k < nf; k++)
    {
        desc_collect(w, d, typed_field_type(w->t, st, k));
    }
}

static Val lower_typeof_value(Lw *w, TypeId t, TypeId result)
{
    Descs d = {{0}, {0}, 0, 0};
    desc_collect(w, &d, t);
    uint32_t base = op_val(w, MIR_addi, w->f.fp, 0, frame_alloc(w, d.words * 8, 8));
    for (uint32_t i = 0; i < d.n; i++)
    {
        TypeId ty = d.type[i];
        uint32_t nf = desc_fields(w, ty), at = d.word[i] * 8;
        uint32_t size = typed_size(w->t, ty);
        uint32_t words[4] = {konst(w, type_number(w, ty)), konst(w, size ? size : 0),
                             konst(w, typed_align(w->t, ty) ? typed_align(w->t, ty) : 1),
                             konst(w, nf)};
        for (uint32_t k = 0; k < 4; k++)
        {
            emit(w, MIR_store, 0, base, words[k], (int64_t)(at + 8 * k));
        }
        emit(w, MIR_store, 0, base, nf ? op_val(w, MIR_addi, base, 0, at + 40) : konst(w, 0),
             (int64_t)(at + 32));
        Sym *st = nf ? typed_struct_of(w->t, ty) : NULL;
        for (uint32_t k = 0; k < nf; k++)
        {
            int of = desc_find(&d, typed_field_type(w->t, st, k));
            emit(w, MIR_store, 0, base, konst(w, typed_field_offset(w->t, st, k)),
                 (int64_t)(at + 40 + 16 * k));
            emit(w, MIR_store, 0, base, op_val(w, MIR_addi, base, 0, d.word[of] * 8),
                 (int64_t)(at + 48 + 16 * k));
        }
    }
    return (Val){result, base, 0};
}

static Val lower_selector(Lw *w, const Node *n)
{
    TypeId given;
    TypeId described;
    if (n->kind == AST_Selector && typeof_static(w, n->Selector.target, &described))
    {
        static const char *const names[4] = {"id", "size", "align", "fields"};
        for (int i = 0; i < 4; i++)
        {
            if (is_word(w, n->tok, names[i]))
            {
                uint32_t size = typed_size(w->t, described), align = typed_align(w->t, described);
                int64_t v[4] = {i ? 0 : type_number(w, described), size, align ? align : 1,
                                (int64_t)desc_fields(w, described)};
                return konst_val(w, v[i], T_U64);
            }
        }
    }
    if (n->Selector.target->kind == AST_Ident && !var_find(w, n->Selector.target->tok) &&
        is_word(w, n->tok, "size") && typed_param_name_is_type(w, n->Selector.target, &given))
    {
        return konst_val(w, size_of(w, given), T_U64); // `T.size`: T is the type the call gave
    }
    Sym *ref = typed_ref(w->t, n);
    if (ref && (ref->flags & SYM_F_ERROR))
    {
        return konst_val(w, (int64_t)typed_error_id(w->t, ref), T_ERROR); // `util.bad`
    }
    if (ref && (ref->kind == SYM_CONST || ref->kind == SYM_FIELD) && !ref->owner)
    {
        Sym *target = typed_target(w->t, ref); // a constant of another module, as written there
        Val lit;
        if (target && (target->kind == SYM_CONST || target->kind == SYM_FIELD) && !target->owner &&
            global_literal(w, target, &lit))
        {
            return lit;
        }
    }
    TypeId tt = typed_type(w->t, n->Selector.target);
    TypeId base = type_kind(w->ts, tt) == T_PTR ? (TypeId)type_ref(w->ts, tt) : tt;
    Place bp;
    int in_body = !ref && body_of(w, n, n->Selector.target, &bp, &base);
    if (!ref && (is_slice(w, base) || type_kind(w->ts, base) == T_ARRAY))
    {
        if (is_word(w, n->tok, "len") && type_kind(w->ts, base) == T_ARRAY)
        {
            return konst_val(w, type_len(w->ts, base), T_U64);
        }
        Place p;
        if (in_body)
        {
            p = bp;
        }
        else if (base == tt)
        {
            p = lower_place(w, n->Selector.target);
        }
        else
        {
            Val v = lower_expr(w, n->Selector.target, T_NONE);
            p = place_mem(v.reg, 0, base);
        }
        if (is_word(w, n->tok, "len"))
        {
            return place_load(w, place_mem(place_addr(w, p), 8, T_U64));
        }
        if (is_word(w, n->tok, "at"))
        {
            return place_load(w, place_mem(place_addr(w, p), 0, T_U64));
        }
        unsupported(w, "this member of a collection");
    }
    return place_load(w, lower_place(w, n));
}

static void lower_print(Lw *w, const Node *call, int newline);
static Val lower_sysput(Lw *w, const Node *call);

// A value as the memory a callee may take and write: a copy, unless it is already one's own.
static uint32_t owned_copy(Lw *w, Val v)
{
    if (v.fresh)
    {
        return v.reg;
    }
    uint32_t size = size_of(w, v.type);
    uint32_t slot = slot_addr(w, v.type);
    copy_mem(w, slot, v.reg, size);
    return slot;
}

// The register that carries `v` as the parameter of type `pt`.
static uint32_t as_argument(Lw *w, Val v, TypeId pt, int context)
{
    if (!is_mem(w, pt) ||
        context) // (a context is a reference: the callee's writes reach the caller's)
    {
        return v.reg;
    }
    if (is_slice(w, pt))
    {
        return coerce_to(w, v, pt).reg; // a slice is only read by what it is given to
    }
    return owned_copy(w, v);
}

// Does the argument `a`, given to a parameter of type `pt`, leave this function's frame out of
// the callee's reach? (A call that ends the function may then be a jump: nothing it is given
// needs the frame the jump leaves.) `shared`: an immutable value passed as it is.
static int arg_is_free(Lw *w, const Node *a, TypeId pt, int shared)
{
    while (a && a->kind == AST_ParenGroup)
    {
        a = a->ParenGroup.expr;
    }
    Var *v = a && a->kind == AST_Ident ? var_find(w, a->tok) : NULL;
    if (is_mem(w, pt))
    {
        return shared && v && !v->own;
    }
    if (type_kind(w->ts, pt) == T_PTR)
    {
        return v && v->param && !v->mut && !v->own;
    }
    return 1; // a number, a bool, an error: no address
}

// Is fn given a reference, by a parameter or by what a literal given to it captures?
static int takes_reference(Lw *w, Sym *fn)
{
    for (const Node *q = typed_fn_params(w->t, fn); q; q = q->next)
    {
        if (!param_is_known(w, fn, q) && type_kind(w->ts, typed_param_type(w->t, fn, q)) == T_PTR)
        {
            return 1;
        }
    }
    TypedHidden h;
    for (uint32_t k = 0; typed_hidden(w->t, fn, k, &h); k++)
    {
        if (type_kind(w->ts, h.type) == T_PTR)
        {
            return 1;
        }
    }
    return 0;
}

// May `held`, an immutable value in memory, be passed to fn's parameter `p` as it is? Not when fn
// writes it, nor when a reference given beside it may reach the same memory (`both(a, &a)`): fn
// takes a copy. A parameter this function was given beside a reference is apart from it already
// (whoever called made that copy), so passing both on, as a loop over an array does, takes none.
static int may_share(Lw *w, Sym *fn, const Node *p, const Var *held)
{
    if (typed_fn_writes(w->t, fn, p->tok))
    {
        return 0;
    }
    return !takes_reference(w, fn) ||
           (held->param && !held->own && w->f.sym && takes_reference(w, w->f.sym) &&
            !typed_fn_writes(w->t, w->f.sym, held->tok));
}

enum
{
    MAX_GIVEN = 60
};

static Given give(Lw *w, Val v, TypeId pt, int as_is)
{
    return (Given){as_argument(w, v, pt, as_is), as_is || !is_mem(w, pt) || is_slice(w, pt) ? T_NONE : pt};
}

// What `call` gives the function of `c`, in the order it takes it: the receiver, the arguments and
// the captures. *free_args stays set while nothing given points into this function's frame.
static uint32_t call_gives(Lw *w, const Node *call, Callee c, Given *given, int *free_args)
{
    Sym *fn = c.fn;
    uint32_t n = 0;
    if (c.recv && c.on_type) // `rec.fill(x)`: self is a new zeroed struct
    {
        given[n++] = (Given){zero_value(w, typed_struct_type(w->t, fn->owner)).reg, T_NONE};
        *free_args = 0;
    }
    else if (c.recv) // the method's `self`: the address of the struct it is called on
    {
        TypeId rt = typed_type(w->t, c.recv);
        const Node *rn = c.recv;
        while (rn->kind == AST_ParenGroup)
        {
            rn = rn->ParenGroup.expr;
        }
        Var *rv = rn->kind == AST_Ident ? var_find(w, rn->tok) : NULL;
        *free_args &= rv && !rv->own && (type_kind(w->ts, rt) != T_PTR || (rv->param && !rv->mut));
        if (type_kind(w->ts, rt) == T_PTR)
        {
            given[n++] = (Given){lower_expr(w, c.recv, T_NONE).reg, T_NONE};
        }
        else
        {
            given[n++] = (Given){place_addr(w, lower_place(w, c.recv)), T_NONE};
        }
    }
    const Node *params = typed_fn_params(w->t, fn);
    const Node *a = call->Call.args;
    int arity = count_nodes(params), contexts = 0;
    for (const Node *p = params; p; p = p->next)
    {
        contexts += (p->flags & AST_F_CONTEXT) != 0;
    }
    int fills = contexts && count_nodes(a) < arity; // the call leaves its contexts out
    for (const Node *p = params; p; p = p->next)
    {
        if (param_is_known(w, fn, p)) // `T: type`, `f: function(T)` of a specialization
        {
            a = a ? a->next : a;
            continue;
        }
        if (!p->Param.type && !(fn->flags & SYM_F_LITERAL))
        {
            unsupported(w, "a parameter with no type");
        }
        TypeId pt = typed_param_type(w->t, fn, p);
        if (pt == T_NONE || pt == T_EXTERN || type_kind(w->ts, pt) == T_FUNC)
        {
            unsupported(w, "a parameter type this stage does not cover");
        }
        Val v;
        int shared =
            0; // an immutable value that this function owns, given to a parameter nobody writes
        if (a && !(p->flags & (AST_F_CONTEXT | AST_F_MUT)) && is_mem(w, pt) && !is_slice(w, pt))
        {
            const Node *x = a;
            while (x->kind == AST_ParenGroup)
            {
                x = x->ParenGroup.expr;
            }
            Var *held = x->kind == AST_Ident ? var_find(w, x->tok) : NULL;
            shared = held && held->mem && !held->mut && held->type == pt &&
                     may_share(w, fn, p, held);
        }
        if ((p->flags & AST_F_CONTEXT) && fills) // the caller's own value of that name
        {
            Var *held = var_find(w, p->tok);
            if (!held && pt == T_STR && typed_tok_is(w->t, typed_mod(w->t, fn->unit), p->tok, "site"))
            {
                v = site_val(w, call); // the compiler knows where this call is
                *free_args &= 0;
            }
            else if (!held)
            {
                unsupported(w, "a context the caller does not hold");
            }
            else
            {
                v = var_value(w, held);
                *free_args &= held->param && !held->own;
            }
        }
        else if (a)
        {
            *free_args &= arg_is_free(w, a, pt, shared);
            v = lower_expr(w, a, pt);
            a = a->next;
        }
        else // a default: written in the callee's file
        {
            const Mod *caller = w->f.m;
            w->f.m = typed_mod(w->t, fn->unit);
            *free_args &= !is_mem(w, pt) && type_kind(w->ts, pt) != T_PTR;
            const int side = typed_default_side(w->t, p->Param.deflt, pt); // (it is not typed)
            v = lower_expr(w, p->Param.deflt, side > 0 ? side_value_type(w, pt, side - 1) : pt);
            v = side > 0 ? union_make(w, pt, side - 1, v) : v;
            w->f.m = caller;
        }
        if (n >= 60)
        {
            unsupported(w, "a call with more than 60 values");
        }
        given[n++] = give(w, v, pt, (p->flags & AST_F_CONTEXT) != 0 || shared);
    }
    // the captures of a literal, and of the literals given to fn: the locals they read, with the
    // values they have at this call
    TypedHidden h;
    for (uint32_t k = 0; typed_hidden(w->t, fn, k, &h); k++)
    {
        Var *held = var_hidden(w, &h);
        if (!held || n >= 60)
        {
            unsupported(w, "a capture this stage does not cover");
        }
        int on = held->passed && fn != h.lit; // passed on as it came: only the literal takes a copy
        *free_args &= on || (!is_mem(w, h.type) && (type_kind(w->ts, h.type) != T_PTR ||
                                                   (held->param && !held->mut && !held->own)));
        given[n++] = on ? (Given){held->reg, T_NONE} : give(w, var_value(w, held), h.type, 0);
    }
    return n;
}

static Val lower_call_fn(Lw *w, const Node *written, Callee c, TypeId want)
{
    (void)want;
    const Node *call = typed_made(w->t, written); // `xs.push(v)` is push(&xs, v): its arguments
    Sym *fn = c.fn;
    uint32_t id = fn_index(w, fn);
    if (id == UINT32_MAX)
    {
        unsupported(w, "a call the reach pass did not find");
    }
    Shape sh = shape_of(w, fn);
    TypeId ret = sh.ret;
    if (ret == T_NONE || ret == T_EXTERN)
    {
        unsupported(w, "a result this stage does not cover");
    }
    int guarded = w->f.guard == written;
    // in a branch of a fork: a stop below ends the branch, and is kept
    int kept = !guarded && w->f.branch && !typed_fn_returns(w->t, fn);
    uint32_t stopped = 0;
    int free_args = !guarded; // nothing given points into this function's frame
    uint32_t args[64], n = 0, block = 0, gslot = 0;
    Val result = void_val();
    if (sh.two) // the value and its word, in a block of this frame
    {
        uint32_t off = frame_alloc(w, sh.size, 8);
        block = op_val(w, MIR_addi, w->f.fp, 0, off);
        free_args = 0;
        if (guarded)
        {
            emit(w, MIR_zero, 0, block, 0, sh.size);
        }
        args[n++] = block;
    }
    else if (is_mem(w, ret))
    {
        free_args &= w->f.result_into != 0;
        result = (Val){ret, w->f.result_into ? w->f.result_into : slot_addr(w, ret), 1};
        w->f.result_into = 0;
        if (guarded)
        {
            emit(w, MIR_zero, 0, result.reg, 0, size_of(w, ret));
        }
        args[n++] = result.reg;
    }
    if (guarded && !sh.two) // where a stop below leaves its kind
    {
        uint32_t off = frame_alloc(w, 8, 8);
        gslot = op_val(w, MIR_addi, w->f.fp, 0, off);
        emit(w, MIR_store, 0, gslot, konst(w, 0), 0);
    }
    Given given[MAX_GIVEN];
    uint32_t ngiven = c.kept ? c.kept->n : call_gives(w, call, c, given, &free_args);
    free_args &= !c.kept;
    for (uint32_t i = 0; i < ngiven; i++)
    {
        Given g = c.kept ? c.kept->given[i] : given[i];
        args[n++] = c.kept && g.copy != T_NONE ? owned_copy(w, (Val){g.copy, g.reg, 0}) : g.reg;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        emit(w, MIR_arg, 0, args[i], 0, i);
    }
    if (n > w->f.nouts)
    {
        w->f.nouts = n;
    }
    uint32_t d = reg_new(w);
    w->f.last_d = d;
    if (kept)
    {
        stopped = op_val(w, MIR_addi, w->f.fp, 0, frame_alloc(w, 8, 8));
        emit(w, MIR_store, 0, stopped, konst(w, 0), 0);
        emit(w, MIR_callf, d, stopped, w->f.branch->rec, id);
        uint32_t kind = reg_new(w);
        emit(w, MIR_load, kind, stopped, 0, 0);
        branch(w, MIR_br_if, kind, 0, &w->f.branch->done);
    }
    else if (guarded)
    {
        emit(w, MIR_callg, d, sh.two ? op_val(w, MIR_addi, block, 0, sh.eoff) : gslot, 0, id);
    }
    else
    {
        emit(w, MIR_call, d, 0, free_args ? 1 : 0, id);
    }
    if (sh.two || guarded)
    {
        uint32_t e = sh.two ? block_word(w, sh, block) : 0;
        if (!sh.two)
        {
            e = reg_new(w);
            emit(w, MIR_load, e, gslot, 0, 0);
        }
        w->f.last_block = block;
        w->f.last_e = e;
        if (sh.nil && w->f.handled != written)
        {
            unsupported(w, "a nil that nothing takes");
        }
        if (sh.fails && w->f.handled != written)
        {
            propagate(w, e);
        }
    }
    if (sh.two)
    {
        if (ret == T_VOID)
        {
            return void_val();
        }
        if (is_mem(w, ret))
        {
            return (Val){ret, block, 1};
        }
        return place_load(w, place_mem(block, 0, ret));
    }
    if (is_mem(w, ret))
    {
        return result;
    }
    if (ret == T_VOID)
    {
        return void_val();
    }
    return (Val){ret, d, 0};
}

static Val lower_convert(Lw *w, const Node *call, Callee c)
{
    const Node *arg = call->Call.args;
    Val v = lower_expr(w, arg, c.to);
    if (!type_is_int(v.type) && v.type != T_BOOL)
    {
        unsupported(w, "a conversion of this value");
    }
    return (Val){c.to, fit_to(w, v.reg, c.to), 0};
}

enum { TRAP_PARTS = 8 };

// A stop whose text has nd parts that only the run knows, each between two the compiler does (seg).
static void stop_str(Lw *w, int kind, const char *const *seg, const Val *dyn, uint32_t nd)
{
    uint32_t regs[2 * TRAP_PARTS];
    for (uint32_t i = 0; i < nd; i++)
    {
        regs[2 * i] = reg_new(w);
        regs[2 * i + 1] = reg_new(w);
        emit(w, MIR_load, regs[2 * i], dyn[i].reg, 0, 0);
        emit(w, MIR_load, regs[2 * i + 1], dyn[i].reg, 0, 8);
    }
    for (uint32_t i = 0; i < 2 * nd; i++)
    {
        emit(w, MIR_arg, 0, regs[i], 0, i);
    }
    uint32_t msg = w->msgs.len;
    for (uint32_t i = 0; i <= nd; i++)
    {
        VEC_PUSH(LOG(w), &w->msgs, plain_text(seg[i]));
        VEC_PUSH(LOG(w), &w->kinds, (uint8_t)kind);
    }
    if (w->f.branch)
    {
        emit(w, MIR_hold_str, 0, w->f.branch->rec, 0, msg);
        jump(w, &w->f.branch->done);
        return;
    }
    emit(w, MIR_trap_str, 0, 0, 0, msg);
    w->f.dead = 1;
}

// `assert(cond)` run by the compiler: a false condition is a stop that says where and which call
// (std's assert is `true: {}, false: trap(site, " is false\n")`; its body is not checked here).
static Val lower_assert(Lw *w, const Node *call)
{
    const Node *cond = call->Call.args;
    if (!cond || (cond->next && cond->next->next))
    {
        unsupported(w, "assert with more than a condition and its text");
    }
    Val v = lower_expr(w, cond, T_BOOL);
    if (cond->next) // the `site` given by hand: a text only the run knows
    {
        Val text = lower_expr(w, cond->next, T_STR);
        Label ok;
        label_init(&ok);
        branch(w, MIR_br_if, v.reg, 0, &ok);
        const char *const seg[2] = {"", " is false\n"};
        stop_str(w, 3, seg, &text, 1);
        place(w, &ok);
        return void_val();
    }
    const Mod *m = w->f.m;
    const Token *t = &m->unit.toks[call->Call.callee->tok];
    const char *src = m->unit.src + t->start;
    uint32_t len = 0;
    for (int depth = 0; src[len] && src[len] != '\n'; len++)
    {
        depth += src[len] == '(';
        depth -= src[len] == ')';
        if (src[len] == ')' && depth == 0)
        {
            len++;
            break;
        }
    }
    char *what = REGION_NEW(PROG, char, len + 16);
    snprintf(what, len + 16, "%.*s is false", (int)len, src);
    branch(w, MIR_br_ifz, v.reg, 0, trap_label(w, 3, site_text(w, call->Call.callee->tok, what)));
    return void_val();
}

// `trap(a, b)`, `panic(a, b)`: the texts as they are, to the error output, then the stop (a `panic`
// the caller can catch: panic.raised). Literals are joined at compile time; a text that is not a
// literal (a `site`, a string the caller gave) is written by the stop itself, between the literals
// before it and after it.
static Val lower_trap(Lw *w, const Node *call)
{
    char *seg[TRAP_PARTS + 1];
    Val dyn[TRAP_PARTS];
    uint32_t nd = 0;
    size_t cap = 1;
    for (const Node *a = call->Call.args; a; a = a->next)
    {
        uint32_t len = 0;
        if (a->kind == AST_StringLit)
        {
            string_bytes(w, a, &len);
        }
        cap += len;
    }
    seg[0] = REGION_NEW(PROG, char, cap);
    size_t at = 0;
    seg[0][0] = 0;
    for (const Node *a = call->Call.args; a; a = a->next)
    {
        if (a->kind == AST_StringLit)
        {
            uint32_t len;
            uint8_t *bytes = string_bytes(w, a, &len);
            memcpy(seg[nd] + at, bytes, len);
            at += len;
            seg[nd][at] = 0;
            continue;
        }
        if (nd >= TRAP_PARTS)
        {
            unsupported(w, "trap or panic with more than eight texts the compiler does not know");
        }
        dyn[nd] = lower_expr(w, a, T_STR);
        if (dyn[nd].type != T_STR)
        {
            unsupported(w, "trap or panic with a text that is not a string");
        }
        nd++;
        seg[nd] = REGION_NEW(PROG, char, cap);
        seg[nd][0] = 0;
        at = 0;
    }
    if (!nd)
    {
        jump(w, trap_label(w, 6, plain_text(seg[0])));
        return void_val();
    }
    stop_str(w, 6, (const char *const *)seg, dyn, nd);
    return void_val();
}

// `call(n, a, ...)`: a system call of up to seven words. A []u8 gives the address of its bytes.
static Val lower_syscall(Lw *w, const Node *call)
{
    uint32_t regs[7];
    uint32_t n = 0;
    for (const Node *a = call->Call.args; a; a = a->next)
    {
        if (n >= 7)
        {
            unsupported(w, "std.sys.call with more than seven values");
        }
        Val v = lower_expr(w, a, T_NONE);
        if (v.type == T_STR)
        {
            uint32_t ptr = reg_new(w);
            emit(w, MIR_load, ptr, v.reg, 0, 0);
            regs[n++] = ptr;
        }
        else if (type_is_int(v.type) || v.type == T_INT_LIT || v.type == T_BOOL ||
                 type_kind(w->ts, v.type) == T_PTR)
        {
            regs[n++] = v.reg;
        }
        else
        {
            unsupported(w, "std.sys.call with a value of this type");
        }
    }
    while (n < 7)
    {
        regs[n++] = konst(w, 0);
    }
    for (uint32_t i = 0; i < 7; i++)
    {
        emit(w, MIR_arg, 0, regs[i], 0, i);
    }
    uint32_t d = reg_new(w);
    emit(w, MIR_sys, d, 0, 0, 0);
    return (Val){T_I64, d, 0};
}

static Val lower_call(Lw *w, const Node *n, TypeId want)
{
    Callee c = callee_of(w, n);
    switch (c.kind)
    {
    case CALL_PRINT:
        lower_print(w, n, 1);
        return void_val();
    case CALL_WRITE:
        lower_print(w, n, 0);
        return void_val();
    case CALL_CONVERT:
        return lower_convert(w, n, c);
    case CALL_SYSPUT:
        return lower_sysput(w, n);
    case CALL_ASSERT:
        return lower_assert(w, n);
    case CALL_TRAP:
        return lower_trap(w, n);
    case CALL_TYPEOF:
    {
        TypeId t;
        if (!typeof_static(w, n, &t))
        {
            const Node *arg = n->Call.args;
            if (!arg || arg->next || !is_any_ptr(w, typed_type(w->t, arg)))
            {
                unsupported(w, "typeof of a value this stage does not describe");
            }
            // an *any's: the address of its descriptor is its second word
            Val a = lower_expr(w, arg, T_NONE);
            uint32_t desc = reg_new(w);
            emit(w, MIR_load, desc, a.reg, 0, 8);
            return (Val){typed_type(w->t, n), desc, 0};
        }
        return lower_typeof_value(w, t, typed_type(w->t, n));
    case CALL_LOAD:
    {
        const Node *p = n->Call.args->next; // (the type is the check's: the call's own)
        Val from = lower_expr(w, p, T_NONE);
        Val off = lower_expr(w, p->next, T_U64);
        return place_load(w, place_mem(op_val(w, MIR_add, from.reg, off.reg, 0), 0, typed_type(w->t, n)));
    }
    case CALL_ANYCAST:
    {
        // `point(a)`: the *point an *any holds; the program stops if it holds another type
        const Node *arg = n->Call.args;
        Val a = lower_expr(w, arg, T_NONE);
        uint32_t desc = reg_new(w), id = reg_new(w), at = reg_new(w);
        emit(w, MIR_load, desc, a.reg, 0, 8);
        emit(w, MIR_load, id, desc, 0, 0);
        TypeId to = typed_type(w->t, n);
        uint32_t want = konst(w, type_number(w, (TypeId)type_ref(w->ts, to)));
        branch(w, MIR_br_ifz, op_val(w, MIR_eq, id, want, 0), 0, trap_label(w, 4, site_text(w, n->tok, "the *any holds another type")));
        emit(w, MIR_load, at, a.reg, 0, 0);
        return (Val){to, at, 0};
    }
    }
    case CALL_SYSCALL:
        return lower_syscall(w, n);
    case CALL_FN:
        return lower_call_fn(w, n, c, want);
    default:
        unsupported(w, "a call to something that is not a function of the program");
    }
}

// ---- a place found again
// --------------------------------------------------------------------------
//
// `place = value` finds the place, with its limits checked, and then the value. A call in the value
// can give the array that the place is in other memory (`xs[0] = grow(&xs)`), so the place is then
// found again before the store, with its limits, from the same indexes and the same references.

enum
{
    HELD_MOST = 16,
};

typedef struct
{
    const Node *node;
    Val v;
    int known;
} HeldPart;

typedef struct Held
{
    HeldPart part[HELD_MOST];
    uint32_t n;
    int moves; // the array is found through memory that a call can write
} Held;

static void held_add(Held *h, const Node *n)
{
    if (h->n < HELD_MOST)
    {
        h->part[h->n] = (HeldPart){n, {0}, 0};
    }
    h->n++; // (too many matter only when the place moves)
}

static void held_in(Lw *w, Held *h, const Node *n);

// `xs[i]`, `xs[a..]` and `xs[..b]`: what xs holds, then the index. The array moves when its address
// and its length are not a local's.
static void held_index(Lw *w, Held *h, const Node *n)
{
    const Node *base = n->Index.target;
    const Sym *body = typed_body(w->t, n);
    TypeId t = typed_type(w->t, base);
    if (body)
    {
        int idx = typed_field_index(w->t, body->owner, body);
        t = idx < 0 ? T_NONE : typed_field_type(w->t, body->owner, (uint32_t)idx);
    }
    const int ref = type_kind(w->ts, t) == T_PTR;
    t = ref ? (TypeId)type_ref(w->ts, t) : t;
    while (base->kind == AST_ParenGroup)
    {
        base = base->ParenGroup.expr;
    }
    h->moves |= is_slice(w, t) && (body || ref || base->kind != AST_Ident || !var_find(w, base->tok));
    held_in(w, h, n->Index.target);
    held_add(h, n->Index.index);
}

static void held_selector(Lw *w, Held *h, const Node *n)
{
    const Sym *ref = typed_ref(w->t, n);
    if (!ref || ref->kind != SYM_CONST || ref->owner) // (not `util.counter`)
    {
        held_in(w, h, n->Selector.target);
    }
}

// The parts that are computed once of `n`, where a place starts, from the left.
static void held_in(Lw *w, Held *h, const Node *n)
{
    if (type_kind(w->ts, typed_type(w->t, n)) == T_PTR)
    {
        held_add(h, n); // (the place is what it refers to, whatever is done to it after)
        return;
    }
    switch (n->kind)
    {
    case AST_Ident:
        return;
    case AST_ParenGroup:
        held_in(w, h, n->ParenGroup.expr);
        return;
    case AST_Selector:
        held_selector(w, h, n);
        return;
    case AST_Index:
        held_index(w, h, n);
        return;
    case AST_UnaryOp:
        held_add(h, tok_kind(w, n->tok) == TOK_STAR ? n->UnaryOp.operand : n);
        return;
    default:
        held_add(h, n); // (a call, a match: its value)
        return;
    }
}

// The parts of the place itself, which is written and not read: what it held does not matter, not
// even a reference.
static void held_place(Lw *w, Held *h, const Node *n)
{
    while (n->kind == AST_ParenGroup)
    {
        n = n->ParenGroup.expr;
    }
    if (n->kind == AST_Selector)
    {
        held_selector(w, h, n);
    }
    else if (n->kind == AST_Index)
    {
        held_index(w, h, n);
    }
    // (a name, or `*p`: nothing in it moves)
}

// Is `res`, what an arm gives, the name of a function? Then the arm calls it (`u64: double`).
static Sym *arm_function(Lw *w, const Node *res)
{
    if (!res || res->kind != AST_Ident || var_find(w, res->tok))
    {
        return NULL;
    }
    Sym *r = typed_ref(w->t, res);
    Sym *fn = r ? typed_target(w->t, r) : NULL;
    return fn && fn->kind == SYM_METHOD ? fn : NULL;
}

// Does it call a function? One is called too where no call is written: by an arm that names it, and
// by a stage (`xs.(push: v)`).
static unsigned calls_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    MayStop *m = ctx;
    m->found |= (n->kind == AST_Call && callee_of(m->w, n).kind != CALL_CONVERT) ||
                (n->kind == AST_Match && typed_made(m->w->t, n) != n) ||
                (n->kind == AST_Arm && arm_function(m->w, n->Arm.result));
    return 0;
}

static Val lower_expr(Lw *w, const Node *n, TypeId want)
{
    for (uint32_t i = 0; w->f.held && i < w->f.held->n; i++)
    {
        HeldPart *part = &w->f.held->part[i];
        if (part->node == n)
        {
            if (!part->known)
            {
                Held *h = w->f.held;
                w->f.held = NULL;
                part->v = lower_expr(w, n, want);
                part->v.fresh = 0, part->known = 1;
                w->f.held = h;
            }
            return part->v;
        }
    }
    TypeId nt = typed_type(w->t, n);
    if (want != T_NONE && is_any_ptr(w, want) && type_kind(w->ts, nt) == T_PTR && !is_any_ptr(w, nt))
    {
        // a reference where an *any goes: the pair (address, descriptor of its type) in this frame
        Val at = lower_expr(w, n, T_NONE);
        Val desc = lower_typeof_value(w, (TypeId)type_ref(w->ts, nt), T_NONE);
        uint32_t pair = op_val(w, MIR_addi, w->f.fp, 0, frame_alloc(w, 16, 8));
        emit(w, MIR_store, 0, pair, at.reg, 0);
        emit(w, MIR_store, 0, pair, desc.reg, 8);
        return (Val){want, pair, 0};
    }
    int side = typed_side(w->t, n);
    if (side && w->f.sided != n && want != T_NONE && !typed_is_union(w->t, nt) &&
        typed_is_union(w->t, want))
    {
        nt = want; // the check types the value as the side; the union is where it goes
    }
    if (side && w->f.sided != n && nt != T_NONE && typed_is_union(w->t, nt)) // a side of a union
    {
        w->f.sided = n;
        Val v = lower_expr(w, n, side_value_type(w, nt, side - 1));
        w->f.sided = NULL;
        return union_make(w, nt, side - 1, v);
    }
    if (w->f.sided == n) // the value of the side itself
    {
        nt = want;
        if (n->kind == AST_NumberLit && want != T_NONE)
        {
            return coerce_literal(w, n, want);
        }
    }
    if (n->kind == AST_Match)
    {
        return lower_match(w, n, want, 0);
    }
    if (nt == T_INT_LIT || (nt == T_NONE && n->kind == AST_NumberLit)) // (a default is not typed)
    {
        return coerce_literal(w, n, want);
    }
    switch (n->kind)
    {
    case AST_ParenGroup:
        return lower_expr(w, n->ParenGroup.expr, want);
    case AST_StringLit:
        return string_val(w, n);
    case AST_Ident:
        return lower_ident(w, n, want);
    case AST_Selector:
        return lower_selector(w, n);
    case AST_Index:
        if (n->aux & (INDEX_FROM | INDEX_TO))
        {
            return slice_val(w, n);
        }
        return place_load(w, index_place(w, n));
    case AST_UnaryOp:
        return lower_unary(w, n, want);
    case AST_BinOp:
        return lower_binary(w, n, want);
    case AST_Call:
        return lower_call(w, n, want);
    case AST_StructLit:
        if (n->aux == 3) // `{}`: the zero of the type it is given to
        {
            return zero_value(w, nt != T_NONE ? nt : want);
        }
        return lower_struct_lit(w, n,
                                w->f.sided == n && want != T_NONE ? want : typed_type(w->t, n));
    case AST_NumberLit:
        unsupported(w, "a number that is not an integer");
    default:
        unsupported_node(w, "an expression", n);
    }
}

// Jumps to `l` when the condition is `when`; falls through otherwise.
static void lower_jump(Lw *w, const Node *cond, int when, Label *l)
{
    if (cond->kind == AST_ParenGroup)
    {
        lower_jump(w, cond->ParenGroup.expr, when, l);
        return;
    }
    TokenKind op = cond->kind == AST_BinOp ? (TokenKind)w->f.m->unit.toks[cond->tok].kind : TOK_EOF;
    if (op == TOK_AND || op == TOK_OR)
    {
        int is_and = op == TOK_AND;
        if (is_and != when) // `and` jumping on false, `or` jumping on true: either side decides
        {
            lower_jump(w, cond->BinOp.left, when, l);
            lower_jump(w, cond->BinOp.right, when, l);
        }
        else
        {
            Label skip;
            label_init(&skip);
            lower_jump(w, cond->BinOp.left, !when, &skip);
            lower_jump(w, cond->BinOp.right, when, l);
            place(w, &skip);
        }
        return;
    }
    if (cond->kind == AST_UnaryOp && tok_kind(w, cond->tok) == TOK_BANG)
    {
        lower_jump(w, cond->UnaryOp.operand, !when, l);
        return;
    }
    Val v = lower_expr(w, cond, T_BOOL);
    branch(w, when ? MIR_br_if : MIR_br_ifz, v.reg, 0, l);
}

// ---- matches ------------------------------------------------------------------------------------

static void lower_stmt(Lw *w, const Node *n);
static void lower_stmt_or_expr(Lw *w, const Node *r);

typedef struct
{
    uint32_t reg;
    TypeId type;
} Subject;

static int is_statement_node(const Node *r)
{
    int k = r->kind;
    return k == AST_Block || k == AST_Return || k == AST_Assign || k == AST_FieldDecl ||
           k == AST_If || k == AST_For;
}

// A text pattern: jumps to `miss` unless the string at `slice` (pointer, length) is that text.
static void text_miss(Lw *w, uint32_t slice, const Node *pat, Label *miss)
{
    uint32_t len;
    uint8_t *bytes = string_bytes(w, pat, &len);
    if (len > 256)
    {
        unsupported(w, "a text pattern over 256 bytes");
    }
    uint32_t have = reg_new(w);
    emit(w, MIR_load, have, slice, 0, 8);
    branch(w, MIR_br_ifz, op_val(w, MIR_eq, have, konst(w, len), 0), 0, miss);
    if (!len)
    {
        return;
    }
    uint32_t ptr = reg_new(w);
    emit(w, MIR_load, ptr, slice, 0, 0);
    for (uint32_t i = 0; i < len; i++)
    {
        uint32_t b = reg_new(w);
        emit(w, MIR_ld8u, b, ptr, 0, i);
        branch(w, MIR_br_ifz, op_val(w, MIR_eq, b, konst(w, bytes[i]), 0), 0, miss);
    }
}

// One column of an arm: jumps to `next` when the subject does not match the pattern.
static void pattern_miss(Lw *w, const Node *pat, Subject sub, Label *next)
{
    if (pat->aux & PAT_ANY)
    {
        return;
    }
    if (pat->aux & PAT_COND)
    {
        lower_jump(w, pat->Pattern.lo, 0, next);
        return;
    }
    if (typed_side(w->t, pat) && typed_is_union(w->t, sub.type)) // the side word is that side's
    {
        Val word = place_load(w, union_place(w, sub.reg, typed_struct_of(w->t, sub.type), -1));
        branch(w, MIR_br_ifz, op_val(w, MIR_eq, word.reg, konst(w, typed_side(w->t, pat) - 1), 0),
               0, next);
        return;
    }
    if (pat->aux & PAT_NAME) // equal to the value of a name, compared by value
    {
        Val v = lower_expr(w, pat->Pattern.lo, sub.type);
        Val s = {sub.type, sub.reg, 0};
        uint32_t same;
        if (is_slice(w, sub.type) && is_slice(w, v.type))
        {
            same = view_equal_regs(w, sub.reg, v.reg, size_of(w, view_elem(w, sub.type)));
        }
        else if ((v.type == T_U64) != (sub.type == T_U64) && (is_signed(v.type) || is_signed(sub.type)))
        {
            same = compare_u64_signed(w, TOK_CMP, s, v);
        }
        else
        {
            same = op_val(w, MIR_eq, sub.reg, v.reg, 0);
        }
        branch(w, MIR_br_ifz, same, 0, next);
        return;
    }
    TypedPattern tp;
    if (sub.type == T_STR && (pat->aux & PAT_TEXT))
    {
        text_miss(w, sub.reg, pat, next);
        return;
    }
    if (typed_pattern(w->t, w->f.m, pat, sub.type, &tp) && tp.kind != TP_TEXT &&
        !(typed_side(w->t, pat)))
    {
        if (tp.kind == TP_VALUE)
        {
            branch(w, MIR_br_ifz, op_val(w, MIR_eq, sub.reg, konst(w, (int64_t)tp.lo), 0), 0, next);
            return;
        }
        MirOp lt = is_signed(sub.type) ? MIR_lts : MIR_ltu;
        branch(w, MIR_br_if, op_val(w, lt, sub.reg, konst(w, (int64_t)tp.lo), 0), 0, next);
        branch(w, MIR_br_if, op_val(w, lt, konst(w, (int64_t)tp.hi), sub.reg, 0), 0, next);
        return;
    }
    unsupported(w, typed_side(w->t, pat) ? "an arm on a side of a union"
                                         : "an arm pattern this stage does not cover");
}

// ---- results: what a function gives back, and stages on the ones that can fail ------------------

static int is_error_stage(Lw *w, const Node *n);
static Val lower_error_stage(Lw *w, const Node *n, TypeId want, int statement, int returned);
static Val lower_match_in(Lw *w, const Node *n, TypeId want, int statement, int returned);

// Stores `v` as this function's result.
static void store_result(Lw *w, Val v)
{
    Fn *f = &w->f;
    TypeId ret = f->sh.ret;
    if (f->sh.two)
    {
        if (v.type == T_NIL || v.type == T_ERROR) // no value: the word says why
        {
            if (v.type == T_NIL ? !f->sh.nil : !f->sh.fails)
            {
                unsupported(w, "a nil or an error returned where the result cannot say so");
            }
            emit(w, MIR_zero, 0, f->sret, 0, f->sh.eoff);
            emit(w, MIR_store, 0, f->sret, v.type == T_NIL ? konst(w, 1) : v.reg, f->sh.eoff);
            return;
        }
        if (ret != T_VOID)
        {
            place_store(w, place_mem(f->sret, 0, ret), v);
        }
        emit(w, MIR_store, 0, f->sret, konst(w, 0), f->sh.eoff);
        return;
    }
    if (ret == T_ERROR)
    {
        assign(w, 0, v.reg);
        return;
    }
    v = coerce_to(w, v, ret);
    if (is_mem(w, ret))
    {
        copy_mem(w, f->sret, v.reg, size_of(w, ret));
    }
    else
    {
        assign(w, 0, v.reg);
    }
}

// The value of `expr` as this function's result: an error stage there is the function's way
// out (each arm returns its own value), a call that gives the same kind of result passes it on.
static void lower_result(Lw *w, const Node *expr)
{
    Fn *f = &w->f;
    const Node *x = expr;
    while (x->kind == AST_ParenGroup)
    {
        x = x->ParenGroup.expr;
    }
    if (x->kind == AST_Match && typed_made(w->t, x) != x) // `return xs.(fold(...))`: the call it is
    {
        lower_result(w, typed_made(w->t, x));
        return;
    }
    if (x->kind == AST_Match && is_error_stage(w, x) && !f->sh.two)
    {
        lower_error_stage(w, x, f->sh.ret, 0, 1);
        return;
    }
    if (x->kind == AST_Match && !is_error_stage(w, x) && x->Match.subject &&
        (!(x->aux & MATCH_PARTIAL) ||
         (!x->Match.subject->next && typed_is_union(w->t, typed_type(w->t, x->Match.subject)))))
    {
        lower_match_in(w, x, f->sh.ret, 0, 1);
        return;
    }
    if (f->sh.two && x->kind == AST_Call)
    {
        Callee c = callee_of(w, x);
        if (c.kind == CALL_FN)
        {
            Shape cs = shape_of(w, c.fn);
            if (cs.two && cs.ret == f->sh.ret && cs.fails == f->sh.fails && cs.nil == f->sh.nil)
            {
                const Node *saved = f->handled;
                f->handled = x;
                lower_call_fn(w, x, c, T_NONE);
                f->handled = saved;
                copy_mem(w, f->sret, f->last_block, f->sh.size);
                return;
            }
        }
    }
    if (!f->sh.two && is_mem(w, f->sh.ret) && x->kind == AST_Call)
    {
        Callee c = callee_of(w, x);
        if (c.kind == CALL_FN)
        {
            Shape cs = shape_of(w, c.fn);
            if (!cs.two && cs.ret == f->sh.ret) // the callee writes into this function's own result
            {
                f->result_into = f->sret;
                lower_call_fn(w, x, c, T_NONE);
                f->result_into = 0;
                emit(w, MIR_move, 0, f->last_d, 0, 0); // (what a tail call is made of)
                return;
            }
        }
    }
    store_result(w, lower_expr(w, x, f->sh.ret));
}

// What an arm of a stage on a call that can fail tests (guards.md §5): a type as a pattern says
// which side, an error's name one error, anything else the value.
typedef enum
{
    EARM_ANY,
    EARM_ERROR,
    EARM_NAME, // an error's name (nil: no error): *id
    EARM_VALUE_TYPE,
    EARM_VALUE,
} ErrorArm;

static ErrorArm error_arm(Lw *w, const Node *pat, uint64_t *id)
{
    *id = 0;
    if (pat->aux & PAT_ANY)
    {
        return EARM_ANY;
    }
    const Node *e = pat->Pattern.lo;
    if (!(pat->aux & PAT_NAME) || !e || (e->kind != AST_Ident && e->kind != AST_Selector))
    {
        return EARM_VALUE;
    }
    if (e->kind == AST_Selector) // `panic.division`: a module's error
    {
        Sym *r = typed_ref(w->t, e);
        if (r && (r->flags & SYM_F_ERROR))
        {
            *id = typed_error_id(w->t, r);
            return EARM_NAME;
        }
        return EARM_VALUE;
    }
    if (is_word(w, e->tok, "error"))
    {
        return EARM_ERROR;
    }
    if (is_word(w, e->tok, "nil"))
    {
        return EARM_NAME; // no error: 0
    }
    if (var_find(w, e->tok))
    {
        return EARM_VALUE;
    }
    TypeId named;
    if (typed_named_type(w->t, w->f.m, e, &named))
    {
        return EARM_VALUE_TYPE;
    }
    Sym *r = typed_ref(w->t, e);
    Sym *target = r ? typed_target(w->t, r) : NULL;
    if (target && (target->flags & SYM_F_ERROR))
    {
        *id = typed_error_id(w->t, target);
        return EARM_NAME;
    }
    return EARM_VALUE;
}

static int is_error_stage(Lw *w, const Node *n)
{
    const Node *s = n->Match.subject;
    if (!s || s->next || s->kind != AST_Call)
    {
        return 0;
    }
    Callee c = callee_of(w, s);
    return c.kind == CALL_FN && (typed_fn_fails(c.fn) || typed_fn_nil(c.fn));
}

// `fn` given the value `v` (an arm that names a function: `u64: double`).
static Val call_with_value(Lw *w, Sym *fn, Val v)
{
    uint32_t id = fn_index(w, fn);
    Shape sh = shape_of(w, fn);
    const Node *p = typed_fn_params(w->t, fn);
    if (id == UINT32_MAX || !p || p->next || sh.two || sh.ret == T_NONE || sh.ret == T_EXTERN ||
        (p->flags & AST_F_CONTEXT))
    {
        unsupported(w, "a function given a value that this stage does not cover");
    }
    TypeId pt = typed_param_type(w->t, fn, p);
    uint32_t args[2], n = 0;
    Val result = void_val();
    if (is_mem(w, sh.ret))
    {
        result = (Val){sh.ret, slot_addr(w, sh.ret), 1};
        args[n++] = result.reg;
    }
    args[n++] = as_argument(w, v, pt, 0);
    for (uint32_t i = 0; i < n; i++)
    {
        emit(w, MIR_arg, 0, args[i], 0, i);
    }
    if (n > w->f.nouts)
    {
        w->f.nouts = n;
    }
    uint32_t d = reg_new(w);
    emit(w, MIR_call, d, 0, !is_mem(w, sh.ret) && !is_mem(w, pt) && type_kind(w->ts, pt) != T_PTR,
         id);
    if (is_mem(w, sh.ret))
    {
        return result;
    }
    return sh.ret == T_VOID ? void_val() : (Val){sh.ret, d, 0};
}

// A stage on a call that can fail: its value and its error, each arm testing one side. What no
// arm takes goes on: an error up (or to the `e` of `n, e :=`), a value as the stage's value.
// `returned`: the stage is the function's result, and each arm returns its own value.
static Val lower_error_stage(Lw *w, const Node *n, TypeId want, int statement, int returned)
{
    const Node *call = n->Match.subject;
    Callee c = callee_of(w, call);
    Shape sh = shape_of(w, c.fn);
    TypeId vt = sh.ret;
    int gives_nil = sh.nil;
    int handled = w->f.def_stage == n; // `n, e := parse(s).(...)`
    w->f.def_stage = NULL;
    const Node *saved = w->f.handled;
    w->f.handled = call;
    Val val = lower_call_fn(w, call, c, T_NONE);
    w->f.handled = saved;
    uint32_t err = w->f.last_e;
    TypeId rt = typed_type(w->t, n);
    int value = !statement && !(n->aux & MATCH_STATEMENT) && !returned;
    if (value)
    {
        if (rt == T_INT_LIT || rt == T_NONE)
        {
            rt = type_is_int(want) && want != T_INT_LIT ? want : T_I64;
        }
        value = rt != T_VOID;
    }
    uint32_t out = 0;
    int to_mem = 0;
    if (value)
    {
        to_mem = is_mem(w, rt);
        out = to_mem ? slot_addr(w, rt) : reg_new(w);
        if (!to_mem)
        {
            reg_mut(w, out);
        }
    }
    Label end;
    label_init(&end);
    int takes_errors = 0; // an arm takes every error
    for (const Node *arm = n->Match.arms; arm; arm = arm->next)
    {
        Label next;
        label_init(&next);
        const Node *pat = arm->Arm.patterns;
        uint64_t eid;
        ErrorArm cls = error_arm(w, pat, &eid);
        if (gives_nil && cls == EARM_NAME)
        {
            cls = EARM_ERROR; // `nil:`: the other side
        }
        takes_errors |= cls == EARM_ERROR || cls == EARM_ANY;
        if (cls == EARM_ERROR)
        {
            branch(w, MIR_br_ifz, err, 0, &next);
        }
        else if (cls == EARM_VALUE_TYPE || cls == EARM_VALUE)
        {
            branch(w, MIR_br_if, err, 0, &next); // an error: not this arm
        }
        else if (cls == EARM_NAME)
        {
            branch(w, MIR_br_ifz, op_val(w, MIR_eq, err, konst(w, (int64_t)eid), 0), 0, &next);
        }
        if (cls == EARM_VALUE)
        {
            pattern_miss(w, pat, (Subject){val.reg, vt}, &next);
        }
        uint32_t vars = w->f.vars.len;
        const Node *res = arm->Arm.result;
        Sym *given = arm_function(w, res);
        if (given)
        {
            Val x = call_with_value(w, given, val);
            if (returned)
            {
                store_result(w, x);
                jump(w, &w->f.end);
            }
            else if (value && to_mem)
            {
                copy_mem(w, out, x.reg, size_of(w, rt));
            }
            else if (value)
            {
                assign(w, out, x.reg);
            }
        }
        else if (returned)
        {
            if (is_statement_node(res) || w->f.sh.ret == T_VOID)
            {
                lower_stmt_or_expr(w, res);
            }
            else
            {
                lower_result(w, res);
            }
            jump(w, &w->f.end);
        }
        else if (value)
        {
            Val x = lower_expr(w, res, rt);
            if (to_mem)
            {
                copy_mem(w, out, x.reg, size_of(w, rt));
            }
            else
            {
                assign(w, out, x.reg);
            }
        }
        else
        {
            lower_stmt_or_expr(w, res);
        }
        w->f.vars.len = vars;
        if (!returned)
        {
            jump(w, &end);
        }
        place(w, &next);
    }
    if (!handled && !gives_nil && !takes_errors)
    {
        propagate(w, err); // an error no arm took
    }
    if (returned) // a value no arm took is the result
    {
        store_result(w, val);
        jump(w, &w->f.end);
    }
    else if (value && to_mem)
    {
        copy_mem(w, out, val.reg, size_of(w, rt));
    }
    else if (value)
    {
        assign(w, out, val.reg);
    }
    place(w, &end);
    if (handled)
    {
        w->f.stage_e = err;
    }
    return !value ? void_val() : to_mem ? (Val){rt, out, 1} : (Val){rt, out, 0};
}

// An arm of a match on a union whose result names a function: the function is given the side's
// value (`u64: double`). 1 when it does, the call's value in *out.
static int arm_given(Lw *w, const Node *res, const Node *pat, const Subject *subs, int ns, Val *out)
{
    if (ns != 1 || !pat || !typed_is_union(w->t, subs[0].type))
    {
        return 0;
    }
    int side = typed_side(w->t, pat) - 1;
    Sym *fn = arm_function(w, res);
    if (side < 0 || !fn)
    {
        return 0;
    }
    Sym *st = typed_struct_of(w->t, subs[0].type);
    if (typed_union_index(w->t, st, side) < 0)
    {
        unsupported(w, "a function given nil");
    }
    Val sv = place_load(w, union_place(w, subs[0].reg, st, side));
    *out = call_with_value(w, fn, sv);
    return 1;
}

// A match as a statement (`want` T_VOID) or as a value of the type `want` (an unsized result
// takes it). A match that is a function's whole body (no value written) tests the parameters and
// returns what its arms give.
static Val lower_match_in(Lw *w, const Node *n, TypeId want, int statement, int returned);

static Val lower_match(Lw *w, const Node *n, TypeId want, int statement)
{
    const Node *made = typed_made(w->t, n); // a stage that is a call: `xs.(push: v)`
    if (made != n)
    {
        return made->kind == AST_Match ? lower_match(w, made, want, statement)
                                       : lower_expr(w, made, want);
    }
    return lower_match_in(w, n, want, statement, 0);
}

// `returned`: the match is the function's result, and each arm returns its own value (so a call
// that ends an arm is a tail call).
static Val lower_match_in(Lw *w, const Node *n, TypeId want, int statement, int returned)
{
    if (is_error_stage(w, n))
    {
        return lower_error_stage(w, n, want, statement, returned);
    }
    TypeId rt = typed_type(w->t, n);
    int on_params = n->Match.subject == NULL;
    int by_arms = on_params || returned; // each arm gives the function's result
    if (!statement && !by_arms)
    {
        if (rt == T_INT_LIT || rt == T_NONE)
        {
            rt = type_is_int(want) && want != T_INT_LIT ? want : T_I64;
        }
        if (rt == T_VOID)
        {
            statement = 1;
        }
    }
    Subject subs[16];
    int ns = 0;
    if (on_params)
    {
        for (const Node *p = typed_fn_params(w->t, w->f.sym); p && ns < 16; p = p->next)
        {
            if (param_is_known(w, w->f.sym, p)) // `T: type`: only `_` matches it
            {
                subs[ns++] = (Subject){0, T_NONE};
                continue;
            }
            Var *v = (p->flags & AST_F_CONTEXT) ? NULL : var_find(w, p->tok);
            if (v && v->mem && !is_mem(w, v->type)) // (a number moved to memory)
            {
                Val x = place_load(w, place_mem(v->reg, 0, v->type));
                subs[ns++] = (Subject){x.reg, v->type};
            }
            else if (v)
            {
                subs[ns++] = (Subject){v->reg, v->type};
            }
        }
    }
    else
    {
        for (const Node *v = n->Match.subject; v && ns < 16; v = v->next)
        {
            TypeId st = typed_type(w->t, v);
            if (v->kind == AST_Match || st == T_VOID)
            {
                unsupported(w, "a stage on a stage");
            }
            Val sv = lower_expr(w, v, st == T_INT_LIT ? T_I64 : T_NONE);
            if (sv.type == T_STR) // (the address of the slice: nothing writes it before the arms)
            {
                subs[ns++] = (Subject){sv.reg, sv.type};
                continue;
            }
            if (typed_is_union(w->t, sv.type)) // (its address: the arms read the word and the side)
            {
                subs[ns++] = (Subject){sv.reg, sv.type};
                continue;
            }
            if (is_mem(w, sv.type) ||
                !(type_is_int(sv.type) || sv.type == T_BOOL || sv.type == T_ERROR))
            {
                unsupported(w, "a match on a value of this type");
            }
            // (a copy: an arm's body may assign the variable the subject came from)
            uint32_t r = reg_new(w);
            assign(w, r, sv.reg);
            subs[ns++] = (Subject){r, sv.type};
        }
    }
    uint32_t out = 0;
    int to_mem = 0;
    if (!statement && !by_arms)
    {
        to_mem = is_mem(w, rt);
        if (to_mem)
        {
            out = slot_addr(w, rt);
        }
        else
        {
            out = reg_new(w);
            reg_mut(w, out);
        }
    }
    Label end;
    label_init(&end);
    int catch_all = 0; // an arm of a lone `_`, with no guard: nothing is left to pass on
    for (const Node *arm = n->Match.arms; arm; arm = arm->next)
    {
        Label next;
        label_init(&next);
        const Node *pat = arm->Arm.patterns;
        const Node *arm_pat = pat;
        int lone_any = pat && !pat->next && (pat->aux & PAT_ANY) && !arm->aux;
        catch_all |= lone_any;
        if (!(pat && !pat->next && (pat->aux & PAT_ANY)) || arm->aux) // not a lone `_`
        {
            int k = 0;
            for (; pat; pat = pat->next, k++)
            {
                if (k >= ns)
                {
                    unsupported(w, "an arm with more patterns than values");
                }
                if (subs[k].type == T_NONE) // (a type given while compiling)
                {
                    if (!(pat->aux & PAT_ANY))
                    {
                        unsupported(w, "a pattern on a type");
                    }
                    continue;
                }
                pattern_miss(w, pat, subs[k], &next);
            }
        }
        uint32_t saved = w->f.vars.len;
        const Node *r = arm->Arm.result;
        Val given;
        if (arm_given(w, r, arm_pat, subs, ns, &given))
        {
            if (by_arms)
            {
                if (w->f.ret != T_VOID)
                {
                    store_result(w, given);
                }
                jump(w, &w->f.end);
            }
            else if (!statement && !is_statement_node(r) && rt != T_VOID)
            {
                if (to_mem)
                {
                    copy_mem(w, out, given.reg, size_of(w, rt));
                }
                else
                {
                    assign(w, out, given.reg);
                }
            }
        }
        else if (by_arms)
        {
            if (is_statement_node(r) || w->f.ret == T_VOID)
            {
                lower_stmt_or_expr(w, r);
            }
            else
            {
                lower_result(w, r);
                jump(w, &w->f.end);
            }
        }
        else if (statement || is_statement_node(r))
        {
            lower_stmt_or_expr(w, r);
        }
        else
        {
            Val v = lower_expr(w, r, rt);
            if (to_mem)
            {
                copy_mem(w, out, v.reg, size_of(w, rt));
            }
            else
            {
                assign(w, out, v.reg);
            }
        }
        w->f.vars.len = saved;
        if (arm->next || (n->aux & MATCH_PARTIAL))
        {
            jump(w, &end);
        }
        place(w, &next);
    }
    if ((n->aux & MATCH_PARTIAL) && !statement && !by_arms && ns == 1 &&
        typed_is_union(w->t, subs[0].type) && subs[0].type != rt)
    {
        // the arms take every side, and the value is not a union: nothing passes on
    }
    else if ((n->aux & MATCH_PARTIAL) && !statement && !by_arms && !catch_all) // what no arm takes passes on
    {
        if (ns != 1 || (to_mem && subs[0].type != rt))
        {
            unsupported(w, "a stage that passes this value on");
        }
        if (to_mem) // a view or a struct passed on as it is
        {
            copy_mem(w, out, subs[0].reg, size_of(w, rt));
        }
        else
        {
            assign(w, out, subs[0].reg);
        }
    }
    if ((n->aux & MATCH_PARTIAL) && by_arms && !on_params && ns == 1 && returned &&
        subs[0].type == w->f.sh.ret) // a union passed on as it is
    {
        store_result(w, (Val){subs[0].type, subs[0].reg, 1});
    }
    place(w, &end);
    return to_mem ? (Val){rt, out, 1} : statement || by_arms ? void_val() : (Val){rt, out, 0};
}

// ---- print --------------------------------------------------------------------------------------

// Where print's bytes go: the system output, or the put method of the program's `out`.
typedef struct
{
    uint32_t put; // the function that takes a byte (UINT32_MAX: the system output)
    uint32_t out; // the register of the `out` it is called on
} Sink;

// Fixed text to where print's bytes go.
static void write_text(Lw *w, const char *text, Sink sk)
{
    uint32_t len = (uint32_t)strlen(text);
    if (sk.put == UINT32_MAX)
    {
        emit(w, MIR_wr_str, 0, data_addr(w, data_intern(w, (const uint8_t *)text, len)),
             konst(w, len), 0);
    }
    else
    {
        Val s = bytes_val(w, (const uint8_t *)text, len);
        emit(w, MIR_sk_str, 0, sk.out, s.reg, sk.put);
    }
}

// print(e): an error's name (`nil`, `panic.index`, `bad_input`), from the program's table of them.
static void write_error(Lw *w, Val v, Sink sk)
{
    w->names_errors = 1;
    uint32_t name = op_val(w, MIR_err_name, v.reg, 0, 0);
    if (sk.put != UINT32_MAX)
    {
        emit(w, MIR_sk_str, 0, sk.out, name, sk.put);
        return;
    }
    uint32_t bytes = op_val(w, MIR_load, name, 0, 0);
    emit(w, MIR_wr_str, 0, bytes, op_val(w, MIR_load, name, 0, 8), 0);
}

static void write_value(Lw *w, const Node *a, Sink sk)
{
    int sunk = sk.put != UINT32_MAX;
    Val v;
    if (a->kind == AST_StringLit)
    {
        uint32_t len;
        uint8_t *bytes = string_bytes(w, a, &len);
        if (!len)
        {
            return;
        }
        if (!sunk)
        {
            emit(w, MIR_wr_str, 0, data_addr(w, data_intern(w, bytes, len)), konst(w, len), 0);
            return;
        }
        v = string_val(w, a);
    }
    else
    {
        const Node *x = a;
        while (x->kind == AST_ParenGroup)
        {
            x = x->ParenGroup.expr;
        }
        Var *held = x->kind == AST_Ident ? var_find(w, x->tok) : NULL;
        if (held && type_kind(w->ts, held->type) == T_FUNC) // the function a name holds, as it reads
        {
            char text[512];
            if (!typed_fn_text(w->t, type_symbol(w->ts, held->type), text, sizeof(text)))
            {
                unsupported(w, "printing this function");
            }
            write_text(w, text, sk);
            return;
        }
        v = lower_expr(w, a, T_NONE);
    }
    TypeId t = v.type;
    if (t == T_STR)
    {
        if (sunk)
        {
            emit(w, MIR_sk_str, 0, sk.out, v.reg, sk.put);
            return;
        }
        uint32_t ptr = reg_new(w), len = reg_new(w);
        emit(w, MIR_load, ptr, v.reg, 0, 0);
        emit(w, MIR_load, len, v.reg, 0, 8);
        emit(w, MIR_wr_str, 0, ptr, len, 0);
    }
    else if (t == T_ERROR)
    {
        write_error(w, v, sk);
    }
    else if (t == T_BOOL)
    {
        emit(w, sunk ? MIR_sk_bool : MIR_wr_bool, 0, sunk ? sk.out : v.reg, sunk ? v.reg : 0,
             sk.put);
    }
    else if (t == T_U64)
    {
        emit(w, sunk ? MIR_sk_uint : MIR_wr_uint, 0, sunk ? sk.out : v.reg, sunk ? v.reg : 0,
             sk.put);
    }
    else if (type_is_int(t))
    {
        emit(w, sunk ? MIR_sk_int : MIR_wr_int, 0, sunk ? sk.out : v.reg, sunk ? v.reg : 0, sk.put);
    }
    else
    {
        unsupported(w, "printing a value of this type");
    }
}

static void write_char(Lw *w, Sink sk, int c)
{
    if (sk.put == UINT32_MAX)
    {
        emit(w, MIR_wr_ch, 0, 0, 0, c);
    }
    else
    {
        emit(w, MIR_sk_ch, 0, sk.out, konst(w, c), sk.put);
    }
}

static void lower_print(Lw *w, const Node *call, int newline)
{
    Sink sk = {UINT32_MAX, 0};
    Var *ov = NULL;
    for (int i = (int)w->f.vars.len - 1; i >= 0 && !ov; i--)
    {
        if (is_word(w, w->f.vars.data[i].tok, "out"))
        {
            ov = &w->f.vars.data[i];
        }
    }
    Sym *declared = typed_declared(w->t, w->f.m, "out", 3);
    if (ov)
    {
        Sym *put = out_put_method(w, ov->type);
        if (put) // a local, or the context parameter, that print's bytes go to
        {
            uint32_t k = fn_index(w, put);
            if (k == UINT32_MAX)
            {
                unsupported(w, "an `out` the reach pass did not find");
            }
            sk = (Sink){k, var_value(w, ov).reg};
        }
    }
    else if (declared && declared->kind == SYM_STRUCT)
    {
        unsupported(w, "print to an `out` of the program");
    }
    for (const Node *a = call->Call.args; a; a = a->next)
    {
        if (newline && a != call->Call.args)
        {
            write_char(w, sk, ' ');
        }
        write_value(w, a, sk);
    }
    if (newline)
    {
        write_char(w, sk, '\n');
    }
}

// std.sys.put(b): one byte to the system output.
static Val lower_sysput(Lw *w, const Node *call)
{
    const Node *a = call->Call.args;
    if (!a || a->next)
    {
        unsupported(w, "std.sys.put with other than one byte");
    }
    Val v = lower_expr(w, a, T_U8);
    emit(w, MIR_wr_byte, 0, v.reg, 0, 0);
    return void_val();
}

// ---- statements ---------------------------------------------------------------------------------

static void lower_stmt(Lw *w, const Node *n);

// An arm's result that is a statement, or an expression whose value nobody takes.
static void lower_stmt_or_expr(Lw *w, const Node *r)
{
    if (is_statement_node(r) || r->kind == AST_Match)
    {
        lower_stmt(w, r);
    }
    else
    {
        lower_expr(w, r, T_NONE);
    }
}

static void lower_block(Lw *w, const Node *block)
{
    uint32_t saved = w->f.vars.len;
    for (const Node *s = block->Block.stmts; s; s = s->next)
    {
        lower_stmt(w, s);
    }
    w->f.vars.len = saved;
}

static int is_boxed(Lw *w, uint32_t tok);

// A name bound to a value: a number takes the register of a temporary (a copy of a variable's),
// anything in memory takes the slot it is in (a copy of memory somebody else holds).
static void bind(Lw *w, uint32_t tok, TypeId type, Val v, int mut)
{
    v = coerce_to(w, v, type);
    if (is_mem(w, type))
    {
        uint32_t addr = owned_copy(w, v);
        var_push(w, tok, type, addr, 1, mut);
        return;
    }
    if (is_boxed(w, tok) && is_scalar(w, type))
    {
        uint32_t slot = slot_addr(w, type);
        place_store(w, place_mem(slot, 0, type), v);
        var_push(w, tok, type, slot, 1, 0);
        return;
    }
    uint32_t r = use(w, v.reg); // (the value it has now: a later write to the variable is not this name)
    if (mut)
    {
        uint32_t src = r;
        r = reg_new(w);
        assign(w, r, src);
    }
    var_push(w, tok, type, r, 0, mut);
}

// Is the name at `tok` read after it, before the end of its block? (`n, e := f()`: an `e` no
// line reads is an error nobody handles.)
static int mentioned_later(Lw *w, uint32_t tok)
{
    const Token *toks = w->f.m->unit.toks;
    int depth = 0;
    for (uint32_t i = tok + 1; toks[i].kind != TOK_EOF; i++)
    {
        if (toks[i].kind == TOK_RBRACE && --depth < 0)
        {
            return 0;
        }
        if (toks[i].kind == TOK_LBRACE)
        {
            depth++;
        }
        else if (toks[i].kind == TOK_IDENTIFIER && same_tok(w, w->f.m, i, tok) &&
                 toks[i - 1].kind != TOK_DOT)
        {
            return 1;
        }
    }
    return 0;
}

// `n, e := f(...)`: the value, then the error; a stop inside the call comes back as the error.
static void lower_define_two(Lw *w, const Node *n)
{
    const Node *val = n->Define.value;
    while (val->kind == AST_ParenGroup)
    {
        val = val->ParenGroup.expr;
    }
    TypeId t = typed_type(w->t, n);
    Val v;
    uint32_t e;
    if (val->kind == AST_Call && callee_of(w, val).kind == CALL_FN)
    {
        Callee bc = callee_of(w, val);
        uint32_t arena = 0, snap = 0, asize = 0;
        if (typed_rollback(w->t, n)) // the arena goes back to where it was at the call, on an error
        {
            const Node *params = typed_fn_params(w->t, bc.fn), *a = val->Call.args;
            int arity = count_nodes(params), contexts = 0;
            for (const Node *p = params; p; p = p->next)
            {
                contexts += (p->flags & AST_F_CONTEXT) != 0;
            }
            int fills = contexts && count_nodes(a) < arity;
            for (const Node *p = params; p && !arena; p = p->next)
            {
                if (p->flags & AST_F_CONTEXT)
                {
                    if (typed_tok_is(w->t, typed_mod(w->t, bc.fn->unit), p->tok, "arena"))
                    {
                        const Node *x = fills ? NULL : a;
                        while (x && x->kind == AST_ParenGroup)
                        {
                            x = x->ParenGroup.expr;
                        }
                        const Var *held = var_find(w, fills ? p->tok : x ? x->tok : 0);
                        TypeId pt = typed_param_type(w->t, bc.fn, p);
                        if (!held || type_kind(w->ts, pt) != T_PTR)
                        {
                            unsupported(w, "an arena given back that the caller does not hold");
                        }
                        arena = var_value(w, held).reg;
                        TypeId st = (TypeId)type_ref(w->ts, pt);
                        asize = size_of(w, st);
                        snap = slot_addr(w, st);
                        copy_mem(w, snap, arena, asize);
                    }
                    a = fills ? a : (a ? a->next : a);
                }
                else
                {
                    a = a ? a->next : a;
                }
            }
        }
        w->f.handled = val;
        w->f.guard = val;
        v = lower_expr(w, val, t);
        w->f.handled = w->f.guard = NULL;
        e = w->f.last_e;
        if (arena)
        {
            Label kept;
            label_init(&kept);
            branch(w, MIR_br_ifz, e, 0, &kept);
            copy_mem(w, arena, snap, asize); // an error: the arena as it was
            place(w, &kept);
        }
    }
    else if (val->kind == AST_Match && is_error_stage(w, val))
    {
        w->f.def_stage = val;
        v = lower_error_stage(w, val, t, 0, 0);
        e = w->f.stage_e;
    }
    else
    {
        unsupported(w, "an error bound beside something that is not a call");
    }
    if (t != T_NONE && t != T_VOID && t != T_EXTERN && t != T_NIL)
    {
        bind(w, n->tok, t, v, 0);
    }
    const Node *second = n->Define.second;
    bind(w, second->tok, T_ERROR, (Val){T_ERROR, e, 0}, 0);
    if (!mentioned_later(w, second->tok)) // an error that reaches it stops the program
    {
        uint32_t tl;
        const char *name = typed_text(w->t, w->f.m, second->tok, &tl);
        char what[160];
        snprintf(what, sizeof(what), "panic.unhandled: the error in '%.*s' is not handled", (int)tl,
                 name);
        branch(w, MIR_br_if, e, 0, trap_label(w, 5, site_text(w, second->tok, kept_text(what))));
    }
}

static void lower_define(Lw *w, const Node *n)
{
    if (n->Define.second)
    {
        lower_define_two(w, n);
        return;
    }
    TypeId t = typed_type(w->t, n);
    const Node *lv = n->Define.value;
    while (lv->kind == AST_ParenGroup)
    {
        lv = lv->ParenGroup.expr;
    }
    if (lv->kind == AST_FnLit) // `add := (x: u8): x + 1`: a name for a function, no value
    {
        Sym *lit = typed_ref(w->t, lv);
        if (!lit || !(lit->flags & SYM_F_LITERAL))
        {
            unsupported(w, "a function literal the check did not record");
        }
        var_push(w, n->tok, t, 0, 0, 0)->fn = lit;
        return;
    }
    if (type_kind(w->ts, t) == T_FUNC)
    {
        Kept *kept = NULL;
        if (lv->kind == AST_Call) // `a := f(x)`, then `a()`: f's arguments are computed here
        {
            Callee c = callee_of(w, lv);
            if (c.kind != CALL_FN)
            {
                unsupported(w, "this call bound to a name");
            }
            Given given[MAX_GIVEN];
            int unused = 1;
            uint32_t count = call_gives(w, typed_made(w->t, lv), c, given, &unused);
            kept = region_alloc(LOWER, sizeof(*kept) + count * sizeof(Given), _Alignof(Kept));
            kept->n = count;
            for (uint32_t i = 0; i < count; i++)
            {
                kept->given[i] = (Given){use(w, given[i].reg), given[i].copy}; // (as it is now)
            }
        }
        Var *v = var_push(w, n->tok, t, 0, 0, 0);
        v->fn = type_symbol(w->ts, t);
        v->kept = kept;
        return;
    }
    if (t == T_NONE || t == T_EXTERN || t == T_VOID || t == T_NIL)
    {
        unsupported(w, "a local of this type");
    }
    Val v = lower_expr(w, n->Define.value, t);
    bind(w, n->tok, t, v, 0);
}

static void lower_local(Lw *w, const Node *n)
{
    TypeId t = typed_resolve(w->t, w->f.m, n->FieldDecl.type, w->f.owner);
    if (t == T_NONE || t == T_EXTERN || t == T_VOID || t == T_NIL || type_kind(w->ts, t) == T_FUNC)
    {
        unsupported(w, "a local of this type");
    }
    int mut = (n->flags & AST_F_MUT) != 0;
    const Node *init = n->FieldDecl.init;
    Val v = init && !(init->kind == AST_StructLit && init->aux == 3) ? lower_expr(w, init, t)
                                                                     : zero_value(w, t);
    bind(w, n->tok, t, v, mut);
}

static void lower_assign(Lw *w, const Node *n)
{
    const Node *target = n->Assign.target;
    Held held;
    held.n = 0, held.moves = 0;
    MayStop calls = {w, 0};
    ast_walk(n->Assign.value, calls_visit, &calls);
    if (calls.found)
    {
        held_place(w, &held, target);
    }
    if (held.moves && held.n > HELD_MOST)
    {
        unsupported(w, "assigning to a place with this many indexes, from a call");
    }
    w->f.held = held.moves ? &held : NULL;
    Place p = lower_place(w, target);
    w->f.held = NULL;
    Val v = lower_expr(w, n->Assign.value, p.type);
    if (held.moves)
    {
        w->f.held = &held;
        p = lower_place(w, target);
        w->f.held = NULL;
    }
    place_store(w, p, v);
}

static void lower_if(Lw *w, const Node *n)
{
    const Node *br = n->If.branches;
    Label other, end;
    label_init(&other);
    label_init(&end);
    lower_jump(w, n->If.cond, 0, &other);
    lower_stmt(w, br->Branch.then);
    if (br->Branch.other)
    {
        jump(w, &end);
        place(w, &other);
        lower_stmt(w, br->Branch.other);
        place(w, &end);
    }
    else
    {
        place(w, &other);
    }
}

typedef struct
{
    Lw *w;
    uint32_t tok;
    int found;
} AssignScan;

// `&n` of a name: the numbers called so live in memory from their declaration.
static unsigned boxed_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Lw *w = ctx;
    if (n->kind == AST_UnaryOp && tok_kind(w, n->tok) == TOK_AMP)
    {
        const Node *x = n->UnaryOp.operand;
        while (x->kind == AST_ParenGroup)
        {
            x = x->ParenGroup.expr;
        }
        if (x->kind == AST_Ident)
        {
            VEC_PUSH(LOWER, &w->f.boxed, x->tok);
        }
    }
    return 0;
}

static int is_boxed(Lw *w, uint32_t tok)
{
    for (uint32_t i = 0; i < w->f.boxed.len; i++)
    {
        if (same_tok(w, w->f.m, w->f.boxed.data[i], tok))
        {
            return 1;
        }
    }
    return 0;
}

static unsigned assign_scan_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    AssignScan *a = ctx;
    if (n->kind == AST_Assign && n->Assign.target->kind == AST_Ident &&
        same_tok(a->w, a->w->f.m, n->Assign.target->tok, a->tok))
    {
        a->found = 1;
    }
    return 0;
}

// Does the body give the slice it walks another value? Then each element is read from the slice
// as it is then, and checked against its length (v2: R96 leaves the check out only when nobody
// does).
static int body_reassigns(Lw *w, const Node *what, const Node *body)
{
    while (what->kind == AST_ParenGroup)
    {
        what = what->ParenGroup.expr;
    }
    if (what->kind != AST_Ident || !var_find(w, what->tok))
    {
        return 0;
    }
    AssignScan a = {w, what->tok, 0};
    ast_walk(body, assign_scan_visit, &a);
    return a.found;
}

static void lower_for(Lw *w, const Node *n)
{
    const Node *what = n->For.head->ForHead.walked;
    int names = n->aux;
    uint32_t first = n->tok + 1, second = n->tok + 3;
    uint32_t saved = w->f.vars.len;
    Label head, exit;
    label_init(&head);
    label_init(&exit);
    int range = what->kind == AST_BinOp && w->f.m->unit.toks[what->tok].kind == TOK_DOTDOT;
    if (range) // `lo..hi`, both included: out after hi, before the index could wrap
    {
        TypeId lo_t = typed_type(w->t, what->BinOp.left),
               hi_t = typed_type(w->t, what->BinOp.right);
        TypeId t = lo_t != T_INT_LIT ? lo_t : hi_t != T_INT_LIT ? hi_t : T_U64;
        if (lo_t == T_INT_LIT && hi_t == T_INT_LIT)
        {
            int64_t v;
            int above;
            if ((typed_exact(w->t, w->f.m, what->BinOp.left, &v, &above) && v < 0 && !above) ||
                (typed_exact(w->t, w->f.m, what->BinOp.right, &v, &above) && v < 0 && !above))
            {
                t = T_I64;
            }
        }
        if (!type_is_int(t))
        {
            unsupported(w, "a range of this type");
        }
        Val lo = lower_expr(w, what->BinOp.left, t), hi = lower_expr(w, what->BinOp.right, t);
        uint32_t hi_reg = reg_new(w), i = reg_new(w);
        reg_mut(w, i);
        assign(w, hi_reg, hi.reg);
        assign(w, i, lo.reg);
        uint32_t some = op_val(w, is_signed(t) ? MIR_les : MIR_leu, i, hi_reg, 0);
        branch(w, MIR_br_ifz, some, 0, &exit);
        var_push(w, first, t, i, 0, 1);
        place_as(w, &head, 1);
        lower_stmt(w, n->For.body);
        uint32_t more = op_val(w, MIR_ne, i, hi_reg, 0);
        branch(w, MIR_br_ifz, more, 0, &exit);
        emit(w, MIR_addi, i, i, 0, 1);
        jump(w, &head);
        seal_label(w, &head);
    }
    else
    {
        Elems e = elems_of(w, n->For.head, what);
        int again = e.what && body_reassigns(w, what, n->For.body);
        uint32_t idx = reg_new(w), len = reg_new(w);
        reg_mut(w, idx);
        assign(w, len, e.len);
        emit(w, MIR_const, idx, 0, 0, 0);
        place_as(w, &head, 1);
        uint32_t c = op_val(w, MIR_ltu, idx, len, 0);
        branch(w, MIR_br_ifz, c, 0, &exit);
        if (names == 2)
        {
            var_push(w, first, T_U64, idx, 0, 1);
        }
        uint32_t esize = size_of(w, e.elem);
        uint32_t scaled = esize == 1 ? idx : op_val(w, MIR_mul, idx, konst(w, esize), 0);
        uint32_t base = e.ptr;
        if (again) // the slice as it is now
        {
            uint32_t at = place_addr(w, lower_place(w, what));
            base = reg_new(w);
            emit(w, MIR_load, base, at, 0, 0);
            uint32_t now = reg_new(w);
            emit(w, MIR_load, now, at, 0, 8);
            branch(w, MIR_br_geu, idx, now, trap_label(w, 2, site_text(w, n->tok, e.what)));
        }
        Place ep = place_mem(op_val(w, MIR_add, base, scaled, 0), 0, e.elem);
        Val ev = place_load(w, ep);
        bind(w, names == 2 ? second : first, e.elem, ev, 0);
        lower_stmt(w, n->For.body);
        emit(w, MIR_addi, idx, idx, 0, 1);
        jump(w, &head);
        seal_label(w, &head);
    }
    place(w, &exit);
    w->f.vars.len = saved;
}

static void lower_return(Lw *w, const Node *n)
{
    const Node *value = n->Return.value;
    const Node *lit = value;
    while (lit && lit->kind == AST_ParenGroup)
    {
        lit = lit->ParenGroup.expr;
    }
    if (lit && lit->kind == AST_UnaryOp && tok_kind(w, lit->tok) == TOK_AMP &&
        lit->UnaryOp.operand->kind == AST_StructLit && lit->UnaryOp.operand->aux != 3)
    {
        // `return &point{ ... }`: built in `self`, which is the result (v2's C backend does the
        // same)
        Var *self = NULL;
        for (int i = (int)w->f.vars.len - 1; i >= 0 && !self; i--)
        {
            if (is_word(w, w->f.vars.data[i].tok, "self") && w->f.vars.data[i].mem)
            {
                self = &w->f.vars.data[i];
            }
        }
        if (self)
        {
            Val v = lower_expr(w, lit->UnaryOp.operand, T_NONE);
            copy_mem(w, self->reg, v.reg, size_of(w, v.type));
            assign(w, 0, self->reg);
            jump(w, &w->f.end);
            return;
        }
    }
    if (value)
    {
        lower_result(w, value);
    }
    jump(w, &w->f.end);
}

static void lower_stmt(Lw *w, const Node *n)
{
    if (w->f.dead) // nothing here can run: not lowered (and no string, no slot, no call is made)
    {
        return;
    }
    switch (n->kind)
    {
    case AST_Block:
        lower_block(w, n);
        break;
    case AST_Define:
        lower_define(w, n);
        break;
    case AST_FieldDecl:
        lower_local(w, n);
        break;
    case AST_Assign:
        lower_assign(w, n);
        break;
    case AST_If:
        lower_if(w, n);
        break;
    case AST_For:
        lower_for(w, n);
        break;
    case AST_Return:
        lower_return(w, n);
        break;
    case AST_Call:
    {
        Val v = lower_expr(w, n, T_NONE);
        if (v.type == T_ERROR) // `check(n)` alone: its error goes up
        {
            propagate(w, v.reg);
        }
        break;
    }
    case AST_Match:
        lower_match(w, n, T_VOID, 1);
        break;
    default:
        unsupported_node(w, "a statement", n);
    }
}

// ---- functions ----------------------------------------------------------------------------------

static void begin(Lw *w, const Mod *m, Sym *sym, uint32_t nargs)
{
    Fn *f = &w->f;
    memset(f, 0, sizeof(*f));
    f->m = m;
    f->sym = sym;
    f->owner = sym ? sym->owner : NULL;
    f->nargs = nargs;
    f->cur = blk_new(w, 1); // the entry: nothing comes into it
    reg_new(w);             // r0: the result (not in SSA form: every return writes it)
    for (uint32_t i = 0; i < nargs; i++)
    {
        uint32_t a = reg_new(w);
        w->f.regs.data[a].ndefs = 1; // (the caller writes it)
        w->f.regs.data[a].defblk1 = 1;
    }
    f->fp = reg_new(w);
    label_init(&f->end);
}

// The function as MIR with its phis (the SSA form, docs/v3-resultados.md 4j): the code of the
// blocks, each block's phis at its start. A register that stands
// for another (a removed phi) is replaced.
static MirFunc materialize(Lw *w)
{
    Fn *f = &w->f;
    uint32_t len = f->code.len, nphi = 0, nops = 0;
    for (uint32_t b = 0; b < f->blks.len; b++)
    {
        if (!f->blks.data[b].sealed)
        {
            seal_block(w, b);
        }
    }
    for (uint32_t b = 0; b < f->blks.len; b++)
    {
        const Blk *B = &f->blks.data[b];
        for (uint32_t i = 0; i < B->phis.len; i++)
        {
            const Phi *p = B->phis.data[i];
            if (!p->removed)
            {
                nphi++;
                nops += 1 + 2 * p->ops.len;
            }
        }
    }
    // (a tape that is kept as it is goes to where it stays)
    Region *to = w->local && w->fold & LOWER_GATE ? PROG : LOWER;
    MirInst *code = REGION_NEW(to, MirInst, len + nphi + (f->undef != 0));
    int32_t *ops = nops ? REGION_NEW(to, int32_t, nops) : NULL;
    uint32_t *at = REGION_NEW(LOWER, uint32_t, len + 1), *idx = REGION_NEW(LOWER, uint32_t, len + 1);
    uint32_t n = 0, nop = 0, bi = 0;
#define MAP(r) resolve(w, (r))
    if (f->undef)
    {
        code[n++] = (MirInst){MIR_const, (int32_t)f->undef, 0, 0, 0};
    }
    for (uint32_t pc = 0; pc <= len; pc++)
    {
        at[pc] = n;
        for (; bi < f->blks.len && f->blks.data[bi].start == pc; bi++)
        {
            const Blk *B = &f->blks.data[bi];
            for (uint32_t i = 0; i < B->phis.len; i++) // the phis first
            {
                const Phi *p = B->phis.data[i];
                if (p->removed)
                {
                    continue;
                }
                code[n++] = (MirInst){MIR_phi, (int32_t)MAP(p->reg), 0, 0, nop};
                ops[nop++] = (int32_t)p->ops.len;
                const Edge *e = B->preds;
                for (uint32_t j = 0; j < p->ops.len; j++, e = e->next)
                {
                    if (!e || e->pc < 0)
                    {
                        unsupported(w, "a phi on an edge that no jump takes");
                    }
                    ops[nop++] = (int32_t)e->pc; // (the instruction's index in the new code, below)
                    ops[nop++] = (int32_t)MAP(p->ops.data[j]);
                }
            }
        }
        if (pc == len)
        {
            break;
        }
        idx[pc] = n;
        MirInst i = f->code.data[pc];
        const MirInfo *mi = &mir_info[i.op];
        if (mi->role[0] == MIR_ROLE_W)
        {
            i.d = (int32_t)MAP((uint32_t)i.d);
        }
        if (mi->role[1] == MIR_ROLE_R)
        {
            i.a = (int32_t)MAP((uint32_t)i.a);
        }
        if (mi->role[2] == MIR_ROLE_R)
        {
            i.b = (int32_t)MAP((uint32_t)i.b);
        }
        code[n++] = i;
    }
#undef MAP
    for (uint32_t x = 0; x < n; x++)
    {
        if (mir_info[code[x].op].role[3] == MIR_ROLE_T)
        {
            code[x].k = at[code[x].k];
        }
        if (code[x].op == MIR_phi)
        {
            int32_t *o = ops + code[x].k;
            for (int32_t j = 0; j < o[0]; j++)
            {
                o[1 + 2 * j] = (int32_t)idx[o[1 + 2 * j]];
            }
        }
    }
    MirFunc mf = {0};
    mf.code = code;
    mf.len = n;
    mf.nregs = f->regs.len;
    mf.nargs = f->nargs;
    mf.nframe = f->nframe;
    mf.fp = f->fp;
    mf.phi_ops = ops;
    mf.nphi_ops = nop;
    mf.ssa = 1;
    return mf;
}

static void *prog_alloc(void *ctx, size_t n)
{
    (void)ctx;
    return region_alloc(PROG, n, _Alignof(MirInst));
}

static void *tight(const void *data, size_t n)
{
    return n ? memcpy(region_alloc(PROG, n, _Alignof(MirInst)), data, n) : NULL;
}

// The end of the body: the stops it made, then the label every return jumps to.
static MirFunc finish(Lw *w)
{
    Fn *f = &w->f;
    if (f->traps)
    {
        if (!f->dead)
        {
            jump(w, &f->end);
        }
        for (Trap *t = f->traps; t; t = t->next)
        {
            place(w, &t->l);
            emit(w, MIR_trap, 0, 0, 0, t->msg);
            f->dead = 1;
        }
    }
    place(w, &f->end);
    MirFunc mf = materialize(w);
    if (w->fold & LOWER_GATE)
    {
        if (w->local) // (one of the program goes by the gate when the others are there: gate_job)
        {
            mir_gate_note(&mf);
            mir_known_note(&mf);
        }
        else
        {
            mf = mir_gate(&mf, NULL);
            mf.code = tight(mf.code, mf.len * sizeof(MirInst));
        }
        w->insts += mf.len;
        return mf;
    }
    mir_ssa_exit(&mf, prog_alloc, NULL);
    mir_regs_compact(&mf);
    w->insts += mf.len;
    return mf;
}

// A clause's patterns: a parameter that does not match jumps to `miss`.
static void pattern_tests(Lw *w, Sym *sym, const Node *params, Label *miss)
{
    uint32_t reg = 1 + (is_mem(w, w->f.ret) ? 1 : 0) +
                   (sym->owner != NULL && (typed_fn_node(sym)->flags & AST_F_SELF) ? 1 : 0);
    for (const Node *p = params; p; p = p->next, reg++)
    {
        if (param_is_known(w, sym, p))
        {
            reg--; // (not passed)
            continue;
        }
        if (!(p->flags & AST_F_PATTERN))
        {
            continue;
        }
        TypeId pt = typed_param_type(w->t, sym, p);
        TypedPattern pat;
        if (pt == T_STR && (p->aux & PAT_TEXT))
        {
            text_miss(w, reg, p, miss);
            continue;
        }
        if (!typed_pattern(w->t, w->f.m, p, pt, &pat) || pat.kind == TP_TEXT)
        {
            unsupported(w, "a clause pattern this stage does not cover");
        }
        int sg = is_signed(pt);
        if (pat.kind == TP_VALUE)
        {
            uint32_t same = op_val(w, MIR_eq, reg, konst(w, (int64_t)pat.lo), 0);
            branch(w, MIR_br_ifz, same, 0, miss);
            continue;
        }
        // a range, both ends included: below the low end or above the high one is a miss
        MirOp lt = sg ? MIR_lts : MIR_ltu;
        uint32_t below = op_val(w, lt, reg, konst(w, (int64_t)pat.lo), 0);
        branch(w, MIR_br_if, below, 0, miss);
        uint32_t above = op_val(w, lt, konst(w, (int64_t)pat.hi), reg, 0);
        branch(w, MIR_br_if, above, 0, miss);
    }
}

static MirFunc lower_function_in(Lw *w, Sym *sym);
static MirFunc lower_function(Lw *w, Sym *sym)
{
    RegionMark top = region_mark(LOWER);
    TypedMark mark = typed_enter(w->t, sym); // (a specialization's facts)
    MirFunc mf = lower_function_in(w, sym);
    typed_leave(w->t, mark);
    if (!w->local)
    {
        region_release(LOWER, top);
    }
    return mf;
}

static MirFunc lower_function_in(Lw *w, Sym *sym)
{
    if (typed_fn_is_generic(w->t, sym))
    {
        unsupported(w, "a generic function the check made no specialization of");
    }
    const Mod *m = typed_mod(w->t, sym->unit);
    const Node *f = typed_fn_node(sym);
    const Node *sig = f->kid[1];
    Shape sh = shape_of(w, sym);
    TypeId ret = sh.ret;
    if (ret == T_NONE || ret == T_EXTERN || type_kind(w->ts, ret) == T_FUNC)
    {
        unsupported(w, "a result type this stage does not cover");
    }
    int has_recv = sym->owner != NULL && (f->flags & AST_F_SELF);
    int is_sret = is_mem(w, ret) || sh.two;
    const Node *params = typed_fn_params(w->t, sym);
    uint32_t ncaps = 0;
    TypedHidden h;
    while (typed_hidden(w->t, sym, ncaps, &h))
    {
        ncaps++;
    }
    int ntypes = 0;
    for (const Node *p = params; p; p = p->next)
    {
        ntypes += param_is_known(w, sym, p);
    }
    uint32_t nargs = (uint32_t)(is_sret + has_recv + count_nodes(params) - ntypes + ncaps);
    if (nargs > 60)
    {
        unsupported(w, "a function with more than 60 parameters");
    }
    begin(w, m, sym, nargs);
    w->f.ret = ret;
    w->f.sh = sh;
    {
        // a call cycle checks its stack at the entry (the emitter decides where it is needed)
        w->f.m = m;
        const MirMsg text = site_text(w, f->tok, "the stack is full");
        w->decl_file = text.file;
        w->decl_at = text.at;
        uint32_t msg = w->msgs.len;
        VEC_PUSH(LOG(w), &w->msgs, text);
        VEC_PUSH(LOG(w), &w->kinds, (uint8_t)7);
        emit(w, MIR_stack, 0, 0, 0, msg);
    }
    uint32_t next = 1;
    int patterned = 0;
    if (is_sret)
    {
        w->f.sret = next++;
    }
    if (has_recv) // `self`: the address of the struct the method is called on
    {
        Var *sv = var_push(w, f->kid[0]->tok, typed_struct_type(w->t, sym->owner), next++, 1, 0);
        sv->own = 0;
        sv->param = 1;
    }
    for (const Node *p = params; p; p = p->next)
    {
        if (typed_param_is_type(w->t, sym, p))
        {
            continue;
        }
        Sym *given = typed_param_function(w->t, sym, p);
        if (given)
        {
            var_push(w, p->tok, T_NONE, 0, 0, 0)->fn = given;
            continue;
        }
        if (!p->Param.type && !(sym->flags & SYM_F_LITERAL))
        {
            unsupported(w, "a parameter with no type");
        }
        TypeId pt = typed_param_type(w->t, sym, p);
        if (pt == T_NONE || pt == T_EXTERN || type_kind(w->ts, pt) == T_FUNC ||
            ((p->flags & AST_F_CONTEXT) && type_kind(w->ts, pt) != T_PTR && pt != T_STR))
        {
            unsupported(w, "a parameter type this stage does not cover");
        }
        if (p->flags & AST_F_PATTERN) // a clause: the test comes after the parameters are known
        {
            patterned = 1;
        }
        Var *pv = var_push(w, p->tok, pt, next++, is_mem(w, pt), (p->flags & AST_F_MUT) != 0);
        pv->own = 0;
        pv->param = 1;
    }
    for (uint32_t k = 0; typed_hidden(w->t, sym, k, &h); k++)
    {
        Var *cv = var_push(w, h.tok, h.type, next++, is_mem(w, h.type), 0); // after the declared
        cv->own = 0;
        cv->param = 1;
        cv->cap_of = h.lit;
        cv->passed = h.lit != sym;
    }
    Label miss;
    label_init(&miss);
    if (patterned)
    {
        pattern_tests(w, sym, params, &miss);
    }
    const Node *body = sig ? sig->Sig.body : NULL;
    if (body)
    {
        ast_walk(body, boxed_visit, w);
        // a parameter whose address is taken moves to memory (after the clause's tests, which read
        // it)
        for (uint32_t i = 0; i < w->f.vars.len; i++)
        {
            Var *v = &w->f.vars.data[i];
            if (!v->mem && is_scalar(w, v->type) && is_boxed(w, v->tok))
            {
                uint32_t slot = slot_addr(w, v->type);
                place_store(w, place_mem(slot, 0, v->type), (Val){v->type, v->reg, 0});
                v->reg = slot;
                v->mem = 1;
                v->own = 1;
            }
        }
    }
    if (body && (f->flags & AST_F_ONELINE))
    {
        if (ret == T_VOID)
        {
            lower_expr(w, body, T_NONE);
        }
        else
        {
            lower_result(w, body);
        }
    }
    else if (body)
    {
        lower_stmt(w, body);
    }
    if (patterned) // what no pattern of this clause takes goes to the next with the same arguments
    {
        Sym *nx = typed_next_clause(w->t, sym);
        if (!nx) // the last clause: a miss ends the function with nothing returned
        {
            place(w, &miss);
        }
        else
        {
            jump(w, &w->f.end);
            place(w, &miss);
        }
        if (nx && !w->f.dead)
        {
            for (uint32_t i = 0; i < nargs; i++)
            {
                emit(w, MIR_arg, 0, i + 1, 0, i);
            }
            uint32_t d = reg_new(w);
            int free_params =
                1; // (the arguments are the parameters as they came, unless one is written)
            for (const Node *q = params; q; q = q->next)
            {
                TypeId qt = typed_param_type(w->t, sym, q);
                free_params &=
                    !((q->flags & AST_F_MUT) && (is_mem(w, qt) || type_kind(w->ts, qt) == T_PTR));
            }
            emit(w, MIR_call, d, 0, free_params, fn_index(w, nx));
            if (ret != T_VOID)
            {
                emit(w, MIR_move, 0, d, 0, 0);
            }
        }
    }
    return finish(w);
}

// ---- the functions as jobs of the engine --------------------------------------------------------

enum
{
    NAMES_TEXT = 1, // 1 + a text of the log (0: an empty one)
    NAMES_VAR,
    NAMES_MSG,
    NAMES_FN,
};
static const uint8_t names[MIR__COUNT] = {
    [MIR_data] = NAMES_TEXT,    [MIR_bss] = NAMES_VAR,    [MIR_trap] = NAMES_MSG,
    [MIR_trap_str] = NAMES_MSG, [MIR_hold] = NAMES_MSG,   [MIR_hold_str] = NAMES_MSG,
    [MIR_stack] = NAMES_MSG,    [MIR_call] = NAMES_FN,    [MIR_callg] = NAMES_FN,
    [MIR_callf] = NAMES_FN,     [MIR_sk_ch] = NAMES_FN,   [MIR_sk_uint] = NAMES_FN,
    [MIR_sk_int] = NAMES_FN,    [MIR_sk_bool] = NAMES_FN, [MIR_sk_str] = NAMES_FN,
};

#define KEEP(T, v) ((T *)memcpy(REGION_NEW(PROG, T, (v).len), (v).data, (v).len * sizeof(T)))
#define EMPTY(v) ((v).data = NULL, (v).len = (v).cap = 0)

static void worker_begin(LowerJobs *j, uint32_t worker)
{
    Lw *w = j->own[worker] = j->own[worker] ? j->own[worker] : REGION_ZNEW(PROG, Lw, 1);
    w->t = typed_fork(j->w->t);
    w->ts = typed_types(w->t);
    w->ms = typed_set(w->t);
    w->fold = j->w->fold;
    w->fork_text = j->w->fork_text;
    w->local = 1;
}

// A function that is lowered again is made in memory of its own; what is of the whole program is
// not.
static void own_begin(const LowerJobs *j, Reached *f)
{
    if (j->again)
    {
        Region mem = region_own();
        f->own = REGION_ZNEW(&mem, Own, 1);
        f->own->mem = mem;
    }
}

static void own_enter(Lw *w, const Reached *f, Region *mine)
{
    if (f->own)
    {
        *mine = *PROG;
        *PROG = f->own->mem;
        w->prog = mine;
    }
}

static void own_leave(Lw *w, Reached *f, const Region *mine)
{
    if (f->own)
    {
        f->own->mem = *PROG;
        *PROG = *mine;
        w->prog = NULL;
    }
}

// The program of the next function begins: an empty log, and nothing of the function before it,
// since which ones a worker runs, and in what order, is different at each run.
static void begin_log(Lw *w)
{
    memset(&w->f, 0, sizeof(w->f));
    EMPTY(w->msgs), EMPTY(w->kinds), EMPTY(w->texts), EMPTY(w->globals), EMPTY(w->fix);
    EMPTY(w->fns);
    w->insts = 0;
    w->reads_line = w->reads_type = w->names_errors = 0;
    if (w->fhcap > 64) // (a table one function made wide is not cleared for each one after it)
    {
        free(w->fh);
        w->fh = NULL;
        w->fhcap = 0;
    }
    for (uint32_t i = 0; i < w->fhcap; i++)
    {
        w->fh[i] = 0;
    }
}

// What f calls. (Whoever it was the first to meet is given to the engine even if the walk stops.)
static void function_walk(ReachCtx *rc, Reached *f)
{
    Lw *w = rc->w;
    RegionMark top = region_mark(LOWER);
    const TypedMark outside = typed_mark(w->t);
    if (setjmp(w->bail))
    {
        typed_leave(w->t, outside);
        f->log.why = w->why;
        return;
    }
    begin_log(w);
    EMPTY(rc->calls);
    rc->put = NULL;
    typed_reads((Typed *)w->t, f->reads);
    fn_add(w, f->sym); // (the first of its own list)
    reach_one(rc, f->sym);
    f->ncalls = rc->calls.len;
    f->calls = rc->calls.len ? KEEP(Called, rc->calls) : NULL;
    f->walked = 1;
    region_release(LOWER, top);
}

static void function_lower(Lw *w, Reached *f)
{
    FnLog *log = &f->log;
    RegionMark top = region_mark(LOWER);
    const TypedMark outside = typed_mark(w->t);
    if (setjmp(w->bail))
    {
        typed_leave(w->t, outside);
        log->why = w->why;
        return;
    }
    begin_log(w);
    typed_reads((Typed *)w->t, f->reads); // (what it reads adds to what the walk read)
    fn_add(w, f->sym);
    for (uint32_t k = 0; k < f->ncalls; k++)
    {
        fn_add(w, f->calls[k].fn->sym);
    }
    f->mf = lower_function(w, f->sym);
    for (uint32_t pc = 0; pc < f->mf.len; pc++) // (while the code is in this core's cache)
    {
        const MirInst *in = &f->mf.code[pc];
        if (names[in->op] && (in->op != MIR_data || in->k)) // (an empty text has no place)
        {
            VEC_PUSH(LOWER, &w->fix, pc);
        }
    }
    *log = (FnLog){.nmsgs = w->msgs.len, .ntexts = w->texts.len, .nvars = w->globals.len, .nfix = w->fix.len, .insts = w->insts};
    log->reads_line = w->reads_line, log->reads_type = w->reads_type;
    log->names_errors = w->names_errors;
    log->file = w->decl_file;
    log->at = w->decl_at;
    for (uint32_t k = 0; k < w->msgs.len; k++)
    {
        MirMsg *m = &w->msgs.data[k];
        m->at -= m->file == log->file ? log->at : 0;
    }
    log->msgs = w->msgs.len ? KEEP(MirMsg, w->msgs) : NULL;
    log->kinds = w->msgs.len ? KEEP(uint8_t, w->kinds) : NULL;
    log->texts = w->texts.len ? KEEP(Text, w->texts) : NULL;
    log->vars = w->globals.len ? KEEP(Global, w->globals) : NULL;
    log->fix = w->fix.len ? KEEP(uint32_t, w->fix) : NULL;
    region_release(LOWER, top);
}

// All are walked and then all are lowered: what they call is known sooner, and each step finds its
// own code in the core's cache, and the second one the trees the first has read. When few are
// given, the ones the walks find go in too: in a chain each function is found by the one before it,
// and one at a time they would only go from core to core.
static void functions_job(TearGrow *g, void *ctx, void *const *job, uint32_t n, uint32_t worker)
{
    LowerJobs *j = ctx;
    Region checked = *CHECK, mine = {0};
    if (j->again) // (what this worker knew of the check is of another program)
    {
        *CHECK = region_own();
    }
    if (!j->own[worker] || j->again)
    {
        worker_begin(j, worker);
    }
    if (j->nmore) // (no one else has a job before the first one runs)
    {
        uint32_t more = j->nmore;
        j->nmore = 0;
        tear_found(g, worker, (void *const *)j->more, more);
    }
    Lw *w = j->own[worker];
    ReachCtx rc = {.w = w, .jobs = j, .g = g, .worker = worker};
    Reached *batch[BATCH];
    memcpy(batch, job, n * sizeof(*batch));
    for (uint32_t i = 0; i < n; i++)
    {
        own_begin(j, batch[i]);
        own_enter(w, batch[i], &mine);
        function_walk(&rc, batch[i]);
        own_leave(w, batch[i], &mine);
        while (n < BATCH && rc.nfresh)
        {
            batch[n++] = rc.fresh[--rc.nfresh];
        }
    }
    w->done += n;
    int more = rc.nfresh && w->done > ALONE;
    give_fresh(&rc);
    if (more)
    {
        tear_help(g, worker);
    }
    for (uint32_t i = 0; i < n; i++)
    {
        if (batch[i]->walked)
        {
            own_enter(w, batch[i], &mine);
            function_lower(w, batch[i]);
            own_leave(w, batch[i], &mine);
        }
    }
    if (j->again)
    {
        region_end(CHECK);
        *CHECK = checked;
    }
}

// The second round: every name of a log becomes its place in the program.
static void place_job(void *ctx, uint32_t i, uint32_t worker)
{
    LowerJobs *j = ctx;
    (void)worker;
    const Reached *f = j->order[i];
    const FnLog *log = &f->log;
    j->funcs[i] = f->mf;
    j->syms[i] = f->sym;
    if (log->nmsgs)
    {
        for (uint32_t k = 0; k < log->nmsgs; k++)
        {
            MirMsg m = log->msgs[k];
            m.at += m.file == log->file ? log->at : 0;
            j->w->msgs.data[log->msg0 + k] = m;
        }
        memcpy(j->w->kinds.data + log->msg0, log->kinds, log->nmsgs);
    }
    for (uint32_t k = 0; k < log->nfix; k++)
    {
        MirInst *in = &f->mf.code[log->fix[k]];
        switch (names[in->op])
        {
        case NAMES_TEXT:
            in->k = log->texts[in->k - 1].off;
            break;
        case NAMES_VAR:
            in->k = log->vars[in->k].off;
            break;
        case NAMES_MSG:
            in->k += log->msg0;
            break;
        default:
            in->k = in->k ? f->calls[in->k - 1].id : i;
        }
    }
    for (uint32_t k = 0; j->kept && k < f->ncalls; k++)
    {
        kept_calls(j->kept)[log->call0 + k] = (CallOf){i, f->calls[k].id};
    }
}

// MODAL3_FACTS=FILE: a hash of the code of each function, with what it names read through the
// program's tables, the key of what its job read (reads.h), what the check answered of its body,
// and whose it is. Nothing in it may say where the function is written or what number anything has:
// an edit elsewhere must leave it as it was (docs/tear-arquitetura.md, tests/facts_diff.py).
static uint64_t mix(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

static uint64_t mix_bytes(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    h = mix(h, n);
    for (size_t i = 0; i < n; i++)
    {
        h = mix(h, b[i]);
    }
    return h;
}

static uint64_t mix_sym(const Lw *w, uint64_t h, const Sym *s)
{
    const char *path = typed_mod(w->t, s->unit)->unit.path;
    h = mix_bytes(h, path, strlen(path));
    h = s->owner ? mix_bytes(h, s->owner->name, s->owner->len) : h;
    return mix_bytes(h, s->name, s->len);
}

// What an instruction names: a text of the program, a variable, a message, a function.
static uint64_t mix_named(const Lw *w, const LowerJobs *j, uint64_t h, const Reached *f,
                          const MirInst *x)
{
    const FnLog *log = &f->log;
    uint32_t line, col, at, first;
    const MirMsg *m;
    switch (names[x->op])
    {
    case NAMES_TEXT:
        for (uint32_t k = 0; k < log->ntexts; k++)
        {
            if (log->texts[k].off == x->k)
            {
                return mix_bytes(h, w->data.data + x->k, log->texts[k].len);
            }
        }
        return h;
    case NAMES_VAR:
        for (uint32_t k = 0; k < w->globals.len; k++)
        {
            h = w->globals.data[k].off == x->k ? mix_sym(w, h, w->globals.data[k].sym) : h;
        }
        return h;
    case NAMES_MSG:
        m = &w->msgs.data[x->k];
        h = mix(mix_bytes(h, m->what, strlen(m->what)), w->kinds.data[x->k]);
        if (m->file != MIR_NO_PLACE)
        {
            diag_where(m->file, m->at, &line, &col);
            diag_where(log->file, log->at, &first, &at);
            const int same = m->file == log->file;
            h = mix(mix(h, same ? line - first : line), same && line == first ? col - at : col);
        }
        return h;
    default:
        return mix_sym(w, h, j->syms[x->k]);
    }
}

// The functions `main` leads to (a program kept open has others too, that were called once).
static uint8_t *led_to(const LowerJobs *j, uint32_t n)
{
    uint8_t *seen = calloc(n, 1);
    uint32_t *todo = malloc(n * sizeof(uint32_t)), left = 0;
    if (!seen || !todo)
    {
        fputs("modal3: no memory for the facts\n", stderr);
        exit(70);
    }
    seen[0] = 1;
    for (todo[left++] = 0; left;)
    {
        const Reached *f = j->order[todo[--left]];
        for (uint32_t k = 0; k < f->ncalls; k++)
        {
            uint32_t to = f->calls[k].id;
            if (!seen[to])
            {
                seen[to] = 1;
                todo[left++] = to;
            }
        }
    }
    free(todo);
    return seen;
}

static void facts_write(const Lw *w, const LowerJobs *jobs, uint32_t n, const char *file)
{
    FILE *out = fopen(file, "w");
    uint8_t *seen = led_to(jobs, n);
    for (uint32_t i = 0; out && i < n; i++)
    {
        const Reached *f = jobs->order[i];
        if (!seen[i])
        {
            continue;
        }
        const FnLog *log = &f->log;
        uint64_t h = mix(mix(mix(1, f->mf.nregs), f->mf.nargs), f->mf.nframe);
        for (uint32_t pc = 0, k = 0; pc < f->mf.len; pc++)
        {
            const MirInst *x = &f->mf.code[pc];
            const int named = k < log->nfix && log->fix[k] == pc;
            k += (uint32_t)named;
            h = mix(mix(mix(mix(h, x->op), (uint32_t)x->d), (uint32_t)x->a), (uint32_t)x->b);
            h = named ? mix_named(w, jobs, h, f, x) : mix(h, (uint64_t)x->k);
        }
        // `site`: a text of the program says where it is written
        ReadsKey key = f->reads ? typed_reads_key(w->t, f->reads, f->sym) : (ReadsKey){0};
        fprintf(out, "%016llx %016llx %016llx %s %.*s%s\n", (unsigned long long)h,
                (unsigned long long)key.key, (unsigned long long)key.answers,
                typed_mod(w->t, f->sym->unit)->unit.path, (int)f->sym->len, f->sym->name,
                log->reads_line ? " site" : "");
    }
    free(seen);
    if (out)
    {
        fclose(out);
    }
}

// The functions that f calls have their numbers: one met for the first time is the next. Returns
// how many there are then.
static uint32_t calls_number(LowerJobs *j, Reached *f, uint32_t n)
{
    for (uint32_t k = 0; k < f->ncalls; k++)
    {
        Reached *c = f->calls[k].fn;
        if (c->id == UINT32_MAX)
        {
            c->id = n;
            j->order[n++] = c;
        }
        f->calls[k].id = c->id;
    }
    return n;
}

// A table by number: of a program kept open, one that grows where it is.
#define TABLE(j, name, T, n)                                                                       \
    ((j)->kept ? (T *)region_alloc(&(j)->kept->name, (size_t)(n) * sizeof(T), _Alignof(T))         \
               : REGION_NEW(PROG, T, n))

// The third round: the function goes by the gate, which reads others in the place of their calls. A
// tape that others may read stays as it is; that of one that is too long for it is not needed after
// this, and what it becomes takes its place.
static const MirFunc *gate_tape(void *ctx, uint32_t fn)
{
    const LowerJobs *j = ctx;
    return &j->order[fn]->mf;
}

typedef struct
{
    LowerJobs *jobs;
    VEC(uint32_t) read;
} Reading;

// (One that is asked for twice in a row is noted once; twice in the list is only longer.)
static const MirFunc *noted_tape(void *ctx, uint32_t fn)
{
    Reading *r = ctx;
    const uint32_t n = r->read.len;
    if (r->jobs->kept && !(n && r->read.data[n - 1] == fn))
    {
        VEC_PUSH(LOWER, &r->read, fn);
    }
    return gate_tape(r->jobs, fn);
}

static void gate_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    LowerJobs *j = ctx;
    Reached *f = j->order[i];
    const RegionMark top = region_mark(LOWER);
    Reading r = {.jobs = j};
    const GateFrom from = {j->w->fold & LOWER_COPY ? noted_tape : NULL, &r};
    MirFunc mf = mir_gate(&f->mf, &from);
    const size_t n = mf.len * sizeof(MirInst);
    if (!j->kept && !j->facts && !f->mf.brief && !f->mf.alone && mf.len <= f->mf.len)
    {
        mf.code = memcpy(f->mf.code, mf.code, n);
    }
    else
    {
        mf.code = tight(mf.code, n);
    }
    if (j->kept)
    {
        f->read = tight(r.read.data, r.read.len * sizeof(uint32_t));
        f->nread = r.read.len;
    }
    j->funcs[i] = mf;
    region_release(LOWER, top);
}

// The code of each function after the gate, in a file beside that of the facts: who was read in the
// place of a call, or was run, is in it. (Not the places of the texts: two functions that write the
// same one have it once in a program compiled from nothing, and one each in one kept open, where
// one of them may change. So a line for it, and with it the numbers of the registers, may be there
// twice.)
static void gated_write(const Lw *w, const LowerJobs *jobs, uint32_t n)
{
    char name[4096];
    snprintf(name, sizeof(name), "%s.gated", jobs->facts);
    FILE *out = fopen(name, "w");
    uint8_t *seen = led_to(jobs, n);
    for (uint32_t i = 0; out && i < n; i++)
    {
        if (!seen[i])
        {
            continue;
        }
        const Sym *sym = jobs->order[i]->sym;
        const MirFunc *f = &jobs->funcs[i];
        uint64_t h = mix(1, f->nframe);
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *x = &f->code[pc];
            if (x->op == MIR_data)
            {
                continue;
            }
            h = mix(h, x->op);
            if (x->op == MIR_call)
            {
                h = mix_sym(w, h, jobs->syms[x->k]);
            }
            else if (x->op == MIR_trap)
            {
                h = mix_bytes(h, w->msgs.data[x->k].what, strlen(w->msgs.data[x->k].what));
            }
            else if (mir_info[x->op].kind == MIR_KIND_CTL)
            {
                uint32_t to = (uint32_t)x->k; // (how far, without the lines that do not count)
                for (uint32_t line = 0; line < (uint32_t)x->k && line < f->len; line++)
                {
                    to -= f->code[line].op == MIR_data;
                }
                h = mix(h, to);
            }
            else if (!names[x->op] && x->op != MIR_stack)
            {
                h = mix(h, (uint64_t)x->k);
            }
        }
        fprintf(out, "%016llx %s %.*s\n", (unsigned long long)h,
                typed_mod(w->t, sym->unit)->unit.path, (int)sym->len, sym->name);
    }
    free(seen);
    if (out)
    {
        fclose(out);
    }
}

// The functions `first` leads to, each lowered by a job, then the union of what they add to the
// program. Their numbers are those one worker would give, walking from the first and numbering what
// each one calls in the order it is met. Returns how many they are.
static uint32_t lower_all(Lw *w, Sym *first, LowerJobs *jobs, Tear *tear)
{
    int fresh;
    Reached *start = reached(jobs, PROG, first, &fresh);
    TearGrowStats st;
    typed_freeze(2);
    tear_grow(tear, start, BATCH, BATCH, functions_job, jobs, &st);
    typed_freeze(0);
    ptime_mark("lower: functions");
    uint32_t n = 1, nmsgs = 0, ncalls = 0, all = 0;
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        all += jobs->own[i] ? jobs->own[i]->done : 0;
    }
    const char *why = NULL;
    jobs->order = TABLE(jobs, order, Reached *, all);
    jobs->order[0] = start;
    start->id = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        Reached *f = jobs->order[i];
        FnLog *log = &f->log;
        if (!f->walked)
        {
            unsupported(w, log->why); // (before what stopped the lowering of any)
        }
        why = why ? why : log->why;
        n = calls_number(jobs, f, n);
        log->msg0 = nmsgs, log->call0 = ncalls;
        nmsgs += log->nmsgs, ncalls += f->ncalls;
        w->insts += log->insts;
        w->names_errors |= log->names_errors;
        for (uint32_t k = 0; k < log->ntexts; k++)
        {
            log->texts[k].off = data_intern(w, log->texts[k].bytes, log->texts[k].len);
        }
        for (uint32_t k = 0; k < log->nvars; k++)
        {
            log->vars[k].off = global_of(w, log->vars[k].sym)->off;
        }
        if (jobs->kept)
        {
            kept_notes(jobs->kept, f);
        }
    }
    ptime_mark("lower: numbers");
    if (why)
    {
        unsupported(w, why);
    }
    w->msgs.data = TABLE(jobs, msgs, MirMsg, nmsgs + 1);
    w->kinds.data = TABLE(jobs, kinds, uint8_t, nmsgs + 1);
    w->msgs.len = w->msgs.cap = w->kinds.len = w->kinds.cap = nmsgs;
    jobs->funcs = TABLE(jobs, funcs, MirFunc, n + 1); // (and the init function)
    jobs->syms = TABLE(jobs, syms, Sym *, n + 1);
    if (jobs->kept)
    {
        TABLE(jobs, calls, CallOf, ncalls);
    }
    tear_run(tear, n, 256, place_job, jobs);
    if (jobs->facts)
    {
        facts_write(w, jobs, n, jobs->facts);
    }
    w->jobs = jobs;
    ptime_mark("lower: places");
    if (w->fold & LOWER_GATE)
    {
        tear_run(tear, n, 64, gate_job, jobs);
        ptime_mark("lower: gate");
        if (jobs->facts)
        {
            gated_write(w, jobs, n);
        }
    }
    if (getenv("MODAL3_JOBS_STATS"))
    {
        fprintf(stderr, "lower: %u functions on %u workers, half of a list taken %llu times\n", all,
                st.workers, (unsigned long long)st.thefts);
    }
    return n;
}

// The module-level value a name stands for, when it is one the program holds in m_bss.
typedef struct
{
    Lw *w;
    uint32_t user; // the global whose value is being made
} InitDeps;

static void init_global(Lw *w, uint32_t i);

static unsigned init_deps_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    InitDeps *d = ctx;
    if (n->kind == AST_Ident || n->kind == AST_Selector)
    {
        Sym *s = typed_ref(d->w->t, n);
        Sym *target = s ? typed_target(d->w->t, s) : NULL;
        if (target && (target->kind == SYM_CONST || target->kind == SYM_FIELD) && !target->owner &&
            !var_find(d->w, n->tok) && !typed_mod(d->w->t, target->unit)->provided)
        {
            TypeId t = typed_value_type(d->w->t, target);
            Val lit;
            if (t != T_NONE && t != T_EXTERN && t != T_VOID && t != T_INT_LIT && t != T_MODULE &&
                !(is_scalar(d->w, t) && global_literal(d->w, target, &lit)))
            {
                Global *g = global_of(d->w, target);
                init_global(d->w, (uint32_t)(g - d->w->globals.data));
            }
        }
    }
    return 0;
}

// The initial value of one module variable, after those its own initial value reads (a constant
// struct named in another one's literal).
// A module value the compiler computed: its bytes go in, where the program keeps the variable.
static void init_from_value(Lw *w, const Global *g, const TypedConst *k)
{
    uint32_t base = bss_addr(w, g->off);
    if (!k->bytes)
    {
        place_store(w, place_mem(base, 0, g->type), konst_val(w, k->number, g->type));
        return;
    }
    if (k->size)
    {
        copy_mem(w, base, data_addr(w, data_intern(w, k->bytes, k->size)), k->size);
    }
    for (uint32_t t = 0; t < k->ntexts; t++)
    {
        const TypedText *x = &k->texts[t];
        emit(w, MIR_store, 0, base, data_addr(w, data_intern(w, x->text, x->len)), x->off);
        emit(w, MIR_store, 0, base, konst(w, x->len), x->off + 8);
    }
}

static void init_global(Lw *w, uint32_t i)
{
    if (w->globals.data[i].inited)
    {
        return;
    }
    w->globals.data[i].inited = 1;
    Sym *s = w->globals.data[i].sym;
    const Node *init = s->decl->kind == AST_FieldDecl ? s->decl->FieldDecl.init
                       : s->decl->kind == AST_Define  ? s->decl->Define.value
                                                      : NULL;
    TypedConst value;
    if (typed_const(w->t, s, &value))
    {
        init_from_value(w, &w->globals.data[i], &value);
        w->init_any = 1;
        return;
    }
    if (w->ct && !is_literal_init(w, init))
    {
        return; // no value to give: a read of it stops the run (global_place)
    }
    if (!init || (init->kind == AST_StructLit && init->aux == 3))
    {
        return; // zero: m_bss starts so
    }
    const Mod *saved = w->f.m;
    w->f.m = typed_mod(w->t, s->unit);
    InitDeps d = {w, i};
    ast_walk(init, init_deps_visit, &d);
    Val v = lower_expr(w, init, w->globals.data[i].type);
    Global g = w->globals.data[i]; // (lowering the value may have made more of them)
    place_store(w, place_mem(bss_addr(w, g.off), 0, g.type), v);
    w->f.m = saved;
    w->init_any = 1;
}

// What runs before `main`: the initial value of every module variable the program reads. 0: none
// has one to be computed.
static int lower_init(Lw *w, const Mod *entry, MirFunc *init)
{
    RegionMark mark = region_mark(LOWER);
    begin(w, entry, NULL, 0);
    w->init_any = 0;
    for (uint32_t i = 0; i < w->globals.len; i++)
    {
        init_global(w, i);
    }
    *init = finish(w);
    region_release(LOWER, mark);
    return w->init_any != 0;
}

// The names of the program's errors, if it asks for one.
static void errors_named(const Lw *w, MirProgram *out)
{
    static const char *const panics[] = {
        "nil", // (and std/panic.modal, whether it is imported or not)
#define PANIC(name) "panic." #name,
#include "v3/defs/panic.def"
#undef PANIC
    };
    if (!w->names_errors)
    {
        return;
    }
    uint32_t n = sizeof(panics) / sizeof(panics[0]);
    VEC(MirError) all = {0};
    for (uint32_t i = 0; i < n; i++)
    {
        VEC_PUSH(PROG, &all, ((MirError){i, (const uint8_t *)panics[i], strlen(panics[i])}));
    }
    for (uint32_t i = 0; i < w->ms->nnames; i++)
    {
        const ErrorName *e = &w->ms->names[i];
        VEC_PUSH(PROG, &all, ((MirError){e->number, (const uint8_t *)e->sym->name, e->sym->len}));
    }
    VEC_PUSH(PROG, &all, ((MirError){UINT64_MAX, (const uint8_t *)"error", 5}));
    out->errors = all.data;
    out->nerrors = all.len;
}

int lower_comptime(const Typed *t, const Mod *home, const Node *expr, TypeId type, LowerCt *out,
                   const char **why)
{
    Lw *w = REGION_ZNEW(LOWER, Lw, 1);
    w->t = t;
    w->ts = typed_types(t);
    w->ms = typed_set(t);
    w->fold = LOWER_GATE;
    w->fork_text = typed_fork_message(w->t);
    w->ct = 1;
    w->ct_home = home;
    if (setjmp(w->bail))
    {
        *why = w->why;
        return 1;
    }
    w->f.m = home;
    VEC_PUSH(PROG, &w->fns, NULL); // function 0: the expression
    ReachCtx rc = {.w = w};
    ast_walk(expr, reach_visit, &rc);
    for (uint32_t i = 1; i < w->fns.len; i++)
    {
        rc = (ReachCtx){.w = w};
        reach_one(&rc, w->fns.data[i]);
    }
    uint32_t n = w->fns.len, init = UINT32_MAX;
    MirFunc *funcs = REGION_NEW(PROG, MirFunc, n + 1); // (and the init function)
    uint32_t result_off = 0;
    {
        RegionMark mark = region_mark(LOWER);
        begin(w, home, NULL, 0);
        int mem = type != T_VOID && is_mem(w, type);
        w->f.ret = type;
        w->f.sh = (Shape){.ret = type};
        if (mem) // the value is written where the compiler reads it after the run
        {
            w->bss_len = (w->bss_len + 15) & ~15u;
            result_off = w->bss_len;
            w->bss_len += size_of(w, type);
            w->f.sret = bss_addr(w, result_off);
        }
        if (type == T_VOID)
        {
            lower_expr(w, expr, T_NONE);
        }
        else
        {
            lower_result(w, expr);
        }
        funcs[0] = finish(w);
        region_release(LOWER, mark);
    }
    for (uint32_t i = 1; i < n; i++)
    {
        funcs[i] = lower_function(w, w->fns.data[i]);
    }
    if (lower_init(w, home, &funcs[n]))
    {
        VEC_PUSH(PROG, &w->fns, NULL);
        init = n++;
    }
    out->prog = (MirProgram){funcs,          n,
                             init,           0,
                             w->data.data,   w->data.len,
                             w->data.len,    w->bss_len,
                             w->msgs.data,   w->kinds.data,
                             w->msgs.len,    diag_where,
                             NULL,           0,
                             typed_stack(t), w->data_tab,
                             w->data_cap};
    errors_named(w, &out->prog);
    out->syms = w->fns.data;
    out->result_off = result_off;
    out->reads_line = w->reads_line, out->reads_type = w->reads_type;
    return 0;
}

static int lower_into(Lw *w, LowerJobs *jobs, const Typed *t, int fold, Tear *tear, MirProgram *out,
                      LowerStats *stats, const char **why)
{
    w->t = t;
    w->ts = typed_types(t);
    w->ms = typed_set(t);
    w->fold = fold;
    w->fork_text = typed_fork_message(w->t);
    if (setjmp(w->bail))
    {
        *why = w->why;
        return 1;
    }
    const Mod *entry = typed_mod(t, 0);
    Sym *main_fn = scope_find(entry->r.scope, "main", 4);
    if (!main_fn || main_fn->kind != SYM_METHOD || typed_fn_params(t, main_fn))
    {
        unsupported(w, "a program without a main() to start from");
    }
    w->f.m = entry;
    jobs->w = w;
    jobs->facts = getenv("MODAL3_FACTS");
    uint32_t nsyms = 0;
    for (uint32_t i = 0; i < w->ms->mods.len; i++)
    {
        nsyms += mod_at(w->ms, i)->r.syms.len;
    }
    for (jobs->mask = 63; jobs->mask < nsyms; jobs->mask = 2 * jobs->mask + 1)
    {
    }
    jobs->bucket = REGION_ZNEW(PROG, _Atomic(Reached *), jobs->mask + 1);
    uint32_t reached = lower_all(w, main_fn, jobs, tear), n = reached, init = UINT32_MAX;
    if (lower_init(w, entry, &jobs->funcs[n]))
    {
        jobs->syms[n] = NULL;
        init = n++;
    }
    *out = (MirProgram){jobs->funcs,    n,
                        init,           0,
                        w->data.data,   w->data.len,
                        w->data.len,    w->bss_len,
                        w->msgs.data,   w->kinds.data,
                        w->msgs.len,    diag_where,
                        NULL,           0,
                        typed_stack(t), w->data_tab,
                        w->data_cap};
    w->names_errors |= jobs->kept != NULL; // (what is lowered later may ask for one)
    errors_named(w, out);
    if (stats)
    {
        *stats = (LowerStats){n, w->insts, reached, jobs->syms};
    }
    return 0;
}

int lower_program(const Typed *t, int fold, Tear *tear, MirProgram *out, LowerStats *stats,
                  const char **why)
{
    return lower_into(REGION_ZNEW(PROG, Lw, 1), REGION_ZNEW(PROG, LowerJobs, 1), t, fold, tear, out,
                      stats, why);
}

// ---- a program kept open (serve.c) --------------------------------------------------------------
//
// An edit changes the text of a function, and of the others only what is asked of it by who calls
// it. Those are lowered again, and what they give takes the place, in the program, of what they
// gave: their messages, their calls and their texts have places in tables, the rest is in memory of
// each one's own, and all of it is given back on the line that replaces it. No number changes: a
// function met for the first time comes after the last. One that nobody calls any more stays in the
// program, as its text does in the file.

Lowered *lower_open(const Typed *t, int fold, Tear *tear, const char **why)
{
    Lowered *l = REGION_ZNEW(PROG, Lowered, 1);
    Region *own[] = {&l->order, &l->funcs, &l->syms, &l->msgs, &l->kinds, &l->calls, &l->data};
    for (size_t i = 0; i < sizeof(own) / sizeof(*own); i++)
    {
        *own[i] = region_own();
    }
    l->jobs.kept = l;
    if (lower_into(&l->w, &l->jobs, t, fold, tear, &l->prog, NULL, why))
    {
        return NULL;
    }
    Lw *w = &l->w;
    if (w->msgs.data != (const MirMsg *)(const void *)l->msgs.base)
    {
        l->stuck = "what runs before main() can stop";
    }
    l->stuck = w->reads_type ? "the program has the number of a type" : l->stuck;
    l->nglobals = w->globals.len;
    char *data = region_alloc(&l->data, w->data.len, 1);
    if (w->data.len)
    {
        memcpy(data, w->data.data, w->data.len);
    }
    l->prog.data = w->data.data = (uint8_t *)data;
    l->text_at = (Blocks){.region = &l->data, .origin = l->data.base, .unit = 1};
    l->msg_at = (Blocks){.region = &l->msgs, .origin = l->msgs.base, .unit = sizeof(MirMsg)};
    l->call_at = (Blocks){.region = &l->calls, .origin = l->calls.base, .unit = sizeof(CallOf)};
    return l;
}

const MirProgram *lowered(const Lowered *l)
{
    return &l->prog;
}

static uint32_t data_add(Lw *w, const uint8_t *bytes, uint32_t len)
{
    Lowered *l = w->jobs ? w->jobs->kept : NULL;
    if (l && l->text_at.origin) // (of a module variable: it stays as long as the program)
    {
        uint32_t at = block_take(&l->text_at, len).from;
        memcpy(w->data.data + at, bytes, len);
        return at;
    }
    uint32_t at = w->data.len;
    for (uint32_t i = 0; i < len; i++)
    {
        VEC_PUSH(prog_of(w), &w->data, bytes[i]);
    }
    return at;
}

static void ask_again(Lowered *l, Reached *f)
{
    if (f && !f->asked)
    {
        f->asked = 1;
        VEC_PUSH(PROG, &l->list, f->id);
    }
}

static void ask_callers(Lowered *l, const LowerEdit *e)
{
    if (!e->nfaces)
    {
        return;
    }
    Region scratch = region_own();
    uint8_t *face = REGION_NEW(&scratch, uint8_t, l->prog.nfuncs); // (its memory starts zero)
    for (uint32_t i = 0; i < e->nfaces; i++)
    {
        const Reached *f = reached_by(&l->jobs, e->faces[i]);
        if (f)
        {
            face[f->id] = 1;
        }
    }
    const CallOf *c = kept_calls(l);
    for (uint32_t k = 0, n = (uint32_t)(l->calls.used / sizeof(CallOf)); k < n; k++)
    {
        if (c[k].to != NOBODY && face[c[k].to])
        {
            ask_again(l, l->jobs.order[c[k].by]);
        }
    }
    region_end(&scratch);
}

// Is there something to read in f, for who calls it?
static int offered(const Reached *f)
{
    return f->mf.brief || f->mf.alone;
}

// Who read the tape of one of these, in the place of a call or to see whether it could, may be
// another now, and has its messages where they were.
static void ask_readers(Lowered *l)
{
    for (uint32_t from = 0, to; to = l->list.len, from < to; from = to)
    {
        int any = 0;
        for (uint32_t i = from; i < to; i++)
        {
            any |= offered(l->jobs.order[l->list.data[i]]);
        }
        for (uint32_t i = 0; any && i < l->prog.nfuncs; i++)
        {
            Reached *f = i == l->prog.init ? NULL : l->jobs.order[i];
            for (uint32_t k = 0; f && !f->asked && k < f->nread; k++)
            {
                const Reached *of = l->jobs.order[f->read[k]];
                if (of->asked && offered(of))
                {
                    ask_again(l, f);
                }
            }
        }
    }
}

// Those of the list from `from` on are lowered again. Returns what they were.
static Reached *lower_listed(Lowered *l, Tear *tear, Region *scratch, uint32_t from)
{
    LowerJobs *j = &l->jobs;
    const uint32_t n = l->list.len - from;
    Reached *was = REGION_NEW(scratch, Reached, n + 1);
    if (!n)
    {
        return was;
    }
    j->more = REGION_NEW(scratch, Reached *, n);
    for (uint32_t i = 0; i < n; i++)
    {
        Reached *f = j->order[l->list.data[from + i]];
        was[i] = *f;
        *f = (Reached){.sym = f->sym, .next = f->next, .id = f->id, .lined = f->lined, .asked = 1};
        j->more[i] = f;
    }
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        if (j->own[i])
        {
            j->own[i]->done = 0;
        }
    }
    j->again = 1;
    j->nmore = n - 1;
    void *first = j->more++[0];
    typed_freeze(2);
    tear_grow(tear, first, BATCH, BATCH, functions_job, j, NULL);
    typed_freeze(0);
    return was;
}

// The places of what f names, in the program: those that `old`, what it was, had are given back
// first.
static void join_again(Lowered *l, Reached *f, const Reached *old)
{
    Lw *w = &l->w;
    FnLog *log = &f->log;
    uint32_t n = l->prog.nfuncs;
    l->prog.nfuncs = calls_number(&l->jobs, f, n);
    for (; n < l->prog.nfuncs; n++)
    {
        VEC_PUSH(PROG, &l->list, n);
    }
    if (old)
    {
        Block calls = {old->log.call0, old->ncalls};
        for (uint32_t k = 0; k < calls.n; k++)
        {
            kept_calls(l)[calls.from + k].to = NOBODY;
        }
        block_give(&l->call_at, calls);
        block_give(&l->msg_at, (Block){old->log.msg0, old->log.nmsgs});
        block_give(&l->text_at, old->own ? old->own->texts : (Block){0});
    }
    log->call0 = f->ncalls ? block_take(&l->call_at, f->ncalls).from : 0;
    log->msg0 = log->nmsgs ? block_take(&l->msg_at, log->nmsgs).from : 0;
    // A text the program has is that one; the others are the function's.
    uint32_t bytes = 0, at;
    for (uint32_t k = 0; k < log->ntexts; k++)
    {
        const Text *x = &log->texts[k];
        const MirText *s = w->data_cap ? &w->data_tab[data_slot(w, x->bytes, x->len)] : NULL;
        log->texts[k].off = s && s->len ? s->off : NOBODY;
        bytes += s && s->len ? 0 : x->len;
    }
    f->own->texts = bytes ? block_take(&l->text_at, bytes) : (Block){0};
    at = f->own->texts.from;
    for (uint32_t k = 0; k < log->ntexts; k++)
    {
        Text *x = &log->texts[k];
        if (x->off == NOBODY)
        {
            memcpy(w->data.data + at, x->bytes, x->len);
            x->off = at;
            at += x->len;
        }
    }
    for (uint32_t k = 0; k < log->nvars; k++)
    {
        log->vars[k].off = global_of(w, log->vars[k].sym)->off;
    }
    kept_notes(l, f);
}

// The first values of the module variables, when one more is read.
static void init_again(Lowered *l)
{
    Lw *w = &l->w;
    Region was = l->init, mine = *PROG;
    *PROG = region_own();
    w->prog = &mine;
    for (uint32_t i = 0; i < w->globals.len; i++)
    {
        w->globals.data[i].inited = 0;
    }
    MirFunc f;
    int any = lower_init(w, typed_mod(w->t, 0), &f);
    l->init = *PROG;
    *PROG = mine;
    w->prog = NULL;
    l->nglobals = w->globals.len;
    if (any)
    {
        uint32_t at = l->prog.init == UINT32_MAX ? l->prog.nfuncs++ : l->prog.init;
        l->prog.init = at;
        l->jobs.funcs[at] = f;
        VEC_PUSH(PROG, &l->list, at);
    }
    region_end(&was);
    if (w->msgs.data != (const MirMsg *)(const void *)l->msgs.base)
    {
        unsupported(w, "what runs before main() can stop");
    }
}

LowerAgain lower_again(Lowered *l, Tear *tear, const LowerEdit *e)
{
    Lw *w = &l->w;
    LowerJobs *j = &l->jobs;
    if (l->stuck)
    {
        return (LowerAgain){.why = l->stuck};
    }
    if (setjmp(w->bail))
    {
        return (LowerAgain){.why = w->why}; // (the program is of no use any more)
    }
    l->list.len = 0;
    for (uint32_t i = 0; i < e->nedited; i++)
    {
        ask_again(l, reached_by(j, e->edited[i]));
    }
    const uint32_t edited = l->list.len;
    for (uint32_t i = 0; i < e->ntold; i++)
    {
        ask_again(l, reached_by(j, e->told[i]));
    }
    ask_callers(l, e);
    for (uint32_t i = 0; e->lines_moved && i < l->lines.len; i++)
    {
        Reached *f = j->order[l->lines.data[i]];
        ask_again(l, f->log.reads_line && f->sym->unit == 0 ? f : NULL);
    }
    ask_readers(l);
    Region scratch = region_own();
    const uint32_t before = l->list.len;
    const Reached *was = lower_listed(l, tear, &scratch, 0);
    ask_readers(l); // (one that had nothing to read may have now)
    const uint32_t asked = l->list.len;
    const Reached *more = lower_listed(l, tear, &scratch, before);
#define WAS(i) ((i) < before ? &was[i] : &more[(i) - before])
    for (uint32_t i = 0; i < l->list.len; i++)
    {
        Reached *f = j->order[l->list.data[i]];
        if (!f->walked || f->log.why)
        {
            unsupported(w, f->log.why);
        }
        join_again(l, f, i < asked ? WAS(i) : NULL);
    }
    w->msgs.len = w->msgs.cap = w->kinds.len = w->kinds.cap =
        (uint32_t)(l->msgs.used / sizeof(MirMsg));
    for (uint32_t i = 0; i < l->list.len; i++)
    {
        place_job(j, l->list.data[i], 0);
    }
    for (uint32_t i = 0; w->fold & LOWER_GATE && i < l->list.len; i++)
    {
        Reached *f = j->order[l->list.data[i]];
        Region mine = *PROG;
        *PROG = f->own->mem;
        gate_job(j, l->list.data[i], 0);
        f->own->mem = *PROG;
        *PROG = mine;
    }
    if (w->globals.len != l->nglobals || (e->lines_moved && w->reads_line))
    {
        init_again(l);
    }
    for (uint32_t i = 0; i < asked; i++)
    {
        j->order[l->list.data[i]]->asked = 0;
        if (WAS(i)->own)
        {
            Region mem = WAS(i)->own->mem;
            region_end(&mem);
        }
    }
#undef WAS
    region_end(&scratch);
    l->prog.data_len = l->prog.data_init = (uint32_t)l->data.used;
    l->prog.bss_len = w->bss_len;
    l->prog.nmsgs = w->msgs.len;
    return (LowerAgain){.fns = l->list.data, .n = l->list.len, .asked = asked - edited};
}

void lowered_facts(const Lowered *l)
{
    if (l->jobs.facts)
    {
        facts_write(&l->w, &l->jobs, l->prog.nfuncs, l->jobs.facts);
        gated_write(&l->w, &l->jobs, l->prog.nfuncs);
    }
}
