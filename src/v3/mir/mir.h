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
    MIR_ROLE_N, MIR_ROLE_W, MIR_ROLE_R, MIR_ROLE_I, MIR_ROLE_Q, MIR_ROLE_T,
};
enum
{
    MIR_KIND_VAL, MIR_KIND_CTL, MIR_KIND_EFF,
};
enum
{
    MIR_FX_NONE = 0, MIR_FX_MEMR = 1, MIR_FX_MEMW = 2, MIR_FX_MEMRW = 3, MIR_FX_CTRL = 4,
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
    uint32_t nregs; // frame size
    uint32_t nargs; // registers 1..nargs hold the arguments; the result is register 0
} MirFunc;

// Interpreter: `regs` is the frame (nregs values) with the arguments in place.
int64_t mir_interp(const MirFunc *f, int64_t *regs);

// Fold constants and delete dead code, in place (fold.c). Returns the new length.
uint32_t mir_fold(MirFunc *f);
uint32_t mir_dce(MirFunc *f);

// C emission (emit_c.c): the inline functions of the table, then one C function.
void mir_emit_c_prelude(FILE *out);
void mir_emit_c(FILE *out, const MirFunc *f, const char *name);

// Stencils (stencil.c): x86-64 machine code in executable memory.
typedef struct MirCode MirCode;
MirCode *mir_stencil_compile(const MirFunc *f); // NULL when it cannot (message on stderr)
int64_t mir_stencil_run(const MirCode *c, int64_t *regs);
size_t mir_stencil_size(const MirCode *c);
void mir_stencil_free(MirCode *c);
// Only the copy-and-patch, into a caller's buffer (what emission costs); returns bytes or 0.
size_t mir_stencil_emit(const MirFunc *f, uint8_t *out, size_t cap);

#endif
