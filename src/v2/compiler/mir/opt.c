// mir/opt.c (v2): the MIR optimizer. One function at a time, after its frame is final and
// before it is kept for inlining, so an inlined body is already optimized and its constants then
// meet the caller's (p.md B2).
//
// The passes, each conservative (when in doubt, a value is unknown and an instruction stays):
//   fold    constants through copies, arithmetic (the same `compute` the lowering folds with, so
//           the same wrap as the stencils), and memory (a store then a load of the same place and
//           width, nothing in between); a branch on a known value; a divisor guard that cannot
//           fire. Knowledge is per straight-line block: a label forgets everything.
//   output  a number or bool known now is written as its text; neighbouring constant text, spaces
//           and newlines become one string (one runtime call).
//   stores  a store overwritten before anything could read it; stores into a frame struct whose
//           address is only ever stored through (nothing reads it back).
//   fields  a load or store through the address of this function's own struct, at a whole slot:
//           the slot itself (scalar replacement). When no other use of the address is left, it
//           goes (dce), and the struct's slots are plain values again (registers, folding).
//   dce     an instruction without effects whose result nobody reads.
// Slots whose address is taken are never tracked: a store through a pointer can change them.
#include "v2/compiler/mir/mir.h"
#include <string.h>

typedef struct
{
    MirFunc *f;
    uint32_t nslots;
    uint8_t *addressed; // per slot: covered by some ADDR
    uint32_t *known;    // per slot: the block its value was learned in (known when that is `block`)
    uint32_t block;     // a label starts another: everything known is forgotten at once
    uint64_t *value;
    uint32_t *since;     // per slot known: the instruction that wrote it
    MirSlot recent[32];  // the last slots learned: those a label is asked about (keep_constants)
    uint32_t nrecent, at; // how many in all; the instruction fold is at
} Opt;

// The memory facts of the current block: (base slot, offset, width) holds a known constant.
#define MAX_FACTS 16
typedef struct
{
    MirSlot base;
    uint64_t off;
    uint8_t var;
    uint64_t value;
} Fact;
static Fact facts[MAX_FACTS];

// A short function: the scan forward from each instruction (live_after) costs less than the
// table of the sweep (Live, below), and gives the same answer (it stops short of its 4,096 steps).
#define DCE_BY_SCAN 512
static int nfacts;

static int produces(uint8_t op)
{
    switch (op)
    {
    case MIR_CONST:
    case MIR_COPY:
    case MIR_ADDR:
    case MIR_LOAD:
    case MIR_BIN:
    case MIR_BINI:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_NORM:
    case MIR_STR:
    case MIR_GLOAD:
    case MIR_GADDR:
    case MIR_DESC:
        return 1;
    default:
        return 0;
    }
}

// Can `in` go when nobody reads what it writes? Reading a device's register does something by
// itself (it clears a flag, takes a byte out of a queue): it stays, as C's volatile does.
static int only_produces(const MirInst *in)
{
    return produces(in->op) && !(in->op == MIR_LOAD && in->sub == MIR_MEM_DEVICE);
}

// Does `in` read slot s? (CALL reads its window and anything addressed; RET the result.)
static int reads(const Opt *o, const MirInst *in, MirSlot s)
{
    switch (in->op)
    {
    case MIR_BIN:
    case MIR_STORE:
        return in->a == s || in->b == s;
    case MIR_COPY:
    case MIR_BINI:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_NORM:
    case MIR_LOAD:
    case MIR_JZ:
    case MIR_JNZ:
    case MIR_GSTORE:
    case MIR_TRAP:
        return in->a == s;
    case MIR_WRITE:
        return in->sub != MW_SPACE && in->sub != MW_NL && in->a == s;
    case MIR_CALL:
        return s >= o->f->frame_size || (s < o->nslots && o->addressed[s]);
    case MIR_RET:
        return s < o->f->ret_slots;
    case MIR_MOVE:
        return s >= in->a && s < in->a + in->imm;
    case MIR_LOADN:
        return in->a == s;
    default:
        return 0;
    }
}

// Does `in` overwrite slot s entirely?
static int kills(const MirInst *in, MirSlot s)
{
    if (in->op == MIR_ZERO)
    {
        return s >= in->a && s < in->a + in->imm;
    }
    if (in->op == MIR_LOADN)
    {
        return s >= in->d && s < in->d + in->imm && s != in->a;
    }
    if (in->op == MIR_MOVE) // (a move onto itself in part: the slots it reads stay live first)
    {
        return s >= in->d && s < in->d + in->imm && !(s >= in->a && s < in->a + in->imm);
    }
    return produces(in->op) && in->d == s;
}

// May `in` change what slot s holds? A call writes its window, and through an address as a store.
static int changes(const Opt *o, const MirInst *in, MirSlot s)
{
    if (in->op == MIR_CALL || in->op == MIR_STORE)
    {
        return s >= o->f->frame_size || o->addressed[s];
    }
    return kills(in, s) ||
           ((in->op == MIR_MOVE || in->op == MIR_LOADN) && s >= in->d && s < in->d + in->imm);
}

// Is the value in slot s (written by instruction i) read before it is overwritten? A branch, a
// label or the end of a long scan counts as a read: only straight-line code is followed.
static int live_after(const Opt *o, size_t i, MirSlot s)
{
    const MirFunc *f = o->f;
    if (s >= o->nslots || o->addressed[s]) // (a window slot is read by a CALL: see reads)
    {
        return 1;
    }
    for (size_t k = i + 1, steps = 0; k < f->n && steps < 4096; k++, steps++)
    {
        const MirInst *in = &f->code[k];
        if (reads(o, in, s))
        {
            return 1;
        }
        if (in->op == MIR_LABEL || MIR_BRANCHES(in))
        {
            return 1;
        }
        if (kills(in, s))
        {
            return 0;
        }
        if (MIR_ENDS(in))
        {
            return in->op == MIR_RET ? s < f->ret_slots : 0;
        }
    }
    return f->n > i + 4096; // the end of the function: dead, unless the scan gave up
}

static void forget(Opt *o, MirSlot s)
{
    if (s < o->nslots)
    {
        o->known[s] = 0;
    }
    for (int k = 0; k < nfacts; k++)
    {
        if (facts[k].base == s) // the pointer changed: what it pointed to is another place
        {
            facts[k--] = facts[--nfacts];
        }
    }
    if (s < o->nslots && o->addressed[s])
    {
        nfacts = 0; // memory seen through a pointer changed under it
    }
}

#define RECENT(o) (sizeof((o)->recent) / sizeof((o)->recent[0]))

static void learn(Opt *o, MirSlot s, uint64_t v)
{
    int again = s < o->nslots && o->known[s] == o->block;
    forget(o, s);
    if (s < o->nslots && !o->addressed[s])
    {
        if (!again)
        {
            o->recent[o->nrecent++ % RECENT(o)] = s;
        }
        o->since[s] = o->at;
        o->known[s] = o->block;
        o->value[s] = v;
    }
}

static int is_known(const Opt *o, MirSlot s, uint64_t *v)
{
    if (s < o->nslots && o->known[s] == o->block)
    {
        *v = o->value[s];
        return 1;
    }
    return 0;
}

static void forget_block(Opt *o)
{
    o->block++; // (from 1: 0 is a slot forgotten by itself)
    nfacts = 0;
    o->nrecent = 0;
}

// Forgets the block, but for the constants in slots `from` the last known to `keep`.
static void forget_but(Opt *o, const MirSlot *keep, uint32_t nkeep)
{
    forget_block(o);
    for (uint32_t k = 0; k < nkeep; k++)
    {
        o->known[keep[k]] = o->block;
        o->recent[o->nrecent++] = keep[k];
    }
}

// The slots learned last that are still known, oldest first.
static uint32_t recent_constants(const Opt *o, MirSlot *out)
{
    uint32_t n = 0, size = (uint32_t)RECENT(o);
    for (uint32_t k = o->nrecent > size ? o->nrecent - size : 0; k < o->nrecent; k++)
    {
        MirSlot s = o->recent[k % size];
        int twice = 0;
        for (uint32_t m = 0; m < n && !twice; m++)
        {
            twice = out[m] == s;
        }
        if (o->known[s] == o->block && !twice)
        {
            out[n++] = s;
        }
    }
    return n;
}

static void delete_inst(MirInst *in)
{
    in->op = MIR__COUNT; // removed by compact()
}

static void compact(MirFunc *f)
{
    size_t out = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        if (f->code[i].op != MIR__COUNT)
        {
            f->code[out++] = f->code[i];
        }
    }
    f->n = out;
}

static uint32_t add_string(MirFunc *f, const uint8_t *bytes, size_t len)
{
    uint8_t *copy = (uint8_t *)region_push(REGION_MIR, (len + 7) & ~(size_t)7);
    memcpy(copy, bytes, len);
    if (f->nstrings == f->strings_cap)
    {
        f->strings = (MirString *)region_grow_array(REGION_MIR, f->strings, sizeof(MirString),
                                                    &f->strings_cap, f->nstrings + 1);
    }
    f->strings[f->nstrings] = (MirString){copy, len, 0};
    return (uint32_t)f->nstrings++;
}

// The text a write of a known value prints (what rt_write_int / uint / bool produce).
static size_t value_text(uint8_t sub, uint64_t v, char *buf)
{
    if (sub == MW_BOOL)
    {
        return (size_t)snprintf(buf, 24, "%s", v ? "true" : "false");
    }
    if (sub == MW_INT)
    {
        return (size_t)snprintf(buf, 24, "%lld", (long long)(int64_t)v);
    }
    return (size_t)snprintf(buf, 24, "%llu", (unsigned long long)v);
}

// ---- fold ------------------------------------------------------------------------------------

static uint8_t *write_dead(Opt *o);

// Is instruction k `t = a <compare> b`, whose result is 0 or 1?
static int compares(const MirFunc *f, size_t k, MirSlot t)
{
    const MirInst *in = &f->code[k];
    return (in->op == MIR_BIN || in->op == MIR_BINI) && in->sub >= MB_EQ && in->d == t;
}

// `t = i < n; u = t != 1; jnz u, l` (an `if` with true: and false:) is `jz t, l`: the branch asks
// the comparison itself, and nobody is left to read u.
static int branch_on_compare(MirFunc *f, size_t k)
{
    MirInst *br = &f->code[k];
    if (k < 2)
    {
        return 0;
    }
    const MirInst *u = &f->code[k - 1];
    if (u->op != MIR_BINI || u->d != br->a || u->a == u->d || (u->sub != MB_NE && u->sub != MB_EQ) || u->imm > 1 ||
        !compares(f, k - 2, u->a))
    {
        return 0;
    }
    if ((u->sub == MB_NE) == (u->imm == 1)) // u is `not t`
    {
        br->op = br->op == MIR_JZ ? MIR_JNZ : MIR_JZ;
    }
    br->a = u->a;
    return 1;
}

// The branches to a label: 1 + the first instruction of them and the last, 0 without any.
typedef struct
{
    uint32_t first, last;
} Comes;

// At the label of instruction `at`: a constant is still known when every way there has it. What is
// known here was written by `since` and by nobody after it, so that holds for a branch from after
// `since`. A loop (a branch back to here, and to what is in it) must not write it either, and is
// not entered in its middle from before `since`.
#define CONSTANT_REACH 4096 // the longest loop looked at
static void keep_constants(Opt *o, const Comes *comes, size_t at)
{
    const MirFunc *f = o->f;
    MirSlot keep[RECENT(o)];
    uint32_t n = recent_constants(o, keep);
    size_t end = at;
    for (size_t m = at; m <= end && n; m++)
    {
        const MirInst *in = &f->code[m];
        uint32_t first = UINT32_MAX;
        if (in->op == MIR_LABEL)
        {
            const Comes *c = &comes[in->imm];
            first = c->first && c->first - 1 < at ? c->first - 1 : first;
            end = c->last > end + 1 ? c->last - 1 : end;
            if (end - at > CONSTANT_REACH)
            {
                n = 0;
            }
            if (first == UINT32_MAX)
            {
                continue;
            }
        }
        else if (!produces(in->op) && in->op != MIR_CALL && in->op != MIR_ZERO && in->op != MIR_MOVE && in->op != MIR_LOADN)
        {
            continue;
        }
        uint32_t left = 0;
        for (uint32_t k = 0; k < n; k++)
        {
            int stays = in->op == MIR_LABEL ? o->since[keep[k]] < first : !changes(o, in, keep[k]);
            keep[left] = keep[k];
            left += stays;
        }
        n = left;
    }
    forget_but(o, keep, n);
}

// After a call: it writes its window, and memory.
static void keep_frame(Opt *o)
{
    MirSlot keep[RECENT(o)];
    uint32_t n = recent_constants(o, keep), left = 0;
    for (uint32_t k = 0; k < n; k++)
    {
        keep[left] = keep[k];
        left += keep[k] < o->f->frame_size;
    }
    forget_but(o, keep, left);
}

static int fold(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    // (the region is not given back: what a call folded below lowers stays after it)
    Comes *comes = (Comes *)region_push(REGION_MIR, ((size_t)f->nlabels + 1) * sizeof(Comes));
    memset(comes, 0, (size_t)f->nlabels * sizeof(Comes));
    for (size_t k = 0; k < f->n; k++)
    {
        if (MIR_BRANCHES(&f->code[k]))
        {
            Comes *c = &comes[f->code[k].imm];
            c->first = c->first ? c->first : (uint32_t)k + 1;
            c->last = (uint32_t)k + 1;
        }
    }
    // (in a long function, whether a write's slot is read after it is read once for all, as in
    // merge_output: fold changes no code after the instruction it is at)
    uint8_t *dead = f->n > DCE_BY_SCAN ? write_dead(o) : NULL;
    forget_block(o);
    for (size_t i = 0; i < f->n; i++)
    {
        MirInst *in = &f->code[i];
        uint64_t a, b, r;
        o->at = (uint32_t)i;
        switch (in->op)
        {
        case MIR_CONST:
            learn(o, in->d, in->imm);
            break;
        case MIR_COPY:
            if (is_known(o, in->a, &a))
            {
                *in = (MirInst){.op = MIR_CONST, .d = in->d, .imm = a};
                changed = 1;
                learn(o, in->d, a);
            }
            else
            {
                forget(o, in->d);
            }
            break;
        case MIR_BIN:
        case MIR_BINI:
        {
            int ka = is_known(o, in->a, &a);
            int kb = in->op == MIR_BINI ? (b = in->imm, 1) : is_known(o, in->b, &b);
            if (ka && kb && mir_compute(in->sub, in->var, a, b, &r))
            {
                *in = (MirInst){.op = MIR_CONST, .d = in->d, .imm = r};
                changed = 1;
                learn(o, in->d, r);
            }
            else if (in->op == MIR_BIN && kb && b < 0x10000 && mir_normalize(b, in->var) == b &&
                     !(in->sub == MB_DIV && (b == 0 || mir_normalize(b, in->var) == 0)))
            {
                in->op = MIR_BINI; // the constant goes into the instruction
                in->imm = b;
                in->b = 0;
                changed = 1;
                forget(o, in->d);
            }
            else
            {
                forget(o, in->d);
            }
            break;
        }
        case MIR_NEG:
        case MIR_NOT:
        case MIR_NORM:
            if (in->op == MIR_NORM && (in->var == MV_U64 || in->var == MV_I64)) // a slot holds 64 bits already
            {
                *in = (MirInst){.op = MIR_COPY, .d = in->d, .a = in->a};
                changed = 1;
                i--; // (as the copy it is)
                break;
            }
            if (is_known(o, in->a, &a))
            {
                r = in->op == MIR_NEG    ? mir_normalize(0 - a, in->var)
                    : in->op == MIR_NOT  ? (uint64_t)(a == 0)
                                         : mir_normalize(a, in->var);
                *in = (MirInst){.op = MIR_CONST, .d = in->d, .imm = r};
                changed = 1;
                learn(o, in->d, r);
            }
            else
            {
                forget(o, in->d);
            }
            break;
        case MIR_LOAD:
        {
            if (in->sub == MIR_MEM_DEVICE) // a register: read every time, as written
            {
                nfacts = 0;
                forget(o, in->d);
                break;
            }
            int hit = -1;
            for (int k = 0; k < nfacts && hit < 0; k++)
            {
                hit = facts[k].base == in->a && facts[k].off == in->imm && facts[k].var == in->var ? k : -1;
            }
            if (hit >= 0)
            {
                r = mir_normalize(facts[hit].value, in->var);
                *in = (MirInst){.op = MIR_CONST, .d = in->d, .imm = r};
                changed = 1;
                learn(o, in->d, r);
            }
            else
            {
                forget(o, in->d);
            }
            break;
        }
        case MIR_STORE:
            nfacts = 0; // it may overlap anything seen through another pointer (a slot with an
                        // address is never known: learn)
            if (in->sub != MIR_MEM_DEVICE && is_known(o, in->b, &b))
            {
                facts[0] = (Fact){in->a, in->imm, in->var, mir_normalize(b, in->var)};
                nfacts = 1;
            }
            break;
        case MIR_ZERO:
            for (uint64_t k = 0; k < in->imm; k++)
            {
                forget(o, (MirSlot)(in->a + k));
            }
            break;
        case MIR_MOVE:
        case MIR_LOADN:
            nfacts = 0; // it may write slots some address points into
            for (uint64_t k = 0; k < in->imm; k++)
            {
                forget(o, (MirSlot)(in->d + k));
            }
            break;
        case MIR_ADDR:
        case MIR_STR:
        case MIR_GLOAD:
    case MIR_GADDR:
    case MIR_DESC:
            forget(o, in->d);
            break;
        case MIR_CALL:
        {
            // Every argument known: the compiler runs the callee, and the call is its result
            // (p.md B5; sema/comptime.c says when it does not).
            if (in->sub == MIR_CALL_SYS) // the system's: never run while compiling
            {
                keep_frame(o);
                break;
            }
            SymId callee = (SymId)in->imm;
            uint32_t nargs = callee != f->sym && SYM(callee)->kind == SYM_METHOD ? mir_param_slots(callee) : 9;
            uint64_t args[8], result;
            uint32_t nresult = 0;
            int all = nargs <= 8 && in->sub != MIR_CALL_GUARD && in->sub != MIR_CALL_FORK; // (a boundary gives its error slot too)
            for (uint32_t k = 0; k < nargs && all; k++)
            {
                all = is_known(o, f->frame_size + (MirSlot)k, &args[k]);
            }
            // (the callee is lowered for the compiler only now, when the fold can happen)
            int folded = all && comptime_fold_call(callee, args, nargs, &result, &nresult);
            keep_frame(o);
            if (folded)
            {
                if (nresult)
                {
                    *in = (MirInst){.op = MIR_CONST, .d = f->frame_size, .imm = result};
                    learn(o, f->frame_size, result);
                }
                else
                {
                    delete_inst(in); // it does nothing the program can see
                }
                changed = 1;
            }
            break;
        }
        case MIR_LABEL:
            keep_constants(o, comes, i);
            break;
        case MIR_JZ:
        case MIR_JNZ:
            if (is_known(o, in->a, &a))
            {
                int taken = in->op == MIR_JZ ? a == 0 : a != 0;
                if (!taken)
                {
                    delete_inst(in);
                    changed = 1;
                }
                else
                {
                    // Taken: the code from here to its label is reached only from here (no
                    // label in between), so it is dead. A divisor guard ends this way.
                    size_t k = i + 1;
                    while (k < f->n && f->code[k].op != MIR_LABEL)
                    {
                        k++;
                    }
                    if (k < f->n && f->code[k].imm == in->imm)
                    {
                        for (size_t j = i; j < k; j++)
                        {
                            delete_inst(&f->code[j]);
                        }
                        changed = 1;
                        i = k - 1; // the label is next: it forgets the block
                    }
                }
            }
            else
            {
                changed |= branch_on_compare(f, i);
            }
            break;
        case MIR_JUMP:
            if (i + 1 < f->n && f->code[i + 1].op == MIR_LABEL && f->code[i + 1].imm == in->imm)
            {
                delete_inst(in); // to the next instruction
                changed = 1;
            }
            else if (i > 0 && i + 1 < f->n && (in[-1].op == MIR_JZ || in[-1].op == MIR_JNZ) &&
                     in[1].op == MIR_LABEL && in[1].imm == in[-1].imm) // a branch over a jump: one branch
            {
                in[-1].op = in[-1].op == MIR_JZ ? MIR_JNZ : MIR_JZ;
                in[-1].imm = in->imm;
                delete_inst(in);
                changed = 1;
            }
            break;
        case MIR_WRITE:
            if ((in->sub == MW_INT || in->sub == MW_UINT || in->sub == MW_BOOL) &&
                is_known(o, in->a, &a) && (dead ? dead[i] : !live_after(o, i, in->a)))
            {
                char text[24];
                size_t len = value_text(in->sub, a, text);
                in->sub = MW_STR;
                in->imm = add_string(f, (const uint8_t *)text, len);
                in->op = MIR_STR + MIR__COUNT; // marked: becomes STR + WRITE.str (see expand)
                changed = 1;
            }
            break;
        default:
            break;
        }
    }
    return changed;
}

// A write of a known value was marked by fold: it becomes `str s` + `write.str s` in the slot it
// read, which is dead after the write (it was only loaded to be printed), or it stays a value
// write if that slot is still needed.
static void expand_writes(Opt *o)
{
    MirFunc *f = o->f;
    size_t marked = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        marked += f->code[i].op == MIR_STR + MIR__COUNT;
    }
    if (!marked)
    {
        return;
    }
    size_t need = f->n + marked;
    if (need > f->cap)
    {
        f->code = (MirInst *)region_grow_array(REGION_MIR, f->code, sizeof(MirInst), &f->cap, need);
    }
    // From the end, so each instruction moves once.
    size_t to = need;
    for (size_t i = f->n; i-- > 0;)
    {
        MirInst in = f->code[i];
        if (in.op != MIR_STR + MIR__COUNT)
        {
            f->code[--to] = in;
            continue;
        }
        f->code[--to] = (MirInst){.op = MIR_WRITE, .sub = MW_STR, .a = in.a};
        f->code[--to] = (MirInst){.op = MIR_STR, .d = in.a, .imm = in.imm};
    }
    f->n = need;
}

// ---- output -----------------------------------------------------------------------------------

// Runs of constant output: `str s = A; write.str s`, `write.space`, `write.nl`, one after the
// other, become one string. Every slot of the run is dead after it (checked). In a long function
// that is read for every write at once, from the end (write_dead): a scan forward per string was
// up to 4,096 steps each. A merge changes only the code before where the next query is, and a
// slot's liveness after an instruction depends only on the code after it, so the answers hold.
static int merge_output(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    uint8_t *dead = f->n > DCE_BY_SCAN ? write_dead(o) : NULL;
    for (size_t i = 0; i < f->n; i++)
    {
        size_t j = i, parts = 0, len = 0;
        while (j < f->n)
        {
            const MirInst *in = &f->code[j];
            if (in->op == MIR_WRITE && (in->sub == MW_SPACE || in->sub == MW_NL))
            {
                len += 1;
                j++;
            }
            else if (in->op == MIR_STR && j + 1 < f->n && f->code[j + 1].op == MIR_WRITE &&
                     f->code[j + 1].sub == MW_STR && f->code[j + 1].a == in->d &&
                     (dead ? dead[j + 1] : !live_after(o, j + 1, in->d)))
            {
                len += f->strings[in->imm].len;
                j += 2;
            }
            else
            {
                break;
            }
            parts++;
        }
        if (parts < 2 || !len)
        {
            continue;
        }
        // The slot of the first string of the run carries the merged one.
        MirSlot slot = 0;
        int have_slot = 0;
        uint8_t *text = (uint8_t *)region_push(REGION_MIR, (len + 7) & ~(size_t)7);
        size_t at = 0;
        for (size_t k = i; k < j;)
        {
            const MirInst *in = &f->code[k];
            if (in->op == MIR_WRITE)
            {
                text[at++] = in->sub == MW_SPACE ? ' ' : '\n';
                k++;
            }
            else
            {
                memcpy(text + at, f->strings[in->imm].bytes, f->strings[in->imm].len);
                at += f->strings[in->imm].len;
                if (!have_slot)
                {
                    slot = in->d;
                    have_slot = 1;
                }
                k += 2;
            }
        }
        if (!have_slot)
        {
            i = j - 1; // only spaces and newlines: no slot to carry a string
            continue;
        }
        uint32_t id = add_string(f, text, len);
        f->code[i] = (MirInst){.op = MIR_STR, .d = slot, .imm = id};
        f->code[i + 1] = (MirInst){.op = MIR_WRITE, .sub = MW_STR, .a = slot};
        for (size_t k = i + 2; k < j; k++)
        {
            delete_inst(&f->code[k]);
        }
        changed = 1;
        i = j - 1;
    }
    compact(f);
    return changed;
}

// ---- stores -----------------------------------------------------------------------------------

// What the whole function does with one slot, for unread_structs. `reads` and `cover` are kept as
// differences between neighbours until summed, so a range of slots costs two entries.
typedef struct
{
    uint32_t writes; // instructions that write it
    uint32_t stores; // stores through it
    int32_t reads;   // reads of it, other than as the base of a store
    int32_t cover;   // ADDRs of blocks that hold it
    uint32_t busy;   // of the slots before this one: those read in any way, or held by two ADDRs
    uint8_t gone;    // the address of a struct nobody reads: the stores through it go
} SlotUse;

static void use_range(const Opt *o, SlotUse *use, uint64_t from, uint64_t n, int cover)
{
    uint64_t end = from + n < o->nslots ? from + n : o->nslots;
    if (from < end)
    {
        *(cover ? &use[from].cover : &use[from].reads) += 1;
        *(cover ? &use[end].cover : &use[end].reads) -= 1; // (there are nslots + 1 of them)
    }
}

// Stores into a frame struct nobody reads: its address (one ADDR, written once) is only ever the
// base of stores, and its slots are read by nothing. The function is read once for every ADDR
// (it was read once per ADDR: 8,000 struct locals took minutes).
static int unread_structs(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0, any = 0;
    for (size_t i = 0; i < f->n && !any; i++)
    {
        any = f->code[i].op == MIR_ADDR;
    }
    if (!any)
    {
        return 0;
    }
    char *base = cx.regions[REGION_MIR].base;
    size_t mark = cx.regions[REGION_MIR].used;
    SlotUse *use = (SlotUse *)region_push(REGION_MIR, ((size_t)o->nslots + 1) * sizeof(SlotUse));
    memset(use, 0, ((size_t)o->nslots + 1) * sizeof(SlotUse));
    int calls = 0;
    for (size_t k = 0; k < f->n; k++)
    {
        const MirInst *in = &f->code[k];
        calls |= in->op == MIR_CALL;
        if (produces(in->op) && in->d < o->nslots)
        {
            use[in->d].writes++;
        }
        switch (in->op)
        {
        case MIR_ADDR:
            use_range(o, use, in->a, in->imm, 1);
            break;
        case MIR_STORE:
            use_range(o, use, in->b, 1, 0);
            if (in->sub == MIR_MEM_DEVICE)
            {
                use_range(o, use, in->a, 1, 0);
            }
            else
            {
                use[in->a].stores++;
            }
            break;
        case MIR_BIN:
            use_range(o, use, in->b, 1, 0);
            use_range(o, use, in->a, 1, 0);
            break;
        case MIR_COPY:
        case MIR_BINI:
        case MIR_NEG:
        case MIR_NOT:
        case MIR_NORM:
        case MIR_LOAD:
        case MIR_JZ:
        case MIR_JNZ:
        case MIR_GSTORE:
        case MIR_TRAP:
            use_range(o, use, in->a, 1, 0);
            break;
        case MIR_WRITE:
            if (in->sub != MW_SPACE && in->sub != MW_NL)
            {
                use_range(o, use, in->a, 1, 0);
            }
            break;
        case MIR_RET:
            use_range(o, use, 0, f->ret_slots, 0);
            break;
        case MIR_LOADN: // (what it writes in full is no address of a struct any more)
            use_range(o, use, in->a, 1, 0);
            use_range(o, use, in->d, in->imm, 0);
            break;
        case MIR_MOVE:
            use_range(o, use, in->a, in->imm, 0);
            use_range(o, use, in->d, in->imm, 0);
            break;
        default:
            break;
        }
    }
    int32_t reads = 0, cover = 0;
    uint32_t busy = 0;
    for (uint32_t k = 0; k <= o->nslots; k++)
    {
        use[k].reads = reads += use[k].reads;
        use[k].cover = cover += use[k].cover;
        use[k].busy = busy;
        busy += reads || cover > 1 || use[k].stores;
    }
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *ad = &f->code[i];
        if (ad->op != MIR_ADDR || ad->d >= f->frame_size || ad->d < f->ret_slots || ad->a + ad->imm > f->frame_size)
        {
            continue;
        }
        SlotUse *p = &use[ad->d];
        if (p->stores && !p->reads && p->writes == 1 && !(calls && p->cover) &&
            use[ad->a + ad->imm].busy == use[ad->a].busy)
        {
            p->gone = 1;
            changed = 1;
        }
    }
    for (size_t k = 0; changed && k < f->n; k++)
    {
        MirInst *in = &f->code[k];
        if (in->op == MIR_STORE && use[in->a].gone)
        {
            delete_inst(in);
        }
    }
    if (cx.regions[REGION_MIR].base == base)
    {
        region_set_end(REGION_MIR, base + mark);
    }
    return changed;
}

static int dead_stores(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    // A store overwritten (same place, same width) before anything could read memory.
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *st = &f->code[i];
        if (st->op != MIR_STORE || st->sub == MIR_MEM_DEVICE)
        {
            continue;
        }
        for (size_t k = i + 1; k < f->n; k++)
        {
            const MirInst *in = &f->code[k];
            if (in->op == MIR_STORE && in->sub != MIR_MEM_DEVICE && in->a == st->a &&
                in->imm == st->imm && in->var == st->var)
            {
                delete_inst(&f->code[i]);
                changed = 1;
                break;
            }
            if (in->op == MIR_LOAD || in->op == MIR_STORE || in->op == MIR_CALL || in->op == MIR_MOVE || in->op == MIR_LOADN ||
                in->op == MIR_LABEL || MIR_BRANCHES(in) || in->op == MIR_RET ||
                in->op == MIR_TRAP || in->op == MIR_WRITE || kills(in, st->a) ||
                (st->a < o->nslots && o->addressed[st->a]))
            {
                break;
            }
        }
    }
    changed |= unread_structs(o);
    compact(f);
    return changed;
}

// ---- fields ----------------------------------------------------------------------------------
//
// `addr p = s1 (3 slots)` then `load .i64 [p + 8]` reads slot s2: a copy. A narrower field at
// the start of a slot is that slot extended from its width (little-endian on every target), so
// `load .u8 [p + 0]` is `norm.u8 s1`. A whole-slot store is a copy into the slot; a narrower one
// stays (MIR has no bit insertion). Known per block, as the address may be another at a label.
static int frame_fields(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0, any = 0;
    for (size_t i = 0; i < f->n && !any; i++)
    {
        any = f->code[i].op == MIR_ADDR;
    }
    if (!any)
    {
        return 0;
    }
    MirSlot *base = (MirSlot *)region_push(REGION_MIR, o->nslots * sizeof(MirSlot) * 2);
    MirSlot *count = base + o->nslots; // slots of the struct p points into; 0: p is no such address
    uint32_t *seen = (uint32_t *)region_push(REGION_MIR, ((size_t)o->nslots * 4 + 7) & ~(size_t)7);
    uint32_t block = 1; // count[p] is of the block seen[p]: a label forgets all of them at once
    memset(seen, 0, (size_t)o->nslots * 4);
    for (size_t i = 0; i < f->n; i++)
    {
        MirInst *in = &f->code[i];
        if (in->op == MIR_LABEL)
        {
            block++;
            continue;
        }
        if ((in->op == MIR_LOAD || in->op == MIR_STORE) && in->sub != MIR_MEM_DEVICE && in->a < o->nslots &&
            seen[in->a] == block && in->imm % 8 == 0 && in->imm / 8 < count[in->a])
        {
            MirSlot slot = base[in->a] + (MirSlot)(in->imm / 8);
            int whole = in->var == MV_U64 || in->var == MV_I64;
            if (in->op == MIR_LOAD)
            {
                *in = whole ? (MirInst){.op = MIR_COPY, .d = in->d, .a = slot}
                            : (MirInst){.op = MIR_NORM, .var = in->var, .d = in->d, .a = slot};
                changed = 1;
            }
            else if (whole && in->b != in->a)
            {
                *in = (MirInst){.op = MIR_COPY, .d = slot, .a = in->b};
                changed = 1;
            }
        }
        if (produces(in->op) && in->d < o->nslots)
        {
            seen[in->d] = 0;
            if (in->op == MIR_ADDR && in->d < f->frame_size && in->a + in->imm <= f->frame_size)
            {
                seen[in->d] = block;
                base[in->d] = in->a;
                count[in->d] = (MirSlot)in->imm;
            }
        }
        else if (in->op == MIR_ZERO || in->op == MIR_MOVE || in->op == MIR_LOADN)
        {
            MirSlot to = in->op == MIR_ZERO ? in->a : in->d;
            for (uint64_t k = 0; k < in->imm && to + k < o->nslots; k++)
            {
                seen[to + k] = 0;
            }
        }
    }
    return changed;
}

// ---- dce -------------------------------------------------------------------------------------

static void mark_addressed(Opt *o)
{
    memset(o->addressed, 0, o->nslots);
    const MirFunc *f = o->f;
    uint32_t last_a = 0; // the block marked last: an array indexed many times has an ADDR for each
    uint64_t last_n = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op != MIR_ADDR || (in->a == last_a && in->imm <= last_n) || in->a >= o->nslots)
        {
            continue;
        }
        last_a = in->a;
        last_n = in->imm;
        memset(o->addressed + in->a, 1, in->imm < o->nslots - in->a ? in->imm : o->nslots - in->a);
    }
}

// What live_after says of every slot at once, kept from the end of the function backwards: one
// sweep, so dce costs n, not a forward scan per instruction (n² in a long block). A slot's value
// holds when its stamp is the current epoch; otherwise it is `base`, which a label, a branch or
// an end sets for every slot at once.
typedef struct
{
    const Opt *o;
    uint32_t *stamp;
    uint8_t *val;
    uint32_t epoch;
    uint8_t base;
} Live;

static int live_get(const Live *l, MirSlot s)
{
    if (s >= l->o->nslots || l->o->addressed[s])
    {
        return 1;
    }
    return l->stamp[s] == l->epoch ? l->val[s] : l->base;
}

static void live_set(Live *l, MirSlot s, uint8_t v)
{
    if (s < l->o->nslots)
    {
        l->stamp[s] = l->epoch;
        l->val[s] = v;
    }
}

static void live_range(Live *l, uint64_t from, uint64_t n, uint8_t v)
{
    for (uint64_t k = 0; k < n && from + k < l->o->nslots; k++)
    {
        live_set(l, (MirSlot)(from + k), v);
    }
}

static void live_all(Live *l, uint8_t v)
{
    l->epoch++;
    l->base = v;
}

// The slots `in` reads become live (as reads() says).
static void live_reads(Live *l, const MirInst *in)
{
    const MirFunc *f = l->o->f;
    switch (in->op)
    {
    case MIR_BIN:
    case MIR_STORE:
        live_set(l, in->a, 1);
        live_set(l, in->b, 1);
        break;
    case MIR_COPY:
    case MIR_BINI:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_NORM:
    case MIR_LOAD:
    case MIR_JZ:
    case MIR_JNZ:
    case MIR_GSTORE:
    case MIR_TRAP:
    case MIR_LOADN:
        live_set(l, in->a, 1);
        break;
    case MIR_WRITE:
        if (in->sub != MW_SPACE && in->sub != MW_NL)
        {
            live_set(l, in->a, 1);
        }
        break;
    case MIR_CALL: // its window (addressed slots are always live)
        if (f->frame_size < l->o->nslots)
        {
            live_range(l, f->frame_size, l->o->nslots - f->frame_size, 1);
        }
        break;
    case MIR_RET:
        live_range(l, 0, f->ret_slots, 1);
        break;
    case MIR_MOVE:
        live_range(l, in->a, in->imm, 1);
        break;
    default:
        break;
    }
}

// From liveness after `in` to liveness before it, in live_after's order: a read, then a label
// or a branch, then an overwrite, then an end.
static void live_step(Live *l, const MirInst *in)
{
    if (in->op == MIR_LABEL || MIR_BRANCHES(in))
    {
        live_all(l, 1);
        return;
    }
    if (MIR_ENDS(in))
    {
        live_all(l, 0); // (a RET's result slots: its reads, below)
        live_reads(l, in);
        return;
    }
    if (in->op == MIR_ZERO)
    {
        live_range(l, in->a, in->imm, 0);
    }
    else if (in->op == MIR_LOADN || in->op == MIR_MOVE)
    {
        live_range(l, in->d, in->imm, 0);
    }
    else if (produces(in->op))
    {
        live_set(l, in->d, 0);
    }
    live_reads(l, in); // (LOADN's a and MOVE's own slots: read, so live again)
}

// Takes out what writes a slot that no instruction reads. Liveness does not see it when a branch
// or a label comes next (there, every slot counts as read), so it stayed in the loops.
static int dce_unread(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    char *base = cx.regions[REGION_MIR].base;
    size_t mark = cx.regions[REGION_MIR].used;
    Live read = {o, (uint32_t *)region_push(REGION_MIR, ((size_t)o->nslots * 4 + 7) & ~(size_t)7),
                 (uint8_t *)region_push(REGION_MIR, (o->nslots + 7) & ~(size_t)7), 1, 0};
    memset(read.stamp, 0, (size_t)o->nslots * 4);
    for (size_t i = 0; i < f->n; i++)
    {
        live_reads(&read, &f->code[i]);
    }
    for (size_t i = 0; i < f->n; i++)
    {
        if (only_produces(&f->code[i]) && !live_get(&read, f->code[i].d))
        {
            delete_inst(&f->code[i]);
            changed = 1;
        }
    }
    if (cx.regions[REGION_MIR].base == base)
    {
        region_set_end(REGION_MIR, base + mark);
    }
    return changed;
}

static int dce_scan(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    for (size_t i = f->n; i-- > 0;)
    {
        MirInst *in = &f->code[i];
        if (only_produces(in) && !live_after(o, i, in->d))
        {
            delete_inst(in);
            changed = 1;
        }
        else if (in->op == MIR_ZERO)
        {
            int any = 0;
            for (uint64_t k = 0; k < in->imm && !any; k++)
            {
                any = live_after(o, i, (MirSlot)(in->a + k));
            }
            if (!any)
            {
                delete_inst(in);
                changed = 1;
            }
        }
    }
    return changed;
}

static int dce(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    if (f->n <= DCE_BY_SCAN)
    {
        return dce_scan(o);
    }
    // (a region leaving its shared page starts again elsewhere: then nothing is given back)
    char *base = cx.regions[REGION_MIR].base;
    size_t mark = cx.regions[REGION_MIR].used;
    Live l = {o, (uint32_t *)region_push(REGION_MIR, ((size_t)o->nslots * 4 + 7) & ~(size_t)7),
              (uint8_t *)region_push(REGION_MIR, (o->nslots + 7) & ~(size_t)7), 1, 0};
    memset(l.stamp, 0, (size_t)o->nslots * 4); // nothing stamped: every slot is `base`, dead at the end
    for (size_t i = f->n; i-- > 0;)
    {
        MirInst *in = &f->code[i];
        if (only_produces(in) && !live_get(&l, in->d))
        {
            delete_inst(in); // (removed: it reads nothing, so what it read may die too)
            changed = 1;
            continue;
        }
        if (in->op == MIR_ZERO)
        {
            int any = 0;
            for (uint64_t k = 0; k < in->imm && !any; k++)
            {
                any = live_get(&l, (MirSlot)(in->a + k));
            }
            if (!any)
            {
                delete_inst(in);
                changed = 1;
                continue;
            }
        }
        live_step(&l, in);
    }
    if (cx.regions[REGION_MIR].base == base)
    {
        region_set_end(REGION_MIR, base + mark);
    }
    return changed;
}

// `t = a + b; d = t` with t read by nobody else: `d = a + b`.
static int settle_copies(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    for (size_t i = 1; i < f->n; i++)
    {
        MirInst *in = &f->code[i], *made = in - 1;
        if (in->op == MIR_COPY && in->a != in->d && produces(made->op) && made->d == in->a && in->a < o->nslots &&
            in->d < o->nslots && !o->addressed[in->a] && !o->addressed[in->d] && !live_after(o, i, in->a))
        {
            made->d = in->d;
            delete_inst(in);
            changed = 1;
        }
    }
    return changed;
}

// Per instruction: 1 when it is a write whose slot nobody reads after it (fold, merge_output).
// In the region, after the code: given back with the region's next start (it is small: n bytes).
static uint8_t *write_dead(Opt *o)
{
    MirFunc *f = o->f;
    uint8_t *dead = (uint8_t *)region_push(REGION_MIR, (f->n + 7) & ~(size_t)7);
    Live l = {o, (uint32_t *)region_push(REGION_MIR, ((size_t)o->nslots * 4 + 7) & ~(size_t)7),
              (uint8_t *)region_push(REGION_MIR, (o->nslots + 7) & ~(size_t)7), 1, 0};
    memset(l.stamp, 0, (size_t)o->nslots * 4);
    for (size_t i = f->n; i-- > 0;)
    {
        const MirInst *in = &f->code[i];
        dead[i] = in->op == MIR_WRITE && in->sub != MW_SPACE && in->sub != MW_NL && !live_get(&l, in->a);
        live_step(&l, in);
    }
    return dead;
}

// ---- bounds ----------------------------------------------------------------------------------
//
// An index guard (`t = lt.u64 i, N; jnz t, ok; ...; trap; ok:`) that passed says i < N from `ok`
// on, while i is not written: `ok` is reached only from it (the other way traps). A later guard of
// the same i against N or more is then true (`xs[i]` read, `out[i]` written: one check), and fold
// takes its trap away. N is a constant or a slot, a slice's length: that one only while the slot is
// not written either.

typedef struct
{
    MirSlot i;
    MirSlot len; // the slot N is in, or UINT32_MAX: it is the constant n
    uint64_t n;
} Below;

// Does knowing a say b?
static int below_says(const Below *a, const Below *b)
{
    return a->i == b->i && a->len == b->len && a->n <= b->n;
}

// The constant in slot s at instruction k, if the block writes it with one before k.
static int const_before(const MirFunc *f, size_t k, MirSlot s, uint64_t *v)
{
    while (k-- > 0)
    {
        const MirInst *in = &f->code[k];
        if (in->op == MIR_LABEL || MIR_BRANCHES(in) || in->op == MIR_CALL)
        {
            return 0;
        }
        if (kills(in, s))
        {
            if (in->op != MIR_CONST)
            {
                return 0;
            }
            *v = in->imm;
            return 1;
        }
    }
    return 0;
}

// Is instruction k `t = lt.u64 i, N` (sub: or its opposite, MB_GE)?
static int index_compare(const MirFunc *f, size_t k, uint8_t sub, Below *b)
{
    const MirInst *in = &f->code[k];
    if ((in->op != MIR_BIN && in->op != MIR_BINI) || in->sub != sub || in->var != MV_U64 || in->d == in->a)
    {
        return 0;
    }
    *b = (Below){in->a, UINT32_MAX, in->imm};
    if (in->op == MIR_BINI)
    {
        return 1;
    }
    if (!const_before(f, k, in->b, &b->n))
    {
        b->len = in->b;
        b->n = 0;
    }
    return in->b != in->d;
}

// What the branch at k proves where it goes: `t = i < N; jnz t, l`, or `jz t, out; jump l`.
static int branch_proves(const MirFunc *f, size_t k, Below *b)
{
    const MirInst *br = &f->code[k];
    if (br->op == MIR_JUMP && k > 0 && f->code[k - 1].op == MIR_JZ && f->code[k - 1].imm != br->imm)
    {
        br = &f->code[--k];
    }
    else if (br->op != MIR_JNZ)
    {
        return 0;
    }
    return k > 0 && f->code[k - 1].d == br->a && index_compare(f, k - 1, MB_LT, b);
}

// `for i: lo..hi` with both known: the loop of label k, which only the branch at j comes back to,
// while i + 1 is not hi + 1 (or is less than a length). So in it i is below hi + 1, if nothing
// else writes i.
#define RANGE_REACH 4096 // the longest body looked at: loops inside loops are each looked at
static int range_loop(const Opt *o, size_t k, size_t j, Below *b)
{
    const MirFunc *f = o->f;
    if (j < k + 3 || j - k > RANGE_REACH || f->code[j].op != MIR_JNZ)
    {
        return 0;
    }
    const MirInst *cmp = &f->code[j - 1], *next = &f->code[j - 2];
    uint64_t lo, end = cmp->imm;
    if (next->op != MIR_BINI || next->sub != MB_ADD || next->var != MV_U64 || next->imm != 1 || next->a != next->d ||
        f->code[j].a != cmp->d || (cmp->op != MIR_BINI && cmp->op != MIR_BIN) ||
        (cmp->sub != MB_NE && cmp->sub != MB_LT) ||
        cmp->var != MV_U64 || cmp->a != next->d || cmp->d == next->d || !const_before(f, k, next->d, &lo) ||
        (cmp->op == MIR_BIN && !const_before(f, k, cmp->b, &end)) || lo >= end)
    {
        return 0;
    }
    for (size_t m = k + 1; m < j - 2; m++)
    {
        if (changes(o, &f->code[m], next->d) || (cmp->op == MIR_BIN && changes(o, &f->code[m], cmp->b)))
        {
            return 0;
        }
    }
    *b = (Below){next->d, UINT32_MAX, end};
    return 1;
}

static int known_bounds(Opt *o)
{
    MirFunc *f = o->f;
    int changed = 0;
    // The branches to each label, as lists: 1 + the instruction, 0 at the end.
    char *base = cx.regions[REGION_MIR].base;
    size_t mark = cx.regions[REGION_MIR].used;
    uint32_t *to = (uint32_t *)region_push(REGION_MIR, ((size_t)f->nlabels * 4 + 8) & ~(size_t)7);
    uint32_t *next = (uint32_t *)region_push(REGION_MIR, (f->n * 4 + 8) & ~(size_t)7);
    memset(to, 0, (size_t)f->nlabels * 4);
    for (size_t k = 0; k < f->n; k++)
    {
        if (MIR_BRANCHES(&f->code[k]))
        {
            next[k] = to[f->code[k].imm];
            to[f->code[k].imm] = (uint32_t)k + 1;
        }
    }
    Below held[MAX_FACTS];
    int nheld = 0;
    uint32_t pending_label = UINT32_MAX; // the `ok` of the guard just passed, and what it proves
    Below pending = {0, 0, 0};
    for (size_t k = 0; k < f->n; k++)
    {
        MirInst *in = &f->code[k];
        if (in->op == MIR_LABEL)
        {
            uint32_t only = to[in->imm]; // the guard's branch, when no other comes here
            if (!only) // nobody does: the code before it just goes on
            {
                delete_inst(in);
                changed = 1;
                continue;
            }
            int guard = in->imm == pending_label && k > 0 && MIR_ENDS(&f->code[k - 1]) && only && !next[only - 1];
            if (guard)
            {
                if (nheld < MAX_FACTS)
                {
                    held[nheld++] = pending;
                }
            }
            else if (k > 0 && MIR_NO_FALLTHROUGH(&f->code[k - 1]))
            {
                nheld = 0;
            }
            for (uint32_t j = nheld && !guard ? only : 0; j; j = next[j - 1])
            {
                Below b = {0, 0, 0}; // (a loop: what its last test proves is what the first one did)
                int proves = branch_proves(f, j - 1, &b);
                for (int h = 0; h < nheld; h++)
                {
                    if (!proves || !below_says(&b, &held[h]))
                    {
                        held[h--] = held[--nheld];
                    }
                }
            }
            if (!next[only - 1] && only - 1 > k && nheld < MAX_FACTS && range_loop(o, k, only - 1, &held[nheld]))
            {
                nheld++;
            }
            pending_label = UINT32_MAX;
            continue;
        }
        Below b;
        if (index_compare(f, k, MB_LT, &b))
        {
            for (int h = 0; h < nheld; h++)
            {
                if (below_says(&held[h], &b))
                {
                    *in = (MirInst){.op = MIR_CONST, .d = in->d, .imm = 1};
                    changed = 1;
                    break;
                }
            }
            if (in->op != MIR_CONST && k + 1 < f->n && f->code[k + 1].op == MIR_JNZ && f->code[k + 1].a == in->d)
            {
                pending_label = (uint32_t)f->code[k + 1].imm;
                pending = b;
            }
        }
        if ((in->op == MIR_JZ || in->op == MIR_JNZ) && k > 0 && nheld < MAX_FACTS && f->code[k - 1].d == in->a &&
            index_compare(f, k - 1, in->op == MIR_JZ ? MB_LT : MB_GE, &b)) // not taken: it is below
        {
            held[nheld++] = b;
            pending_label = UINT32_MAX; // (what a guard before this one skips to does not have it)
        }
        // What this instruction writes is no longer known to be in range.
        for (int h = 0; h < nheld; h++)
        {
            if (changes(o, in, held[h].i) || (held[h].len != UINT32_MAX && changes(o, in, held[h].len)))
            {
                held[h--] = held[--nheld];
            }
        }
    }
    if (cx.regions[REGION_MIR].base == base)
    {
        region_set_end(REGION_MIR, base + mark);
    }
    return changed;
}

// May `in` change slot s, in whole or in part, or through memory? (A call writes its window and
// whatever is addressed; a store, whatever is addressed.)
static int may_write(const Opt *o, const MirInst *in, MirSlot s)
{
    if (in->op == MIR_ZERO)
    {
        return s >= in->a && s < in->a + in->imm;
    }
    if (in->op == MIR_MOVE || in->op == MIR_LOADN)
    {
        return s >= in->d && s < in->d + in->imm;
    }
    if (in->op == MIR_CALL)
    {
        return s >= o->f->frame_size || s >= o->nslots || o->addressed[s];
    }
    if (in->op == MIR_STORE)
    {
        return s >= o->nslots || o->addressed[s];
    }
    return produces(in->op) && in->d == s;
}

// The loop lower_for makes for a collection (study, experiment 1 of "Modelos de execução"):
//
//       last = copy len                ; the length, read once
//       t = ge.u64 i, last; jnz t, end
//   L:  ...
//       c = lt.u64 i, len; jnz c, ok; trap   ; `xs[i]` of a `[..]T`: its bounds check
//   ok: ...
//       i = add.u64 i, 1
//       t = lt.u64 i, last; jnz t, L
//
// Is the JNZ at b the back edge of one, with L reached only from the guard and from b, no
// branch from outside going into it, and nothing inside it writing i (but the step at b - 2),
// last or len? Then i < last = len everywhere before the step. (*h: L's index.)
typedef struct
{
    uint32_t *at; // a label's index, + 1 (0: no such label)
    uint32_t *in; // the branches to a label
    uint32_t n;   // labels
} Labels;

static int labels_of(MirFunc *f, Labels *l)
{
    l->n = 0;
    for (size_t k = 0; k < f->n; k++)
    {
        if (f->code[k].op == MIR_LABEL && f->code[k].imm + 1 > l->n)
        {
            l->n = (uint32_t)f->code[k].imm + 1;
        }
    }
    if (!l->n)
    {
        return 0;
    }
    size_t bytes = (l->n * sizeof(uint32_t) + 7) & ~(size_t)7;
    l->at = (uint32_t *)region_push(REGION_MIR, bytes);
    l->in = (uint32_t *)region_push(REGION_MIR, bytes);
    memset(l->at, 0, l->n * sizeof(uint32_t));
    memset(l->in, 0, l->n * sizeof(uint32_t));
    for (size_t k = 0; k < f->n; k++)
    {
        if (f->code[k].op == MIR_LABEL)
        {
            l->at[f->code[k].imm] = (uint32_t)k + 1;
        }
        else if (MIR_BRANCHES(&f->code[k]) && f->code[k].imm < l->n)
        {
            l->in[f->code[k].imm]++;
        }
    }
    return 1;
}

static int for_loop(const Opt *o, const Labels *l, size_t b, size_t *hp, MirSlot *ip, MirSlot *lastp, MirSlot *lenp)
{
    const MirFunc *f = o->f;
    if (b < 3)
    {
        return 0;
    }
    const MirInst *back = &f->code[b], *more = &f->code[b - 1], *step = &f->code[b - 2];
    if (back->op != MIR_JNZ || back->imm >= l->n || !l->at[back->imm] || l->at[back->imm] - 1 >= b ||
        l->in[back->imm] != 1)
    {
        return 0;
    }
    size_t h = l->at[back->imm] - 1; // L
    MirSlot i = step->d, last = more->b;
    if (more->op != MIR_BIN || more->sub != MB_LT || more->var != MV_U64 || more->d != back->a ||
        more->a != i || step->op != MIR_BINI || step->sub != MB_ADD || step->var != MV_U64 ||
        step->a != i || step->imm != 1 || i == last || h < 2)
    {
        return 0;
    }
    const MirInst *skip = &f->code[h - 1], *ge = &f->code[h - 2];
    if (skip->op != MIR_JNZ || ge->op != MIR_BIN || ge->sub != MB_GE || ge->var != MV_U64 ||
        ge->d != skip->a || ge->a != i || ge->b != last || ge->d == i || ge->d == last)
    {
        return 0;
    }
    // last = copy len, straight before the guard, and len unchanged from there to L
    MirSlot len = 0;
    int found = 0;
    for (size_t k = h - 2; k-- > 0;)
    {
        const MirInst *in = &f->code[k];
        if (in->op == MIR_LABEL || MIR_BRANCHES(in) || MIR_ENDS(in))
        {
            break;
        }
        if (may_write(o, in, last))
        {
            found = in->op == MIR_COPY && in->a != last && in->a != i;
            len = in->a;
            break;
        }
    }
    if (!found || ge->d == len)
    {
        return 0;
    }
    for (size_t k = h - 2; k-- > 0;)
    {
        const MirInst *in = &f->code[k];
        if (in->op == MIR_COPY && in->d == last)
        {
            break;
        }
        if (may_write(o, in, len))
        {
            return 0;
        }
    }
    for (size_t k = 0; k < f->n; k++)
    {
        const MirInst *in = &f->code[k];
        int inside = k > h && k <= b;
        if (MIR_BRANCHES(in) && in->imm < l->n && l->at[in->imm] && !inside)
        {
            size_t to = l->at[in->imm] - 1;
            if (to >= h && to <= b)
            {
                return 0; // into the loop from outside
            }
        }
        if (inside && ((k != b - 2 && may_write(o, in, i)) || may_write(o, in, last) ||
                       may_write(o, in, len) || MIR_IS_TAIL(in)))
        {
            return 0;
        }
    }
    *hp = h;
    *ip = i;
    *lastp = last;
    *lenp = len;
    return 1;
}

// In such a loop, every `lt.u64 i, len` (or `i, last`) before the step is true: it becomes the
// constant 1, and fold drops the bounds check's trap.
static int loop_bounds(Opt *o)
{
    MirFunc *f = o->f;
    Labels l;
    if (!labels_of(f, &l))
    {
        return 0;
    }
    int changed = 0;
    for (size_t b = 3; b < f->n; b++)
    {
        size_t h;
        MirSlot i, last, len;
        if (!for_loop(o, &l, b, &h, &i, &last, &len))
        {
            continue;
        }
        for (size_t k = h + 1; k < b - 2; k++)
        {
            MirInst *in = &f->code[k];
            if (in->op == MIR_BIN && in->sub == MB_LT && in->var == MV_U64 && in->a == i &&
                (in->b == len || in->b == last) && in->d != i && in->d != last && in->d != len)
            {
                *in = (MirInst){.op = MIR_CONST, .d = in->d, .imm = 1};
                changed = 1;
            }
        }
    }
    return changed;
}

// In such a loop, the address of xs[i], `t = mul.u64 i, K; p = add.u64 base, t`, at the top of
// the turn: p becomes an induction variable. It is set once before the guard (base + i * K) and
// moves by K with the step, and the two instructions go. Only when the pair is reached straight
// from L (no branch before it, and no label anything branches to), base does not change in the
// loop, t is read nowhere else and p nowhere outside the turn after the pair. One loop a call:
// the rounds of mir_optimize do the next.
static int loop_iv(Opt *o)
{
    MirFunc *f = o->f;
    Labels l;
    if (!labels_of(f, &l))
    {
        return 0;
    }
    for (size_t b = 3; b < f->n; b++)
    {
        size_t h;
        MirSlot i, last, len;
        if (!for_loop(o, &l, b, &h, &i, &last, &len))
        {
            continue;
        }
        size_t k = h + 1;
        for (; k + 1 < b - 2; k++)
        {
            const MirInst *in = &f->code[k];
            if (MIR_BRANCHES(in) || MIR_ENDS(in) || in->op == MIR_CALL ||
                (in->op == MIR_LABEL && in->imm < l.n && l.in[in->imm]))
            {
                k = b; // a turn that is not straight to the pair
                break;
            }
            if (in->op == MIR_BINI && in->sub == MB_MUL && in->var == MV_U64 && in->a == i)
            {
                break;
            }
        }
        if (k + 1 >= b - 2)
        {
            continue;
        }
        const MirInst *mul = &f->code[k], *add = &f->code[k + 1];
        MirSlot t = mul->d, p = add->d;
        MirSlot base = add->a == t ? add->b : add->a;
        if (add->op != MIR_BIN || add->sub != MB_ADD || add->var != MV_U64 || (add->a != t && add->b != t) ||
            add->a == add->b || t == i || p == i || p == t || base == p || base == i || base == t ||
            p == last || p == len || t == last || t == len || base >= o->nslots || o->addressed[base] ||
            p >= o->nslots || o->addressed[p] || t >= o->nslots || o->addressed[t] ||
            p >= f->frame_size || t >= f->frame_size)
        {
            continue;
        }
        int ok = 1;
        for (size_t j = 0; ok && j < f->n; j++)
        {
            const MirInst *in = &f->code[j];
            int inside = j > h && j <= b;
            if (j == k || j == k + 1)
            {
                continue;
            }
            if (reads(o, in, t) || (inside && may_write(o, in, t)))
            {
                ok = 0; // t: only the pair's
            }
            else if (inside && (may_write(o, in, base) || may_write(o, in, p)))
            {
                ok = 0;
            }
            else if (reads(o, in, p) && !(j > k + 1 && j < b - 2))
            {
                ok = 0; // p read before the pair in the turn, or after the loop
            }
        }
        if (!ok)
        {
            continue;
        }
        // Two before the guard and one after the step; the pair becomes nops (compact drops them).
        // At the guard, base and i hold what they hold at L: the guard writes neither.
        uint32_t step_k = mul->imm;
        size_t need = f->n + 3;
        if (need > f->cap)
        {
            f->code = (MirInst *)region_grow_array(REGION_MIR, f->code, sizeof(MirInst), &f->cap, need);
        }
        MirInst init_mul = {.op = MIR_BINI, .sub = MB_MUL, .var = MV_U64, .d = p, .a = i, .imm = step_k};
        MirInst init_add = {.op = MIR_BIN, .sub = MB_ADD, .var = MV_U64, .d = p, .a = base, .b = p};
        MirInst move = {.op = MIR_BINI, .sub = MB_ADD, .var = MV_U64, .d = p, .a = p, .imm = step_k};
        f->code[k].op = MIR__COUNT;
        f->code[k + 1].op = MIR__COUNT;
        // From the end: after the step (b - 2) one more; before the guard (h - 2) two more.
        size_t to = need;
        for (size_t j = f->n; j-- > 0;)
        {
            if (j == b - 2)
            {
                f->code[--to] = move;
            }
            f->code[--to] = f->code[j];
            if (j == h - 2)
            {
                f->code[--to] = init_add;
                f->code[--to] = init_mul;
            }
        }
        f->n = need;
        return 1;
    }
    return 0;
}

// ---- the pass ---------------------------------------------------------------------------------

static void optimize(MirFunc *f)
{
    // The slots it may touch: the frame, the call window, and what instructions name.
    uint32_t nslots = f->frame_size + 1;
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        MirSlot top = in->d > in->a ? in->d : in->a;
        top = in->b > top ? in->b : top;
        if (in->op == MIR_ZERO || in->op == MIR_ADDR)
        {
            top = (MirSlot)(in->a + in->imm);
        }
        if (in->op == MIR_MOVE)
        {
            top = (MirSlot)((in->d > in->a ? in->d : in->a) + in->imm);
        }
        if (in->op == MIR_LOADN)
        {
            top = (MirSlot)(in->d + in->imm) > top ? (MirSlot)(in->d + in->imm) : top;
        }
        nslots = top + 1 > nslots ? top + 1 : nslots;
    }
    if (nslots > (1u << 16) || f->n > (1u << 20))
    {
        return; // too large to be worth it here
    }
    Opt o = {.f = f, .nslots = nslots};
    o.addressed = (uint8_t *)region_push(REGION_MIR, (nslots + 7) & ~(size_t)7);
    o.known = (uint32_t *)region_push(REGION_MIR, ((size_t)nslots * 4 + 7) & ~(size_t)7);
    memset(o.known, 0, (size_t)nslots * 4);
    o.value = (uint64_t *)region_push(REGION_MIR, nslots * sizeof(uint64_t));
    o.since = (uint32_t *)region_push(REGION_MIR, ((size_t)nslots * 4 + 7) & ~(size_t)7);
    for (int round = 0; round < 8; round++)
    {
        int changed = frame_fields(&o);
        mark_addressed(&o);
        changed |= known_bounds(&o);
        changed |= loop_bounds(&o);
        changed |= loop_iv(&o);
        changed |= fold(&o);
        compact(f);
        expand_writes(&o);
        mark_addressed(&o);
        changed |= merge_output(&o);
        changed |= dead_stores(&o);
        mark_addressed(&o);
        changed |= dce_unread(&o) | dce(&o);
        compact(f);
        changed |= settle_copies(&o);
        compact(f);
        if (!changed)
        {
            break;
        }
    }
}

void mir_optimize(MirFunc *f)
{
    Span was = span_enter(SPAN_OPTIMIZE);
    optimize(f);
    span_leave(was);
}
