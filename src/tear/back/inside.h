// inside.h: what the files of the backward share. Not for who uses the library.
#ifndef TEAR_BACK_INSIDE_H
#define TEAR_BACK_INSIDE_H

#include "tear/back/x64.h"

// Where a value is: a register (0 to 15), a word of the frame, or a word that the caller gave.
enum
{
    NONE = -1, // nobody below reads it
    WORD = 16, // ... and how many words above the end of the frame
    GIVEN = 1 << 30,
    ARG_REGS = 6,
    PLACES = 13, // registers a value may live in
};

typedef struct
{
    TearRef ref;
    int reg, home;
} Moved;

// A loop being written. What it needs and lives in the frame may have a register while it runs
// (pull), and what it never reads may leave its own for that (push).
typedef struct
{
    Moved pull[PLACES], push[PLACES];
    int npull, npush;
    uint32_t patch[4]; // the jumps to its top, which is not written yet
    int npatch, near;  // near: they are of one byte, since its lines are few
} InLoop;

typedef struct // a jump to an instruction that stops
{
    TearStop stop;
    int near;
} Cold;

typedef struct
{
    uint32_t at, a, n; // the field; the bytes in the text of the tape
} Said;

typedef struct
{
    int to, from; // from NONE: the number k
    int64_t k;
} Move;

typedef struct
{
    Code c;
    TearAt *at;
    const TearTape *t;
    int plain;
    int far, missed; // missed: a jump of one byte did not reach; far: so no jump up is of one
    uint32_t here;   // the line being written
    int *line, *var; // where each value is
    uint8_t *full;   // of each line: somebody reads more than its low bits, so it is made whole
    uint32_t *label; // where each is written
    TearRef owner[16];
    uint32_t free, used;   // registers, a bit for each
    uint32_t words, area;  // of the frame: how many so far; how many before the values
    uint32_t *area_at;     // the byte where each area begins
    uint8_t *idle;         // of each area: it is written, and nobody reads it (NULL: none is)
    uint32_t calls;        // of those of the tape, how many are above this place
    uint32_t wrap;         // as in the tape (0: the frame is made at the entry)
    uint32_t saved, frame; // as they were the last time: what is given back, and the words
    int above;             // this code runs before the frame is made
    int no_wrap;           // ... and it needed one
    uint32_t tail;         // the line of a call that became a jump
    InLoop *loop;
    uint32_t nloop, loop_cap;
    Cold *cold;
    TearStop *stop; // the instructions that stop
    uint32_t ncold, cold_cap, nstop, stop_cap;
    Said *said;
    uint32_t nsaid, said_cap;
    uint32_t *again; // the jumps to where the body begins
    uint32_t nagain, again_cap;
    TearMark *mark;
} Back;

#define BACK_ROOM(b, T, field, count, cap_)                                                        \
    do                                                                                             \
    {                                                                                              \
        if ((count) == (cap_))                                                                     \
        {                                                                                          \
            uint32_t more_ = (cap_) ? (cap_) * 2 : 16;                                             \
            T *to_ = TEAR_TEMP((b)->at, T, more_);                                                 \
            if (count)                                                                             \
            {                                                                                      \
                memcpy(to_, (field), sizeof(T) * (count));                                         \
            }                                                                                      \
            (field) = to_;                                                                         \
            (cap_) = more_;                                                                        \
        }                                                                                          \
    } while (0)

// How many lines are, almost always, fewer than 128 bytes. (If they are not, all is written again.)
#define NEAR_LINES 18

#define BIT(r) (1u << (r))
#define SAVED (BIT(RBX) | BIT(RBP) | BIT(R12) | BIT(R13) | BIT(R14) | BIT(R15)) // a call gives back
#define ANY (0xffffu & ~(BIT(RAX) | BIT(RDX) | BIT(RSP)))
#define NOBODY UINT32_MAX
extern const uint8_t back_args[ARG_REGS], back_order[PLACES];

static inline int *place_of(Back *b, TearRef r)
{
    return ref_is_var(r) ? &b->var[r & ~REF_VAR] : &b->line[r];
}

static inline int in_register(int place)
{
    return place >= 0 && place < WORD;
}

static inline int new_word(Back *b)
{
    b->no_wrap |= b->above;
    return WORD + (int)b->words++;
}

static inline void own(Back *b, int reg, TearRef r)
{
    b->free &= ~BIT(reg);
    b->used |= BIT(reg);
    b->owner[reg] = r;
    *place_of(b, r) = reg;
}

static inline TearStop site_of(const TearLine *site)
{
    return (TearStop){0, site->a, line_low(site), (int32_t)line_high(site)};
}

// ---- work.c ----
// The place of r, for who reads it: the one it has, or, the first time, one for its whole life.
// want: the best register for it (NONE: any); avoid: a bit for each that it may not have.
int back_touch(Back *b, TearRef r, int want, uint32_t avoid);
void back_leave(Back *b, TearRef r); // above here it is not there

// op reg, place
void op_at(Back *b, int wide, int op, int reg, int place);
void back_move(Back *b, int to, int from);
Mem back_memory(Back *b, TearRef place, int64_t up); // a place of the data or of the frame

void back_op_number(Back *b, int wide, int which, int place,
                    int64_t k); // add, and, sub, cmp: K_ADD...
void back_number(Back *b, int to, int64_t k);
void back_moves(Back *b, Move *m, int n); // all at once
int back_condition(int cc, int ty);       // of the processor, for the relation cc
void back_compare(Back *b, const TearLine *d,
                  int borrowed);                // `borrowed`: the best register for a (NONE: any)
void back_stop_if(Back *b, int cc, TearStop s); // to an instruction that stops
void back_stops(Back *b, TearStop s); // the processor may refuse the instruction just written
Mem back_base(Back *b, TearRef r, int64_t up, int spare, int *from);
void back_operation(Back *b, uint32_t i);
void back_load(Back *b, uint32_t i);
void back_store(Back *b, const TearLine *d);
void back_store_at(Back *b, const TearLine *d);
void back_zero(Back *b, const TearLine *d);

void back_lanes(Back *b, uint32_t i); // lanes_x64.c

#endif
