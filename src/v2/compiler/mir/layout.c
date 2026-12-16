// layout.c (v2): the order of a function's blocks (docs/study-layout.md).
//
// The lowering writes blocks in the order of the source: a loop's test, then its exit, then its
// body; a bounds check's trap between the check and the access. On every turn the hot path takes
// a branch over the cold code. This pass reorders the blocks so the hot path falls through and
// cold code goes to the end, as Pettis & Hansen's block chaining (the base of LLVM's
// MachineBlockPlacement and of Propeller's intra-function layout), on the MIR the backend gets:
//
//   1. blocks: a label starts one; a branch, a return or a trap ends one (what follows an end
//      with no label is never run, and is dropped)
//   2. frequencies, estimated: 8 to the power of the loops a block is in (a backward branch closes
//      a loop over the blocks from its target to it that reach it), and 0 for a block that ends
//      in a trap
//   3. edges by weight (the smaller frequency of their two ends; 0 into a cold block), the heavier
//      first and, at equal weight, the fallthrough of the source order first: an edge joins the
//      chain ending at its source to the chain starting at its target. The entry stays first
//   4. chains: the entry's, then the others in source order, those of cold blocks last
//   5. branches rewritten: a jump to the next block goes, a conditional whose target is next is
//      inverted, a fallthrough that is not next becomes a jump
//
// When the order found is the source order nothing changes, byte for byte. MODAL_LAYOUT=0 leaves
// every function as lowered.
//
// With the program's own profile (MODAL_PROFILE_GEN / MODAL_PROFILE_USE, registry.c) the same
// chaining runs again, before the backend, on what was measured: how many times each block was
// entered and each conditional branch fell through (mir_layout_marks, mir_layout_profile). The arm
// a run takes falls through whatever its place in the source, and the blocks it never entered go
// to the end. MODAL_PROFILE_BLOCKS=0 keeps the profile for the rest and not for the blocks.
#include "v2/compiler/mir/mir.h"
#include <string.h>

typedef struct
{
    uint32_t start, end; // [start, end): its instructions, without what follows its end
    int32_t fall;        // the block it falls into (-1: none)
    int32_t target;      // the block its branch goes to (-1: none)
    uint32_t label;      // its label (UINT32_MAX: none yet)
    double freq;
    uint32_t depth;
    int32_t next, head, tail; // chains
} Block;

typedef struct
{
    uint32_t from, to;
    double w;
    uint8_t fall;
} Edge;

static struct
{
    Block *b;
    size_t bcap;
    Edge *e;
    size_t ecap;
    int32_t *label_block;
    size_t lcap;
    uint32_t *order;
    size_t ocap;
    MirInst *code;
    size_t ccap;
    uint8_t *in; // the blocks of the loop being measured
    size_t incap;
} lay;

static void *grow(void *p, size_t *cap, size_t want, size_t size)
{
    if (want <= *cap)
    {
        return p;
    }
    *cap = want * 2 + 16;
    p = realloc(p, *cap * size);
    if (!p)
    {
        fprintf(stderr, "modal: out of memory (block layout)\n");
        exit(1);
    }
    return p;
}

static int edge_before(const Edge *x, const Edge *y)
{
    if (x->w != y->w)
    {
        return x->w > y->w;
    }
    if (x->fall != y->fall)
    {
        return x->fall > y->fall;
    }
    return x->from < y->from || (x->from == y->from && x->to < y->to);
}

static void sort_edges(Edge *e, size_t n) // insertion sort for short lists, merge sort above
{
    if (n < 32)
    {
        for (size_t i = 1; i < n; i++)
        {
            Edge x = e[i];
            size_t j = i;
            while (j > 0 && edge_before(&x, &e[j - 1]))
            {
                e[j] = e[j - 1];
                j--;
            }
            e[j] = x;
        }
        return;
    }
    size_t h = n / 2;
    sort_edges(e, h);
    sort_edges(e + h, n - h);
    Edge *tmp = (Edge *)malloc(n * sizeof(Edge));
    if (!tmp)
    {
        fprintf(stderr, "modal: out of memory (block layout)\n");
        exit(1);
    }
    size_t i = 0, j = h, k = 0;
    while (i < h || j < n)
    {
        tmp[k++] = j >= n || (i < h && !edge_before(&e[j], &e[i])) ? e[i++] : e[j++];
    }
    memcpy(e, tmp, n * sizeof(Edge));
    free(tmp);
}

static int cold_block(const MirFunc *f, const Block *b)
{
    const MirInst *last = &f->code[b->end - 1];
    return b->end > b->start && last->op == MIR_TRAP && last->sub != MIR_TRAP_PART;
}

// 1. blocks: lay.b[0..nb), with what each falls into and branches to. 0: the function has a label
// or a branch this pass does not follow (it is left as it is).
static size_t split(const MirFunc *f)
{
    // 1. blocks
    size_t nb = 0;
    lay.b = (Block *)grow(lay.b, &lay.bcap, f->n + 1, sizeof(Block));
    lay.label_block = (int32_t *)grow(lay.label_block, &lay.lcap, f->nlabels + 1, sizeof(int32_t));
    for (uint32_t l = 0; l < f->nlabels; l++)
    {
        lay.label_block[l] = -1;
    }
    for (size_t i = 0; i < f->n;)
    {
        Block *b = &lay.b[nb];
        memset(b, 0, sizeof(*b));
        b->start = (uint32_t)i;
        b->label = UINT32_MAX;
        b->fall = b->target = -1;
        if (f->code[i].op == MIR_LABEL)
        {
            if (f->code[i].imm >= f->nlabels)
            {
                return 0; // not a label this function counts: leave it as it is
            }
            b->label = (uint32_t)f->code[i].imm;
            lay.label_block[b->label] = (int32_t)nb;
            i++;
        }
        while (i < f->n && f->code[i].op != MIR_LABEL && !MIR_BRANCHES(&f->code[i]) &&
               !MIR_ENDS(&f->code[i]))
        {
            i++;
        }
        if (i < f->n && f->code[i].op != MIR_LABEL)
        {
            i++; // the branch or the end
        }
        b->end = (uint32_t)i;
        nb++;
        if (b->end > b->start && MIR_NO_FALLTHROUGH(&f->code[b->end - 1]))
        {
            while (i < f->n && f->code[i].op != MIR_LABEL)
            {
                i++; // never run
            }
        }
    }
    for (size_t k = 0; k < nb; k++)
    {
        Block *b = &lay.b[k];
        const MirInst *last = b->end > b->start ? &f->code[b->end - 1] : NULL;
        if (last && MIR_BRANCHES(last))
        {
            if (last->imm >= f->nlabels || lay.label_block[last->imm] < 0)
            {
                return 0; // a branch to a label not in the code
            }
            b->target = lay.label_block[last->imm];
        }
        if (!(last && MIR_NO_FALLTHROUGH(last)))
        {
            b->fall = k + 1 < nb ? (int32_t)(k + 1) : -1;
        }
        b->head = b->tail = (int32_t)k;
        b->next = -1;
    }
    return nb;
}

// 3. to 5.: the edges lay.e[0..ne) by weight chain the blocks; the code is rewritten in their order.
static void place(MirFunc *f, size_t nb, size_t ne)
{
    sort_edges(lay.e, ne);
    for (size_t i = 0; i < ne; i++)
    {
        Block *u = &lay.b[lay.e[i].from], *v = &lay.b[lay.e[i].to];
        int32_t cu = u->head, cv = v->head;
        if (cu == cv || lay.b[cu].tail != (int32_t)lay.e[i].from || cv != (int32_t)lay.e[i].to)
        {
            continue;
        }
        lay.b[lay.b[cu].tail].next = cv; // chain cv after chain cu
        lay.b[cu].tail = lay.b[cv].tail;
        for (int32_t x = cv; x >= 0; x = lay.b[x].next)
        {
            lay.b[x].head = cu;
        }
    }
    // 4. the order: the entry's chain, the others by their head in source order, cold ones last
    lay.order = (uint32_t *)grow(lay.order, &lay.ocap, nb, sizeof(uint32_t));
    size_t no = 0;
    for (int pass = 0; pass < 2; pass++)
    {
        for (size_t k = 0; k < nb; k++)
        {
            const Block *b = &lay.b[k];
            if (b->head != (int32_t)k)
            {
                continue;
            }
            int cold = 1;
            for (int32_t x = (int32_t)k; x >= 0 && cold; x = lay.b[x].next)
            {
                cold = lay.b[x].freq == 0;
            }
            if (k != 0 && cold != pass)
            {
                continue;
            }
            if (k == 0 && pass)
            {
                continue;
            }
            for (int32_t x = (int32_t)k; x >= 0; x = lay.b[x].next)
            {
                lay.order[no++] = (uint32_t)x;
            }
        }
    }
    int same = 1;
    for (size_t k = 0; k < nb && same; k++)
    {
        same = lay.order[k] == k;
    }
    if (same)
    {
        return;
    }
    // 5. the code in that order. A block that is a target and has no label gets one.
    for (size_t p = 0; p < nb; p++)
    {
        const Block *b = &lay.b[lay.order[p]];
        int32_t nx = p + 1 < nb ? (int32_t)lay.order[p + 1] : -1;
        int32_t need[2] = {b->fall != nx ? b->fall : -1, b->target};
        for (int s = 0; s < 2; s++)
        {
            if (need[s] >= 0 && lay.b[need[s]].label == UINT32_MAX)
            {
                lay.b[need[s]].label = f->nlabels++;
            }
        }
    }
    lay.code = (MirInst *)grow(lay.code, &lay.ccap, f->n + 2 * nb, sizeof(MirInst));
    size_t n = 0;
    for (size_t p = 0; p < nb; p++)
    {
        const Block *b = &lay.b[lay.order[p]];
        int32_t nx = p + 1 < nb ? (int32_t)lay.order[p + 1] : -1;
        uint32_t i = b->start;
        if (b->label != UINT32_MAX)
        {
            lay.code[n++] = (MirInst){.op = MIR_LABEL, .imm = b->label};
            i += f->code[i].op == MIR_LABEL;
        }
        for (; i < b->end; i++)
        {
            MirInst in = f->code[i];
            if (i + 1 == b->end && MIR_BRANCHES(&in))
            {
                if (in.op == MIR_JUMP && b->target == nx)
                {
                    continue; // to the next block
                }
                if (in.op != MIR_JUMP && b->fall != nx && b->target == nx)
                {
                    in.op = in.op == MIR_JZ ? MIR_JNZ : MIR_JZ;
                    in.imm = lay.b[b->fall].label;
                    lay.code[n++] = in;
                    continue;
                }
            }
            lay.code[n++] = in;
        }
        const MirInst *last = b->end > b->start ? &f->code[b->end - 1] : NULL;
        int inverted = last && (last->op == MIR_JZ || last->op == MIR_JNZ) && b->fall != nx &&
                       b->target == nx;
        if (b->fall >= 0 && b->fall != nx && !inverted)
        {
            lay.code[n++] = (MirInst){.op = MIR_JUMP, .imm = lay.b[b->fall].label};
        }
    }
    f->code = lay.code;
    f->n = n;
    f->cap = n; // (the buffer is this pass's: nothing may grow it)
}

void mir_layout(MirFunc *f)
{
    static int off = -1;
    if (off < 0)
    {
        const char *v = getenv("MODAL_LAYOUT");
        off = v && v[0] == '0';
    }
    if (off || f->n < 3)
    {
        return;
    }
    size_t nb = split(f);
    if (nb < 3)
    {
        return;
    }
    // 2. frequencies
    lay.in = (uint8_t *)grow(lay.in, &lay.incap, nb, 1);
    for (size_t k = 0; k < nb; k++)
    {
        int32_t t = lay.b[k].target;
        if (t < 0 || (size_t)t > k)
        {
            continue;
        }
        // A backward branch: a loop of the blocks from t to k that reach k without leaving them
        // (a block between them that returns or exits is not in it).
        memset(lay.in + t, 0, k - (size_t)t + 1);
        lay.in[k] = 1;
        for (int changed = 1; changed;)
        {
            changed = 0;
            for (size_t j = k; j-- > (size_t)t;)
            {
                const Block *b = &lay.b[j];
                int r = (b->fall >= t && (size_t)b->fall <= k && lay.in[b->fall]) ||
                        (b->target >= t && (size_t)b->target <= k && lay.in[b->target]);
                if (r && !lay.in[j])
                {
                    lay.in[j] = 1;
                    changed = 1;
                }
            }
        }
        for (size_t j = (size_t)t; j <= k; j++)
        {
            lay.b[j].depth += lay.in[j];
        }
    }
    for (size_t k = 0; k < nb; k++)
    {
        Block *b = &lay.b[k];
        double fr = 1;
        for (uint32_t d = 0; d < b->depth && d < 6; d++)
        {
            fr *= 8;
        }
        b->freq = cold_block(f, b) ? 0 : fr;
    }
    // 3. edges, and chains
    size_t ne = 0;
    lay.e = (Edge *)grow(lay.e, &lay.ecap, 2 * nb, sizeof(Edge));
    for (size_t k = 0; k < nb; k++)
    {
        const Block *b = &lay.b[k];
        int32_t to[2] = {b->fall, b->target};
        for (int s = 0; s < 2; s++)
        {
            if (to[s] < 0 || to[s] == 0 || (s == 1 && to[1] == to[0]))
            {
                continue; // (nothing goes before the entry)
            }
            double a = b->freq, c = lay.b[to[s]].freq;
            double w = a < c ? a : c;
            if (w > 0)
            {
                lay.e[ne++] = (Edge){(uint32_t)k, (uint32_t)to[s], w, (uint8_t)(s == 0)};
            }
        }
    }
    place(f, nb, ne);
}

// ---- with the program's own counts (MODAL_PROFILE_GEN / MODAL_PROFILE_USE)
//
// The instrumented build counts, for each block of the function as the lowering left it, how many
// times it was entered, and for each block that ends in a conditional branch, how many times the
// branch fell through. mark[i] says where the counters go: MIR_BLOCK_STARTS (a block starts at i:
// its counter after its label, if i is one), MIR_BLOCK_FALLS (i is a conditional branch: its
// counter right after it). The block counters come first, in block order, then the fall counters,
// in block order. Returns how many, or -1 if the function's blocks are not followed.
long mir_layout_marks(const MirFunc *f, uint8_t *mark)
{
    memset(mark, 0, f->n);
    size_t nb = f->n ? split(f) : 0;
    if (!nb)
    {
        return -1;
    }
    long n = (long)nb;
    for (size_t k = 0; k < nb; k++)
    {
        const Block *b = &lay.b[k];
        mark[b->start] |= MIR_BLOCK_STARTS;
        const MirInst *last = b->end > b->start ? &f->code[b->end - 1] : NULL;
        if (last && (last->op == MIR_JZ || last->op == MIR_JNZ))
        {
            mark[b->end - 1] |= MIR_BLOCK_FALLS;
            n++;
        }
    }
    return n;
}

// The blocks chained by what was measured: an edge weighs the times it was taken (a block's
// entries for its jump or its fallthrough; for a conditional branch, the falls one way and the
// rest the other). A block never entered is cold: the chains of cold blocks go to the end, so the
// code the run used stays together. 0: the counts are not this function's (it changed).
int mir_layout_profile(MirFunc *f, const uint64_t *cnt, size_t n)
{
    size_t nb = f->n ? split(f) : 0;
    if (!nb)
    {
        return 0;
    }
    size_t ncond = 0;
    for (size_t k = 0; k < nb; k++)
    {
        const Block *b = &lay.b[k];
        const MirInst *last = b->end > b->start ? &f->code[b->end - 1] : NULL;
        ncond += last && (last->op == MIR_JZ || last->op == MIR_JNZ);
    }
    if (nb + ncond != n)
    {
        return 0;
    }
    if (nb < 2)
    {
        return 1;
    }
    size_t ne = 0, c = nb;
    lay.e = (Edge *)grow(lay.e, &lay.ecap, 2 * nb, sizeof(Edge));
    for (size_t k = 0; k < nb; k++)
    {
        Block *b = &lay.b[k];
        b->freq = (double)cnt[k];
        const MirInst *last = b->end > b->start ? &f->code[b->end - 1] : NULL;
        double wf = b->freq, wt = b->freq;
        if (last && (last->op == MIR_JZ || last->op == MIR_JNZ))
        {
            uint64_t falls = cnt[c++];
            wf = (double)falls;
            wt = cnt[k] > falls ? (double)(cnt[k] - falls) : 0;
        }
        int32_t to[2] = {b->fall, b->target};
        double w[2] = {wf, wt};
        for (int s = 0; s < 2; s++)
        {
            if (to[s] <= 0 || (s == 1 && to[1] == to[0]) || w[s] <= 0)
            {
                continue;
            }
            lay.e[ne++] = (Edge){(uint32_t)k, (uint32_t)to[s], w[s], (uint8_t)(s == 0)};
        }
    }
    lay.b[0].freq += lay.b[0].freq == 0; // (the entry stays first, cold or not)
    place(f, nb, ne);
    return 1;
}
