// ssa.c (v3): taking the SSA form out (docs/v3-resultados.md 4j). The lowering builds a function in
// which every register is written once and a `phi` joins the values of a block's predecessors; the
// interpreter, the C emission and the stencils only know the instructions of the table that are not
// `phi`. This pass writes the copies instead.
//
// A phi group is the run of phis that starts a block. Each edge into it is a jump or a branch
// (the pc the phi names); the phis give one operand per edge, and all the operands of an edge are
// copied at once (a parallel copy: the values swap when they must).
//   - An edge that is a `jump` has the block's end for its own: the copies go before the jump.
//   - An edge that is a conditional branch also leads somewhere else, so the copies get a block of
//     their own, put just before the target; the branch goes there. (The critical edge is split.)
// A copy is not made when the register it copies from can be the register it copies to: the
// instruction that wrote it, in the same block, changes its destination, when the one it copies
// to is not read or written after that. A call is left out of this: the tail call of the C
// emission (emit_c.c call_is_tail) is a `call d` followed by `move 0, d`.
#include "v3/mir/mir.h"

#include <stdlib.h>
#include <string.h>

#define MAX_RENAME_SPAN 64 // how far back a def is looked for (a longer block is just copied)

typedef struct
{
    int32_t d, s;
} Copy;

typedef struct
{
    MirInst *code;
    uint32_t len;
} Out;

static void put(Out *o, MirInst i)
{
    o->code[o->len++] = i;
}

static int is_ctl(const MirInst *i)
{
    return mir_info[i->op].kind == MIR_KIND_CTL;
}

// Does the instruction read or write register r?
static int touches(const MirInst *i, int32_t r)
{
    const MirInfo *mi = &mir_info[i->op];
    int32_t reg[3] = {i->d, i->a, i->b};
    for (int s = 0; s < 3; s++)
    {
        if ((mi->role[s] == MIR_ROLE_R || mi->role[s] == MIR_ROLE_W) && reg[s] == r)
        {
            return 1;
        }
    }
    return 0;
}

typedef struct
{
    MirFunc *f;
    int32_t *defpc; // the instruction that writes each register (-1: none, a parameter)
    uint32_t *uses; // how many instructions and phi operands read each register
    uint8_t *is_target;
    uint32_t nregs0; // the registers the function had (the saves of cycles come after)
} Ctx;

// Can the def of `s` write `d` itself? Yes when it is in the block that ends at `e`, it is not a
// call, nobody else reads s, and nothing between it and the end reads or writes d.
static int renameable(const Ctx *c, uint32_t e, int32_t s, int32_t d)
{
    const MirFunc *f = c->f;
    int32_t q = c->defpc[s];
    if (q < 0 || (uint32_t)q >= e || e - (uint32_t)q > MAX_RENAME_SPAN || c->uses[s] != 1)
    {
        return 0;
    }
    const MirInst *def = &f->code[q];
    if (mir_is_call(def->op) || def->op == MIR_sys || def->op == MIR_phi ||
        mir_info[def->op].role[0] != MIR_ROLE_W || def->d != s)
    {
        return 0;
    }
    for (uint32_t x = (uint32_t)q + 1; x <= e; x++)
    {
        if (c->is_target[x] || (x < e && is_ctl(&f->code[x])) || touches(&f->code[x], d))
        {
            return 0;
        }
    }
    return 1;
}

// The instructions of a parallel copy, in an order that reads every source before it is written.
static void sequence(Out *o, const Ctx *c, Copy *cp, uint32_t n, uint32_t *nregs)
{
    for (uint32_t i = 0; i < n;) // (a copy of a register to itself is none)
    {
        i += cp[i].d == cp[i].s ? (cp[i] = cp[--n], 0) : 1;
    }
    while (n)
    {
        int progress = 0;
        for (uint32_t i = 0; i < n;)
        {
            int blocked = 0;
            for (uint32_t j = 0; j < n; j++)
            {
                blocked |= j != i && cp[j].s == cp[i].d;
            }
            if (blocked)
            {
                i++;
                continue;
            }
            int32_t q = (uint32_t)cp[i].s < c->nregs0 ? c->defpc[cp[i].s] : -1; // (a save has no def)
            if (q >= 0 && c->f->code[q].op == MIR_const)
            {
                put(o, (MirInst){MIR_const, cp[i].d, 0, 0, c->f->code[q].k});
            }
            else
            {
                put(o, (MirInst){MIR_move, cp[i].d, cp[i].s, 0, 0});
            }
            cp[i] = cp[--n];
            progress = 1;
        }
        if (!progress) // only cycles are left: save one destination, and its readers read the save
        {
            int32_t t = (int32_t)(*nregs)++;
            put(o, (MirInst){MIR_move, t, cp[0].d, 0, 0});
            for (uint32_t j = 0; j < n; j++)
            {
                if (cp[j].s == cp[0].d)
                {
                    cp[j].s = t;
                }
            }
        }
    }
}

// The function ends with one `move 0, s` (r0 is the result and only that move writes it): the
// registers of s's web are r0 then, and the move is not needed. A call's result stays where it is:
// `call d` then `move 0, d` is the tail call of the C emission.
static uint32_t result_into_r0(MirFunc *f)
{
    int32_t q = -1;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        int32_t reg[3] = {i->d, i->a, i->b};
        for (int s = i->d && i->a && i->b ? 3 : 0; s < 3; s++)
        {
            if (reg[s] == 0 && (mi->role[s] == MIR_ROLE_W || mi->role[s] == MIR_ROLE_R))
            {
                if (q >= 0 || s != 0 || i->op != MIR_move)
                {
                    return f->len; // r0 is written or read somewhere else too
                }
                q = (int32_t)pc;
            }
        }
    }
    if (q < 0)
    {
        return f->len;
    }
    int32_t s = f->code[q].a;
    if (s <= (int32_t)f->nargs || (uint32_t)s == f->fp)
    {
        return f->len;
    }
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        if (mi->role[0] == MIR_ROLE_W && i->d == s &&
            (pc > (uint32_t)q || mir_is_call(i->op) || i->op == MIR_sys))
        {
            return f->len; // a def after the move, or a call's result
        }
        if (pc != (uint32_t)q &&
            ((mi->role[1] == MIR_ROLE_R && i->a == s) || (mi->role[2] == MIR_ROLE_R && i->b == s)))
        {
            return f
                ->len; // it is worked with too: it wants a register, and r0 has none (backward.c)
        }
    }
    uint8_t *dead = calloc((size_t)f->len + 1, 1);
    dead[q] = 1;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        i->d = mi->role[0] != MIR_ROLE_N && i->d == s ? 0 : i->d;
        i->a = mi->role[1] != MIR_ROLE_N && i->a == s ? 0 : i->a;
        i->b = mi->role[2] != MIR_ROLE_N && i->b == s ? 0 : i->b;
    }
    uint32_t n = mir_compact(f, dead);
    free(dead);
    return n;
}

// What the exit leaves: a jump or a branch to the instruction after it is not needed (the
// lowering makes each way in from above a jump), and the result move goes into r0.
static uint32_t tidy(MirFunc *f)
{
    uint8_t *dead = calloc((size_t)f->len + 1, 1);
    int any = 0;
    for (uint32_t pc = f->len; pc-- > 0;)
    {
        if (mir_info[f->code[pc].op].kind == MIR_KIND_CTL && (uint32_t)f->code[pc].k > pc)
        {
            uint32_t x = pc + 1;
            while (x < (uint32_t)f->code[pc].k && dead[x])
            {
                x++;
            }
            dead[pc] = x == (uint32_t)f->code[pc].k;
            any |= dead[pc];
        }
    }
    if (any)
    {
        mir_compact(f, dead);
    }
    free(dead);
    return result_into_r0(f);
}

uint32_t mir_ssa_exit(MirFunc *f, MirAlloc alloc, void *ctx)
{
    uint32_t nphis = 0;
    for (uint32_t pc = 0; pc < f->len && !nphis; pc++)
    {
        nphis += f->code[pc].op == MIR_phi;
    }
    if (!nphis) // nothing to copy: the code is as it is, but in the caller's memory
    {
        if (alloc)
        {
            MirInst *code = alloc(ctx, sizeof(MirInst) * ((size_t)f->len + 1));
            memcpy(code, f->code, sizeof(MirInst) * f->len);
            f->code = code;
        }
        f->phi_ops = NULL;
        f->nphi_ops = 0;
        f->ssa = 0;
        return tidy(f);
    }
    uint32_t len = f->len, nops = 0, nphi = 0;
    for (uint32_t pc = 0; pc < len; pc++)
    {
        if (f->code[pc].op == MIR_phi)
        {
            nphi++;
            nops += (uint32_t)f->phi_ops[f->code[pc].k];
        }
    }
    Ctx c = {f, malloc(sizeof(int32_t) * (f->nregs + 1)), calloc(f->nregs + 1, sizeof(uint32_t)),
             calloc((size_t)len + 1, 1), f->nregs};
    for (uint32_t r = 0; r < f->nregs; r++)
    {
        c.defpc[r] = -1;
    }
    // where each register is written, how often it is read, and where a jump can land
    for (uint32_t pc = 0; pc < len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        int32_t reg[3] = {i->d, i->a, i->b};
        for (int s = 0; s < 3; s++)
        {
            if (mi->role[s] == MIR_ROLE_W)
            {
                c.defpc[reg[s]] = (int32_t)pc;
            }
            else if (mi->role[s] == MIR_ROLE_R)
            {
                c.uses[reg[s]]++;
            }
        }
        if (mi->role[3] == MIR_ROLE_T)
        {
            c.is_target[i->k] = 1;
        }
        if (i->op == MIR_phi)
        {
            const int32_t *ops = f->phi_ops + i->k;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                c.uses[ops[2 + 2 * j]]++;
            }
        }
    }
    // the copies of each edge, grouped by the pc of the jump or branch that takes it
    uint32_t *first = calloc((size_t)len + 2, sizeof(uint32_t));
    uint32_t *fill = calloc((size_t)len + 1, sizeof(uint32_t));
    Copy *copies = malloc(sizeof(Copy) * (nops + 1));
    for (int pass = 0; pass < 2; pass++)
    {
        for (uint32_t pc = 0; pc < len; pc++)
        {
            if (f->code[pc].op != MIR_phi)
            {
                continue;
            }
            const int32_t *ops = f->phi_ops + f->code[pc].k;
            for (int32_t j = 0; j < ops[0]; j++)
            {
                uint32_t e = (uint32_t)ops[1 + 2 * j];
                if (pass == 0)
                {
                    first[e + 1]++;
                }
                else
                {
                    copies[first[e] + fill[e]++] = (Copy){f->code[pc].d, ops[2 + 2 * j]};
                }
            }
        }
        if (pass == 0)
        {
            for (uint32_t pc = 0; pc <= len; pc++)
            {
                first[pc + 1] += first[pc];
            }
        }
    }
    // an edge that leaves a branch is split; one that leaves a jump is copied in place, and a
    // copy whose source can write its destination itself is not made
    uint8_t *split = calloc((size_t)len + 1, 1);
    for (uint32_t e = 0; e < len; e++)
    {
        uint32_t n = first[e + 1] - first[e];
        if (!n)
        {
            continue;
        }
        Copy *cp = copies + first[e];
        if (f->code[e].op != MIR_jump)
        {
            split[e] = 1;
            continue;
        }
        uint32_t kept = 0;
        for (uint32_t j = 0; j < n; j++)
        {
            int renamed = 0;
            if (cp[j].d != cp[j].s && renameable(&c, e, cp[j].s, cp[j].d))
            {
                renamed = 1;
                for (uint32_t k = 0; k < n; k++) // a copy still to make reads d at the end
                {
                    renamed &= k == j || cp[k].s != cp[j].d;
                }
            }
            if (renamed)
            {
                f->code[c.defpc[cp[j].s]].d = cp[j].d; // the def writes the phi's register itself
            }
            else if (cp[j].d != cp[j].s)
            {
                cp[kept++] = cp[j];
            }
        }
        fill[e] = kept; // (the count of the copies left)
    }
    // the new code: the old, the copies (twice, for the saves of a cycle), a jump for each stub
    // and one that guards each block of stubs
    uint32_t nregs = f->nregs;
    Out o = {alloc(ctx, sizeof(MirInst) * ((size_t)len + 2 * nops + 2 * nphi + 8)), 0};
    uint32_t *at = malloc(sizeof(uint32_t) * ((size_t)len + 1));
    uint32_t *stub_at = calloc((size_t)len + 1, sizeof(uint32_t));
    uint32_t *out_of = calloc((size_t)len + 1, sizeof(uint32_t));
    for (uint32_t pc = 0; pc < len; pc++)
    {
        const MirInst *i = &f->code[pc];
        if (i->op == MIR_phi)
        {
            if (pc == 0 || f->code[pc - 1].op != MIR_phi) // the first of a group: its stubs
            {
                const int32_t *ops = f->phi_ops + i->k;
                uint32_t ne = 0;
                uint32_t *edges = malloc(sizeof(uint32_t) * ((size_t)ops[0] + 1));
                for (int32_t j = 0; j < ops[0]; j++)
                {
                    if (split[ops[1 + 2 * j]])
                    {
                        edges[ne++] = (uint32_t)ops[1 + 2 * j];
                    }
                }
                for (uint32_t a = 1; a < ne; a++) // by pc: the layout is the same for any order
                {
                    uint32_t v = edges[a], b = a;
                    for (; b > 0 && edges[b - 1] > v; b--)
                    {
                        edges[b] = edges[b - 1];
                    }
                    edges[b] = v;
                }
                if (ne && o.len && o.code[o.len - 1].op != MIR_jump)
                {
                    put(&o, (MirInst){MIR_jump, 0, 0, 0, pc}); // over the stubs
                }
                for (uint32_t x = 0; x < ne; x++)
                {
                    uint32_t e = edges[x];
                    stub_at[e] = o.len;
                    sequence(&o, &c, copies + first[e], first[e + 1] - first[e], &nregs);
                    if (x + 1 < ne)
                    {
                        put(&o, (MirInst){MIR_jump, 0, 0, 0, pc}); // on into the block
                    }
                }
                free(edges);
            }
            at[pc] = o.len;
            continue;
        }
        at[pc] = o.len;
        if (!split[pc] && first[pc + 1] > first[pc])
        {
            sequence(&o, &c, copies + first[pc], fill[pc], &nregs);
        }
        out_of[pc] = o.len;
        put(&o, *i);
    }
    at[len] = o.len;
    // targets move to where their instruction went; a branch that takes an edge with copies goes
    // to the copies
    for (uint32_t x = 0; x < o.len; x++)
    {
        if (mir_info[o.code[x].op].role[3] == MIR_ROLE_T)
        {
            o.code[x].k = at[o.code[x].k];
        }
    }
    for (uint32_t e = 0; e < len; e++)
    {
        if (split[e])
        {
            o.code[out_of[e]].k = stub_at[e];
        }
    }
    f->code = o.code;
    f->len = o.len;
    f->nregs = nregs;
    f->phi_ops = NULL;
    f->nphi_ops = 0;
    f->ssa = 0; // (a register is written more than once now)
    uint32_t n = tidy(f);
    free(c.defpc);
    free(c.uses);
    free(c.is_target);
    free(first);
    free(fill);
    free(copies);
    free(split);
    free(at);
    free(stub_at);
    free(out_of);
    return n;
}

void mir_regs_compact(MirFunc *f)
{
    int32_t *to = malloc(sizeof(int32_t) * (f->nregs + 1));
    for (uint32_t r = 0; r < f->nregs; r++)
    {
        to[r] = -1;
    }
    uint32_t keep = f->nargs + 1 > f->fp ? f->nargs + 1 : f->fp; // r0, the parameters, fp
    for (uint32_t r = 0; r <= keep && r < f->nregs; r++)
    {
        to[r] = (int32_t)r;
    }
    uint32_t n = keep < f->nregs ? keep + 1 : f->nregs;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        int32_t reg[3] = {i->d, i->a, i->b};
        for (int s = 0; s < 3; s++)
        {
            if ((mi->role[s] == MIR_ROLE_R || mi->role[s] == MIR_ROLE_W) && to[reg[s]] < 0)
            {
                to[reg[s]] = (int32_t)n++;
            }
        }
    }
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        if (mi->role[0] == MIR_ROLE_W || mi->role[0] == MIR_ROLE_R)
        {
            i->d = to[i->d];
        }
        if (mi->role[1] == MIR_ROLE_W || mi->role[1] == MIR_ROLE_R)
        {
            i->a = to[i->a];
        }
        if (mi->role[2] == MIR_ROLE_W || mi->role[2] == MIR_ROLE_R)
        {
            i->b = to[i->b];
        }
    }
    f->nregs = n;
    free(to);
}
