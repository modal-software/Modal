// layout.h (v3): the machine being compiled for, and the size, alignment and field offsets of every
// type on it (a port of v2's sema/layout.c; only x86-64 on Linux for now).
//
// Nothing else in the compiler may assume a pointer is 8 bytes or that memory is little-endian: it
// asks here. Each field goes at the next multiple of its alignment and the size is rounded up to
// the largest alignment, as in C; the fields go largest alignment first, so there is no padding
// between them. (v2 also leaves out a field nothing reads, a fact of the whole program that only
// the code generator knows: that is not done here.)
#ifndef MODAL_V3_LAYOUT_H
#define MODAL_V3_LAYOUT_H

#include "v3/sema/types.h"

typedef struct
{
    const char *name;
    uint8_t ptr_size, word_size;
    uint8_t big_endian;
} MachineTarget;

extern const MachineTarget target_x86_64_linux;

typedef struct
{
    uint32_t size, align; // size 0: no layout (not sized, or a struct inside itself)
} Layout;

// What the layout needs from the checker: the fields of a struct, in the order written.
typedef struct LayoutEnv
{
    const Types *ts;
    const MachineTarget *target;
    uint32_t (*nfields)(void *ctx, Sym *st);
    TypeId (*field_type)(void *ctx, Sym *st, uint32_t i);
    void *ctx;
    int depth; // (a struct that holds itself is deeper and deeper)
} LayoutEnv;

Layout layout_of(LayoutEnv *e, TypeId t);
// The offset of field `i` (in the order written) of struct `st`; UINT32_MAX when there is none.
uint32_t layout_offset(LayoutEnv *e, Sym *st, uint32_t i);

#endif
