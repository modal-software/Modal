// gate.c (v3): see gate.h.
//
// One pass forward. A block is read after every block that jumps to it from above, so what is known
// at its start is what the blocks that dominate it know, and that is asked where it is used: each
// fact has the block from which on it holds. Of what comes later only a loop needs to know: what it
// writes, before its first line is read (loop_scan).
//
// The new tape is written at its end, and nothing is moved in it. A line that goes before a loop,
// or to the entry, is written at the end too, and hangs in the list of that place; the lines get
// their order when all are there (gate_order), without those nobody reads.
#include "v3/mir/gate.h"

#include "v3/base/vec.h"
#include "v3/mir/known.h"

#include <string.h>

#define MEM (&regions[REGION_LOWER])
#define NONE UINT32_MAX

enum
{
    BRIEF_LINES = 48,  // a function of more lines is called, not copied
    BRIEF_KNOWN = 96,  // ... and one that is given a number, when it has more than this
    BRIEF_FRAME = 256, // ... or more bytes of memory of its own
    BRIEF_ARGS = 16,
    COPY_DEPTH = 3,    // a copy in a copy in a copy
    COPY_LINES = 1200, // what one function may take in, in all
    COPY_FRAME = 4096,
    SLOTS = 64,      // places of the frame that are told apart
    CELLS = 16,      // places of the memory whose value is known
    ZERO_KNOWN = 32, // bytes that are zeroed, and known to be zero
    WALK = 64,       // how far up a dominator is looked for
    PULL_DEPTH = 4,
};

typedef struct
{
    int64_t k;     // the number it is, when it is known
    uint64_t most; // it is no more than this
    uint32_t blk;  // the block from which on it is there
    int32_t at;    // the line that makes it (-1: it was given)
    uint32_t upto; // a value it never passes, unsigned (0: none)
    uint8_t known, slot,
        asks; // slot: it is an address in that place; asks: something was found of it later
} Val;

typedef struct
{
    uint32_t up, depth;
} Blk;

typedef struct
{
    int32_t first, last; // lines that hang here, by number (-1: none)
} List;

typedef struct
{
    uint32_t head, before; // its first block, and the one that enters it
    int32_t enter;         // the jump that does (-1: more than one way in)
    uint32_t end;          // the place of its last jump back, in the tape being read
    uint32_t parent;
    uint64_t slots; // what is written in it
    uint8_t others;
    List list;
} Loop;

typedef struct
{
    uint32_t n, up; // how many come to it; the block above them all
    int32_t first;  // the jump of the first of them
    uint32_t at;    // where it is, once it is there
} Lab;

typedef struct
{
    uint32_t lab, edge,
        loop_end; // 1 + the label here; 1 + the line that this jump became; the last jump back
} At;

typedef struct
{
    uint32_t op, a, b, val, blk;
    int64_t k;
} Fact;

typedef struct
{
    uint32_t base, val, blk;
    int32_t off;
    uint16_t size;
    uint8_t slot;
} Cell;

typedef struct
{
    int64_t off;
    uint8_t escaped, read;
} Slot;

typedef struct
{
    uint32_t edge, val; // where a function returns, and what
} Gives;

typedef struct Read Read;
struct Read
{
    const MirFunc *f;
    uint32_t fn;
    const Read *in;
    At *at;
    uint32_t *map;   // the value of each register
    uint8_t *inside; // of a loop being looked at: the slot of a register that is written in it
    uint32_t frame;  // where its memory is, in that of the function
    uint32_t depth;
    uint32_t loops; // how many were open around it
    uint32_t result;
    VEC(Gives) gives;
};

typedef struct
{
    const Read *r;
    uint32_t phi, pc; // a phi of the head of a loop: its operands from below are not there yet
} Later;

typedef struct
{
    const Read *r;
    uint32_t pc, lab; // a stop of a copied function: it is written after everything else
} Cold;

typedef struct
{
    uint8_t to, from; // a place of the frame, and the other that is copied there
} Moved;

typedef struct
{
    const GateFrom *from;
    VEC(MirInst) code;
    VEC(int32_t) next; // of a line that hangs in a list: the one after it; IN_PLACE
    VEC(int32_t) ops;
    VEC(Val) val;
    VEC(Blk) blk;
    VEC(Loop) loop;
    VEC(Lab) lab;
    VEC(Fact) fact;
    VEC(Later) later;
    VEC(Cold) cold;
    VEC(uint32_t) args;
    VEC(uint32_t) stack;   // the calls being read, for the tape of each
    uint32_t *find, finds; // 1 + a fact, by what it is of
    List entry;
    uint32_t cur, open; // the block, and the loop around it (NONE)
    uint32_t fp, frame,
        own; // own: the bytes of the function's own memory; the rest is of those copied
    uint32_t copied;
    Known *known; // what runs here (NULL: nothing did yet)
    Slot slot[SLOTS + 1];
    uint32_t nslots;
    Cell cell[CELLS];
    uint32_t ncells, next_cell;
    VEC(Moved) moved;
    uint8_t dead, wild; // wild: the frame is used in a way that no place of it is told apart
    uint8_t quiet;      // (what is being written hangs in no loop)
} Gate;

enum
{
    IN_PLACE = -2,
    // facts that are not of a line
    OF_TRUTH = MIR__COUNT, // is a not zero?
    OF_MOST,               // a is no more than k
    OF_SLOT,               // the place at k
};

// ---- values, facts ------------------------------------------------------------------------------

static uint32_t val_new(Gate *g, int32_t at, uint32_t blk)
{
    VEC_PUSH(MEM, &g->val, ((Val){.most = UINT64_MAX, .at = at, .blk = blk}));
    return g->val.len - 1;
}

static uint32_t line(Gate *g, MirOp op, uint32_t d, uint32_t a, uint32_t b, int64_t k)
{
    VEC_PUSH(MEM, &g->code, ((MirInst){(uint16_t)op, (int32_t)d, (int32_t)a, (int32_t)b, k}));
    VEC_PUSH(MEM, &g->next, IN_PLACE);
    return g->code.len - 1;
}

static void hang(Gate *g, List *l, uint32_t at)
{
    g->next.data[at] = -1;
    if (l->last >= 0)
    {
        g->next.data[l->last] = (int32_t)at;
    }
    else
    {
        l->first = (int32_t)at;
    }
    l->last = (int32_t)at;
}

static int over(const Gate *g, uint32_t x, uint32_t blk) // does block x dominate blk?
{
    if (x == 0 || x == blk)
    {
        return 1;
    }
    const Blk *b = g->blk.data;
    for (uint32_t n = 0; n < WALK && b[blk].depth > b[x].depth; n++)
    {
        blk = b[blk].up;
    }
    return blk == x;
}

static uint32_t above(const Gate *g, uint32_t x, uint32_t y) // the nearest that dominates both
{
    const Blk *b = g->blk.data;
    while (x != y)
    {
        if (b[x].depth >= b[y].depth)
        {
            x = b[x].up;
        }
        else
        {
            y = b[y].up;
        }
    }
    return x;
}

static uint32_t hash_of(uint32_t op, uint32_t a, uint32_t b, int64_t k)
{
    uint64_t h = ((uint64_t)op << 58) ^ ((uint64_t)a << 32) ^ b;
    h = (h ^ (uint64_t)k * 0x9E3779B97F4A7C15ull) * 0xD6E8FEB86659FD93ull;
    return (uint32_t)(h >> 32);
}

static uint32_t *place_of(Gate *g, uint32_t op, uint32_t a, uint32_t b, int64_t k)
{
    for (uint32_t h = hash_of(op, a, b, k);; h++)
    {
        uint32_t *at = &g->find[h & (g->finds - 1)];
        const Fact *f = &g->fact.data[*at - 1];
        if (!*at || (f->op == op && f->a == a && f->b == b && f->k == k))
        {
            return at;
        }
    }
}

static const Fact *fact_get(Gate *g, uint32_t op, uint32_t a, uint32_t b, int64_t k)
{
    const uint32_t at = *place_of(g, op, a, b, k);
    const Fact *f = at ? &g->fact.data[at - 1] : NULL;
    return f && over(g, f->blk, g->cur) ? f : NULL;
}

static void fact_at(Gate *g, uint32_t *at, const Fact *f)
{
    if (*at)
    {
        g->fact.data[*at - 1] = *f;
        return;
    }
    VEC_PUSH(MEM, &g->fact, *f);
    *at = g->fact.len;
}

static void fact_put(Gate *g, uint32_t op, uint32_t a, uint32_t b, int64_t k, uint32_t val,
                     uint32_t blk)
{
    if (2 * (g->fact.len + 1) > g->finds)
    {
        g->finds *= 4;
        g->find = REGION_ZNEW(MEM, uint32_t, g->finds);
        for (uint32_t i = 0; i < g->fact.len; i++)
        {
            const Fact *f = &g->fact.data[i];
            *place_of(g, f->op, f->a, f->b, f->k) = i + 1;
        }
    }
    fact_at(g, place_of(g, op, a, b, k), &(Fact){op, a, b, val, blk, k});
}

static const MirInst *made(const Gate *g, uint32_t v) // the line that makes v (NULL: it was given)
{
    const int32_t at = g->val.data[v].at;
    return at < 0 ? NULL : &g->code.data[at];
}

// A line of the entry: a number, or an address that is always the same.
static uint32_t always(Gate *g, MirOp op, uint32_t a, uint32_t b, int64_t k)
{
    const uint32_t at = *place_of(g, op, a, b, k);
    if (at)
    {
        return g->fact.data[at - 1].val;
    }
    const uint32_t v = val_new(g, (int32_t)g->code.len, 0);
    hang(g, &g->entry, line(g, op, v, a, 0, k));
    fact_put(g, op, a, b, k, v, 0);
    return v;
}

static uint32_t number(Gate *g, int64_t k)
{
    const uint32_t v = always(g, MIR_const, 0, 0, k);
    g->val.data[v].known = 1;
    g->val.data[v].k = k;
    g->val.data[v].most = (uint64_t)k;
    return v;
}

static uint64_t most(Gate *g, uint32_t v)
{
    const Val *x = &g->val.data[v];
    if (!x->asks)
    {
        return x->most;
    }
    const Fact *f = fact_get(g, OF_MOST, v, 0, 0);
    const uint64_t k = f ? (uint64_t)g->val.data[f->val].k : UINT64_MAX;
    return k < x->most ? k : x->most;
}

static void no_more(Gate *g, uint32_t v, uint64_t k)
{
    if (k < most(g, v) && !g->val.data[v].known)
    {
        const uint32_t n = number(g, (int64_t)k);
        fact_put(g, OF_MOST, v, 0, 0, n, g->cur);
        g->val.data[v].asks = 1;
    }
}

static uint64_t least(const Gate *g, uint32_t v)
{
    return g->val.data[v].known ? (uint64_t)g->val.data[v].k : 0;
}

// Is it so? (-1: it is not known.) Of eq, ltu and lts only: the others are these.
static int is_so(Gate *g, uint32_t op, uint32_t a, uint32_t b)
{
    const Val *x = &g->val.data[a], *y = &g->val.data[b];
    if (x->known && y->known)
    {
        return op == MIR_eq    ? x->k == y->k
               : op == MIR_ltu ? (uint64_t)x->k < (uint64_t)y->k
                               : x->k < y->k;
    }
    if (a == b)
    {
        return op == MIR_eq;
    }
    const uint64_t ma = most(g, a), mb = most(g, b);
    const uint32_t upto = g->val.data[a].upto;
    if (op == MIR_eq)
    {
        if (ma < least(g, b) || mb < least(g, a))
        {
            return 0;
        }
        const Fact *f = fact_get(g, MIR_eq, a < b ? a : b, a < b ? b : a, -1);
        return f ? (int)f->val : -1;
    }
    if (op == MIR_ltu)
    {
        if (ma < least(g, b))
        {
            return 1;
        }
        if (mb <= least(g, a))
        {
            return 0;
        }
    }
    const Fact *f = fact_get(g, op, a, b, -1);
    if (f)
    {
        return (int)f->val;
    }
    f = fact_get(g, op, b, a, -1);
    if (f && f->val)
    {
        return 0;
    }
    return op == MIR_ltu && upto && upto != b && is_so(g, op, upto, b) == 1 ? 1 : -1;
}

static int is_true(Gate *g, uint32_t v) // (not zero; -1: it is not known)
{
    const Fact *f = g->val.data[v].known ? NULL : fact_get(g, OF_TRUTH, v, 0, 0);
    return g->val.data[v].known ? g->val.data[v].k != 0 : f ? (int)f->val : -1;
}

// From here on it is.
static void it_is(Gate *g, uint32_t op, uint32_t a, uint32_t b, int so)
{
    const MirInst *i;
    switch (op)
    {
    case OF_TRUTH:
        fact_put(g, OF_TRUTH, a, 0, 0, (uint32_t)so, g->cur);
        if (!so)
        {
            no_more(g, a, 0);
        }
        i = made(g, a);
        if (i && ((i->op >= MIR_not && i->op <= MIR_leu)))
        {
            it_is(g, i->op, (uint32_t)i->a, (uint32_t)i->b, so);
        }
        break;
    case MIR_not:
        it_is(g, OF_TRUTH, a, 0, !so);
        break;
    case MIR_ne:
        it_is(g, MIR_eq, a, b, !so);
        break;
    case MIR_leu:
        it_is(g, MIR_ltu, b, a, !so);
        break;
    case MIR_les:
        it_is(g, MIR_lts, b, a, !so);
        break;
    case MIR_eq:
        fact_put(g, MIR_eq, a < b ? a : b, a < b ? b : a, -1, (uint32_t)so, g->cur);
        if (so)
        {
            no_more(g, a, most(g, b));
            no_more(g, b, most(g, a));
        }
        break;
    case MIR_ltu:
        fact_put(g, MIR_ltu, a, b, -1, (uint32_t)so, g->cur);
        if (!so)
        {
            no_more(g, b, most(g, a));
        }
        else if (most(g, b))
        {
            no_more(g, a, most(g, b) - 1);
        }
        break;
    case MIR_lts:
        fact_put(g, MIR_lts, a, b, -1, (uint32_t)so, g->cur);
        if (!so) // b <= a: a number that is not negative says that a is not
        {
            const uint32_t x = a;
            a = b, b = x;
        }
        if (g->val.data[a].known && g->val.data[a].k >= 0) // a <(=) b
        {
            no_more(g, b, INT64_MAX);
            fact_put(g, MIR_ltu, b, a, -1, 0, g->cur);
        }
        else if (most(g, a) <= INT64_MAX && most(g, b) <= INT64_MAX)
        {
            no_more(g, a, most(g, b));
        }
        break;
    default:
        break;
    }
}

// ---- the lines ----------------------------------------------------------------------------------

static uint32_t gate(Gate *g, MirOp op, uint32_t a, uint32_t b, int64_t k);

static int is_outside(const Gate *g, uint32_t v, const Loop *l)
{
    return g->val.data[v].blk < l->head;
}

// Worth a register for the whole loop? The others are part of an address, or as cheap as reading
// them.
static int is_work(const Gate *g, const MirInst *i)
{
    switch (i->op)
    {
    case MIR_mul:
        return !g->val.data[i->b].known ||
               ((uint64_t)g->val.data[i->b].k & ((uint64_t)g->val.data[i->b].k - 1));
    case MIR_divu: // (by zero it gives zero, and stops nothing: it may go before its check)
    case MIR_divs:
    case MIR_inv:
    case MIR_mulh:
    case MIR_shru:
    case MIR_add:
    case MIR_sub:
    case MIR_sext:
    case MIR_zext:
        return 1;
    default:
        return 0;
    }
}

static uint64_t ones(int64_t bits)
{
    return bits >= 64 ? UINT64_MAX : ((uint64_t)1 << bits) - 1;
}

// The most that the line can give, from the most that a and b are.
static uint64_t top_of(MirOp op, uint64_t a, uint64_t b, int64_t k, int64_t by)
{
    uint64_t top;
    switch (op)
    {
    case MIR_add:
        return __builtin_add_overflow(a, b, &top) ? UINT64_MAX : top;
    case MIR_addi:
        return k < 0 || __builtin_add_overflow(a, (uint64_t)k, &top) ? UINT64_MAX : top;
    case MIR_mul:
        return __builtin_mul_overflow(a, b, &top) ? UINT64_MAX : top;
    case MIR_divu:
        return a / (by ? (uint64_t)by : 1);
    case MIR_zext:
        return ones(k);
    case MIR_mulh:
        return (uint64_t)(((unsigned __int128)a * b) >> 64);
    case MIR_shru:
        return a;
    default:
        return UINT64_MAX;
    }
}

static int is_written(const Gate *g, const Loop *l, uint8_t slot) // slot 0: what is not only ours
{
    return !slot ? l->others : ((l->slots >> (slot - 1)) & 1) || g->slot[slot].off >= g->own;
}

// The same value, before the loop l (0: it is not to be had there).
static uint32_t pull(Gate *g, uint32_t v, uint32_t l, uint32_t depth)
{
    if (is_outside(g, v, &g->loop.data[l]))
    {
        return v;
    }
    const MirInst *at = made(g, v);
    if (!at || depth > PULL_DEPTH || mir_info[at->op].kind != MIR_KIND_VAL ||
        mir_info[at->op].fx & ~MIR_FX_RT || at->op == MIR_phi)
    {
        return 0;
    }
    MirInst i = *at;
    const MirInfo *mi = &mir_info[i.op];
    if (mi->role[1] == MIR_ROLE_R && !(i.a = (int32_t)pull(g, (uint32_t)i.a, l, depth + 1)))
    {
        return 0;
    }
    if (mi->role[2] == MIR_ROLE_R && !(i.b = (int32_t)pull(g, (uint32_t)i.b, l, depth + 1)))
    {
        return 0;
    }
    const Val was = g->val.data[v];
    const uint32_t d = val_new(g, (int32_t)g->code.len, g->loop.data[l].before);
    i.d = (int32_t)d;
    hang(g, &g->loop.data[l].list, line(g, (MirOp)i.op, d, (uint32_t)i.a, (uint32_t)i.b, i.k));
    g->val.data[d].most = top_of((MirOp)i.op, g->val.data[i.a].most, g->val.data[i.b].most, i.k,
                                 g->val.data[i.b].known ? g->val.data[i.b].k : 0);
    g->val.data[d].slot = was.slot;
    fact_put(g, i.op, (uint32_t)i.a, mi->role[2] == MIR_ROLE_R ? (uint32_t)i.b : 0, i.k, d,
             g->loop.data[l].before);
    return d;
}

// The outermost loop that the line can go before (NONE: it stays). Its operands are had there then.
static uint32_t way_out(Gate *g, MirInst *i, int reads, uint8_t slot)
{
    uint32_t best = NONE;
    MirInst made_there = *i;
    if (g->quiet || (!reads && !is_work(g, i)))
    {
        return NONE;
    }
    const MirInfo *mi = &mir_info[i->op];
    for (uint32_t l = g->open; l != NONE; l = g->loop.data[l].parent)
    {
        if (g->loop.data[l].enter < 0 || (reads && is_written(g, &g->loop.data[l], slot)))
        {
            break;
        }
        const uint32_t a = mi->role[1] == MIR_ROLE_R ? pull(g, (uint32_t)i->a, l, 0) : 1;
        const uint32_t b = a && mi->role[2] == MIR_ROLE_R ? pull(g, (uint32_t)i->b, l, 0) : 1;
        if (!a || !b)
        {
            break;
        }
        best = l;
        made_there.a = mi->role[1] == MIR_ROLE_R ? (int32_t)a : i->a;
        made_there.b = mi->role[2] == MIR_ROLE_R ? (int32_t)b : i->b;
    }
    *i = made_there;
    return best;
}

// The line itself: written here or before a loop, unless it is there already.
static uint32_t written(Gate *g, MirOp op, uint32_t a, uint32_t b, int64_t k)
{
    if (g->open == NONE && 2 * (g->fact.len + 1) <= g->finds) // (asked and answered in one place)
    {
        uint32_t *at = place_of(g, op, a, b, k);
        if (*at && over(g, g->fact.data[*at - 1].blk, g->cur))
        {
            return g->fact.data[*at - 1].val;
        }
        const uint32_t v = val_new(g, (int32_t)line(g, op, g->val.len, a, b, k), g->cur);
        g->val.data[v].most =
            top_of(op, most(g, a), most(g, b), k, g->val.data[b].known ? g->val.data[b].k : 0);
        fact_at(g, at, &(Fact){op, a, b, v, g->cur, k});
        return v;
    }
    const Fact *f = fact_get(g, op, a, b, k);
    if (f)
    {
        return f->val;
    }
    MirInst i = {(uint16_t)op, 0, (int32_t)a, (int32_t)b, k};
    uint32_t blk = g->cur;
    const uint32_t l = g->open == NONE ? NONE : way_out(g, &i, 0, 0);
    if (l != NONE)
    {
        blk = g->loop.data[l].before;
        a = (uint32_t)i.a, b = (uint32_t)i.b;
        f = fact_get(g, op, a, b, k);
        if (f)
        {
            return f->val;
        }
    }
    // (what is known of a and b only here is not so before the loop)
    const uint64_t ma = l == NONE ? most(g, a) : g->val.data[a].most,
                   mb = l == NONE ? most(g, b) : g->val.data[b].most;
    const uint32_t v = val_new(g, (int32_t)g->code.len, blk);
    const uint32_t at = line(g, op, v, a, b, k);
    if (l != NONE)
    {
        hang(g, &g->loop.data[l].list, at);
    }
    g->val.data[v].most = top_of(op, ma, mb, k, g->val.data[b].known ? g->val.data[b].k : 0);
    fact_put(g, op, a, b, k, v, blk);
    return v;
}

static uint32_t slot_at(Gate *g, int64_t off)
{
    const uint32_t at = *place_of(g, OF_SLOT, 0, 0, off);
    if (at)
    {
        return g->fact.data[at - 1].val;
    }
    if (g->nslots == SLOTS)
    {
        return 0;
    }
    g->slot[++g->nslots] = (Slot){.off = off};
    fact_put(g, OF_SLOT, 0, 0, off, g->nslots, 0);
    return g->nslots;
}

static int is_own(const Gate *g, uint8_t slot) // nobody else has its address
{
    return slot && !g->wild && !g->slot[slot].escaped;
}

static void escapes(Gate *g, uint32_t v)
{
    if (g->val.data[v].slot)
    {
        g->slot[g->val.data[v].slot].escaped = 1;
    }
}

static uint32_t frame_at(Gate *g, int64_t off, uint32_t slot)
{
    const uint32_t v = always(g, MIR_addi, g->fp, slot,
                              off); // (b, that is not read, tells two places that touch apart)
    g->val.data[v].slot = (uint8_t)slot;
    return v;
}

static uint32_t plus(Gate *g, uint32_t a, int64_t k)
{
    if (k == 0)
    {
        return a;
    }
    if (g->val.data[a].known)
    {
        return number(g, (int64_t)((uint64_t)g->val.data[a].k + (uint64_t)k));
    }
    const MirInst *i = made(g, a);
    if (a == g->fp || (i && i->op == MIR_addi && (uint32_t)i->a == g->fp))
    {
        return frame_at(g, k + (i ? i->k : 0), g->val.data[a].slot);
    }
    if (i && i->op == MIR_bss)
    {
        return always(g, MIR_bss, 0, 0, i->k + k);
    }
    const uint8_t slot = g->val.data[a].slot;
    if (i && i->op == MIR_addi)
    {
        a = (uint32_t)i->a, k = (int64_t)((uint64_t)k + (uint64_t)i->k);
        if (k == 0)
        {
            return a;
        }
    }
    const uint32_t v = written(g, MIR_addi, a, 0, k);
    g->val.data[v].slot = slot;
    return v;
}

static int is_yes_no(int op)
{
    return op >= MIR_not && op <= MIR_leu;
}

// A line that compares, written now, for who reads it at once: it is one with a branch then.
static uint32_t compares(Gate *g, MirOp op, uint32_t a, uint32_t b)
{
    const uint32_t v = val_new(g, (int32_t)g->code.len, g->cur);
    line(g, op, v, a, b, 0);
    g->val.data[v].most = 1;
    return v;
}

// Is what divides had before the loop, and what it divides not?
static int is_prepared(Gate *g, uint32_t a, uint32_t b)
{
    MirInst all = {MIR_divu, 0, (int32_t)a, (int32_t)b, 0}, one = {MIR_inv, 0, (int32_t)b, 0, 0};
    return g->open != NONE && way_out(g, &all, 0, 0) == NONE && way_out(g, &one, 0, 0) != NONE;
}

// a / b, as mir.def says of inv.
static uint32_t by_inverse(Gate *g, uint32_t a, uint32_t b)
{
    const uint64_t top = most(g, a);
    uint32_t v;
    if (top <= UINT32_MAX && most(g, b) <= UINT32_MAX)
    {
        v = written(g, MIR_inv, b, 0, 2);
        v = written(g, MIR_mulh, plus(g, a, 1), v, 0);
    }
    else
    {
        const uint32_t by = written(g, MIR_inv, b, 0, 0), right = written(g, MIR_inv, b, 0, 1);
        const uint32_t high = written(g, MIR_mulh, a, by, 0);
        v = written(g, MIR_shru, written(g, MIR_sub, a, high, 0), right, 0);
        v = written(g, MIR_shru, written(g, MIR_add, v, high, 0), right, 8);
    }
    no_more(g, v, top);
    return v;
}

static uint32_t gate(Gate *g, MirOp op, uint32_t a, uint32_t b, int64_t k)
{
    const MirInfo *mi = &mir_info[op];
    Val *val = g->val.data;
    const int ka = mi->role[1] != MIR_ROLE_R || val[a].known,
              kb = mi->role[2] != MIR_ROLE_R || val[b].known;
    if (mi->fold && ka && kb)
    {
        int64_t v;
        if (mir_fold_value(op, val[a].k, val[b].k, k, &v))
        {
            return number(g, v);
        }
    }
    int so;
    const MirInst *i;
    uint32_t v;
    switch (op)
    {
    case MIR_move:
        return a;
    case MIR_addi:
        return plus(g, a, k);
    case MIR_add:
        if (ka || kb)
        {
            return ka ? plus(g, b, val[a].k) : plus(g, a, val[b].k);
        }
        v = written(g, op, a < b ? a : b, a < b ? b : a, 0);
        g->val.data[v].slot = g->val.data[a].slot ? g->val.data[a].slot : g->val.data[b].slot;
        if (g->val.data[a].slot && g->val.data[b].slot)
        {
            escapes(g, a), escapes(g, b);
        }
        return v;
    case MIR_sub:
        if (a == b)
        {
            return number(g, 0);
        }
        if (kb)
        {
            const int64_t n = (int64_t)(0 - (uint64_t)val[b].k);
            const uint64_t was = most(g, a);
            const int fits = is_so(g, MIR_ltu, a, b) == 0;
            v = plus(g, a, n);
            if (fits) // (it does not go below zero here)
            {
                no_more(g, v, was);
            }
            return v;
        }
        v = written(g, op, a, b, 0);
        if (is_so(g, MIR_ltu, a, b) == 0)
        {
            no_more(g, v, most(g, a));
        }
        if (g->val.data[a].slot && g->val.data[b].slot)
        {
            escapes(g, a), escapes(g, b);
        }
        g->val.data[v].slot = g->val.data[a].slot;
        return v;
    case MIR_mul:
        if (ka)
        {
            v = a, a = b, b = v;
        }
        if (val[b].known && (val[b].k == 0 || val[b].k == 1))
        {
            return val[b].k ? a : b;
        }
        escapes(g, a), escapes(g, b);
        return written(g, op, val[b].known || a < b ? a : b, val[b].known || a < b ? b : a, 0);
    case MIR_divu:
    case MIR_divs:
        if (op == MIR_divs && most(g, a) <= INT64_MAX && most(g, b) <= INT64_MAX)
        {
            op = MIR_divu;
        }
        if (kb && val[b].k == 1)
        {
            return a;
        }
        if (op == MIR_divu && kb && most(g, a) < (uint64_t)val[b].k)
        {
            return number(g, 0);
        }
        if (op == MIR_divu && !kb && is_prepared(g, a, b))
        {
            return by_inverse(g, a, b);
        }
        break;
    case MIR_zext:
    case MIR_sext:
        if (most(g, a) <= ones(op == MIR_zext ? k : k - 1))
        {
            return a;
        }
        i = made(g, a);
        if (i && (i->op == MIR_zext || i->op == MIR_sext) && i->k >= k)
        {
            return gate(g, op, (uint32_t)i->a, 0,
                        k); // (the wider one changed nothing of these bits)
        }
        if (i && op == MIR_sext && i->op == MIR_sext)
        {
            return a;
        }
        break;
    case MIR_not:
        i = made(g, a);
        if (i && i->op == MIR_not && val[i->a].most <= 1)
        {
            return (uint32_t)i->a;
        }
        if (i && is_yes_no(i->op) && i->op != MIR_not)
        {
            const MirInst c = *i;
            switch (c.op)
            {
            case MIR_eq:
                return gate(g, MIR_ne, (uint32_t)c.a, (uint32_t)c.b, 0);
            case MIR_ne:
                return gate(g, MIR_eq, (uint32_t)c.a, (uint32_t)c.b, 0);
            case MIR_ltu:
                return gate(g, MIR_leu, (uint32_t)c.b, (uint32_t)c.a, 0);
            case MIR_leu:
                return gate(g, MIR_ltu, (uint32_t)c.b, (uint32_t)c.a, 0);
            case MIR_lts:
                return gate(g, MIR_les, (uint32_t)c.b, (uint32_t)c.a, 0);
            default:
                return gate(g, MIR_lts, (uint32_t)c.b, (uint32_t)c.a, 0);
            }
        }
        so = is_true(g, a);
        return so >= 0 ? number(g, !so) : compares(g, MIR_not, a, 0);
    case MIR_eq:
    case MIR_ne:
        so = is_so(g, MIR_eq, a, b);
        if (so >= 0)
        {
            return number(g, so == (op == MIR_eq));
        }
        if (ka)
        {
            v = a, a = b, b = v;
        }
        if (g->val.data[b].known && g->val.data[b].k <= 1 && g->val.data[b].k >= 0 &&
            (g->val.data[b].k == 0 || most(g, a) <= 1))
        {
            if ((g->val.data[b].k == 0) == (op == MIR_eq))
            {
                return gate(g, MIR_not, a, 0, 0);
            }
            if (most(g, a) <= 1)
            {
                return a;
            }
        }
        return compares(g, op, a, b);
    case MIR_lts:
    case MIR_les:
        if (most(g, a) <= INT64_MAX && most(g, b) <= INT64_MAX)
        {
            return gate(g, op == MIR_lts ? MIR_ltu : MIR_leu, a, b, 0);
        }
        so = op == MIR_lts ? is_so(g, MIR_lts, a, b) : is_so(g, MIR_lts, b, a);
        if (so >= 0)
        {
            return number(g, so == (op == MIR_lts));
        }
        return compares(g, op, a, b);
    case MIR_ltu:
    case MIR_leu:
        so = op == MIR_ltu ? is_so(g, MIR_ltu, a, b) : is_so(g, MIR_ltu, b, a);
        if (so >= 0)
        {
            return number(g, so == (op == MIR_ltu));
        }
        return compares(g, op, a, b);
    case MIR_data:
    case MIR_bss:
        return always(g, op, 0, 0, k);
    default:
        break;
    }
    if (mi->role[1] == MIR_ROLE_R)
    {
        escapes(g, a);
    }
    if (mi->role[2] == MIR_ROLE_R)
    {
        escapes(g, b);
    }
    return written(g, op, a, b, k);
}

// ---- memory -------------------------------------------------------------------------------------

typedef struct
{
    uint32_t base;
    int32_t off;
    uint8_t slot;
} Address;

static Address address(const Gate *g, uint32_t a, int64_t k)
{
    const MirInst *i = made(g, a);
    const uint8_t slot = g->val.data[a].slot;
    if (i && i->op == MIR_addi && i->k + k >= INT32_MIN && i->k + k <= INT32_MAX &&
        i->k >= INT32_MIN && i->k <= INT32_MAX)
    {
        return (Address){(uint32_t)i->a, (int32_t)(i->k + k), slot};
    }
    return (Address){a, (int32_t)k, slot};
}

// Something is written there: what was known of it, or of what may be the same place, is not.
static void forget(Gate *g, Address to, int64_t size)
{
    uint32_t n = 0;
    for (uint32_t c = 0; c < g->ncells; c++)
    {
        const Cell x = g->cell[c];
        const int apart =
            (x.base == to.base && (x.off + (int64_t)x.size <= to.off || to.off + size <= x.off)) ||
            (x.slot != to.slot && ((x.slot && to.slot) || is_own(g, x.slot) || is_own(g, to.slot)));
        if (apart)
        {
            g->cell[n++] = x;
        }
    }
    g->ncells = n;
}

static void forget_others(Gate *g) // whoever is called may have written all that is not only ours
{
    uint32_t n = 0;
    for (uint32_t c = 0; c < g->ncells; c++)
    {
        if (is_own(g, g->cell[c].slot))
        {
            g->cell[n++] = g->cell[c];
        }
    }
    g->ncells = n;
}

static void remember(Gate *g, Address at, uint32_t size, uint32_t val)
{
    const Cell c = {at.base, val, g->cur, at.off, (uint16_t)size, at.slot};
    if (g->ncells < CELLS)
    {
        g->cell[g->ncells++] = c;
        return;
    }
    g->cell[g->next_cell++ % CELLS] = c;
}

static const struct
{
    uint8_t size, sign;
} loads[MIR__COUNT] = {
    [MIR_load] = {8, 0},  [MIR_ld8u] = {1, 0},  [MIR_ld8s] = {1, 1},  [MIR_ld16u] = {2, 0},
    [MIR_ld16s] = {2, 1}, [MIR_ld32u] = {4, 0}, [MIR_ld32s] = {4, 1},
};
static const uint8_t stores[MIR__COUNT] = {
    [MIR_store] = 8, [MIR_st8] = 1, [MIR_st16] = 2, [MIR_st32] = 4};

static uint32_t loaded(Gate *g, MirOp op, uint32_t a, int64_t k)
{
    const Address at = address(g, a, k);
    const uint32_t size = loads[op].size;
    for (uint32_t c = g->ncells; c-- > 0;)
    {
        const Cell *x = &g->cell[c];
        if (x->base == at.base && x->off == at.off && x->slot == at.slot && x->size == size &&
            over(g, x->blk, g->cur))
        {
            return size == 8 ? x->val
                             : gate(g, loads[op].sign ? MIR_sext : MIR_zext, x->val, 0, size * 8);
        }
    }
    for (uint32_t c = g->ncells; c-- > 0;) // (a part of a word that is a number)
    {
        const Cell *x = &g->cell[c];
        if (x->base == at.base && x->slot == at.slot && x->size == 8 && x->off <= at.off &&
            (int64_t)at.off + size <= (int64_t)x->off + 8 && g->val.data[x->val].known &&
            over(g, x->blk, g->cur))
        {
            const int64_t part =
                (int64_t)((uint64_t)g->val.data[x->val].k >> (8 * (at.off - x->off)));
            return gate(g, loads[op].sign ? MIR_sext : MIR_zext, number(g, part), 0, size * 8);
        }
    }
    if (at.slot)
    {
        g->slot[at.slot].read = 1;
    }
    MirInst i = {(uint16_t)op, 0, (int32_t)at.base, 0, at.off};
    const MirInst *of = made(g, at.base);
    // (only what is there whether or not the loop runs)
    const int there = at.base == g->fp || (of && of->op == MIR_bss);
    const uint32_t l =
        there && g->open != NONE ? way_out(g, &i, 1, is_own(g, at.slot) ? at.slot : 0) : NONE;
    const uint32_t v =
        val_new(g, (int32_t)g->code.len, l == NONE ? g->cur : g->loop.data[l].before);
    const uint32_t x = line(g, op, v, at.base, 0, at.off);
    if (l != NONE)
    {
        hang(g, &g->loop.data[l].list, x);
    }
    g->val.data[v].most = loads[op].sign ? UINT64_MAX : ones(size * 8);
    remember(g, at, size, v);
    return v;
}

static void stored(Gate *g, MirOp op, uint32_t a, uint32_t b, int64_t k)
{
    const Address at = address(g, a, k);
    const MirInst *i = made(g, b);
    if (i && (i->op == MIR_zext || i->op == MIR_sext) && i->k >= stores[op] * 8)
    {
        b = (uint32_t)i->a; // (the bits that are stored are these already)
    }
    escapes(g, b);
    forget(g, at, stores[op]);
    line(g, op, at.slot, at.base, b, at.off); // (d, that is not written: for does)
    remember(g, at, stores[op], b);
}

// Memory of the frame that is zeroed, or that is a copy of another place of it: what is there is
// known as if it had been stored field by field.
static void zeroed(Gate *g, uint32_t a, int64_t n)
{
    const Address to = address(g, a, 0);
    forget(g, to, n);
    line(g, MIR_zero, 0, a, 0, n);
    for (int32_t w = 0; to.slot && n <= ZERO_KNOWN && w + 8 <= n; w += 8)
    {
        remember(g, (Address){to.base, to.off + w, to.slot}, 8, number(g, 0));
    }
}

static void copied(Gate *g, uint32_t a, uint32_t b, int64_t n)
{
    const Address to = address(g, a, 0), from = address(g, b, 0);
    const int both = to.slot && from.slot && to.slot != from.slot;
    Cell has[CELLS];
    uint32_t nhas = 0;
    for (uint32_t c = 0; both && c < g->ncells; c++)
    {
        const Cell x = g->cell[c];
        if (x.base == from.base && x.slot == from.slot && x.off >= from.off &&
            (int64_t)x.off + x.size <= from.off + n && over(g, x.blk, g->cur))
        {
            has[nhas++] = x;
        }
    }
    if (both)
    {
        VEC_PUSH(MEM, &g->moved, ((Moved){to.slot, from.slot}));
    }
    else
    {
        g->slot[from.slot].read = 1;
    }
    forget(g, to, n);
    line(g, MIR_copy, 0, a, b, n);
    for (uint32_t c = 0; c < nhas; c++)
    {
        remember(g, (Address){to.base, to.off + (has[c].off - from.off), to.slot}, has[c].size,
                 has[c].val);
    }
}

// A place that is only copied is read if where it goes is.
static void read_by_copies(Gate *g)
{
    for (int again = 1; again;)
    {
        again = 0;
        for (uint32_t i = 0; i < g->moved.len; i++)
        {
            const Moved m = g->moved.data[i];
            if ((g->slot[m.to].read || !is_own(g, m.to)) && !g->slot[m.from].read)
            {
                g->slot[m.from].read = 1, again = 1;
            }
        }
    }
}

// ---- blocks -------------------------------------------------------------------------------------

static uint32_t blk_new(Gate *g, uint32_t up)
{
    const uint32_t depth = g->blk.len ? g->blk.data[up].depth + 1 : 0;
    VEC_PUSH(MEM, &g->blk, ((Blk){up, depth}));
    return g->blk.len - 1;
}

static uint32_t lab_new(Gate *g)
{
    VEC_PUSH(MEM, &g->lab, ((Lab){.first = -1}));
    return g->lab.len - 1;
}

static uint32_t lab_of(Gate *g, Read *r, uint32_t pc)
{
    if (!r->at[pc].lab)
    {
        r->at[pc].lab = lab_new(g) + 1;
    }
    return r->at[pc].lab - 1;
}

static uint32_t goes(Gate *g, MirOp op, uint32_t a, uint32_t b, uint32_t lab)
{
    const uint32_t at = line(g, op, 0, a, b, lab);
    Lab *l = &g->lab.data[lab];
    l->up = l->n ? above(g, l->up, g->cur) : g->cur;
    l->first = l->n++ ? l->first : (int32_t)at;
    if (op == MIR_jump)
    {
        g->dead = 1;
    }
    return at;
}

// Starts what the label is at. Returns whether anyone comes to it.
static int starts(Gate *g, uint32_t lab, int loop)
{
    Lab *l = &g->lab.data[lab];
    l->at = g->code.len;
    if (!l->n)
    {
        return 0;
    }
    const MirInst from = g->code.data[l->first];
    g->dead = 0;
    if (!loop && l->n == 1 && (uint32_t)l->first + 1 == g->code.len && from.op == MIR_jump)
    {
        g->code.len--, g->next.len--; // it goes on: the block is the same
        g->cur = l->up;
        return 1;
    }
    const uint32_t up = l->up, n = l->n;
    g->cur = blk_new(g, up);
    if (n == 1 && !loop && from.op != MIR_jump)
    {
        it_is(g, from.op == MIR_br_geu ? MIR_ltu : OF_TRUTH, (uint32_t)from.a, (uint32_t)from.b,
              from.op == MIR_br_if);
    }
    return 1;
}

static uint32_t phi(Gate *g, const Gives *of, uint32_t n)
{
    const uint32_t k = g->ops.len;
    uint64_t top = 0;
    VEC_PUSH(MEM, &g->ops, (int32_t)n);
    for (uint32_t j = 0; j < n; j++)
    {
        VEC_PUSH(MEM, &g->ops, (int32_t)of[j].edge);
        VEC_PUSH(MEM, &g->ops, (int32_t)of[j].val);
        escapes(g, of[j].val);
        const uint64_t m = g->val.data[of[j].val].most;
        top = m > top ? m : top;
    }
    const uint32_t v = val_new(g, (int32_t)g->code.len, g->cur);
    line(g, MIR_phi, v, 0, 0, k);
    g->val.data[v].most = top;
    return v;
}

static uint32_t joined(Gate *g, Gives *of, uint32_t n)
{
    for (uint32_t j = 0; j < n; j++) // (a way that gives nothing)
    {
        of[j].val = of[j].val ? of[j].val : number(g, 0);
    }
    int same = 1;
    for (uint32_t j = 1; j < n; j++)
    {
        same &= of[j].val == of[0].val;
    }
    return !n ? number(g, 0) : same ? of[0].val : phi(g, of, n);
}

// ---- loops --------------------------------------------------------------------------------------

static uint8_t slot_in(const Gate *g, const Read *r, int32_t reg)
{
    return r->map[reg] ? g->val.data[r->map[reg]].slot : r->inside[reg];
}

// What the lines from the head of a loop to its last jump back may write, and whose address they
// give away: that is so from its first line on, as the loop goes round.
static void loop_scan(Gate *g, Read *r, uint32_t head, Loop *l)
{
    const MirFunc *f = r->f;
    if (!r->inside)
    {
        r->inside = REGION_ZNEW(MEM, uint8_t, f->nregs + 1);
    }
#define GIVES(reg)                                                                                 \
    (l->slots |= (s = slot_in(g, r, (reg))) ? (g->slot[s].escaped = 1, (uint64_t)1 << (s - 1)) : 0)
    for (uint32_t pc = head; pc <= l->end; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        uint8_t s;
        if (i->op == MIR_const && i->d)
        {
            r->map[i->d] =
                number(g, i->k); // (known where the loop starts: a phi may bring it back)
        }
        else if (i->op == MIR_addi)
        {
            r->inside[i->d] =
                i->a == (int32_t)f->fp ? (uint8_t)slot_at(g, i->k + r->frame) : slot_in(g, r, i->a);
        }
        else if (i->op == MIR_add || i->op == MIR_sub)
        {
            const uint8_t a = slot_in(g, r, i->a), b = slot_in(g, r, i->b);
            r->inside[i->d] = a ? a : i->op == MIR_add ? b : 0;
            if (a && b)
            {
                GIVES(i->a), GIVES(i->b);
            }
        }
        else if (i->op == MIR_move)
        {
            r->inside[i->d] = slot_in(g, r, i->a);
        }
        else if (i->op == MIR_phi)
        {
            const int32_t *ops = f->phi_ops + i->k;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                GIVES(ops[2 + 2 * j]);
            }
        }
        else if (stores[i->op] || i->op == MIR_copy || i->op == MIR_zero)
        {
            s = slot_in(g, r, i->a);
            l->slots |= s ? (uint64_t)1 << (s - 1) : 0;
            l->others |= !s || g->wild || g->slot[s].escaped;
            if (stores[i->op])
            {
                GIVES(i->b);
            }
        }
        else if (i->op == MIR_arg ||
                 (mi->fx & MIR_FX_CTRL && mi->kind != MIR_KIND_CTL && i->op != MIR_trap) ||
                 i->op == MIR_hold || i->op == MIR_hold_str || mir_is_sink(i->op))
        {
            l->others |= i->op != MIR_arg;
            if (mi->role[1] == MIR_ROLE_R)
            {
                GIVES(i->a);
            }
            if (mi->role[2] == MIR_ROLE_R)
            {
                GIVES(i->b);
            }
        }
    }
    for (uint32_t pc = head; pc <= l->end;
         pc++) // (a phi read before the line that makes what it brings)
    {
        if (f->code[pc].op == MIR_phi)
        {
            const int32_t *ops = f->phi_ops + f->code[pc].k;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                uint8_t s;
                GIVES(ops[2 + 2 * j]);
            }
        }
    }
#undef GIVES
    for (uint32_t s = 1; s <= g->nslots;
         s++) // one that others know is written when anything may be
    {
        l->others |= (l->slots >> (s - 1)) & 1 && !is_own(g, (uint8_t)s);
    }
    uint32_t n = 0;
    for (uint32_t c = 0; c < g->ncells; c++)
    {
        const uint8_t s = g->cell[c].slot;
        if (!is_written(g, l, is_own(g, s) ? s : 0))
        {
            g->cell[n++] = g->cell[c];
        }
    }
    g->ncells = n;
}

static void loop_open(Gate *g, Read *r, uint32_t pc, int32_t enter, uint32_t before)
{
    Loop l = {.head = g->cur,
              .before = before,
              .enter = enter,
              .end = r->at[pc].loop_end - 1,
              .parent = g->open,
              .list = {-1, -1}};
    loop_scan(g, r, pc, &l);
    VEC_PUSH(MEM, &g->loop, l);
    g->open = g->loop.len - 1;
}

// `for i: lo..hi`: i goes from lo, one at a time, and out when it is hi. If lo is not above hi it
// is never above it.
static void loop_counts(Gate *g, const Read *r, uint32_t pc, uint32_t v, uint32_t from)
{
    const MirFunc *f = r->f;
    const MirInst *p = &f->code[pc];
    const int32_t *ops = f->phi_ops + p->k;
    if (ops[0] != 2 || ops[3] < 3 || (uint32_t)ops[3] <= pc + 3)
    {
        return;
    }
    const MirInst *e = &f->code[ops[3]];
    if (e->op != MIR_jump || e[-1].op != MIR_addi || e[-1].d != ops[4] || e[-1].a != p->d ||
        e[-1].k != 1 || e[-2].op != MIR_br_ifz || e[-3].op != MIR_ne || e[-3].d != e[-2].a ||
        e[-3].a != p->d || !r->map[e[-3].b])
    {
        return;
    }
    const uint32_t last = r->map[e[-3].b];
    if (is_so(g, MIR_ltu, last, from) == 0)
    {
        g->val.data[v].most = most(g, last);
        g->val.data[v].upto = last;
    }
}

static void phi_read(Gate *g, Read *r, uint32_t pc, int head)
{
    const MirInst *i = &r->f->code[pc];
    const int32_t *ops = r->f->phi_ops + i->k;
    const uint32_t n = (uint32_t)ops[0];
    Gives *of = REGION_NEW(MEM, Gives, n + 1);
    uint32_t have = 0;
    for (uint32_t j = 0; j < n; j++)
    {
        const uint32_t e = (uint32_t)ops[1 + 2 * j];
        if (r->at[e].edge && e < pc)
        {
            of[have++] = (Gives){r->at[e].edge - 1, r->map[ops[2 + 2 * j]]};
        }
    }
    int same = have > 0; // (what comes back up is the number that went in)
    for (uint32_t j = 0; j < n && head && same; j++)
    {
        const uint32_t e = (uint32_t)ops[1 + 2 * j], v = r->map[ops[2 + 2 * j]];
        same = ops[2 + 2 * j] == i->d || (e < pc && !r->at[e].edge) ||
               (v && v == of[0].val && g->val.data[v].known);
    }
    if (!head || same)
    {
        r->map[i->d] = joined(g, of, have);
        return;
    }
    const uint32_t v = phi(g, of, have);
    for (uint32_t j = have; j < n; j++) // (room for those from below)
    {
        VEC_PUSH(MEM, &g->ops, 0);
        VEC_PUSH(MEM, &g->ops, 0);
    }
    g->val.data[v].most = UINT64_MAX;
    r->map[i->d] = v;
    VEC_PUSH(MEM, &g->later, ((Later){r, v, pc}));
    if (have == 1)
    {
        loop_counts(g, r, pc, v, of[0].val);
    }
}

// All that jumps back has been read.
static void phi_end(Gate *g, const Later *x)
{
    const int32_t *ops = x->r->f->phi_ops + x->r->f->code[x->pc].k;
    int32_t *to = &g->ops.data[g->code.data[g->val.data[x->phi].at].k];
    for (int32_t j = 0; j < ops[0]; j++)
    {
        const uint32_t e = (uint32_t)ops[1 + 2 * j];
        if (e > x->pc && x->r->at[e].edge)
        {
            to[1 + 2 * to[0]] = (int32_t)x->r->at[e].edge - 1;
            to[2 + 2 * to[0]++] = (int32_t)x->r->map[ops[2 + 2 * j]];
        }
    }
}

// ---- calls --------------------------------------------------------------------------------------

// The lines of fn and of all it calls, when none of them is to stay a function of its own (0: no).
static uint32_t lines_of(const Gate *g, const MirFunc *f, uint32_t depth)
{
    uint32_t n = f->len;
    if (f->brief < 2) // it calls nobody
    {
        return n;
    }
    for (uint32_t pc = f->brief - 2; pc < f->len; pc++) // (from the first call)
    {
        if (f->code[pc].op == MIR_call)
        {
            const MirFunc *c = depth + 1 < COPY_DEPTH
                                   ? g->from->tape(g->from->ctx, (uint32_t)f->code[pc].k)
                                   : NULL;
            const uint32_t more = c && c->brief ? lines_of(g, c, depth + 1) : 0;
            if (!more)
            {
                return 0;
            }
            n += more;
        }
    }
    return n;
}

static const MirFunc *to_copy(const Gate *g, const Read *r, uint32_t fn, uint32_t nargs)
{
    const MirFunc *f = g->from && g->from->tape ? g->from->tape(g->from->ctx, fn) : NULL;
    if (!f || !f->brief || nargs != f->nargs)
    {
        return NULL;
    }
    const uint32_t n = lines_of(g, f, r->depth);
    int known = 0;
    for (uint32_t i = 0; i < nargs; i++)
    {
        known |= g->val.data[g->args.data[g->args.len - nargs + i]].known;
    }
    const int fits = n && n <= (known ? BRIEF_KNOWN : BRIEF_LINES) && g->copied + n <= COPY_LINES &&
                     (r->frame + r->f->nframe + f->nframe <= COPY_FRAME || !f->nframe);
    return fits ? f : NULL;
}

// A call with nothing to find out: what it gives (0: it stays a call).
static uint32_t call_known(Gate *g, uint32_t fn, uint32_t n)
{
    const MirFunc *f = g->from && g->from->tape ? g->from->tape(g->from->ctx, fn) : NULL;
    int64_t args[KNOWN_ARGS], v;
    if (!f || !f->alone || n > KNOWN_ARGS)
    {
        return 0;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const Val *x = &g->val.data[g->args.data[g->args.len - n + i]];
        if (!x->known)
        {
            return 0;
        }
        args[i] = x->k;
    }
    if (!g->known)
    {
        g->known = REGION_ZNEW(MEM, Known, 1);
        g->known->steps = KNOWN_STEPS;
    }
    if (!mir_known(g->from, fn, args, n, g->known, &v))
    {
        return 0;
    }
    g->args.len -= n;
    return number(g, v);
}

static void read_tape(Gate *g, Read *r);

static uint32_t call_read(Gate *g, const Read *in, const MirFunc *f, uint32_t fn)
{
    Read *r = REGION_ZNEW(MEM, Read, 1);
    *r = (Read){.f = f, .fn = fn, .in = in, .depth = in->depth + 1, .loops = g->open};
    r->frame = (in->frame + in->f->nframe + 15) & ~15u;
    if (f->nframe && r->frame + f->nframe > g->frame)
    {
        g->frame = r->frame + f->nframe;
    }
    r->at = REGION_ZNEW(MEM, At, f->len + 1);
    r->map = REGION_ZNEW(MEM, uint32_t, f->nregs + 1);
    for (uint32_t i = 0; i < f->nargs; i++)
    {
        r->map[1 + i] = g->args.data[g->args.len - f->nargs + i];
    }
    g->args.len -= f->nargs;
    g->copied += f->len;
    read_tape(g, r);
    return r->result;
}

static void args_written(Gate *g, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t v = g->args.data[g->args.len - n + i];
        escapes(g, v);
        line(g, MIR_arg, 0, v, 0, i);
    }
    g->args.len -= n;
}

// ---- reading ------------------------------------------------------------------------------------

static void branch_read(Gate *g, Read *r, uint32_t pc)
{
    const MirInst *i = &r->f->code[pc];
    MirOp op = (MirOp)i->op;
    uint32_t a = op == MIR_jump ? 0 : r->map[i->a], b = op == MIR_br_geu ? r->map[i->b] : 0;
    if (op == MIR_br_geu)
    {
        const int so = is_so(g, MIR_ltu, a, b);
        if (so == 1)
        {
            return;
        }
        op = so == 0 ? MIR_jump : op;
    }
    else if (op != MIR_jump)
    {
        const MirInst *c;
        while ((c = made(g, a)) &&
               (c->op == MIR_not ||
                (c->op == MIR_ne && g->val.data[c->b].known && !g->val.data[c->b].k)))
        {
            op = c->op == MIR_ne ? op : op == MIR_br_if ? MIR_br_ifz : MIR_br_if;
            a = (uint32_t)c->a;
        }
        const int so = is_true(g, a);
        if (so >= 0)
        {
            if (so != (op == MIR_br_if))
            {
                return;
            }
            op = MIR_jump;
        }
        else if (c && is_yes_no(c->op))
        {
            const MirInst is = *c;
            if ((is.op == MIR_ltu && op == MIR_br_ifz) || (is.op == MIR_leu && op == MIR_br_if))
            {
                b = (uint32_t)(is.op == MIR_ltu ? is.b : is.a);
                a = (uint32_t)(is.op == MIR_ltu ? is.a : is.b);
                op = MIR_br_geu;
            }
            else if (&g->code.data[g->code.len - 1] != c)
            {
                a = compares(g, (MirOp)is.op, (uint32_t)is.a, (uint32_t)is.b);
            }
        }
    }
    const uint32_t lab = lab_of(g, r, (uint32_t)i->k);
    r->at[pc].edge = goes(g, op, op == MIR_jump ? 0 : a, b, lab) + 1;
    if (op != MIR_jump)
    {
        g->cur = blk_new(g, g->cur);
        it_is(g, op == MIR_br_geu ? MIR_ltu : OF_TRUTH, a, b, op != MIR_br_if);
    }
}

static void line_read(Gate *g, Read *r, uint32_t pc)
{
    const MirInst *i = &r->f->code[pc];
    const MirOp op = (MirOp)i->op;
    const MirInfo *mi = &mir_info[op];
    if (mi->kind == MIR_KIND_CTL)
    {
        branch_read(g, r, pc);
        return;
    }
    if (op == MIR_addi && i->a == (int32_t)r->f->fp)
    {
        const int64_t off = i->k + r->frame;
        r->map[i->d] = frame_at(g, off, slot_at(g, off));
        return;
    }
    if ((mi->role[1] == MIR_ROLE_R && i->a == (int32_t)r->f->fp) ||
        (mi->role[2] == MIR_ROLE_R && i->b == (int32_t)r->f->fp))
    {
        g->wild = 1;
        g->ncells = 0;
    }
    const uint32_t a = mi->role[1] == MIR_ROLE_R ? r->map[i->a] : 0;
    const uint32_t b = mi->role[2] == MIR_ROLE_R ? r->map[i->b] : 0;
    if (mi->role[0] == MIR_ROLE_W && i->d == 0 && (op == MIR_const || op == MIR_move)) // the result
    {
        r->result = op == MIR_const ? number(g, i->k) : a;
        if (!r->in)
        {
            const Val *v = &g->val.data[r->result];
            escapes(g, r->result);
            line(g, v->known ? MIR_const : MIR_move, 0, v->known ? 0 : r->result, 0,
                 v->known ? v->k : 0);
        }
        return;
    }
    if (loads[op].size)
    {
        r->map[i->d] = loaded(g, op, a, i->k);
        return;
    }
    if (stores[op])
    {
        stored(g, op, a, b, i->k);
        return;
    }
    if (mi->kind == MIR_KIND_VAL && !(mi->fx & ~MIR_FX_RT))
    {
        r->map[i->d] = op == MIR_const ? number(g, i->k) : gate(g, op, a, b, i->k);
        return;
    }
    uint32_t n = 0;
    switch (op)
    {
    case MIR_stack:
        if (!r->in)
        {
            line(g, op, 0, 0, 0, i->k);
        }
        return;
    case MIR_arg:
        VEC_PUSH(MEM, &g->args, a);
        return;
    case MIR_copy:
        copied(g, a, b, i->k);
        return;
    case MIR_zero:
        zeroed(g, a, i->k);
        return;
    case MIR_call:
        n = g->args.len;
        const uint32_t is = call_known(g, (uint32_t)i->k, n);
        if (is)
        {
            r->map[i->d] = is;
            return;
        }
        const MirFunc *f = to_copy(g, r, (uint32_t)i->k, n);
        if (f)
        {
            const uint32_t v = call_read(g, r, f, (uint32_t)i->k);
            r->map[i->d] = v ? v : number(g, 0);
            return;
        }
        break;
    case MIR_callg:
    case MIR_callf:
    case MIR_sys:
    case MIR_trap_str:
    case MIR_hold_str:
        n = g->args.len;
        break;
    default:
        break;
    }
    args_written(g, n);
    if (op == MIR_wr_str)
    {
        g->slot[g->val.data[a].slot].read = 1;
    }
    else
    {
        escapes(g, a), escapes(g, b);
    }
    const int calls =
        mi->fx & MIR_FX_CTRL || op == MIR_hold || op == MIR_hold_str || mir_is_sink(op);
    uint32_t d = 0;
    if (mi->role[0] == MIR_ROLE_W)
    {
        d = r->map[i->d] = val_new(g, (int32_t)g->code.len, g->cur);
    }
    // (a copy has what it was given in this frame, so a call in it may not take it away)
    line(g, op, d, a,
         op == MIR_call && r->in     ? 0
         : mi->role[2] == MIR_ROLE_R ? b
                                     : (uint32_t)i->b,
         i->k);
    if (calls)
    {
        forget_others(g);
    }
    if (op == MIR_trap || op == MIR_trap_str)
    {
        g->dead = 1;
    }
}

// Is what starts at pc a stop, and nothing else?
static int is_stop(const MirFunc *f, uint32_t pc)
{
    return pc < f->len && f->code[pc].op == MIR_trap;
}

static void read_from(Gate *g, Read *r)
{
    const MirFunc *f = r->f;
    int head = 0;
    for (uint32_t pc = 0;; pc++)
    {
        while (g->open != r->loops && pc > g->loop.data[g->open].end)
        {
            g->open = g->loop.data[g->open].parent;
        }
        const At at = r->at[pc];
        if (at.lab || at.loop_end)
        {
            head = at.loop_end != 0;
            if (!g->dead)
            {
                goes(g, MIR_jump, 0, 0, lab_of(g, r, pc));
            }
            if (r->in && at.lab && is_stop(f, pc) && g->lab.data[at.lab - 1].n)
            {
                VEC_PUSH(MEM, &g->cold, ((Cold){r, pc, at.lab - 1}));
                continue;
            }
            if (r->at[pc].lab && pc < f->len)
            {
                const uint32_t lab = r->at[pc].lab - 1;
                const Lab was = g->lab.data[lab];
                if (starts(g, lab, at.loop_end != 0) && at.loop_end)
                {
                    const int one = was.n == 1 && g->code.data[was.first].op == MIR_jump;
                    loop_open(g, r, pc, one ? was.first : -1, was.up);
                }
            }
        }
        if (pc == f->len)
        {
            return;
        }
        if (g->dead)
        {
            continue;
        }
        if (f->code[pc].op == MIR_phi)
        {
            phi_read(g, r, pc, head);
            continue;
        }
        line_read(g, r, pc);
        // a way out of a copy, with what it gives
        if (r->in && r->at[pc].edge && f->code[pc].k == f->len)
        {
            VEC_PUSH(MEM, &r->gives, ((Gives){r->at[pc].edge - 1, r->result}));
            r->result = f->code[pc].op == MIR_jump ? 0 : r->result;
        }
    }
}

static void read_tape(Gate *g, Read *r)
{
    const MirFunc *f = r->f;
    const uint32_t later = g->later.len, open = g->open;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        if (mir_info[i->op].kind == MIR_KIND_CTL && (uint32_t)i->k <= pc)
        {
            r->at[i->k].loop_end = pc + 1;
        }
    }
    read_from(g, r);
    g->open = open;
    for (uint32_t i = later; i < g->later.len; i++)
    {
        phi_end(g, &g->later.data[i]);
    }
    g->later.len = later;
    if (!r->in)
    {
        return;
    }
    const uint32_t lab = r->at[f->len].lab;
    if (lab) // (whoever comes to the end without a jump has one by now)
    {
        if (r->gives.len < g->lab.data[lab - 1].n)
        {
            VEC_PUSH(MEM, &r->gives, ((Gives){g->code.len - 1, r->result}));
        }
        if (starts(g, lab - 1, 0))
        {
            r->result = joined(g, r->gives.data, r->gives.len);
        }
    }
}

// ---- the order of the lines ---------------------------------------------------------------------

typedef struct
{
    Gate *g;
    uint8_t *live;
    uint32_t *todo, n;
    uint32_t at; // the line being looked at: those above it are still to come
} Alive;

static void keeps(Alive *x, int32_t v)
{
    const int32_t at = v ? x->g->val.data[v].at : -1;
    if (at >= 0 && !x->live[at])
    {
        x->live[at] = 1;
        if ((uint32_t)at >= x->at)
        {
            x->todo[x->n++] = (uint32_t)at;
        }
    }
}

static void keeps_of(Alive *x, uint32_t at)
{
    const MirInst *i = &x->g->code.data[at];
    const MirInfo *mi = &mir_info[i->op];
    if (mi->role[1] == MIR_ROLE_R)
    {
        keeps(x, i->a);
    }
    if (mi->role[2] == MIR_ROLE_R)
    {
        keeps(x, i->b);
    }
    if (i->op == MIR_phi)
    {
        const int32_t *ops = x->g->ops.data + i->k;
        for (int32_t j = 0; j < ops[0]; j++)
        {
            keeps(x, ops[2 + 2 * j]);
        }
    }
}

static int does(const Gate *g, const MirInst *i) // something, besides giving a value
{
    const MirInfo *mi = &mir_info[i->op];
    if (stores[i->op] || i->op == MIR_copy || i->op == MIR_zero)
    {
        // (a place of the frame that nobody reads is not written)
        const uint8_t s = stores[i->op] ? (uint8_t)i->d : g->val.data[i->a].slot;
        return !(s && is_own(g, s) && !g->slot[s].read);
    }
    return mi->kind != MIR_KIND_VAL || (mi->fx & (MIR_FX_MEMW | MIR_FX_CTRL)) || i->d == 0;
}

static int32_t *regs_given(const Gate *g,
                           uint32_t given) // the register of each value: those given have theirs
{
    int32_t *reg = REGION_NEW(MEM, int32_t, g->val.len + 1);
    for (uint32_t v = 0; v <= given; v++)
    {
        reg[v] = (int32_t)v;
    }
    return reg;
}

// The function ends with `move 0, s`, all that writes the result, and s is a value that only it
// reads: s is written as the result then. (A call's stays: the C tells by the move that it is the
// last thing done. With joins mir_ssa_exit sees to it, when the values are registers.)
static uint32_t ends_in_result(const Gate *g, const MirInst *code, uint32_t n)
{
    const int32_t s = n && code[n - 1].op == MIR_move && code[n - 1].d == 0 ? code[n - 1].a : 0;
    if (s <= (int32_t)g->fp)
    {
        return n;
    }
    for (uint32_t pc = n - 1; pc-- > 0;)
    {
        const MirInst *i = &code[pc];
        const MirInfo *mi = &mir_info[i->op];
        if (mi->kind == MIR_KIND_CTL || (mi->role[1] == MIR_ROLE_R && i->a == s) ||
            (mi->role[2] == MIR_ROLE_R && i->b == s) ||
            (mi->role[0] == MIR_ROLE_W &&
             (i->d == 0 || (i->d == s && (mir_is_call(i->op) || i->op == MIR_sys)))))
        {
            return n;
        }
    }
    return n - 1;
}

static MirFunc in_order(Gate *g, const MirFunc *f, int *jumps)
{
    const uint32_t len = g->code.len;
    Alive x = {g, REGION_ZNEW(MEM, uint8_t, len + 1), REGION_NEW(MEM, uint32_t, len + 1), 0, len};
    uint32_t n = 0;
    read_by_copies(g);
    for (uint32_t at = len; at-- > 0;)
    {
        x.at = at;
        if (!x.live[at] && !does(g, &g->code.data[at]))
        {
            continue;
        }
        x.live[at] = 1;
        keeps_of(&x, at);
        while (x.n)
        {
            keeps_of(&x, x.todo[--x.n]);
        }
    }
    uint32_t *to = REGION_NEW(MEM, uint32_t, len + 1), *lead = REGION_NEW(MEM, uint32_t, len + 1);
    MirInst *code = REGION_NEW(MEM, MirInst, len + 1);
#define HANGS(l)                                                                                   \
    for (int32_t h = (l).first; h >= 0; h = g->next.data[h])                                       \
    {                                                                                              \
        if (x.live[h])                                                                             \
        {                                                                                          \
            to[h] = n;                                                                             \
            code[n++] = g->code.data[h];                                                           \
        }                                                                                          \
    }
    uint32_t loop = 0, entry = 1;
    for (uint32_t at = 0; at <= len; at++)
    {
        lead[at] = n; // (who comes here passes by what hangs here)
        if (entry && (at == len || g->next.data[at] == IN_PLACE) &&
            (at == len || g->code.data[at].op != MIR_stack))
        {
            HANGS(g->entry);
            entry = 0;
        }
        for (; loop < g->loop.len && g->loop.data[loop].enter <= (int32_t)at; loop++)
        {
            if (g->loop.data[loop].enter >= 0)
            {
                HANGS(g->loop.data[loop].list);
            }
        }
        if (at < len && g->next.data[at] != IN_PLACE)
        {
            continue;
        }
        to[at] = n;
        if (at < len && x.live[at])
        {
            code[n++] = g->code.data[at];
        }
    }
#undef HANGS
    // the registers, by the order of the lines that write them
    int32_t *reg = regs_given(g, f->fp);
    uint32_t nregs = f->fp + 1;
    const uint32_t whole = n;
    n = ends_in_result(g, code, n);
    const int32_t result = n < whole ? code[n].a : 0;
    for (uint32_t pc = 0; pc < n; pc++)
    {
        MirInst *i = &code[pc];
        if (result && i->d == result && mir_info[i->op].role[0] == MIR_ROLE_W)
        {
            i->d = 0;
        }
        else if (mir_info[i->op].role[0] == MIR_ROLE_W && i->d)
        {
            reg[i->d] = (int32_t)nregs, i->d = (int32_t)nregs++;
        }
    }
    int frame = 0;
    for (uint32_t pc = 0; pc < n; pc++)
    {
        MirInst *i = &code[pc];
        i->a = mir_info[i->op].role[1] == MIR_ROLE_R ? reg[i->a] : i->a;
        i->b = mir_info[i->op].role[2] == MIR_ROLE_R ? reg[i->b] : i->b;
        if (mir_info[i->op].role[3] == MIR_ROLE_T)
        {
            uint32_t at = g->lab.data[i->k].at;
            while (at < len && g->next.data[at] != IN_PLACE)
            {
                at++;
            }
            i->k = lead[at], *jumps = 1;
        }
        else if (i->op == MIR_phi)
        {
            int32_t *ops = g->ops.data + i->k;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                ops[1 + 2 * j] = (int32_t)to[ops[1 + 2 * j]];
                ops[2 + 2 * j] = reg[ops[2 + 2 * j]];
            }
        }
        else if (stores[i->op])
        {
            i->d = 0;
        }
        frame |= (mir_info[i->op].role[1] == MIR_ROLE_R && i->a == (int32_t)g->fp) ||
                 (mir_info[i->op].role[2] == MIR_ROLE_R && i->b == (int32_t)g->fp);
    }
    return (MirFunc){.code = code,
                     .len = n,
                     .nregs = nregs,
                     .nargs = f->nargs,
                     .nframe = frame ? g->frame : 0,
                     .fp = f->fp,
                     .phi_ops = g->ops.data,
                     .nphi_ops = g->ops.len,
                     .ssa = 1};
}

static void *scratch(void *ctx, size_t n)
{
    (void)ctx;
    return region_alloc(MEM, n, _Alignof(MirInst));
}

MirFunc mir_gate(const MirFunc *f, const GateFrom *from)
{
    Gate *g = REGION_ZNEW(MEM, Gate, 1);
    g->from = from;
    g->finds = 64;
    while (g->finds < 2 * f->len)
    {
        g->finds *= 2;
    }
    g->find = REGION_ZNEW(MEM, uint32_t, g->finds);
    g->entry = (List){-1, -1};
    g->open = NONE;
    g->fp = f->fp;
    g->frame = g->own = f->nframe;
    blk_new(g, 0);
    const uint32_t some = f->len + f->fp + 32;
    vec_room_(MEM, (void **)&g->code.data, &g->code.cap, some, sizeof(MirInst), _Alignof(MirInst));
    vec_room_(MEM, (void **)&g->next.data, &g->next.cap, some, sizeof(int32_t), _Alignof(int32_t));
    vec_room_(MEM, (void **)&g->val.data, &g->val.cap, some, sizeof(Val), _Alignof(Val));
    vec_room_(MEM, (void **)&g->fact.data, &g->fact.cap, some, sizeof(Fact), _Alignof(Fact));
    Read *r = REGION_ZNEW(MEM, Read, 1);
    *r = (Read){.f = f, .fn = NONE, .loops = NONE};
    r->at = REGION_ZNEW(MEM, At, f->len + 1);
    r->map = REGION_ZNEW(MEM, uint32_t, f->nregs + 1);
    for (uint32_t v = 0; v <= f->fp; v++) // the result, the parameters, the frame
    {
        val_new(g, -1, 0);
        r->map[v] = v;
    }
    read_tape(g, r);
    const uint32_t end = r->at[f->len].lab;
    if (g->cold.len)
    {
        if (!g->dead)
        {
            goes(g, MIR_jump, 0, 0, lab_of(g, r, f->len));
        }
        for (uint32_t i = 0; i < g->cold.len; i++)
        {
            const Cold c = g->cold.data[i];
            g->lab.data[c.lab].at = g->code.len;
            line(g, MIR_trap, 0, 0, 0, c.r->f->code[c.pc].k);
        }
    }
    if (end || r->at[f->len].lab)
    {
        Lab *l = &g->lab.data[r->at[f->len].lab - 1];
        if (l->n == 1 && (uint32_t)l->first + 1 == g->code.len &&
            g->code.data[l->first].op == MIR_jump)
        {
            g->code.len--, g->next.len--; // (it ends here anyway)
        }
        l->at = g->code.len;
    }
    int jumps = 0;
    MirFunc out = in_order(g, f, &jumps);
    const int joins = out.nphi_ops != 0;
    if (!jumps)
    {
        out.ssa = 0; // (its values are its registers)
        return out;
    }
    mir_ssa_exit(&out, joins ? scratch : NULL, NULL);
    if (joins) // (the copies leave numbers that nobody reads, and registers that are now others)
    {
        mir_dce(&out);
        mir_regs_compact(&out);
    }
    return out;
}

void mir_gate_note(MirFunc *f)
{
    f->brief = 0;
    if (f->len > BRIEF_KNOWN || f->nframe > BRIEF_FRAME || f->nargs > BRIEF_ARGS)
    {
        return;
    }
    uint32_t call = 0;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        if ((mi->kind == MIR_KIND_CTL && i->k <= pc) || mir_is_sink(i->op) ||
            (mi->role[1] == MIR_ROLE_R && i->a == 0) || (mi->role[2] == MIR_ROLE_R && i->b == 0))
        {
            return;
        }
        switch (i->op)
        {
        case MIR_callg:
        case MIR_callf:
        case MIR_hold:
        case MIR_hold_str:
        case MIR_raise:
        case MIR_sys:
        case MIR_trap_str:
            return;
        case MIR_call:
            call = call ? call : pc + 1;
            break;
        default:
            // the result is given where the function ends
            if (mi->role[0] == MIR_ROLE_W && i->d == 0 &&
                ((i->op != MIR_const && i->op != MIR_move) ||
                 (pc + 1 < f->len &&
                  !(f->code[pc + 1].op == MIR_jump && f->code[pc + 1].k == f->len))))
            {
                return;
            }
        }
    }
    f->brief = (uint8_t)(1 + call);
}
