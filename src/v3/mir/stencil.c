// stencil.c (v3): copy-and-patch for x86-64. Every instruction of defs/mir.def has a stencil
// (stencils_v3.h, generated); the backend copies the bytes of each instruction's stencil one
// after the other and fills the holes: slot offsets, constants, branch targets. Nothing here
// names an instruction. A function's frame is its registers as 8-byte slots; `f` is in rdi.
#include "v3/mir/stencil.h"
#include "v3/mir/mir.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "v3/mir/stencils_v3.h"

struct MirCode
{
    uint8_t *mem;
    size_t size, mapped;
};

static int fits(uint8_t kind, uint64_t value)
{
    return value <= (kind == MIR_RK_ABS32 ? 0xffffffffull : 0x7fffffffull);
}

// An `I` slot is a signed 32-bit value in a field the CPU sign-extends (mirgen checks that
// every such stencil uses one): any int32 fits.
static int fits_signed(int64_t k)
{
    return k >= INT32_MIN && k <= INT32_MAX;
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

typedef struct
{
    size_t at; // the field
    int addend;
    uint32_t target; // an instruction index
} Jump;

size_t mir_stencil_emit(const MirFunc *f, uint8_t *out, size_t cap)
{
    size_t n = 0;
    uint32_t *at = malloc(((size_t)f->len + 1) * sizeof(uint32_t));
    Jump *jumps = malloc(((size_t)f->len + 1) * sizeof(Jump));
    uint32_t njumps = 0;
    size_t ok = 1;
    for (uint32_t pc = 0; pc <= f->len && ok; pc++)
    {
        const MirInst *i = pc < f->len ? &f->code[pc] : NULL;
        const MirStencil *s = i ? &mir_stencils[i->op] : &mir_stencil_ret;
        if (!s->code) // an instruction that needs its program (effects *_RT): no stencil yet
        {
            fprintf(stderr, "stencil: %s has no stencil\n", mir_info[i->op].name);
            ok = 0;
            break;
        }
        if (n + s->size > cap)
        {
            ok = 0;
            break;
        }
        at[pc] = (uint32_t)n;
        memcpy(out + n, s->code, s->size);
        for (uint32_t r = 0; r < s->nrelocs; r++)
        {
            const MirReloc *rel = &s->relocs[r];
            uint64_t v = 0;
            switch (rel->target)
            {
            case MIR_RT_D:
                v = (uint64_t)i->d * 8;
                break;
            case MIR_RT_A:
                v = (uint64_t)i->a * 8;
                break;
            case MIR_RT_B:
                v = (uint64_t)i->b * 8;
                break;
            case MIR_RT_K:
                v = (uint64_t)i->k & 0xffffffffull;
                break;
            case MIR_RT_KH:
                v = (uint64_t)i->k >> 32;
                break;
            case MIR_RT_CONTINUE:
                put32(out + n + rel->offset,
                      (uint32_t)(int32_t)((int64_t)s->size + rel->addend - (int64_t)rel->offset));
                continue;
            case MIR_RT_JUMP:
                jumps[njumps++] = (Jump){n + rel->offset, rel->addend, (uint32_t)i->k};
                continue;
            }
            // a signed immediate is written as its low 32 bits; the other values (slot offsets,
            // the halves of a 64-bit constant) must fit the field as unsigned
            int is_imm = rel->target == MIR_RT_K && mir_info[i->op].role[3] == MIR_ROLE_I;
            if (is_imm ? !fits_signed(i->k) : !fits(rel->kind, v))
            {
                fprintf(stderr, "stencil: a value of %s does not fit its hole\n",
                        mir_info[i->op].name);
                ok = 0;
                break;
            }
            put32(out + n + rel->offset, (uint32_t)v);
        }
        n += s->size;
    }
    for (uint32_t j = 0; j < njumps && ok; j++)
    {
        if (jumps[j].target > f->len)
        {
            ok = 0;
            break;
        }
        put32(out + jumps[j].at, (uint32_t)(int32_t)((int64_t)at[jumps[j].target] +
                                                     jumps[j].addend - (int64_t)jumps[j].at));
    }
    free(at);
    free(jumps);
    return ok ? n : 0;
}

MirCode *mir_stencil_compile(const MirFunc *f)
{
    // a generous bound: the largest stencil times the instructions
    size_t cap = ((size_t)f->len + 1) * 64;
    uint8_t *tmp = malloc(cap);
    size_t n = mir_stencil_emit(f, tmp, cap);
    if (!n)
    {
        free(tmp);
        return NULL;
    }
    MirCode *c = malloc(sizeof(*c));
    c->size = n;
    c->mapped = (n + 4095) & ~(size_t)4095;
    c->mem = mmap(NULL, c->mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (c->mem == MAP_FAILED)
    {
        free(tmp);
        free(c);
        return NULL;
    }
    memcpy(c->mem, tmp, n);
    free(tmp);
    if (mprotect(c->mem, c->mapped, PROT_READ | PROT_EXEC) != 0)
    {
        munmap(c->mem, c->mapped);
        free(c);
        return NULL;
    }
    return c;
}

int64_t mir_stencil_run(const MirCode *c, int64_t *regs)
{
    ((void (*)(int64_t *))(void *)c->mem)(regs);
    return regs[0];
}

size_t mir_stencil_size(const MirCode *c)
{
    return c->size;
}

void mir_stencil_free(MirCode *c)
{
    munmap(c->mem, c->mapped);
    free(c);
}
