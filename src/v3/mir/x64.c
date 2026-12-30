// x64.c (v3): the machine code of one function, for x86-64, written from its last instruction
// to its first. Where the values are is decided on the way (backward.h).
//
// The bytes of an instruction are written forward, apart, and then go in front of what there is:
// the code grows down from the end of its memory, and every place in it is told by how far it is
// from the end. So a jump down knows how far it goes when it is written. What is not known yet is a
// hole: a jump up, a call, and where the function returns, since only at its start is it known how
// big the frame is and which registers are to be given back.
//
// The frame, from who calls down: rdi is where it ENDS, and where that of whoever is called starts.
// Going down from rdi: the function's own memory, then the homes of its values. The first words of
// the frame are the values it is given that have no register to come in. The first five come in
// registers (`machine`), the result goes back in rax. A function moves rdi itself, and one that
// needs no frame does not.
//
// rax, rcx and rdx are for the work of one instruction. rbx, rbp and r12 to r15 are given back as
// they were, by the functions of the program and by those of C. A stop jumps over any number of
// functions, which give nothing back: so a function with a boundary gives back all of them, and
// after it takes none for good.
#include "v3/mir/x64.h"
#include "v3/mir/backward.h"

#include <stdlib.h>
#include <string.h>

enum
{
    RAX,
    RCX,
    RDX,
    RBX,
    RSP,
    RBP,
    RSI,
    RDI,
    R8,
    R9,
    R10,
    R11,
    R12,
    R13,
    R14,
    R15,
    NO_REG = -1,
};

static const BackMachine machine = {
    .free = {RSI, R8, R9, R10, R11},
    .saved = {RBX, RBP, R12, R13, R14, R15},
    .args = {RSI, R8, R9, R10, R11}, // (cut.c, cut_put, gives the same ones)
    .nfree = 5,
    .nsaved = 6,
    .nargs = 5,
};

enum // the conditions of a jump, as the encodings number them (^ 1: the opposite)
{
    IF_BELOW = 2,
    IF_ABOVE_EQUAL = 3,
    IF_EQUAL = 4,
    IF_NOT_EQUAL = 5,
    IF_BELOW_EQUAL = 6,
    IF_ABOVE = 7,
    IF_LESS = 12,
    IF_GREATER_EQUAL = 13,
    IF_LESS_EQUAL = 14,
    IF_GREATER = 15,
    ALWAYS = -1,
};

// ---- bytes --------------------------------------------------------------------------------------

enum
{
    INST_MAX = 384,  // no instruction becomes more bytes than this, with what is loaded after it
    CHUNK_MAX = 768, // ... and no piece of one is written that is longer
    BEFORE = 16,     // put() reads so much in front of a piece
};

typedef struct
{
    uint32_t at, to; // how far from the end the byte after the field is; the instruction
} Jump;

typedef struct
{
    uint32_t at, bytes; // where it starts, and the room that was left
    uint32_t to;        // whom it goes on in (NOWHERE: it returns; this function: from its start)
} Leaves;

// What is loaded on the way of a jump that is seldom taken: it goes where nobody passes by.
typedef struct
{
    uint32_t at, to; // as in Jump
    uint32_t pc, n;
    BackLoad load[REG_MOST];
} Aside;

struct X64
{
    uint8_t before[BEFORE], code[CHUNK_MAX]; // the piece being written, and
    size_t len;                              // how long it is
    uint8_t *all;
    size_t cap;
    uint32_t done; // bytes from the end of `all` that are written
    uint32_t *pos; // of each instruction somebody jumps to: how far from the end
    X64Call *calls;
    Jump *jumps;
    Leaves *leaves;
    Aside *aside;
    uint32_t naside, asides; // waiting; what there is room for
    int narrow;              // operations are of 32 bits, whatever they ask
    uint32_t ncalls, njumps, nleaves, insts;
    // of each end of the function, in the order they are met: the bytes it took the last time.
    // exact: it is made again, and that is the room each gets. tore: one took more than it got.
    uint32_t *need;
    int exact, tore;
    const MirFunc *f;
    const X64Program *p;
    uint32_t fn;
    int64_t memory; // of the function's own, rounded up
    uint32_t given; // values already given to the call below, when they go through memory
    BackMachine machine;
    Back b;
};

// A piece goes in front of what there is. (By sixteens from its end: what goes too far is written
// over.)
static void put(X64 *m)
{
    uint8_t *to = m->all + m->cap - m->done;
    const uint8_t *from = m->code + m->len;
    for (size_t n = 0; n < m->len; n += 16)
    {
        memcpy(to - n - 16, from - n - 16, 16);
    }
    m->done += (uint32_t)m->len;
    m->len = 0;
}

static _Noreturn void no_memory(void)
{
    fprintf(stderr, "modal3: no memory for the program's code\n");
    exit(70);
}

static void *renew(void *p, size_t n)
{
    free(p);
    p = malloc(n);
    if (!p)
    {
        no_memory();
    }
    return p;
}

static void byte(X64 *m, int b)
{
    m->code[m->len++] = (uint8_t)b;
}

static void put32(X64 *m, uint32_t v)
{
    memcpy(m->code + m->len, &v, 4);
    m->len += 4;
}

static void put64(X64 *m, uint64_t v)
{
    memcpy(m->code + m->len, &v, 8);
    m->len += 8;
}

// What an instruction works on besides its register: a register, or memory at
// base + (index << power) + disp.
typedef struct
{
    int8_t direct, base, index;
    uint8_t power;
    int32_t disp;
} Place;

static Place in_reg(int r)
{
    return (Place){.direct = (int8_t)r, .base = NO_REG, .index = NO_REG};
}

static Place at_reg(int r, int64_t disp)
{
    return (Place){.direct = NO_REG, .base = (int8_t)r, .index = NO_REG, .disp = (int32_t)disp};
}

enum // the shapes of an operation
{
    WIDE = 1,  // of 64 bits
    BYTES = 2, // its register, or its direct place, is one byte wide
    SHORT = 4, // of 16 bits
};

// op: one byte, or two (0x0f..). reg: a register, or the digit that completes the operation.
// (The bytes are written from `c`, a pointer of its own: through m, each one would be a read of
// where the last one ended.)
static void ins(X64 *m, int shape, int op, int reg, Place p)
{
    uint8_t *c = m->code + m->len;
    if (shape & SHORT)
    {
        *c++ = 0x66;
    }
    const int low = p.direct >= 0 ? p.direct : p.base >= 0 ? p.base : 0;
    const int rex = (shape & WIDE && !m->narrow ? 8 : 0) | (reg & 8 ? 4 : 0) |
                    (p.index >= 8 ? 2 : 0) | (low >= 8 ? 1 : 0);
    if (rex || (shape & BYTES && (reg >= RSP || p.direct >= RSP)))
    {
        *c++ = (uint8_t)(0x40 | rex);
    }
    if (op > 0xff)
    {
        *c++ = (uint8_t)(op >> 8);
    }
    *c++ = (uint8_t)op;
    const int r = (reg & 7) << 3;
    if (p.direct >= 0)
    {
        *c++ = (uint8_t)(0xc0 | r | (p.direct & 7));
    }
    else
    {
        // (with no base: disp alone, or with an index, and always whole)
        const int none = p.base >= 0 && !p.disp && (p.base & 7) != RBP;
        const int small = p.base >= 0 && p.disp >= -128 && p.disp < 128;
        const int mod = none || p.base < 0 ? 0 : small ? 0x40 : 0x80;
        const int base = p.base < 0 ? RBP : p.base & 7;
        if (p.base < 0 || p.index >= 0 || base == RSP)
        {
            *c++ = (uint8_t)(mod | r | 4);
            *c++ = (uint8_t)(p.power << 6 | (p.index < 0 ? 4 : p.index & 7) << 3 | base);
        }
        else
        {
            *c++ = (uint8_t)(mod | r | base);
        }
        if (!none)
        {
            memcpy(c, &p.disp, 4); // (there is room: INST_MAX)
            c += small ? 1 : 4;
        }
    }
    m->len = (size_t)(c - m->code);
}

enum
{
    OP_ADD = 0x03,
    OP_SUB = 0x2b,
    OP_AND = 0x23,
    OP_XOR = 0x33,
    OP_CMP = 0x3b,
    OP_CMP_TO = 0x39, // (the place first, then the register)
    OP_TEST = 0x85,
    OP_MOV = 0x8b,
    OP_MOV_TO = 0x89,
    OP_LEA = 0x8d,
    OP_IMUL = 0x0faf,
    ADD_K = 0, // the digits of an operation with a number
    AND_K = 4,
    SUB_K = 5,
    CMP_K = 7,
    SHL = 4, // ... and of a shift
    SHR = 5,
    SAR = 7,
    NEG = 3, // ... and of those with one operand
    MUL = 4,
    IMUL = 5,
    DIV = 6,
    IDIV = 7,
};

static void move(X64 *m, int to, int from)
{
    if (to != from)
    {
        ins(m, WIDE, OP_MOV, to, in_reg(from));
    }
}

static void with_number(X64 *m, int digit, Place p, int32_t k)
{
    const int small = k >= -128 && k < 128;
    ins(m, WIDE, small ? 0x83 : 0x81, digit, p);
    small ? byte(m, k) : put32(m, (uint32_t)k);
}

static void shift(X64 *m, int digit, int r, int by)
{
    if (by)
    {
        ins(m, WIDE, 0xc1, digit, in_reg(r));
        byte(m, by);
    }
}

static void number(X64 *m, int r, uint64_t v) // (it may change the flags)
{
    if (!v)
    {
        ins(m, 0, OP_XOR, r, in_reg(r));
    }
    else if (v <= UINT32_MAX) // (the high half becomes zero)
    {
        if (r >= R8)
        {
            byte(m, 0x41);
        }
        byte(m, 0xb8 | (r & 7));
        put32(m, (uint32_t)v);
    }
    else if (back_fits((int64_t)v))
    {
        ins(m, WIDE, 0xc7, 0, in_reg(r));
        put32(m, (uint32_t)v);
    }
    else
    {
        byte(m, r >= R8 ? 0x49 : 0x48);
        byte(m, 0xb8 | (r & 7));
        put64(m, v);
    }
}

static void push(X64 *m, int r)
{
    if (r >= R8)
    {
        byte(m, 0x41);
    }
    byte(m, 0x50 | (r & 7));
}

static void pop(X64 *m, int r)
{
    if (r >= R8)
    {
        byte(m, 0x41);
    }
    byte(m, 0x58 | (r & 7));
}

// ---- values -------------------------------------------------------------------------------------

static Place home(const X64 *m, uint32_t slot)
{
    return at_reg(RDI, -m->memory - 8 * (int64_t)slot - 8);
}

static const BackVal *val(X64 *m, int32_t v)
{
    BackVal *x = &m->b.val[v];
    if (x->kind == VAL_ASK)
    {
        back_kind(&m->b, (uint32_t)v);
    }
    return x;
}

static int is_var(X64 *m, int32_t v)
{
    return val(m, v)->kind == VAL_VAR;
}

static uint8_t reg_of(const X64 *m, int32_t v)
{
    return m->b.val[v].reg;
}

// Where the variable v is now.
static Place place(const X64 *m, int32_t v)
{
    const BackVal *x = &m->b.val[v];
    return x->reg != REG_NONE ? in_reg(x->reg) : home(m, x->slot);
}

static void value_to(X64 *m, int r, int32_t v)
{
    const BackVal *x = val(m, v);
    if (x->kind == VAL_NUMBER)
    {
        number(m, r, (uint64_t)x->k);
    }
    else if (x->kind == VAL_FRAME)
    {
        ins(m, WIDE, OP_LEA, r, at_reg(RDI, x->k - m->memory));
    }
    else if (x->reg != r)
    {
        ins(m, WIDE, OP_MOV, r, place(m, v));
    }
}

// The register v is in; not in one, it goes to `scratch`.
static int value_in(X64 *m, int scratch, int32_t v)
{
    if (is_var(m, v) && reg_of(m, v) != REG_NONE)
    {
        return reg_of(m, v);
    }
    value_to(m, scratch, v);
    return scratch;
}

// Where v is, when an instruction can work on it there; or `scratch`, where it goes.
static Place value_at(X64 *m, int scratch, int32_t v)
{
    if (is_var(m, v))
    {
        return place(m, v);
    }
    value_to(m, scratch, v);
    return in_reg(scratch);
}

static int number_of(X64 *m, int32_t v, int64_t *k)
{
    *k = val(m, v)->k;
    return val(m, v)->kind == VAL_NUMBER;
}

// Instruction pc reads v: from here up it has a register, if there is one for it.
static void need(X64 *m, int32_t v, uint32_t pc, int hint)
{
    if (is_var(m, v))
    {
        back_need(&m->b, (uint32_t)v, pc, hint == RAX ? REG_NONE : (uint8_t)hint);
    }
}

// Where instruction pc leaves v, and whether anybody reads it. Above pc, if it is the first to
// write it, its register is free.
static int target(X64 *m, uint32_t pc, int32_t v, int *read)
{
    Back *b = &m->b;
    BackVal *x = &b->val[v];
    *read = 1;
    if (v == 0)
    {
        if (!b->result)
        {
            back_keep(b, 0);
        }
        return RAX;
    }
    const uint8_t r = x->reg;
    if (b->plain && x->reads) // (who reads it may be above)
    {
        back_keep(b, (uint32_t)v);
    }
    if (r == REG_NONE)
    {
        *read = x->kept;
        return RAX;
    }
    if (x->first == pc + 1)
    {
        back_free(b, (uint32_t)v);
    }
    else
    {
        b->locked |= 1u << r;
    }
    return r;
}

static void to_home(X64 *m, int32_t v, int r)
{
    const BackVal *x = &m->b.val[v];
    if (x->kept)
    {
        ins(m, WIDE, OP_MOV_TO, r, home(m, x->slot));
    }
}

// ---- addresses ----------------------------------------------------------------------------------

// base + (index << power) + k. A part that is not there is NO_PART; the function's own memory, as a
// base, is OWN.
typedef struct
{
    int32_t base, index;
    uint32_t power;
    int64_t k;
} Sum;
enum
{
    NO_PART = -1,
    OWN = -2,
    LOOK = 24, // instructions looked at to know that a part is still what it was
};

static int still(const X64 *m, int32_t part, uint32_t from, uint32_t pc)
{
    if (!m->b.val[part].many)
    {
        return 1;
    }
    if (pc - from > LOOK)
    {
        return 0;
    }
    for (uint32_t n = from; n < pc; n++)
    {
        const MirInst *i = &m->f->code[n];
        if (i->d == part && mir_info[i->op].role[0] == MIR_ROLE_W)
        {
            return 0;
        }
    }
    return 1;
}

// The instruction that makes v, when whoever reads v at pc can do its work itself: v is in no
// register from here down, and what it is made of is as it was. (NULL: it cannot.)
static const MirInst *inside(X64 *m, int32_t v, uint32_t pc)
{
    const Back *b = &m->b;
    const BackVal *x = &b->val[v];
    if (x->kind != VAL_VAR || x->many || x->kept || x->reg != REG_NONE || x->def == NOWHERE ||
        b->plain || x->calls != b->at[pc].calls ||
        (b->in_loop != NOWHERE && x->def < b->loop[b->in_loop].top))
    {
        return NULL;
    }
    const MirInst *i = &m->f->code[x->def];
    if (i->op != MIR_add && i->op != MIR_addi && i->op != MIR_mul)
    {
        return NULL;
    }
    return still(m, i->a, x->def, pc) && (i->op == MIR_addi || still(m, i->b, x->def, pc)) ? i
                                                                                           : NULL;
}

// Is v a value times 2, 4 or 8?
static int scaled(X64 *m, int32_t v, uint32_t pc, Sum *s)
{
    const MirInst *i = is_var(m, v) ? inside(m, v, pc) : NULL;
    int64_t k;
    if (!i || i->op != MIR_mul)
    {
        return 0;
    }
    const int right = number_of(m, i->b, &k);
    if ((!right && !number_of(m, i->a, &k)) || (k != 2 && k != 4 && k != 8))
    {
        return 0;
    }
    s->index = right ? i->a : i->b, s->power = (uint32_t)__builtin_ctzll((uint64_t)k);
    return is_var(m, s->index);
}

static Sum sum_of(X64 *m, const MirInst *i, uint32_t pc, int32_t v, int64_t k, int index)
{
    Sum s = {.base = v, .index = NO_PART, .k = k};
    for (;; i = NULL)
    {
        int64_t n;
        if (!i)
        {
            const BackVal *x = val(m, s.base);
            if (x->kind != VAL_VAR)
            {
                s.k = (int64_t)((uint64_t)s.k + (uint64_t)x->k);
                s.base = x->kind == VAL_FRAME ? OWN : NO_PART;
                break;
            }
            i = inside(m, s.base, pc);
        }
        if (!i || (i->op == MIR_mul && (!index || s.index != NO_PART)))
        {
            break;
        }
        if (i->op == MIR_mul)
        {
            Sum of = s;
            if (scaled(m, s.base, pc, &of))
            {
                s = of, s.base = NO_PART;
            }
            break;
        }
        if (i->op == MIR_addi)
        {
            s.k = (int64_t)((uint64_t)s.k + (uint64_t)i->k), s.base = i->a;
        }
        else if (number_of(m, i->b, &n))
        {
            s.k = (int64_t)((uint64_t)s.k + (uint64_t)n), s.base = i->a;
        }
        else if (number_of(m, i->a, &n))
        {
            s.k = (int64_t)((uint64_t)s.k + (uint64_t)n), s.base = i->b;
        }
        else if (!index || s.index != NO_PART)
        {
            break;
        }
        else if (scaled(m, i->b, pc, &s))
        {
            s.base = i->a;
        }
        else if (scaled(m, i->a, pc, &s))
        {
            s.base = i->b;
        }
        else
        {
            const int other = is_var(m, i->b); // (one of them is a variable: the sum is one)
            s.index = other ? i->b : i->a, s.base = other ? i->a : i->b;
        }
    }
    while (s.index != NO_PART)
    {
        const MirInst *of = inside(m, s.index, pc);
        if (!of || of->op != MIR_addi)
        {
            break;
        }
        s.k = (int64_t)((uint64_t)s.k + ((uint64_t)of->k << s.power)), s.index = of->a;
    }
    return s;
}

static void need_sum(X64 *m, const Sum *s, uint32_t pc)
{
    if (s->base >= 0)
    {
        need(m, s->base, pc, REG_NONE);
    }
    if (s->index >= 0)
    {
        need(m, s->index, pc, REG_NONE);
    }
}

// The memory there. It may take rcx and `scratch`.
static Place memory(X64 *m, const Sum *s, int scratch)
{
    Place p = {.direct = NO_REG, .base = NO_REG, .index = NO_REG, .power = (uint8_t)s->power};
    const int64_t k = s->base == OWN ? s->k - m->memory : s->k;
    if (s->index >= 0)
    {
        p.index = (int8_t)value_in(m, RCX, s->index);
        scratch = p.index == RAX ? RCX : scratch; // (see left_in_rax)
    }
    if (back_fits(k) && s->base == NO_PART)
    {
        p.disp = (int32_t)k;
        return p;
    }
    if (back_fits(k) && s->base != NO_PART)
    {
        p.base = (int8_t)(s->base == OWN ? RDI : value_in(m, scratch, s->base));
        p.disp = (int32_t)k;
        return p;
    }
    number(m, scratch, (uint64_t)k);
    p.base = (int8_t)scratch;
    if (s->base != NO_PART)
    {
        ins(m, WIDE, OP_ADD, scratch, s->base == OWN ? in_reg(RDI) : place(m, s->base));
    }
    return p;
}

// ---- arithmetic ---------------------------------------------------------------------------------

static void add_number(X64 *m, int d, int32_t v, int64_t k)
{
    if (is_var(m, v) && reg_of(m, v) != REG_NONE && reg_of(m, v) != d && back_fits(k) && k)
    {
        ins(m, WIDE, OP_LEA, d, at_reg(reg_of(m, v), k));
        return;
    }
    value_to(m, d, v);
    if (back_fits(k))
    {
        if (k)
        {
            with_number(m, ADD_K, in_reg(d), (int32_t)k);
        }
        return;
    }
    number(m, RCX, (uint64_t)k);
    ins(m, WIDE, OP_ADD, d, in_reg(RCX));
}

// d = a op b, when a op b is b op a.
static void either_way(X64 *m, int op, int d, int32_t a, int32_t b)
{
    if (!is_var(m, a) ||
        (is_var(m, b) && reg_of(m, a) == REG_NONE)) // (what is in a register first)
    {
        const int32_t t = a;
        a = b, b = t;
    }
    if (is_var(m, b) && reg_of(m, b) == d)
    {
        ins(m, WIDE, op, d, value_at(m, RCX, a));
        return;
    }
    const Place y = value_at(m, RCX, b);
    if (op == OP_ADD && y.direct >= 0 && is_var(m, a) && reg_of(m, a) != REG_NONE &&
        reg_of(m, a) != d)
    {
        ins(m, WIDE, OP_LEA, d,
            (Place){.direct = NO_REG, .base = (int8_t)reg_of(m, a), .index = y.direct});
        return;
    }
    value_to(m, d, a);
    ins(m, WIDE, op, d, y);
}

// d = the sum: as an address when it has more parts than an addition.
static void sum(X64 *m, const Sum *s, int d)
{
    if (s->index < 0 && s->base >= 0)
    {
        add_number(m, d, s->base, s->k);
    }
    else if (s->index >= 0 && s->base >= 0 && !s->power && !s->k)
    {
        either_way(m, OP_ADD, d, s->base, s->index);
    }
    else
    {
        ins(m, WIDE, OP_LEA, d, memory(m, s, RAX));
    }
}

static void difference(X64 *m, const MirInst *i, int d)
{
    int64_t k;
    if (number_of(m, i->b, &k))
    {
        add_number(m, d, i->a, (int64_t)(0 - (uint64_t)k));
        return;
    }
    if (is_var(m, i->b) && reg_of(m, i->b) == d) // (d is where b is)
    {
        ins(m, WIDE, 0xf7, NEG, in_reg(d));
        if (number_of(m, i->a, &k) && back_fits(k))
        {
            with_number(m, ADD_K, in_reg(d), (int32_t)k);
            return;
        }
        // (a and b the same: a was changed with it, and the difference is zero)
        i->a == i->b ? number(m, d, 0) : ins(m, WIDE, OP_ADD, d, value_at(m, RCX, i->a));
        return;
    }
    const Place y = value_at(m, RCX, i->b);
    value_to(m, d, i->a);
    ins(m, WIDE, OP_SUB, d, y);
}

static int power_of_two(uint64_t k) // (-1: it is not one)
{
    return k && !(k & (k - 1)) ? __builtin_ctzll(k) : -1;
}

static void product(X64 *m, const MirInst *i, int d)
{
    int64_t k;
    const int right = number_of(m, i->b, &k);
    if (!right && !number_of(m, i->a, &k))
    {
        either_way(m, OP_IMUL, d, i->a, i->b);
        return;
    }
    const int32_t v = right ? i->a : i->b;
    const int power = power_of_two((uint64_t)k);
    if (!k)
    {
        number(m, d, 0);
    }
    else if (power >= 0)
    {
        value_to(m, d, v);
        shift(m, SHL, d, power);
    }
    else if (k == 3 || k == 5 || k == 9)
    {
        const int8_t r = (int8_t)value_in(m, RAX, v);
        ins(m, WIDE, OP_LEA, d,
            (Place){.direct = NO_REG,
                    .base = r,
                    .index = r,
                    .power = (uint8_t)(k == 3   ? 1
                                       : k == 5 ? 2
                                                : 3)});
    }
    else if (back_fits(k))
    {
        const int small = k >= -128 && k < 128;
        ins(m, WIDE, small ? 0x6b : 0x69, d, value_at(m, RAX, v));
        small ? byte(m, (int)k) : put32(m, (uint32_t)k);
    }
    else
    {
        number(m, RCX, (uint64_t)k);
        value_to(m, d, v);
        ins(m, WIDE, OP_IMUL, d, in_reg(RCX));
    }
}

// A division by a number is a product by its inverse (Granlund and Montgomery, 1994): the high half
// of n times `by`, moved right. When 64 bits do not hold the inverse, n is added once more.
typedef struct
{
    uint64_t by;
    int right, add;
} Inverse;

// top: 64 + top is where the division that finds it starts.
static Inverse inverse(uint64_t k, int top)
{
    __extension__ typedef unsigned __int128 Wide;
    const Wide all = (Wide)1 << (64 + top);
    uint64_t by = (uint64_t)(all / k), rest = (uint64_t)(all % k);
    const int log = 63 - __builtin_clzll(k);
    if (k - rest < (uint64_t)1 << log)
    {
        return (Inverse){by + 1, top, 0};
    }
    const uint64_t twice = rest + rest;
    by = by + by + (twice >= k || twice < rest);
    return (Inverse){by + 1, log, 1};
}

static void quotient(X64 *m, const MirInst *i, int d)
{
    int64_t k;
    if (number_of(m, i->b, &k))
    {
        const int power = power_of_two((uint64_t)k);
        if (!k)
        {
            number(m, d, 0);
            return;
        }
        if (power >= 0)
        {
            value_to(m, d, i->a);
            shift(m, SHR, d, power);
            return;
        }
        const Inverse x = inverse((uint64_t)k, 63 - __builtin_clzll((uint64_t)k));
        const Place n = value_at(m, RCX, i->a);
        number(m, RAX, x.by);
        ins(m, WIDE, 0xf7, MUL, n); // rdx:rax = rax * n
        if (x.add)                  // ((n - high) / 2 + high: their sum may need 65 bits)
        {
            ins(m, WIDE, OP_MOV, RAX, n);
            ins(m, WIDE, OP_SUB, RAX, in_reg(RDX));
            shift(m, SHR, RAX, 1);
            ins(m, WIDE, OP_ADD, RAX, in_reg(RDX));
        }
        shift(m, SHR, x.add ? RAX : RDX, x.right);
        move(m, d, x.add ? RAX : RDX);
        return;
    }
    const int by = value_in(m, RCX, i->b);
    number(m, RAX, 0);
    ins(m, WIDE, OP_TEST, by, in_reg(by));
    byte(m, 0x70 | IF_EQUAL); // over the division: by zero it gives zero
    const size_t over = m->len;
    byte(m, 0);
    value_to(m, RAX, i->a);
    number(m, RDX, 0);
    ins(m, WIDE, 0xf7, DIV, in_reg(by));
    m->code[over] = (uint8_t)(m->len - over - 1);
    move(m, d, RAX);
}

// What a divisor becomes before the loop that divides by it (mir.def).
static void prepared(X64 *m, const MirInst *i, int d)
{
    value_to(m, RCX, i->a);
    with_number(m, CMP_K, in_reg(RCX), 1);
    ins(m, WIDE, 0x83, 2, in_reg(RCX)), byte(m, 0); // adc rcx, 0: zero is as one
    if (i->k == 2)
    {
        number(m, RDX, 0);
        ins(m, WIDE, 0xc7, 0, in_reg(RAX)), put32(m, UINT32_MAX);
        ins(m, WIDE, 0xf7, DIV, in_reg(RCX));
        move(m, d, RAX);
        return;
    }
    ins(m, WIDE, OP_LEA, RDX, at_reg(RCX, -1));
    number(m, RAX, i->k == 0);
    ins(m, WIDE, OP_TEST, RDX, in_reg(RDX));
    byte(m, 0x70 | IF_EQUAL); // (by one: that is it)
    const size_t over = m->len;
    byte(m, 0);
    if (i->k == 1)
    {
        ins(m, WIDE, 0x0fbd, RAX, in_reg(RDX)); // bsr
        shift(m, SHL, RAX, 8);
        ins(m, WIDE, 0x83, 1, in_reg(RAX)), byte(m, 1); // or rax, 1
    }
    else
    {
        move(m, RAX, RCX);
        ins(m, WIDE, 0x0fbd, RCX, in_reg(RDX));
        number(m, RDX, 2);
        ins(m, WIDE, 0xd3, SHL, in_reg(RDX));
        ins(m, WIDE, OP_SUB, RDX, in_reg(RAX));
        move(m, RCX, RAX);
        number(m, RAX, 0);
        ins(m, WIDE, 0xf7, DIV, in_reg(RCX));
        with_number(m, ADD_K, in_reg(RAX), 1);
    }
    m->code[over] = (uint8_t)(m->len - over - 1);
    move(m, d, RAX);
}

// Of values with a sign, by a number. 0: not made here.
static int signed_quotient(X64 *m, const MirInst *i, int d)
{
    int64_t k;
    if (!number_of(m, i->b, &k) || k == INT64_MIN)
    {
        return 0;
    }
    const uint64_t size = (uint64_t)(k < 0 ? -k : k);
    const int power = power_of_two(size);
    if (!k)
    {
        number(m, d, 0);
        return 1;
    }
    if (power >= 0)
    {
        value_to(m, RAX, i->a);
        if (power) // (toward zero: what is below zero gets size - 1 first)
        {
            move(m, RDX, RAX);
            shift(m, SAR, RDX, 63);
            shift(m, SHR, RDX, 64 - power);
            ins(m, WIDE, OP_ADD, RAX, in_reg(RDX));
            shift(m, SAR, RAX, power);
        }
    }
    else
    {
        const Inverse x = inverse(size, 62 - __builtin_clzll(size));
        const Place n = value_at(m, RCX, i->a);
        number(m, RAX, x.by);
        ins(m, WIDE, 0xf7, IMUL, n);
        if (x.add)
        {
            ins(m, WIDE, OP_ADD, RDX, n);
        }
        shift(m, SAR, RDX, x.right);
        move(m, RAX, RDX);
        shift(m, SHR, RAX, 63);
        ins(m, WIDE, OP_ADD, RAX, in_reg(RDX));
    }
    if (k < 0)
    {
        ins(m, WIDE, 0xf7, NEG, in_reg(RAX));
    }
    move(m, d, RAX);
    return 1;
}

// Of values with a sign, by one that is not a number: by zero it gives zero, and by -1 the opposite
// (the processor stops at the least of all by -1).
static void signed_by(X64 *m, const MirInst *i, int d)
{
    value_to(m, RCX, i->b);
    value_to(m, RAX, i->a);
    ins(m, WIDE, OP_LEA, RDX, at_reg(RCX, 1));
    with_number(m, CMP_K, in_reg(RDX), 1);
    byte(m, 0x70 | IF_ABOVE);
    const size_t other = m->len;
    byte(m, 0);
    ins(m, WIDE, 0xf7, NEG, in_reg(RAX));
    ins(m, WIDE, OP_AND, RAX, in_reg(RCX));
    byte(m, 0xeb);
    const size_t over = m->len;
    byte(m, 0);
    m->code[other] = (uint8_t)(m->len - other - 1);
    byte(m, 0x48), byte(m, 0x99); // cqo
    ins(m, WIDE, 0xf7, IDIV, in_reg(RCX));
    m->code[over] = (uint8_t)(m->len - over - 1);
    move(m, d, RAX);
}

static void widened(X64 *m, const MirInst *i, int d)
{
    const int sign = i->op == MIR_sext, bits = (int)i->k;
    if (bits == 8 || bits == 16 || bits == 32)
    {
        const Place a = value_at(m, RAX, i->a);
        const int op = bits == 8 ? 0x0fb6 : bits == 16 ? 0x0fb7 : OP_MOV;
        const int signs = bits == 32 ? 0x63 : op | 8;
        ins(m, (sign ? WIDE : 0) | (bits == 8 ? BYTES : 0), sign ? signs : op, d, a);
        return;
    }
    value_to(m, d, i->a);
    shift(m, SHL, d, 64 - bits);
    shift(m, sign ? SAR : SHR, d, 64 - bits);
}

// Compares, and returns the condition that is the instruction's value.
static int compared(X64 *m, const MirInst *i)
{
    static const uint8_t conditions[MIR__COUNT] = {
        [MIR_eq] = IF_EQUAL,     [MIR_ne] = IF_NOT_EQUAL,       [MIR_lts] = IF_LESS,
        [MIR_ltu] = IF_BELOW,    [MIR_les] = IF_LESS_EQUAL,     [MIR_leu] = IF_BELOW_EQUAL,
        [MIR_not] = IF_EQUAL,    [MIR_br_geu] = IF_ABOVE_EQUAL, [MIR_br_if] = IF_NOT_EQUAL,
        [MIR_br_ifz] = IF_EQUAL,
    };
    int condition = conditions[i->op];
    int32_t a = i->a, b = i->b;
    int64_t k = 0;
    const int one = mir_info[i->op].role[2] != MIR_ROLE_R; // (with zero)
    if (!one && number_of(m, a, &k) && !number_of(m, b, &k))
    {
        a = i->b, b = i->a;
        // below and above, less and greater: with the sides changed (equal is the same)
        condition ^= condition == IF_EQUAL || condition == IF_NOT_EQUAL ? 0
                     : condition < IF_LESS                              ? IF_BELOW ^ IF_ABOVE
                                                                        : IF_LESS ^ IF_GREATER;
    }
    if (one || (number_of(m, b, &k) && back_fits(k)))
    {
        const Place x = value_at(m, RAX, a);
        k = one ? 0 : k;
        if (!k && x.direct >= 0)
        {
            ins(m, WIDE, OP_TEST, x.direct, x);
        }
        else
        {
            with_number(m, CMP_K, x, (int32_t)k);
        }
        return condition;
    }
    if (is_var(m, a) && is_var(m, b) && reg_of(m, a) != REG_NONE)
    {
        ins(m, WIDE, OP_CMP, reg_of(m, a), place(m, b));
        return condition;
    }
    const int y = value_in(m, RCX, b);
    ins(m, WIDE, OP_CMP_TO, y, value_at(m, RAX, a));
    return condition;
}

// ---- jumps --------------------------------------------------------------------------------------

// The last thing of the piece being written: to instruction `to`, from pc.
static void jump(X64 *m, int condition, uint32_t to, uint32_t pc)
{
    if (to > pc)
    {
        const int64_t by = (int64_t)m->done - m->pos[to];
        if (by < 128)
        {
            byte(m, condition == ALWAYS ? 0xeb : 0x70 | condition);
            byte(m, (int)by);
            return;
        }
    }
    if (condition == ALWAYS)
    {
        byte(m, 0xe9);
    }
    else
    {
        byte(m, 0x0f), byte(m, 0x80 | condition);
    }
    if (to > pc)
    {
        put32(m, m->done - m->pos[to]);
        return;
    }
    m->jumps[m->njumps++] = (Jump){m->done, to};
    put32(m, 0);
}

static void load(X64 *m, const BackLoad *l)
{
    ins(m, WIDE, OP_MOV, l->reg, home(m, m->b.val[l->val].slot));
}

// Nobody goes on to the place being written: those that wait go here.
static void put_asides(X64 *m)
{
    for (uint32_t k = 0; k < m->naside; k++)
    {
        const Aside *x = &m->aside[k];
        for (uint32_t n = 0; n < x->n; n++)
        {
            load(m, &x->load[n]);
        }
        jump(m, ALWAYS, x->to, x->pc);
        put(m);
        const uint32_t by = x->at - m->done;
        memcpy(m->all + m->cap - x->at - 4, &by, 4);
    }
    m->naside = 0;
}

// The same as jump(), and what must be in a register there is loaded on the way.
static void go(X64 *m, int condition, uint32_t to, uint32_t pc)
{
    BackLoad on_way[REG_MOST];
    const uint32_t n = back_edge(&m->b, pc, to, on_way);
    if (n && condition != ALWAYS && to > pc && pc > m->b.jump_at)
    {
        if (m->naside == m->asides)
        {
            m->asides = 2 * m->asides + 8;
            m->aside = realloc(m->aside, m->asides * sizeof(Aside));
            if (!m->aside)
            {
                no_memory();
            }
        }
        byte(m, 0x0f), byte(m, 0x80 | condition);
        put32(m, 0);
        Aside *x = &m->aside[m->naside++];
        *x = (Aside){.at = m->done, .to = to, .pc = pc, .n = n};
        memcpy(x->load, on_way, n * sizeof(BackLoad));
        return;
    }
    size_t over = 0;
    if (n && condition != ALWAYS)
    {
        byte(m, 0x70 | (condition ^ 1));
        over = m->len;
        byte(m, 0);
    }
    for (uint32_t k = 0; k < n; k++)
    {
        load(m, &on_way[k]);
    }
    jump(m, n ? ALWAYS : condition, to, pc);
    if (over)
    {
        m->code[over] = (uint8_t)(m->len - over - 1);
    }
}

static void loads(X64 *m)
{
    for (uint32_t k = 0; k < m->b.nload; k++)
    {
        load(m, &m->b.load[k]);
    }
    m->b.nload = 0;
    put(m);
}

// Does the instruction before pc leave the function's result in rax?
static int result_before(const X64 *m, uint32_t pc)
{
    const MirInst *i = pc ? &m->f->code[pc - 1] : NULL;
    return i && mir_info[i->op].role[0] == MIR_ROLE_W && i->d == 0;
}

// Room for the end of the function, or for its going on in function `to` (filled by left()).
static void leave(X64 *m, uint32_t to)
{
    const uint32_t past =
        to != NOWHERE && m->f->nargs > machine.nargs ? m->f->nargs - machine.nargs : 0;
    const uint32_t bytes =
        m->exact ? m->need[m->nleaves] : 7 + 2 * m->b.budget + 14 * past + (to == NOWHERE ? 1 : 5);
    m->done += bytes;
    m->leaves[m->nleaves++] = (Leaves){m->done, bytes, to};
}

// ---- memory -------------------------------------------------------------------------------------

static void loaded(X64 *m, const MirInst *i, const Sum *from, int d)
{
    static const struct
    {
        uint8_t shape;
        uint16_t op;
    } how[MIR__COUNT] = {
        [MIR_load] = {WIDE, OP_MOV}, [MIR_ld8u] = {0, 0x0fb6},     [MIR_ld8s] = {WIDE, 0x0fbe},
        [MIR_ld16u] = {0, 0x0fb7},   [MIR_ld16s] = {WIDE, 0x0fbf}, [MIR_ld32u] = {0, OP_MOV},
        [MIR_ld32s] = {WIDE, 0x63},
    };
    ins(m, how[i->op].shape, how[i->op].op, d, memory(m, from, RAX));
}

static void stored(X64 *m, const MirInst *i, const Sum *at)
{
    const int bytes = i->op == MIR_st8 ? 1 : i->op == MIR_st16 ? 2 : i->op == MIR_st32 ? 4 : 8;
    const int shape = bytes == 1 ? BYTES : bytes == 2 ? SHORT : bytes == 8 ? WIDE : 0;
    const Place to = memory(m, at, RAX);
    int64_t k;
    if (number_of(m, i->b, &k) && (bytes < 8 || back_fits(k)))
    {
        ins(m, shape & ~BYTES, bytes == 1 ? 0xc6 : 0xc7, 0, to);
        for (int n = 0; n < (bytes == 8 ? 4 : bytes); n++)
        {
            byte(m, (int)(k >> 8 * n));
        }
        return;
    }
    ins(m, shape, bytes == 1 ? 0x88 : OP_MOV_TO, value_in(m, RDX, i->b), to);
}

// A copy, or zeros, of up to COPY_SMALL bytes, 8 at a time.
static void copied(X64 *m, const MirInst *i, const Sum *a, const Sum *b)
{
    const int zero = i->op == MIR_zero;
    Place to = memory(m, a, RAX), from = to;
    if (!zero)
    {
        from = memory(m, b, RCX);
    }
    else
    {
        number(m, RDX, 0);
    }
    for (uint32_t n = (uint32_t)i->k, at = 0, w; at < n;
         at += w, to.disp += (int32_t)w, from.disp += (int32_t)w)
    {
        w = n - at >= 8 ? 8 : n - at >= 4 ? 4 : n - at >= 2 ? 2 : 1;
        const int shape = w == 8 ? WIDE : w == 2 ? SHORT : 0;
        if (!zero)
        {
            ins(m, w == 8 ? WIDE : 0, w >= 4 ? OP_MOV : w == 2 ? 0x0fb7 : 0x0fb6, RDX, from);
        }
        ins(m, shape, w == 1 ? 0x88 : OP_MOV_TO, RDX, to);
    }
}

// ---- what is outside the function ---------------------------------------------------------------

static void poison(X64 *m, int all)
{
    if (!m->p->poison)
    {
        return;
    }
    for (uint32_t r = 0; r < machine.nfree; r++)
    {
        number(m, machine.free[r], 0x5a5a5a5a5a5a5a5aull + r);
    }
    for (uint32_t r = 0; all && r < machine.nsaved; r++)
    {
        number(m, machine.saved[r], 0x6b6b6b6b6b6b6b6bull + r);
    }
}

// Who is called at pc, and gives back the registers `saved` or (all) none: what is alive after it
// and was in one of the others is loaded after it. `but`: what the call itself writes (0: nothing).
static void clobbered(X64 *m, uint32_t pc, int all, uint32_t but)
{
    Back *b = &m->b;
    for (uint32_t n = 0; n < machine.nfree + (all ? machine.nsaved : 0); n++)
    {
        const uint32_t r = n < machine.nfree ? machine.free[n] : machine.saved[n - machine.nfree];
        const uint32_t v = b->has[r];
        if (v != NOWHERE && (!but || v != but))
        {
            b->lost |= !b->val[v].kept && b->val[v].last_def > pc;
            back_leave(b, r);
        }
    }
}

// A field of the piece being written that is filled when everything has its place. Until the piece
// is whole (holes_known), `at` is where the field is in it.
static void hole(X64 *m, uint32_t whom)
{
    m->calls[m->ncalls++] = (X64Call){(uint32_t)m->len, whom};
    put32(m, 0);
}

static void holes_known(X64 *m, uint32_t from)
{
    for (uint32_t k = from; k < m->ncalls; k++)
    {
        m->calls[k].at = m->done + (uint32_t)m->len - m->calls[k].at;
    }
}

static void help_call(X64 *m, int op)
{
    byte(m, 0xe8);
    hole(m, X64_HELP | (uint32_t)op);
}

// What a function does when the stack is full.
static void stack_full(X64 *m, uint32_t k)
{
    const uint32_t from = m->ncalls;
    byte(m, 0xb8 | RCX);
    put32(m, k);
    help_call(m, MIR_stack);
    holes_known(m, from);
}

// What the function does not do itself: a in rsi, b in rdx, k in rcx, and rdi as it is, where the
// frame ends; what it gives is in rax. pairs: in the place of b, when it is not negative.
static void help(X64 *m, const MirInst *i, int64_t pairs)
{
    const MirInfo *info = &mir_info[i->op];
    if (pairs >= 0)
    {
        number(m, RDX, (uint64_t)pairs);
    }
    else if (info->role[2] == MIR_ROLE_R)
    {
        value_to(m, RDX, i->b);
    }
    if (info->role[1] == MIR_ROLE_R)
    {
        value_to(m, RSI, i->a);
    }
    if (mir_is_sink(i->op)) // (k is a function: where it is)
    {
        byte(m, 0x48), byte(m, OP_LEA), byte(m, RCX << 3 | 5); // lea rcx, [rip + it]
        hole(m, (uint32_t)i->k);
    }
    else if (info->role[3] != MIR_ROLE_N)
    {
        number(m, RCX, (uint64_t)i->k);
    }
    help_call(m, i->op);
}

static void open_call(X64 *m, size_t *at)
{
    byte(m, 0xe8); // (rel32: filled when every function has its place)
    *at = m->len;
    put32(m, 0);
}

typedef struct
{
    uint8_t to, from;
} Move;

// All at once: `from` is read before anybody writes it. (It may take rax.)
static void moves(X64 *m, Move *of, uint32_t n)
{
    uint32_t some = 0;
    for (uint32_t k = 0; k < n; k++) // (most are where they are to be)
    {
        of[some] = of[k], some += of[k].from != of[k].to;
    }
    uint32_t wanted = 0;
    for (uint32_t k = n = some; k-- > 0;)
    {
        wanted |= 1u << of[k].from;
    }
    while (n > 1 && n < REG_MOST && !(wanted >> of[n - 1].to & 1))
    {
        n--;
        move(m, of[n].to, of[n].from);
    }
    while (n)
    {
        uint32_t k = 0, reads = 0;
        for (; k < n; k++)
        {
            reads = 0;
            for (uint32_t o = 0; o < n; o++)
            {
                reads |= o != k && of[o].from == of[k].to;
            }
            if (!reads)
            {
                break;
            }
        }
        if (k == n) // (each waits for another: they are circles)
        {
            const uint8_t out = of[0].from;
            move(m, RAX, out);
            for (uint32_t o = 0; o < n; o++)
            {
                of[o].from = of[o].from == out ? RAX : of[o].from;
            }
            continue;
        }
        move(m, of[k].to, of[k].from);
        of[k] = of[--n];
    }
}

// The values given to the call at pc: those that come right before it are taken here (how many
// instructions they are); the others go through memory.
typedef struct
{
    int32_t val[REG_MOST];
    uint32_t n, taken, back; // n: all of them; taken: those that are here
} Given;

static void given(X64 *m, uint32_t pc, Given *g)
{
    const Back *b = &m->b;
    g->n = b->at[pc].args, g->taken = g->back = 0;
    for (uint32_t at = pc; at > 0 && g->taken < g->n && !back_label(b, at); at--)
    {
        const MirInst *i = &m->f->code[at - 1];
        if (i->op != MIR_arg)
        {
            if (mir_info[i->op].role[0] != MIR_ROLE_W || i->d == 0 || is_var(m, i->d))
            {
                break;
            }
            continue; // (nothing is written for it)
        }
        const uint32_t k = g->n - g->taken++;
        if (k <= machine.nargs)
        {
            g->val[k - 1] = i->a;
        }
        g->back = pc - at + 1;
    }
}

static void need_given(X64 *m, const Given *g, uint32_t pc)
{
    for (uint32_t k = g->n - g->taken; k < g->n && k < machine.nargs; k++)
    {
        need(m, g->val[k], pc, machine.args[k]);
    }
}

static void give(X64 *m, const Given *g)
{
    Move of[REG_MOST];
    uint32_t n = 0;
    const uint32_t most = g->n < machine.nargs ? g->n : machine.nargs;
    for (uint32_t k = g->n - g->taken; k < most; k++)
    {
        const uint8_t r = is_var(m, g->val[k]) ? reg_of(m, g->val[k]) : REG_NONE;
        if (r != REG_NONE)
        {
            of[n++] = (Move){machine.args[k], r};
        }
    }
    moves(m, of, n);
    for (uint32_t k = 0; k < most; k++)
    {
        if (k < g->n - g->taken)
        {
            ins(m, WIDE, OP_MOV, machine.args[k], at_reg(RDI, 8 * (int64_t)k + 8));
        }
        else if (!is_var(m, g->val[k]) || reg_of(m, g->val[k]) == REG_NONE)
        {
            value_to(m, machine.args[k], g->val[k]);
        }
    }
}

// The boundary of `n, e := f()`: what must come back is pushed, and `resume` is where a stop comes
// back to, with its kind in rdx (cut.c, cut_resume; house.c). (rdx has the address of the kind when
// it starts.)
static void guarded_call(X64 *m, const MirInst *i, const Given *g, size_t *at)
{
    const Place boundary = at_reg(RAX, m->p->boundary), keep = at_reg(RAX, m->p->keep);
    value_to(m, RDX, i->a);
    push(m, RDI);
    push(m, RDX); // where the kind is to be written
    number(m, RAX, (uint64_t)(uintptr_t)m->p->run);
    ins(m, 0, 0xff, 6, keep);                              // push
    ins(m, 0, 0xff, 6, boundary);                          // push
    byte(m, 0x48), byte(m, OP_LEA), byte(m, RDX << 3 | 5); // lea rdx, [rip + resume]
    const size_t resume = m->len;
    put32(m, 0);
    push(m, RDX);
    if (i->op == MIR_callf)
    {
        value_to(m, RCX, i->b);
    }
    else
    {
        number(m, RCX, 0);
    }
    ins(m, WIDE, OP_MOV_TO, RCX, keep);
    ins(m, WIDE, OP_MOV_TO, RSP, boundary);
    give(m, g);
    open_call(m, at);
    with_number(m, ADD_K, in_reg(RSP), 8);
    byte(m, 0xeb);
    const size_t over = m->len;
    byte(m, 0);
    const uint32_t back = (uint32_t)(m->len - resume - 4);
    memcpy(m->code + resume, &back, 4);
    ins(m, WIDE, OP_MOV, RCX, at_reg(RSP, 16));
    ins(m, WIDE, OP_MOV_TO, RDX, at_reg(RCX, 0));
    number(m, RAX, 0);
    m->code[over] = (uint8_t)(m->len - over - 1);
    number(m, RDX, (uint64_t)(uintptr_t)m->p->run);
    ins(m, 0, 0x8f, 0, at_reg(RDX, m->p->boundary)); // pop
    ins(m, 0, 0x8f, 0, at_reg(RDX, m->p->keep));     // pop
    pop(m, RCX);
    pop(m, RDI);
}

static void given_in_memory(X64 *m, const MirInst *i, uint32_t k)
{
    const Place to = at_reg(RDI, 8 * (int64_t)k);
    int64_t n;
    if (number_of(m, i->a, &n) && back_fits(n))
    {
        ins(m, WIDE, 0xc7, 0, to);
        put32(m, (uint32_t)n);
        return;
    }
    ins(m, WIDE, OP_MOV_TO, value_in(m, RAX, i->a), to);
}

// The call at pc, and the values it is given. What it writes is `d`'s.
static uint32_t called(X64 *m, uint32_t pc)
{
    Back *b = &m->b;
    const MirInst *i = &m->f->code[pc];
    Given g;
    given(m, pc, &g);
    int read = 0;
    size_t field = 0;
    if (b->at[pc].tail)
    {
        need_given(m, &g, pc);
        b->nload = 0; // (it never comes back)
        put_asides(m);
        leave(m, (uint32_t)i->k);
        give(m, &g);
        put(m);
    }
    else
    {
        const int d = target(m, pc, i->d, &read), guard = i->op != MIR_call;
        clobbered(m, pc, guard, (uint32_t)i->d);
        if (guard)
        {
            need(m, i->a, pc, REG_NONE);
            if (i->op == MIR_callf)
            {
                need(m, i->b, pc, REG_NONE);
            }
        }
        need_given(m, &g, pc);
        loads(m);
        if (guard)
        {
            guarded_call(m, i, &g, &field);
        }
        else
        {
            give(m, &g);
            open_call(m, &field);
        }
        poison(m, guard);
        if (read)
        {
            move(m, d, RAX);
            to_home(m, i->d, d);
        }
        m->calls[m->ncalls++] = (X64Call){m->done + (uint32_t)(m->len - field), (uint32_t)i->k};
        put(m);
    }
    for (uint32_t k = g.n, at = pc; k > g.n - g.taken;
         at--) // (those past the registers, each by itself)
    {
        const MirInst *of = &m->f->code[at - 1];
        if (of->op == MIR_arg && k-- > machine.nargs)
        {
            b->locked = 0;
            need(m, of->a, pc, REG_NONE);
            loads(m);
            given_in_memory(m, of, k + 1);
            put(m);
        }
    }
    m->given = g.n - g.taken;
    return g.back;
}

// ---- one instruction ----------------------------------------------------------------------------

// Does nothing come of it but its value?
static int needless(const MirInst *i)
{
    return i->op == MIR_data || i->op == MIR_bss || i->op == MIR_inv ||
           !(mir_info[i->op].fx & ~MIR_FX_MEMR);
}

// The comparison right before pc, when the branch at pc is all that reads it.
static const MirInst *fused(X64 *m, uint32_t pc)
{
    const MirInst *i = &m->f->code[pc];
    const BackVal *x = &m->b.val[i->a];
    const int can = pc > 0 && x->reads == 1 && !x->many && x->def == pc - 1 &&
                    !back_label(&m->b, pc) && x->reg == REG_NONE && !x->kept &&
                    back_compares(i[-1].op) && !m->b.plain;
    return can ? i - 1 : NULL;
}

static void need_compared(X64 *m, const MirInst *i, uint32_t pc)
{
    need(m, i->a, pc, REG_NONE);
    if (mir_info[i->op].role[2] == MIR_ROLE_R)
    {
        need(m, i->b, pc, REG_NONE);
    }
}

// The instruction right before pc, when what pc does is cut its value to 32 bits, and nobody else
// reads that: done with 32 bits, it is cut already.
static const MirInst *cut_short(X64 *m, uint32_t pc)
{
    const MirInst *i = &m->f->code[pc];
    const BackVal *x = &m->b.val[i->a];
    if (i->op != MIR_zext || i->k != 32 || pc == 0 || m->b.plain || x->reads != 1 || x->many ||
        x->def != pc - 1 || x->reg != REG_NONE || x->kept || back_label(&m->b, pc) ||
        !is_var(m, i->a))
    {
        return NULL;
    }
    int64_t k;
    i--;
    if (i->op == MIR_mul)
    {
        return (number_of(m, i->b, &k) || number_of(m, i->a, &k)) && (k <= 0 || k > INT32_MAX)
                   ? NULL
                   : i;
    }
    return i->op == MIR_add || i->op == MIR_addi || i->op == MIR_sub ? i : NULL;
}

// An instruction that leaves a value in d, and does nothing else. 0: not covered.
static int computed(X64 *m, const MirInst *i, uint32_t pc, int d, int narrow)
{
    Sum s = {0};
    switch ((MirOp)i->op)
    {
    case MIR_add:
    case MIR_addi:
        s = i->op == MIR_add ? sum_of(m, i, pc, i->d, 0, 1) : sum_of(m, NULL, pc, i->a, i->k, 1);
        if (s.base >= 0)
        {
            need(m, s.base, pc, d);
        }
        if (s.index >= 0)
        {
            need(m, s.index, pc, s.base >= 0 && reg_of(m, s.base) == d ? REG_NONE : d);
        }
        break;
    case MIR_load:
    case MIR_ld8u:
    case MIR_ld8s:
    case MIR_ld16u:
    case MIR_ld16s:
    case MIR_ld32u:
    case MIR_ld32s:
        s = sum_of(m, NULL, pc, i->a, i->k, 1);
        need_sum(m, &s, pc);
        break;
    default:
        if (mir_info[i->op].role[1] == MIR_ROLE_R)
        {
            need(m, i->a, pc, d);
        }
        if (mir_info[i->op].role[2] == MIR_ROLE_R)
        {
            need(m, i->b, pc,
                 i->op == MIR_mul && is_var(m, i->a) && reg_of(m, i->a) != d ? d : REG_NONE);
        }
        break;
    }
    loads(m);
    m->narrow = narrow;
    switch ((MirOp)i->op)
    {
    case MIR_const:
        number(m, d, (uint64_t)i->k);
        break;
    case MIR_data:
    case MIR_bss:
        number(m, d, (i->op == MIR_data ? m->p->data : m->p->bss) + (uint64_t)i->k);
        break;
    case MIR_move:
        value_to(m, d, i->a);
        break;
    case MIR_add:
    case MIR_addi:
        sum(m, &s, d);
        break;
    case MIR_sub:
        difference(m, i, d);
        break;
    case MIR_mul:
        product(m, i, d);
        break;
    case MIR_divu:
        quotient(m, i, d);
        break;
    case MIR_divs:
        if (!signed_quotient(m, i, d))
        {
            signed_by(m, i, d);
        }
        break;
    case MIR_inv:
        prepared(m, i, d);
        break;
    case MIR_mulh:
        value_to(m, RAX, i->a);
        ins(m, WIDE, 0xf7, MUL, value_at(m, RCX, i->b));
        move(m, d, RDX);
        break;
    case MIR_shru:
        value_to(m, RCX, i->b);
        if (i->k)
        {
            shift(m, SHR, RCX, (int)i->k);
        }
        value_to(m, d, i->a);
        ins(m, WIDE, 0xd3, SHR, in_reg(d));
        break;
    case MIR_sext:
    case MIR_zext:
        widened(m, i, d);
        break;
    case MIR_not:
    case MIR_eq:
    case MIR_ne:
    case MIR_lts:
    case MIR_ltu:
    case MIR_les:
    case MIR_leu:
    {
        const int condition = compared(m, i);
        ins(m, BYTES, 0x0f90 | condition, 0, in_reg(RAX));
        ins(m, BYTES, 0x0fb6, d, in_reg(RAX));
        break;
    }
    case MIR_load:
    case MIR_ld8u:
    case MIR_ld8s:
    case MIR_ld16u:
    case MIR_ld16s:
    case MIR_ld32u:
    case MIR_ld32s:
        loaded(m, i, &s, d);
        break;
    default:
        return 0;
    }
    return 1;
}

// Writes instruction pc. How many instructions before it went with it, or -1: not covered.
static int one(X64 *m, uint32_t pc)
{
    Back *b = &m->b;
    const MirFunc *f = m->f;
    const MirInst *i = &f->code[pc];
    const MirInfo *info = &mir_info[i->op];
    switch ((MirOp)i->op)
    {
    case MIR_jump:
        b->nload = 0; // (nobody goes on from here)
        put_asides(m);
        if ((uint32_t)i->k == f->len && b->result)
        {
            leave(m, NOWHERE);
            if (!result_before(m, pc))
            {
                number(m, RAX, 0);
            }
        }
        else
        {
            go(m, ALWAYS, (uint32_t)i->k, pc);
        }
        put(m);
        return 0;
    case MIR_br_if:
    case MIR_br_ifz:
    case MIR_br_geu:
    {
        const MirInst *of = i->op == MIR_br_geu ? NULL : fused(m, pc);
        need_compared(m, of ? of : i, pc);
        loads(m);
        const int condition = compared(m, of ? of : i);
        go(m, of && i->op == MIR_br_ifz ? condition ^ 1 : condition, (uint32_t)i->k, pc);
        put(m);
        return of != NULL;
    }
    case MIR_store:
    case MIR_st8:
    case MIR_st16:
    case MIR_st32:
    {
        const Sum at = sum_of(m, NULL, pc, i->a, i->k, 1);
        need_sum(m, &at, pc);
        need(m, i->b, pc, REG_NONE);
        loads(m);
        stored(m, i, &at);
        put(m);
        return 0;
    }
    case MIR_copy:
    case MIR_zero:
        if (!back_is_call(i))
        {
            const Sum to = sum_of(m, NULL, pc, i->a, 0, 0);
            const Sum from = i->op == MIR_copy ? sum_of(m, NULL, pc, i->b, 0, 0)
                                               : (Sum){.base = NO_PART, .index = NO_PART};
            need_sum(m, &to, pc), need_sum(m, &from, pc);
            loads(m);
            copied(m, i, &to, &from);
            put(m);
            return 0;
        }
        break;
    case MIR_arg:
        need(m, i->a, pc, REG_NONE);
        loads(m);
        given_in_memory(m, i, m->given--);
        put(m);
        return 0;
    case MIR_stack:
        if (b->stack_at == NOWHERE)
        {
            return 0;
        }
        loads(m);
        // The frames grow up and the hardware's stack down, in one memory: is there less than
        // `margin` between them?
        ins(m, WIDE, OP_LEA, RAX, at_reg(RDI, m->p->margin));
        ins(m, WIDE, OP_CMP, RAX, in_reg(RSP));
        byte(m, 0x0f), byte(m, 0x80 | IF_ABOVE);
        put32(m, m->done - m->pos[f->len + 1]);
        put(m);
        return 0;
    case MIR_call:
    case MIR_callg:
    case MIR_callf:
        return (int)called(m, pc);
    default:
        break;
    }
    int read = 0;
    const int d = info->role[0] == MIR_ROLE_W ? target(m, pc, i->d, &read) : NO_REG;
    if (needless(i))
    {
        if (!read || (i->d && !is_var(m, i->d)))
        {
            return 0; // (what loads there are wait for the one before)
        }
        const MirInst *of = cut_short(m, pc);
        if (!computed(m, of ? of : i, pc, d, of != NULL))
        {
            return -1;
        }
        if (of && !m->len) // (there was nothing to do but to cut)
        {
            ins(m, WIDE, OP_MOV, d, in_reg(d));
        }
        m->narrow = 0;
        to_home(m, i->d, d);
        put(m);
        return of != NULL;
    }
    if (!m->p->help[i->op])
    {
        fprintf(stderr, "modal3: unsupported: %s in machine code\n", info->name);
        return -1;
    }
    if (back_is_call(i))
    {
        clobbered(m, pc, 0, d == NO_REG ? 0 : (uint32_t)i->d);
    }
    if (info->role[2] == MIR_ROLE_R)
    {
        need(m, i->b, pc, REG_NONE);
    }
    if (info->role[1] == MIR_ROLE_R)
    {
        need(m, i->a, pc, REG_NONE);
    }
    loads(m);
    const int pairs = i->op == MIR_trap_str || i->op == MIR_hold_str;
    if (pairs || i->op == MIR_sys)
    {
        m->given = b->at[pc].args;
    }
    const uint32_t from = m->ncalls;
    help(m, i, pairs ? (int64_t)b->at[pc].args / 2 : -1);
    if (d != NO_REG && read)
    {
        move(m, d, RAX);
        to_home(m, i->d, d);
    }
    holes_known(m, from);
    put(m);
    return 0;
}

// The value that only pc reads, made right before it, may be left in rax: when pc is the function's
// result, or can work on what comes in rax anyway.
static void left_in_rax(X64 *m, uint32_t pc)
{
    const MirInst *i = &m->f->code[pc];
    const int result = i->op == MIR_move && i->d == 0 && m->b.result;
    if ((!result && i->op != MIR_zext && i->op != MIR_sext && i->op != MIR_add) || m->b.plain ||
        pc == 0 || back_label(&m->b, pc) || m->b.at[pc - 1].skip)
    {
        return;
    }
    const int made = i[-1].op;
    if (!result && made != MIR_call && made != MIR_divu && made != MIR_divs)
    {
        return;
    }
    const int32_t v = i->op == MIR_add && i->b == i[-1].d ? i->b : i->a;
    BackVal *x = &m->b.val[v];
    if (x->reads == 1 && !x->many && x->def == pc - 1 && x->reg == REG_NONE && !x->kept &&
        is_var(m, v))
    {
        x->reg = RAX, m->b.has[RAX] = (uint32_t)v;
    }
}

// ---- the function -------------------------------------------------------------------------------

// Its start: the registers it gives back, the frame, and the values it is given where they are to
// be.
static void entered(X64 *m, int64_t size, uint32_t *again)
{
    Back *b = &m->b;
    const uint32_t nargs = m->f->nargs;
    if (!b->result) // the result, if none is given
    {
        back_keep(b, 0);
        ins(m, WIDE, 0xc7, 0, home(m, b->val[0].slot));
        put32(m, 0);
        put(m);
    }
    for (uint32_t v = machine.nargs + 1; v <= nargs; v++)
    {
        const BackVal *x = &b->val[v];
        if (x->reg == REG_NONE && !x->kept)
        {
            continue;
        }
        const int r = x->reg == REG_NONE ? RAX : x->reg;
        ins(m, WIDE, OP_MOV, r, at_reg(RDI, 8 * (int64_t)v - size));
        to_home(m, (int32_t)v, r);
        put(m);
    }
    Move of[REG_MOST];
    uint32_t n = 0;
    for (uint32_t v = 1; v <= nargs && v <= machine.nargs; v++)
    {
        to_home(m, (int32_t)v, machine.args[v - 1]);
        if (b->val[v].reg != REG_NONE)
        {
            of[n++] = (Move){b->val[v].reg, machine.args[v - 1]};
        }
    }
    moves(m, of, n);
    put(m);
    *again = m->done;
    for (uint32_t r = 0; r < b->used; r++)
    {
        push(m, machine.saved[r]);
    }
    if (size)
    {
        with_number(m, ADD_K, in_reg(RDI), (int32_t)size);
    }
    put(m);
}

// Fills one of the ends of the function.
static void left(X64 *m, uint32_t n, int64_t size, uint32_t again)
{
    const Leaves *l = &m->leaves[n];
    const int turns = l->to == m->fn; // (it calls itself: from its start, with the frame it has)
    uint8_t *to = m->all + m->cap - l->at;
    uint32_t rest = l->bytes;
    for (uint32_t v = machine.nargs + 1; l->to != NOWHERE && v <= m->f->nargs; v++)
    {
        ins(m, WIDE, OP_MOV, RAX, at_reg(RDI, 8 * (int64_t)v));
        ins(m, WIDE, OP_MOV_TO, RAX, at_reg(RDI, 8 * (int64_t)v - size));
        if (m->len > rest)
        {
            m->tore = 1, m->len = 0;
            return;
        }
        memcpy(to, m->code, m->len);
        to += m->len, rest -= (uint32_t)m->len, m->len = 0;
    }
    if (size && !turns)
    {
        with_number(m, SUB_K, in_reg(RDI), (int32_t)size);
    }
    for (uint32_t r = m->b.used; r-- > 0 && !turns;)
    {
        pop(m, machine.saved[r]);
    }
    byte(m, l->to == NOWHERE ? 0xc3 : 0xe9);
    if (l->to != NOWHERE)
    {
        const uint32_t end = l->at - (l->bytes - rest) - (uint32_t)m->len - 4;
        if (!turns)
        {
            m->calls[m->ncalls++] = (X64Call){end + 4, l->to};
        }
        put32(m, turns ? end - again : 0);
    }
    if (m->len > rest)
    {
        m->tore = 1, m->len = 0;
        return;
    }
    m->need[n] = l->bytes - rest + (uint32_t)m->len;
    memset(m->code + m->len, 0xcc, rest - m->len);
    memcpy(to, m->code, rest);
    m->len = 0;
}

static void *renewed(void *p, uint32_t n, size_t size)
{
    return renew(p, (size_t)n * size);
}

static void make_room(X64 *m, const MirFunc *f)
{
    const size_t need = ((size_t)f->len + f->nargs + 4) * INST_MAX;
    if (m->cap < need)
    {
        m->cap = 2 * need;
        m->all = renew(m->all, m->cap);
    }
    if (m->insts < f->len + 2)
    {
        m->insts = 2 * (f->len + 2);
        m->pos = renewed(m->pos, m->insts, sizeof(uint32_t));
        m->calls = renewed(m->calls, 2 * m->insts, sizeof(X64Call)); // (a sink has two)
        m->jumps = renewed(m->jumps, m->insts, sizeof(Jump));
        m->leaves = renewed(m->leaves, m->insts, sizeof(Leaves));
        m->need = renewed(m->need, m->insts, sizeof(uint32_t));
    }
}

// 0: not covered. 1: done. 2: again, plain.
static int make(X64 *m, const MirFunc *f, int plain)
{
    Back *b = &m->b;
    m->done = m->ncalls = m->njumps = m->nleaves = m->given = m->naside = 0, m->len = 0;
    back_read(b, &m->machine, f, plain, 1);
    if (b->lost)
    {
        return plain ? 0 : 2;
    }
    if (b->stack_at != NOWHERE)
    {
        stack_full(m, (uint32_t)f->code[b->stack_at].k);
        put(m);
    }
    m->pos[f->len + 1] = m->done;
    const int comes = result_before(m, f->len);
    if (!b->result)
    {
        back_keep(b, 0);
        leave(m, NOWHERE);
        ins(m, WIDE, OP_MOV, RAX, home(m, b->val[0].slot));
        put(m);
    }
    else if (b->to_end || !(comes || (f->len && f->code[f->len - 1].op == MIR_jump)))
    {
        leave(m, NOWHERE);
        number(m, RAX, 0);
        put(m);
    }
    m->pos[f->len] = m->done;
    if (b->result && comes)
    {
        leave(m, NOWHERE);
    }
    uint32_t with = 0; // instructions that went with one after them
    for (uint32_t pc = f->len; pc-- > 0;)
    {
        b->locked = 0;
        if (with)
        {
            with--;
        }
        else if (!b->at[pc].skip)
        {
            back_enter_loop(b, pc);
            left_in_rax(m, pc);
            const int n = one(m, pc);
            if (n < 0)
            {
                return 0;
            }
            with = (uint32_t)n;
        }
        if (!back_label(b, pc))
        {
            continue;
        }
        b->locked = 0;
        if (b->at[pc].top)
        {
            loads(m);
            back_loop_top(b, pc);
        }
        loads(m);
        m->pos[pc] = m->done;
        if (b->at[pc].from != NOWHERE && !back_state(b, pc))
        {
            return plain ? 0 : 2;
        }
        if (b->lost)
        {
            return plain ? 0 : 2;
        }
    }
    loads(m);
    return b->lost ? plain ? 0 : 2 : 1;
}

size_t x64_frame_most(const MirFunc *f)
{
    return ((size_t)f->nregs + f->nargs + f->len + 2) * 8 + f->nframe + 64;
}

static int made_once(X64 *m, X64Made *out);

int x64_make(X64 **at, const X64Program *p, const MirFunc *f, uint32_t fn, X64Made *out)
{
    X64 *m = *at;
    if (!m)
    {
        m = *at = calloc(1, sizeof(X64));
        if (!m)
        {
            no_memory();
        }
        m->machine = machine;
    }
    m->machine.data = p->data, m->machine.bss = p->bss;
    m->f = f, m->p = p, m->fn = fn;
    m->memory = ((int64_t)f->nframe + 15) & ~(int64_t)15;
    if (m->memory + 16 * (int64_t)f->nregs > INT32_MAX / 2)
    {
        return 0;
    }
    make_room(m, f);
    m->exact = m->tore = 0;
    int done = made_once(m, out);
    if (done && p->exact)
    {
        m->exact = 1;
        done = made_once(m, out);
        if (m->tore) // (its ends are not those of the first time: never seen)
        {
            m->exact = 0;
            done = made_once(m, out);
        }
    }
    return done;
}

static int made_once(X64 *m, X64Made *out)
{
    const MirFunc *f = m->f;
    int how = make(m, f, m->p->plain);
    how = how == 2 ? make(m, f, 1) : how;
    if (!how)
    {
        return 0;
    }
    Back *b = &m->b;
    if (!b->result)
    {
        back_keep(b, 0);
    }
    const int64_t given = f->nargs > machine.nargs ? 8 * (int64_t)f->nargs + 8 : 0;
    int64_t size = (m->memory + 8 * (int64_t)b->nslots + given + 15) & ~(int64_t)15;
    uint32_t again = 0;
    entered(m, size, &again);
    uint8_t *end = m->all + m->cap;
    for (uint32_t k = 0; k < m->nleaves; k++)
    {
        left(m, k, size, again);
    }
    for (uint32_t k = 0; k < m->njumps; k++)
    {
        const Jump *x = &m->jumps[k];
        const uint32_t by = x->at - m->pos[x->to];
        memcpy(end - x->at - 4, &by, 4);
    }
    for (uint32_t k = 0; k < m->ncalls; k++)
    {
        m->calls[k].at = m->done - m->calls[k].at;
    }
    *out = (X64Made){end - m->done, m->done, m->calls, m->ncalls, size + 8 * (b->used + 1)};
    return 1;
}

void x64_end(X64 *m)
{
    if (m)
    {
        back_end(&m->b);
        free(m->all), free(m->pos), free(m->calls), free(m->jumps), free(m->leaves), free(m->aside);
        free(m->need);
        free(m);
    }
}
