// inside.h: what the files of the gate share. Not for who uses the library.
#ifndef TEAR_TAPE_INSIDE_H
#define TEAR_TAPE_INSIDE_H

#include "tear/tape/gate.h"

// Room for one more in an array of the step's memory.
#define GATE_ROOM(g, T, field, count, cap_)                                                        \
    do                                                                                             \
    {                                                                                              \
        if ((count) == (cap_))                                                                     \
        {                                                                                          \
            uint32_t more_ = (cap_) ? (cap_) * 2 : 64;                                             \
            (field) = gate_grown((g)->at, (field), sizeof(T) * (count), sizeof(T) * (more_));      \
            (cap_) = more_;                                                                        \
        }                                                                                          \
    } while (0)
void *gate_grown(TearAt *at, const void *was, size_t used, size_t size);

uint32_t gate_raw(Gate *g, TearLine d); // the line, and nothing else
uint32_t gate_put(Gate *g, int op, int ty, int cc, uint32_t a, int imm, int64_t b);
void gate_use(Gate *g, TearRef r);       // somebody reads it here
TearRef gate_as_ref(Gate *g, GateVal v); // a number gets a line
uint32_t gate_new_var(Gate *g, int ty);
void gate_write(Gate *g, uint32_t var, GateVal v, int first);
void gate_choose(Gate *g, GateVal c, const uint32_t *var, const TearRef *v, uint32_t n);
void gate_claim(Gate *g, TearClaim c);
GateVal gate_whole(Gate *g, GateVal v);

void loop_open(Gate *g);
void loop_close(Gate *g, int counts);
void gate_lanes(Gate *g, uint32_t var, uint32_t from, uint32_t count);

static inline void gate_aim(Gate *g, uint32_t label) // one more jumps to it
{
    if (!g->aimed[label])
    {
        g->first[label] = g->t.n - 1;
    }
    g->aimed[label] = (uint8_t)(g->aimed[label] + (g->aimed[label] < 255));
}

// Where to stop going up, for who looks for a line that reads r: it is after what it reads.
static inline uint32_t gate_after(uint32_t stop, TearRef r)
{
    return ref_is_var(r) || ref_is_place(r) || r < stop ? stop : r + 1;
}

// Going up from a place, line by line: was line i made on every way to there? What is between a
// label and the first jump to it may have been jumped over. *sure: the line above which all was.
static inline int gate_sure(const Gate *g, uint32_t i, uint32_t *sure)
{
    const TearLine *d = &g->t.line[i];
    if (d->op == OP_LABEL && g->first[d->a] < *sure)
    {
        *sure = g->first[d->a];
    }
    return i < *sure && !(i >= g->twice_from && i < g->twice_to);
}

static inline int fits32(int64_t v)
{
    return v == (int32_t)v;
}
static inline int log2_of(int64_t v) // -1: it is not a power of two
{
    return v > 0 && !(v & (v - 1)) ? __builtin_ctzll((uint64_t)v) : -1;
}
static inline uint32_t gate_born(const TearTape *t, TearRef r)
{
    return ref_is_var(r) ? t->var[r & REF_MASK].born : r;
}

#endif
