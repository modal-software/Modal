// x64.c (v3): the machine code of one function, for x86-64 (x64.h).
//
// The frame of a function, from rdi up: the values that need a place there, 8 bytes each (first
// those it is given, 1 to nargs, which who calls wrote), then its own memory. The frame of who it
// calls starts where its own ends. The result comes back in rax. The return addresses are on the
// hardware's stack, apart.
//
// rax, rcx and rdx are for the work of one instruction; every other register but rdi and rsp is
// for the values (regs.h). A function of the program leaves none of them as it was, so a stop may
// jump over any number of functions: at the boundary it comes back to, nothing is in a register.
#include "v3/mir/x64.h"
#include "v3/mir/stencil.h"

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

// The last six are the ones a C function gives back.
static const RegMachine machine = {
    .order = {RSI, R8, R9, R10, R11, RBX, RBP, R12, R13, R14, R15},
    .turn = {[RSI] = 0,
             [R8] = 1,
             [R9] = 2,
             [R10] = 3,
             [R11] = 4,
             [RBX] = 5,
             [RBP] = 6,
             [R12] = 7,
             [R13] = 8,
             [R14] = 9,
             [R15] = 10},
    .n = 11,
    .saved = 6,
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
    const int rex =
        (shape & WIDE ? 8 : 0) | (reg & 8 ? 4 : 0) | (p.index >= 8 ? 2 : 0) | (low >= 8 ? 1 : 0);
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
    else if (regs_fits((int64_t)v))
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

static Place slot(uint32_t n)
{
    return at_reg(RDI, (int64_t)n * 8);
}

static const RegVal *val(const X64 *m, int32_t v)
{
    return &m->regs.val[v];
}

static int is_var(const X64 *m, int32_t v)
{
    return val(m, v)->kind == VAL_VAR;
}

// Where the variable v is now.
static Place place(const X64 *m, int32_t v)
{
    return m->in[v] != REG_NONE ? in_reg(m->in[v]) : slot(val(m, v)->slot);
}

static void value_to(X64 *m, int r, int32_t v)
{
    const RegVal *x = val(m, v);
    if (x->kind == VAL_NUMBER)
    {
        number(m, r, (uint64_t)x->k);
    }
    else if (x->kind == VAL_FRAME)
    {
        ins(m, WIDE, OP_LEA, r, at_reg(RDI, m->memory + x->k));
    }
    else if (m->in[v] != r)
    {
        ins(m, WIDE, OP_MOV, r, place(m, v));
    }
}

// The register v is in; not in one, it goes to `scratch`.
static int value_in(X64 *m, int scratch, int32_t v)
{
    if (is_var(m, v) && m->in[v] != REG_NONE)
    {
        return m->in[v];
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

static int number_of(const X64 *m, int32_t v, int64_t *k)
{
    *k = val(m, v)->k;
    return val(m, v)->kind == VAL_NUMBER;
}

// Where the instruction that writes v leaves it: written() does the rest.
static int target(const X64 *m, int32_t v)
{
    const int result = (v == 0 && m->regs.result) || val(m, v)->kind == VAL_RESULT;
    return result || m->in[v] == REG_NONE ? RAX : m->in[v];
}

static void written(X64 *m, int32_t v, int r)
{
    const RegVal *x = val(m, v);
    const int to = target(m, v);
    move(m, to, r);
    if ((v == 0 && m->regs.result) || x->kind == VAL_RESULT || x->slot == NOWHERE)
    {
        return;
    }
    if (x->kept || m->in[v] == REG_NONE)
    {
        ins(m, WIDE, OP_MOV_TO, to, slot(x->slot));
    }
}

// The memory at the address v + k. It may take rax and rcx.
static Place memory(X64 *m, int32_t v, int64_t k)
{
    int32_t base = v, index = NO_REG;
    uint32_t power = 0;
    while (val(m, base)->kind == VAL_PART)
    {
        const MirInst *i = &m->f->code[val(m, base)->def];
        int64_t n;
        uint32_t of;
        if (i->op == MIR_mul) // (the address is that and a number)
        {
            regs_scaled(&m->regs, m->f, (uint32_t)base, &of, &power);
            index = (int32_t)of, base = NO_REG;
            break;
        }
        if (i->op == MIR_addi)
        {
            k += i->k, base = i->a;
        }
        else if (number_of(m, i->b, &n))
        {
            k += n, base = i->a;
        }
        else if (number_of(m, i->a, &n))
        {
            k += n, base = i->b;
        }
        else
        {
            const int32_t two[2] = {i->a, i->b};
            int which = val(m, i->b)->kind == VAL_PART &&
                        regs_scaled(&m->regs, m->f, (uint32_t)i->b, &of, &power);
            if (!which && !(val(m, i->a)->kind == VAL_PART &&
                            regs_scaled(&m->regs, m->f, (uint32_t)i->a, &of, &power)))
            {
                power = 0;
                which = val(m, i->b)->kind != VAL_FRAME && val(m, i->b)->kind != VAL_PART;
                of = (uint32_t)two[which];
            }
            index = (int32_t)of, base = two[!which];
        }
    }
    Place p = {.direct = NO_REG, .index = NO_REG, .power = (uint8_t)power};
    static const RegVal none = {.kind = VAL_NUMBER};
    const RegVal *b = base == NO_REG ? &none : val(m, base);
    k += b->kind == VAL_FRAME ? m->memory + b->k : b->kind == VAL_NUMBER ? b->k : 0;
    if (index != NO_REG)
    {
        p.index = (int8_t)value_in(m, RCX, index);
    }
    if (regs_fits(k) && b->kind != VAL_NUMBER)
    {
        p.base = (int8_t)(b->kind == VAL_FRAME ? RDI : value_in(m, RAX, base));
        p.disp = (int32_t)k;
        return p;
    }
    number(m, RAX, (uint64_t)k);
    p.base = RAX;
    if (b->kind != VAL_NUMBER)
    {
        ins(m, WIDE, OP_ADD, RAX, b->kind == VAL_FRAME ? in_reg(RDI) : place(m, base));
    }
    return p;
}

// ---- arithmetic ---------------------------------------------------------------------------------

static void add_number(X64 *m, int d, int32_t v, int64_t k)
{
    if (is_var(m, v) && m->in[v] != REG_NONE && m->in[v] != d && regs_fits(k) && k)
    {
        ins(m, WIDE, OP_LEA, d, at_reg(m->in[v], k));
        return;
    }
    value_to(m, d, v);
    if (regs_fits(k))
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
    if (!is_var(m, a) || (is_var(m, b) && m->in[a] == REG_NONE)) // (what is in a register first)
    {
        const int32_t t = a;
        a = b, b = t;
    }
    if (is_var(m, b) && m->in[b] == d)
    {
        ins(m, WIDE, op, d, value_at(m, RCX, a));
        return;
    }
    const Place y = value_at(m, RCX, b);
    if (op == OP_ADD && y.direct >= 0 && is_var(m, a) && m->in[a] != REG_NONE && m->in[a] != d)
    {
        ins(m, WIDE, OP_LEA, d,
            (Place){.direct = NO_REG, .base = (int8_t)m->in[a], .index = y.direct});
        return;
    }
    value_to(m, d, a);
    ins(m, WIDE, op, d, y);
}

static void sum(X64 *m, const MirInst *i, int d)
{
    int64_t k;
    uint32_t of, power;
    const int in_parts = val(m, i->a)->kind == VAL_PART   ? 1
                         : val(m, i->b)->kind == VAL_PART ? 2
                                                          : 0;
    if (in_parts &&
        regs_scaled(&m->regs, m->f, (uint32_t)(in_parts == 1 ? i->a : i->b), &of, &power))
    {
        const int32_t other = in_parts == 1 ? i->b : i->a;
        Place p = {.direct = NO_REG,
                   .index = (int8_t)value_in(m, RCX, (int32_t)of),
                   .power = (uint8_t)power};
        if (number_of(m, other, &k))
        {
            p.base = NO_REG, p.disp = (int32_t)k;
        }
        else if (val(m, other)->kind == VAL_FRAME)
        {
            p.base = RDI, p.disp = (int32_t)(m->memory + val(m, other)->k);
        }
        else
        {
            p.base = (int8_t)value_in(m, RAX, other);
        }
        ins(m, WIDE, OP_LEA, d, p);
        return;
    }
    if (number_of(m, i->b, &k))
    {
        add_number(m, d, i->a, k);
        return;
    }
    if (number_of(m, i->a, &k))
    {
        add_number(m, d, i->b, k);
        return;
    }
    either_way(m, OP_ADD, d, i->a, i->b);
}

static void difference(X64 *m, const MirInst *i, int d)
{
    int64_t k;
    if (number_of(m, i->b, &k))
    {
        add_number(m, d, i->a, (int64_t)(0 - (uint64_t)k));
        return;
    }
    if (is_var(m, i->b) && m->in[i->b] == d) // (d is where b is)
    {
        ins(m, WIDE, 0xf7, NEG, in_reg(d));
        if (number_of(m, i->a, &k) && regs_fits(k))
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
    else if (regs_fits(k))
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
    if (one || (number_of(m, b, &k) && regs_fits(k)))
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
    if (is_var(m, a) && is_var(m, b) && m->in[a] != REG_NONE)
    {
        ins(m, WIDE, OP_CMP, m->in[a], place(m, b));
        return condition;
    }
    const int y = value_in(m, RCX, b);
    ins(m, WIDE, OP_CMP_TO, y, value_at(m, RAX, a));
    return condition;
}

// ---- jumps --------------------------------------------------------------------------------------

static uint32_t where(const X64 *m, uint32_t to, uint32_t from)
{
    const X64Label *l = &m->label[to];
    return from >= l->from && from <= l->to ? l->loaded : l->start;
}

static void jump(X64 *m, int condition, uint32_t to, uint32_t from)
{
    if (to <= from)
    {
        const int64_t by = (int64_t)where(m, to, from) - (int64_t)(m->len + 2);
        if (by >= -128)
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
    m->jumps[m->njumps++] = (X64Jump){(uint32_t)m->len, to, from};
    put32(m, 0);
}

static void ret(X64 *m)
{
    byte(m, 0xc3);
}

// Does the instruction before pc, or the one it stands for, leave the function's result in rax?
static int result_before(const X64 *m, uint32_t pc)
{
    const MirInst *i = pc ? &m->f->code[pc - 1] : NULL;
    return i && mir_info[i->op].role[0] == MIR_ROLE_W && i->d == 0;
}

// ---- memory -------------------------------------------------------------------------------------

static void loaded(X64 *m, const MirInst *i, int d)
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
    ins(m, how[i->op].shape, how[i->op].op, d, memory(m, i->a, i->k));
}

static void stored(X64 *m, const MirInst *i)
{
    const int bytes = i->op == MIR_st8 ? 1 : i->op == MIR_st16 ? 2 : i->op == MIR_st32 ? 4 : 8;
    const int shape = bytes == 1 ? BYTES : bytes == 2 ? SHORT : bytes == 8 ? WIDE : 0;
    const Place to = memory(m, i->a, i->k);
    int64_t k;
    if (number_of(m, i->b, &k) && (bytes < 8 || regs_fits(k)))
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
static void copied(X64 *m, const MirInst *i)
{
    const int zero = i->op == MIR_zero;
    Place to = memory(m, i->a, 0), from = to;
    if (!zero)
    {
        const RegVal *b = val(m, i->b);
        from = b->kind == VAL_FRAME ? at_reg(RDI, m->memory + b->k)
                                    : at_reg(value_in(m, RCX, i->b), 0);
    }
    else if (i->k > 8)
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
        else if (at == 0 && n <= 8)
        {
            number(m, RDX, 0);
        }
        ins(m, shape, w == 1 ? 0x88 : OP_MOV_TO, RDX, to);
    }
}

// ---- what is outside the function ---------------------------------------------------------------

static void poison(X64 *m)
{
    for (uint32_t r = 0; m->p->poison && r < machine.n; r++)
    {
        number(m, machine.order[r], 0x5a5a5a5a5a5a5a5aull + r);
    }
}

// help(run, a, b, k, where the frame ends), and what it gives in d when the instruction has one.
// pairs: in the place of b, when it is not negative.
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
    if (info->role[3] != MIR_ROLE_N)
    {
        number(m, RCX, (uint64_t)i->k);
    }
    ins(m, WIDE, OP_LEA, R8, at_reg(RDI, m->size));
    move(m, RAX, RSP);
    with_number(m, AND_K, in_reg(RSP), -16);
    push(m, RAX);
    push(m, RDI);
    number(m, RDI, (uint64_t)(uintptr_t)m->p->run);
    number(m, RAX, m->p->help[i->op]);
    byte(m, 0xff), byte(m, 0xd0); // call rax
    pop(m, RDI);
    pop(m, RSP);
    if (info->role[0] == MIR_ROLE_W)
    {
        written(m, i->d, RAX);
    }
}

// An instruction by its stencil (defs/mir.def): its values go to the frame, past what is there.
static int by_stencil(X64 *m, const MirInst *i, uint32_t nargs)
{
    const MirInfo *info = &mir_info[i->op];
    const int32_t past = (int32_t)(m->size / 8) + 1 + (int32_t)nargs;
    if (info->fx & MIR_FX_RT || info->kind == MIR_KIND_CTL || regs_after(i) != LEAVES_SAVED)
    {
        return 0;
    }
    if (info->role[1] == MIR_ROLE_R)
    {
        ins(m, WIDE, OP_MOV_TO, value_in(m, RAX, i->a), slot((uint32_t)past));
    }
    if (info->role[2] == MIR_ROLE_R)
    {
        ins(m, WIDE, OP_MOV_TO, value_in(m, RAX, i->b), slot((uint32_t)past + 1));
    }
    MirStencilJump jumps[MIR_STENCIL_JUMPS];
    uint32_t njumps = 0;
    const size_t n = mir_stencil_put(&(MirInst){i->op, past, past, past + 1, i->k},
                                     m->code + m->len, jumps, &njumps);
    if (n == SIZE_MAX || njumps)
    {
        return 0;
    }
    m->len += n;
    if (info->role[0] == MIR_ROLE_W)
    {
        ins(m, WIDE, OP_MOV, RAX, slot((uint32_t)past));
        written(m, i->d, RAX);
    }
    return 1;
}

static void open_call(X64 *m, int op, uint32_t fn)
{
    byte(m, op); // (rel32: filled when every function has its place)
    m->calls[m->ncalls++] = (X64Call){(uint32_t)m->len, fn};
    put32(m, 0);
}

static void call(X64 *m, const MirInst *i)
{
    with_number(m, ADD_K, in_reg(RDI), (int32_t)m->size);
    open_call(m, 0xe8, (uint32_t)i->k);
    with_number(m, SUB_K, in_reg(RDI), (int32_t)m->size);
    poison(m);
    written(m, i->d, RAX);
}

// The boundary of `n, e := f()`: what must come back is pushed, and `resume` is where a stop comes
// back to (cut.c, cut_resume), with its kind in rdx.
static void guarded_call(X64 *m, const MirInst *i)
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
    with_number(m, ADD_K, in_reg(RDI), (int32_t)m->size);
    open_call(m, 0xe8, (uint32_t)i->k);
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
    poison(m);
    written(m, i->d, RAX);
}

// ---- a function that ends by calling itself -----------------------------------------------------

static int is_tail(const X64 *m, const MirFunc *f, uint32_t pc, uint32_t *end)
{
    return mir_tail_at(f, pc, end) && !m->is_target[pc + 1] && !m->is_target[*end];
}

// It is a loop: the values given take the place of the ones it was given, all at once, and it
// starts again. (Where that call is already in a loop, it stays the jump of a tail call.)
static MirFunc turned(X64 *m, const MirFunc *f, uint32_t fn)
{
    uint32_t sites = 0, args = 0;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        args += f->code[pc].op == MIR_arg;
        sites += f->code[pc].op == MIR_call && f->code[pc].k == fn;
    }
    if (!sites)
    {
        return *f;
    }
    memset(m->is_target, 0, f->len + 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T && f->code[pc].k < f->len)
        {
            m->is_target[f->code[pc].k] = 1;
        }
    }
    uint32_t end, found = 0;
    for (uint32_t pc = f->len, low = f->len; pc-- > 0;)
    {
        const MirInst *i = &f->code[pc];
        if (mir_info[i->op].role[3] == MIR_ROLE_T && (uint32_t)i->k <= pc && (uint32_t)i->k < low)
        {
            low = (uint32_t)i->k; // (from here down to it, in a loop)
        }
        if (i->op == MIR_call && (uint32_t)i->k == fn && low > pc && is_tail(m, f, pc, &end))
        {
            int inside = 0; // (somebody jumps between its values)
            for (uint32_t n = 0; n < f->nargs; n++)
            {
                inside |= m->is_target[pc - n];
            }
            m->is_target[pc] |= inside ? 0 : 2;
            found += !inside;
        }
    }
    if (!found)
    {
        return *f;
    }
    if (m->turns < f->len + args + 2)
    {
        m->turns = 2 * (f->len + args + 2);
        m->turned = renew(m->turned, m->turns * sizeof(MirInst));
        m->moved = renew(m->moved, m->turns * sizeof(uint32_t));
    }
    MirFunc g = *f;
    g.code = m->turned, g.len = 0;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        uint32_t site = pc; // the call whose values start here
        while (f->code[site].op == MIR_arg && site + 1 < f->len)
        {
            site++;
        }
        m->moved[pc] = g.len;
        if (!(m->is_target[site] & 2) || site - pc != f->nargs)
        {
            g.code[g.len++] = f->code[pc];
            continue;
        }
        const MirInst *given = &f->code[pc];
        const uint32_t saves = g.len;
        for (uint32_t q = 1; q <= f->nargs; q++)
        {
            const uint32_t of = (uint32_t)given[q - 1].a;
            if (of && of < q &&
                (uint32_t)given[of - 1].a != of) // (it is changed before it is read)
            {
                g.code[g.len++] = (MirInst){MIR_move, (int32_t)(g.nregs + q), (int32_t)of, 0, 0};
            }
        }
        const uint32_t first = g.nregs, saved = g.len;
        g.nregs += saved > saves ? f->nargs + 1 : 0;
        for (uint32_t q = 1, n = saves; q <= f->nargs; q++)
        {
            int32_t of = given[q - 1].a;
            if (n < saved && g.code[n].d == (int32_t)(first + q))
            {
                of = g.code[n++].d;
            }
            if (of != (int32_t)q)
            {
                g.code[g.len++] = (MirInst){MIR_move, (int32_t)q, of, 0, 0};
            }
        }
        g.code[g.len++] = (MirInst){MIR_jump, 0, 0, 0, -1};
        for (uint32_t n = pc; n <= site; n++)
        {
            m->moved[n] = saves;
        }
        is_tail(m, f, site, &end);
        end += end < f->len; // (with the jump to the function's end)
        for (pc = site + 1; pc < end; pc++)
        {
            m->moved[pc] = g.len;
        }
        pc--;
    }
    m->moved[f->len] = g.len;
    for (uint32_t pc = 0; pc < g.len; pc++)
    {
        MirInst *i = &g.code[pc];
        if (mir_info[i->op].role[3] == MIR_ROLE_T)
        {
            i->k = i->k < 0 ? g.code[0].op == MIR_stack : m->moved[i->k];
        }
    }
    return g;
}

// ---- the function -------------------------------------------------------------------------------

// What starts to be in a register at pc, and what those who come from elsewhere must find there.
static void arrive(X64 *m, uint32_t pc)
{
    const Regs *r = &m->regs;
    const RegAt *at = &r->at[pc];
    if (at->spans == NOWHERE && at->jump_from == NOWHERE)
    {
        return; // (nobody asks where it is)
    }
    X64Label *l = &m->label[pc];
    *l = (X64Label){(uint32_t)m->len, 0, 0, NOWHERE};
    // (first what was in a register already: what is written here may take the same one)
    for (uint32_t e = 0; at->jump_from != NOWHERE && e < machine.n; e++)
    {
        const uint32_t n = m->active[machine.order[e]];
        const RegSpan *s = n == NOWHERE ? NULL : &r->span[n];
        if (!s || s->from >= pc || s->to < pc || r->val[s->val].slot == NOWHERE ||
            (at->jump_from >= s->from && at->jump_to <= s->to))
        {
            continue;
        }
        ins(m, WIDE, OP_MOV, s->reg, slot(r->val[s->val].slot));
        l->from = s->from > l->from ? s->from : l->from;
        l->to = s->to < l->to ? s->to : l->to;
    }
    for (int load = 1; load >= 0; load--)
    {
        for (uint32_t n = at->spans; n != NOWHERE; n = r->span[n].next)
        {
            const RegSpan *s = &r->span[n];
            if (s->load != load)
            {
                continue;
            }
            m->in[s->val] = s->reg;
            if (s->reg == REG_NONE)
            {
                continue;
            }
            m->active[s->reg] = n;
            if (load)
            {
                ins(m, WIDE, OP_MOV, s->reg, slot(r->val[s->val].slot));
                l->from = s->from > l->from ? s->from : l->from;
                l->to = s->to < l->to ? s->to : l->to;
            }
        }
    }
    l->loaded = (uint32_t)m->len;
}

enum
{
    INST_MAX = 384, // no instruction becomes more bytes than this, with what is loaded for it
};

static void make_room(X64 *m, const MirFunc *f)
{
    const size_t need = ((size_t)f->len + 2) * INST_MAX;
    if (m->cap < need)
    {
        m->cap = 2 * need;
        m->code = renew(m->code, m->cap);
    }
    if (m->insts < f->len + 1)
    {
        m->insts = 2 * (f->len + 1);
        m->calls = renew(m->calls, m->insts * sizeof(X64Call));
        m->jumps = renew(m->jumps, m->insts * sizeof(X64Jump));
        m->label = renew(m->label, m->insts * sizeof(X64Label));
        m->is_target = renew(m->is_target, m->insts);
    }
    if (m->vals < f->nregs + 1)
    {
        m->vals = 2 * (f->nregs + 1);
        m->in = renew(m->in, m->vals);
    }
}

size_t x64_frame_most(const MirFunc *f)
{
    return ((size_t)f->nregs + f->len + 2) * 8 + f->nframe + 32;
}

void x64_end(X64 *m)
{
    free(m->code), free(m->calls), free(m->jumps), free(m->label), free(m->turned), free(m->moved);
    free(m->in), free(m->is_target);
    regs_end(&m->regs);
    *m = (X64){0};
}

int x64_make(X64 *m, const X64Program *p, const MirFunc *given, uint32_t fn)
{
    make_room(m, given);
    const MirFunc g = turned(m, given, fn), *f = &g;
    make_room(m, f);
    Regs *r = &m->regs;
    RegMachine here = machine;
    here.data = p->data, here.bss = p->bss;
    regs_plan(r, &here, f);
    m->f = f, m->p = p;
    m->memory = ((int64_t)r->nslots * 8 + 15) & ~(int64_t)15;
    m->size = m->memory + (((int64_t)f->nframe + 15) & ~(int64_t)15);
    m->len = m->ncalls = m->njumps = m->cold_at = 0;
    if (m->size > INT32_MAX / 2)
    {
        return 0;
    }
    memset(m->in, REG_NONE, f->nregs);
    memset(m->active, 0xff, sizeof(m->active));
    poison(m);
    if (!r->result) // the result, if none is given
    {
        ins(m, WIDE, 0xc7, 0, slot(0));
        put32(m, 0);
    }
    uint32_t nargs = 0, to_end = 0; // the `arg`s since the last call; who jumps to the end
    const MirInst *cold = NULL;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        arrive(m, pc);
        if (r->at[pc].skip)
        {
            continue;
        }
        const int d = mir_info[i->op].role[0] == MIR_ROLE_W ? target(m, i->d) : NO_REG;
        switch ((MirOp)i->op)
        {
        case MIR_const:
            number(m, d, (uint64_t)i->k);
            break;
        case MIR_data:
        case MIR_bss:
            number(m, d, (i->op == MIR_data ? p->data : p->bss) + (uint64_t)i->k);
            break;
        case MIR_move:
            value_to(m, d, i->a);
            break;
        case MIR_add:
            sum(m, i, d);
            break;
        case MIR_addi:
            add_number(m, d, i->a, i->k);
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
                if (!by_stencil(m, i, nargs))
                {
                    return 0;
                }
                continue;
            }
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
            if (r->at[pc].fused) // (the jump after it is this one)
            {
                to_end += i[1].k == f->len;
                jump(m, i[1].op == MIR_br_if ? condition : condition ^ 1, (uint32_t)i[1].k, pc + 1);
                continue;
            }
            ins(m, BYTES, 0x0f90 | condition, 0, in_reg(RAX));
            ins(m, BYTES, 0x0fb6, d, in_reg(RAX));
            break;
        }
        case MIR_br_if:
        case MIR_br_ifz:
        case MIR_br_geu:
            to_end += i->k == f->len;
            jump(m, compared(m, i), (uint32_t)i->k, pc);
            continue;
        case MIR_jump:
            if (i->k == f->len && r->result)
            {
                if (!result_before(m, pc))
                {
                    number(m, RAX, 0);
                }
                ret(m);
                continue;
            }
            to_end += i->k == f->len;
            jump(m, ALWAYS, (uint32_t)i->k, pc);
            continue;
        case MIR_load:
        case MIR_ld8u:
        case MIR_ld8s:
        case MIR_ld16u:
        case MIR_ld16s:
        case MIR_ld32u:
        case MIR_ld32s:
            loaded(m, i, d);
            break;
        case MIR_store:
        case MIR_st8:
        case MIR_st16:
        case MIR_st32:
            stored(m, i);
            continue;
        case MIR_arg:
        {
            const Place to = at_reg(RDI, m->size + 8 * (int64_t)++nargs);
            int64_t k;
            if (number_of(m, i->a, &k) && regs_fits(k))
            {
                ins(m, WIDE, 0xc7, 0, to);
                put32(m, (uint32_t)k);
                continue;
            }
            ins(m, WIDE, OP_MOV_TO, value_in(m, RAX, i->a), to);
            continue; // (the others are given them)
        }
        case MIR_stack: // (no call was made yet: the arguments of this one are not touched)
            if (cold)
            {
                return 0;
            }
            number(m, RAX, p->limit - (uint64_t)m->size);
            ins(m, WIDE, OP_CMP, RDI, in_reg(RAX));
            byte(m, 0x0f), byte(m, 0x80 | IF_ABOVE);
            m->cold_at = (uint32_t)m->len, cold = i;
            put32(m, 0);
            continue;
        case MIR_call:
        {
            uint32_t end;
            if (i->b == 1 && mir_tail_at(f, pc, &end) && r->at[pc + 1].jump_from == NOWHERE &&
                (end == f->len || r->at[end].jump_from == NOWHERE))
            {
                for (uint32_t q = 1; q <= nargs; q++) // (this frame becomes the callee's)
                {
                    ins(m, WIDE, OP_MOV, RAX, at_reg(RDI, m->size + 8 * (int64_t)q));
                    ins(m, WIDE, OP_MOV_TO, RAX, slot(q));
                }
                open_call(m, 0xe9, (uint32_t)i->k);
                pc = end - (end == f->len); // (its result is not brought here)
            }
            else
            {
                call(m, i);
            }
            nargs = 0;
            continue;
        }
        case MIR_callg:
        case MIR_callf:
            guarded_call(m, i);
            nargs = 0;
            continue;
        case MIR_copy:
        case MIR_zero:
            regs_after(i) == LEAVES_ALL ? copied(m, i) : help(m, i, -1);
            continue;
        case MIR_trap:
        case MIR_hold:
            help(m, i, 0);
            continue;
        case MIR_trap_str:
        case MIR_hold_str:
            help(m, i, nargs / 2);
            nargs = 0;
            continue;
        default:
            if (!p->help[i->op])
            {
                fprintf(stderr, "modal3: unsupported: %s in machine code\n", mir_info[i->op].name);
                return 0;
            }
            help(m, i, -1);
            nargs = i->op == MIR_sys ? 0 : nargs;
            continue;
        }
        written(m, i->d, d);
    }
    if (r->result && result_before(m, f->len))
    {
        ret(m);
    }
    m->label[f->len] = (X64Label){(uint32_t)m->len, (uint32_t)m->len, 0, NOWHERE};
    if (r->result)
    {
        if (to_end || !(result_before(m, f->len) || (f->len && f->code[f->len - 1].op == MIR_jump)))
        {
            number(m, RAX, 0);
            ret(m);
        }
    }
    else
    {
        ins(m, WIDE, OP_MOV, RAX, slot(0));
        ret(m);
    }
    if (cold)
    {
        const uint32_t by = (uint32_t)(m->len - m->cold_at - 4);
        memcpy(m->code + m->cold_at, &by, 4);
        help(m, cold, 0);
    }
    for (uint32_t j = 0; j < m->njumps; j++)
    {
        const X64Jump *x = &m->jumps[j];
        const uint32_t by = where(m, x->to, x->from) - (x->at + 4);
        memcpy(m->code + x->at, &by, 4);
    }
    return 1;
}
