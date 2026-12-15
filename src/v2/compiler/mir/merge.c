// mir/merge.c (v2): function merging, counted and never done (observation only).
//
// Function merging (LLVM's MergeFunctions and GlobalMergeFunctions): generated functions whose
// MIR is the same in everything but the integer constants they compute with (docs/study.md,
// "Compilar uma família de funções uma vez") could share one native body, with those constants
// as parameters. Before writing such a
// transformation, this counts how much code admits it: MODAL_MERGE=1 reports at the end of
// code generation, on the error output, what the emitted functions would give. Nothing here
// changes what is generated; with MODAL_MERGE unset the only cost is one getenv.
//
// Three groupings, each a hash first and then a full comparison of the instructions (a collision
// only starts the comparison):
//   exact   the same MIR, constants included. Identical-code folding (emit.c, fold_identical)
//           merges such functions after it generated them; they are counted apart.
//   strict  the rule of the study's step 2: only data constants differ. A data constant is the
//           imm of a MIR_BINI add or subtract, or a MIR_CONST whose slot is read only as a value
//           (an add or subtract operand, a copy, a stored or written value, an argument in the
//           call window, the result). A constant that is a multiplier, a divisor, a comparison
//           operand, a branch condition, an address, an offset, a count or a size is structure.
//   loose   every MIR_CONST and MIR_BINI imm abstracted: an upper bound, not a proposal.
// A group with two or more distinct constant vectors is mergeable; its distinct vectors beyond
// the first are the bodies a shared implementation would not generate. The positions whose value
// varies are the parameters it would need.
//
// Leaf: the study starts with bodies without calls, output, traps, memory, globals or addresses
// (the step-2 subset). Visibility and whether the address is taken are not looked at here.
#include "v2/compiler/mir/mir.h"
#include <string.h>

typedef struct
{
    SymId sym;
    SymId generic;  // the generic it specializes, or 0
    uint8_t helper; // made by the compiler (an output routine)
    uint8_t leaf;
    uint32_t n;
    MirInst *code;     // its own copy (the lowering's region is reused)
    uint8_t *strict;   // per instruction: its imm is a strict data constant
    uint64_t shape[3]; // hashes: exact, strict, loose
    uint64_t strhash;  // its strings' bytes
    uint32_t frame_size, ret_slots, param_slots;
    uint8_t returns;
    uint64_t backend_ns; // what the backend took to generate it (mir_merge_generated)
} MergeFn;

static struct
{
    int on;      // -1: not asked yet
    int verbose; // MODAL_MERGE=2: the largest merge groups by name
    MergeFn *fns;
    size_t n, cap;
    size_t insts;
    size_t bytes; // kept for the comparison
    uint64_t ns;  // spent observing (the report's own time apart)
} mg = {.on = -1};

// Copies go in blocks of their own, one allocation per megabyte, not two per function.
static uint8_t *block;
static size_t block_left;

static void *merge_alloc(size_t size)
{
    size = (size + 7) & ~(size_t)7;
    if (size > block_left)
    {
        size_t cap = size > (1u << 20) ? size : (1u << 20);
        block = malloc(cap);
        block_left = cap;
    }
    void *p = block;
    block += size;
    block_left -= size;
    return p;
}

static int merge_enabled(void)
{
    if (mg.on < 0)
    {
        const char *e = getenv("MODAL_MERGE");
        mg.on = e && e[0] && e[0] != '0';
        mg.verbose = e && e[0] == '2';
    }
    return mg.on;
}

static uint64_t mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0x100000001b3ull;
}

// Is the imm of this instruction a constant the program computes with (as opposed to a label, a
// callee, a slot count, an offset)?
static int imm_is_constant(const MirInst *in)
{
    return in->op == MIR_CONST || in->op == MIR_BINI;
}

// The slots `in` uses in a way that makes a constant in them structure (see the header): marked
// in `used`, which has room for every slot the function names.
static void mark_structural(const MirInst *in, uint8_t *used)
{
    switch (in->op)
    {
    case MIR_BIN:
        if (in->sub != MB_ADD && in->sub != MB_SUB)
        {
            used[in->a] = used[in->b] = 1;
        }
        break;
    case MIR_BINI:
    case MIR_NOT:
    case MIR_JZ:
    case MIR_JNZ:
    case MIR_LOAD:
    case MIR_TRAP:
    case MIR_LOADN:
    case MIR_STORE: // the address; the value (b) is data
        used[in->a] = 1;
        break;
    case MIR_ADDR:
    case MIR_MOVE:
    case MIR_ZERO:
        for (uint64_t k = 0; k < (in->imm ? in->imm : 1); k++)
        {
            used[in->a + k] = 1;
        }
        break;
    default:
        break; // COPY, NEG, NORM, WRITE, GSTORE: the value as a value
    }
}

// The slots after the last one an instruction names (for the table above).
static uint32_t slot_bound(const MirFunc *f)
{
    uint32_t top = f->frame_size + 8;
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        uint64_t m = in->d > in->a ? in->d : in->a;
        m = in->b > m ? in->b : m;
        if (in->op == MIR_ADDR || in->op == MIR_MOVE || in->op == MIR_ZERO)
        {
            m = in->a + in->imm > m ? in->a + in->imm : m;
        }
        top = m + 1 > top ? (uint32_t)(m + 1) : top;
    }
    return top;
}

static int is_leaf_op(uint8_t op)
{
    switch (op)
    {
    case MIR_CONST:
    case MIR_COPY:
    case MIR_BIN:
    case MIR_BINI:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_NORM:
    case MIR_LABEL:
    case MIR_JZ:
    case MIR_JNZ:
    case MIR_JUMP:
    case MIR_RET:
        return 1;
    default:
        return 0;
    }
}

// The time the backend took for the function observed last (registry.c, around function_mir):
// what not generating it would have saved, as an upper bound (the call it would need is not
// counted).
void mir_merge_generated(uint64_t ns)
{
    if (mg.on > 0 && mg.n)
    {
        mg.fns[mg.n - 1].backend_ns = ns;
    }
}

int mir_merge_on(void)
{
    return merge_enabled();
}

void mir_merge_observe(const MirFunc *f)
{
    if (!merge_enabled() || !f->n)
    {
        return;
    }
    uint64_t t = clock_ns();
    if (mg.n == mg.cap)
    {
        mg.cap = mg.cap ? mg.cap * 2 : 256;
        mg.fns = realloc(mg.fns, mg.cap * sizeof(MergeFn));
    }
    MergeFn *r = &mg.fns[mg.n++];
    memset(r, 0, sizeof(*r));
    r->sym = f->sym;
    r->helper = f->label != NULL || !f->sym;
    r->generic = f->sym && !r->helper ? sema_spec_generic(f->sym) : 0;
    r->n = (uint32_t)f->n;
    r->frame_size = f->frame_size;
    r->ret_slots = f->ret_slots;
    r->param_slots = f->param_slots;
    r->returns = f->returns;
    r->code = merge_alloc(f->n * sizeof(MirInst));
    memcpy(r->code, f->code, f->n * sizeof(MirInst));
    r->strict = merge_alloc(f->n);
    memset(r->strict, 0, f->n);
    mg.bytes += f->n * (sizeof(MirInst) + 1) + sizeof(MergeFn);
    mg.insts += f->n;

    uint64_t sh = 1469598103934665603ull;
    for (size_t i = 0; i < f->nstrings; i++)
    {
        sh = mix(sh, f->strings[i].len);
        for (size_t k = 0; k < f->strings[i].len; k++)
        {
            sh = mix(sh, f->strings[i].bytes[k]);
        }
    }
    r->strhash = sh;

    static uint8_t *used;
    static size_t used_cap;
    uint32_t nslots = slot_bound(f);
    if (nslots > used_cap)
    {
        used_cap = nslots * 2;
        used = realloc(used, used_cap);
    }
    memset(used, 0, nslots);
    int leaf = 1;
    for (size_t i = 0; i < f->n; i++)
    {
        leaf &= is_leaf_op(f->code[i].op);
        mark_structural(&f->code[i], used);
    }
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op == MIR_BINI)
        {
            r->strict[i] = in->sub == MB_ADD || in->sub == MB_SUB;
        }
        else if (in->op == MIR_CONST)
        {
            r->strict[i] = !used[in->d];
        }
    }
    r->leaf = (uint8_t)leaf;

    uint64_t base = mix(mix(mix(mix(sh, f->frame_size), f->ret_slots), f->param_slots), f->returns);
    uint64_t h[3]; // one pass for the three groupings: they differ only in the imm they hash
    h[0] = h[1] = h[2] = mix(base, f->n);
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        uint64_t x =
            mix(mix(mix(0, (uint64_t)in->op | (uint64_t)in->sub << 8 | (uint64_t)in->var << 16),
                    (uint64_t)in->d | (uint64_t)in->a << 32),
                in->b);
        h[0] = mix(h[0] ^ x, in->imm);
        h[1] = mix(h[1] ^ x, r->strict[i] ? 0x5eed : in->imm);
        h[2] = mix(h[2] ^ x, imm_is_constant(in) ? 0x5eed : in->imm);
    }
    memcpy(r->shape, h, sizeof(h));
    mg.ns += clock_ns() - t;
}

// The same function in grouping g, compared in full.
static int same_shape(const MergeFn *x, const MergeFn *y, int g)
{
    if (x->shape[g] != y->shape[g] || x->n != y->n || x->strhash != y->strhash ||
        x->frame_size != y->frame_size || x->ret_slots != y->ret_slots ||
        x->param_slots != y->param_slots || x->returns != y->returns)
    {
        return 0;
    }
    for (uint32_t i = 0; i < x->n; i++)
    {
        const MirInst *a = &x->code[i], *b = &y->code[i];
        if (a->op != b->op || a->sub != b->sub || a->var != b->var || a->d != b->d ||
            a->a != b->a || a->b != b->b)
        {
            return 0;
        }
        int abstract = g == 2 ? imm_is_constant(a) : g == 1 ? (x->strict[i] && y->strict[i]) : 0;
        if (g == 1 && x->strict[i] != y->strict[i])
        {
            return 0;
        }
        if (!abstract && a->imm != b->imm)
        {
            return 0;
        }
    }
    return 1;
}

// Do x and y compute with the same constants in the abstracted places of grouping g?
static int same_data(const MergeFn *x, const MergeFn *y, int g)
{
    for (uint32_t i = 0; i < x->n; i++)
    {
        int abstract = g == 2 ? imm_is_constant(&x->code[i]) : g == 1 ? x->strict[i] : 0;
        if (abstract && x->code[i].imm != y->code[i].imm)
        {
            return 0;
        }
    }
    return 1;
}

typedef struct
{
    uint32_t groups, members, variants; // groups of 2+ functions; their functions; distinct vectors
    uint32_t mergeable, merge_members;  // groups with 2+ distinct vectors
    uint64_t saved_bodies, saved_insts; // distinct vectors beyond the first, and their instructions
    uint32_t params_max;                // most varying positions in one merge group
    uint64_t params_sum;
    uint32_t generic, hand, mixed, helper; // merge groups by origin of their members
    uint32_t leaf_mergeable;
    uint64_t leaf_saved;
    uint64_t saved_ns; // the backend's time on the bodies not generated
} MergeStats;

typedef struct
{
    uint32_t first, members, variants, params, n;
} MergeTop;

static void group(int g, MergeStats *s, MergeTop *top, int ntop)
{
    size_t n = mg.n;
    uint32_t *head = malloc(n * sizeof(uint32_t)); // per function: the first of its group
    uint32_t *vrep = malloc(n * sizeof(uint32_t)); // per function: the first with its constants
    size_t nb = 1;
    while (nb < n * 2)
    {
        nb <<= 1;
    }
    uint32_t *bucket = malloc(nb * sizeof(uint32_t));
    for (size_t b = 0; b < nb; b++)
    {
        bucket[b] = UINT32_MAX;
    }
    for (size_t i = 0; i < n; i++)
    {
        size_t b = (size_t)(mg.fns[i].shape[g] ^ (mg.fns[i].shape[g] >> 31)) & (nb - 1);
        for (; bucket[b] != UINT32_MAX; b = (b + 1) & (nb - 1))
        {
            if (same_shape(&mg.fns[bucket[b]], &mg.fns[i], g))
            {
                break;
            }
        }
        if (bucket[b] == UINT32_MAX)
        {
            bucket[b] = (uint32_t)i;
        }
        head[i] = bucket[b];
    }
    // Per group: members, distinct constant vectors (a second table, keyed by the group and a
    // hash of its constants), and a list of its members in order.
    uint32_t *members = calloc(n, sizeof(uint32_t)), *variants = calloc(n, sizeof(uint32_t));
    uint32_t *next = malloc(n * sizeof(uint32_t)), *last = malloc(n * sizeof(uint32_t));
    uint8_t *kinds = calloc(n, 1); // bit 0 generic, 1 hand-written, 2 compiler-made
    for (size_t b = 0; b < nb; b++)
    {
        bucket[b] = UINT32_MAX;
    }
    for (size_t i = 0; i < n; i++)
    {
        uint32_t h = head[i];
        const MergeFn *x = &mg.fns[i];
        next[i] = UINT32_MAX;
        if (members[h]++)
        {
            next[last[h]] = (uint32_t)i;
        }
        last[h] = (uint32_t)i;
        kinds[h] |= x->helper ? 4 : x->generic ? 1 : 2;
        uint64_t dh = mix(h, 7);
        for (uint32_t k = 0; k < x->n; k++)
        {
            int abstract = g == 2 ? imm_is_constant(&x->code[k]) : g == 1 ? x->strict[k] : 0;
            if (abstract)
            {
                dh = mix(dh, x->code[k].imm);
            }
        }
        size_t b = (size_t)(dh ^ (dh >> 31)) & (nb - 1);
        for (; bucket[b] != UINT32_MAX; b = (b + 1) & (nb - 1))
        {
            uint32_t j = bucket[b];
            if (head[j] == h && same_data(&mg.fns[j], x, g))
            {
                break;
            }
        }
        if (bucket[b] == UINT32_MAX)
        {
            bucket[b] = (uint32_t)i;
            variants[h]++;
        }
        vrep[i] = bucket[b];
    }
    for (size_t h = 0; h < n; h++)
    {
        if (head[h] != h || members[h] < 2)
        {
            continue;
        }
        const MergeFn *x = &mg.fns[h];
        s->groups++;
        s->members += members[h];
        s->variants += variants[h];
        for (uint32_t j = h; j != UINT32_MAX;
             j = next[j]) // the bodies beyond the first of their kind
        {
            if (g == 0 ? j != h : vrep[j] == j && j != h)
            {
                s->saved_ns += mg.fns[j].backend_ns;
            }
        }
        if (variants[h] < 2 && g != 0)
        {
            continue;
        }
        if (g == 0)
        {
            continue;
        }
        uint32_t params = 0;
        for (uint32_t k = 0; k < x->n; k++)
        {
            int abstract = g == 2 ? imm_is_constant(&x->code[k]) : x->strict[k];
            if (!abstract)
            {
                continue;
            }
            for (uint32_t j = next[h]; j != UINT32_MAX; j = next[j])
            {
                if (mg.fns[j].code[k].imm != x->code[k].imm)
                {
                    params++;
                    break;
                }
            }
        }
        s->mergeable++;
        s->merge_members += members[h];
        s->saved_bodies += variants[h] - 1;
        s->saved_insts += (uint64_t)(variants[h] - 1) * x->n;
        s->params_sum += params;
        s->params_max = params > s->params_max ? params : s->params_max;
        uint8_t k = kinds[h];
        if (k & 4)
        {
            s->helper++;
        }
        else if (k == 1)
        {
            s->generic++;
        }
        else if (k == 2)
        {
            s->hand++;
        }
        else
        {
            s->mixed++;
        }
        if (x->leaf)
        {
            s->leaf_mergeable++;
            s->leaf_saved += variants[h] - 1;
        }
        for (int t = 0; t < ntop; t++) // the largest, by instructions saved
        {
            uint64_t saved = (uint64_t)(variants[h] - 1) * x->n;
            if (!top[t].members || saved > (uint64_t)(top[t].variants - 1) * top[t].n)
            {
                memmove(&top[t + 1], &top[t], (size_t)(ntop - t - 1) * sizeof(MergeTop));
                top[t] = (MergeTop){(uint32_t)h, members[h], variants[h], params, x->n};
                break;
            }
        }
    }
    free(head);
    free(vrep);
    free(bucket);
    free(members);
    free(variants);
    free(kinds);
    free(next);
    free(last);
}

void mir_merge_report(void)
{
    if (!merge_enabled() || !mg.n)
    {
        return;
    }
    uint64_t t = clock_ns();
    static const char *names[3] = {"exact", "strict", "loose"};
    MergeStats st[3];
    enum
    {
        NTOP = 5
    };
    MergeTop top[3][NTOP];
    memset(st, 0, sizeof(st));
    memset(top, 0, sizeof(top));
    for (int g = 0; g < 3; g++)
    {
        group(g, &st[g], top[g], NTOP);
    }
    uint64_t group_ns = clock_ns() - t;
    uint32_t spec = 0, helpers = 0, leaves = 0;
    uint64_t backend = 0;
    for (size_t i = 0; i < mg.n; i++)
    {
        backend += mg.fns[i].backend_ns;
        spec += mg.fns[i].generic != 0;
        helpers += mg.fns[i].helper;
        leaves += mg.fns[i].leaf;
    }
    FILE *o = stderr;
    fprintf(o,
            "merge: %zu functions (%u specializations, %u made by the compiler, %u leaves), "
            "%zu instructions\n",
            mg.n, spec, helpers, leaves, mg.insts);
    fprintf(o,
            "merge: exact   %u groups of %u functions (%u bodies beyond the first: what "
            "identical-code folding can already drop)\n",
            st[0].groups, st[0].members, st[0].members - st[0].groups);
    fprintf(o,
            "merge: backend %.3f ms generating them all; on bodies beyond the first: exact "
            "%.3f ms, strict %.3f ms, loose %.3f ms\n",
            (double)backend / 1e6, (double)st[0].saved_ns / 1e6, (double)st[1].saved_ns / 1e6,
            (double)st[2].saved_ns / 1e6);
    for (int g = 1; g < 3; g++)
    {
        const MergeStats *s = &st[g];
        fprintf(
            o,
            "merge: %-7s %u mergeable groups of %u functions, %llu bodies and %llu instructions "
            "not generated; parameters %.1f mean, %u max; by origin %u generic, %u hand-written, "
            "%u mixed, %u compiler-made; leaves %u groups, %llu bodies\n",
            names[g], s->mergeable, s->merge_members, (unsigned long long)s->saved_bodies,
            (unsigned long long)s->saved_insts,
            s->mergeable ? (double)s->params_sum / s->mergeable : 0.0, s->params_max, s->generic,
            s->hand, s->mixed, s->helper, s->leaf_mergeable, (unsigned long long)s->leaf_saved);
    }
    fprintf(o, "merge: cost %.3f ms observing, %.3f ms grouping, %zu B kept\n", (double)mg.ns / 1e6,
            (double)group_ns / 1e6, mg.bytes);
    for (int g = 1; mg.verbose && g < 3; g++)
    {
        for (int k = 0; k < NTOP && top[g][k].members; k++)
        {
            const MergeFn *x = &mg.fns[top[g][k].first];
            int len = 0;
            const char *name = x->sym && !x->helper ? symbol_name(x->sym, &len) : "(compiler-made)";
            if (!len)
            {
                len = (int)strlen(name);
            }
            fprintf(o,
                    "merge: %-7s %.*s: %u functions, %u variants, %u parameters, %u instructions\n",
                    names[g], len, name, top[g][k].members, top[g][k].variants, top[g][k].params,
                    top[g][k].n);
        }
    }
}
