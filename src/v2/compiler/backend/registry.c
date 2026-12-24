#include "v2/compiler/backend/backend.h"
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/ast/symbol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// name -> Init. Several names may share one Init (Go maps both "mips" and "mipsle" to
// mips.Init); the Init can read the name it was selected by and adjust what it fills in.
static const struct
{
    const char *name;
    void (*init)(Backend *b);
} backend_inits[] = {
    {"c", backend_c_init},
    {"native", backend_native_init},
    {"arm64", backend_native_init},
    {"x86_64", backend_native_init},
};

#define BACKEND_COUNT (sizeof(backend_inits) / sizeof(backend_inits[0]))

// Backends are initialised on first use and kept: there are only a handful.
static Backend backends[BACKEND_COUNT];

static const Backend *backend_at(size_t i)
{
    if (!backends[i].name)
    {
        backends[i].name = backend_inits[i].name;
        backend_inits[i].init(&backends[i]);
    }
    return &backends[i];
}

const Backend *backend_find(const char *name)
{
    for (size_t i = 0; i < BACKEND_COUNT; i++)
    {
        if (strcmp(backend_inits[i].name, name) == 0)
        {
            return backend_at(i);
        }
    }
    return NULL;
}

const Backend *backend_default(void)
{
    return backend_at(0);
}

void backend_list(FILE *out)
{
    for (size_t i = 0; i < BACKEND_COUNT; i++)
    {
        const Backend *b = backend_at(i);
        fprintf(out, "  %-8s %s%s\n", b->name, b->summary, i == 0 ? "  (default)" : "");
    }
}

// ---- streaming -------------------------------------------------------------------------------

static uint32_t bodies_checked, bodies_back; // (CACHE-03)

static struct
{
    const Backend *backend;
    BackendJob job;
    int begun;
} codegen;

// Functions the backend could not get, and why: reported only if the program calls them.
static CodegenFailure *failures;
static size_t failures_cap;

// ---- generating what the entry reaches
//
// The backend gets a function only once the last one is lowered, and only if the entry reaches it
// through the calls left in the optimized MIR. A call the optimizer inlined or folded is gone from
// the MIR, so the body it called is never generated. Before, every function was generated as soon
// as it was lowered and the backend's shake dropped the unreached code at the end: in bench.sh's
// big, all 54,001 bodies (docs/study-reach.md). The functions keep their order, and emission reads
// only the MIR, so the code generated for each is the same. Held only by the machine-code backend,
// and not with --cache (F2 keeps each function's code as it is generated), MODAL_MERGE (it times
// each body as it is generated) or MODAL_EMIT=eager (generate each function at once, as before).
#define LATER_BLOCK (1u << 20)
// A held function, in one piece: what the backend reads of its MirFunc, then the label of a
// routine the compiler made, the functions it calls (with repeats, for choosing what is reached),
// its strings and their bytes, and its instructions, each as op, sub, var and four LEB128 numbers
// (d, a, b, and imm zigzagged): about 7 bytes against MirInst's 24. In bench.sh's big, 54,001
// functions take 5.3 MB here instead of 15.1 MB as MirFuncs.
typedef struct
{
    uint32_t unit; // its index in cx.units (UINT32_MAX: none)
    uint32_t sym, ncalls, n, nstrings, nlabels, frame_size, ret_slots, param_slots;
    uint8_t returns, has_label;
    uint8_t loops; // has a branch back (a loop: Modal's loops are a function calling itself)
} Held;

static struct
{
    int on;
    Held **fns; // in the order lowered
    size_t n, cap;
    uint8_t *block; // the block being filled (its first word: the previous block)
    size_t used, size;
    MirInst *code; // a held function's instructions, decoded for the backend
    size_t code_cap;
} later;

static void later_oom(void)
{
    fprintf(stderr, "modal: out of memory holding the functions to generate\n");
    exit(1);
}

static void *later_alloc(size_t n, size_t align)
{
    size_t at = (later.used + align - 1) & ~(align - 1);
    if (!later.block || at + n > later.size)
    {
        size_t size = n + 16 > LATER_BLOCK ? n + 16 : LATER_BLOCK;
        uint8_t *b = (uint8_t *)malloc(size);
        if (!b)
        {
            later_oom();
        }
        memcpy(b, &later.block, sizeof(later.block));
        later.block = b;
        later.size = size;
        at = 16;
    }
    later.used = at + n;
    return later.block + at;
}

static uint8_t *leb_put(uint8_t *p, uint64_t v)
{
    while (v >= 0x80)
    {
        *p++ = (uint8_t)(v | 0x80);
        v >>= 7;
    }
    *p++ = (uint8_t)v;
    return p;
}

static const uint8_t *leb_get(const uint8_t *p, uint64_t *v)
{
    uint64_t x = 0;
    for (unsigned shift = 0;; shift += 7)
    {
        uint8_t c = *p++;
        x |= (uint64_t)(c & 0x7f) << shift;
        if (!(c & 0x80))
        {
            break;
        }
    }
    *v = x;
    return p;
}

static void later_free(void);

static size_t up8(size_t n)
{
    return (n + 7) & ~(size_t)7;
}

static int is_call(const MirInst *in)
{
    return in->op == MIR_CALL && in->sub != MIR_CALL_SYS && in->imm;
}

// How many loops each call of f is inside, one byte a call (at most CALL_DEPTH_MAX), written at
// p. Every loop of Modal is a function calling itself, which the lowering turns into a branch back
// to a label at its top: the instructions from that label to the branch are the loop's.
#define CALL_DEPTH_MAX 4
static uint8_t *call_depths(const MirFunc *f, uint8_t *p, uint8_t *loops)
{
    static uint32_t *at;    // per label: where it is
    static int32_t *opened; // per instruction: loops that start there less those that ended
    static size_t at_cap, opened_cap;
    int back = 0;
    if (f->nlabels > at_cap)
    {
        at_cap = f->nlabels * 2;
        free(at);
        at = (uint32_t *)malloc(at_cap * sizeof(uint32_t));
        if (!at)
        {
            later_oom();
        }
    }
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op == MIR_LABEL && in->imm < f->nlabels)
        {
            at[in->imm] = (uint32_t)i;
        }
        else if (MIR_BRANCHES(in) && in->imm < f->nlabels)
        {
            back = 1; // (a label after it: not known yet, checked below)
        }
    }
    if (back)
    {
        back = 0;
        for (size_t i = 0; i < f->nlabels; i++) // (a label never placed is never a target)
        {
            at[i] = at[i] < f->n && f->code[at[i]].op == MIR_LABEL && f->code[at[i]].imm == i
                        ? at[i]
                        : UINT32_MAX;
        }
        for (size_t i = 0; i < f->n; i++)
        {
            const MirInst *in = &f->code[i];
            back |= MIR_BRANCHES(in) && in->imm < f->nlabels && at[in->imm] < i;
        }
    }
    *loops = (uint8_t)back;
    if (!back)
    {
        for (size_t i = 0; i < f->n; i++)
        {
            if (is_call(&f->code[i]))
            {
                *p++ = 0;
            }
        }
        return p;
    }
    if (f->n + 1 > opened_cap)
    {
        opened_cap = (f->n + 1) * 2;
        free(opened);
        opened = (int32_t *)malloc(opened_cap * sizeof(int32_t));
        if (!opened)
        {
            later_oom();
        }
    }
    memset(opened, 0, (f->n + 1) * sizeof(int32_t));
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (MIR_BRANCHES(in) && in->imm < f->nlabels && at[in->imm] < i)
        {
            opened[at[in->imm]]++;
            opened[i + 1]--;
        }
    }
    int32_t depth = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        depth += opened[i];
        if (is_call(&f->code[i]))
        {
            *p++ = (uint8_t)(depth < CALL_DEPTH_MAX ? depth : CALL_DEPTH_MAX);
        }
    }
    return p;
}

// (the MIR lives in the lowering's region until the next function, and a lazy body's tokens,
// which its strings may point into, are released after its check: all copied)
static void later_hold(const MirFunc *f)
{
    if (later.n == later.cap)
    {
        size_t cap = later.cap ? later.cap * 2 : 1024;
        Held **grown = (Held **)realloc(later.fns, cap * sizeof(Held *));
        if (!grown)
        {
            later_oom();
        }
        later.fns = grown;
        later.cap = cap;
    }
    uint32_t ncalls = 0;
    size_t bytes = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        ncalls += (uint32_t)is_call(&f->code[i]);
    }
    for (size_t i = 0; i < f->nstrings; i++)
    {
        bytes += f->strings[i].len;
    }
    size_t at_strings =
        up8(sizeof(Held) + (f->label ? sizeof(char *) : 0) + ncalls * (sizeof(SymId) + 1));
    size_t at_insts = at_strings + f->nstrings * sizeof(MirString) + bytes;
    size_t most = at_insts + f->n * 28; // (3 + 3 * 5 + 10 bytes at most an instruction)
    uint8_t *base = (uint8_t *)later_alloc(most, 8);
    Held *h = (Held *)base;
    *h = (Held){f->u ? f->u->id : UINT32_MAX,
                f->sym,
                ncalls,
                (uint32_t)f->n,
                (uint32_t)f->nstrings,
                f->nlabels,
                f->frame_size,
                f->ret_slots,
                f->param_slots,
                f->returns,
                f->label != NULL,
                0};
    uint8_t *p = base + sizeof(Held);
    if (f->label)
    {
        memcpy(p, &f->label, sizeof(char *));
        p += sizeof(char *);
    }
    for (size_t i = 0; i < f->n; i++)
    {
        if (is_call(&f->code[i]))
        {
            SymId callee = (SymId)f->code[i].imm;
            memcpy(p, &callee, sizeof(callee));
            p += sizeof(callee);
        }
    }
    p = call_depths(f, p, &h->loops); // (one byte a call: the loops it is inside)
    MirString *strings = (MirString *)(void *)(base + at_strings);
    uint8_t *text = (uint8_t *)(strings + f->nstrings);
    for (size_t i = 0; i < f->nstrings; i++)
    {
        strings[i] = f->strings[i];
        if (f->strings[i].len)
        {
            memcpy(text, f->strings[i].bytes, f->strings[i].len);
            strings[i].bytes = text;
            text += f->strings[i].len;
        }
    }
    p = base + at_insts;
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        *p++ = in->op;
        *p++ = in->sub;
        *p++ = in->var;
        p = leb_put(p, in->d);
        p = leb_put(p, in->a);
        p = leb_put(p, in->b);
        p = leb_put(p, in->imm << 1 ^ (uint64_t)((int64_t)in->imm >> 63));
    }
    later.used -= most - (size_t)(p - base); // (what was not used goes back to the block)
    later.fns[later.n++] = h;
}

static const SymId *held_calls(const Held *h, SymId *buf, uint32_t k)
{
    const uint8_t *p = (const uint8_t *)(h + 1) + (h->has_label ? sizeof(char *) : 0);
    memcpy(buf, p + k * sizeof(SymId), sizeof(SymId)); // (not aligned for SymId: copied)
    return buf;
}

// A held function as the MirFunc the backend takes; its instructions in later.code until the next.
static MirFunc later_func(const Held *h)
{
    if (later.code_cap < h->n)
    {
        free(later.code);
        later.code_cap = h->n > 1024 ? h->n : 1024;
        later.code = (MirInst *)malloc(later.code_cap * sizeof(MirInst));
        if (!later.code)
        {
            later_oom();
        }
    }
    const uint8_t *base = (const uint8_t *)h;
    MirFunc f = {0};
    if (h->has_label)
    {
        memcpy(&f.label, base + sizeof(Held), sizeof(char *));
    }
    size_t at_strings = up8(sizeof(Held) + (h->has_label ? sizeof(char *) : 0) +
                            h->ncalls * (sizeof(SymId) + 1));
    MirString *strings = (MirString *)(void *)(base + at_strings);
    size_t bytes = 0;
    for (uint32_t i = 0; i < h->nstrings; i++)
    {
        bytes += strings[i].len;
    }
    const uint8_t *p = base + at_strings + h->nstrings * sizeof(MirString) + bytes;
    for (uint32_t i = 0; i < h->n; i++)
    {
        MirInst *in = &later.code[i];
        uint64_t d, a, b, imm;
        in->op = p[0];
        in->sub = p[1];
        in->var = p[2];
        p = leb_get(leb_get(leb_get(leb_get(p + 3, &d), &a), &b), &imm);
        in->d = (MirSlot)d;
        in->a = (MirSlot)a;
        in->b = (MirSlot)b;
        in->imm = imm >> 1 ^ ((uint64_t)0 - (imm & 1));
    }
    f.u = h->unit == UINT32_MAX ? NULL : &cx.units[h->unit];
    f.sym = h->sym;
    f.code = later.code;
    f.n = f.cap = h->n;
    f.strings = h->nstrings ? strings : NULL;
    f.nstrings = f.strings_cap = h->nstrings;
    f.nlabels = h->nlabels;
    f.frame_size = h->frame_size;
    f.returns = h->returns;
    f.ret_slots = h->ret_slots;
    f.param_slots = h->param_slots;
    return f;
}

typedef struct
{
    uint8_t *reached; // per symbol
    uint32_t *first;  // per symbol: its first held function (UINT32_MAX: none)
    uint32_t *next;   // per held function: the next with the same symbol (clauses)
    uint32_t *stack;  // held functions reached whose calls are not followed yet
    size_t sp, nsym;
} Reach;

static void reach_sym(Reach *r, SymId s)
{
    if (s && s < r->nsym && !r->reached[s])
    {
        r->reached[s] = 1;
        for (uint32_t j = r->first[s]; j != UINT32_MAX; j = r->next[j])
        {
            r->stack[r->sp++] = j;
        }
    }
}

// ---- the order the reached functions are generated in
//
// The backend lays functions out in the order it gets them. Generated in the order lowered (the
// order of the source, roughly), a hot function sits among cold ones and a loop's calls go across
// the whole text: more pages, more cache lines. This orders them by the call graph first, the way
// Propeller and BOLT lay out functions (C3, Ottoni & Maher, CGO 2017; hfsort in HHVM), with the
// counts a profile would give estimated from the code alone:
//
//   1. each call's weight: CALL_LOOP_WEIGHT per loop it is inside (call_depths)
//   2. each function's estimated calls: 1 for a root (main, the entry routine, a function with no
//      symbol), and along the graph in reverse postorder, a caller's calls times the weight of its
//      calls to the function (a call back up the graph, a recursion, adds nothing)
//   3. each function's heat: its calls, and the turns of its loops (CALL_LOOP_WEIGHT if it has any)
//   4. C3: hottest first, each function's cluster goes after the cluster of the caller that calls
//      it most, while both together fit CLUSTER_BYTES (code estimated from its instructions)
//   5. clusters by density (heat a byte), densest first
//
// The same order every run (ties: the order lowered). The program's own profile (MODAL_PROFILE_USE,
// below) gives the calls and the turns measured in place of 2 and 3; the rest stays. MODAL_ORDER=lowered keeps the order lowered; =print shows the order
// (=lowered,print both).
#define CALL_LOOP_WEIGHT 8.0
#define CLUSTER_BYTES 4096u

typedef struct
{
    uint32_t from, to; // positions in the list reached
    double w;
} CallEdge;

static int edge_by_from(const void *x, const void *y)
{
    const CallEdge *a = (const CallEdge *)x, *b = (const CallEdge *)y;
    return a->from != b->from ? (a->from < b->from ? -1 : 1)
                              : (a->to != b->to ? (a->to < b->to ? -1 : 1) : 0);
}

static const double *order_freq; // (for the sorts below)
static const double *order_density;

static int hottest_first(const void *x, const void *y)
{
    uint32_t a = *(const uint32_t *)x, b = *(const uint32_t *)y;
    if (order_freq[a] != order_freq[b])
    {
        return order_freq[a] > order_freq[b] ? -1 : 1;
    }
    return a < b ? -1 : a > b;
}

static int densest_first(const void *x, const void *y)
{
    uint32_t a = *(const uint32_t *)x, b = *(const uint32_t *)y;
    if (order_density[a] != order_density[b])
    {
        return order_density[a] > order_density[b] ? -1 : 1;
    }
    return a < b ? -1 : a > b;
}

static void order_oom_check(const void *p)
{
    if (!p)
    {
        later_oom();
    }
}

// ---- the program's own profile ----------------------------------------------------------------
//
// MODAL_PROFILE_GEN=file: every reached function counts its entries and the turns of its loops (its
// branches back) in two module-level slots of its own, and the program writes the counters to
// `file` when its root returns (Linux targets: two system calls, openat and write). The compiler
// writes `file.keys` beside it, a line a function. MODAL_PROFILE_USE=file: a later compilation reads
// both and orders the functions by what was measured instead of the estimates; a function the
// profile does not know keeps its estimates.
// A key names a function by its file, its name and which of the held functions with that name it
// is (clauses), so an edit elsewhere in the program keeps the other functions' counts.

static const char *prof_name(const Held *h, int *nl)
{
    if (h->sym)
    {
        return symbol_name(h->sym, nl);
    }
    const char *name = "(entry)";
    if (h->has_label)
    {
        memcpy(&name, (const uint8_t *)(h + 1), sizeof(char *));
    }
    *nl = (int)strlen(name);
    return name;
}

// The key of a function: "file:name#k", kept as its parts; the profile is looked up by the key's
// hash (64 bits: two keys of one program meet with odds of about m^2 / 2^65).
typedef struct
{
    const char *file, *name;
    int nl;
    uint32_t ordinal;
} ProfKey;

static uint64_t prof_hash_bytes(uint64_t h, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        h = (h ^ (uint8_t)s[i]) * 1099511628211ull;
    }
    return h;
}

#define PROF_HASH0 1469598103934665603ull

static const char *prof_file; // the file whose keys were hashed last (they come together)
static uint64_t prof_file_hash;

static uint64_t prof_key_hash(const ProfKey *k)
{
    if (k->file != prof_file)
    {
        prof_file = k->file;
        prof_file_hash = prof_hash_bytes(prof_hash_bytes(PROF_HASH0, k->file, strlen(k->file)), ":", 1);
    }
    uint64_t file_hash = prof_file_hash;
    char num[12];
    int nn = (int)sizeof(num);
    uint32_t v = k->ordinal;
    do
    {
        num[--nn] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    num[--nn] = '#';
    uint64_t h = prof_hash_bytes(file_hash, k->name, (size_t)k->nl);
    return prof_hash_bytes(h, num + nn, sizeof(num) - (size_t)nn);
}

// The keys of the functions of list (in the order lowered).
static ProfKey *prof_keys(const uint32_t *list, size_t m, size_t nsym)
{
    ProfKey *keys = (ProfKey *)malloc((m + 1) * sizeof(ProfKey));
    uint32_t *seen = (uint32_t *)calloc(nsym + 1, sizeof(uint32_t));
    order_oom_check(keys);
    order_oom_check(seen);
    for (size_t k = 0; k < m; k++)
    {
        const Held *h = later.fns[list[k]];
        ProfKey *key = &keys[k];
        key->name = prof_name(h, &key->nl);
        key->ordinal = 0;
        if (h->sym && h->sym < nsym)
        {
            key->ordinal = seen[h->sym]++;
        }
        else // (made by the compiler: few, compared by name)
        {
            for (size_t j = 0; j < k; j++)
            {
                const ProfKey *g = &keys[j];
                const Held *gh = later.fns[list[j]];
                key->ordinal += !(gh->sym && gh->sym < nsym) && g->nl == key->nl &&
                                memcmp(g->name, key->name, (size_t)key->nl) == 0;
            }
        }
        key->file = "-";
        if (h->unit != UINT32_MAX)
        {
            const Unit *u = &cx.units[h->unit];
            key->file = u->canon ? u->canon : u->path ? u->path : "-";
        }
    }
    free(seen);
    return keys;
}

static char *prof_read(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
    {
        return NULL;
    }
    size_t cap = 4096, n = 0;
    char *buf = (char *)malloc(cap + 1);
    order_oom_check(buf);
    size_t got;
    while ((got = fread(buf + n, 1, cap - n, fp)) > 0)
    {
        n += got;
        if (n == cap)
        {
            cap *= 2;
            buf = (char *)realloc(buf, cap + 1);
            order_oom_check(buf);
        }
    }
    fclose(fp);
    buf[n] = 0;
    *len = n;
    return buf;
}

// The profile MODAL_PROFILE_USE names, read once (the lowering asks first, for inlining): each
// key's hash, and its entries and turns.
static struct
{
    int read, ok;
    size_t cap;
    uint64_t *slot; // a key's hash (0: none)
    uint64_t *val;  // two a slot: entries, turns
    uint64_t hash;  // of both files (0: no profile): part of the cache's keys
    size_t hot_cap;
    uint64_t *hot;  // the keys measured hot (entries + turns >= MIR_PROFILE_HOT): the lowering asks
                    // of every function, and most are not, so its table stays small
    size_t blk_cap;
    uint64_t *blk_slot; // a function's block counts, by its key's hash mixed with PROF_BLOCKS
    uint64_t *blk_at;   // two a slot: where its counts start (in counts), how many
    uint64_t *counts;   // the counts file, kept for the block counts
} prof_tab;

#define PROF_BLOCKS 0xB10C5B10C5B10C5Bull

static void prof_open(void)
{
    if (prof_tab.read)
    {
        return;
    }
    prof_tab.read = 1;
    const char *path = getenv("MODAL_PROFILE_USE");
    if (!path || !*path)
    {
        return;
    }
    size_t klen = strlen(path) + 6, tlen = 0, clen = 0;
    char *kpath = (char *)malloc(klen);
    order_oom_check(kpath);
    snprintf(kpath, klen, "%s.keys", path);
    char *text = prof_read(kpath, &tlen);
    char *counts = prof_read(path, &clen);
    free(kpath);
    size_t lines = 0, want = 0, groups = 0; // a function's line: two counts; a "~n " line: n
    for (size_t i = 0; text && i < tlen; i++)
    {
        if (text[i] == '\n')
        {
            lines++;
            want += 16;
        }
        else if (text[i] == '~' && (i == 0 || text[i - 1] == '\n'))
        {
            uint64_t n = strtoull(text + i + 1, NULL, 10);
            want += n * 8 - 16;
            groups++;
        }
    }
    if (!text || !counts || clen != want)
    {
        fprintf(stderr, "modal: the profile %s cannot be used (no file, or its keys and counts "
                        "differ); the functions keep their estimates\n", path);
        free(text);
        free(counts);
        return;
    }
    size_t cap = 16;
    while (cap < lines * 2)
    {
        cap *= 2;
    }
    prof_tab.slot = (uint64_t *)calloc(cap, sizeof(uint64_t));
    prof_tab.val = (uint64_t *)malloc(cap * 2 * sizeof(uint64_t));
    order_oom_check(prof_tab.slot);
    order_oom_check(prof_tab.val);
    prof_tab.cap = cap;
    prof_tab.blk_cap = 16;
    while (prof_tab.blk_cap < groups * 2)
    {
        prof_tab.blk_cap *= 2;
    }
    prof_tab.blk_slot = (uint64_t *)calloc(prof_tab.blk_cap, sizeof(uint64_t));
    prof_tab.blk_at = (uint64_t *)malloc(prof_tab.blk_cap * 2 * sizeof(uint64_t));
    order_oom_check(prof_tab.blk_slot);
    order_oom_check(prof_tab.blk_at);
    const char *line = text;
    size_t off = 0; // in counts, bytes
    for (size_t i = 0; i < lines; i++)
    {
        const char *end = strchr(line, '\n');
        if (line[0] == '~') // "~n key": the function's n block counts
        {
            char *rest;
            uint64_t n = strtoull(line + 1, &rest, 10);
            rest += *rest == ' ';
            uint64_t hash = prof_hash_bytes(PROF_HASH0, rest, (size_t)(end - rest)) ^ PROF_BLOCKS;
            hash += !hash;
            size_t at = hash & (prof_tab.blk_cap - 1);
            while (prof_tab.blk_slot[at] && prof_tab.blk_slot[at] != hash)
            {
                at = (at + 1) & (prof_tab.blk_cap - 1);
            }
            prof_tab.blk_slot[at] = hash;
            prof_tab.blk_at[2 * at] = off / 8;
            prof_tab.blk_at[2 * at + 1] = n;
            off += n * 8;
            line = end + 1;
            continue;
        }
        uint64_t hash = prof_hash_bytes(PROF_HASH0, line, (size_t)(end - line));
        hash += !hash;
        size_t at = hash & (cap - 1);
        while (prof_tab.slot[at] && prof_tab.slot[at] != hash)
        {
            at = (at + 1) & (cap - 1);
        }
        prof_tab.slot[at] = hash;
        memcpy(&prof_tab.val[2 * at], counts + off, 16);
        off += 16;
        line = end + 1;
    }
    prof_tab.hash = prof_hash_bytes(prof_hash_bytes(PROF_HASH0, text, tlen), counts, clen);
    size_t nhot = 0;
    for (size_t at = 0; at < cap; at++)
    {
        nhot += prof_tab.slot[at] && prof_tab.val[2 * at] + prof_tab.val[2 * at + 1] >= MIR_PROFILE_HOT;
    }
    prof_tab.hot_cap = 16;
    while (prof_tab.hot_cap < nhot * 2)
    {
        prof_tab.hot_cap *= 2;
    }
    prof_tab.hot = (uint64_t *)calloc(prof_tab.hot_cap, sizeof(uint64_t));
    order_oom_check(prof_tab.hot);
    for (size_t at = 0; at < cap; at++)
    {
        if (prof_tab.slot[at] && prof_tab.val[2 * at] + prof_tab.val[2 * at + 1] >= MIR_PROFILE_HOT)
        {
            size_t h = prof_tab.slot[at] & (prof_tab.hot_cap - 1);
            while (prof_tab.hot[h])
            {
                h = (h + 1) & (prof_tab.hot_cap - 1);
            }
            prof_tab.hot[h] = prof_tab.slot[at];
        }
    }
    const char *inl = getenv("MODAL_PROFILE_INLINE"); // what lower.c's profile_hot reads
    prof_tab.hash ^= inl && inl[0] == '0' ? 0x9E3779B97F4A7C15ull : 0;
    const char *blk = getenv("MODAL_PROFILE_BLOCKS");
    prof_tab.hash ^= blk && blk[0] == '0' ? 0xC2B2AE3D27D4EB4Full : 0;
    prof_tab.hash += !prof_tab.hash;
    prof_tab.ok = 1;
    prof_tab.counts = (uint64_t *)malloc(clen + 8);
    order_oom_check(prof_tab.counts);
    memcpy(prof_tab.counts, counts, clen);
    free(text);
    free(counts);
}

// The block counts measured for a function (mir_layout_marks), or NULL; *n: how many.
static const uint64_t *prof_blocks(const ProfKey *key, size_t *n)
{
    prof_open();
    const char *blk = getenv("MODAL_PROFILE_BLOCKS");
    if (!prof_tab.ok || !prof_tab.blk_slot || (blk && blk[0] == '0'))
    {
        return NULL;
    }
    uint64_t hash = prof_key_hash(key) ^ PROF_BLOCKS;
    hash += !hash;
    size_t at = hash & (prof_tab.blk_cap - 1);
    while (prof_tab.blk_slot[at] && prof_tab.blk_slot[at] != hash)
    {
        at = (at + 1) & (prof_tab.blk_cap - 1);
    }
    if (!prof_tab.blk_slot[at])
    {
        return NULL;
    }
    *n = (size_t)prof_tab.blk_at[2 * at + 1];
    return prof_tab.counts + prof_tab.blk_at[2 * at];
}

static int prof_find(const ProfKey *key, uint64_t *entries, uint64_t *turns)
{
    prof_open();
    if (!prof_tab.ok)
    {
        return 0;
    }
    uint64_t hash = prof_key_hash(key);
    hash += !hash;
    size_t at = hash & (prof_tab.cap - 1);
    while (prof_tab.slot[at] && prof_tab.slot[at] != hash)
    {
        at = (at + 1) & (prof_tab.cap - 1);
    }
    if (!prof_tab.slot[at])
    {
        return 0;
    }
    *entries = prof_tab.val[2 * at];
    *turns = prof_tab.val[2 * at + 1];
    return 1;
}

int mir_profile_hot(const Unit *u, SymId fn, int with_turns)
{
    prof_open();
    if (!prof_tab.ok || !fn)
    {
        return 0;
    }
    ProfKey key = {u ? (u->canon ? u->canon : u->path ? u->path : "-") : "-", NULL, 0, 0};
    key.name = symbol_name(fn, &key.nl);
    uint64_t hash = prof_key_hash(&key);
    hash += !hash;
    size_t h = hash & (prof_tab.hot_cap - 1);
    while (prof_tab.hot[h] && prof_tab.hot[h] != hash)
    {
        h = (h + 1) & (prof_tab.hot_cap - 1);
    }
    uint64_t entries = 0, turns = 0;
    return prof_tab.hot[h] && prof_find(&key, &entries, &turns) &&
           (with_turns ? entries + turns : entries) >= MIR_PROFILE_HOT;
}

uint64_t mir_profile_hash(void)
{
    prof_open();
    return prof_tab.hash;
}

// The entries and turns measured for each key, two numbers a key (-1: not in the profile), or NULL
// if there is no profile.
static double *prof_load(const ProfKey *keys, size_t m)
{
    prof_open();
    if (!prof_tab.ok)
    {
        return NULL;
    }
    double *measured = (double *)malloc((2 * m + 1) * sizeof(double));
    order_oom_check(measured);
    size_t known = 0;
    for (size_t k = 0; k < m; k++)
    {
        uint64_t c[2];
        measured[2 * k] = measured[2 * k + 1] = -1;
        if (prof_find(&keys[k], &c[0], &c[1]))
        {
            measured[2 * k] = (double)c[0];
            measured[2 * k + 1] = (double)c[1];
            known++;
        }
    }
    if (getenv("MODAL_PROFILE_PRINT"))
    {
        fprintf(stderr, "profile %zu of %zu functions measured\n", known, m);
    }
    return measured;
}

// Writes the keys of the m functions counted to `path`.keys, then a "~n key" line for each with n
// block counts (nblocks, or NULL). 0: it could not.
static int prof_write_keys(const char *path, const ProfKey *keys, size_t m, const uint32_t *nblocks)
{
    size_t klen = strlen(path) + 6;
    char *kpath = (char *)malloc(klen);
    order_oom_check(kpath);
    snprintf(kpath, klen, "%s.keys", path);
    FILE *fp = fopen(kpath, "wb");
    free(kpath);
    if (!fp)
    {
        return 0;
    }
    for (size_t k = 0; k < m; k++)
    {
        fprintf(fp, "%s:%.*s#%u\n", keys[k].file, keys[k].nl, keys[k].name, keys[k].ordinal);
    }
    for (size_t k = 0; nblocks && k < m; k++)
    {
        if (nblocks[k])
        {
            fprintf(fp, "~%u %s:%.*s#%u\n", nblocks[k], keys[k].file, keys[k].nl, keys[k].name,
                    keys[k].ordinal);
        }
    }
    return fclose(fp) == 0;
}

// The instrumented copy of a function: one slot more in its frame for the counting (its window moves
// up one), its first counter goes up at its entry and its second at each branch back; the root
// also zeroes the counters first (the value stack is not zeroed) and writes them out before it
// returns.
static struct
{
    MirInst *code;
    size_t cap;
    MirString *strings;
    size_t strings_cap;
} prof_buf;

static MirInst *prof_inst(MirFunc *g, uint8_t op, uint8_t sub, uint8_t var, MirSlot d, MirSlot a,
                          uint64_t imm)
{
    if (g->n == prof_buf.cap)
    {
        prof_buf.cap = prof_buf.cap ? prof_buf.cap * 2 : 1024;
        prof_buf.code = (MirInst *)realloc(prof_buf.code, prof_buf.cap * sizeof(MirInst));
        order_oom_check(prof_buf.code);
        g->code = prof_buf.code;
    }
    MirInst *in = &g->code[g->n++];
    *in = (MirInst){op, sub, var, d, a, 0, imm};
    return in;
}

typedef struct
{
    uint32_t base, n; // the counters: two a function
    const char *path; // absolute, with its NUL
    int x86;
} ProfGen;

static void prof_dump(MirFunc *g, const ProfGen *p, uint32_t path_str)
{
    MirSlot w = g->frame_size; // the call window: the system call's number and arguments
    prof_inst(g, MIR_CONST, 0, MV_U64, w, 0, p->x86 ? 257 : 56); // openat
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 1, 0, (uint64_t)(int64_t)-100); // AT_FDCWD
    prof_inst(g, MIR_STR, MIR_STR_BYTES, 0, w + 2, 0, path_str);
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 3, 0, 0x241); // O_WRONLY | O_CREAT | O_TRUNC
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 4, 0, 0644);
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 5, 0, 0);
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 6, 0, 0);
    prof_inst(g, MIR_CALL, MIR_CALL_SYS, 0, 0, 0, 0);
    prof_inst(g, MIR_COPY, 0, 0, w + 1, w, 0); // the file
    prof_inst(g, MIR_CONST, 0, MV_U64, w, 0, p->x86 ? 1 : 64); // write
    prof_inst(g, MIR_GADDR, 0, 0, w + 2, 0, p->base);
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 3, 0, (uint64_t)p->n * 8);
    prof_inst(g, MIR_CONST, 0, MV_U64, w + 4, 0, 0);
    prof_inst(g, MIR_CALL, MIR_CALL_SYS, 0, 0, 0, 0);
}

static void prof_count(MirFunc *g, MirSlot t, uint32_t counter)
{
    prof_inst(g, MIR_GLOAD, 0, 0, t, 0, counter);
    prof_inst(g, MIR_BINI, MB_ADD, MV_U64, t, t, 1);
    prof_inst(g, MIR_GSTORE, 0, 0, 0, t, counter);
}

// mark (or NULL): where the block counters go (mir_layout_marks), from counter bbase on.
// Whether the branch at i goes back into a loop: from its label the code comes to i again (a
// rotated loop tests at its end; a jump back to a block that only returns is no turn).
static int prof_cycles(const MirFunc *f, const uint32_t *at, size_t i)
{
    static uint8_t *seen;
    static size_t seen_cap;
    static uint32_t *work;
    if (f->n > seen_cap)
    {
        seen_cap = f->n * 2;
        free(seen);
        free(work);
        seen = (uint8_t *)malloc(seen_cap);
        work = (uint32_t *)malloc(seen_cap * sizeof(uint32_t));
        order_oom_check(seen);
        order_oom_check(work);
    }
    memset(seen, 0, f->n);
    size_t nw = 0;
    work[nw++] = at[f->code[i].imm];
    while (nw)
    {
        for (size_t q = work[--nw]; q < f->n && !seen[q]; q++)
        {
            seen[q] = 1;
            if (q == i)
            {
                return 1;
            }
            const MirInst *in = &f->code[q];
            if (MIR_BRANCHES(in) && in->imm < f->nlabels && at[in->imm] < f->n && !seen[at[in->imm]])
            {
                work[nw++] = at[in->imm];
            }
            if (MIR_ENDS(in) || MIR_NO_FALLTHROUGH(in))
            {
                break;
            }
        }
    }
    return 0;
}

static MirFunc prof_instrument(const MirFunc *f, const ProfGen *p, uint32_t k, int root, int first,
                               const uint8_t *mark, uint32_t bbase)
{
    static uint32_t *at; // per label: where it is
    static size_t at_cap;
    if (f->nlabels > at_cap)
    {
        at_cap = f->nlabels * 2;
        free(at);
        at = (uint32_t *)malloc(at_cap * sizeof(uint32_t));
        order_oom_check(at);
    }
    for (size_t i = 0; i < f->nlabels; i++)
    {
        at[i] = UINT32_MAX;
    }
    for (size_t i = 0; i < f->n; i++)
    {
        if (f->code[i].op == MIR_LABEL && f->code[i].imm < f->nlabels)
        {
            at[f->code[i].imm] = (uint32_t)i;
        }
    }
    MirFunc g = *f;
    g.code = prof_buf.code;
    g.n = 0;
    g.frame_size = f->frame_size + 1;
    MirSlot t = f->frame_size; // (the slot added: only the counting uses it)
    uint32_t entries = p->base + 2 * k, turns = entries + 1;
    if (root && first)
    {
        prof_inst(&g, MIR_CONST, 0, MV_U64, t, 0, 0);
        for (uint32_t i = 0; i < p->n; i++)
        {
            prof_inst(&g, MIR_GSTORE, 0, 0, 0, t, p->base + i);
        }
    }
    prof_count(&g, t, entries);
    uint32_t path_str = 0;
    if (root)
    {
        if (prof_buf.strings_cap < f->nstrings + 1)
        {
            prof_buf.strings_cap = f->nstrings + 16;
            prof_buf.strings = (MirString *)realloc(prof_buf.strings, prof_buf.strings_cap * sizeof(MirString));
            order_oom_check(prof_buf.strings);
        }
        if (f->nstrings)
        {
            memcpy(prof_buf.strings, f->strings, f->nstrings * sizeof(MirString));
        }
        path_str = (uint32_t)f->nstrings;
        prof_buf.strings[path_str] = (MirString){(const uint8_t *)p->path, strlen(p->path) + 1, 0};
        g.strings = prof_buf.strings;
        g.nstrings = g.strings_cap = f->nstrings + 1;
    }
    uint32_t nblock = 0, block = 0, fall = 0;
    for (size_t i = 0; mark && i < f->n; i++)
    {
        nblock += (mark[i] & MIR_BLOCK_STARTS) != 0;
    }
    for (size_t i = 0; i < f->n; i++)
    {
        MirInst in = f->code[i];
        mir_reframe(&in, f->frame_size, g.frame_size);
        if (mark && (mark[i] & MIR_BLOCK_STARTS))
        {
            if (in.op == MIR_LABEL)
            {
                MirInst *lab = prof_inst(&g, 0, 0, 0, 0, 0, 0);
                *lab = in;
                prof_count(&g, t, bbase + block++);
                continue;
            }
            prof_count(&g, t, bbase + block++);
        }
        int turn = MIR_BRANCHES(&in) && in.imm < f->nlabels && at[in.imm] < i && prof_cycles(f, at, i);
        if (turn)
        {
            prof_count(&g, t, turns); // a turn of a loop: its jump back, or its test at the end
        }
        if (mark && (mark[i] & MIR_BLOCK_FALLS))
        {
            MirInst *br = prof_inst(&g, 0, 0, 0, 0, 0, 0);
            *br = in;
            prof_count(&g, t, bbase + nblock + fall++);
            continue;
        }
        if (root && MIR_IS_TAIL(&in)) // a call, then its result to this frame's, then the dump
        {
            prof_inst(&g, MIR_CALL, 0, 0, 0, 0, in.imm);
            for (uint32_t j = 0; j < f->ret_slots; j++)
            {
                prof_inst(&g, MIR_COPY, 0, 0, j, g.frame_size + j, 0);
            }
            prof_dump(&g, p, path_str);
            prof_inst(&g, MIR_RET, 0, 0, 0, 0, 0);
            continue;
        }
        if (root && in.op == MIR_RET)
        {
            prof_dump(&g, p, path_str);
        }
        MirInst *out = prof_inst(&g, 0, 0, 0, 0, 0, 0);
        *out = in;
    }
    g.cap = g.n;
    return g;
}

// list: the m held functions reached (their indices in later.fns), in the order lowered; on return,
// in the order to generate them. measured: the entries the profile has for each (-1: none), or
// NULL.
static void call_order(const Reach *r, uint32_t *list, size_t m, const double *measured)
{
    if (m < 3)
    {
        return;
    }
    size_t n = later.n;
    uint32_t *pos = (uint32_t *)malloc(n * sizeof(uint32_t)); // held index -> position, or none
    order_oom_check(pos);
    memset(pos, 0xff, n * sizeof(uint32_t));
    for (size_t k = 0; k < m; k++)
    {
        pos[list[k]] = (uint32_t)k;
    }
    // 1. the calls, one edge per caller and callee (a symbol's clauses: an edge to each)
    size_t ne = 0, ecap = m + 16;
    CallEdge *e = (CallEdge *)malloc(ecap * sizeof(CallEdge));
    order_oom_check(e);
    for (size_t k = 0; k < m; k++)
    {
        const Held *h = later.fns[list[k]];
        const uint8_t *depth = (const uint8_t *)(h + 1) + (h->has_label ? sizeof(char *) : 0) +
                               h->ncalls * sizeof(SymId);
        for (uint32_t c = 0; c < h->ncalls; c++)
        {
            SymId callee;
            held_calls(h, &callee, c);
            if (!callee || callee >= r->nsym)
            {
                continue;
            }
            double w = 1;
            for (uint8_t d = 0; d < depth[c]; d++)
            {
                w *= CALL_LOOP_WEIGHT;
            }
            for (uint32_t j = r->first[callee]; j != UINT32_MAX; j = r->next[j])
            {
                if (pos[j] == UINT32_MAX || pos[j] == k)
                {
                    continue; // (not reached; a function calling itself: a loop, not a placement)
                }
                if (ne == ecap)
                {
                    ecap *= 2;
                    e = (CallEdge *)realloc(e, ecap * sizeof(CallEdge));
                    order_oom_check(e);
                }
                e[ne++] = (CallEdge){(uint32_t)k, pos[j], w};
            }
        }
    }
    qsort(e, ne, sizeof(CallEdge), edge_by_from);
    size_t u = 0; // the same caller and callee once, their weights added
    for (size_t i = 0; i < ne; i++)
    {
        if (u && e[u - 1].from == e[i].from && e[u - 1].to == e[i].to)
        {
            e[u - 1].w += e[i].w;
        }
        else
        {
            e[u++] = e[i];
        }
    }
    ne = u;
    uint32_t *out = (uint32_t *)calloc(m + 1, sizeof(uint32_t)); // edges by caller: e[out[k]..]
    uint32_t *in = (uint32_t *)calloc(m + 1, sizeof(uint32_t));  // by callee: ein[in[k]..]
    uint32_t *ein = (uint32_t *)malloc((ne + 1) * sizeof(uint32_t));
    order_oom_check(out);
    order_oom_check(in);
    order_oom_check(ein);
    for (size_t i = 0; i < ne; i++)
    {
        out[e[i].from + 1]++;
        in[e[i].to + 1]++;
    }
    for (size_t k = 0; k < m; k++)
    {
        out[k + 1] += out[k];
        in[k + 1] += in[k];
    }
    uint32_t *fill = (uint32_t *)malloc((m + 1) * sizeof(uint32_t));
    order_oom_check(fill);
    memcpy(fill, in, (m + 1) * sizeof(uint32_t));
    for (size_t i = 0; i < ne; i++)
    {
        ein[fill[e[i].to]++] = (uint32_t)i;
    }
    // 2. estimated calls, along a reverse postorder from the roots
    uint8_t *seen = (uint8_t *)calloc(m, 1);
    uint32_t *post = (uint32_t *)malloc(m * sizeof(uint32_t));
    uint32_t *stack = (uint32_t *)malloc(m * sizeof(uint32_t));
    uint32_t *edge_at = (uint32_t *)malloc(m * sizeof(uint32_t));
    double *freq = (double *)calloc(m, sizeof(double));
    order_oom_check(seen);
    order_oom_check(post);
    order_oom_check(stack);
    order_oom_check(edge_at);
    order_oom_check(freq);
    SymId roots[2] = {scope_find(codegen.job.entry->scope, "main", 4), mir_entry_routine()};
    size_t npost = 0;
    for (size_t pass = 0; pass < 3; pass++) // main, the entry routine, then whatever is left
    {
        for (size_t k0 = 0; k0 < m; k0++)
        {
            const Held *h = later.fns[list[k0]];
            int root = pass < 2 ? h->sym && h->sym == roots[pass]
                                : !seen[k0]; // (no symbol, or reached only from another root)
            if (!root || seen[k0])
            {
                continue;
            }
            freq[k0] = 1;
            size_t sp = 0;
            seen[k0] = 1;
            stack[sp] = (uint32_t)k0;
            edge_at[sp++] = out[k0];
            while (sp)
            {
                uint32_t k = stack[sp - 1];
                if (edge_at[sp - 1] < out[k + 1])
                {
                    uint32_t to = e[edge_at[sp - 1]++].to;
                    if (!seen[to])
                    {
                        seen[to] = 1;
                        stack[sp] = to;
                        edge_at[sp++] = out[to];
                    }
                    continue;
                }
                post[npost++] = k;
                sp--;
            }
        }
    }
    uint32_t *rpo = edge_at; // (reused) position in the reverse postorder
    for (size_t i = 0; i < npost; i++)
    {
        rpo[post[npost - 1 - i]] = (uint32_t)i;
    }
    for (size_t i = npost; i-- > 0;)
    {
        uint32_t k = post[i];
        for (uint32_t x = out[k]; x < out[k + 1]; x++)
        {
            if (rpo[e[x].to] > rpo[k]) // (a call back up: a recursion, adds nothing)
            {
                double f = freq[e[x].to] + freq[k] * e[x].w;
                freq[e[x].to] = f < 1e300 ? f : 1e300;
            }
        }
    }
    // and its heat: its entries, and the turns of its loops (each loop: CALL_LOOP_WEIGHT turns)
    double *heat = (double *)malloc(m * sizeof(double));
    order_oom_check(heat);
    for (size_t k = 0; k < m; k++)
    {
        heat[k] = later.fns[list[k]]->loops ? freq[k] * CALL_LOOP_WEIGHT : freq[k];
    }
    for (size_t k = 0; measured && k < m; k++) // (what the profile measured, over the estimates)
    {
        if (measured[2 * k] >= 0)
        {
            freq[k] = measured[2 * k];
            heat[k] = measured[2 * k] + measured[2 * k + 1];
        }
    }
    // 3. C3: clusters, hottest first, each after its caller's
    uint32_t *cl = post; // (reused) each function's cluster
    uint32_t *head = (uint32_t *)malloc(m * sizeof(uint32_t));
    uint32_t *tail = (uint32_t *)malloc(m * sizeof(uint32_t));
    uint32_t *next = (uint32_t *)malloc(m * sizeof(uint32_t));
    uint32_t *bytes = (uint32_t *)malloc(m * sizeof(uint32_t));
    double *cfreq = (double *)malloc(m * sizeof(double));
    order_oom_check(head);
    order_oom_check(tail);
    order_oom_check(next);
    order_oom_check(bytes);
    order_oom_check(cfreq);
    for (size_t k = 0; k < m; k++)
    {
        const Held *h = later.fns[list[k]];
        uint64_t b = 16 + 8 * (uint64_t)h->n; // (about what the native backend makes of it)
        cl[k] = head[k] = tail[k] = (uint32_t)k;
        next[k] = UINT32_MAX;
        bytes[k] = b < CLUSTER_BYTES ? (uint32_t)b : CLUSTER_BYTES;
        cfreq[k] = heat[k];
        stack[k] = (uint32_t)k;
    }
    order_freq = heat;
    qsort(stack, m, sizeof(uint32_t), hottest_first);
    for (size_t i = 0; i < m; i++)
    {
        uint32_t k = stack[i];
        uint32_t best = UINT32_MAX;
        double most = 0;
        for (uint32_t x = in[k]; x < in[k + 1]; x++)
        {
            const CallEdge *c = &e[ein[x]];
            double calls = c->w > 1 ? heat[c->from] * (c->w / CALL_LOOP_WEIGHT) // (in a loop)
                                    : freq[c->from];
            if (calls > most || (calls == most && best != UINT32_MAX && c->from < best))
            {
                most = calls;
                best = c->from;
            }
        }
        if (best == UINT32_MAX)
        {
            continue;
        }
        uint32_t a = cl[best], b = cl[k];
        if (a == b || bytes[a] + bytes[b] > CLUSTER_BYTES)
        {
            continue;
        }
        for (uint32_t j = head[b]; j != UINT32_MAX; j = next[j])
        {
            cl[j] = a;
        }
        next[tail[a]] = head[b];
        tail[a] = tail[b];
        bytes[a] += bytes[b];
        cfreq[a] += cfreq[b];
        head[b] = UINT32_MAX;
    }
    // 4. clusters, densest first
    size_t nc = 0;
    double *density = freq; // (reused: freq is not read again)
    for (size_t k = 0; k < m; k++)
    {
        if (head[k] != UINT32_MAX)
        {
            density[k] = cfreq[k] / bytes[k];
            stack[nc++] = (uint32_t)k;
        }
    }
    order_density = density;
    qsort(stack, nc, sizeof(uint32_t), densest_first);
    uint32_t *was = fill; // (reused) the list as lowered
    memcpy(was, list, m * sizeof(uint32_t));
    size_t at = 0;
    for (size_t i = 0; i < nc; i++)
    {
        for (uint32_t j = head[stack[i]]; j != UINT32_MAX; j = next[j])
        {
            list[at++] = was[j];
        }
    }
    free(pos);
    free(e);
    free(out);
    free(in);
    free(ein);
    free(fill);
    free(seen);
    free(post);
    free(stack);
    free(edge_at);
    free(freq);
    free(heat);
    free(head);
    free(tail);
    free(next);
    free(bytes);
    free(cfreq);
}

static void later_emit(void)
{
    size_t n = later.n;
    Reach r = {0};
    r.nsym = cx.syms.cap;
    r.reached = (uint8_t *)calloc(r.nsym + 1, 1);
    r.first = (uint32_t *)malloc((r.nsym + 1) * sizeof(uint32_t));
    r.next = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
    r.stack = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
    if (!r.reached || !r.first || !r.next || !r.stack)
    {
        later_oom();
    }
    memset(r.first, 0xff, r.nsym * sizeof(uint32_t));
    for (size_t i = 0; i < n; i++)
    {
        SymId s = later.fns[i]->sym;
        if (!s || s >= r.nsym)
        {
            r.stack[r.sp++] = (uint32_t)i; // (no symbol: generated, and so is what it calls)
            continue;
        }
        r.next[i] = r.first[s];
        r.first[s] = (uint32_t)i;
    }
    reach_sym(&r, scope_find(codegen.job.entry->scope, "main", 4));
    reach_sym(&r, mir_entry_routine());
    while (r.sp)
    {
        const Held *h = later.fns[r.stack[--r.sp]];
        SymId callee;
        for (uint32_t k = 0; k < h->ncalls; k++)
        {
            reach_sym(&r, *held_calls(h, &callee, k));
        }
    }
    uint32_t *list = (uint32_t *)malloc((n + 1) * sizeof(uint32_t)); // reached, in order lowered
    if (!list)
    {
        later_oom();
    }
    size_t m = 0;
    for (size_t i = 0; i < n; i++)
    {
        SymId s = later.fns[i]->sym;
        if (!s || s >= r.nsym || r.reached[s])
        {
            list[m++] = (uint32_t)i;
        }
    }
    const char *how = getenv("MODAL_ORDER");
    const char *gen = getenv("MODAL_PROFILE_GEN"), *use = getenv("MODAL_PROFILE_USE");
    gen = gen && *gen ? gen : NULL;
    use = use && *use ? use : NULL;
    ProfKey *keys = gen || use ? prof_keys(list, m, r.nsym) : NULL;
    double *measured = use ? prof_load(keys, m) : NULL;
    uint32_t *korig = NULL; // per held function: its key (keys are in the order lowered)
    if (keys)
    {
        korig = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
        order_oom_check(korig);
        for (size_t k = 0; k < m; k++)
        {
            korig[list[k]] = (uint32_t)k;
        }
    }
    ProfGen pg = {0};
    uint32_t *counter = NULL; // per held function: its counter (UINT32_MAX: none)
    uint32_t *nblocks = NULL, *bbase = NULL; // per function: its block counters, and the first
    uint8_t *mark = NULL;
    char *gen_path = NULL;
    SymId root = mir_entry_routine() ? mir_entry_routine() : scope_find(codegen.job.entry->scope, "main", 4);
    if (gen && target_get()->os != TOS_LINUX)
    {
        fprintf(stderr, "modal: MODAL_PROFILE_GEN needs a Linux target; the program is not "
                        "instrumented\n");
    }
    else if (gen)
    {
        char cwd[4096];
        size_t len = strlen(gen) + (gen[0] == '/' ? 1 : sizeof(cwd) + 2);
        gen_path = (char *)malloc(len);
        order_oom_check(gen_path);
        if (gen[0] == '/' || !getcwd(cwd, sizeof(cwd)))
        {
            snprintf(gen_path, len, "%s", gen);
        }
        else
        {
            snprintf(gen_path, len, "%s/%s", cwd, gen);
        }
        nblocks = (uint32_t *)calloc(m + 1, sizeof(uint32_t));
        bbase = (uint32_t *)calloc(n + 1, sizeof(uint32_t));
        order_oom_check(nblocks);
        order_oom_check(bbase);
        uint32_t total = 2 * (uint32_t)m;
        for (size_t k = 0; k < m; k++)
        {
            MirFunc f = later_func(later.fns[list[k]]);
            mark = (uint8_t *)realloc(mark, f.n + 1);
            order_oom_check(mark);
            long c = mir_layout_marks(&f, mark);
            nblocks[k] = c > 1 ? (uint32_t)c : 0; // (one block: nothing to order)
            bbase[list[k]] = total;
            total += nblocks[k];
        }
        if (!prof_write_keys(gen_path, keys, m, nblocks))
        {
            fprintf(stderr, "modal: cannot write %s.keys; the program is not instrumented\n", gen_path);
        }
        else
        {
            counter = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
            order_oom_check(counter);
            memset(counter, 0xff, (n + 1) * sizeof(uint32_t));
            for (size_t k = 0; k < m; k++)
            {
                counter[list[k]] = (uint32_t)k;
            }
            uint32_t first = mir_global_reserve(total);
            for (size_t k = 0; k < m; k++)
            {
                bbase[list[k]] += first;
            }
            pg = (ProfGen){first, total, gen_path, target_get()->cpu == TCPU_X86_64};
        }
    }
    if (!(how && strstr(how, "lowered")))
    {
        call_order(&r, list, m, measured);
    }
    int root_first = 1;
    for (size_t k = 0; k < m; k++)
    {
        const Held *h = later.fns[list[k]];
        if (counter)
        {
            MirFunc f = later_func(h);
            int is_root = h->sym && h->sym == root;
            mark = (uint8_t *)realloc(mark, f.n + 1);
            order_oom_check(mark);
            long c = mir_layout_marks(&f, mark);
            MirFunc g = prof_instrument(&f, &pg, counter[list[k]], is_root, is_root && root_first,
                                        c > 1 ? mark : NULL, bbase[list[k]]);
            root_first &= !is_root;
            codegen.backend->function_mir(&codegen.job, &g);
            continue;
        }
        if (how && strstr(how, "print"))
        {
            int nl = 0;
            const char *name = h->sym ? symbol_name(h->sym, &nl) : "(entry)";
            fprintf(stderr, "order %.*s\n", h->sym ? nl : 7, name);
        }
        MirFunc f = later_func(h);
        if (measured)
        {
            size_t nc = 0;
            const uint64_t *cnt = prof_blocks(&keys[korig[list[k]]], &nc);
            int used = cnt && mir_layout_profile(&f, cnt, nc);
            if (used && getenv("MODAL_PROFILE_PRINT"))
            {
                fprintf(stderr, "blocks by the profile:\n");
                mir_print(&f, stderr);
            }
        }
        codegen.backend->function_mir(&codegen.job, &f);
    }
    free(nblocks);
    free(bbase);
    free(mark);
    free(korig);
    free(keys);
    free(measured);
    free(counter);
    free(gen_path);
    free(list);
    free(r.reached);
    free(r.first);
    free(r.next);
    free(r.stack);
    later_free();
}

static void later_free(void)
{
    while (later.block)
    {
        uint8_t *b = later.block;
        memcpy(&later.block, b, sizeof(later.block));
        free(b);
    }
    free(later.fns);
    free(later.code);
    later.fns = NULL;
    later.code = NULL;
    later.n = later.cap = later.used = later.size = later.code_cap = 0;
}

void codegen_start(const struct Backend *backend, void *out_file, const char *path)
{
    codegen.backend = backend;
    codegen.job.out = (FILE *)out_file;
    codegen.job.path = path;
    codegen.begun = 0;
    module_reachable_reset(); // found again for this program
    failures = NULL; // (in the arena: a program compiled again starts a new one, main.c)
    failures_cap = 0;
    later_free(); // (compiled again: what the stopped compilation held is not this program's)
}

static void clause_sums_reset(void);

void codegen_restart(void) // the program is compiled again (main.c): the same output, from its start
{
    if (codegen.backend)
    {
        codegen_start(codegen.backend, codegen.job.out, codegen.job.path);
        bodies_checked = bodies_back = 0;
        clause_sums_reset();
    }
}

// Code is generated for the entry file, which is always the first unit.
void codegen_begin(Unit *u)
{
    if (codegen.backend && u->id == 0 && !codegen.begun)
    {
        uint64_t t = opt.timing ? clock_ns() : 0;
        codegen.job.entry = u;
        module_reachable_prepare(); // what main can reach, before the first body is generated
        Span was = span_enter(SPAN_EMIT);
        codegen.backend->begin(&codegen.job);
        span_leave(was);
        codegen.begun = 1;
        const char *e = getenv("MODAL_EMIT");
        later.on = codegen.backend->function_mir && !opt.cache && !opt.code_cache &&
                   !mir_merge_on() && !(e && strcmp(e, "eager") == 0);
        if (opt.timing)
        {
            phase_end(PHASE_EMIT, t);
        }
    }
}


const CodegenFailure *codegen_failure(SymId fn)
{
    return fn < failures_cap && failures[fn].what ? &failures[fn] : NULL;
}

void codegen_failure_clear(SymId fn) // reported once
{
    if (fn < failures_cap)
    {
        failures[fn].what = NULL;
    }
}

static void note_trap_codes(const MirFunc *f);
static int product_try(Unit *u, SymId fn);
static int productive(Unit *u, SymId fn);
static void rec_begin(SymId fn);
static int rec_free_for(SymId fn);
static int rec_holds(SymId fn);
// What generating one function handed over. A clause with patterns may be held for the next one, which
// is then emitted joined to it as well (mir.h): the first one's product has its MIR, and the next one's
// the joined code, good for as long as the first one's product is the one it was made with.
typedef struct
{
    uint8_t *own, *joined;
    size_t nown, njoined;
    uint32_t *traps;
    uint32_t ntraps;
    int held, refused;
    SymId before; // the clause it was joined to
} Emitted;

static void rec_end(SymId fn, Emitted *e);
static void rec_emitted(const MirFunc *f, Emitted *e, int joined);
static void rec_held(Emitted *e);
static void rec_literal(SymId lit, Emitted *e);
static uint32_t ntraps_all(void);
static void trap_mark_used(uint32_t n);

static void emit_mir(MirFunc *f)
{
    mir_layout(f);
    if (opt.show_mir)
    {
        mir_print(f, COMPILE_OUT);
    }
    audit_function(f);
    note_trap_codes(f);
    mir_merge_observe(f);
    if (later.on)
    {
        later_hold(f);
        return;
    }
    uint64_t t = mir_merge_on() ? clock_ns() : 0;
    Span was = span_enter(SPAN_EMIT);
    codegen.backend->function_mir(&codegen.job, f);
    span_leave(was);
    if (t)
    {
        mir_merge_generated(clock_ns() - t);
    }
}

// Every backend gets the functions of every file: the program is linked as a whole (machine
// code drops what is unreachable; the C compiler, unused static functions).
void codegen_declare(SymId fn)
{
    if (codegen.begun && codegen.backend->declare)
    {
        codegen.backend->declare(&codegen.job, fn);
    }
}

void codegen_function(Unit *u, SymId fn)
{
    if (!codegen.begun)
    {
        return;
    }
    if (!module_reachable(fn))
    {
        return; // the entry cannot reach it (module.c): it would only be shaken out at the end
    }
    uint64_t t = opt.timing ? clock_ns() : 0;
    if (codegen.backend->function_mir)
    {
        // After an error nothing is written: lowering more would only add follow-on reports.
        // A function the cache kept, unchanged, is put back instead of generated (F2).
        Span was = span_enter(SPAN_CACHE);
        int kept = !cx.errors && product_try(u, fn);
        span_leave(was);
        if (kept)
        {
            codegen_check_end(fn); // (put back: nothing to record)
            if (opt.timing)
            {
                phase_end(PHASE_EMIT, t);
            }
            return;
        }
        // (the recording began with the check of its body: codegen_check_begin; one made inside
        // another's is not recorded, and what it asks goes to that one's log)
        int recording = !cx.errors && productive(u, fn) && rec_free_for(fn);
        if (recording && !product_recording())
        {
            rec_begin(fn);
        }
        int literal = !cx.errors && rec_holds(fn); // in its function's recording
        MirFunc f;
        Emitted made = {0};
        Emitted *e = recording || literal ? &made : NULL;
        if (!cx.errors && mir_lower(u, fn, &f))
        {
            made.refused = mir_clause_full(); // (held or not by what else is: this run's)
            if (mir_clause_hold(&f)) // a clause that goes on to the next: joined with it below
            {
                rec_held(e);
            }
            else
            {
                emit_mir(&f);
                rec_emitted(&f, e, 0);
            }
            made.before = mir_clause_waiting(fn);
            MirFunc joined;
            for (const MirFunc *g = &f; mir_clause_merge(g, &joined); g = &joined)
            {
                emit_mir(&joined);
                rec_emitted(&joined, e, 1);
            }
        }
        if (literal)
        {
            rec_literal(fn, &made);
        }
        if (recording)
        {
            rec_end(fn, &made);
        }
        else if (!cx.errors && f.fail_what)
        {
            if (failures_cap < cx.syms.cap)
            {
                size_t cap = cx.syms.cap;
                void *grown = arena_alloc(cap * sizeof(*failures));
                memset(grown, 0, cap * sizeof(*failures));
                if (failures_cap)
                {
                    memcpy(grown, failures, failures_cap * sizeof(*failures));
                }
                failures = grown;
                failures_cap = cap;
            }
            int len;
            const char *name = symbol_name(fn, &len);
            failures[fn] = (CodegenFailure){u, *TOK(u, f.fail_tok), f.fail_what, name, len};
        }
    }
    else
    {
        Span was = span_enter(SPAN_EMIT);
        codegen.backend->function(&codegen.job, fn);
        span_leave(was);
    }
    if (opt.timing)
    {
        phase_end(PHASE_EMIT, t);
    }
}

int codegen_finish(void)
{
    if (!codegen.begun)
    {
        return 0; // the entry file did not get as far as being checked: nothing was emitted
    }
    uint64_t t = clock_ns();
    Span was = span_enter(SPAN_EMIT);
    if (codegen.backend->function_mir && !cx.errors) // the routines the compiler made
    {
        MirFunc f;
        while (mir_clause_release(&f)) // clauses whose next one never came: as they are
        {
            emit_mir(&f);
        }
        while (mir_next_helper(&f))
        {
            if (opt.show_mir)
            {
                mir_print(&f, COMPILE_OUT);
            }
            mir_merge_observe(&f);
            if (later.on)
            {
                later_hold(&f);
                continue;
            }
            uint64_t tf = mir_merge_on() ? clock_ns() : 0;
            codegen.backend->function_mir(&codegen.job, &f);
            if (tf)
            {
                mir_merge_generated(clock_ns() - tf);
            }
        }
        if (later.on)
        {
            later_emit();
        }
        mir_merge_report();
    }
    else if (later.on)
    {
        later_free(); // an error: nothing is generated
    }
    int errors = codegen.backend->end(&codegen.job);
    span_leave(was);
    phase_end(PHASE_EMIT, t);
    codegen.begun = 0;
    return errors;
}

int codegen_run(void)
{
    return codegen.backend->run ? codegen.backend->run(&codegen.job) : -1;
}

// ---- trap codes ------------------------------------------------------------------------------
//
// A binary written with -o carries no source: the place a guard reports (and an assert's call as
// written) is `trap N`, and <out>.traps maps each N to its text. `--run` keeps the text: nothing
// leaves the machine. The compiler keeps the table, so a guard run at compile time still reports
// its place (sema/comptime.c).
static char **trap_texts;
static uint8_t *trap_used; // in the code generated (not only run by the compiler)
static uint32_t ntraps, ctraps;
static uint32_t *trap_index; // by the text's hash: its code, or 0 (open addressing, at most half full)
static uint32_t ctrap_index;

// Where the code of this text is, or goes, in trap_index.
static uint32_t *trap_slot(const char *text, size_t len)
{
    uint32_t at = (uint32_t)hash_bytes(text, len, 0) & (ctrap_index - 1);
    while (trap_index[at])
    {
        const char *have = trap_texts[trap_index[at] - 1];
        if (strncmp(have, text, len) == 0 && !have[len])
        {
            break;
        }
        at = (at + 1) & (ctrap_index - 1);
    }
    return &trap_index[at];
}

static void trap_index_grow(void)
{
    ctrap_index = ctrap_index ? ctrap_index * 2 : 64;
    free(trap_index);
    trap_index = calloc(ctrap_index, sizeof(*trap_index));
    if (!trap_index)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (uint32_t i = 0; i < ntraps; i++)
    {
        *trap_slot(trap_texts[i], strlen(trap_texts[i])) = i + 1;
    }
}

// The codes a generated function carries: those go in the map.
static void note_trap_codes(const MirFunc *f)
{
    for (size_t i = 0; opt.trap_codes && i < f->nstrings; i++)
    {
        unsigned n = 0;
        if (f->strings[i].len > 5 && memcmp(f->strings[i].bytes, "trap ", 5) == 0 &&
            sscanf((const char *)f->strings[i].bytes + 5, "%u", &n) == 1 && n >= 1 && n <= ntraps)
        {
            trap_used[n - 1] = 1;
        }
    }
}

size_t trap_place(const char *text, size_t len, char *out, size_t cap)
{
    if (!cap)
    {
        return 0;
    }
    if (!opt.trap_codes)
    {
        size_t n = len < cap - 1 ? len : cap - 1;
        memcpy(out, text, n);
        out[n] = 0;
        return n;
    }
    if (ntraps >= ctrap_index / 2)
    {
        trap_index_grow();
    }
    uint32_t *code = trap_slot(text, len);
    if (*code) // the same place twice (a function lowered again): one code
    {
        product_log_text(PL_TRAP, text, len, *code);
        int k = snprintf(out, cap, "trap %u", *code);
        return k < 0 ? 0 : (size_t)k >= cap ? cap - 1 : (size_t)k;
    }
    if (ntraps == ctraps)
    {
        ctraps = ctraps ? ctraps * 2 : 32;
        trap_texts = realloc(trap_texts, ctraps * sizeof(*trap_texts));
        trap_used = realloc(trap_used, ctraps);
    }
    trap_used[ntraps] = 0;
    char *copy = malloc(len + 1);
    memcpy(copy, text, len);
    copy[len] = 0;
    trap_texts[ntraps++] = copy;
    *code = ntraps;
    product_log_text(PL_TRAP, text, len, ntraps);
    int k = snprintf(out, cap, "trap %u", ntraps);
    return k < 0 ? 0 : (size_t)k >= cap ? cap - 1 : (size_t)k;
}

static uint32_t ntraps_all(void)
{
    return ntraps;
}

static void trap_mark_used(uint32_t n)
{
    if (n >= 1 && n <= ntraps)
    {
        trap_used[n - 1] = 1;
    }
}

// The stack is full when fn is called (backend/stack_plan.c): the place is fn's own.
size_t stack_panic_text(SymId fn, char *out, size_t cap)
{
    const Unit *u = &cx.units[SYM(fn)->unit];
    int line, col;
    source_pos(u->src, TSTART(TOK(u, SYM(fn)->tok)), &line, &col);
    char place[540], shown[540];
    int p = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
    trap_place(place, p < 0 ? 0 : (size_t)p >= sizeof(place) ? sizeof(place) - 1 : (size_t)p, shown, sizeof(shown));
    unsigned code;
    if (opt.trap_codes && sscanf(shown, "trap %u", &code) == 1)
    {
        trap_mark_used(code);
    }
    int n = snprintf(out, cap, "%s: the stack is full\n", shown);
    return n < 0 ? 0 : (size_t)n >= cap ? cap - 1 : (size_t)n;
}

const char *trap_code_text(uint32_t n)
{
    return n >= 1 && n <= ntraps ? trap_texts[n - 1] : NULL;
}

int trap_codes_write(const char *path)
{
    uint32_t used = 0;
    for (uint32_t i = 0; i < ntraps; i++)
    {
        used += trap_used[i];
    }
    if (!used)
    {
        remove(path); // an old map of a binary that has no guards now
        return 0;
    }
    FILE *f = fopen(path, "w");
    if (!f)
    {
        return -1;
    }
    fprintf(f, "-- the places of the guards in this binary (`trap N` in its output)\n");
    for (uint32_t i = 0; i < ntraps; i++)
    {
        if (trap_used[i])
        {
            fprintf(f, "trap %u\t%s\n", i + 1, trap_texts[i]);
        }
    }
    fclose(f);
    return 1;
}

// ---- products: a function's machine code kept by the cache (study §5.3, F2) ---------------------
//
// While a function is lowered and emitted, what it asks of the whole program is logged with the
// answer (product_log): a global's slot and a trap's code, which are numbered as lowerings first
// ask; a constant's value and an error's number; a struct's layout; whether a callee was kept to
// be inlined, and its body; the output routines it makes. Its product is that log, the bytes the
// backend emitted (callees named by an index into its symbols) and its kept body; the cache keeps
// it under the key of what the function reaches (cache.c). Before a product is used, the log is
// asked again in its order, which also does what the lowering did (a global gets its slot, a
// routine is made, a trap its code): any other answer, and the function is lowered as usual.
//
// MODAL_CACHE_VERIFY=1: a product that would be used is not; the function is generated, and the
// bytes are compared with the product's (a difference is reported: the key missed something).

typedef struct
{
    uint8_t kind;
    uint8_t pad[3];
    uint32_t sym; // an index into the product's symbols; UINT32_MAX: none
    uint64_t a, b; // PL_TRAP: b is the text's offset << 32 | its length
} LogEntry;

typedef struct
{
    uint32_t nlog, ntext, ntraps, nfragment, ninline, njoined;
    uint32_t held, nliterals; // held: the fragment is no machine code, but the MIR of a clause held for the next
    uint64_t joined_to; // the product (product_sum) of the clause before this one that `joined` joins to it
} ProductBlob; // then the log, the text, the trap codes, the fragment, the kept body, the joined one, the literals

// A function's literals were generated in its recording, before it: their code is in its product too, each
// as this and then its trap codes, its fragment and its kept body (each to 8).
typedef struct
{
    uint32_t sym, ntraps, nfragment, ninline;
} ProductLiteral;

static struct
{
    int on, refused;
    SymId fn;
    LogEntry *log;
    size_t nlog, logcap;
    char *text;
    size_t ntext, textcap;
    SymId *syms;
    uint32_t nsyms, symcap;
    uint64_t *seen; // the entries logged (their hashes), so each is logged once
    size_t seencap, nseen;
    size_t *filled; // where in seen: emptied one by one when the next function starts
    size_t nfilled, filledcap;
    uint8_t *literals; // those of rec.fn (ProductLiteral)
    size_t nliterals, literalscap;
} rec;

static uint32_t products_reused, products_made, products_refused, products_differ;
static int verify = -1;

int product_recording(void)
{
    return rec.on;
}

void product_refuse(void)
{
    rec.refused |= rec.on;
}

static uint32_t rec_sym(SymId s)
{
    if (!s)
    {
        return UINT32_MAX;
    }
    for (uint32_t i = 0; i < rec.nsyms; i++)
    {
        if (rec.syms[i] == s)
        {
            return i;
        }
    }
    if (rec.nsyms == rec.symcap)
    {
        rec.symcap = rec.symcap ? rec.symcap * 2 : 64;
        rec.syms = (SymId *)realloc(rec.syms, rec.symcap * sizeof(SymId));
    }
    rec.syms[rec.nsyms] = s;
    return rec.nsyms++;
}

static int rec_once(uint64_t h)
{
    if (2 * (rec.nseen + 1) > rec.seencap)
    {
        size_t cap = rec.seencap ? rec.seencap * 2 : 256;
        uint64_t *grown = (uint64_t *)calloc(cap, sizeof(uint64_t));
        for (size_t i = 0; i < rec.seencap; i++)
        {
            if (rec.seen[i])
            {
                size_t k = rec.seen[i] & (cap - 1);
                while (grown[k])
                {
                    k = (k + 1) & (cap - 1);
                }
                grown[k] = rec.seen[i];
            }
        }
        free(rec.seen);
        rec.seen = grown;
        rec.seencap = cap;
        rec.nfilled = 0;
        for (size_t i = 0; i < cap; i++)
        {
            if (grown[i])
            {
                if (rec.nfilled == rec.filledcap)
                {
                    rec.filledcap = rec.filledcap ? rec.filledcap * 2 : 256;
                    rec.filled = (size_t *)realloc(rec.filled, rec.filledcap * sizeof(size_t));
                }
                rec.filled[rec.nfilled++] = i;
            }
        }
    }
    h |= 1;
    size_t k = h & (rec.seencap - 1);
    for (; rec.seen[k]; k = (k + 1) & (rec.seencap - 1))
    {
        if (rec.seen[k] == h)
        {
            return 0;
        }
    }
    rec.seen[k] = h;
    rec.nseen++;
    if (rec.nfilled == rec.filledcap)
    {
        rec.filledcap = rec.filledcap ? rec.filledcap * 2 : 256;
        rec.filled = (size_t *)realloc(rec.filled, rec.filledcap * sizeof(size_t));
    }
    rec.filled[rec.nfilled++] = k;
    return 1;
}

static void rec_push(LogEntry e)
{
    if (rec.nlog == rec.logcap)
    {
        rec.logcap = rec.logcap ? rec.logcap * 2 : 256;
        rec.log = (LogEntry *)realloc(rec.log, rec.logcap * sizeof(LogEntry));
    }
    rec.log[rec.nlog++] = e;
}

static int rec_holds(SymId fn);
void product_log(int kind, SymId sym, uint64_t a, uint64_t b)
{
    if (!rec.on || (kind == PL_INLINE && sym && rec_holds(sym)))
    {
        return; // (a literal of its own is in the same product)
    }
    uint64_t w[4] = {(uint64_t)kind, sym, a, b};
    if (rec_once(hash_bytes(w, sizeof(w), 0x106)))
    {
        rec_push((LogEntry){(uint8_t)kind, {0}, rec_sym(sym), a, b});
    }
}

void product_log_text(int kind, const char *text, size_t len, uint64_t a)
{
    if (!rec.on)
    {
        return;
    }
    if (!rec_once(hash_bytes(text, len, a ^ (uint64_t)kind << 40)))
    {
        return;
    }
    if (rec.ntext + len > rec.textcap)
    {
        rec.textcap = (rec.ntext + len) * 2 + 256;
        rec.text = (char *)realloc(rec.text, rec.textcap);
    }
    memcpy(rec.text + rec.ntext, text, len);
    rec_push((LogEntry){(uint8_t)kind, {0}, UINT32_MAX, a, (uint64_t)rec.ntext << 32 | len});
    rec.ntext += len;
}

void codegen_product_counts(uint32_t *reused, uint32_t *made, uint32_t *refused)
{
    *reused = products_reused;
    *made = products_made;
    *refused = products_refused;
}

// May fn have a product? Only through a backend that can give back what it emitted, and not the
// entry's main (it starts the program: its globals, a constant program's text), nor a literal (its
// code is in the product of the function that holds it).
static int productive(Unit *u, SymId fn)
{
    CacheRef r;
    return opt.code_cache && codegen.backend->fragment_take && codegen.backend->fragment_put &&
           codegen.backend->fragment_named && !(SYM(fn)->flags & SYM_F_LITERAL) &&
           !(u->id == 0 && !SYM(fn)->owner && scope_find(u->scope, "main", 4) == fn) &&
           cache_ref_of(fn, &r) && r.kind == CREF_DECL;
}

static void rec_begin(SymId fn)
{
    rec.on = 1;
    rec.refused = 0;
    rec.fn = fn;
    rec.nlog = rec.ntext = rec.nseen = 0;
    rec.nsyms = 0;
    rec.nliterals = 0;
    for (size_t i = 0; i < rec.nfilled; i++)
    {
        rec.seen[rec.filled[i]] = 0;
    }
    rec.nfilled = 0;
}

static uint32_t ref_index(SymId s)
{
    return rec_sym(s);
}

static void put_aligned(uint8_t **b, size_t *len, size_t *cap, const void *p, size_t n)
{
    size_t padded = (n + 7) & ~(size_t)7;
    if (*len + padded > *cap)
    {
        *cap = (*len + padded) * 2 + 256;
        *b = (uint8_t *)realloc(*b, *cap);
    }
    if (n)
    {
        memcpy(*b + *len, p, n);
    }
    memset(*b + *len + n, 0, padded - n);
    *len += padded;
}

// A product as bytes: the log recorded, then what it gives back (a function's machine code and
// kept body; a value and the bodies its evaluation kept).
static size_t blob_make(ProductBlob h, const uint32_t *traps, const void *frag, const void *kept, const void *joined,
                        uint8_t **out)
{
    h.nlog = (uint32_t)rec.nlog;
    h.ntext = (uint32_t)rec.ntext;
    h.nliterals = (uint32_t)rec.nliterals;
    uint8_t *b = NULL;
    size_t len = 0, cap = 0;
    put_aligned(&b, &len, &cap, &h, sizeof(h));
    put_aligned(&b, &len, &cap, rec.log, rec.nlog * sizeof(LogEntry));
    put_aligned(&b, &len, &cap, rec.text, rec.ntext);
    put_aligned(&b, &len, &cap, traps, h.ntraps * sizeof(uint32_t));
    put_aligned(&b, &len, &cap, frag, h.nfragment);
    put_aligned(&b, &len, &cap, kept, h.ninline);
    put_aligned(&b, &len, &cap, joined, h.njoined);
    put_aligned(&b, &len, &cap, rec.literals, rec.nliterals);
    *out = b;
    return len;
}

// The sums of the products of the clauses generated or put back so far: what a joined one is good for.
static struct
{
    SymId fn;
    uint64_t sum;
} *clause_sums;
static size_t nclause_sums, clause_sums_cap;

static void clause_sums_reset(void)
{
    nclause_sums = 0;
}

static uint64_t product_sum(const uint8_t *blob, size_t len, const CacheRef *refs, uint32_t nrefs)
{
    uint64_t h = hash_bytes(refs, nrefs * sizeof(CacheRef), hash_bytes(blob, len, 0xC1A)); // (no padding in either)
    return h ? h : 1;
}

static void clause_sum_set(SymId fn, uint64_t sum)
{
    if (nclause_sums == clause_sums_cap)
    {
        clause_sums_cap = clause_sums_cap ? clause_sums_cap * 2 : 64;
        clause_sums = realloc(clause_sums, clause_sums_cap * sizeof(*clause_sums));
        if (!clause_sums)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
    }
    clause_sums[nclause_sums].fn = fn;
    clause_sums[nclause_sums++].sum = sum;
}

static uint64_t clause_sum(SymId fn) // 0: it has no product
{
    for (size_t i = nclause_sums; i-- > 0;) // (the clause before is nearly always the last one)
    {
        if (clause_sums[i].fn == fn)
        {
            return clause_sums[i].sum;
        }
    }
    return 0;
}

// The codes of the guards in f, which was just emitted.
static void rec_traps(const MirFunc *f, Emitted *e)
{
    e->ntraps = 0; // (a joined function has the strings of both: the last one emitted has them all)
    if (!opt.trap_codes || !f->nstrings)
    {
        return;
    }
    e->traps = (uint32_t *)realloc(e->traps, f->nstrings * sizeof(uint32_t));
    if (!e->traps)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t i = 0; i < f->nstrings; i++)
    {
        unsigned n = 0;
        if (f->strings[i].len > 5 && memcmp(f->strings[i].bytes, "trap ", 5) == 0 &&
            sscanf((const char *)f->strings[i].bytes + 5, "%u", &n) == 1 && n >= 1 && n <= ntraps_all())
        {
            e->traps[e->ntraps++] = n;
        }
    }
}

static void rec_emitted(const MirFunc *f, Emitted *e, int joined)
{
    if (!e)
    {
        return;
    }
    e->refused |= joined && e->joined; // (a chain that joins more than two at once: not kept)
    if (e->refused)
    {
        return;
    }
    uint8_t **out = joined ? &e->joined : &e->own;
    size_t n = codegen.backend->fragment_take(&codegen.job, out, ref_index);
    *(joined ? &e->njoined : &e->nown) = n;
    e->refused |= !n;
    rec_traps(f, e);
}

static void rec_held(Emitted *e)
{
    if (e)
    {
        e->held = 1;
        e->nown = mir_clause_export(ref_index, &e->own);
    }
}

// A literal of rec.fn was just generated (e: what it emitted): its code goes in that one's product.
static void rec_literal(SymId lit, Emitted *e)
{
    if (!e->nown || e->refused || e->held || e->njoined)
    {
        rec.refused = 1;
    }
    else
    {
        uint8_t *kept = NULL;
        ProductLiteral h = {.sym = rec_sym(lit), .ntraps = e->ntraps, .nfragment = (uint32_t)e->nown};
        h.ninline = (uint32_t)mir_inline_export(lit, &kept);
        put_aligned(&rec.literals, &rec.nliterals, &rec.literalscap, &h, sizeof(h));
        put_aligned(&rec.literals, &rec.nliterals, &rec.literalscap, e->traps, e->ntraps * sizeof(uint32_t));
        put_aligned(&rec.literals, &rec.nliterals, &rec.literalscap, e->own, e->nown);
        put_aligned(&rec.literals, &rec.nliterals, &rec.literalscap, kept, h.ninline);
        free(kept);
    }
    free(e->own);
    free(e->joined);
    free(e->traps);
}

// The product of the function just generated, as bytes (its symbols: rec.syms). 0: none.
static size_t rec_blob(SymId fn, const Emitted *e, uint8_t **out)
{
    *out = NULL;
    uint64_t before = e->before ? clause_sum(e->before) : 0;
    if (!e->nown || e->refused || (e->before != 0) != (e->njoined != 0) || (e->before && !before))
    {
        return 0;
    }
    uint8_t *kept = NULL;
    ProductBlob h = {.ntraps = e->ntraps, .nfragment = (uint32_t)e->nown, .njoined = (uint32_t)e->njoined,
                     .held = (uint32_t)e->held, .joined_to = before};
    h.ninline = (uint32_t)mir_inline_export(fn, &kept);
    size_t len = blob_make(h, e->traps, e->own, kept, e->joined, out);
    free(kept);
    return len;
}

// ---- using a product

static SymId *use_syms; // the product's symbols, resolved in this run
static uint32_t use_nsyms;

static SymId use_sym(uint32_t i)
{
    return i < use_nsyms ? use_syms[i] : 0;
}

typedef struct
{
    ProductBlob h;
    const LogEntry *log;
    const char *text;
    const uint32_t *traps;
    const uint8_t *fragment, *kept, *joined, *literals;
} ProductView;

static int product_view(const uint8_t *b, size_t len, ProductView *v)
{
    if (len < sizeof(ProductBlob))
    {
        return 0;
    }
    memcpy(&v->h, b, sizeof(ProductBlob));
    size_t at = (sizeof(ProductBlob) + 7) & ~(size_t)7;
    size_t parts[7] = {(size_t)v->h.nlog * sizeof(LogEntry), v->h.ntext, (size_t)v->h.ntraps * 4, v->h.nfragment,
                       v->h.ninline, v->h.njoined, v->h.nliterals};
    const uint8_t *where[7];
    for (int k = 0; k < 7; k++)
    {
        size_t padded = (parts[k] + 7) & ~(size_t)7;
        if (padded < parts[k] || padded > len - at)
        {
            return 0;
        }
        where[k] = b + at;
        at += padded;
    }
    v->log = (const LogEntry *)(const void *)where[0];
    v->text = (const char *)where[1];
    v->traps = (const uint32_t *)(const void *)where[2];
    v->fragment = where[3];
    v->kept = where[4];
    v->joined = where[5];
    v->literals = where[6];
    return at == len;
}

typedef struct
{
    ProductLiteral h;
    const uint32_t *traps;
    const uint8_t *fragment, *kept;
} LiteralView;

// The literal at *at of a product's, which moves past it. 0: no more (or not whole: *at stays before the end).
static int next_literal(const ProductView *v, size_t *at, LiteralView *l)
{
    size_t left = v->h.nliterals - *at;
    if (left < sizeof(ProductLiteral))
    {
        return 0;
    }
    const uint8_t *b = v->literals + *at;
    memcpy(&l->h, b, sizeof(l->h));
    size_t traps = ((size_t)l->h.ntraps * sizeof(uint32_t) + 7) & ~(size_t)7;
    size_t fragment = ((size_t)l->h.nfragment + 7) & ~(size_t)7, kept = ((size_t)l->h.ninline + 7) & ~(size_t)7;
    if (traps + fragment + kept > left - sizeof(l->h))
    {
        return 0;
    }
    l->traps = (const uint32_t *)(const void *)(b + sizeof(l->h));
    l->fragment = b + sizeof(l->h) + traps;
    l->kept = l->fragment + fragment;
    *at += sizeof(l->h) + traps + fragment + kept;
    return 1;
}

// The log asked again, in its order. 1: every answer is the one the product was made with.
static int product_holds(const ProductView *v)
{
    for (uint32_t i = 0; i < v->h.nlog; i++)
    {
        const LogEntry *e = &v->log[i];
        SymId s = e->sym == UINT32_MAX ? 0 : use_sym(e->sym);
        if (e->sym != UINT32_MAX && !s)
        {
            return 0;
        }
        uint64_t x = 0;
        switch (e->kind)
        {
        case PL_GLOBAL:
            if (mir_global_slot(s) != e->a)
            {
                return 0;
            }
            break;
        case PL_TRAP:
        {
            char shown[64];
            unsigned n = 0;
            size_t off = (size_t)(e->b >> 32), tl = (size_t)(e->b & 0xffffffffu);
            if (off + tl > v->h.ntext)
            {
                return 0;
            }
            trap_place(v->text + off, tl, shown, sizeof(shown));
            if (sscanf(shown, "trap %u", &n) != 1 || n != e->a)
            {
                return 0;
            }
            break;
        }
        case PL_ROUTINE:
            if (!mir_routine(s, (int)e->a))
            {
                return 0;
            }
            break;
        case PL_VALUE:
            if ((uint64_t)sema_comptime_value(s, &x) != e->a || (e->a && x != e->b))
            {
                return 0;
            }
            break;
        case PL_AGGREGATE:
            if (sema_comptime_aggregate_hash(s) != e->a)
            {
                return 0;
            }
            break;
        case PL_FIELD:
            if ((uint64_t)layout_field_use(s, &x) != e->a || x != e->b)
            {
                return 0;
            }
            break;
        case PL_STRUCT:
            if (layout_struct_digest(s) != e->a)
            {
                return 0;
            }
            break;
        case PL_INLINE:
            if (mir_inline_hash(s) != e->a)
            {
                return 0;
            }
            break;
        case PL_ERRSET:
            if (sema_error_set_hash(s) != e->a)
            {
                return 0;
            }
            break;
        case PL_ERRORS:
            if (sema_errors_hash() != e->a)
            {
                return 0;
            }
            break;
        default:
            return 0;
        }
    }
    return 1;
}

// A product's symbols resolved in use_syms, and its log asked again. 1: it holds. The routines it
// names are made by its log (asked first), and named after.
static int product_resolve(const CacheRef *refs, uint32_t nrefs, ProductView *v)
{
    if (nrefs > use_nsyms)
    {
        use_syms = (SymId *)realloc(use_syms, (nrefs + 1) * sizeof(SymId));
    }
    use_nsyms = nrefs;
    for (uint32_t i = 0; i < nrefs; i++)
    {
        use_syms[i] = refs[i].kind == CREF_DECL ? cache_ref_sym(&refs[i]) : 0;
    }
    for (uint32_t i = 0; i < nrefs; i++) // a routine is made by the log, after: its put now
    {
        if (refs[i].kind == CREF_ROUTINE && refs[i].path)
        {
            CacheRef put = {refs[i].path, refs[i].id, CREF_DECL, SYM_METHOD};
            if (!cache_ref_sym(&put))
            {
                return 0;
            }
        }
        else if (refs[i].kind != CREF_ROUTINE && !use_syms[i])
        {
            return 0;
        }
    }
    if (!product_holds(v))
    {
        return 0;
    }
    for (uint32_t i = 0; i < nrefs; i++)
    {
        if (refs[i].kind == CREF_ROUTINE)
        {
            CacheRef put = {refs[i].path, refs[i].id, CREF_DECL, SYM_METHOD};
            use_syms[i] = mir_routine(refs[i].path ? cache_ref_sym(&put) : 0, (int)refs[i].aux);
            if (!use_syms[i])
            {
                return 0;
            }
        }
    }
    return 1;
}

// Is the clause that waits for fn, if any, the one the product's joined code was made with? A clause
// generated anew is joined anew, for which fn is lowered.
static int product_joins(SymId fn, const ProductView *v)
{
    SymId before = mir_clause_waiting(fn);
    return before ? v->h.njoined && clause_sum(before) == v->h.joined_to : !v->h.njoined;
}

// fn's product, when there is one under fn's key now and it holds: its symbols resolved in
// use_syms. *sum: the product's (product_sum), when it is a held clause's.
static int product_ready(SymId fn, ProductView *v, uint64_t *sum)
{
    const CacheRef *refs;
    uint32_t nrefs;
    const uint8_t *blob;
    size_t len;
    if (!cache_product_find(fn, &refs, &nrefs, &blob, &len) || !product_view(blob, len, v) || !product_joins(fn, v) ||
        mir_clause_full() || !product_resolve(refs, nrefs, v))
    {
        return 0;
    }
    *sum = v->h.held ? product_sum(blob, len, refs, nrefs) : 0;
    return 1;
}

static void traps_used(const uint32_t *traps, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
    {
        trap_mark_used(traps[i]);
    }
}

// The literals of a body put back, before its own code, as they were generated. (One that was read
// generated its literals itself.)
static int literals_use(const ProductView *v)
{
    size_t at = 0;
    for (LiteralView l; next_literal(v, &at, &l);)
    {
        SymId lit = use_sym(l.h.sym);
        if (!lit || !codegen.backend->fragment_put(&codegen.job, lit, l.fragment, l.h.nfragment, use_sym))
        {
            return 0;
        }
        if (l.h.ninline)
        {
            mir_inline_import(lit, l.kept, l.h.ninline);
        }
        traps_used(l.traps, l.h.ntraps);
    }
    return at == v->h.nliterals;
}

static int product_use(SymId fn, const ProductView *v, uint64_t sum)
{
    SymId before = mir_clause_waiting(fn);
    if (!(v->h.held ? mir_clause_import(fn, v->fragment, v->h.nfragment, use_sym)
                    : codegen.backend->fragment_put(&codegen.job, fn, v->fragment, v->h.nfragment, use_sym)))
    {
        return 0;
    }
    if (v->h.held)
    {
        clause_sum_set(fn, sum);
    }
    if (before) // after fn's own, as they were emitted
    {
        codegen.backend->fragment_put(&codegen.job, before, v->joined, v->h.njoined, use_sym);
        mir_clause_joined(fn);
    }
    if (v->h.ninline)
    {
        mir_inline_import(fn, v->kept, v->h.ninline);
    }
    traps_used(v->traps, v->h.ntraps);
    cache_product_used(fn);
    products_reused++;
    return 1;
}

// MODAL_CACHE_VERIFY: the product found is compared with the one just made.
static ProductView verify_view;
static SymId *verify_syms;
static uint32_t verify_nsyms;
static int verify_pending;

// The symbols of each product (its index space is its own: what its log names comes first).
static SymId fresh_sym(uint32_t i)
{
    return i < rec.nsyms ? rec.syms[i] : 0;
}

static SymId kept_sym(uint32_t i)
{
    return i < verify_nsyms ? verify_syms[i] : 0;
}

static int fragments_alike(const uint8_t *now, size_t nnow, const uint8_t *kept, size_t nkept, int held)
{
    uint8_t *a = NULL, *b = NULL;
    size_t (*named)(const uint8_t *, size_t, SymId (*)(uint32_t), uint8_t **) =
        held ? mir_clause_named : codegen.backend->fragment_named;
    size_t na = named(now, nnow, fresh_sym, &a);
    size_t nb = named(kept, nkept, kept_sym, &b);
    int same = na && na == nb && memcmp(a, b, na) == 0;
    free(a);
    free(b);
    return same;
}

static int literals_alike(const ProductView *now, const ProductView *kept)
{
    size_t a = 0, b = 0;
    for (LiteralView x, y; next_literal(now, &a, &x);)
    {
        if (!next_literal(kept, &b, &y) || fresh_sym(x.h.sym) != kept_sym(y.h.sym) || x.h.ntraps != y.h.ntraps ||
            x.h.ninline != y.h.ninline || memcmp(x.traps, y.traps, x.h.ntraps * sizeof(uint32_t)) != 0 ||
            memcmp(x.kept, y.kept, x.h.ninline) != 0 ||
            !fragments_alike(x.fragment, x.h.nfragment, y.fragment, y.h.nfragment, 0))
        {
            return 0;
        }
    }
    return a == now->h.nliterals && b == kept->h.nliterals;
}

static void verify_compare(SymId fn, const uint8_t *fresh, size_t len)
{
    ProductView now;
    const char *what = NULL;
    if (!product_view(fresh, len, &now))
    {
        what = "its bytes";
    }
    else if (now.h.held != verify_view.h.held || now.h.njoined != verify_view.h.njoined ||
             !fragments_alike(now.fragment, now.h.nfragment, verify_view.fragment, verify_view.h.nfragment,
                              (int)now.h.held) ||
             (now.h.njoined && !fragments_alike(now.joined, now.h.njoined, verify_view.joined,
                                                verify_view.h.njoined, 0)))
    {
        what = "its machine code or the functions it calls";
    }
    else if (now.h.ninline != verify_view.h.ninline || memcmp(now.kept, verify_view.kept, now.h.ninline) != 0)
    {
        what = "its kept body";
    }
    else if (now.h.ntraps != verify_view.h.ntraps ||
             memcmp(now.traps, verify_view.traps, now.h.ntraps * sizeof(uint32_t)) != 0)
    {
        what = "its trap codes";
    }
    else if (!literals_alike(&now, &verify_view))
    {
        what = "its literals";
    }
    if (what)
    {
        int nl;
        const char *name = symbol_name(fn, &nl);
        fprintf(stderr, "cache verify: %.*s (%s): the kept product differs from a fresh one in %s\n", nl,
                name, cx.units[SYM(fn)->unit].path, what);
        products_differ++;
    }
}

// fn is about to be lowered: its product instead, when one holds. 1: used.
static int product_try(Unit *u, SymId fn)
{
    verify_pending = 0;
    if (!productive(u, fn))
    {
        return 0;
    }
    if (verify < 0)
    {
        const char *e = getenv("MODAL_CACHE_VERIFY");
        verify = e && e[0] == '1';
    }
    ProductView v;
    uint64_t sum;
    if (!product_ready(fn, &v, &sum))
    {
        return 0;
    }
    if (!verify)
    {
        return product_use(fn, &v, sum);
    }
    verify_view = v; // (it points into the cache's bytes, which stay)
    verify_nsyms = use_nsyms;
    verify_syms = (SymId *)realloc(verify_syms, (use_nsyms + 1) * sizeof(SymId));
    if (use_nsyms)
    {
        memcpy(verify_syms, use_syms, use_nsyms * sizeof(SymId));
    }
    verify_pending = 1;
    return 0;
}

static void rec_end(SymId fn, Emitted *e)
{
    uint8_t *blob = NULL;
    size_t len = rec.on && !rec.refused && !cx.errors ? rec_blob(fn, e, &blob) : 0;
    free(e->own);
    free(e->joined);
    free(e->traps);
    if (!rec.on)
    {
        return;
    }
    rec.on = 0;
    CacheRef *refs = len && e->held ? (CacheRef *)malloc((rec.nsyms + 1) * sizeof(CacheRef)) : NULL;
    for (uint32_t i = 0; len && i < rec.nsyms; i++) // each symbol it names must outlive this run
    {
        CacheRef r;
        if (!cache_ref_of(rec.syms[i], &r))
        {
            free(blob);
            blob = NULL;
            len = 0;
        }
        else if (refs)
        {
            refs[i] = r;
        }
    }
    if (len && refs)
    {
        clause_sum_set(fn, product_sum(blob, len, refs, rec.nsyms));
    }
    free(refs);
    if (!len)
    {
        products_refused++;
        verify_pending = 0;
        return;
    }
    if (verify_pending)
    {
        verify_compare(fn, blob, len);
        verify_pending = 0;
        products_reused++; // (counted as it would have been)
        cache_product_used(fn);
    }
    else
    {
        products_made++;
    }
    cache_product_keep(fn, rec.syms, rec.nsyms, blob, len);
    free(blob);
}

uint32_t codegen_products_differ(void)
{
    return products_differ;
}


// ---- other products: a module-level value (comptime(declaration), F1) ---------------------------
//
// The same recording, around another piece of work (sema/comptime.c): what it asks of the whole
// program is logged; what it gives back is its own (the value, the bodies its evaluation kept).

static uint32_t values_reused, values_made, values_refused;

int product_begin(void)
{
    if (!opt.code_cache || rec.on)
    {
        return 0; // (inside a function's recording: what it asks goes to that function's log)
    }
    rec_begin(0);
    return 1;
}

uint32_t product_sym_index(SymId s)
{
    return rec.on ? rec_sym(s) : UINT32_MAX;
}

size_t product_finish(int keep, const void *value, size_t nvalue, const void *kept, size_t nkept, uint8_t **out,
                      const SymId **syms, uint32_t *nsyms)
{
    *out = NULL;
    if (!rec.on)
    {
        return 0;
    }
    rec.on = 0;
    int ok = keep && !rec.refused && !cx.errors;
    for (uint32_t i = 0; ok && i < rec.nsyms; i++) // each symbol it names must outlive this run
    {
        CacheRef r;
        ok = cache_ref_of(rec.syms[i], &r);
    }
    if (!ok)
    {
        values_refused++;
        return 0;
    }
    values_made++;
    *syms = rec.syms;
    *nsyms = rec.nsyms;
    return blob_make((ProductBlob){.nfragment = (uint32_t)nvalue, .ninline = (uint32_t)nkept}, NULL, value, kept, NULL, out);
}

int product_accept(const CacheRef *refs, uint32_t nrefs, const uint8_t *blob, size_t len, const uint8_t **value,
                   size_t *nvalue, const uint8_t **kept, size_t *nkept)
{
    ProductView v;
    if (rec.on || !product_view(blob, len, &v) || !product_resolve(refs, nrefs, &v))
    {
        return 0;
    }
    *value = v.fragment;
    *nvalue = v.h.nfragment;
    *kept = v.kept;
    *nkept = v.h.ninline;
    values_reused++;
    return 1;
}

SymId product_sym(uint32_t i)
{
    return use_sym(i);
}

int product_verifying(void)
{
    if (verify < 0)
    {
        const char *e = getenv("MODAL_CACHE_VERIFY");
        verify = e && e[0] == '1';
    }
    return verify;
}

void product_differs(void)
{
    products_differ++;
}

void codegen_value_counts(uint32_t *reused, uint32_t *made, uint32_t *refused)
{
    *reused = values_reused;
    *made = values_made;
    *refused = values_refused;
}

// The check of fn's body is about to start: what it asks of the whole program (a constant's value,
// a struct's layout) is in the code too, so the product's log starts here. Not in a quiet check
// (the compiler running a function), nor inside another's recording.
void codegen_check_begin(Unit *u, SymId fn)
{
    bodies_checked++;
    if (!rec.on && !cx.errors && !cx.quiet && codegen.backend && productive(u, fn))
    {
        rec_begin(fn);
    }
}

// ---- a body not read (CACHE-03) ------------------------------------------------------------------

size_t codegen_card(Unit *u, SymId fn, const uint32_t **words)
{
    int code;
    if (!opt.put_back || !codegen.begun || cx.errors || rec.on || !productive(u, fn))
    {
        return 0;
    }
    size_t n = cache_card_find(fn, words, &code);
    return code || !module_reachable(fn) ? n : 0;
}

int codegen_put_back(SymId fn)
{
    ProductView v;
    uint64_t sum;
    if (!module_reachable(fn))
    {
        cache_product_used(fn);
    }
    else if (!product_ready(fn, &v, &sum))
    {
        return 0;
    }
    else if (!literals_use(&v) || !product_use(fn, &v, sum))
    {
        if (v.h.nliterals)
        {
            diag_again(); // (some of their code is out already)
        }
        return 0;
    }
    cache_body_kept(fn);
    bodies_back++;
    return 1;
}

// The card of the function just checked: with its product, or alone when no code was to be made.
void codegen_card_keep(SymId fn, const uint32_t *words, size_t n)
{
    if (!codegen.begun || cx.errors || !n || !productive(&cx.units[SYM(fn)->unit], fn))
    {
        return;
    }
    if (!module_reachable(fn))
    {
        cache_product_keep(fn, NULL, 0, NULL, 0);
    }
    const uint32_t *was;
    int code;
    size_t k = product_verifying() ? cache_card_find(fn, &was, &code) : 0;
    if (k && (k != n || memcmp(was, words, n * sizeof(uint32_t)) != 0))
    {
        int nl;
        const char *name = symbol_name(fn, &nl);
        fprintf(stderr, "cache verify: %.*s (%s): the kept card differs from a fresh one\n", nl, name,
                cx.units[SYM(fn)->unit].path);
        products_differ++;
    }
    cache_card_keep(fn, words, n);
}

void codegen_body_counts(uint32_t *checked, uint32_t *back)
{
    *checked = bodies_checked;
    *back = bodies_back;
}

// fn's check is over: a recording its generation did not end (no code made) is dropped.
void codegen_check_end(SymId fn)
{
    if (rec.on && rec.fn == fn)
    {
        rec.on = 0;
    }
}

// Is fn a literal of the function being recorded?
static int rec_holds(SymId fn)
{
    return rec.on && rec.fn && sema_literal_owner(fn) == rec.fn;
}

// No recording under way, or fn's own.
static int rec_free_for(SymId fn)
{
    return !rec.on || rec.fn == fn;
}
