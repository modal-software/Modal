// x64.h: the instructions of x86-64 that the backward writes, each once, and how one is written:
// from its last byte to its first, since the code grows down.
#ifndef TEAR_BACK_X64_H
#define TEAR_BACK_X64_H

#include "tear/back/back.h"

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
    NO_REG = -1, // no base, no index
    RIP = -2,    // a base: from the end of the instruction
};

//  X(name, its bytes, as text). A name with _TO writes the place, and the others the register;
//  _K has a number after it, and which operation it is goes where the register does.
#define X64_OPS(X)                                                                                 \
    X(ADD, 0x03, "add")                                                                            \
    X(SUB, 0x2b, "sub")                                                                            \
    X(CMP, 0x3b, "cmp")                                                                            \
    X(CMP_TO, 0x39, "cmp")                                                                         \
    X(XOR_TO, 0x31, "xor")                                                                         \
    X(TEST, 0x85, "test")                                                                          \
    X(IMUL, 0x0faf, "imul")                                                                        \
    X(IMUL_K8, 0x6b, "imul")                                                                       \
    X(IMUL_K, 0x69, "imul")                                                                        \
    X(MOV, 0x8b, "mov")                                                                            \
    X(MOV_TO, 0x89, "mov")                                                                         \
    X(MOV_TO8, 0x88, "mov")                                                                        \
    X(MOV_TO_K, 0xc7, "mov")                                                                       \
    X(MOV_TO8_K, 0xc6, "mov")                                                                      \
    X(LEA, 0x8d, "lea")                                                                            \
    X(MOVZX8, 0x0fb6, "movzx")                                                                     \
    X(MOVZX16, 0x0fb7, "movzx")                                                                    \
    X(MOVSX8, 0x0fbe, "movsx")                                                                     \
    X(MOVSX16, 0x0fbf, "movsx")                                                                    \
    X(MOVSXD, 0x63, "movsxd")                                                                      \
    X(ARITH_K8, 0x83, "add or and sub cmp")                                                        \
    X(ARITH_K, 0x81, "add or and sub cmp")                                                         \
    X(SHIFT_K, 0xc1, "shl shr sar")                                                                \
    X(UNARY, 0xf7, "neg mul div idiv")                                                             \
    X(PUSH_FROM, 0xff, "push")                                                                     \
    X(POP_TO, 0x8f, "pop")                                                                         \
    X(SETCC, 0x0f90, "set")                                                                        \
    X(CMOV, 0x0f40, "cmov")                                                                        \
    X(MOVUPS_TO, 0x0f11, "movups")                                                                 \
    X(XORPS, 0x0f57, "xorps")                                                                      \
    X(MOVD, 0x0f6e, "movd")                                                                        \
    X(MOVD_TO, 0x0f7e, "movd")                                                                     \
    X(MOVDQ, 0x0f6f, "movdq")                                                                      \
    X(MOVDQ_TO, 0x0f7f, "movdq")                                                                   \
    X(PADDD, 0x0ffe, "paddd")                                                                      \
    X(PSUBD, 0x0ffa, "psubd")                                                                      \
    X(PADDQ, 0x0fd4, "paddq")                                                                      \
    X(PMULUDQ, 0x0ff4, "pmuludq")                                                                  \
    X(PCMPEQD, 0x0f76, "pcmpeqd")                                                                  \
    X(PCMPGTD, 0x0f66, "pcmpgtd")                                                                  \
    X(PAND, 0x0fdb, "pand")                                                                        \
    X(PANDN, 0x0fdf, "pandn")                                                                      \
    X(PXOR, 0x0fef, "pxor")                                                                        \
    X(PUNPCKLDQ, 0x0f62, "punpckldq")                                                              \
    X(PUNPCKHDQ, 0x0f6a, "punpckhdq")                                                              \
    X(PSHUFD_K, 0x0f70, "pshufd")                                                                  \
    X(PSHIFTD_K, 0x0f72, "psrld pslld")                                                            \
    X(PSHIFTQ_K, 0x0f73, "psrlq psllq")

enum
{
#define X(name, bytes, text) X_##name = bytes,
    X64_OPS(X)
#undef X
    // which one, where the register would go:
    K_ADD = 0,
    K_AND = 4,
    K_SUB = 5,
    K_CMP = 7,
    K_SHL = 4,
    K_SHR = 5,
    K_SAR = 7,
    K_NEG = 3,
    K_DIV = 6,
    K_IDIV = 7,
    K_PUSH = 6,
    // the conditions, as the bytes number them (^ 1: the opposite)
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

// The code being written. A place in it is told by how far it is from the end, which does not
// change when the memory grows.
typedef struct
{
    uint8_t *now, *start, *end;
    TearHole *hole;
    uint32_t nhole, hole_cap;
    TearAt *at;
} Code;

void code_grow(Code *c);
void code_hole(Code *c, int kind, uint64_t who, int64_t add); // the 4 bytes at `now`

static inline uint32_t code_done(const Code *c)
{
    return (uint32_t)(c->end - c->now);
}
#define CODE_ROOM 512 // no line of the tape becomes more bytes than this without asking for more
static inline void code_room(Code *c)
{
    if (c->now - c->start < CODE_ROOM)
    {
        code_grow(c);
    }
}

static inline void byte(Code *c, int b)
{
    *--c->now = (uint8_t)b;
}
static inline void four(Code *c, int64_t v)
{
    int32_t x = (int32_t)v;
    c->now -= 4;
    memcpy(c->now, &x, 4);
}
static inline void code_patch(Code *c, uint32_t field, uint32_t to) // the 4 bytes: a jump to there
{
    int32_t x = (int32_t)(field - 4) - (int32_t)to;
    memcpy(c->end - field, &x, 4);
}

static inline int code_reaches(uint32_t field, uint32_t to) // with one byte?
{
    return (int32_t)(to - (field - 1)) <= 128 && to >= field;
}
static inline void code_patch_near(Code *c, uint32_t field, uint32_t to) // the one byte
{
    c->end[-(ptrdiff_t)field] = (uint8_t)(field - 1 - to);
}
// A jump up, to what is not written yet: gives where its field is.
static inline uint32_t jump_up(Code *c, int cc, int near)
{
    if (near)
    {
        byte(c, 0);
    }
    else
    {
        four(c, 0);
    }
    const uint32_t field = code_done(c);
    if (cc == ALWAYS)
    {
        byte(c, near ? 0xeb : 0xe9);
        return field;
    }
    byte(c, (near ? 0x70 : 0x80) | cc);
    if (!near)
    {
        byte(c, 0x0f);
    }
    return field;
}

static inline void rex(Code *c, int wide, int reg, int index, int base, int bytes)
{
    int r = (wide != 0) << 3 | (reg > 7) << 2 | (index > 7) << 1 | (base > 7);
    if (r || (bytes && (reg > 3 || base > 3))) // (the low byte of rsi, rdi and rbp needs one)
    {
        byte(c, 0x40 | r);
    }
}
static inline void opcode(Code *c, int op)
{
    byte(c, op & 255);
    if (op > 255)
    {
        byte(c, op >> 8);
    }
}

// op reg, reg
static inline void op_reg(Code *c, int wide, int op, int reg, int rm)
{
    byte(c, 0xc0 | (reg & 7) << 3 | (rm & 7));
    opcode(c, op);
    rex(c, wide, reg, 0, rm, op == X_MOVZX8 || op == X_MOVSX8 || op == X_MOV_TO8);
}

typedef struct
{
    int base, index, scale; // base: a register, NO_REG (a low address) or RIP
    int32_t up;
    int8_t hole; // -1: none
    uint64_t who;
} Mem;

// op reg, [memory]. `after`: how many bytes of the instruction come after the address.
void op_mem(Code *c, int wide, int op, int reg, Mem m, int after, int prefix);

// The four bytes in front: 66 or f3, and the registers of 16 bytes.
static inline void sse(Code *c, int prefix, int op, int reg, int rm)
{
    byte(c, 0xc0 | (reg & 7) << 3 | (rm & 7));
    opcode(c, op);
    rex(c, 0, reg, 0, rm, 0);
    if (prefix)
    {
        byte(c, prefix);
    }
}
static inline void sse_k(Code *c, int op, int reg, int rm, int k)
{
    byte(c, k);
    sse(c, 0x66, op, reg, rm);
}

void lea(Code *c, int wide, int d, int base, int index, int scale, int64_t up);
void number_to(Code *c, int reg, int64_t k);
void jump_to(Code *c, int cc, uint32_t to); // to what is written already

#endif
