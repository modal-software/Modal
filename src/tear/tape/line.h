// line.h: the tape: what a function does, one line of 16 bytes after another. It is the only form
// between a text and the machine code. It answers: what does each line do, what does it read, and
// what may it change?
//
// A line is read by its place on the tape (a ref); so is a variable, which is what more than one
// line may write. No line has an address: memory is told by its place (a piece of the program's
// data, or of the function's frame) and how far into it, and where the places are is for the finish
// and the backward to say.
#ifndef TEAR_TAPE_LINE_H
#define TEAR_TAPE_LINE_H

#include <stddef.h>
#include <stdint.h>

//  T(name, bits, signed)
#define TEAR_TYPES(T)                                                                              \
    T(NIL, 0, 0)                                                                                   \
    T(BOOL, 8, 0)                                                                                  \
    T(U8, 8, 0)                                                                                    \
    T(U16, 16, 0)                                                                                  \
    T(U32, 32, 0)                                                                                  \
    T(U64, 64, 0)                                                                                  \
    T(I8, 8, 1)                                                                                    \
    T(I16, 16, 1)                                                                                  \
    T(I32, 32, 1)                                                                                  \
    T(I64, 64, 1)

typedef enum
{
#define T(name, bits, sign) TY_##name,
    TEAR_TYPES(T)
#undef T
    TY_COUNT
} TearType;

extern const uint8_t tear_bits[TY_COUNT], tear_signed[TY_COUNT];
extern const char *const tear_type_name[TY_COUNT];

// The operations, each written once: what the gate folds, what the walk does and what the backward
// is tested against are these same lines.
//   P(name, does it commute, the value of A and B; S: is the type signed)
#define TEAR_PURE(P)                                                                               \
    P(ADD, 1, (int64_t)((uint64_t)A + (uint64_t)B))                                                \
    P(SUB, 0, (int64_t)((uint64_t)A - (uint64_t)B))                                                \
    P(MUL, 1, (int64_t)((uint64_t)A * (uint64_t)B))                                                \
    P(DIV, 0,                                                                                      \
      !S        ? (int64_t)((uint64_t)A / (uint64_t)B)                                             \
      : B == -1 ? (int64_t)(0 - (uint64_t)A)                                                       \
                : A / B)                                                                           \
    P(SHL, 0, (int64_t)((uint64_t)A << (B & 63)))                                                  \
    P(SHR, 0, (int64_t)((uint64_t)A >> (B & 63)))                                                  \
    P(EQ, 1, A == B)                                                                               \
    P(NE, 1, A != B)                                                                               \
    P(LT, 0, S ? A < B : (uint64_t)A < (uint64_t)B)                                                \
    P(GE, 0, S ? A >= B : (uint64_t)A >= (uint64_t)B)                                              \
    P(LE, 0, S ? A <= B : (uint64_t)A <= (uint64_t)B)                                              \
    P(GT, 0, S ? A > B : (uint64_t)A > (uint64_t)B)

// The other lines.
//   L(name, which of its fields are refs)
// READS_A: `a`. READS_B: the low half of `b`, unless `imm`, when it is a number. READS_LOW: the low
// half of `b`, always. READS_HIGH: the high half of `b`.
#define TEAR_LINES(L)                                                                              \
    L(CONST, 0)                   /* b: the number */                                              \
    L(PARAM, 0)                   /* a: which */                                                   \
    L(LOAD, READS_A)              /* a: a place or an address, b: how far into it */               \
    L(STORE, READS_A | READS_B)   /* a: as LOAD; b: the value, and how far above it */             \
    L(LOADX, READS_A | READS_LOW) /* a: the index; b: the place, and how far above it */           \
    L(STOREX, READS_A | READS_B | READS_HIGH) /* a: the index; b: the value, and the place */      \
    L(ADDR, READS_A)                          /* the address: a, b as LOAD */                      \
    L(TEXT, 0)                  /* the address of bytes of the tape: a, and b of them */           \
    L(FUNC, 0)                  /* the address of a function: b, as in CALL */                     \
    L(BOUND, READS_A | READS_B) /* stops if a >= b, with no sign; SITE comes next */               \
    L(SITE, 0)      /* where the line above may stop: a: why, b: the place, and a number */        \
    L(VAR, 0)       /* the variable a begins, with no value */                                     \
    L(SET, READS_B) /* the variable a is b; cc 1: its first value */                               \
    L(CMP, READS_A | READS_B)    /* a and b are compared, for the JF or the CSETs below */         \
    L(JF, 0)                     /* goes to the label a if the relation cc does not hold */        \
    L(JUMP, 0)                   /* goes to the label a */                                         \
    L(LABEL, 0)                  /* a: which; b: how many jump to it, 255 for more */              \
    L(CSET, READS_A | READS_LOW) /* the variable a is b if the relation cc holds */                \
    L(HEAD, 0)                   /* a loop begins; b: its TOP, when it has a condition */          \
    L(TOP, 0)                    /* its body begins */                                             \
    L(KEEP, READS_A)             /* the loop below needs a from outside, to its end */             \
    L(NEXT, READS_B)             /* the variable a is b: leave; else a = a + 1. cc 1: b is the */  \
                                 /* first one that is not wanted, and not the last that is */      \
    L(BACK, 0)                   /* to the HEAD a; b: how many KEEP are above; cc 1: it counts */  \
    L(ZERO, READS_A)             /* b bytes of the frame, at the place a, are 0 */                 \
    L(ARG, READS_B)              /* b: the next value for the call below */                        \
    L(CALL, 0)                   /* a: how many ARG are above; b: who, as the guest says it */     \
    L(SYSCALL, 0)                /* a: as CALL; the first is which, and the system answers */      \
    L(WAIT, 0)                   /* as CALL; and here the function may be put aside */             \
    L(AGAIN, 0)                  /* the a ARG above are the parameters, and the body begins */     \
    L(RET, READS_B)              /* cc 1: b is what it gives */                                    \
    L(LANE, 0)                   /* one line of a LANES (lanes.c) */                               \
    L(LANES, 0) /* the a LANE above, for b elements, four at once; ty: of the sum it gives */

typedef enum
{
#define P(name, commutes, value) OP_##name,
    TEAR_PURE(P)
#undef P
#define L(name, reads) OP_##name,
    TEAR_LINES(L)
#undef L
        OP_COUNT,
    OP_PURE = OP_CONST, // below this one: a operation, its result depends only on a and b
} TearOp;

enum
{
    READS_A = 1,
    READS_B = 2,
    READS_LOW = 4,
    READS_HIGH = 8,
};

extern const char *const tear_op_name[OP_COUNT];
extern const uint8_t tear_reads[OP_COUNT], tear_commutes[OP_PURE];

// `imm`: the low half of b (of a pure line, all of it) is a number and not a ref; it fits in 32
// bits. A DIV has in cc what is known of its divisor: 1: not 0; 2: not -1 either.
typedef struct
{
    uint8_t op, ty, imm, cc;
    uint32_t a;
    int64_t b;
} TearLine;

// A ref: a line, a variable, or a place in memory.
typedef uint32_t TearRef;
#define REF_VAR 0x80000000u   // and which variable
#define REF_DATA 0x40000000u  // and which piece of the program's data
#define REF_FRAME 0x20000000u // and which area of the frame
#define REF_MASK 0x1fffffffu

static inline int ref_is_var(TearRef r)
{
    return r >> 31;
}
static inline int ref_is_place(TearRef r)
{
    return !(r & REF_VAR) && (r & (REF_DATA | REF_FRAME));
}

static inline int64_t line_two(uint32_t low, uint32_t high) // the two halves of b
{
    return (int64_t)((uint64_t)high << 32 | low);
}
static inline uint32_t line_low(const TearLine *d)
{
    return (uint32_t)d->b;
}
static inline uint32_t line_high(const TearLine *d)
{
    return (uint32_t)((uint64_t)d->b >> 32);
}

typedef struct
{
    uint32_t born;   // the line that gives it its first value
    uint32_t weight; // how many read it, those in a loop for more
    uint64_t most;   // (bounded) it is never more than this
    uint8_t ty, bounded;
} TearVar;

typedef struct
{
    TearLine *line;
    uint32_t *weight; // of each line, as in TearVar
    TearVar *var;
    uint32_t *call; // the lines after which only the registers a call gives back are the same
    uint32_t *area; // of the frame: the bytes of each, a multiple of 16
    char *text;     // what TEXT reads
    uint32_t n, nvar, ncall, narea, ntext, nlabel;
    uint32_t params, crossing, given; // crossing: values a call finds alive; given: the most ARG
    uint32_t wrap;                    // a LABEL: what is above it needs no frame (0: none)
    uint32_t waits;                   // how many of the calls are a WAIT
    uint8_t ret;                      // the type of what it gives
    uint8_t again;                    // it has an AGAIN
    uint8_t escapes;                  // the address of a place of the frame was taken
} TearTape;

int64_t tear_fit(int ty, int64_t v); // v, cut to the type and as wide as 64 bits
int64_t tear_value(int op, int ty, int64_t a, int64_t b);
int tear_flip(int cc);   // a cc b is b flip(cc) a
int tear_negate(int cc); // the relation that holds when cc does not

// Where line d says what it reads: the fields that are lines or variables. Gives how many, at most
// 3.
int tear_refs(TearLine *d, uint32_t *at[3]);
// May line w, that comes after the load r, change what r reads?
int tear_spoils(const TearTape *t, const TearLine *w, const TearLine *r);
// The variable that line d writes (UINT32_MAX: none).
static inline uint32_t tear_writes(const TearLine *d)
{
    return d->op == OP_SET || d->op == OP_NEXT || d->op == OP_VAR ? d->a
           : d->op == OP_CSET                                     ? d->a & ~REF_VAR
                                                                  : UINT32_MAX;
}

struct TearAt;
TearTape *tear_tape_keep(struct TearAt *a, const TearTape *t); // a copy of its own size, that stays
int tear_tape_same(const TearTape *a, const TearTape *b);
void tear_tape_show(const TearTape *t, void *file);

#endif
