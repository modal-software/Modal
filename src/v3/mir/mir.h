// mir.h (v3): the MIR of one function, and what consumes it. The instruction set itself is
// defs/mir.def; nothing here names an instruction.
#ifndef MODAL_V3_MIR_H
#define MODAL_V3_MIR_H

#include "tear/tear.h"

#include <stdint.h>
#include <stdio.h>
#include <stddef.h>

typedef enum
{
#define MIR_INST(name, ...) MIR_##name,
#include "v3/defs/mir.def"
#undef MIR_INST
    MIR__COUNT,
} MirOp;

// Slot roles, kinds and effects as the table spells them.
enum
{
    MIR_ROLE_N,
    MIR_ROLE_W,
    MIR_ROLE_R,
    MIR_ROLE_I,
    MIR_ROLE_Q,
    MIR_ROLE_T,
};
enum
{
    MIR_KIND_VAL,
    MIR_KIND_CTL,
    MIR_KIND_EFF,
};
enum
{
    MIR_FX_NONE = 0,
    MIR_FX_MEMR = 1,
    MIR_FX_MEMW = 2,
    MIR_FX_MEMRW = 3,
    MIR_FX_CTRL = 4,
    MIR_FX_RT = 8, // the semantics needs the program it runs in (see defs/mir.def)
    MIR_FX_NONE_RT = MIR_FX_RT,
    MIR_FX_MEMW_RT = MIR_FX_RT | MIR_FX_MEMW,
    MIR_FX_CTRL_RT = MIR_FX_RT | MIR_FX_CTRL,
};

typedef struct
{
    const char *name;
    uint8_t kind;
    uint8_t role[4]; // d, a, b, k
    uint8_t fx;
    uint8_t fold;
} MirInfo;

extern const MirInfo mir_info[MIR__COUNT]; // from the table (mir.c)

// Is it a call of a function of the program (in k)?
static inline int mir_is_call(int op)
{
    return op == MIR_call || op == MIR_callg || op == MIR_callf;
}
// Does it write through the program's own `out`, whose put method (in k) it calls for each byte?
static inline int mir_is_sink(int op)
{
    return op == MIR_sk_ch || op == MIR_sk_uint || op == MIR_sk_int || op == MIR_sk_bool ||
           op == MIR_sk_str;
}
enum
{
    MIR_REC_TEXT = 24, // where the text of a fork's record starts (after the kind, the room, the length)
    MIR_REC_ERROR = 255, // the kind of a record that holds a declared error, in place of the length
};

typedef struct MirInst
{
    uint16_t op;
    int32_t d, a, b; // registers
    int64_t k;       // constant, offset or target
} MirInst;

typedef struct
{
    MirInst *code;
    uint32_t len;
    uint32_t nregs;  // frame size
    uint32_t nargs;  // registers 1..nargs hold the arguments; the result is register 0
    uint32_t nframe; // bytes of memory the function owns (0: none); register `fp` holds its address
    uint32_t fp;
    // The SSA form (docs/v3-resultados.md 4j): every register is written once, and a `phi` joins
    // values. phi_ops holds the operands of the phis: at a phi's k, [n, pc, reg, pc, reg, ...], one
    // pair for each jump or branch (its pc) that takes an edge into the block the phi starts.
    int32_t *phi_ops;
    uint32_t nphi_ops;
    uint8_t brief; // it can be read in the place of a call of it (gate.h): 1, or 2 + the line where
                   // it first calls another
    uint8_t alone; // it works on what it is given and on its own memory (known.h)
    uint8_t ssa; // 1: SSA form: every register but r0 (the result) is written once, before it is read
} MirFunc;

void mir_print(FILE *out, const MirFunc *f, uint32_t number); // --mir

// Interpreter: `regs` is the frame (nregs values) with the arguments in place.
int64_t mir_interp(const MirFunc *f, int64_t *regs);

// The value of a foldable VAL instruction for known operands (the same expressions the interpreter
// runs). Returns 0 when the instruction does not fold.
int mir_fold_value(MirOp op, int64_t a, int64_t b, int64_t k, int64_t *out);

// Delete the values that nobody reads, in place, of a function that is out of the SSA form
// (fold.c). Returns the new length.
uint32_t mir_dce(MirFunc *f);
// Delete the instructions marked in `dead` (length f->len); branch targets move to the next
// instruction that stays, and the edges of the phis follow (fold.c). Returns the new length.
uint32_t mir_compact(MirFunc *f, const uint8_t *dead);

// Takes the SSA form out (ssa.c): each phi becomes copies at the end of the predecessors that
// bring its operands (the value a def can be written into is renamed there instead, when nothing
// else reads it), an edge that leaves a branch gets a block of its own, and a jump to the next
// instruction is deleted. `alloc` gives the memory of the new code (the caller owns it;
// NULL, when there is no phi: it stays where it is).
// Returns the new length.
typedef void *(*MirAlloc)(void *ctx, size_t n);
uint32_t mir_ssa_exit(MirFunc *f, MirAlloc alloc, void *ctx);
// Number the registers again without the gaps (the parameters, r0 and fp keep theirs): what a
// pass that renames and deletes leaves unused is not declared by the C emission.
void mir_regs_compact(MirFunc *f);

// C emission (emit_c.c): the inline functions of the table, then one C function. The prelude
// holds the instructions that stand alone; those that need their program (effects *_RT) come
// with mir_emit_c_program, which writes the whole program.
void mir_emit_c_prelude(FILE *out);
void mir_emit_c(FILE *out, const MirFunc *f, const char *name);
// Is the call at `pc` of f a tail call (emit_c.c decides it: the rule the C backend uses)? --audit asks.
int mir_call_is_tail(const MirFunc *f, uint32_t pc);
// The same, for who asks for every call and knows where the branches go: it is not one when some
// goes to the instruction after the call, or to *end, the one after the copy of its result.
int mir_tail_at(const MirFunc *f, uint32_t pc, uint32_t *end);

// A whole program: its functions (by index), its data and the messages of its traps.
// What a stop says: `what`, or with a place "path:line:column: what\n". Of the place only the file and
// the byte in it are kept, beside the code and not in it: who reads the message counts the lines.
#define MIR_NO_PLACE UINT32_MAX
typedef struct
{
    const char *what;
    uint32_t file; // (the diagnostics' id) MIR_NO_PLACE: none
    uint32_t at;
} MirMsg;

// The name an error is printed with.
typedef struct
{
    uint64_t number;
    const uint8_t *name; // (this and the next are a `[]u8` of the program)
    uint64_t len;
} MirError;

// A text of the data.
typedef struct
{
    uint32_t off, len;
} MirText;

typedef struct
{
    const MirFunc *funcs;
    uint32_t nfuncs;
    uint32_t init;  // run before the entry; UINT32_MAX: none
    uint32_t entry; // the function that starts the program; its result is the exit status
    const uint8_t *data;
    uint32_t data_len;  // bytes of m_data (module variables included, they start zero)
    uint32_t data_init; // the first bytes, which have a value
    uint32_t bss_len;   // bytes of m_bss: the module variables, zero until the init function runs
    const MirMsg *msgs; // what a `trap k` writes to the error output, k = the index
    const uint8_t *kinds;    // what kind of stop each is (1 division, 2 index, 5 unhandled)
    uint32_t nmsgs;
    // the path of a file, and the line and the column of a byte of it (NULL: no message has a place)
    const char *(*where)(uint32_t file, uint32_t at, uint32_t *line, uint32_t *col);
    // the names of its errors, by number, and after them that of a number that is of none (nerrors
    // 0: it has no err_name)
    const MirError *errors;
    uint32_t nerrors;
    uint64_t stack;       // bytes a recursion may take before the stack is full
    const MirText *texts; // every text a `data` names, in no order (len 0: none is there)
    uint32_t ntexts;
} MirProgram;
#define MIR_STACK ((uint64_t)64 << 20) // ... when the project does not say (`stack`, build.modal)
const MirError *mir_error(const MirError *all, uint32_t n, uint64_t number); // that of `number`
char *mir_msg_text(const MirProgram *p, uint64_t k); // message k as it is written; to be freed
void mir_emit_c_program(FILE *out, const MirProgram *p, Tear *tear); // its functions are jobs of `tear`

// A program run by the interpreter that has its program (vm.c): the compiler's comptime. The program's
// memory is one block (its data, its module variables, the value stack); a budget of instructions
// and one of nested calls bound the run, and a stop of the program ends it.
typedef enum
{
    MVM_OK,
    MVM_TRAP,    // the program stopped (trap_msg: the index of its message)
    MVM_STEPS,   // the budget of instructions ran out
    MVM_DEPTH,   // the budget of nested calls ran out
    MVM_MEMORY,  // an address outside the program's memory
    MVM_STACK,   // the value stack is full
    MVM_UNKNOWN, // an instruction the interpreter has no case for
} MirStop;

typedef struct
{
    const MirProgram *prog;
    uint64_t max_steps;
    uint32_t max_depth;
    void (*out)(void *ctx, const uint8_t *bytes, size_t n); // what the program writes
    void *out_ctx;
    // the run
    MirStop stop;
    uint64_t steps;
    uint32_t at_fn;    // the function it stopped in
    uint32_t trap_msg; // MVM_TRAP: the message
    uint32_t trap_kind; // ... and what kind of stop it is
    int trap_dyn;      // MVM_TRAP: the text is trap_text (it has a part only the run knows)
    char trap_text[1040];
    uint32_t depth;
    // the program's memory: data, then the module variables, the names of its errors, the value
    // stack
    uint8_t *mem, *data, *bss, *stack, *sp;
    MirError *errors;
    size_t mem_len;
    void *frames;
    uint32_t frames_cap;
    uintptr_t from; // where the C stack was when the run began (vm.c, sink_byte)
    uintptr_t low;  // from where down it is full (0: not asked yet)
} MirVm;

void mir_vm_init(MirVm *vm, const MirProgram *p, uint64_t max_steps, uint32_t max_depth,
                 size_t stack_bytes);
// Runs function fn; 0 when it ended (*result is register 0), 1 when it stopped (vm->stop says why).
int mir_vm_run(MirVm *vm, uint32_t fn, const int64_t *args, uint32_t nargs, int64_t *result);

// The cut (cut.c): the program as machine code in memory, made by jobs of `tear`, and run there. No
// other compiler and no file. *status is the program's. 0: it ran; 1: this machine is not covered
// (nothing was written).
typedef struct
{
    size_t bytes; // of machine code
    uint32_t funcs;
} MirCutStats;
int mir_cut_run(const MirProgram *p, Tear *tear, int *status, MirCutStats *stats);

// The same, of a program that is kept open (serve.c) and changes: p is the same one, as it is each
// time.
typedef struct MirCut MirCut;
MirCut *mir_cut_open(const MirProgram *p, Tear *tear); // NULL: this machine is not covered
// The functions `fns` are others, or new. *patched: how many calls were filled in again, as whom
// they call went to another place. 1: there is no room for them (nothing of it is of use any more).
int mir_cut_again(MirCut *c, const uint32_t *fns, uint32_t n, uint32_t *patched);
int mir_cut_go(const MirCut *c); // it runs, in a process of its own; its status
// A check: is the code that of the program as it is? UINT32_MAX, or a function whose code is
// another.
uint32_t mir_cut_check(MirCut *c);

// Stencils (stencil.c): x86-64 machine code in executable memory.
typedef struct MirCode MirCode;
MirCode *mir_stencil_compile(const MirFunc *f); // NULL when it cannot (message on stderr)
int64_t mir_stencil_run(const MirCode *c, int64_t *regs);
size_t mir_stencil_size(const MirCode *c);
void mir_stencil_free(MirCode *c);
// Only the copy-and-patch, into a caller's buffer (what emission costs); returns bytes or 0.
size_t mir_stencil_emit(const MirFunc *f, uint8_t *out, size_t cap);

#endif
