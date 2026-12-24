// layout.c (v3): see layout.h.
#include "v3/sema/layout.h"

const MachineTarget target_x86_64_linux = {"x86_64-linux", 8, 8, 0};

#define MAX_DEPTH 64

static Layout scalar(uint32_t n)
{
    return (Layout){n, n};
}

// The fields of `st` as (alignment, size) in the order they sit in memory: largest alignment
// first, stable. Returns the struct's layout; offsets (by field index) go to `off` when given.
static Layout struct_layout(LayoutEnv *e, Sym *st, uint32_t *off, uint32_t noff)
{
    uint32_t n = e->nfields(e->ctx, st);
    Layout lay[64];
    uint8_t placed[64];
    if (n > 64)
    {
        return (Layout){0, 1};
    }
    uint32_t big = 1;
    for (uint32_t i = 0; i < n; i++)
    {
        lay[i] = layout_of(e, e->field_type(e->ctx, st, i));
        if (!lay[i].size)
        {
            return (Layout){0, 1};
        }
        placed[i] = 0;
        big = lay[i].align > big ? lay[i].align : big;
    }
    uint32_t at = 0;
    for (uint32_t a = big; a >= 1; a /= 2) // alignments are powers of two
    {
        for (uint32_t i = 0; i < n; i++)
        {
            if (!placed[i] && lay[i].align == a)
            {
                at = (at + a - 1) & ~(a - 1);
                if (off && i < noff)
                {
                    off[i] = at;
                }
                at += lay[i].size;
                placed[i] = 1;
            }
        }
    }
    return (Layout){(at + big - 1) & ~(big - 1), big};
}

Layout layout_of(LayoutEnv *e, TypeId t)
{
    const Types *ts = e->ts;
    switch (type_kind(ts, t))
    {
    case T_BOOL:
    case T_U8:
    case T_I8:
        return scalar(1);
    case T_U16:
    case T_I16:
        return scalar(2);
    case T_U32:
    case T_I32:
    case T_INT:
        return scalar(4);
    case T_U64:
    case T_I64:
    case T_ERROR:
        return scalar(8);
    case T_PTR:
        return scalar(e->target->ptr_size);
    case T_DYN:
    case T_DYN_MUT:
    case T_SLICE:
        return (Layout){2u * e->target->ptr_size, e->target->ptr_size}; // an address and a length
    case T_ARRAY:
    {
        Layout el = layout_of(e, type_ref(ts, t));
        return el.size ? (Layout){el.size * type_len(ts, t), el.align} : (Layout){0, 1};
    }
    case T_STRUCT:
    {
        if (e->depth >= MAX_DEPTH)
        {
            return (Layout){0, 1};
        }
        e->depth++;
        Layout l = struct_layout(e, type_symbol(ts, t), NULL, 0);
        e->depth--;
        return l;
    }
    default:
        return (Layout){0,
                        1}; // no value in memory: nothing, nil, an unsized integer, a function...
    }
}

uint32_t layout_offset(LayoutEnv *e, Sym *st, uint32_t i)
{
    uint32_t off[64];
    for (uint32_t k = 0; k < 64; k++)
    {
        off[k] = UINT32_MAX;
    }
    e->depth++;
    Layout l = struct_layout(e, st, off, 64);
    e->depth--;
    return l.size && i < 64 ? off[i] : UINT32_MAX;
}
