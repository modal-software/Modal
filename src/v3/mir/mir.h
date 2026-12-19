// mir.h (v3): the MIR of one function, and what consumes it. The instruction set itself is
// defs/mir.def; nothing here names an instruction.
#ifndef MODAL_V3_MIR_H
#define MODAL_V3_MIR_H

#include <stdint.h>
#include <stdio.h>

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

typedef struct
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
} MirFunc;

// Interpreter: `regs` is the frame (nregs values) with the arguments in place.
int64_t mir_interp(const MirFunc *f, int64_t *regs);

// The value of a foldable VAL instruction, and whether a foldable CTL jumps, for known operands
// (the same expressions the interpreter runs). Returns 0 when the instruction does not fold.
int mir_fold_value(MirOp op, int64_t a, int64_t b, int64_t k, int64_t *out);
int mir_fold_taken(MirOp op, int64_t a, int64_t b, int64_t k, int *taken);

// Fold constants and delete dead code, in place (fold.c). Returns the new length.
uint32_t mir_fold(MirFunc *f);
uint32_t mir_dce(MirFunc *f);

// C emission (emit_c.c): the inline functions of the table, then one C function. The prelude
// holds the instructions that stand alone; those that need their program (effects *_RT) come
// with mir_emit_c_program, which writes the whole program.
void mir_emit_c_prelude(FILE *out);
void mir_emit_c(FILE *out, const MirFunc *f, const char *name);

// A whole program: its functions (by index), its data and the messages of its traps.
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
    const char *const *msgs; // what a `trap k` writes to the error output, k = the index
    const uint8_t *kinds;    // what kind of stop each is (1 division, 2 index, 5 unhandled)
    uint32_t nmsgs;
} MirProgram;
void mir_emit_c_program(FILE *out, const MirProgram *p);

// Stencils (stencil.c): x86-64 machine code in executable memory.
typedef struct MirCode MirCode;
MirCode *mir_stencil_compile(const MirFunc *f); // NULL when it cannot (message on stderr)
int64_t mir_stencil_run(const MirCode *c, int64_t *regs);
size_t mir_stencil_size(const MirCode *c);
void mir_stencil_free(MirCode *c);
// Only the copy-and-patch, into a caller's buffer (what emission costs); returns bytes or 0.
size_t mir_stencil_emit(const MirFunc *f, uint8_t *out, size_t cap);

#endif
