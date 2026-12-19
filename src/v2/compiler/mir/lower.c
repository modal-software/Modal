// lower.c (v2): checked tree -> MIR, one function at a time.
//
// Semantics are those of the C backend's output, exactly: an operation of a sized type is done
// in that type; a literal keeps its exact value; an operation on literals only is done in C's
// own types; / and comparisons are done in C's common type of the (promoted) operands; `and` and
// `or` short-circuit. The machine-code backends were tested against the C backend on random
// programs with this lowering (see docs/context.md, 13.2).
//
// Done here, once for every target (the cheap half of what an optimizing JIT does):
//   - constant folding: an expression of literals becomes one constant
//   - immediate operands: `x + 1` is one instruction, not a constant and an addition
//   - results are computed where they are needed: into the local a definition names, into the
//     return slot, into a call's argument slot, instead of into a temporary and then copied
//   - the frame layout is final before any code is generated, so a backend never backpatches
//     frame offsets
#include <stdlib.h>
#include "v2/compiler/ast/visitor.h"
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/sema/order.h"
#include <string.h>

// A function's locals: no limit (512 was fatal). Two pools, grown as needed: one for a lowering
// and one for a lowering nested in it (mir_nest_begin), whose L is a copy that must not write
// over the caller's.
typedef struct
{
    NameId name;
    MirSlot slot;
    uint8_t ref; // the slot holds the address of the value (an array parameter); LOCAL_FIELDS
} LowerLocal;

typedef struct LocalSlot
{
    NameId name; // 0: empty
    uint32_t at; // 1 + the index of the latest local of the name; 0: none
} LocalSlot;
static LowerLocal *local_pool[2];
static uint32_t local_pool_cap[2];
#define MAX_TRACKED 8192 // slots whose "is a local" bit is kept; beyond, results are copied

#define SLOT_PERM 0x80000000u // constructor values: perm_base + k
#define SLOT_WIN 0x40000000u  // the call window: frame_size + i
#define SLOT_KIND (SLOT_PERM | SLOT_WIN)

typedef struct
{
    Unit *u;
    MirFunc *f;
    int errors;
    uint32_t top, max_top, perm;
    // `[n]T` locals (R58): each one's (address, bytes), a pair of permanent slots, given back by
    // local_give at every return (give_heap) and when its block ends. All of the function's in
    // heap_all; those of the blocks being lowered, the first nheap.
    MirSlot heap_all[64];
    uint32_t nheap_all, nheap;
    LowerLocal *locals; // local_pool[pool], or NULL until the first local
    uint32_t locals_cap;
    int pool;
    int nlocals;
    NodeId rest_of, rest; // the statement being lowered in a block, and the ones after it
    int has_self;   // slot 0 holds self (a reference)
    int struct_abi; // a parameter or the result is a struct value: never inlined
    int fails;      // the function says `, error`: its error is the slot after its value
    int gives_nil;  // ... says `, nil`: the slot after its value is 1 for nil
    int two;        // either: the result has that slot
    NodeId handled_call;  // `n, e := f()`: the call whose error the binding takes
    NodeId guard_call;    // and the call that is a boundary (a panic below comes back to it)
    MirSlot handled_error; // and that error, once the call is lowered
    struct Fork *fork;     // the fork whose branch is being lowered, when its failure is kept
    struct Hold *hold;     // the place being found twice, with the parts computed once (R89)
    int loops;      // in a loop (the function calls itself, or a `for`): larger bodies are inlined
    int for_compiler; // lowered for the compiler to run (comptime.c): descriptors are its own
    int tainted;      // it holds a variable nobody writes as a constant: not kept for inlining (global_constant)
    TypeId ret;
    uint8_t is_local[MAX_TRACKED];
    // past LOCALS_BY_WALK locals: name -> latest local (local_index). Last, as it is rarely
    // read: the fields above keep their offsets from &L
    struct LocalSlot *lmap;
    uint32_t lmap_cap, lmap_used;
} Lower;

static Lower L;

// ---- module-level variables -------------------------------------------------------------------
//
// A module-level variable (`u8 hits`, `u64 total = 1000`) has no bytes in the binary: it lives
// at the bottom of the value stack, reached through the runtime context, and main starts by
// writing the initial values of all of them.

static uint32_t *global_of; // per symbol: index + 1, or 0
static size_t global_cap;
static uint32_t nglobals;

uint32_t mir_global_count(void)
{
    return nglobals;
}

// Is this symbol a module-level variable (and not a constant that folds)? Its initializer, if
// any, goes to *init (a node of its own file).
static int is_global(SymId s, NodeId *init)
{
    if (!s || SYM(s)->kind != SYM_CONST || SYM(s)->owner)
    {
        return 0;
    }
    const Unit *home = &cx.units[SYM(s)->unit];
    const AstNode *decl = NODE(home, SYM(s)->decl);
    if (decl->kind != AST_FIELD_DECL || !(decl->flags & AST_F_MUT))
    {
        return 0;
    }
    *init = decl->b;
    return 1;
}

// A module-level struct variable is a block of global slots holding the struct in its layout, as
// a frame holds one: it has an address (GADDR), so a method called on it, or a pointer to it,
// reaches the variable itself, and every backend reads and writes it as memory. (It was a slot
// per scalar field, with no address: a method got a copy, and a method that also used the
// variable by name lost a write; study §5.11.)
static uint32_t slots_of(TypeId t);
static int is_dyn(TypeId t);
static uint64_t field_offset(SymId field);
static uint32_t global_index(SymId s);

// The place an expression names inside a module-level struct variable (`g`, `g.a`, `g.a.x`,
// `util.g.x`): its variable and the byte offset in it. 0 if it is not one.
static int global_path(NodeId id, SymId *var, uint32_t *leaf)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    SymId s = u->refs ? u->refs[id] : 0;
    NodeId init;
    if (s && is_global(s, &init) && type_kind(sema_value_type(&cx.units[SYM(s)->unit], s)) == T_STRUCT)
    {
        *var = s;
        *leaf = 0;
        return 1;
    }
    if (n->kind == AST_SELECTOR && s && SYM(s)->kind == SYM_FIELD && global_path(n->a, var, leaf))
    {
        *leaf += (uint32_t)field_offset(s);
        return 1;
    }
    return 0;
}

// A value of type t between a module-level variable (at byte goff) and an address (+ off).
static void global_store_fields(SymId var, uint32_t goff, MirSlot src, uint32_t off, TypeId t);
static void global_load_fields(SymId var, uint32_t goff, MirSlot dst, uint32_t off, TypeId t);
static MirSlot global_addr(SymId var, uint32_t off);

static uint32_t global_index(SymId s)
{
    if (global_cap < cx.syms.cap)
    {
        size_t cap = cx.syms.cap;
        uint32_t *grown = (uint32_t *)arena_alloc(cap * sizeof(uint32_t));
        memset(grown, 0, cap * sizeof(uint32_t));
        if (global_cap)
        {
            memcpy(grown, global_of, global_cap * sizeof(uint32_t));
        }
        global_of = grown;
        global_cap = cap;
    }
    if (!global_of[s])
    {
        TypeId t = sema_value_type(&cx.units[SYM(s)->unit], s);
        global_of[s] = nglobals + 1;
        nglobals += type_kind(t) == T_STRUCT || is_dyn(t) ? slots_of(t) : 1; // a struct: its block; a []u8: two
    }
    if (product_recording()) // its slot is in the code: numbered as lowerings first ask (F2)
    {
        product_log(PL_GLOBAL, s, global_of[s] - 1, 0);
    }
    return global_of[s] - 1;
}

uint32_t mir_global_slot(SymId s)
{
    return global_index(s);
}

// ---- inlining ---------------------------------------------------------------------------------
//
// A small function (a few instructions, no call, one return at its end) is kept, and a call to
// it made later is replaced by its body (the JIT's inlining, done ahead of time). The body works
// on the call window, which is exactly the frame a real call would give it, so the arguments
// are already where it reads them and its result is where the caller takes it.
#define INLINE_MAX 16
// A function that loops (it calls itself), and the body of a `for`, inline bodies up to this size: the call it saves is
// paid on every turn there, and its code is written once. Elsewhere the larger limit grew code
// (structs 3,016 -> 7,228 B) and the compiler's time (big emit +19%) for nothing measurable.
#define INLINE_LOOP_MAX 32

typedef struct
{
    MirInst *code;
    uint32_t n;
    MirString *strings;
    uint32_t nstrings;
    uint32_t nlabels;
    uint64_t hash; // of all of the above: what a product that inlines it logs (F2)
} Inlinable;

static uint64_t inline_hash_of(const Inlinable *k)
{
    uint64_t h = hash_bytes(&k->nlabels, 4, k->n + 0x1A);
    for (uint32_t i = 0; i < k->n; i++) // field by field: a MirInst's padding is not defined
    {
        const MirInst *in = &k->code[i];
        uint64_t w[3] = {in->op | (uint64_t)in->sub << 8 | (uint64_t)in->var << 16 | (uint64_t)in->d << 32,
                         in->a | (uint64_t)in->b << 32, in->imm};
        h = hash_bytes(w, sizeof(w), h);
    }
    for (uint32_t i = 0; i < k->nstrings; i++)
    {
        uint64_t w[2] = {k->strings[i].len, k->strings[i].panic};
        h = hash_bytes(k->strings[i].bytes, k->strings[i].len, hash_bytes(w, sizeof(w), h));
    }
    return h ? h : 1;
}

static Inlinable **inlinable; // per symbol; NULL: not small, or not lowered yet
static size_t inlinable_cap;

static void keep_if_small(const MirFunc *f)
{
    if (f->n > INLINE_LOOP_MAX || L.errors || L.struct_abi || L.tainted)
    {
        return;
    }
    for (size_t i = 0; i < f->n; i++)
    {
        uint8_t op = f->code[i].op;
        if (op == MIR_CALL || op == MIR_ADDR || op == MIR_ZERO || op == MIR_MOVE || op == MIR_LOADN || (op == MIR_RET && f->code[f->n - 1].op != MIR_RET))
        {
            return; // (a return before the end, each arm's, becomes a jump to the end when spliced)
        }
    }
    if (inlinable_cap < cx.syms.size)
    {
        size_t cap = inlinable_cap;
        Inlinable **grown = (Inlinable **)arena_alloc(cx.syms.cap * sizeof(Inlinable *));
        memset(grown, 0, cx.syms.cap * sizeof(Inlinable *));
        if (cap)
        {
            memcpy(grown, inlinable, cap * sizeof(Inlinable *));
        }
        inlinable = grown;
        inlinable_cap = cx.syms.cap;
    }
    // One allocation of the exact size: the header, then the instructions (no final return).
    Inlinable *k = (Inlinable *)arena_alloc(sizeof(Inlinable) + (f->n - 1) * sizeof(MirInst));
    k->n = (uint32_t)f->n - 1;
    k->code = (MirInst *)(k + 1);
    memcpy(k->code, f->code, k->n * sizeof(MirInst));
    k->nstrings = (uint32_t)f->nstrings;
    k->strings = NULL;
    if (f->nstrings)
    {
        k->strings = (MirString *)arena_alloc(f->nstrings * sizeof(MirString));
        for (size_t i = 0; i < f->nstrings; i++)
        {
            uint8_t *bytes = (uint8_t *)arena_alloc(f->strings[i].len + 1);
            memcpy(bytes, f->strings[i].bytes, f->strings[i].len);
            k->strings[i] = (MirString){bytes, f->strings[i].len, f->strings[i].panic};
        }
    }
    k->nlabels = f->nlabels;
    k->hash = inline_hash_of(k);
    inlinable[f->sym] = k;
}

static MirInst *inst(uint8_t op);
static void self_loops(MirFunc *f);
static int inst_writes(const MirInst *in, MirSlot s);

// ---- tail calls -------------------------------------------------------------------------------
//
// `return g(...)` as the last thing a function does, `call g; copy s0.. = window; ret`, becomes
// one MIR_CALL_TAIL: g runs in this function's frame and returns to this function's caller, so
// a recursion through tail calls (every loop of Modal: a clause that calls its function again,
// a clause falling through to the next) runs in constant stack, in every backend.
// Not when an address into the frame can outlive the call (address_leaves): g's frame takes this
// one's place, and the address would point into it.

// Bits of a set of slots.
#define SET_WORDS(n) (((size_t)(n) + 63) / 64)
#define SET_HAS(set, s) ((set)[(s) / 64] >> ((s) % 64) & 1)

// The slots of a frame that hold an address: a bit each, at the place number[slot] gives it.
#define NO_BIT UINT32_MAX // the slot never holds one
typedef struct
{
    const uint32_t *number;
    uint64_t *set;
    uint32_t n; // slots of the frame
} Held;

static int holds(const Held *h, MirSlot s)
{
    return s < h->n && h->number[s] != NO_BIT && SET_HAS(h->set, h->number[s]);
}

static void hold(const Held *h, MirSlot s, int yes)
{
    uint32_t at = h->number[s];
    if (at != NO_BIT)
    {
        uint64_t bit = (uint64_t)1 << (at % 64);
        h->set[at / 64] = yes ? h->set[at / 64] | bit : h->set[at / 64] & ~bit;
    }
}

// What `now` knows reaches the label too: added to what other ways there brought. 1: it grew.
static int reach_label(uint64_t *at, const uint64_t *now, size_t words)
{
    int grew = 0;
    for (size_t w = 0; w < words; w++)
    {
        uint64_t all = at[w] | now[w];
        grew |= all != at[w];
        at[w] = all;
    }
    return grew;
}

// Is what an instruction writes an address, or made from one?
// `count`: how many slots it writes from in->d on.
static int makes_address(const MirInst *in, const Held *h, uint32_t *count)
{
    *count = 1;
    switch (in->op)
    {
    case MIR_ADDR:
        return 1;
    case MIR_BIN: // (a comparison of addresses is a number)
        return in->sub < MB_EQ && (holds(h, in->a) || holds(h, in->b));
    case MIR_COPY:
    case MIR_BINI:
    case MIR_NEG:
    case MIR_NORM:
        return (in->op != MIR_BINI || in->sub < MB_EQ) && holds(h, in->a);
    case MIR_MOVE:
        *count = (uint32_t)in->imm;
        for (uint32_t k = 0; k < *count; k++)
        {
            if (holds(h, in->a + k))
            {
                return 1;
            }
        }
        return 0;
    default:
        return 0;
    }
}

// Does instruction `in` send an address out of f's slots?
static int sends_address(const MirInst *in, const Held *h, const uint64_t *memory)
{
    if (in->op == MIR_STORE || in->op == MIR_GSTORE)
    {
        return holds(h, in->op == MIR_STORE ? in->b : in->a);
    }
    uint32_t count;
    if (!makes_address(in, h, &count))
    {
        return 0;
    }
    for (uint32_t k = 0; k < count; k++)
    {
        // the window (a call's argument), or a block reached through an address
        if (in->d + k >= h->n || SET_HAS(memory, in->d + k))
        {
            return 1;
        }
    }
    return 0;
}

// What is known at each label, in the code's order. A label that only jumps before it reach needs
// its set from the first of them to the label; one that a jump after it reaches (a loop) keeps
// it. So a function with thousands of labels holds a few sets at a time.
typedef struct
{
    uint64_t *rows; // `words` each
    size_t words;
    uint32_t nrows, cap;
    uint32_t *of;   // by label: its row + 1, or 0
    uint32_t *free; // rows given back, free[0..nfree): `cap` long
    uint32_t nfree;
} LabelSets;

// The label's row, taken when it has none; NULL: no memory.
static uint64_t *label_set(LabelSets *l, uint32_t label)
{
    if (!l->of[label])
    {
        uint32_t row = l->nfree ? l->free[--l->nfree] : l->nrows;
        if (row == l->cap)
        {
            uint32_t cap = l->cap ? l->cap * 2 : 16;
            uint64_t *rows = (uint64_t *)realloc(l->rows, cap * l->words * sizeof(uint64_t));
            l->rows = rows ? rows : l->rows;
            uint32_t *given = rows ? (uint32_t *)realloc(l->free, cap * sizeof(uint32_t)) : NULL;
            if (!given)
            {
                return NULL;
            }
            l->free = given;
            l->cap = cap;
        }
        l->nrows += row == l->nrows;
        memset(l->rows + row * l->words, 0, l->words * sizeof(uint64_t));
        l->of[label] = row + 1;
    }
    return l->rows + (l->of[label] - 1) * l->words;
}

// Can the address of a slot of f's frame be anywhere but in f's own slots: given to a call, or
// written to memory (a block that has an address counts)? Read through, an address goes nowhere.
// Two steps. First without order: the slots that hold an address at any time; when not even
// those send one out, the answer is no. Then in the code's order, with those slots only: a slot
// holds an address from the write that puts it there to the next write, so a slot used again for
// a number is a number; at a label, what any way there brings. With loops, the code is read again
// until no loop's label learns more. With no memory, 1: the calls stay calls.
static int address_leaves(const MirFunc *f)
{
    int any = 0;
    for (size_t i = 0; i < f->n && !any; i++)
    {
        any = f->code[i].op == MIR_ADDR;
    }
    if (!any)
    {
        return 0;
    }
    uint32_t n = f->frame_size;
    size_t words = SET_WORDS(n);
    uint64_t *memory = (uint64_t *)calloc(2 * words + 1, sizeof(uint64_t));
    uint32_t *number = (uint32_t *)malloc(((size_t)n + 1) * sizeof(uint32_t));
    uint32_t *at = (uint32_t *)calloc((size_t)f->nlabels + 1, sizeof(uint32_t)); // a label's place
    LabelSets labels = {.of = (uint32_t *)calloc((size_t)f->nlabels + 1, sizeof(uint32_t))};
    int leaves = 1;
    if (!memory || !number || !at || !labels.of)
    {
        goto done;
    }
    Held h = {number, memory + words, n};
    for (uint32_t s = 0; s < n; s++)
    {
        number[s] = s;
    }
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op == MIR_LABEL)
        {
            at[in->imm] = (uint32_t)i;
        }
        for (uint64_t k = 0; in->op == MIR_ADDR && k < in->imm && in->a + k < n; k++)
        {
            memory[(in->a + k) / 64] |= (uint64_t)1 << ((in->a + k) % 64);
        }
    }
    for (int grew = 1; grew;)
    {
        grew = 0;
        for (size_t i = 0; i < f->n; i++)
        {
            const MirInst *in = &f->code[i];
            uint32_t count;
            if (!makes_address(in, &h, &count))
            {
                continue;
            }
            for (uint32_t k = 0; k < count && in->d + k < n; k++)
            {
                grew |= !holds(&h, in->d + k);
                hold(&h, in->d + k, 1);
            }
        }
    }
    leaves = 0;
    for (size_t i = 0; i < f->n && !leaves; i++)
    {
        leaves = sends_address(&f->code[i], &h, memory);
    }
    if (!leaves)
    {
        goto done;
    }
    uint32_t held = 0;
    for (uint32_t s = 0; s < n; s++)
    {
        number[s] = SET_HAS(h.set, s) ? held++ : NO_BIT;
    }
    labels.words = SET_WORDS(held);
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (MIR_BRANCHES(in) && at[in->imm] < i)
        {
            at[in->imm] = UINT32_MAX; // a loop's label: its set stays
            if (!label_set(&labels, in->imm))
            {
                goto done;
            }
        }
    }
    leaves = 0;
    for (int grew = 1; grew && !leaves;)
    {
        grew = 0;
        memset(h.set, 0, words * sizeof(uint64_t));
        for (size_t i = 0; i < f->n && !leaves; i++)
        {
            const MirInst *in = &f->code[i];
            if (in->op == MIR_LABEL)
            {
                if (!labels.of[in->imm])
                {
                    continue; // no jump reaches it
                }
                uint64_t *set = label_set(&labels, in->imm);
                reach_label(h.set, set, labels.words);
                if (at[in->imm] == UINT32_MAX)
                {
                    memcpy(set, h.set, labels.words * sizeof(uint64_t));
                }
                else
                {
                    labels.free[labels.nfree++] = labels.of[in->imm] - 1;
                    labels.of[in->imm] = 0;
                }
                continue;
            }
            if (MIR_BRANCHES(in))
            {
                uint64_t *set = label_set(&labels, in->imm);
                if (!set)
                {
                    leaves = 1;
                    break;
                }
                // (a loop entered by a jump further up is read in this same pass: what is new
                // for it also counts as grown, and costs one more pass, never a wrong answer)
                grew |= reach_label(set, h.set, labels.words) && at[in->imm] == UINT32_MAX;
            }
            if (MIR_NO_FALLTHROUGH(in))
            {
                memset(h.set, 0, labels.words * sizeof(uint64_t));
                continue;
            }
            leaves = sends_address(in, &h, memory);
            uint32_t count;
            int from = makes_address(in, &h, &count);
            if (in->op == MIR_ADDR || in->op == MIR_MOVE || inst_writes(in, in->d))
            {
                for (uint32_t k = 0; k < count && in->d + k < n; k++)
                {
                    hold(&h, in->d + k, from);
                }
            }
        }
    }
done:
    free(labels.rows);
    free(labels.free);
    free(labels.of);
    free(at);
    free(number);
    free(memory);
    return leaves;
}

// Does the code from k on return at once (labels passed over, jumps followed)? A call there is the
// function's last act: in an arm that returns, `call; L: ret` and `call; jump L ... L: ret` too.
static int returns_at(const MirFunc *f, size_t k)
{
    for (int hops = 0; hops < 8 && k < f->n; hops++)
    {
        while (k < f->n && f->code[k].op == MIR_LABEL)
        {
            k++;
        }
        if (k >= f->n)
        {
            return 0;
        }
        if (f->code[k].op == MIR_RET)
        {
            return 1;
        }
        if (f->code[k].op != MIR_JUMP)
        {
            return 0;
        }
        uint32_t target = f->code[k].imm;
        size_t at = f->n;
        for (size_t j = 0; j < f->n; j++)
        {
            if (f->code[j].op == MIR_LABEL && f->code[j].imm == target)
            {
                at = j;
                break;
            }
        }
        k = at;
    }
    return 0;
}

static void mark_tail_calls(MirFunc *f)
{
    int asked = 0; // address_leaves, once: only a function with such a call pays for it
    size_t to = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        MirInst in = f->code[i];
        f->code[to++] = in;
        if (in.op != MIR_CALL || in.sub || !SYM(in.imm)->decl || i + 1 >= f->n)
        {
            continue;
        }
        uint32_t r = 0, after = 0; // the result's slots, and the instructions that copy them
        const MirInst *mv = &f->code[i + 1];
        if (mv->op == MIR_MOVE && mv->d == 0 && mv->a == f->frame_size && mv->imm == f->ret_slots &&
            i + 2 < f->n)
        {
            r = f->ret_slots; // a big result: one block copy
            after = 1;
        }
        while (!after && r < f->ret_slots && i + 1 + r < f->n && f->code[i + 1 + r].op == MIR_COPY && f->code[i + 1 + r].d == r &&
               f->code[i + 1 + r].a == f->frame_size + r)
        {
            r++;
        }
        after = after ? 1 : r;
        if (r < f->ret_slots || i + 1 + after >= f->n || !returns_at(f, i + 1 + after))
        {
            continue;
        }
        if (!asked && address_leaves(f)) // (nothing before this call changed: f is whole)
        {
            return;
        }
        asked = 1;
        uint32_t params = mir_param_slots((SymId)in.imm);
        MirInst *t = &f->code[to - 1];
        t->sub = MIR_CALL_TAIL;
        t->b = params; // the slots to move from the window to the frame's start
        if (f->code[i + 1 + after].op == MIR_RET)
        {
            i += 1 + after; // the copies of the result and the return are the callee's now
        }
        else
        {
            i += after; // the copies are the callee's; the labels after stay (other paths reach them)
        }
    }
    f->n = to;
    self_loops(f);
}

// A tail call of the function to itself is a loop: the arguments move from the window to the
// parameters, and the code goes on at a label before the first instruction. No frame is made
// again and nothing is saved again: in registers, a loop like any other (the native backends'
// allocator sees the branch back). The new code is in the region of the function being lowered.
static int inst_writes(const MirInst *in, MirSlot s);

// Does `in` read slot s of its function? (Conservative: a block it covers counts.)
static int slot_read(const MirFunc *f, const MirInst *in, MirSlot s)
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
    case MIR_ADDR:
    case MIR_ZERO:
    case MIR_MOVE:
        return s >= in->a && s < in->a + in->imm;
    case MIR_LOADN:
        return in->a == s;
    case MIR_CALL:
        return s >= f->frame_size;
    case MIR_RET:
        return s < f->ret_slots;
    default:
        return 0;
    }
}

// A loop's parameter the body never reads (a type given while compiling, which the specialization
// already knows; an argument passed on unchanged and never used): its next value is not moved in,
// and what computed it for the window just before the jump goes too. (A clause with a next clause
// reads every parameter on its miss path, so it keeps them all.)
static void drop_unread_loop_params(MirFunc *f, MirInst *code, size_t n, uint32_t params, const uint8_t *unread)
{
    for (size_t i = 0; i < n; i++)
    {
        if (!(MIR_IS_TAIL(&code[i]) && code[i].imm == f->sym))
        {
            continue;
        }
        for (uint32_t j = 0; j < params; j++)
        {
            if (!unread[j])
            {
                continue;
            }
            MirSlot w = f->frame_size + j; // the window slot the call takes it from
            for (size_t k = i; k-- > 0;)
            {
                const MirInst *in = &code[k];
                if (in->op == MIR_LABEL || MIR_BRANCHES(in) || MIR_ENDS(in) || slot_read(f, in, w))
                {
                    break;
                }
                if (in->d == w && inst_writes(in, w))
                {
                    code[k].op = MIR__COUNT; // removed below
                    break;
                }
            }
        }
    }
}

// After drop_unread_loop_params: a value nothing reads any more (the constant a dropped window
// slot was copied from) goes, and in turn what only it read. The function's frame slots only: the
// window is read by calls, the result by the return, an addressed block through its address.
static void drop_dead_values(MirFunc *f)
{
    uint32_t nslots = f->frame_size;
    uint32_t *nreads = (uint32_t *)region_push(REGION_MIR, ((nslots + 1) * sizeof(uint32_t) + 7) & ~(size_t)7);
    memset(nreads, 0, (nslots + 1) * sizeof(uint32_t));
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op == MIR_LOADN)
        {
            for (uint64_t k = 0; k < in->imm && in->d + k < nslots; k++)
            {
                nreads[in->d + k] = UINT32_MAX / 2; // never dropped (the block it writes)
            }
            if (in->a < nslots)
            {
                nreads[in->a] = UINT32_MAX / 2;
            }
            continue;
        }
        if (in->op == MIR_ADDR || in->op == MIR_ZERO || in->op == MIR_MOVE)
        {
            for (uint64_t k = 0; k < in->imm && in->a + k < nslots; k++)
            {
                nreads[in->a + k] = UINT32_MAX / 2; // never dropped
            }
            continue;
        }
        MirSlot ops[2] = {in->a, in->b};
        for (int o = 0; o < 2; o++)
        {
            if (ops[o] < nslots && (o == 0 || in->op == MIR_BIN || in->op == MIR_STORE) && slot_read(f, in, ops[o]))
            {
                nreads[ops[o]]++;
            }
        }
    }
    for (uint32_t s = 0; s < f->ret_slots && s < nslots; s++)
    {
        nreads[s] = UINT32_MAX / 2;
    }
    int changed = 1;
    for (int pass = 0; changed && pass < 8; pass++)
    {
        changed = 0;
        for (size_t i = f->n; i-- > 0;)
        {
            MirInst *in = &f->code[i];
            if (in->op == MIR__COUNT || in->op == MIR_ADDR || in->d >= nslots || nreads[in->d] ||
                !inst_writes(in, in->d) || (in->op == MIR_LOAD && in->sub == MIR_MEM_DEVICE))
            {
                continue;
            }
            MirSlot ops[2] = {in->a, in->b};
            for (int o = 0; o < 2; o++)
            {
                if (ops[o] < nslots && (o == 0 || in->op == MIR_BIN) && slot_read(f, in, ops[o]) && nreads[ops[o]])
                {
                    nreads[ops[o]]--;
                }
            }
            in->op = MIR__COUNT;
            changed = 1;
        }
    }
    size_t to = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        if (f->code[i].op != MIR__COUNT)
        {
            f->code[to++] = f->code[i];
        }
    }
    f->n = to;
}

// Does the return at i read slot s as its result? Not when its block writes s first.
static int ret_reads(const MirFunc *f, size_t i, MirSlot s)
{
    if (s >= f->ret_slots)
    {
        return 0;
    }
    for (size_t k = i; k-- > 0;)
    {
        const MirInst *in = &f->code[k];
        if (in->op == MIR_LABEL && k > 0 && (MIR_ENDS(&f->code[k - 1]) || f->code[k - 1].op == MIR_JUMP))
        {
            int target = 0; // reached only by a branch to it: none, and the return is never run
            for (size_t j = 0; j < f->n && !target; j++)
            {
                target = MIR_BRANCHES(&f->code[j]) && f->code[j].imm == in->imm;
            }
            if (!target)
            {
                return 0;
            }
        }
        if (in->op == MIR_LABEL || MIR_BRANCHES(in) || MIR_ENDS(in) || slot_read(f, in, s))
        {
            return 1;
        }
        if (inst_writes(in, s))
        {
            return 0;
        }
    }
    return 1;
}

// How far back settle_loop_args looks for what computed an argument: it costs at most this much
// for each parameter of each jump back.
#define SETTLE_REACH 256

// Does `in` write slot s? Blocks of slots, and a call's window (its result comes back there), count.
static int slot_written(const MirFunc *f, const MirInst *in, MirSlot s)
{
    switch (in->op)
    {
    case MIR_MOVE:
    case MIR_LOADN:
        return s >= in->d && s < in->d + in->imm;
    case MIR_ZERO:
        return s >= in->a && s < in->a + in->imm;
    case MIR_CALL:
        return s >= f->frame_size;
    default:
        return inst_writes(in, s);
    }
}

// The instruction that runs right before the one at k, or SIZE_MAX when there can be more than one
// or none. Code passed over on the way (`jnz L; <a trap>; L:`, which never comes to L) leaves the
// loop: it must not read s either, or SIZE_MAX.
static size_t runs_before(const MirFunc *f, const uint32_t *targets, size_t k, MirSlot s)
{
    if (k == 0 || MIR_NO_FALLTHROUGH(&f->code[k - 1]))
    {
        return SIZE_MAX; // (a label is passed over below, with the code before it)
    }
    k--;
    const MirInst *in = &f->code[k];
    if (in->op != MIR_LABEL)
    {
        return k;
    }
    if (targets[in->imm] == 0)
    {
        return k;
    }
    if (targets[in->imm] != 1 || k == 0 || !MIR_ENDS(&f->code[k - 1]))
    {
        return SIZE_MAX;
    }
    for (size_t j = k; j-- > 0;)
    {
        const MirInst *b = &f->code[j];
        if (MIR_BRANCHES(b))
        {
            return b->imm == in->imm && b->op != MIR_JUMP ? j : SIZE_MAX;
        }
        if (b->op == MIR_LABEL || slot_read(f, b, s))
        {
            return SIZE_MAX;
        }
    }
    return SIZE_MAX;
}

// A jump back first moves the arguments from the window to the parameters: `w = a + b; ...;
// p = w`. One of the two goes when the value can be computed in p itself:
//   where it is, if nothing between reads p's old value (`p = a + b; ...`), or
//   where it is moved, if what it reads is the same there (`...; p = a + b`)
// Both are checked on the code as it is by then, so one argument never takes what another reads.
static void settle_loop_args(MirFunc *f, uint32_t params)
{
    uint32_t *targets = (uint32_t *)region_push(REGION_MIR, (f->nlabels * sizeof(uint32_t) + 8) & ~(size_t)7);
    memset(targets, 0, f->nlabels * sizeof(uint32_t));
    for (size_t i = 0; i < f->n; i++)
    {
        if (MIR_BRANCHES(&f->code[i]))
        {
            targets[f->code[i].imm]++;
        }
    }
    uint32_t top = (uint32_t)f->code[0].imm;
    for (size_t i = 0; i < f->n; i++)
    {
        if (f->code[i].op != MIR_JUMP || f->code[i].imm != top)
        {
            continue;
        }
        size_t first = i;
        while (first > 0 && f->code[first - 1].op == MIR_COPY && f->code[first - 1].d < params &&
               f->code[first - 1].a == f->frame_size + f->code[first - 1].d)
        {
            first--;
        }
        for (size_t c = first; c < i; c++)
        {
            MirSlot p = f->code[c].d, w = f->code[c].a;
            int here = 1, moved = 1; // is the first way, the second way, still possible?
            size_t k = runs_before(f, targets, c, w), passed[SETTLE_REACH];
            uint32_t n = 0;
            for (; k != SIZE_MAX && n < SETTLE_REACH; k = runs_before(f, targets, k, w))
            {
                const MirInst *in = &f->code[k];
                if (slot_written(f, in, w) || slot_read(f, in, w))
                {
                    break;
                }
                here &= !slot_read(f, in, p) && !slot_written(f, in, p);
                passed[n++] = k;
            }
            if (k == SIZE_MAX || n == SETTLE_REACH || !inst_writes(&f->code[k], w) || f->code[k].d != w)
            {
                continue;
            }
            MirInst *def = &f->code[k];
            int pure = def->op == MIR_COPY || def->op == MIR_CONST || def->op == MIR_NEG || def->op == MIR_NOT ||
                       def->op == MIR_NORM || ((def->op == MIR_BIN || def->op == MIR_BINI) && def->sub != MB_DIV);
            if (!pure && def->op != MIR_LOAD && def->op != MIR_GLOAD && def->op != MIR_BIN && def->op != MIR_BINI)
            {
                continue; // (a call's result, a block of slots: not one place of its own)
            }
            for (uint32_t j = 0; j < n && moved; j++)
            {
                const MirInst *in = &f->code[passed[j]];
                moved = !(slot_read(f, def, def->a) && slot_written(f, in, def->a)) &&
                        !(def->op == MIR_BIN && slot_written(f, in, def->b));
            }
            // (the traps passed over read p? then its old value has to be there)
            for (size_t j = k + 1; j < c && here; j++)
            {
                here = !slot_read(f, &f->code[j], p);
            }
            if (here)
            {
                def->d = p;
                f->code[c].op = MIR__COUNT;
            }
            else if (moved && pure)
            {
                f->code[c] = *def;
                f->code[c].d = p;
                def->op = MIR__COUNT;
            }
        }
    }
    size_t to = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op != MIR__COUNT && !(in->op == MIR_COPY && in->d == in->a))
        {
            f->code[to++] = *in;
        }
    }
    f->n = to;
}

// The test that starts a turn, written again where the turn ends (`...; if n != 0 goto body`): one
// branch a turn and not two. Only a short test of plain values, so the copy costs a few bytes.
#define TURN_TEST_MAX 4

static void test_at_the_end(MirFunc *f)
{
    uint32_t top = (uint32_t)f->code[0].imm;
    size_t h = 1; // the branch
    while (h < f->n && h <= TURN_TEST_MAX &&
           (f->code[h].op == MIR_COPY || f->code[h].op == MIR_CONST ||
            ((f->code[h].op == MIR_BIN || f->code[h].op == MIR_BINI) && f->code[h].sub != MB_DIV)))
    {
        h++;
    }
    if (h >= f->n || h == 1 || (f->code[h].op != MIR_JNZ && f->code[h].op != MIR_JZ) || f->code[h].imm == top)
    {
        return;
    }
    size_t turns = 0;
    for (size_t i = h; i < f->n; i++)
    {
        turns += f->code[i].op == MIR_JUMP && f->code[i].imm == top;
    }
    size_t away = h; // where the branch goes
    while (away < f->n && !(f->code[away].op == MIR_LABEL && f->code[away].imm == f->code[h].imm))
    {
        away++;
    }
    uint32_t out = f->nlabels++; // after the branch: where the last turn goes
    MirInst *code = (MirInst *)region_push(REGION_MIR, (f->n + 1 + turns * h) * sizeof(MirInst));
    size_t n = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        MirInst in = f->code[i];
        if (i > h && in.op == MIR_JUMP && in.imm == top)
        {
            memcpy(code + n, f->code + 1, h * sizeof(MirInst));
            n += h;
            MirInst *again = &code[n - 1];
            in.imm = out;
            if (i < away) // the branch leaves the loop: turned, it goes on to the next turn
            {
                again->op = again->op == MIR_JZ ? MIR_JNZ : MIR_JZ;
                in.imm = again->imm;
                again->imm = out;
            }
        }
        code[n++] = in;
        if (i == h)
        {
            code[n++] = (MirInst){.op = MIR_LABEL, .imm = out};
        }
    }
    f->code = code;
    f->n = f->cap = n;
}

static void self_loops(MirFunc *f)
{
    size_t extra = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        if (MIR_IS_TAIL(&f->code[i]) && f->code[i].imm == f->sym)
        {
            extra += 1 + f->code[i].b;
        }
    }
    if (!extra)
    {
        return;
    }
    uint32_t params = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        if (MIR_IS_TAIL(&f->code[i]) && f->code[i].imm == f->sym)
        {
            params = f->code[i].b;
        }
    }
    uint8_t *unread = (uint8_t *)region_push(REGION_MIR, (params + 8) & ~(size_t)7); // (whole words: the region does not align)
    memset(unread, 1, params);
    for (size_t i = 0; i < f->n; i++)
    {
        for (uint32_t j = 0; j < params; j++)
        {
            unread[j] &= f->code[i].op == MIR_RET ? !ret_reads(f, i, j) : !slot_read(f, &f->code[i], j);
        }
    }
    drop_unread_loop_params(f, f->code, f->n, params, unread);
    MirInst *code = (MirInst *)region_push(REGION_MIR, (f->n + extra) * sizeof(MirInst));
    uint32_t top = f->nlabels++;
    size_t n = 0;
    code[n++] = (MirInst){.op = MIR_LABEL, .imm = top};
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op == MIR__COUNT)
        {
            continue; // a value only an unread parameter took
        }
        if (!(MIR_IS_TAIL(in) && in->imm == f->sym))
        {
            code[n++] = *in;
            continue;
        }
        uint32_t lo = 0, hi = in->b; // the parameters read again: from lo to hi
        while (lo < hi && unread[lo])
        {
            lo++;
        }
        while (hi > lo && unread[hi - 1])
        {
            hi--;
        }
        if (hi - lo > MOVE_MIN) // a big struct parameter: one block copy (ascending, as below)
        {
            code[n++] = (MirInst){.op = MIR_MOVE, .d = lo, .a = f->frame_size + lo, .imm = hi - lo};
        }
        for (uint32_t j = lo; j < hi && hi - lo <= MOVE_MIN; j++) // ascending: the window is above the parameters
        {
            if (!unread[j])
            {
                code[n++] = (MirInst){.op = MIR_COPY, .d = j, .a = f->frame_size + j};
            }
        }
        code[n++] = (MirInst){.op = MIR_JUMP, .imm = top};
    }
    f->code = code;
    f->n = f->cap = n;
    settle_loop_args(f, params);
    int any = 0;
    for (uint32_t j = 0; j < params; j++)
    {
        any |= unread[j];
    }
    if (any)
    {
        drop_dead_values(f);
    }
    test_at_the_end(f);
}

// ---- pattern clauses as one function (the native backends) --------------------------------------
//
// Each clause is lowered as its own function, and one whose patterns do not match ends with a
// tail call to the next clause, with the same arguments. A loop in Modal is a clause calling its
// function again, the first clause: through two functions on every turn. So a clause with a next
// one is held (copied out of the region) until the next is lowered, then the two become one
// function: the first's code up to its miss label, then the next's. In that function the
// recursion is a call to itself, which self_loops makes a loop. The next clause is still
// generated on its own as well (nothing calls it any more; machine code drops it).
typedef struct
{
    MirFunc f;     // its code and strings are in the arena
    SymId next;    // the clause it waits for
    size_t miss;   // where its miss path starts: the copies to the window, then the tail call
} HeldClause;

#define MAX_HELD 64
static HeldClause held[MAX_HELD];
static int nheld;

// Is f's last act `copy window <- parameters; tail next` (the miss path mir_lower writes)?
// Returns the index of the first copy, or 0.
static size_t miss_path(const MirFunc *f, SymId next)
{
    uint32_t k = f->param_slots;
    if (f->n < (size_t)k + 2 || !MIR_IS_TAIL(&f->code[f->n - 1]) || f->code[f->n - 1].imm != next ||
        f->code[f->n - 1].b != k)
    {
        return 0;
    }
    size_t at = f->n - 1 - k;
    for (uint32_t j = 0; j < k; j++)
    {
        const MirInst *c = &f->code[at + j];
        if (c->op != MIR_COPY || c->d != f->frame_size + j || c->a != j)
        {
            return 0;
        }
    }
    return f->code[at - 1].op == MIR_LABEL ? at : 0;
}

int mir_clause_hold(const MirFunc *f)
{
    SymId next = f->label ? 0 : sema_next_clause(f->u, f->sym);
    size_t at = next ? miss_path(f, next) : 0;
    if (!at || nheld == MAX_HELD)
    {
        return 0;
    }
    HeldClause *h = &held[nheld++];
    h->f = *f;
    h->f.code = (MirInst *)arena_alloc(f->n * sizeof(MirInst));
    memcpy(h->f.code, f->code, f->n * sizeof(MirInst));
    h->f.cap = f->n;
    h->f.strings = NULL;
    h->f.strings_cap = f->nstrings;
    if (f->nstrings)
    {
        h->f.strings = (MirString *)arena_alloc(f->nstrings * sizeof(MirString));
        for (size_t i = 0; i < f->nstrings; i++)
        {
            uint8_t *bytes = (uint8_t *)arena_alloc(f->strings[i].len + 1);
            memcpy(bytes, f->strings[i].bytes, f->strings[i].len);
            h->f.strings[i] = (MirString){bytes, f->strings[i].len, f->strings[i].panic};
        }
    }
    h->next = next;
    h->miss = at;
    return 1;
}

// The slots of one function placed in a frame of `frame` slots: its window moves up with it.
static MirSlot reframe(MirSlot s, uint32_t from, uint32_t to)
{
    return s >= from ? s - from + to : s;
}

static void reframe_inst(MirInst *in, uint32_t from, uint32_t to)
{
    switch (in->op)
    {
    case MIR_CONST:
    case MIR_STR:
    case MIR_GLOAD:
    case MIR_GADDR:
    case MIR_DESC:
        in->d = reframe(in->d, from, to);
        break;
    case MIR_BIN:
        in->d = reframe(in->d, from, to);
        in->a = reframe(in->a, from, to);
        in->b = reframe(in->b, from, to);
        break;
    case MIR_STORE:
        in->a = reframe(in->a, from, to);
        in->b = reframe(in->b, from, to);
        break;
    case MIR_COPY:
    case MIR_ADDR:
    case MIR_LOAD:
    case MIR_BINI:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_NORM:
    case MIR_MOVE:
    case MIR_LOADN:
        in->d = reframe(in->d, from, to);
        in->a = reframe(in->a, from, to);
        break;
    case MIR_ZERO:
    case MIR_JZ:
    case MIR_JNZ:
    case MIR_GSTORE:
    case MIR_TRAP:
        in->a = reframe(in->a, from, to);
        break;
    case MIR_WRITE:
        if (in->sub != MW_SPACE && in->sub != MW_NL)
        {
            in->a = reframe(in->a, from, to);
        }
        break;
    default: // LABEL, CALL, RET, JUMP: no slot
        break;
    }
}

// The held clause that waits for fn: its place, or nheld.
static int clause_waiting(SymId fn)
{
    int i = 0;
    while (i < nheld && held[i].next != fn)
    {
        i++;
    }
    return i;
}

SymId mir_clause_waiting(SymId fn)
{
    int i = clause_waiting(fn);
    return i < nheld ? held[i].f.sym : 0;
}

void mir_clause_joined(SymId fn)
{
    int i = clause_waiting(fn);
    if (i < nheld)
    {
        held[i] = held[--nheld]; // (as mir_clause_merge takes it out: the same order at the end)
    }
}

int mir_clause_full(void)
{
    return nheld == MAX_HELD;
}

int mir_clause_merge(const MirFunc *g, MirFunc *out)
{
    int i = clause_waiting(g->sym);
    if (i == nheld || g->param_slots != held[i].f.param_slots || g->ret_slots != held[i].f.ret_slots)
    {
        return 0;
    }
    HeldClause h = held[i];
    held[i] = held[--nheld];
    const MirFunc *f = &h.f;
    uint32_t frame = f->frame_size > g->frame_size ? f->frame_size : g->frame_size;
    size_t n = h.miss + g->n;
    MirInst *code = (MirInst *)region_push(REGION_MIR, n * sizeof(MirInst));
    for (size_t k = 0; k < h.miss; k++)
    {
        code[k] = f->code[k];
        reframe_inst(&code[k], f->frame_size, frame);
    }
    for (size_t k = 0; k < g->n; k++)
    {
        MirInst in = g->code[k];
        reframe_inst(&in, g->frame_size, frame);
        if (in.op == MIR_LABEL || MIR_BRANCHES(&in))
        {
            in.imm += f->nlabels;
        }
        else if (in.op == MIR_STR)
        {
            in.imm += f->nstrings;
        }
        code[h.miss + k] = in;
    }
    MirString *strings = NULL;
    size_t nstrings = f->nstrings + g->nstrings;
    if (nstrings)
    {
        strings = (MirString *)region_push(REGION_MIR, nstrings * sizeof(MirString));
        if (f->nstrings) // (a function with none has no array: memcpy is not given NULL)
        {
            memcpy(strings, f->strings, f->nstrings * sizeof(MirString));
        }
        if (g->nstrings)
        {
            memcpy(strings + f->nstrings, g->strings, g->nstrings * sizeof(MirString));
        }
    }
    *out = *f;
    out->code = code;
    out->n = out->cap = n;
    out->strings = strings;
    out->nstrings = out->strings_cap = nstrings;
    out->nlabels = f->nlabels + g->nlabels;
    out->frame_size = frame;
    self_loops(out);
    return 1;
}

int mir_clause_release(MirFunc *out)
{
    if (!nheld)
    {
        return 0;
    }
    *out = held[--nheld].f;
    return 1;
}

// What cannot be lowered is not reported here: the function is left out, and the reason is
// kept. It becomes an error only if the program reaches the function (see MirFunc.fail_*), so
// a library may hold code the backend cannot translate yet as long as it is not used.
static void unsupported(uint32_t tok, const char *what)
{
    if (!L.errors)
    {
        L.f->fail_tok = tok;
        L.f->fail_what = what;
    }
    L.errors++;
}

static MirSlot into(MirSlot r, MirSlot dst);
static MirSlot temp(void);
static int is_temp(MirSlot s);

static const Inlinable *inlinable_for(SymId fn)
{
    const Inlinable *k = fn < inlinable_cap && inlinable[fn] ? inlinable[fn] : NULL;
    if (product_recording()) // whether a callee was lowered before and kept is this run's order
    {
        product_log(PL_INLINE, fn, k ? k->hash : 0, 0);
    }
    return k;
}

uint64_t mir_inline_hash(SymId fn)
{
    return fn < inlinable_cap && inlinable[fn] ? inlinable[fn]->hash : 0;
}

// A body as bytes, for the cache (F2): its counts, its instructions field by field, then each
// string's length, panic and bytes. ref: the index a called function is written as (NULL: as it is).
static size_t body_write(const Inlinable *k, uint32_t (*ref)(SymId), uint8_t **out)
{
    size_t len = 12 + (size_t)k->n * 24;
    for (uint32_t i = 0; i < k->nstrings; i++)
    {
        len += 16 + k->strings[i].len;
    }
    uint8_t *b = (uint8_t *)malloc(len);
    if (!b)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    uint32_t head[3] = {k->n, k->nstrings, k->nlabels};
    memcpy(b, head, 12);
    size_t at = 12;
    for (uint32_t i = 0; i < k->n; i++)
    {
        const MirInst *in = &k->code[i];
        uint64_t w[3] = {in->op | (uint64_t)in->sub << 8 | (uint64_t)in->var << 16 | (uint64_t)in->d << 32,
                         in->a | (uint64_t)in->b << 32,
                         ref && in->op == MIR_CALL ? ref((SymId)in->imm) : in->imm};
        memcpy(b + at, w, 24);
        at += 24;
    }
    for (uint32_t i = 0; i < k->nstrings; i++)
    {
        uint64_t w[2] = {k->strings[i].len, k->strings[i].panic};
        memcpy(b + at, w, 16);
        memcpy(b + at + 16, k->strings[i].bytes, k->strings[i].len);
        at += 16 + k->strings[i].len;
    }
    *out = b;
    return len;
}

// Such bytes as a body again, in the arena (sym: what body_write's ref gave an index for). 0: they
// are not.
static int body_read(const uint8_t *b, size_t len, SymId (*sym)(uint32_t), Inlinable *k)
{
    uint32_t head[3];
    if (len < 12)
    {
        return 0;
    }
    memcpy(head, b, 12);
    if ((len - 12) / 24 < head[0]) // (0 instructions: a body that only returns, kept too)
    {
        return 0;
    }
    *k = (Inlinable){.n = head[0], .nstrings = head[1], .nlabels = head[2]};
    k->code = (MirInst *)arena_alloc((k->n ? k->n : 1) * sizeof(MirInst));
    size_t at = 12;
    for (uint32_t i = 0; i < k->n; i++)
    {
        uint64_t w[3];
        memcpy(w, b + at, 24);
        at += 24;
        k->code[i] = (MirInst){(uint8_t)w[0], (uint8_t)(w[0] >> 8), (uint8_t)(w[0] >> 16), (MirSlot)(w[0] >> 32),
                               (MirSlot)w[1], (MirSlot)(w[1] >> 32), w[2]};
        if (sym && k->code[i].op == MIR_CALL)
        {
            k->code[i].imm = sym((uint32_t)w[2]);
        }
    }
    if ((len - at) / 16 < k->nstrings)
    {
        return 0;
    }
    k->strings = k->nstrings ? (MirString *)arena_alloc(k->nstrings * sizeof(MirString)) : NULL;
    for (uint32_t i = 0; i < k->nstrings; i++)
    {
        uint64_t w[2];
        if (len - at < 16)
        {
            return 0;
        }
        memcpy(w, b + at, 16);
        if (len - at - 16 < w[0])
        {
            return 0;
        }
        uint8_t *bytes = (uint8_t *)arena_alloc(w[0] + 1);
        memcpy(bytes, b + at + 16, w[0]);
        k->strings[i] = (MirString){bytes, (size_t)w[0], (uint8_t)w[1]};
        at += 16 + w[0];
    }
    return 1;
}

size_t mir_inline_export(SymId fn, uint8_t **out)
{
    const Inlinable *k = fn < inlinable_cap ? inlinable[fn] : NULL;
    *out = NULL;
    return k ? body_write(k, NULL, out) : 0; // (it calls nothing: keep_if_small)
}

int mir_inline_import(SymId fn, const uint8_t *b, size_t len)
{
    if (inlinable_cap < cx.syms.size)
    {
        size_t cap = inlinable_cap;
        Inlinable **grown = (Inlinable **)arena_alloc(cx.syms.cap * sizeof(Inlinable *));
        memset(grown, 0, cx.syms.cap * sizeof(Inlinable *));
        if (cap)
        {
            memcpy(grown, inlinable, cap * sizeof(Inlinable *));
        }
        inlinable = grown;
        inlinable_cap = cx.syms.cap;
    }
    Inlinable *k = (Inlinable *)arena_alloc(sizeof(Inlinable));
    if (!body_read(b, len, NULL, k))
    {
        return 0;
    }
    k->hash = inline_hash_of(k);
    inlinable[fn] = k;
    return 1;
}

// ---- a held clause, for the cache: what the next one is joined with ------------------------------

typedef struct
{
    uint32_t next, miss; // next: an index, as a called function's
    uint32_t frame_size, param_slots, ret_slots, returns;
} HeldHead; // then its body (body_write)

size_t mir_clause_export(uint32_t (*ref)(SymId), uint8_t **out)
{
    const HeldClause *h = &held[nheld - 1];
    const MirFunc *f = &h->f;
    HeldHead head = {ref(h->next), (uint32_t)h->miss, f->frame_size, f->param_slots, f->ret_slots, f->returns};
    Inlinable k = {.code = f->code, .n = (uint32_t)f->n, .strings = f->strings, .nstrings = (uint32_t)f->nstrings,
                   .nlabels = f->nlabels};
    uint8_t *body;
    size_t n = body_write(&k, ref, &body);
    *out = (uint8_t *)realloc(body, sizeof(head) + n);
    if (!*out)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    memmove(*out + sizeof(head), *out, n);
    memcpy(*out, &head, sizeof(head));
    return sizeof(head) + n;
}

static int held_read(SymId fn, const uint8_t *b, size_t len, SymId (*sym)(uint32_t), HeldClause *h)
{
    HeldHead head;
    Inlinable k;
    if (len < sizeof(head))
    {
        return 0;
    }
    memcpy(&head, b, sizeof(head));
    if (!body_read(b + sizeof(head), len - sizeof(head), sym, &k) || head.miss >= k.n || !sym(head.next))
    {
        return 0;
    }
    *h = (HeldClause){.next = sym(head.next), .miss = head.miss};
    h->f = (MirFunc){.u = &cx.units[SYM(fn)->unit], .sym = fn, .code = k.code, .n = k.n, .cap = k.n,
                     .strings = k.strings, .nstrings = k.nstrings, .strings_cap = k.nstrings, .nlabels = k.nlabels,
                     .frame_size = head.frame_size, .returns = (uint8_t)head.returns, .ret_slots = head.ret_slots,
                     .param_slots = head.param_slots};
    return 1;
}

int mir_clause_import(SymId fn, const uint8_t *b, size_t len, SymId (*sym)(uint32_t))
{
    if (nheld == MAX_HELD || !held_read(fn, b, len, sym, &held[nheld]))
    {
        return 0;
    }
    nheld++;
    return 1;
}

static SymId named_sym(uint32_t s)
{
    return s;
}
static SymId (*naming)(uint32_t);
static uint32_t name_index(SymId s) // (an index read as a symbol: the symbol it stands for)
{
    return naming(s);
}

size_t mir_clause_named(const uint8_t *b, size_t len, SymId (*sym)(uint32_t), uint8_t **out)
{
    HeldHead head;
    Inlinable k;
    *out = NULL;
    if (len < sizeof(head) || !body_read(b + sizeof(head), len - sizeof(head), named_sym, &k))
    {
        return 0;
    }
    memcpy(&head, b, sizeof(head));
    head.next = sym(head.next);
    naming = sym;
    uint8_t *body;
    size_t n = body_write(&k, name_index, &body);
    *out = (uint8_t *)malloc(sizeof(head) + n);
    if (!*out)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    memcpy(*out, &head, sizeof(head));
    memcpy(*out + sizeof(head), body, n);
    free(body);
    return sizeof(head) + n;
}

static int body_has_labels(const Inlinable *k)
{
    for (uint32_t i = 0; i < k->n; i++)
    {
        if (k->code[i].op == MIR_LABEL)
        {
            return 1;
        }
    }
    return 0;
}

static int inst_writes(const MirInst *in, MirSlot s)
{
    switch (in->op)
    {
    case MIR_CONST:
    case MIR_COPY:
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
        return in->d == s;
    default:
        return 0;
    }
}

// Splices a kept body in place of a call. Its slots become window slots, except that a
// parameter is read straight from the caller's argument slot until the body first writes it
// (only in straight-line bodies: with a branch, the parameter is copied to its window slot).
// Returns the slot holding the result.
static void place_label(uint32_t label);

static MirSlot splice(const Inlinable *k, const MirSlot *args, int nargs)
{
    MirFunc *f = L.f;
    int branches = body_has_labels(k);
    uint32_t labels = f->nlabels;
    uint32_t done = labels + k->nlabels; // where a return inside the body goes
    f->nlabels += k->nlabels + 1;
    size_t strings = f->nstrings;
    for (uint32_t i = 0; i < k->nstrings; i++)
    {
        if (f->nstrings == f->strings_cap)
        {
            f->strings = (MirString *)region_grow_array(REGION_MIR, f->strings, sizeof(MirString),
                                                        &f->strings_cap, f->nstrings + 1);
        }
        f->strings[f->nstrings++] = k->strings[i];
    }

    uint8_t few[64] = {0}; // parameters the body has written so far (one per argument)
    uint8_t *written = nargs <= 64 ? few : (uint8_t *)calloc((size_t)nargs, 1);
    if (!written)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (int p = 0; p < nargs; p++)
    {
        int ever = 0;
        for (uint32_t i = 0; i < k->n; i++)
        {
            ever |= inst_writes(&k->code[i], (MirSlot)p);
        }
        if (branches && ever)
        {
            into(args[p], SLOT_WIN | (uint32_t)p); // the body sees a copy it may change
            written[p] = 1;
        }
    }

    for (uint32_t i = 0; i < k->n; i++)
    {
        MirInst in = k->code[i];
        MirSlot ops[2] = {in.a, in.b};
        for (int o = 0; o < 2; o++)
        {
            MirSlot s = ops[o];
            ops[o] = s < (MirSlot)nargs && !written[s] ? args[s] : (SLOT_WIN | s);
        }
        if (in.op == MIR_RET) // an arm's return: on to the end of the body
        {
            inst(MIR_JUMP)->imm = done;
            continue;
        }
        MirInst *out = inst(in.op);
        *out = in;
        out->a = ops[0];
        out->b = ops[1];
        out->d = SLOT_WIN | in.d;
        if ((int)in.d < nargs && inst_writes(&in, in.d))
        {
            written[in.d] = 1;
        }
        if (in.op == MIR_LABEL || MIR_BRANCHES(&in))
        {
            out->imm = in.imm + labels;
        }
        else if (in.op == MIR_STR)
        {
            out->imm = in.imm + strings;
        }
    }
    int returns = 0;
    for (uint32_t i = 0; i < k->n; i++)
    {
        returns |= k->code[i].op == MIR_RET;
    }
    if (returns)
    {
        place_label(done);
        if (written != few)
        {
            free(written);
        }
        return SLOT_WIN | 0; // every return left its value there
    }
    // A result computed by the body's last instruction goes to a temporary: the caller can then
    // aim it straight at its destination.
    MirInst *last = f->n ? &f->code[f->n - 1] : NULL;
    MirSlot result = nargs > 0 && !written[0] ? args[0] : (SLOT_WIN | 0);
    if (written != few)
    {
        free(written);
    }
    if (k->n && last->d == (SLOT_WIN | 0) && inst_writes(&k->code[k->n - 1], 0))
    {
        last->d = temp();
        return last->d;
    }
    return result;
}

// ---- building ---------------------------------------------------------------------------------

static MirInst *inst(uint8_t op)
{
    MirFunc *f = L.f;
    if (f->n == f->cap)
    {
        f->code = (MirInst *)region_grow_array(REGION_MIR, f->code, sizeof(MirInst), &f->cap,
                                               f->n + 1);
    }
    MirInst *i = &f->code[f->n++];
    *i = (MirInst){.op = op};
    return i;
}

static MirSlot temp(void)
{
    MirSlot s = L.top++;
    if (L.top > L.max_top)
    {
        L.max_top = L.top;
    }
    return s;
}

// k consecutive slots: a struct value.
static MirSlot temp_n(uint32_t k)
{
    MirSlot s = L.top;
    L.top += k;
    if (L.top > L.max_top)
    {
        L.max_top = L.top;
    }
    return s;
}

static int is_struct(TypeId t)
{
    return type_kind(t) == T_STRUCT;
}

static int is_array(TypeId t)
{
    return type_kind(t) == T_ARRAY;
}

// `[..]T`: two slots, the elements' address and then how many (a length only the run knows).
// A `[]u8` is one too: the address of its bytes and their count.
static int is_dyn(TypeId t)
{
    return type_is_slice(t) || t == T_STR; // `[..]T`, `*[..]T`, `[]u8`
}

// A value of several slots: a struct's, or a slice's two.
static int is_multi(TypeId t)
{
    return is_struct(t) || is_dyn(t);
}

// The frame slots a value of type t takes (an array local: its elements, packed).
static uint32_t slots_of(TypeId t)
{
    if (is_dyn(t))
    {
        return 2;
    }
    if (!is_struct(t) && !is_array(t))
    {
        return 1;
    }
    Layout l = type_layout(t);
    return l.size ? (l.size + 7) / 8 : 1;
}

// The slots a parameter or an argument of type t takes: an array goes by its address.
static uint32_t param_slots(TypeId t)
{
    return is_array(t) ? 1 : slots_of(t);
}

// Is parameter p (of its file home) the `site` context, a []u8 the compiler fills?
static int is_site_param(const Unit *home, NodeId p, TypeId pt)
{
    const AstNode *n = NODE(home, p);
    const Token *t = TOK(home, n->tok);
    return pt == T_STR && (n->flags & AST_F_CONTEXT) && t->len == 4 && !memcmp(TSTART(t), "site", 4);
}

// The slots parameter p takes: a site's is one word (LOCAL_SITE).
static uint32_t param_slots_of(const Unit *home, NodeId p, TypeId pt)
{
    return is_site_param(home, p, pt) ? 1 : param_slots(pt);
}

// How a value of type t is read from and written to memory.
static int int_variant(TypeId t);
static int mem_variant(TypeId t)
{
    int v = int_variant(t);
    return v >= 0 ? v : MV_U64; // a pointer or a string
}

static int is_temp(MirSlot s)
{
    return !(s & SLOT_KIND) && s < MAX_TRACKED && !L.is_local[s] && !(L.has_self && s == 0);
}

static int produces_value(uint8_t op)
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

// Puts the value in slot `r` into `dst`. When `r` is a temporary that the last instruction just
// computed, that instruction computes into `dst` instead, and nothing is copied.
static MirSlot into(MirSlot r, MirSlot dst)
{
    if (r == dst)
    {
        return dst;
    }
    MirFunc *f = L.f;
    if (f->n && is_temp(r) && f->code[f->n - 1].d == r && produces_value(f->code[f->n - 1].op))
    {
        f->code[f->n - 1].d = dst;
        return dst;
    }
    MirInst *i = inst(MIR_COPY);
    i->d = dst;
    i->a = r;
    return dst;
}

static MirSlot emit_const(uint64_t v)
{
    MirInst *i = inst(MIR_CONST);
    i->d = temp();
    i->imm = v;
    return i->d;
}

static uint32_t new_label(void)
{
    return L.f->nlabels++;
}

static void place_label(uint32_t label)
{
    inst(MIR_LABEL)->imm = label;
}

// A struct local whose every use is `p.field`: each field in a slot of its own (in declaration
// order), so it lives in registers. It is never in memory, so nothing takes its address.
#define LOCAL_FIELDS 2
// A number or bool local whose address was taken (`&n`): its slot is memory from then on (the
// register allocator leaves addressed slots alone), and a write through the reference stores
// only its width, so every later read loads it in its width.
#define LOCAL_BOXED 3
// A `site` context parameter: one slot, the address of a length word and the bytes after it, as
// the compiler makes the text (a trap writes it as it is; site_word). Read as a []u8 it is the
// two slots of one (dyn_into).
#define LOCAL_SITE 4

static void push_local_n(NameId name, MirSlot slot, uint32_t k);
static void push_local(NameId name, MirSlot slot)
{
    push_local_n(name, slot, 1);
}

static uint32_t *lower_entry(NameId name, int add);

static void push_local_n(NameId name, MirSlot slot, uint32_t k)
{
    if ((uint32_t)L.nlocals >= L.locals_cap)
    {
        int p = L.pool;
        if ((uint32_t)L.nlocals >= local_pool_cap[p])
        {
            uint32_t cap = local_pool_cap[p] ? local_pool_cap[p] * 2 : 256;
            local_pool[p] = (LowerLocal *)realloc(local_pool[p], cap * sizeof(LowerLocal));
            local_pool_cap[p] = cap;
        }
        L.locals = local_pool[p];
        L.locals_cap = local_pool_cap[p];
    }
    L.locals[L.nlocals].name = name;
    L.locals[L.nlocals].slot = slot;
    L.locals[L.nlocals].ref = 0;
    L.nlocals++;
    if (L.lmap)
    {
        *lower_entry(name, 1) = (uint32_t)L.nlocals;
    }
    for (uint32_t j = 0; j < k; j++)
    {
        if (slot + j < MAX_TRACKED)
        {
            L.is_local[slot + j] = 1;
        }
    }
}

// The latest local of a name, as in check.c's local_find: past LOCALS_BY_WALK locals through a
// map (NameId -> 1 + index), so n locals cost n lookups, not n² steps. An entry is exact for what
// was pushed since the map was made; one a block that ended took is found again by the walk.
// A nested lowering (mir_nest_begin) starts without the map, and its own is dropped with it.
#define LOCALS_BY_WALK 32

static uint32_t *lower_entry(NameId name, int add);

static void lower_map_make(uint32_t cap)
{
    LocalSlot *old = L.lmap;
    uint32_t old_cap = L.lmap_cap;
    L.lmap = (LocalSlot *)arena_alloc((size_t)cap * sizeof(LocalSlot));
    memset(L.lmap, 0, (size_t)cap * sizeof(LocalSlot));
    L.lmap_cap = cap;
    L.lmap_used = 0;
    for (uint32_t i = 0; i < old_cap; i++)
    {
        if (old[i].name)
        {
            *lower_entry(old[i].name, 1) = old[i].at;
        }
    }
}

static uint32_t *lower_entry(NameId name, int add)
{
    uint32_t mask = L.lmap_cap - 1, i = (name * 0x9e3779b1u) & mask;
    while (L.lmap[i].name)
    {
        if (L.lmap[i].name == name)
        {
            return &L.lmap[i].at;
        }
        i = (i + 1) & mask;
    }
    if (!add)
    {
        return NULL;
    }
    if ((L.lmap_used + 1) * 2 > L.lmap_cap)
    {
        lower_map_make(L.lmap_cap * 2);
        return lower_entry(name, 1);
    }
    L.lmap_used++;
    L.lmap[i] = (LocalSlot){name, 0};
    return &L.lmap[i].at;
}

static int lower_walk(NameId name)
{
    int i = L.nlocals - 1;
    while (i >= 0 && L.locals[i].name != name)
    {
        i--;
    }
    return i;
}

static int local_index_map(NameId name);

// The index in L.locals, or -1. The walk of a small function stays in place at each caller (it is
// always right: a map, when there is one, is kept too).
__attribute__((always_inline)) static inline int local_index(NameId name)
{
    if (L.nlocals <= LOCALS_BY_WALK)
    {
        int i = L.nlocals - 1;
        while (i >= 0 && L.locals[i].name != name)
        {
            i--;
        }
        return i;
    }
    return local_index_map(name);
}

static int local_index_map(NameId name)
{
    if (!L.lmap)
    {
        uint32_t cap = 256;
        while (cap < (uint32_t)L.nlocals * 4)
        {
            cap *= 2;
        }
        lower_map_make(cap);
        for (int i = 0; i < L.nlocals; i++)
        {
            *lower_entry(L.locals[i].name, 1) = (uint32_t)i + 1;
        }
    }
    uint32_t *at = lower_entry(name, 0);
    if (!at)
    {
        return -1;
    }
    if (*at && *at <= (uint32_t)L.nlocals && L.locals[*at - 1].name == name)
    {
        return (int)*at - 1;
    }
    int i = *at ? lower_walk(name) : -1;
    *at = (uint32_t)(i + 1);
    return i;
}

__attribute__((always_inline)) static inline int find_local_ref(NameId name, MirSlot *slot, int *ref)
{
    int i = local_index(name);
    if (i < 0)
    {
        return 0;
    }
    *slot = L.locals[i].slot;
    *ref = L.locals[i].ref;
    return 1;
}

__attribute__((always_inline)) static inline int find_local(NameId name, MirSlot *slot)
{
    int i = local_index(name);
    if (i < 0)
    {
        return 0;
    }
    *slot = L.locals[i].slot;
    return 1;
}

// ---- variants: the C types of the C backend's output ------------------------------------------

static int int_variant(TypeId t)
{
    switch (t)
    {
    case T_U8:
    case T_BOOL:
        return MV_U8;
    case T_U16:
        return MV_U16;
    case T_U32:
        return MV_U32;
    case T_U64:
    case T_ERROR:
        return MV_U64;
    case T_I8:
        return MV_I8;
    case T_I16:
        return MV_I16;
    case T_I32:
    case T_INT:
    case T_INT_LIT:
        return MV_I32;
    case T_I64:
        return MV_I64;
    default:
        return -1;
    }
}

uint64_t mir_normalize(uint64_t v, int variant)
{
    switch (variant)
    {
    case MV_U8:
        return (uint8_t)v;
    case MV_U16:
        return (uint16_t)v;
    case MV_U32:
        return (uint32_t)v;
    case MV_I8:
        return (uint64_t)(int64_t)(int8_t)v;
    case MV_I16:
        return (uint64_t)(int64_t)(int16_t)v;
    case MV_I32:
        return (uint64_t)(int64_t)(int32_t)v;
    default:
        return v;
    }
}

static int is_signed(int v)
{
    return v >= MV_I8;
}

// C's integer promotions: everything narrower than int is done in int.
static int promoted(int v)
{
    return v == MV_U8 || v == MV_U16 || v == MV_I8 || v == MV_I16 ? MV_I32 : v;
}

// C's usual arithmetic conversions on two promoted types (int, unsigned, long, unsigned long).
static int common_variant(int a, int b)
{
    if (a < 0 || b < 0)
    {
        return -1;
    }
    if (a == b)
    {
        return a;
    }
    int rank_a = a == MV_I64 || a == MV_U64 ? 2 : 1;
    int rank_b = b == MV_I64 || b == MV_U64 ? 2 : 1;
    int unsigned_a = a == MV_U32 || a == MV_U64, unsigned_b = b == MV_U32 || b == MV_U64;
    if (unsigned_a == unsigned_b)
    {
        return rank_a >= rank_b ? a : b;
    }
    int u = unsigned_a ? a : b, s = unsigned_a ? b : a;
    int rank_u = unsigned_a ? rank_a : rank_b, rank_s = unsigned_a ? rank_b : rank_a;
    return rank_u >= rank_s ? u : s; // a long holds every unsigned int
}

static uint64_t literal_value(const Token *t)
{
    uint64_t v = 0;
    number_value(TSTART(t), t->len, &v, NULL);
    return v;
}

// A module-level integer variable that nothing in the program writes is a constant (docs/size.md,
// finding 7): its loads are its first value, and main does not store it. 1: it is, its value in
// *out (what init_globals would store). The proof is the text's (module_global_unwritten); the
// answer is kept per symbol. MODAL_FOLD_GLOBALS=0 turns it off (to measure what it gains).
typedef struct
{
    uint64_t value;
    uint8_t state; // 0 not asked, 1 no, 2 yes
} GlobalConst;
static GlobalConst *gconst;
static size_t gconst_cap;
static int vm_form; // lowering for the compiler's VM (mir_vm_form)
void mir_vm_form(int on)
{
    vm_form = on;
}
#define GCONST_SLOT 0xfffffff0u // a load in the VM's copy of a constant variable: it stops the VM, and is never run
static int global_constant(SymId s, uint64_t *out)
{
    static int enabled = -1;
    NodeId init;
    if (enabled < 0)
    {
        const char *e = getenv("MODAL_FOLD_GLOBALS");
        enabled = !(e && e[0] == '0');
    }
    if (!enabled || L.for_compiler || opt.cache || !is_global(s, &init))
    {
        return 0;
    }
    if (gconst_cap < cx.syms.cap)
    {
        GlobalConst *grown = (GlobalConst *)arena_alloc(cx.syms.cap * sizeof(GlobalConst));
        memset(grown, 0, cx.syms.cap * sizeof(GlobalConst));
        if (gconst_cap)
        {
            memcpy(grown, gconst, gconst_cap * sizeof(GlobalConst));
        }
        gconst = grown;
        gconst_cap = cx.syms.cap;
    }
    GlobalConst *g = &gconst[s];
    if (!g->state)
    {
        Unit *home = &cx.units[SYM(s)->unit];
        int v = int_variant(sema_value_type(home, s));
        uint64_t lit = 0;
        g->state = 1;
        if (v >= 0)
        {
            const AstNode *n = init ? NODE(home, init) : NULL;
            const Token *t = n ? TOK(home, n->tok) : NULL;
            // (a value the compiler computed is not taken here: asking for it is a logged question
            // of whatever product is being made, and a literal says the same)
            if (!init)
            {
                g->state = 2; // zero
            }
            else if (n->kind == AST_NUMBER_LIT && !memchr(TSTART(t), '.', t->len) &&
                     (number_value(TSTART(t), t->len, &lit, NULL), 1))
            {
                g->value = mir_normalize(lit, v);
                g->state = 2;
            }
            if (g->state == 2 && !module_global_unwritten(s))
            {
                g->state = 1;
            }
        }
    }
    if (g->state != 2)
    {
        return 0;
    }
    *out = g->value;
    return 1;
}

// The load of a variable global_constant proved nobody writes: its value, as a constant. In the
// compiler's own copy (mir_vm_form) a load that stops it, as any load of a variable (comptime.md
// §2: a mutable variable is run-time only to read, written or not). Either way the body is not
// kept for inlining: a body with the constant would run in the compiler where the load must stop.
static MirSlot global_constant_load(uint64_t value)
{
    L.tainted = 1;
    if (!vm_form)
    {
        return emit_const(value);
    }
    MirInst *i = inst(MIR_GLOAD);
    i->d = temp();
    i->imm = GCONST_SLOT;
    return i->d;
}

// The C type a value has in the C backend's output. Operations of a sized type are cast to it;
// literals are written as they are, and operations on literals only are not cast, so there C's
// own rules decide (a literal is the first of int, long that holds it; unsigned long beyond).
static int c_variant(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    if (u->types[id] != T_INT_LIT)
    {
        return int_variant(u->types[id]);
    }
    uint64_t bits;
    int neg;
    switch (n->kind)
    {
    case AST_NUMBER_LIT:
    {
        uint64_t v = literal_value(TOK(u, n->tok));
        return v <= 0x7fffffffu ? MV_I32 : v <= 0x7fffffffffffffffull ? MV_I64 : MV_U64;
    }
    case AST_IDENT:
    case AST_SELECTOR:
        // an unsized constant: the variant a literal of its value has (-7 is an int, as `-7` is)
        if (sema_unsized_value(u, id, &bits, &neg))
        {
            return neg ? ((int64_t)bits >= -0x80000000ll ? MV_I32 : MV_I64)
                       : (bits <= 0x7fffffffu ? MV_I32 : bits <= 0x7fffffffffffffffull ? MV_I64 : MV_U64);
        }
        return MV_I32;
    case AST_PAREN_GROUP:
        return c_variant(n->a);
    case AST_UNARY_OP:
        return promoted(c_variant(n->a));
    case AST_BIN_OP:
        return common_variant(promoted(c_variant(n->a)), promoted(c_variant(n->b)));
    default:
        return MV_I32;
    }
}

static int operand_variant(NodeId id)
{
    int v = c_variant(id);
    return v < 0 ? -1 : promoted(v);
}

// ---- binary operations ------------------------------------------------------------------------

static const struct
{
    const char *text;
    uint8_t op;
    uint8_t arith; // + - * wrap in the result type
    uint8_t compare;
} binops[] = {
    {"+", MB_ADD, 1, 0}, {"-", MB_SUB, 1, 0}, {"*", MB_MUL, 1, 0}, {"/", MB_DIV, 0, 0},
    {"==", MB_EQ, 0, 1}, {"!=", MB_NE, 0, 1}, {"<", MB_LT, 0, 1},  {"<=", MB_LE, 0, 1},
    {">", MB_GT, 0, 1},  {">=", MB_GE, 0, 1},
};

typedef struct
{
    int index;  // in binops, -1: not an operator we lower
    int var;    // the variant the operation is done in
    int result; // the variant the result is converted to after a division, -1: none
    int mixed;  // a comparison of a u64 with a signed value: the sign is tested first
} BinPlan;

// Two integers of different types compared by value (study, «Iteração»): a slot holds its value
// extended to 64 bits, so both compare in 64 bits, signed unless both are unsigned. -1 when they
// are not two sized integers of different variants. *mixed: a u64 and a signed value, which no
// variant holds both of (the caller tests the sign first).
static int exact_compare_variant(TypeId a, TypeId b, int *mixed)
{
    *mixed = 0;
    int va = a == T_INT_LIT ? -1 : int_variant(a), vb = b == T_INT_LIT ? -1 : int_variant(b);
    if (va < 0 || vb < 0 || va == vb || a == T_BOOL || b == T_BOOL)
    {
        return -1;
    }
    if (is_signed(va) == is_signed(vb))
    {
        return is_signed(va) ? MV_I64 : MV_U64;
    }
    *mixed = (is_signed(va) ? vb : va) == MV_U64;
    return *mixed ? MV_U64 : MV_I64;
}

static BinPlan plan_binop(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    BinPlan p = {-1, -1, -1, 0};
    for (size_t i = 0; i < sizeof(binops) / sizeof(binops[0]); i++)
    {
        // (strncmp stops at the table text's end, so text[len] is in bounds when it matched)
        if (strncmp(binops[i].text, TSTART(t), t->len) == 0 && binops[i].text[t->len] == '\0')
        {
            p.index = (int)i;
            break;
        }
    }
    if (p.index < 0)
    {
        return p;
    }
    TypeId type = u->types[id];
    if (binops[p.index].arith && type != T_INT_LIT)
    {
        p.var = int_variant(type);
    }
    else
    {
        p.var = common_variant(operand_variant(n->a), operand_variant(n->b));
    }
    if (binops[p.index].compare)
    {
        int exact = exact_compare_variant(u->types[n->a], u->types[n->b], &p.mixed);
        if (exact >= 0)
        {
            p.var = exact;
        }
    }
    int want = int_variant(type);
    if (!binops[p.index].arith && !binops[p.index].compare && want >= 0 && want != p.var &&
        type != T_INT_LIT)
    {
        p.result = want; // a division done in a wider type, back to its own
    }
    return p;
}

// a <op> b in variant v, as the generated code computes it. Returns 0 if it must not be folded
// (a division by zero, or one that overflows: they are left for the program to do).
static int compute(int op, int v, uint64_t a, uint64_t b, uint64_t *out)
{
    a = mir_normalize(a, v);
    b = mir_normalize(b, v);
    int s = is_signed(v);
    switch (op)
    {
    case MB_ADD:
        *out = mir_normalize(a + b, v);
        return 1;
    case MB_SUB:
        *out = mir_normalize(a - b, v);
        return 1;
    case MB_MUL:
        *out = mir_normalize(a * b, v);
        return 1;
    case MB_DIV:
        if (b == 0 || (s && (int64_t)b == -1))
        {
            return 0;
        }
        *out = mir_normalize(s ? (uint64_t)((int64_t)a / (int64_t)b) : a / b, v);
        return 1;
    case MB_EQ:
        *out = a == b;
        return 1;
    case MB_NE:
        *out = a != b;
        return 1;
    case MB_LT:
        *out = s ? (int64_t)a < (int64_t)b : a < b;
        return 1;
    case MB_LE:
        *out = s ? (int64_t)a <= (int64_t)b : a <= b;
        return 1;
    case MB_GT:
        *out = s ? (int64_t)a > (int64_t)b : a > b;
        return 1;
    default:
        *out = s ? (int64_t)a >= (int64_t)b : a >= b;
        return 1;
    }
}

int mir_compute(int op, int v, uint64_t a, uint64_t b, uint64_t *out)
{
    return compute(op, v, a, b, out);
}

// The value of an expression made of literals only, as the generated code would compute it.
static int const_value(NodeId id, uint64_t *out)
{
    if (L.f && sema_known(L.f->sym, id, out))
    {
        return 1; // computed while compiling for this specialization (a load's offset)
    }
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    switch (n->kind)
    {
    case AST_NUMBER_LIT:
    {
        const Token *t = TOK(u, n->tok);
        if (memchr(TSTART(t), '.', t->len))
        {
            return 0;
        }
        uint64_t v = literal_value(t);
        int variant = u->types[id] == T_INT_LIT ? -1 : int_variant(u->types[id]);
        *out = variant >= 0 ? mir_normalize(v, variant) : v;
        return 1;
    }
    case AST_STRUCT_LIT: // `{}` given to a number or a bool: 0
        if (n->aux == 3 && (type_is_int(u->types[id]) || u->types[id] == T_BOOL))
        {
            *out = 0;
            return 1;
        }
        return 0;
    case AST_SIDE:
        *out = n->aux;
        return 1;
    case AST_PAREN_GROUP:
        return const_value(n->a, out);
    case AST_CALL:
    {
        int v = u->types[id] == T_INT_LIT ? -1 : int_variant(u->types[id]);
        if (sema_primitive(u, id) == PRIM_CONVERT && v >= 0 && n->b && const_value(n->b, out))
        {
            *out = mir_normalize(*out, v); // u8(300) is 44, as the program computes it
            return 1;
        }
        if (!sema_sizeof(u, id, out))
        {
            return 0;
        }
        *out = v >= 0 ? mir_normalize(*out, v) : *out; // unsized, as a literal is
        return 1;
    }
    case AST_SELECTOR: // `util.limit`: a constant of another module
    case AST_IDENT:
    {
        if (n->kind == AST_SELECTOR && sema_typeof_field(u, id, out))
        {
            return 1; // `typeof(point).size`: known while compiling
        }
        if (n->kind == AST_IDENT && sema_bound_value(u, id, out))
        {
            return 1; // a value parameter of a specialization: known while compiling
        }
        // A module-level constant with a literal initializer is a constant of its own type.
        // It may live in another file: its declaration is read there.
        SymId s = u->refs[id];
        if (!s || SYM(s)->kind != SYM_CONST)
        {
            return 0;
        }
        const Unit *home = &cx.units[SYM(s)->unit];
        const AstNode *decl = NODE(home, SYM(s)->decl);
        NodeId init = decl->kind == AST_FIELD_DECL ? decl->b : decl->a;
        int v = int_variant(u->types[id]);
        uint64_t computed;
        int neg;
        if (sema_unsized_value(u, id, &computed, &neg))
        {
            *out = computed; // unsized: what it meets converts it, as for a literal
            return 1;
        }
        if (v >= 0 && !(decl->kind == AST_FIELD_DECL && (decl->flags & AST_F_MUT)) &&
            sema_comptime_value(s, &computed)) // computed by the compiler (docs/comptime.md)
        {
            *out = mir_normalize(computed, v);
            return 1;
        }
        if (init && NODE(home, init)->kind == AST_IDENT && v >= 0 &&
            !(decl->kind == AST_FIELD_DECL && (decl->flags & AST_F_MUT)))
        {
            const Token *b = TOK(home, NODE(home, init)->tok); // `has_output := true`
            if ((b->len == 4 && memcmp(TSTART(b), "true", 4) == 0) || (b->len == 5 && memcmp(TSTART(b), "false", 5) == 0))
            {
                *out = b->len == 4;
                return 1;
            }
        }
        if (!init || NODE(home, init)->kind != AST_NUMBER_LIT || v < 0 ||
            (decl->kind == AST_FIELD_DECL && (decl->flags & AST_F_MUT)))
        {
            return 0;
        }
        const Token *lit = TOK(home, NODE(home, init)->tok);
        if (memchr(TSTART(lit), '.', lit->len))
        {
            return 0;
        }
        *out = mir_normalize(literal_value(lit), v);
        return 1;
    }
    case AST_UNARY_OP:
    {
        uint64_t a;
        int v = u->types[id] == T_INT_LIT ? c_variant(id) : int_variant(u->types[id]);
        if (TOK(u, n->tok)->kind != TOK_MINUS || v < 0 || !const_value(n->a, &a))
        {
            return 0;
        }
        *out = mir_normalize(0 - a, v);
        return 1;
    }
    case AST_BIN_OP:
    {
        uint64_t a, b;
        BinPlan p = plan_binop(id);
        if (p.index < 0 || p.var < 0 || p.mixed || !const_value(n->a, &a) || !const_value(n->b, &b) ||
            !compute(binops[p.index].op, p.var, a, b, out))
        {
            return 0;
        }
        if (p.result >= 0)
        {
            *out = mir_normalize(*out, p.result);
        }
        return 1;
    }
    default:
        return 0;
    }
}

// ---- expressions -------------------------------------------------------------------------------

static MirSlot lower_expr(NodeId id);
static MirSlot lower_call(NodeId id);
static MirSlot lower_struct_addr(NodeId id);
static MirSlot element_addr(NodeId id, uint32_t *off);
static void unsupported(uint32_t tok, const char *what);

static MirSlot array_addr(NodeId arr, uint32_t tok);
static MirSlot emit_const(uint64_t v);
static void copy_slots(MirSlot dst, MirSlot src, uint32_t k);
static MirSlot lower_as(NodeId id, TypeId want);
static MirSlot string_slot(const uint8_t *bytes, size_t n);
static MirInst *bini(uint8_t op, int var, MirSlot d, MirSlot a, uint64_t imm);
static void dyn_into(NodeId id, MirSlot b);
static MirSlot lower_field_base(NodeId base, uint32_t tok, int *ok);
static void dyn_value_into(NodeId id, MirSlot b);
static MirSlot site_word(NodeId a, uint32_t tok, SymId fn);
static MirSlot text_pair(MirSlot str, size_t len);
static MirSlot lower_string(const Token *t);
static void lower_string_into(const Token *t, MirSlot b);
static MirSlot computed_string(const ComptimeAggregate *c);
static MirSlot lower_match(NodeId id, TypeId want);

// ---- forks: a branch that fails (study G2 to G4) ----------------------------------------------
//
// `bytes.summary{ crc: crc32, lines: count }`: when a branch fails, the others run all the same,
// and then the fork fails as the first of them in the text did: with its message, or with its
// error. The failure waits in a block of the frame (mir.h, MIR_TRAP_OPEN). A trap written in the
// branch itself keeps its message there and goes to the next branch; a call that can panic is a
// MIR_CALL_FORK, which comes back here with the block's word 2 set. A fork whose branches cannot
// fail has no block and no code of this, and neither has the last branch of one where only it can.
typedef struct Fork
{
    struct Fork *outer;
    size_t start;   // its first instructions: FORK_OPENING of them, for the block's first words
    uint32_t block; // the block's slot, from L.perm, once a branch can fail
    uint32_t next;  // the label after the branch
    int on, used;   // is it a fork of two or more; can a branch lowered so far fail
    int errors;     // with a declared error
    uint32_t words; // the block's size
} Fork;
#define FORK_OPENING 7

static int const_value(NodeId id, uint64_t *out);

// Can this branch stop the program, or fail? Conservative: a node it does not look into can.
static int branch_stops(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    uint64_t k;
    switch (n->kind)
    {
    case AST_IDENT:
    case AST_NUMBER_LIT:
    case AST_STRING_LIT:
        return 0;
    case AST_PAREN_GROUP:
    case AST_SELECTOR:
    case AST_UNARY_OP:
    case AST_FIELD_INIT:
        return branch_stops(n->a);
    case AST_BIN_OP:
        return (TOK(u, n->tok)->kind == TOK_SLASH && !(const_value(n->b, &k) && k)) || branch_stops(n->a) ||
               branch_stops(n->b);
    case AST_CALL:
    {
        int prim = sema_primitive(u, id);
        if (prim != PRIM_CONVERT && (prim != PRIM_NONE || !sema_raises_nothing(u->refs[id])))
        {
            return 1;
        }
        if (NODE(u, n->a)->kind == AST_SELECTOR && branch_stops(n->a))
        {
            return 1;
        }
        for (NodeId a = n->b; a; a = NEXT(u, a))
        {
            if (branch_stops(a))
            {
                return 1;
            }
        }
        return 0;
    }
    default:
        return 1;
    }
}

static Fork fork_begin(NodeId lit)
{
    const AstNode *n = NODE(L.u, lit);
    Fork k = {.outer = L.fork, .start = L.f->n};
    for (NodeId f = n->aux == 1 || n->aux == 2 ? n->a : 0; f && NEXT(L.u, f) && !k.on; f = NEXT(L.u, f))
    {
        k.on = branch_stops(f); // (the last one fails as any code does, when no other can)
    }
    for (int i = 0; k.on && i < FORK_OPENING; i++)
    {
        MirInst *c = inst(MIR_CONST); // what fork_used writes over (or nobody reads: it goes away)
        c->d = temp();
    }
    return k;
}

// A branch can fail: the fork has its block, from its start.
static void fork_used(Fork *k)
{
    if (k->used)
    {
        return;
    }
    k->used = 1;
    uint64_t keep = build_fork_message();
    int text = keep && keep != FORK_MESSAGE_ALL; // in the block
    k->words = !keep ? 5 : !text ? 4 : 4 + (uint32_t)((keep + 7) / 8);
    k->block = L.perm;
    L.perm += k->words;
    MirInst *in = &L.f->code[k->start];
    MirSlot at = in[0].d, zero = in[1].d, room = text ? in[2].d : zero;
    in[0] = (MirInst){.op = MIR_ADDR, .d = at, .a = SLOT_PERM | k->block, .imm = k->words};
    in[1] = (MirInst){.op = MIR_CONST, .d = zero};
    in[2].imm = text ? keep << FORK_CAP : 0;
    for (int w = 0; w < (keep ? 3 : 4); w++) // its state, "came back", and the message (mir.h)
    {
        uint32_t word = w ? (uint32_t)w + 1 : 0;
        in[3 + w] = (MirInst){.op = MIR_STORE, .var = MV_U64, .a = at, .b = word == 3 ? room : zero,
                              .imm = 8 * word};
    }
}

static MirSlot fork_block(const Fork *k)
{
    MirInst *a = inst(MIR_ADDR);
    a->d = temp();
    a->a = SLOT_PERM | k->block;
    a->imm = k->words;
    return a->d;
}

static MirSlot fork_word(MirSlot block, uint32_t word)
{
    MirInst *l = inst(MIR_LOAD);
    l->var = MV_U64;
    l->d = temp();
    l->a = block;
    l->imm = 8 * word;
    return l->d;
}

static void fork_set(MirSlot block, uint32_t word, MirSlot value)
{
    MirInst *s = inst(MIR_STORE);
    s->var = MV_U64;
    s->a = block;
    s->b = value;
    s->imm = 8 * word;
}

static void jump_to(uint8_t op, MirSlot on, uint32_t label)
{
    MirInst *j = inst(op);
    j->a = op == MIR_JUMP ? 0 : on;
    j->imm = label;
}

// The next trap kept, or call in a branch, is of this fork.
static MirSlot fork_enter(Fork *k)
{
    fork_used(k);
    MirSlot at = fork_block(k);
    MirInst *o = inst(MIR_TRAP);
    o->sub = MIR_TRAP_OPEN;
    o->a = at;
    return at;
}

// A branch starts. The last one, when none before it can fail, fails as any code does.
static void fork_branch(Fork *k, int last)
{
    if (k->on)
    {
        L.fork = last && !k->used ? k->outer : k;
        k->next = new_label();
    }
}

static void fork_branch_end(Fork *k)
{
    if (k->on)
    {
        place_label(k->next);
        L.fork = k->outer;
    }
}

static void error_up(MirSlot err);
static void trap_message(MirSlot msg, int panic);
static void trap_part(MirSlot msg);

// After the branches: the failure there was goes on from here, in the branch this fork is in or
// in the function.
static void fork_end(Fork *k)
{
    if (!k->used)
    {
        return;
    }
    uint32_t fine = new_label();
    MirSlot at = fork_block(k), state = fork_word(at, 0);
    jump_to(MIR_JZ, state, fine);
    if (k->errors)
    {
        uint32_t panicked = new_label();
        MirSlot is = temp();
        bini(MB_EQ, MV_U64, is, state, 1);
        jump_to(MIR_JNZ, is, panicked);
        error_up(fork_word(at, 1)); // (it is one: it does not come back)
        place_label(panicked);
    }
    uint64_t keep = build_fork_message();
    MirSlot msg;
    if (!keep) // the first part, if there was one, and the last
    {
        uint32_t whole = new_label();
        MirSlot first = fork_word(at, 3);
        jump_to(MIR_JZ, first, whole);
        trap_part(first);
        place_label(whole);
        msg = fork_word(fork_block(k), 4);
    }
    else if (keep == FORK_MESSAGE_ALL)
    {
        msg = fork_word(at, 3);
    }
    else
    {
        msg = temp();
        bini(MB_ADD, MV_U64, msg, at, 24);
    }
    trap_message(msg, 0); // (its number is in the message)
    place_label(fine);
}

// The trap whose message is at msg: the program, or the branch of a fork, ends here.
static void trap_message(MirSlot msg, int panic)
{
    if (L.fork)
    {
        fork_enter(L.fork);
    }
    MirInst *tr = inst(MIR_TRAP);
    tr->a = msg;
    tr->imm = (uint64_t)panic;
    if (L.fork)
    {
        tr->sub = MIR_TRAP_KEEP;
        jump_to(MIR_JUMP, 0, L.fork->next);
    }
}

// The same, with the string made just before: it has the panic's number.
static void trap_end(MirSlot msg, int panic)
{
    L.f->strings[L.f->nstrings - 1].panic = (uint8_t)panic;
    trap_message(msg, panic);
}

static void trap_part(MirSlot msg)
{
    if (L.fork)
    {
        fork_enter(L.fork);
    }
    MirInst *p = inst(MIR_TRAP);
    p->sub = L.fork ? MIR_TRAP_KEEP : MIR_TRAP_PART;
    p->a = msg;
}

// Can a body put in place of its call stop the program? In a branch, such a call stays one.
static int body_stops(const Inlinable *k)
{
    for (uint32_t i = 0; i < k->n; i++)
    {
        if (k->code[i].op == MIR_TRAP || k->code[i].op == MIR_CALL)
        {
            return 1;
        }
    }
    return 0;
}

// Goes on when `a op b` (unsigned), else traps with `what` at tok: a bounds check.
static void index_trap(int op, MirSlot a, MirSlot b, uint32_t tok, const char *what)
{
    Unit *u = L.u;
    uint32_t ok = new_label();
    MirSlot t = temp();
    MirInst *c = inst(MIR_BIN);
    c->sub = op;
    c->var = MV_U64;
    c->d = t;
    c->a = a;
    c->b = b;
    MirInst *j = inst(MIR_JNZ);
    j->a = t;
    j->imm = ok;
    int line, col;
    source_pos(u->src, TSTART(TOK(u, tok)), &line, &col);
    char text[600], place[540], shown[540];
    int p = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
    trap_place(place, p < 0 ? 0 : (size_t)p >= sizeof(place) ? sizeof(place) - 1 : (size_t)p, shown,
               sizeof(shown));
    int k = snprintf(text, sizeof(text), "%s: %s\n", shown, what);
    k = k < 0 ? 0 : k >= (int)sizeof(text) ? (int)sizeof(text) - 1 : k;
    MirSlot msg = string_slot((const uint8_t *)text, (size_t)k);
    trap_end(msg, PANIC_INDEX);
    place_label(ok);
}

// The two slots of a `[..]T` (its address, then its length): a parameter's or a local's, or
// new ones holding what id makes (a slice `xs[a..]`, an array, a pointer to one).
// ---- the parts of a place that are computed once (sema/order.h) ---------------------------------

typedef struct Hold
{
    NodeId id[ORDER_HELD];
    MirSlot slot[ORDER_HELD];
    uint8_t known[ORDER_HELD];
    uint32_t n;
} Hold;

// Is `id` such a part? Its index in L.hold, or -1.
static int hold_find(NodeId id)
{
    for (uint32_t k = 0; L.hold && k < L.hold->n; k++)
    {
        if (L.hold->id[k] == id)
        {
            return (int)k;
        }
    }
    return -1;
}

// Part k in `slots` slots of its own, made by lower(id) the first time. (What runs to make it is
// not the place: a body inlined there can have this very node.)
static MirSlot hold_slot(int k, uint32_t slots, MirSlot (*lower)(NodeId))
{
    Hold *h = L.hold;
    if (!h->known[k])
    {
        L.hold = NULL;
        MirSlot made = lower(h->id[k]);
        h->slot[k] = slots == 1 ? temp() : temp_n(slots);
        if (slots == 1)
        {
            into(made, h->slot[k]);
        }
        else
        {
            copy_slots(h->slot[k], made, slots);
        }
        h->known[k] = 1;
        L.hold = h;
    }
    return h->slot[k];
}

static MirSlot dyn_slots(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(u, id);
    }
    MirSlot slot;
    int ref;
    if (n->kind == AST_IDENT && is_dyn(u->types[id]) && find_local_ref(token_name(TOK(u, n->tok)), &slot, &ref) &&
        !ref)
    {
        return slot;
    }
    MirSlot b = temp_n(2);
    dyn_into(id, b);
    return b;
}

// What id makes, as a `[..]T`, into the slots b and b + 1. A slice: `xs[a..]` starts a elements
// on and is a shorter, `xs[..n]` is n long; either is checked against the length first.
static void dyn_into(NodeId id, MirSlot b)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(u, id);
    }
    int part = hold_find(id);
    if (part >= 0)
    {
        copy_slots(b, hold_slot(part, 2, dyn_slots), 2);
        return;
    }
    TypeId at = u->types[id];
    if (n->kind == AST_STRUCT_LIT && n->aux == 3) // `{}`: an empty slice
    {
        into(emit_const(0), b);
        into(emit_const(0), b + 1);
        return;
    }
    if (n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_AMP && is_dyn(u->types[n->a]))
    {
        dyn_into(n->a, b); // `&x[1..]`: the same address and length, now one that writes
        return;
    }
    if (n->kind == AST_INDEX && (n->aux & (INDEX_FROM | INDEX_TO)))
    {
        MirSlot v = dyn_slots(n->a);
        MirSlot k = lower_as(n->b, T_U64);
        index_trap((n->aux & INDEX_FROM) ? MB_LE : MB_LT, k, v + 1, n->tok,
                   (n->aux & INDEX_FROM) ? "slice out of range (its start is past the end)"
                                         : "slice out of range (its end is past the end)");
        if (n->aux & INDEX_TO) // `xs[..b]`: b + 1 long
        {
            into(v, b);
            bini(MB_ADD, MV_U64, b + 1, k, 1);
            return;
        }
        uint32_t size = type_layout(type_ref(at)).size;
        MirSlot o = k;
        if (size != 1)
        {
            o = temp();
            bini(MB_MUL, MV_U64, o, k, size);
        }
        MirInst *add = inst(MIR_BIN);
        add->sub = MB_ADD;
        add->var = MV_U64;
        add->d = b;
        add->a = v;
        add->b = o;
        MirInst *sub = inst(MIR_BIN);
        sub->sub = MB_SUB;
        sub->var = MV_U64;
        sub->d = b + 1;
        sub->a = v + 1;
        sub->b = k;
        return;
    }
    SymId member = n->kind == AST_SELECTOR ? u->refs[id] : 0;
    if (is_dyn(at) && member && SYM(member)->kind == SYM_FIELD) // `h.items`: the two words in h
    {
        int ok;
        MirSlot base = lower_field_base(n->a, n->tok, &ok);
        for (uint32_t j = 0; ok && j < 2; j++)
        {
            MirInst *ld = inst(MIR_LOAD);
            ld->var = MV_U64;
            ld->d = b + j;
            ld->a = base;
            ld->imm = (uint32_t)field_offset(member) + 8 * j;
        }
        return;
    }
    MirSlot local;
    int ref;
    if (is_dyn(at) && n->kind == AST_IDENT && !u->refs[id] &&
        find_local_ref(token_name(TOK(u, n->tok)), &local, &ref) && (!ref || ref == LOCAL_SITE))
    {
        if (ref == LOCAL_SITE) // a site's word: the bytes after the length word, and that length
        {
            if (b != local) // (the word is read before the slot it is in is written)
            {
                bini(MB_ADD, MV_U64, b, local, 8);
            }
            MirInst *ld = inst(MIR_LOAD);
            ld->var = MV_U32; // (FORK_MADE is above)
            ld->d = b + 1;
            ld->a = local;
            ld->imm = 0;
            if (b == local)
            {
                bini(MB_ADD, MV_U64, b, local, 8);
            }
            return;
        }
        copy_slots(b, local, 2);
        return;
    }
    if (type_kind(at) == T_ARRAY || (type_kind(at) == T_PTR && type_kind(type_ref(at)) == T_ARRAY))
    {
        TypeId arr = type_kind(at) == T_PTR ? type_ref(at) : at;
        into(type_kind(at) == T_PTR ? lower_expr(id) : array_addr(id, n->tok), b);
        into(emit_const(type_len(arr)), b + 1);
        return;
    }
    if (is_dyn(at))
    {
        dyn_value_into(id, b);
        return;
    }
    unsupported(n->tok, "this slice ([..]T)");
}

// The two words at the address in slot p, + off, into b and b + 1.
static void load_pair(MirSlot p, uint64_t off, MirSlot b)
{
    for (uint32_t j = 0; j < 2; j++)
    {
        MirInst *ld = inst(MIR_LOAD);
        ld->var = MV_U64;
        ld->d = b + j;
        ld->a = p;
        ld->imm = off + 8 * j;
    }
}

// A slice (a []u8 mostly) that is not a local's: text, a constant, a module variable, a field
// of self, an element, a call's or a match's value.
static void dyn_value_into(NodeId id, MirSlot b)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    TypeId at = u->types[id];
    const Token *t = TOK(u, n->tok);
    if (n->kind == AST_STRING_LIT)
    {
        lower_string_into(t, b);
        return;
    }
    if (n->kind == AST_SITE)
    {
        char text[600], shown[600];
        int k = sema_site_text(u, id, text, sizeof(text));
        size_t len = trap_place(text, (size_t)k, shown, sizeof(shown)); // `trap N` in a binary
        copy_slots(b, text_pair(string_slot((const uint8_t *)shown, len), len), 2);
        return;
    }
    if (n->kind == AST_CALL)
    {
        copy_slots(b, lower_call(id), 2); // the result is in the window: taken at once
        return;
    }
    if (n->kind == AST_MATCH)
    {
        copy_slots(b, lower_match(id, at), 2);
        return;
    }
    if (n->kind == AST_UNARY_OP && t->kind == TOK_STAR) // `*p`: the two words p points to
    {
        load_pair(lower_expr(n->a), 0, b);
        return;
    }
    if (n->kind == AST_INDEX) // an element of an array of them
    {
        uint32_t off;
        MirSlot p = element_addr(id, &off);
        load_pair(p, off, b);
        return;
    }
    SymId s = u->refs[id];
    if (s && SYM(s)->kind == SYM_FIELD && n->kind == AST_IDENT) // a bare member name, through implicit self
    {
        load_pair(0, field_offset(s), b);
        return;
    }
    NodeId vinit;
    if (is_global(s, &vinit)) // a module-level variable: its two slots
    {
        if (vinit && !sema_comptime_aggregate(s) && NODE(&cx.units[SYM(s)->unit], vinit)->kind != AST_STRING_LIT)
        {
            unsupported(n->tok, "a module-level variable whose initializer is not a literal");
            return;
        }
        for (uint32_t j = 0; j < 2; j++)
        {
            MirInst *i = inst(MIR_GLOAD);
            i->d = b + j;
            i->imm = global_index(s) + j;
        }
        return;
    }
    if (s && SYM(s)->kind == SYM_CONST) // a module-level constant: its text, or what the compiler computed
    {
        const Unit *home = &cx.units[SYM(s)->unit];
        const AstNode *decl = NODE(home, SYM(s)->decl);
        NodeId init = decl->kind == AST_FIELD_DECL ? decl->b : decl->a;
        const ComptimeAggregate *computed = sema_comptime_aggregate(s);
        if (computed)
        {
            copy_slots(b, computed_string(computed), 2);
            return;
        }
        if (init && NODE(home, init)->kind == AST_STRING_LIT)
        {
            copy_slots(b, lower_string(TOK(home, NODE(home, init)->tok)), 2);
            return;
        }
        unsupported(n->tok, "a module-level constant that is not a literal");
        return;
    }
    unsupported(n->tok, "this slice ([..]T)");
}
static MirSlot lower_field_base(NodeId base, uint32_t tok, int *ok);
static MirSlot array_addr(NodeId arr, uint32_t tok);
static void lower_struct_into(NodeId id, MirSlot dst);
static MirSlot lower_error_match(NodeId id, TypeId want, int returned);

static int is_self_ident(NodeId id)
{
    const AstNode *n = NODE(L.u, id);
    const Token *t = TOK(L.u, n->tok);
    return n->kind == AST_IDENT && is_self_token(TSTART(t), (int)t->len);
}

// Does evaluating this expression call anything? (A call reuses the window, and can write to what
// another part of the expression reads.) A node it does not look into is taken as one that does.
static int contains_call(NodeId id)
{
    if (!id)
    {
        return 0;
    }
    const AstNode *n = NODE(L.u, id);
    switch (n->kind)
    {
    case AST_IDENT:
    case AST_NUMBER_LIT:
    case AST_STRING_LIT:
    case AST_SITE:
    case AST_SIDE:
    case AST_FN_LIT:
    case AST_TYPE_EXPR:
    case AST_TYPE_NAME:
    case AST_TYPE_SLICE:
    case AST_TYPE_ARRAY:
    case AST_TYPE_PTR:
    case AST_TYPE_STRUCT:
    case AST_TYPE_FUNC:
    case AST_TYPE_APPLY:
        return 0;
    case AST_BIN_OP:
    case AST_ASSIGN:
    case AST_INDEX:
        return contains_call(n->a) || contains_call(n->b);
    case AST_UNARY_OP:
    case AST_PAREN_GROUP:
    case AST_SELECTOR:
    case AST_FIELD_INIT:
        return contains_call(n->a);
    case AST_STRUCT_LIT:
        for (NodeId f = n->a; f; f = NEXT(L.u, f))
        {
            if (contains_call(f))
            {
                return 1;
            }
        }
        return 0;
    default:
        return 1;
    }
}

// `&k` of a number local, met while walking what runs after a read of it: boxed already here.
static int box_visit(Unit *u, NodeId id, uint32_t depth, void *ctx)
{
    (void)depth;
    (void)ctx;
    const AstNode *n = NODE(u, id);
    if (n->kind != AST_UNARY_OP || TOK(u, n->tok)->kind != TOK_AMP)
    {
        return VISIT_CONTINUE;
    }
    NodeId k = n->a;
    if (NODE(u, k)->kind == AST_IDENT && !u->refs[k] && !is_struct(u->types[k]) && !is_array(u->types[k]) &&
        !is_dyn(u->types[k]) && !is_self_ident(k))
    {
        int i = local_index(token_name(TOK(u, NODE(u, k)->tok)));
        if (i >= 0 && L.locals[i].ref == 0)
        {
            L.locals[i].ref = LOCAL_BOXED;
        }
    }
    return VISIT_CONTINUE;
}

// A local is its own slot, and a callee given its address writes to it: what is read before `id`
// runs must be loaded before it (left to right, study §1.3), and a read at the top of a loop
// comes after the `&k` below it. So the locals whose address `id` takes are memory from here on.
static void box_addressed(NodeId id)
{
    walk_ast_iterative(L.u, id, box_visit, NULL);
}

// The value of `id` where a value of type `want` is expected: converted between integer types,
// and a struct given where a reference is wanted passes its reference.
static MirSlot lower_match(NodeId id, TypeId want);
static void lower_stmt(NodeId id);

static MirSlot string_slot(const uint8_t *bytes, size_t len);
static MirInst *bini(uint8_t op, int var, MirSlot d, MirSlot a, uint64_t imm);

// ---- type descriptors (std's type, std/type.modal) ----------------------------------------------
//
// A descriptor is std's `type` (id, size, align, fields, members) followed by its member table
// (offset, of) per field. They hold addresses (members, of), and machine code has no data that
// holds an address at load time, so they live in module-level slots, written by a routine the
// compiler makes when it knows them all (mir_next_helper), which the program's entry runs before
// main (mir_entry_routine). A use is then the descriptor's address (MIR_GADDR). For the compiler
// to run (comptime), MIR_DESC asks the interpreter for its own copy instead.
#define MAX_DESCS 1024
static struct
{
    TypeId t;
    uint32_t base, fields;
} descs[MAX_DESCS];
static int ndescs;
static SymId desc_init;  // the routine that writes them
static SymId desc_start; // the entry when there are descriptors: desc_init, then main
static int desc_written, start_written;

static uint32_t desc_alloc(TypeId t)
{
    for (int i = 0; i < ndescs; i++)
    {
        if (descs[i].t == t)
        {
            return descs[i].base;
        }
    }
    if (ndescs == MAX_DESCS)
    {
        return 0;
    }
    uint64_t d[4];
    sema_type_desc(t, d);
    int me = ndescs++;
    descs[me].t = t;
    descs[me].fields = (uint32_t)d[3];
    descs[me].base = nglobals;
    nglobals += 5 + 2 * (uint32_t)d[3];
    if (type_kind(t) == T_STRUCT) // the types of its fields have descriptors too
    {
        SymId st = type_ref(t);
        Unit *home = &cx.units[SYM(st)->unit];
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind == AST_FIELD_DECL)
            {
                desc_alloc(sema_type_of(home, NODE(home, m)->a, st));
            }
        }
    }
    return descs[me].base;
}

// The address of t's descriptor, plus `slot` words (5: its member table).
static MirSlot desc_address(TypeId t, uint32_t slot)
{
    MirSlot d = temp();
    // A descriptor is this run's: what names one (a function, a value computed from one, a body
    // kept to inline with it) is not kept by the cache (F1, F2).
    product_refuse();
    if (sema_capturing() || L.for_compiler)
    {
        MirInst *i = inst(MIR_DESC);
        i->d = d;
        i->imm = t;
        if (slot)
        {
            bini(MB_ADD, MV_U64, d, d, 8ull * slot);
        }
        return d;
    }
    uint32_t base = desc_alloc(t);
    if (!desc_init)
    {
        desc_init = symbol_new(&cx.units[0], SYM_METHOD, 0, 0, 0, 0);
        desc_start = symbol_new(&cx.units[0], SYM_METHOD, 0, 0, 0, 0);
    }
    MirInst *a = inst(MIR_GADDR);
    a->d = d;
    a->imm = base + slot;
    return d;
}

// A module-level slot = a constant (the constant made first: the store reads it).
static void gstore_const(uint32_t slot, uint64_t value)
{
    MirSlot v = emit_const(value);
    MirInst *g = inst(MIR_GSTORE);
    g->a = v;
    g->imm = slot;
}

// The routine that writes every descriptor (the entry runs it before main).
static void lower_desc_init(void)
{
    for (int i = 0; i < ndescs; i++)
    {
        uint64_t d[4];
        sema_type_desc(descs[i].t, d);
        uint32_t base = descs[i].base;
        for (int w = 0; w < 4; w++)
        {
            gstore_const(base + (uint32_t)w, d[w]);
        }
        if (descs[i].fields)
        {
            MirSlot members = temp();
            MirInst *a = inst(MIR_GADDR);
            a->d = members;
            a->imm = base + 5;
            MirInst *g = inst(MIR_GSTORE);
            g->a = members;
            g->imm = base + 4;
        }
        else
        {
            gstore_const(base + 4, 0);
        }
        TypeId t = descs[i].t;
        if (type_kind(t) != T_STRUCT)
        {
            continue;
        }
        SymId st = type_ref(t);
        Unit *home = &cx.units[SYM(st)->unit];
        uint32_t k = 0;
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind != AST_FIELD_DECL)
            {
                continue;
            }
            gstore_const(base + 5 + 2 * k, layout_member_offset(st, m));
            MirSlot of = temp();
            MirInst *a = inst(MIR_GADDR);
            a->d = of;
            a->imm = desc_alloc(sema_type_of(home, NODE(home, m)->a, st));
            MirInst *s2 = inst(MIR_GSTORE);
            s2->a = of;
            s2->imm = base + 6 + 2 * k;
            k++;
        }
    }
}

SymId mir_entry_routine(void)
{
    return desc_start;
}

// The address of a type's descriptor (std's type: id, size, align, fields), read-only data
// next to the code: a string's bytes, past its length word.
static MirSlot type_descriptor(TypeId t)
{
    return desc_address(t, 0);
}

// typeof(a) of an *any: the address of its descriptor.
static MirSlot any_descriptor(NodeId any)
{
    MirSlot p = lower_expr(any);
    MirInst *ld = inst(MIR_LOAD);
    ld->var = MV_U64;
    ld->d = temp();
    ld->a = p;
    ld->imm = 8;
    return ld->d;
}

static MirSlot lower_index(NodeId id)
{
    return lower_as(id, T_U64);
}

static MirSlot lower_as(NodeId id, TypeId want)
{
    Unit *u = L.u;
    TypeId have = u->types[id];
    int part = want == T_U64 ? hold_find(id) : -1; // an index of a place found twice
    if (part >= 0)
    {
        return hold_slot(part, 1, lower_index);
    }
    if (NODE(u, id)->kind == AST_MATCH && have != T_VOID) // each arm's value made in `want`
    {
        return lower_match(id, want);
    }
    if (type_kind(want) == T_PTR && type_kind(have) == T_STRUCT)
    {
        return lower_struct_addr(id);
    }
    if (sema_is_any_ref(want) && type_kind(have) == T_PTR && !sema_is_any_ref(have))
    {
        // a reference into an *any: the pair (address, type) in a block of this frame
        MirSlot at = lower_expr(id);
        uint32_t k = L.perm;
        L.perm += 2;
        into(at, SLOT_PERM | k);
        into(type_descriptor(type_ref(have)), SLOT_PERM | (k + 1));
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = SLOT_PERM | k;
        a->imm = 2;
        return a->d;
    }
    int wv = int_variant(want), hv = c_variant(id);
    uint64_t k;
    if (wv >= 0 && want != T_BOOL && const_value(id, &k))
    {
        return emit_const(mir_normalize(k, wv)); // converted at compile time
    }
    MirSlot slot = lower_expr(id);
    if (want != have && wv >= 0 && hv >= 0 && want != T_BOOL && wv != hv)
    {
        MirInst *i = inst(MIR_NORM);
        i->var = (uint8_t)wv;
        i->d = temp();
        i->a = slot;
        return i->d;
    }
    return slot;
}

// A string literal's bytes, its escapes decoded (as lower_string does), into out; at most cap.
static size_t decode_string(const Token *t, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (uint32_t i = 1; i + 1 < t->len && n < cap; i++)
    {
        char ch = TSTART(t)[i];
        if (ch == '\\' && i + 2 < t->len)
        {
            char e = TSTART(t)[++i];
            ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? '\0' : e;
        }
        out[n++] = (uint8_t)ch;
    }
    return n;
}

// A []u8 of text the program holds (str: what MIR_STR made just before, the address of its
// length word): the address of its bytes, then how many, in two new slots. The MIR_STR becomes
// one of the bytes alone (MIR_STR_BYTES): the text needs no length word.
static MirSlot text_pair(MirSlot str, size_t len)
{
    MirSlot b = temp_n(2);
    MirInst *last = L.f->n ? &L.f->code[L.f->n - 1] : NULL;
    if (last && last->op == MIR_STR && last->d == str && !last->sub)
    {
        last->sub = MIR_STR_BYTES;
        into(str, b);
    }
    else
    {
        bini(MB_ADD, MV_U64, b, str, 8);
    }
    MirInst *c = inst(MIR_CONST);
    c->d = b + 1;
    c->imm = len;
    return b;
}

static void lower_string_into(const Token *t, MirSlot b);
static MirSlot lower_string(const Token *t)
{
    MirSlot b = temp_n(2);
    lower_string_into(t, b);
    return b;
}

// A string literal as a []u8, into b and b + 1.
static void lower_string_into(const Token *t, MirSlot b)
{
    MirFunc *f = L.f;
    // rounded to 8 bytes: the arrays that follow in this region stay aligned
    uint8_t *bytes = (uint8_t *)region_push(REGION_MIR, (t->len + 8 + 7) & ~(size_t)7);
    size_t n = 0;
    for (uint32_t i = 1; i + 1 < t->len; i++)
    {
        char ch = TSTART(t)[i];
        if (ch == '\\' && i + 2 < t->len)
        {
            char e = TSTART(t)[++i];
            ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? '\0' : e;
        }
        bytes[n++] = (uint8_t)ch;
    }
    if (f->nstrings == f->strings_cap)
    {
        f->strings = (MirString *)region_grow_array(REGION_MIR, f->strings, sizeof(MirString),
                                                    &f->strings_cap, f->nstrings + 1);
    }
    f->strings[f->nstrings] = (MirString){bytes, n, 0};
    MirInst *i = inst(MIR_STR);
    i->sub = MIR_STR_BYTES;
    i->d = b;
    i->imm = f->nstrings++;
    MirInst *c = inst(MIR_CONST);
    c->d = b + 1;
    c->imm = n;
}

// Output text known at compile time (literal strings, constant numbers and booleans, the
// separators of print) is gathered and written as one string: one runtime call, not several.
static int contains_call(NodeId id);
static uint8_t pending[4096];
static size_t npending;

// ---- output through the program's `out` -------------------------------------------------------
//
// A call marked AST_F_SINK sends its bytes to `out.put(b)`, one call per byte, in order
// (sema/check.c, route_output). The loops are written here in MIR: a string is its length and
// bytes; a number is turned into digits in a 24-byte block, last digit first.
static MirSlot sink_slot; // the reference to the `out`
static SymId sink_put;    // its put method: 0 when output goes to the system

static MirInst *bini(uint8_t op, int var, MirSlot d, MirSlot a, uint64_t imm)
{
    MirInst *i = inst(MIR_BINI);
    i->sub = op;
    i->var = (uint8_t)var;
    i->d = d;
    i->a = a;
    i->imm = imm;
    return i;
}

static void sink_byte(MirSlot b)
{
    if (!sink_put) // the system's output: a byte written in place
    {
        MirInst *w = inst(MIR_WRITE);
        w->sub = MW_BYTE;
        w->a = b;
        return;
    }
    MirInst *c = inst(MIR_COPY);
    c->d = SLOT_WIN | 0;
    c->a = sink_slot;
    c = inst(MIR_COPY);
    c->d = SLOT_WIN | 1;
    c->a = b;
    inst(MIR_CALL)->imm = sink_put;
}

// The n bytes at p (both temporaries, used up).
static void sink_bytes(MirSlot p, MirSlot n)
{
    uint32_t top = new_label(), end = new_label();
    MirInst *j = inst(MIR_JZ);
    j->a = n;
    j->imm = end;
    place_label(top);
    MirSlot b = temp();
    MirInst *ld = inst(MIR_LOAD);
    ld->var = MV_U8;
    ld->d = b;
    ld->a = p;
    sink_byte(b);
    bini(MB_ADD, MV_U64, p, p, 1);
    bini(MB_SUB, MV_U64, n, n, 1);
    j = inst(MIR_JNZ);
    j->a = n;
    j->imm = top;
    place_label(end);
}

// A []u8 (its address and length in s and s + 1: copied, sink_bytes uses its own up).
static void sink_string(MirSlot s)
{
    MirSlot p = temp(), n = temp();
    into(s, p);
    into(s + 1, n);
    sink_bytes(p, n);
}

static void sink_number(MirSlot v, int is_signed)
{
    MirSlot u = temp();
    MirInst *c = inst(MIR_COPY);
    c->d = u;
    c->a = v;
    if (is_signed)
    {
        uint32_t positive = new_label();
        MirSlot neg = temp();
        bini(MB_LT, MV_I64, neg, u, 0);
        MirInst *j = inst(MIR_JZ);
        j->a = neg;
        j->imm = positive;
        MirInst *k = inst(MIR_CONST);
        k->d = neg;
        k->imm = '-';
        sink_byte(neg);
        MirInst *ng = inst(MIR_NEG);
        ng->var = MV_I64;
        ng->d = u;
        ng->a = u; // as u64 from here: the most negative value is fine too
        place_label(positive);
    }
    // 24 bytes in the constructor area, kept for the frame: the digits, last first.
    MirSlot block = SLOT_PERM | L.perm;
    L.perm += 3;
    MirSlot end = temp(), p = temp(), q = temp(), t = temp();
    MirInst *a = inst(MIR_ADDR);
    a->d = end;
    a->a = block;
    a->imm = 3;
    bini(MB_ADD, MV_U64, end, end, 24);
    c = inst(MIR_COPY);
    c->d = p;
    c->a = end;
    uint32_t top = new_label();
    place_label(top);
    bini(MB_DIV, MV_U64, q, u, 10);
    bini(MB_MUL, MV_U64, t, q, 10);
    MirInst *sub = inst(MIR_BIN);
    sub->sub = MB_SUB;
    sub->var = MV_U64;
    sub->d = t;
    sub->a = u;
    sub->b = t;
    bini(MB_ADD, MV_U64, t, t, '0');
    bini(MB_SUB, MV_U64, p, p, 1);
    MirInst *st = inst(MIR_STORE);
    st->var = MV_U8;
    st->a = p;
    st->b = t;
    c = inst(MIR_COPY);
    c->d = u;
    c->a = q;
    MirInst *j = inst(MIR_JNZ);
    j->a = u;
    j->imm = top;
    MirSlot n = temp();
    MirInst *len = inst(MIR_BIN);
    len->sub = MB_SUB;
    len->var = MV_U64;
    len->d = n;
    len->a = end;
    len->b = p;
    sink_bytes(p, n);
}

static MirSlot string_slot(const uint8_t *bytes, size_t len);

static void sink_bool(MirSlot v)
{
    MirSlot s = text_pair(string_slot((const uint8_t *)"false", 5), 5);
    uint32_t done = new_label();
    MirInst *j = inst(MIR_JZ);
    j->a = v;
    j->imm = done;
    MirSlot t = text_pair(string_slot((const uint8_t *)"true", 4), 4);
    copy_slots(s, t, 2);
    place_label(done);
    sink_string(s);
}

// A string known now, as a slot holding its address.
static MirSlot string_slot(const uint8_t *src, size_t len)
{
    MirFunc *f = L.f;
    uint8_t *bytes = (uint8_t *)region_push(REGION_MIR, (len + 7) & ~(size_t)7);
    memcpy(bytes, src, len);
    if (f->nstrings == f->strings_cap)
    {
        f->strings = (MirString *)region_grow_array(REGION_MIR, f->strings, sizeof(MirString),
                                                    &f->strings_cap, f->nstrings + 1);
    }
    f->strings[f->nstrings] = (MirString){bytes, len, 0};
    MirInst *i = inst(MIR_STR);
    i->d = temp();
    i->imm = f->nstrings++;
    return i->d;
}

// ---- shared output routines -------------------------------------------------------------------
//
// The loops above are written once per program, not at every call: a routine per `put` method
// and kind of value (a string, an unsigned or signed number, a bool), a function the compiler
// makes (frame: the `out` in slot 0, the value in slot 1). A call to it is three instructions.
enum
{
    SINK_STR,
    SINK_UINT,
    SINK_INT,
    SINK_BOOL,
    SINK_ERROR, // print(e): the error's name (write_error), once per program past ERRORS_INLINE
    ROUTINE_EQUAL, // `a == b` of two views: bytes.equal(a, b, bytes), 1 when they are the same
};
static const char *const sink_labels[] = {"out.string", "out.unsigned", "out.signed", "out.bool", "out.error",
                                          "bytes.equal"};

#define MAX_SINK_HELPERS 256
typedef struct
{
    SymId put, helper;
    uint8_t kind, lowered;
} SinkHelper;
static SinkHelper sink_helpers[MAX_SINK_HELPERS];
static int nsink_helpers;

static SymId routine_of(SymId put, int kind);

// A routine is made by the first lowering that asks for it: a product logs it, and a product used
// again asks for it at the same point (F2).
static SymId routine(SymId put, int kind)
{
    if (product_recording())
    {
        product_log(PL_ROUTINE, put, (uint64_t)kind, 0);
    }
    return routine_of(put, kind);
}

SymId mir_routine(SymId put, int kind)
{
    return kind >= 0 && kind <= ROUTINE_EQUAL ? routine_of(put, kind) : 0;
}

int mir_routine_info(SymId h, SymId *put, int *kind)
{
    for (int i = 0; h && i < nsink_helpers; i++)
    {
        if (sink_helpers[i].helper == h)
        {
            *put = sink_helpers[i].put;
            *kind = sink_helpers[i].kind;
            return 1;
        }
    }
    return 0;
}

static SymId routine_of(SymId put, int kind)
{
    for (int i = 0; i < nsink_helpers; i++)
    {
        if (sink_helpers[i].put == put && sink_helpers[i].kind == kind)
        {
            return sink_helpers[i].helper;
        }
    }
    if (nsink_helpers == MAX_SINK_HELPERS)
    {
        return 0; // written inline instead
    }
    Unit *home = &cx.units[put ? SYM(put)->unit : 0]; // (0: the system's output, a []u8's bytes)
    SymId h = symbol_new(home, SYM_METHOD, 0, put ? SYM(put)->tok : 0, 0, 0);
    sink_helpers[nsink_helpers++] = (SinkHelper){put, h, (uint8_t)kind, 0};
    return h;
}

static SymId sink_helper(int kind)
{
    return routine(sink_put, kind);
}

static void sink_string(MirSlot s);
static void sink_number(MirSlot v, int is_signed);
static void sink_bool(MirSlot v);

// out.<kind>(value) through the shared routine.
static void miss_if(uint8_t op, int v, MirSlot slot, uint64_t k, uint32_t miss);
static void sink_value(int kind, MirSlot v)
{
    // (the compiler's own runs write in place: the interpreter has no routines)
    SymId h = sink_put || (!L.for_compiler && !sema_capturing()) ? sink_helper(kind) : 0;
    if (!h)
    {
        kind == SINK_STR ? sink_string(v) : kind == SINK_BOOL ? sink_bool(v) : sink_number(v, kind == SINK_INT);
        return;
    }
    if (sink_put)
    {
        MirInst *c = inst(MIR_COPY);
        c->d = SLOT_WIN | 0;
        c->a = sink_slot;
    }
    copy_slots(SLOT_WIN | (sink_put || kind != SINK_STR ? 1 : 0), v, kind == SINK_STR ? 2 : 1);
    inst(MIR_CALL)->imm = h;
}

// local_give(address, bytes) of the `[n]T` local whose pair is at p.
static void give_heap(MirSlot p)
{
    MirInst *c = inst(MIR_COPY);
    c->d = SLOT_WIN | 0;
    c->a = p;
    c = inst(MIR_COPY);
    c->d = SLOT_WIN | 1;
    c->a = p + 1;
    inst(MIR_CALL)->imm = sema_local_heap(1);
}

// A function with `[n]T` locals: their pairs start zero, and every return gives back what is
// still taken (a pair zero gives nothing). Before the tail calls are found: a call followed by
// these is not the function's last act, so none is made (the memory must outlive the callee).
static void give_heap_at_returns(void)
{
    MirFunc *f = L.f;
    if (!L.nheap_all)
    {
        return;
    }
    size_t n = f->n;
    MirInst *old = (MirInst *)malloc(n * sizeof(MirInst));
    memcpy(old, f->code, n * sizeof(MirInst));
    f->n = 0;
    for (uint32_t k = 0; k < L.nheap_all; k++)
    {
        MirInst *z = inst(MIR_ZERO);
        z->a = L.heap_all[k];
        z->imm = 2;
    }
    for (size_t i = 0; i < n; i++)
    {
        if (old[i].op == MIR_RET)
        {
            for (uint32_t k = L.nheap_all; k-- > 0;)
            {
                give_heap(L.heap_all[k]);
            }
        }
        *inst(old[i].op) = old[i];
    }
    free(old);
}

static void finish_frame(MirFunc *out);
static void write_error_names(MirSlot e);
static void bytes_loop(MirSlot pa, MirSlot pb, MirSlot n, MirSlot r);

int mir_next_helper(MirFunc *out)
{
    for (int i = 0; i < nsink_helpers; i++)
    {
        if (sink_helpers[i].lowered)
        {
            continue;
        }
        sink_helpers[i].lowered = 1;
        region_end(REGION_MIR);
        region_set_end(REGION_MIR, cx.regions[REGION_MIR].base);
        SymId put = sink_helpers[i].put;
        int kind = sink_helpers[i].kind;
        // slot 0: the `out`; then the value (a []u8: two; to the system, no `out`: from slot 0);
        // bytes.equal: the two addresses and the count
        uint32_t params = kind == ROUTINE_EQUAL ? 3 : put || kind != SINK_STR ? 2 + (kind == SINK_STR) : 2;
        L.u = &cx.units[put ? SYM(put)->unit : 0];
        L.f = out;
        L.errors = 0;
        L.top = L.max_top = params;
        L.perm = 0;
        L.nlocals = 0;
        L.ret = kind == ROUTINE_EQUAL ? T_BOOL : T_VOID;
        L.has_self = 0;
        L.struct_abi = 1; // never inlined: it is the point of having it once
        *out = (MirFunc){.u = L.u, .sym = sink_helpers[i].helper,
                         .label = put || kind != SINK_STR ? sink_labels[kind] : "out.bytes", .param_slots = params,
                         .returns = kind == ROUTINE_EQUAL, .ret_slots = kind == ROUTINE_EQUAL};
        sink_slot = 0;
        sink_put = put;
        if (kind == ROUTINE_EQUAL)
        {
            MirSlot r = temp();
            bytes_loop(0, 1, 2, r);
            into(r, 0);
        }
        else if (kind == SINK_ERROR)
        {
            write_error_names(1);
        }
        else
        {
            kind == SINK_STR ? sink_string(put ? 1 : 0) : kind == SINK_BOOL ? sink_bool(1) : sink_number(1, kind == SINK_INT);
        }
        sink_put = 0;
        inst(MIR_RET);
        finish_frame(out);
        return 1;
    }
    if (desc_init && !desc_written) // the descriptors, now that every use has asked for its own
    {
        desc_written = 1;
        region_end(REGION_MIR);
        region_set_end(REGION_MIR, cx.regions[REGION_MIR].base);
        L.u = &cx.units[0];
        L.f = out;
        L.errors = 0;
        L.top = L.max_top = 0;
        L.perm = 0;
        L.nlocals = 0;
        L.ret = T_VOID;
        L.has_self = 0;
        L.struct_abi = 1;
        *out = (MirFunc){.u = L.u, .sym = desc_init, .label = "descriptors", .param_slots = 0};
        lower_desc_init();
        inst(MIR_RET);
        finish_frame(out);
        return 1;
    }
    SymId main_fn = desc_start ? scope_find(cx.units[0].scope, "main", 4) : 0;
    if (desc_start && !start_written && main_fn && SYM(main_fn)->kind == SYM_METHOD)
    {
        // the program's entry: the descriptors, then main, whose result is this one's
        start_written = 1;
        region_end(REGION_MIR);
        region_set_end(REGION_MIR, cx.regions[REGION_MIR].base);
        L.u = &cx.units[0];
        L.f = out;
        L.errors = 0;
        L.top = L.max_top = 0;
        L.perm = 0;
        L.nlocals = 0;
        L.has_self = 0;
        L.struct_abi = 1;
        TypeId ret = sema_fn_ret(&cx.units[0], main_fn);
        L.ret = ret;
        *out = (MirFunc){.u = L.u, .sym = desc_start, .label = "start", .param_slots = 0,
                         .returns = ret != T_VOID, .ret_slots = ret != T_VOID};
        inst(MIR_CALL)->imm = desc_init;
        inst(MIR_CALL)->imm = main_fn; // its result is in its slot 0, which is this one's
        inst(MIR_RET);
        finish_frame(out);
        return 1;
    }
    nsink_helpers = 0; // all handed over: the next program starts afresh
    ndescs = 0;
    desc_written = 0;
    start_written = 0;
    return 0;
}

static void flush_pending(void)
{
    if (!npending)
    {
        return;
    }
    if (sink_put)
    {
        uint32_t top = L.top;
        sink_value(SINK_STR, text_pair(string_slot(pending, npending), npending));
        L.top = top;
        npending = 0;
        return;
    }
    MirFunc *f = L.f;
    uint8_t *bytes = (uint8_t *)region_push(REGION_MIR, (npending + 7) & ~(size_t)7);
    memcpy(bytes, pending, npending);
    if (f->nstrings == f->strings_cap)
    {
        f->strings = (MirString *)region_grow_array(REGION_MIR, f->strings, sizeof(MirString),
                                                    &f->strings_cap, f->nstrings + 1);
    }
    f->strings[f->nstrings] = (MirString){bytes, npending, 0};
    MirSlot d = temp();
    MirInst *i = inst(MIR_STR);
    i->d = d;
    i->imm = f->nstrings++;
    MirInst *w = inst(MIR_WRITE);
    w->sub = MW_STR;
    w->a = d;
    npending = 0;
}

static void add_pending(const char *p, size_t n)
{
    while (n)
    {
        if (npending == sizeof(pending))
        {
            flush_pending();
        }
        size_t k = sizeof(pending) - npending < n ? sizeof(pending) - npending : n;
        memcpy(pending + npending, p, k);
        npending += k;
        p += k;
        n -= k;
    }
}

// Is this output argument known now? Then its text is added to the pending output.
static int constant_text(NodeId a)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, a);
    const Token *t = TOK(u, n->tok);
    TypeId type = u->types[a];
    if (type_kind(type) == T_FUNC) // a function value: its name and signature (std.md §13)
    {
        char text[512];
        size_t len = sema_fn_text(u, type_ref(type), text, sizeof(text));
        add_pending(text, len);
        return 1;
    }
    SymId c = (n->kind == AST_IDENT || n->kind == AST_SELECTOR) && type == T_STR ? u->refs[a] : 0;
    NodeId vinit;
    if (c && SYM(c)->kind == SYM_CONST && !SYM(c)->owner && !is_global(c, &vinit)) // a module-level []u8 constant
    {
        const ComptimeAggregate *computed = sema_comptime_aggregate(c);
        const Unit *home = &cx.units[SYM(c)->unit];
        const AstNode *decl = NODE(home, SYM(c)->decl);
        NodeId init = decl->kind == AST_FIELD_DECL ? decl->b : decl->a;
        if (computed && computed->n == 2)
        {
            if (computed->str[0])
            {
                add_pending((const char *)computed->str[0], computed->len[0]);
            }
            return 1;
        }
        if (!computed && init && NODE(home, init)->kind == AST_STRING_LIT)
        {
            uint8_t text[4096];
            const Token *lt = TOK(home, NODE(home, init)->tok);
            if (lt->len < sizeof(text))
            {
                add_pending((const char *)text, decode_string(lt, text, sizeof(text)));
                return 1;
            }
        }
    }
    if (n->kind == AST_STRING_LIT)
    {
        for (uint32_t i = 1; i + 1 < t->len; i++)
        {
            char ch = TSTART(t)[i];
            if (ch == '\\' && i + 2 < t->len)
            {
                char e = TSTART(t)[++i];
                ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? '\0' : e;
            }
            add_pending(&ch, 1);
        }
        return 1;
    }
    if (type == T_BOOL && n->kind == AST_IDENT && !u->refs[a] &&
        ((t->len == 4 && memcmp(TSTART(t), "true", 4) == 0) ||
         (t->len == 5 && memcmp(TSTART(t), "false", 5) == 0)))
    {
        add_pending(TSTART(t), t->len);
        return 1;
    }
    uint64_t v;
    if (type_is_int(type) && const_value(a, &v))
    {
        // printed as the generated code would: unsigned for u64, signed otherwise
        int variant = type == T_INT_LIT ? c_variant(a) : int_variant(type);
        char digits[24];
        int k = 24;
        int negative = type != T_U64 && variant != MV_U64 && (int64_t)v < 0;
        uint64_t m = negative ? 0 - v : v;
        do
        {
            digits[--k] = (char)('0' + m % 10);
            m /= 10;
        } while (m);
        if (negative)
        {
            digits[--k] = '-';
        }
        add_pending(digits + k, (size_t)(24 - k));
        return 1;
    }
    return 0;
}

// print(e): a compare per error the program can name, each writing its name; one it cannot
// name (an id from elsewhere) is `error N`. The names are in the program only because it prints
// an error (G4: no name reaches a binary unless the program writes it).
static void write_text(const char *text)
{
    MirSlot str = string_slot((const uint8_t *)text, strlen(text));
    if (sink_put)
    {
        sink_value(SINK_STR, text_pair(str, strlen(text)));
        return;
    }
    MirInst *w = inst(MIR_WRITE);
    w->sub = MW_STR;
    w->a = str;
}

// print(e): the error's name, or `error N`. A test per error the program can name, so past
// ERRORS_INLINE of them the tests are a routine made once per program (and per `put`), called
// from each print: inline, prints x errors labels filled a function's 4096 (100 x 100 did not
// compile on native). The compiler's own runs keep them inline (the interpreter has no routines).
#define ERRORS_INLINE 8
static void write_error_names(MirSlot e)
{
    uint32_t n;
    const uint64_t *ids = sema_errors(&n);
    uint32_t end = new_label();
    for (uint32_t i = 0; i <= n; i++)
    {
        uint64_t id = i ? ids[i - 1] : 0;
        char name[80];
        if (id)
        {
            sema_error_name(id, name, sizeof(name));
        }
        else
        {
            snprintf(name, sizeof(name), "nil");
        }
        uint32_t next = new_label();
        miss_if(MB_NE, MV_U64, e, id, next);
        write_text(name);
        inst(MIR_JUMP)->imm = end;
        place_label(next);
    }
    write_text("error ");
    if (sink_put)
    {
        sink_value(SINK_UINT, e);
    }
    else
    {
        MirInst *w = inst(MIR_WRITE);
        w->sub = MW_UINT;
        w->a = e;
    }
    place_label(end);
}

static void write_error(MirSlot e)
{
    uint32_t n;
    sema_errors(&n);
    SymId h = n > ERRORS_INLINE && !L.for_compiler && !sema_capturing() ? sink_helper(SINK_ERROR) : 0;
    if (!h)
    {
        write_error_names(e);
        return;
    }
    flush_pending(); // the text before it goes out first
    if (sink_put)
    {
        MirInst *c = inst(MIR_COPY);
        c->d = SLOT_WIN | 0;
        c->a = sink_slot;
    }
    MirInst *c = inst(MIR_COPY);
    c->d = SLOT_WIN | 1;
    c->a = e;
    inst(MIR_CALL)->imm = h;
}

static MirSlot lower_output(NodeId args, int newline, SymId put)
{
    Unit *u = L.u;
    npending = 0;
    sink_put = 0;
    if (put) // the first argument is the `out` the bytes go to
    {
        MirSlot r = lower_as(args, type_make(T_PTR, type_make(T_STRUCT, SYM(put)->owner)));
        sink_slot = temp();
        into(r, sink_slot);
        sink_put = put;
        args = NEXT(u, args);
    }
    for (NodeId a = args; a; a = NEXT(u, a))
    {
        if (newline && a != args)
        {
            add_pending(" ", 1);
        }
        if (constant_text(a))
        {
            continue;
        }
        TypeId t = u->types[a];
        uint32_t top = L.top;
        if (contains_call(a))
        {
            flush_pending(); // the call may write too: the text before it goes out first
        }
        // a call's []u8 to the system's output: left in the window, where the routine takes it
        MirSlot s = t == T_STR && !sink_put && NODE(u, a)->kind == AST_CALL && u->refs[a] &&
                            SYM(u->refs[a])->kind == SYM_METHOD && !sema_fn_two(u->refs[a]) &&
                            sema_primitive(u, a) == PRIM_NONE
                        ? lower_call(a)
                        : lower_expr(a);
        if (t == T_ERROR) // print(e): its name (nil, bad_input, panic.division), or `error N`
        {
            flush_pending();
            write_error(s);
            L.top = top;
            continue;
        }
        uint8_t sub;
        if (t == T_STR)
        {
            sub = MW_STR;
        }
        else if (t == T_BOOL)
        {
            sub = MW_BOOL;
        }
        else if (t == T_U64)
        {
            sub = MW_UINT;
        }
        else if (type_is_int(t))
        {
            sub = MW_INT;
        }
        else
        {
            unsupported(NODE(u, a)->tok, "printing a value of this type");
            L.top = top;
            continue;
        }
        flush_pending();
        if (sub == MW_STR) // a []u8: its bytes, to the `out` or to the system's output
        {
            sink_value(SINK_STR, s);
            L.top = top;
            continue;
        }
        if (sink_put)
        {
            sink_value(sub == MW_STR    ? SINK_STR
                       : sub == MW_BOOL ? SINK_BOOL
                       : sub == MW_INT  ? SINK_INT
                                        : SINK_UINT,
                       s);
            L.top = top;
            continue;
        }
        MirInst *i = inst(MIR_WRITE);
        i->a = s;
        i->sub = sub;
        L.top = top;
    }
    if (newline)
    {
        add_pending("\n", 1);
    }
    flush_pending();
    sink_put = 0;
    return temp();
}

static uint32_t struct_slots(SymId s)
{
    return slots_of(type_make(T_STRUCT, s));
}

// Fields are where C puts them (sema/layout.c), read and written in their own width.
// A field placed with `@`: a device register. Its loads and stores are marked MIR_MEM_DEVICE.
static int field_is_register(SymId field)
{
    const Unit *home = &cx.units[SYM(field)->unit];
    return SYM(field)->decl && (NODE(home, SYM(field)->decl)->flags & AST_F_PLACED) != 0;
}

static int struct_is_registers(TypeId t)
{
    if (type_kind(t) != T_STRUCT)
    {
        return 0;
    }
    SymId s = type_ref(t);
    const Unit *home = &cx.units[SYM(s)->unit];
    for (NodeId m = NODE(home, SYM(s)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind == AST_FIELD_DECL && (NODE(home, m)->flags & AST_F_PLACED))
        {
            return 1;
        }
    }
    return 0;
}

static uint64_t field_offset(SymId field)
{
    return field_offset_of(field);
}

// A field with bytes (std.md §10: one nothing reads, or a constant, has none).
static int field_stored(SymId field)
{
    return layout_field_use(field, NULL) == FIELD_KEPT;
}

// A read of a field that has no bytes: its constant (0 for one nothing reads, which no code does).
static MirSlot field_constant(SymId field)
{
    uint64_t v = 0;
    layout_field_use(field, &v);
    TypeId t = sema_value_type(&cx.units[SYM(field)->unit], field);
    int var = int_variant(t);
    return emit_const(var >= 0 ? mir_normalize(v, var) : v);
}

static TypeId field_type(SymId field)
{
    return sema_value_type(&cx.units[SYM(field)->unit], field);
}

// The struct st at src + soff, copied to dst + doff (both addresses), one field at a time in its
// width: a struct held in another sits at any offset its alignment allows, so it is not whole
// slots. A field with no bytes is not copied; padding is not either.
static void copy_typed(MirSlot dst, uint32_t doff, MirSlot src, uint32_t soff, TypeId t);

// k words from the memory at src + soff to the memory at dst + doff.
static void copy_words(MirSlot dst, uint32_t doff, MirSlot src, uint32_t soff, uint32_t k)
{
    for (uint32_t j = 0; j < k; j++)
    {
        MirSlot v = temp();
        MirInst *ld = inst(MIR_LOAD);
        ld->var = MV_U64;
        ld->d = v;
        ld->a = src;
        ld->imm = soff + 8 * j;
        MirInst *st = inst(MIR_STORE);
        st->var = MV_U64;
        st->a = dst;
        st->b = v;
        st->imm = doff + 8 * j;
    }
}

// k slots into the memory at dst + doff, a word each.
static void store_words(MirSlot dst, uint32_t doff, MirSlot from, uint32_t k)
{
    for (uint32_t j = 0; j < k; j++)
    {
        MirInst *st = inst(MIR_STORE);
        st->var = MV_U64;
        st->a = dst;
        st->b = from + j;
        st->imm = doff + 8 * j;
    }
}

static void copy_fields(MirSlot dst, uint32_t doff, MirSlot src, uint32_t soff, SymId st)
{
    Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL || layout_member_gone(st, m))
        {
            continue;
        }
        TypeId ft = sema_type_of(home, NODE(home, m)->a, st);
        uint32_t off = layout_member_offset(st, m);
        copy_typed(dst, doff + off, src, soff + off, ft); // a struct, an array (of structs too), a scalar
    }
}

// A value of type t from address src + soff to dst + doff, field by field in each one's width.
static void copy_typed(MirSlot dst, uint32_t doff, MirSlot src, uint32_t soff, TypeId t)
{
    if (is_struct(t))
    {
        copy_fields(dst, doff, src, soff, type_ref(t));
        return;
    }
    if (is_dyn(t)) // a slice: its address and its length, two words
    {
        copy_words(dst, doff, src, soff, 2);
        return;
    }
    uint32_t n = is_array(t) ? type_len(t) : 1;
    TypeId et = is_array(t) ? type_ref(t) : t;
    uint32_t w = type_layout(et).size;
    for (uint32_t e = 0; e < n; e++)
    {
        if (is_struct(et))
        {
            copy_fields(dst, doff + e * w, src, soff + e * w, type_ref(et));
            continue;
        }
        if (is_dyn(et)) // an array of []u8: two words each
        {
            copy_words(dst, doff + e * w, src, soff + e * w, 2);
            continue;
        }
        MirSlot v = temp();
        MirInst *ld = inst(MIR_LOAD);
        ld->var = (uint8_t)mem_variant(et);
        ld->d = v;
        ld->a = src;
        ld->imm = soff + e * w;
        MirInst *st = inst(MIR_STORE);
        st->var = (uint8_t)mem_variant(et);
        st->a = dst;
        st->b = v;
        st->imm = doff + e * w;
    }
}

// The address of a module-level variable's block, plus off.
static MirSlot global_addr(SymId var, uint32_t off)
{
    MirInst *g = inst(MIR_GADDR);
    g->d = temp();
    g->imm = global_index(var);
    if (!off)
    {
        return g->d;
    }
    MirSlot at = temp();
    bini(MB_ADD, MV_U64, at, g->d, off);
    return at;
}

static void global_store_fields(SymId var, uint32_t goff, MirSlot src, uint32_t off, TypeId t)
{
    MirSlot base = global_addr(var, 0);
    copy_typed(base, goff, src, off, t);
}

static void global_load_fields(SymId var, uint32_t goff, MirSlot dst, uint32_t off, TypeId t)
{
    MirSlot base = global_addr(var, 0);
    copy_typed(dst, off, base, goff, t);
}

// k slots from src to dst, in the order that is safe when the blocks overlap.
static void copy_slots(MirSlot dst, MirSlot src, uint32_t k)
{
    if (dst == src)
    {
        return;
    }
    if (k > MOVE_MIN) // an array or a big struct: one block copy, not an instruction per slot
    {
        MirInst *m = inst(MIR_MOVE);
        m->d = dst;
        m->a = src;
        m->imm = k;
        return;
    }
    for (uint32_t i = 0; i < k; i++)
    {
        uint32_t j = dst > src ? k - 1 - i : i;
        MirInst *c = inst(MIR_COPY);
        c->d = dst + j;
        c->a = src + j;
    }
}

// A string or struct value the compiler computed (docs/comptime.md): its numbers as constants,
// its strings as the program's own strings.
static MirSlot computed_string(const ComptimeAggregate *c)
{
    return text_pair(string_slot(c->str[0], c->len[0]), c->len[0]);
}

// (a []u8's address slot is marked; its length is the next slot's number)
static void computed_struct_into(const ComptimeAggregate *c, MirSlot dst)
{
    for (uint32_t j = 0; j < c->n; j++)
    {
        if (c->str[j])
        {
            bini(MB_ADD, MV_U64, dst + j, string_slot(c->str[j], c->len[j]), 8);
            continue;
        }
        into(emit_const(c->slots[j]), dst + j);
    }
}

// The struct value `id` into the k slots at dst.
// `point{ x, y: e }` into the struct's slots at `block`: at zero when the fields leave padding,
// then each member stored at its offset, in its width.
// One member of a struct literal, computed and stored in the block at addr.
static void literal_member(NodeId f, SymId member, MirSlot addr)
{
    Unit *u = L.u;
    if (is_struct(field_type(member))) // a struct held in this one: its fields, at its offset
    {
        MirSlot from = lower_struct_addr(NODE(u, f)->a);
        copy_fields(addr, (uint32_t)field_offset(member), from, 0, type_ref(field_type(member)));
        return;
    }
    if (is_dyn(field_type(member))) // a slice held in it: its address and length
    {
        MirSlot from = dyn_slots(NODE(u, f)->a);
        if (field_stored(member)) // (one nothing reads has no bytes: its value is computed, not stored)
        {
            store_words(addr, (uint32_t)field_offset(member), from, 2);
        }
        return;
    }
    if (is_array(field_type(member))) // an array held in it: its elements, from where they are
    {
        MirSlot from = array_addr(NODE(u, f)->a, NODE(u, f)->tok);
        if (field_stored(member))
        {
            copy_typed(addr, (uint32_t)field_offset(member), from, 0, field_type(member));
        }
        return;
    }
    MirSlot value = lower_as(NODE(u, f)->a, field_type(member));
    if (!field_stored(member))
    {
        return; // computed (it may call something), but it has nowhere to go
    }
    MirInst *st = inst(MIR_STORE);
    st->var = (uint8_t)mem_variant(field_type(member));
    st->a = addr;
    st->b = value;
    st->imm = field_offset(member);
}

static void struct_literal_at(NodeId id, MirSlot block)
{
    Unit *u = L.u;
    TypeId t = u->types[id];
    uint32_t words = slots_of(t), bytes = 0;
    for (NodeId f = NODE(u, id)->a; f; f = NEXT(u, f))
    {
        SymId member = u->refs[f];
        bytes += member && SYM(member)->kind == SYM_FIELD && field_stored(member) ? type_layout(field_type(member)).size
                                                                                  : 0;
    }
    if (bytes != 8 * words) // padding: every byte of the value is defined
    {
        MirInst *z = inst(MIR_ZERO);
        z->a = block;
        z->imm = words;
    }
    MirInst *a = inst(MIR_ADDR);
    MirSlot addr = temp();
    a->d = addr;
    a->a = block;
    a->imm = words;
    Fork k = fork_begin(id);
    for (NodeId f = NODE(u, id)->a; f; f = NEXT(u, f))
    {
        SymId member = u->refs[f];
        if (!member || SYM(member)->kind != SYM_FIELD)
        {
            continue; // the checker reported it
        }
        fork_branch(&k, !NEXT(u, f));
        literal_member(f, member, addr);
        fork_branch_end(&k);
    }
    fork_end(&k);
}

// The same, in a block of its own: a member's value may read where the result goes.
static MirSlot struct_literal_block(NodeId id)
{
    MirSlot block = temp_n(slots_of(L.u->types[id]));
    struct_literal_at(id, block);
    return block;
}

// typeof(X) as a value into the k slots at dst: the descriptor's constants, or an *any's copied
// from its descriptor. 0 if id is not a typeof.
static int typeof_into(NodeId id, MirSlot dst, uint32_t k)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    uint64_t desc[4];
    TypeId named = sema_named_type(u, id);
    int a_type = named != T_NONE && sema_std_type() && u->types[id] == type_make(T_STRUCT, sema_std_type());
    if (a_type)
    {
        sema_type_desc(named, desc); // `describe(point)`: the type's descriptor
    }
    if (a_type || sema_typeof_desc(u, id, desc))
    {
        for (uint32_t j = 0; j < k && j < 4; j++)
        {
            into(emit_const(desc[j]), dst + j);
        }
        if (k > 4) // members: the descriptor's table (0 for a type with no fields)
        {
            TypeId t = a_type ? named : u->types[n->b];
            if (type_kind(t) == T_TYPE)
            {
                t = type_make(T_STRUCT, type_ref(t));
            }
            into(desc[3] ? desc_address(t, 5) : emit_const(0), dst + 4);
        }
        return 1;
    }
    if (n->kind != AST_CALL || sema_primitive(u, id) != PRIM_TYPEID || !n->b)
    {
        return 0;
    }
    MirSlot from = any_descriptor(n->b);
    for (uint32_t j = k; j-- > 0;)
    {
        MirInst *i = inst(MIR_LOAD);
        i->var = MV_U64;
        i->d = dst + j;
        i->a = from;
        i->imm = 8 * j;
    }
    return 1;
}

// `b.inner`, or `inner` through implicit self: the struct field it names, or 0.
static SymId held_struct(NodeId id)
{
    const AstNode *n = NODE(L.u, id);
    SymId s = n->kind == AST_SELECTOR || n->kind == AST_IDENT ? L.u->refs[id] : 0;
    return s && SYM(s)->kind == SYM_FIELD && is_struct(field_type(s)) ? s : 0;
}

// Its address: the holder's (self's for a bare name) plus its offset, so a write reaches the holder.
static MirSlot held_struct_addr(NodeId id, SymId field, int *ok)
{
    const AstNode *n = NODE(L.u, id);
    *ok = 1;
    MirSlot outer = n->kind == AST_SELECTOR ? lower_field_base(n->a, n->tok, ok) : 0;
    if (!*ok)
    {
        return outer;
    }
    MirSlot at = temp();
    bini(MB_ADD, MV_U64, at, outer, field_offset(field));
    return at;
}

// A struct field as a value: its slots, copied out of the holder.
static MirSlot held_struct_value(NodeId id)
{
    MirSlot d = temp_n(slots_of(L.u->types[id]));
    lower_struct_into(id, d);
    return d;
}

static void lower_struct_into(NodeId id, MirSlot dst)
{
    if (is_dyn(L.u->types[id])) // a slice, a []u8: made in slots of its own (they may read dst's)
    {
        const AstNode *v = NODE(L.u, id);
        while (v->kind == AST_PAREN_GROUP)
        {
            v = NODE(L.u, v->a);
        }
        if (v->kind == AST_STRING_LIT || v->kind == AST_CALL || (v->kind == AST_IDENT && !L.u->refs[v - L.u->nodes.data]))
        {
            dyn_into(id, dst); // text, a call's result, a local's: nothing read after the first word is written
            return;
        }
        MirSlot b = temp_n(2);
        dyn_into(id, b);
        copy_slots(dst, b, 2);
        return;
    }
    // The result's slots (dst 0) hold the parameters (and self) until the value is made: a struct
    // copied out of memory a parameter leads to (an element, a field, a load) is made in a block
    // of its own, then moved there. Copied straight in, its first field overwrote the address
    // its next ones are read through.
    const AstNode *top = NODE(L.u, id);
    SymId top_field = top->kind == AST_SELECTOR ? L.u->refs[id] : 0;
    if (dst == 0 && (top->kind == AST_INDEX || (top_field && SYM(top_field)->kind == SYM_FIELD) ||
                     (top->kind == AST_CALL && sema_primitive(L.u, id) == PRIM_LOAD)))
    {
        uint32_t k = slots_of(L.u->types[id]);
        MirSlot blk = temp_n(k);
        lower_struct_into(id, blk);
        copy_slots(dst, blk, k);
        return;
    }
    if (NODE(L.u, id)->kind == AST_INDEX) // an element of an array of structs: copied out, field by field
    {
        TypeId et = L.u->types[id];
        MirSlot src = lower_struct_addr(id);
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = dst;
        a->imm = slots_of(et);
        copy_fields(a->d, 0, src, 0, type_ref(et));
        return;
    }
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    TypeId t = u->types[id];
    uint32_t k = slots_of(t);
    MirSlot base;
    if (n->kind == AST_STRUCT_LIT && n->aux == 3) // `p = {}`: every field 0
    {
        MirInst *z = inst(MIR_ZERO);
        z->a = dst;
        z->imm = k;
        return;
    }
    if (typeof_into(id, dst, k))
    {
        return;
    }
    if (n->kind == AST_CALL && sema_primitive(u, id) == PRIM_LOAD && n->b) // load(S, p, offset): a struct
    {
        NodeId p = NEXT(u, n->b), off = NEXT(u, p);
        MirSlot at = lower_expr(p);
        uint64_t c;
        uint32_t imm = 0;
        if (const_value(off, &c) && c < 0x7fffffffull)
        {
            imm = (uint32_t)c;
        }
        else
        {
            MirSlot o = lower_as(off, T_U64);
            MirSlot sum = temp();
            MirInst *add = inst(MIR_BIN);
            add->sub = MB_ADD;
            add->var = MV_U64;
            add->d = sum;
            add->a = at;
            add->b = o;
            at = sum;
        }
        MirInst *z = inst(MIR_ZERO);
        z->a = dst;
        z->imm = k;
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = dst;
        a->imm = k;
        copy_fields(a->d, 0, at, imm, type_ref(t));
        return;
    }
    if (!type_layout(t).size)
    {
        unsupported(n->tok, "a struct with a field that has no layout yet");
        return;
    }
    if (n->kind == AST_PAREN_GROUP)
    {
        lower_struct_into(n->a, dst);
        return;
    }
    if (n->kind == AST_STRUCT_LIT)
    {
        copy_slots(dst, struct_literal_block(id), k);
        return;
    }
    if (is_self_ident(id) && L.has_self)
    {
        // Read through the reference in slot 0, last slot first: when the value goes to the
        // result (dst = 0), the reference is overwritten only by the last read.
        for (uint32_t j = k; j-- > 0;)
        {
            MirInst *i = inst(MIR_LOAD);
            i->var = MV_U64;
            i->sub = struct_is_registers(t) ? MIR_MEM_DEVICE : 0;
            i->d = dst + j;
            i->a = 0;
            i->imm = 8 * j;
        }
        return;
    }
    if (n->kind == AST_IDENT && !u->refs[id] && find_local(token_name(TOK(u, n->tok)), &base))
    {
        copy_slots(dst, base, k);
        return;
    }
    if (n->kind == AST_CALL)
    {
        copy_slots(dst, lower_call(id), k); // the result is in the window: taken at once
        return;
    }
    if (n->kind == AST_MATCH && (n->aux & MATCH_ERRORS)) // `edge(k).(error: point{ ... })`
    {
        copy_slots(dst, lower_error_match(id, t, 0), k);
        return;
    }
    if (n->kind == AST_MATCH) // `if k { 0: point{ ... }, _: p }`: an arm may read what dst holds
    {
        copy_slots(dst, lower_match(id, t), k);
        return;
    }
    SymId gvar;
    uint32_t leaf;
    if ((n->kind == AST_IDENT || n->kind == AST_SELECTOR) && global_path(id, &gvar, &leaf))
    {
        // a module-level struct variable (or a struct in one): its block, field by field
        MirInst *z = inst(MIR_ZERO);
        z->a = dst;
        z->imm = k;
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = dst;
        a->imm = k;
        global_load_fields(gvar, leaf, a->d, 0, t);
        return;
    }
    if (n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_STAR) // `*p`: the struct p points to
    {
        MirSlot from = lower_expr(n->a);
        for (uint32_t j = k; j-- > 0;) // last slot first, as for self (dst may hold p)
        {
            MirInst *i = inst(MIR_LOAD);
            i->var = MV_U64;
            i->sub = struct_is_registers(t) ? MIR_MEM_DEVICE : 0;
            i->d = dst + j;
            i->a = from;
            i->imm = 8 * j;
        }
        return;
    }
    SymId held = n->kind == AST_SELECTOR || n->kind == AST_IDENT ? u->refs[id] : 0;
    if (held && SYM(held)->kind == SYM_FIELD) // `b.corner` (`corner` of self): the struct held in b, copied out
    {
        int ok = 1;
        MirSlot outer = n->kind == AST_SELECTOR ? lower_field_base(n->a, n->tok, &ok) : 0;
        if (!ok)
        {
            return;
        }
        MirInst *z = inst(MIR_ZERO);
        z->a = dst;
        z->imm = k;
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = dst;
        a->imm = k;
        copy_fields(a->d, 0, outer, (uint32_t)field_offset(held), type_ref(t));
        return;
    }
    const ComptimeAggregate *computed = (n->kind == AST_IDENT || n->kind == AST_SELECTOR) && u->refs[id]
                                            ? sema_comptime_aggregate(u->refs[id])
                                            : NULL;
    if (computed && computed->n == k)
    {
        computed_struct_into(computed, dst); // a module-level struct the compiler computed
        return;
    }
    unsupported(n->tok, "this struct value");
}

static MirSlot lower_field_base(NodeId base, uint32_t tok, int *ok);

// The address of a struct value: self, a local's block, a struct field of one, or a fresh block
// in the constructor area (a method may keep the reference it is given, as `new` does, so it outlives the
// statement).
static MirSlot lower_struct_addr(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    int part = hold_find(id);
    if (part >= 0)
    {
        return hold_slot(part, 1, lower_struct_addr);
    }
    if (is_self_ident(id) && L.has_self)
    {
        return 0;
    }
    if (n->kind == AST_PAREN_GROUP)
    {
        return lower_struct_addr(n->a);
    }
    if (n->kind == AST_INDEX) // `people[i]`: the element where it is (a write through it reaches the array)
    {
        uint32_t off;
        MirSlot at = element_addr(id, &off);
        if (!off)
        {
            return at;
        }
        MirSlot moved = temp();
        bini(MB_ADD, MV_U64, moved, at, off);
        return moved;
    }
    SymId field = held_struct(id);
    SymId gvar;
    uint32_t gleaf;
    if ((n->kind == AST_IDENT || n->kind == AST_SELECTOR) && global_path(id, &gvar, &gleaf))
    {
        return global_addr(gvar, gleaf); // a module-level struct (or one in it): where it is
    }
    if (field)
    {
        // `p.right`: the field where it is, inside p (a method's write through it reaches p)
        int ok;
        return held_struct_addr(id, field, &ok);
    }
    uint32_t k = slots_of(u->types[id]);
    MirSlot base;
    if (!(n->kind == AST_IDENT && !u->refs[id] && find_local(token_name(TOK(u, n->tok)), &base)))
    {
        base = SLOT_PERM | L.perm;
        L.perm += k;
        lower_struct_into(id, base);
    }
    MirInst *a = inst(MIR_ADDR);
    a->d = temp();
    a->a = base;
    a->imm = k;
    return a->d;
}


// A value of type t into its slots at dst: a struct's and a slice's are several.
static void value_into(NodeId id, TypeId t, MirSlot dst)
{
    if (is_multi(t))
    {
        lower_struct_into(id, dst);
        return;
    }
    into(lower_as(id, t), dst);
}

// The end of a call whose arguments are computed: inlined, or copied into the window and called.
static void error_up(MirSlot err);
static NodeId arena_argument(NodeId call);
static void copy_fields(MirSlot dst, uint32_t doff, MirSlot src, uint32_t soff, SymId st);
static uint32_t struct_slots(SymId s);

// `call(n, a, ...)` (std.sys.call): every value is computed first (one may call something, which
// reuses the window), then the number and six arguments go to the window's slots 0 to 6 (0 for
// one not given), and the system's result comes back in slot 0. A number is widened to 64 bits
// by its sign, a reference is its address, a []u8 is the address of its bytes (after its length).
static MirSlot lower_sys_call(NodeId id)
{
    Unit *u = L.u;
    if (!sema_capturing() && target_get()->os != TOS_LINUX) // (the compiler itself makes none)
    {
        unsupported(NODE(u, NODE(u, id)->a)->tok, "a system call on a target that is not Linux");
    }
    MirSlot vals[7];
    int n = 0;
    for (NodeId a = NODE(u, id)->b; a && n < 7; a = NEXT(u, a))
    {
        TypeId t = u->types[a];
        if (t == T_STR)
        {
            vals[n] = dyn_slots(a); // the address of its bytes (its first slot)
        }
        else if (type_is_int(t))
        {
            vals[n] = lower_as(a, t == T_INT_LIT || is_signed(int_variant(t)) ? T_I64 : T_U64);
        }
        else
        {
            vals[n] = lower_expr(a); // a reference, a bool
        }
        n++;
    }
    for (int j = 0; j < 7; j++)
    {
        into(j < n ? vals[j] : emit_const(0), SLOT_WIN | (MirSlot)j);
    }
    MirInst *call = inst(MIR_CALL);
    call->sub = MIR_CALL_SYS;
    call->imm = 0;
    MirSlot r = temp();
    into(SLOT_WIN | 0, r);
    return r;
}

static MirSlot finish_call(NodeId id, SymId fn, const Inlinable *inline_body, MirSlot *args, const uint32_t *argk,
                           const uint32_t *argw, int nargs)
{
    Unit *u = L.u;
    if (inline_body)
    {
        // the body reads slot by slot: an argument of two slots (a slice) gives two
        uint32_t nslots = 0;
        for (int i = 0; i < nargs; i++)
        {
            nslots = argw[i] + argk[i] > nslots ? argw[i] + argk[i] : nslots;
        }
        MirSlot few[64];
        MirSlot *slots = nslots <= 64 ? few : (MirSlot *)malloc(nslots * sizeof(MirSlot));
        for (int i = 0; i < nargs; i++)
        {
            for (uint32_t j = 0; j < argk[i]; j++)
            {
                slots[argw[i] + j] = args[i] + j;
            }
        }
        MirSlot result = splice(inline_body, slots, (int)nslots);
        if (slots != few)
        {
            free(slots);
        }
        if (sema_fn_ret(u, fn) == T_VOID)
        {
            return temp();
        }
        if (is_temp(result))
        {
            return result;
        }
        MirInst *r = inst(MIR_COPY);
        r->d = temp();
        r->a = result;
        return r->d;
    }
    for (int i = 0; i < nargs; i++)
    {
        if (argk[i] == 1)
        {
            into(args[i], SLOT_WIN | argw[i]);
        }
        else
        {
            copy_slots(SLOT_WIN | argw[i], args[i], argk[i]);
        }
    }
    Fork *branch = L.fork && id != L.guard_call && !sema_raises_nothing(fn) ? L.fork : NULL;
    MirSlot block = branch ? fork_enter(branch) : 0;
    MirInst *call = inst(MIR_CALL);
    call->imm = fn;
    if (branch) // a panic below ends the branch: it comes back here
    {
        call->sub = MIR_CALL_FORK;
        uint32_t ok = new_label();
        jump_to(MIR_JZ, fork_word(block, 2), ok);
        fork_set(block, 2, emit_const(0));
        jump_to(MIR_JUMP, 0, branch->next);
        place_label(ok);
    }
    if (id && id == L.guard_call) // `n, e := f()`: a boundary, a panic below comes back here
    {
        TypeId rt = sema_fn_ret(u, fn);
        uint32_t k = rt == T_VOID ? 0 : slots_of(rt);
        if (k > 127)
        {
            unsupported(NODE(u, id)->tok, "a boundary on a call whose value takes more than 127 slots");
        }
        call->sub = MIR_CALL_GUARD;
        call->var = (uint8_t)(k << 1 | (sema_fn_fails(fn) ? 1u : 0u)); // (no slot field: passes rename those)
        MirSlot val = k > 1 ? temp_n(k) : temp(), err = temp();
        if (k > 1)
        {
            copy_slots(val, SLOT_WIN | 0, k); // a struct value: its slots
        }
        else if (k)
        {
            into(SLOT_WIN | 0, val);
        }
        into(SLOT_WIN | k, err);
        L.handled_error = err;
        return val;
    }
    if (sema_fn_two(fn)) // the value, then its error (or 1 for nil) in the next slot (guards.md §5)
    {
        TypeId rt = sema_fn_ret(u, fn);
        uint32_t k = rt == T_VOID ? 0 : slots_of(rt);
        MirSlot val = k > 1 ? temp_n(k) : temp(), err = temp();
        if (k > 1)
        {
            copy_slots(val, SLOT_WIN | 0, k); // a struct value: its slots
        }
        else if (k)
        {
            into(SLOT_WIN | 0, val);
        }
        into(SLOT_WIN | k, err);
        if (id && id == L.handled_call)
        {
            L.handled_error = err; // `n, e := f()`: the binding takes it
        }
        else if (sema_fn_fails(fn))
        {
            error_up(err); // `n := f()`: an error goes up
        }
        return val;
    }
    if (sema_fn_ret(u, fn) == T_VOID)
    {
        return temp();
    }
    if (is_multi(sema_fn_ret(u, fn)) || is_array(sema_fn_ret(u, fn)))
    {
        return SLOT_WIN | 0; // a struct, slice or array result: the caller copies its slots before any call
    }
    // The result is in the callee's slot 0. It is copied out at once: the next call reuses the
    // window. When this copy is the last instruction, its user can take the value straight.
    MirInst *r = inst(MIR_COPY);
    r->d = temp();
    r->a = SLOT_WIN | 0;
    return r->d;
}

// A call's values, as many as it passes: each one's slot, the slots it takes and where in the
// callee's window (study §3.4: they were 256 at most). One allocation; call_args_free.
typedef struct
{
    MirSlot *args;
    uint32_t *argk, *argw;
} CallArgs;

static CallArgs call_args(uint32_t n)
{
    n = n ? n : 1;
    char *m = (char *)calloc(n, sizeof(MirSlot) + 2 * sizeof(uint32_t));
    if (!m)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    CallArgs c = {(MirSlot *)m, (uint32_t *)(m + n * sizeof(MirSlot)),
                  (uint32_t *)(m + n * (sizeof(MirSlot) + sizeof(uint32_t)))};
    return c;
}

static void call_args_free(CallArgs *c)
{
    free(c->args); // (the start of the one allocation)
}

// The values a call of fn passes before a literal's captures: the receiver and each parameter.
static uint32_t call_values(SymId fn)
{
    uint32_t n = SYM(fn)->owner ? 1 : 0;
    for (NodeId p = sema_fn_params(L.u, fn); p; p = NEXT(&cx.units[SYM(fn)->unit], p))
    {
        n++;
    }
    return n;
}

// A bound call's arguments (`a := f(x)`, then `a()`), as f's window takes them: the receiver,
// then each parameter (a struct: its slots). Returns the slots they take in all.
static uint32_t bound_args(SymId fn, uint32_t *argk, uint32_t *argw, int *nargs)
{
    Unit *u = L.u;
    uint32_t win = 0;
    int n = 0;
    if (SYM(fn)->owner)
    {
        argk[n] = 1;
        argw[n++] = win++;
    }
    const Unit *home = &cx.units[SYM(fn)->unit];
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(home, p))
    {
        TypeId pt = sema_param_type(u, fn, p);
        uint32_t k = is_site_param(home, p, pt) ? 1 : is_struct(pt) || is_dyn(pt) ? slots_of(pt) : 1;
        argk[n] = k;
        argw[n++] = win;
        win += k;
    }
    *nargs = n;
    return win;
}

// `a := f(x)` that the body calls as `a()`: the arguments now, in a block of the frame; no call.
static void lower_bound_args(NodeId define, uint32_t top)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, define);
    const AstNode *call = NODE(u, n->a);
    const AstNode *callee = NODE(u, call->a);
    SymId fn = u->refs[n->a];
    CallArgs ca = call_args(call_values(fn));
    uint32_t *argw = ca.argw;
    int na;
    uint32_t k = bound_args(fn, ca.argk, argw, &na);
    MirSlot block = temp_n(k ? k : 1);
    int i = 0;
    if (SYM(fn)->owner)
    {
        MirSlot r = callee->kind == AST_SELECTOR
                        ? lower_as(callee->a, type_make(T_PTR, type_make(T_STRUCT, SYM(fn)->owner)))
                        : 0; // a bare member name, through implicit self
        into(r, block);
        i = 1;
    }
    const Unit *home = &cx.units[SYM(fn)->unit];
    NodeId param = sema_fn_params(u, fn);
    for (NodeId a = call->b; a && param && i < na; a = NEXT(u, a), param = NEXT(home, param), i++)
    {
        TypeId pt = sema_param_type(u, fn, param);
        if (is_site_param(home, param, pt))
        {
            into(site_word(a, call->tok, fn), block + argw[i]);
            continue;
        }
        value_into(a, pt, block + argw[i]);
    }
    call_args_free(&ca);
    push_local_n(token_name(TOK(u, n->tok)), block, k ? k : 1);
    L.top = top + (k ? k : 1);
}

// `a()`: f with the arguments its binding computed (copied: an inlined body may write them).
static MirSlot lower_bound_call(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    SymId fn = u->refs[id];
    MirSlot block;
    if (!find_local(token_name(TOK(u, NODE(u, n->a)->tok)), &block))
    {
        unsupported(n->tok, "this bound call");
        return temp();
    }
    if (opt.audit)
    {
        audit_call(L.f->sym, fn);
    }
    const Inlinable *inline_body = inlinable_for(fn);
    if (inline_body && inline_body->n > INLINE_MAX && !L.loops)
    {
        inline_body = NULL;
    }
    CallArgs ca = call_args(call_values(fn));
    MirSlot *args = ca.args;
    uint32_t *argk = ca.argk, *argw = ca.argw;
    int na;
    bound_args(fn, argk, argw, &na);
    for (int i = 0; i < na; i++)
    {
        args[i] = block + argw[i];
        if (inline_body)
        {
            MirSlot c = argk[i] == 1 ? temp() : temp_n(argk[i]);
            if (argk[i] == 1)
            {
                into(args[i], c);
            }
            else
            {
                copy_slots(c, args[i], argk[i]);
            }
            args[i] = c;
        }
    }
    MirSlot made = finish_call(id, fn, inline_body, args, argk, argw, na);
    call_args_free(&ca);
    return made;
}

// What a call to fn passes after its arguments, and under which name the caller has each: a
// literal's captures (the caller's own name, or, in a specialization made for that literal, the
// name it keeps them under), then those of the literals a specialization fn was made for.
typedef struct
{
    NameId name;
    TypeId type;
} CaptureFrom;

// The list is the caller's to free (*out); returns its length.
static uint32_t captures_passed(SymId fn, CaptureFrom **out)
{
    uint32_t cap = 16;
    *out = (CaptureFrom *)malloc(cap * sizeof(CaptureFrom));
    uint32_t n = 0;
    const SymId *mine; // the literals the function being lowered was made for
    uint32_t nm = sema_spec_functions(L.f->sym, &mine);
    const SymId *given; // fn itself, then the literals it was made for
    uint32_t ng = sema_spec_functions(fn, &given);
    for (uint32_t l = 0; l <= ng; l++)
    {
        SymId lit = l ? given[l - 1] : fn;
        int kept = 0; // this caller keeps the literal's captures under its own names
        for (uint32_t m = 0; m < nm && !kept; m++)
        {
            kept = mine[m] == lit;
        }
        uint32_t c;
        Capture *caps = sema_captures_all(lit, &c);
        for (uint32_t i = 0; i < c; i++)
        {
            if (n == cap)
            {
                cap *= 2;
                *out = (CaptureFrom *)realloc(*out, cap * sizeof(CaptureFrom));
            }
            if (!*out)
            {
                fprintf(stderr, "fatal: out of memory\n");
                exit(2);
            }
            (*out)[n].name = kept ? sema_capture_name(lit, caps[i].name) : caps[i].name;
            (*out)[n++].type = caps[i].type;
        }
        free(caps);
    }
    return n;
}

// A []u8 made while the program runs, as a trap reads one: a length word and the bytes after it,
// copied into a block of the frame, TRAP_PIECE of them. A part of a trap longer than that goes in as
// many pieces as it takes (`pieces`); a site given to a call is one word, so it is its first piece.
// `tok` and `panic`: where the trap is, and its number: a fork that keeps no text (`fork_message := 0`)
// says that instead of what is gone with the frame (mir.h, FORK_MADE).
#define TRAP_PIECE 600
static MirSlot trap_made(MirSlot s, int pieces, uint32_t tok, int panic)
{
    Unit *u = L.u;
    int stands = !build_fork_message();
    uint32_t words = 1 + (TRAP_PIECE + 7) / 8 + (stands ? 1 : 0);
    MirSlot block = SLOT_PERM | L.perm;
    L.perm += words;
    MirSlot at = temp(), left = temp(), n = temp(), p = temp(), q = temp(), b = temp();
    MirInst *a = inst(MIR_ADDR);
    a->d = at;
    a->a = block;
    a->imm = words;
    if (stands)
    {
        int line, col;
        source_pos(u->src, TSTART(TOK(u, tok)), &line, &col);
        char place[540], shown[540], text[600];
        int pl = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
        trap_place(place, pl < 0 ? 0 : (size_t)pl >= sizeof(place) ? sizeof(place) - 1 : (size_t)pl, shown,
                   sizeof(shown));
        int tl = snprintf(text, sizeof(text), "%s: %s\n", shown, panic == PANIC_ASSERT ? "assert is false" : "panic");
        MirSlot whole = string_slot((const uint8_t *)text, (size_t)(tl < 0 ? 0 : tl));
        L.f->strings[L.f->nstrings - 1].panic = (uint8_t)panic;
        fork_set(at, 0, whole);
        bini(MB_ADD, MV_U64, at, at, 8);
    }
    into(s + 1, left);
    into(s, p);
    uint32_t again = new_label(), fits = new_label(), top = new_label(), end = new_label();
    place_label(again);
    into(left, n);
    bini(MB_GT, MV_U64, b, n, TRAP_PIECE);
    jump_to(MIR_JZ, b, fits);
    MirInst *k = inst(MIR_CONST);
    k->d = n;
    k->imm = TRAP_PIECE;
    place_label(fits);
    MirInst *rest = inst(MIR_BIN);
    rest->sub = MB_SUB;
    rest->var = MV_U64;
    rest->d = left;
    rest->a = left;
    rest->b = n;
    MirSlot word = n;
    if (stands)
    {
        MirInst *mark = inst(MIR_CONST);
        mark->d = temp();
        mark->imm = FORK_MADE;
        MirSlot made = mark->d;
        MirInst *both = inst(MIR_BIN);
        both->sub = MB_ADD;
        both->var = MV_U64;
        both->d = word = temp();
        both->a = n;
        both->b = made;
    }
    fork_set(at, 0, word);
    bini(MB_ADD, MV_U64, q, at, 8);
    jump_to(MIR_JZ, n, end);
    place_label(top);
    MirInst *ld = inst(MIR_LOAD);
    ld->var = MV_U8;
    ld->d = b;
    ld->a = p;
    MirInst *st = inst(MIR_STORE);
    st->var = MV_U8;
    st->a = q;
    st->b = b;
    bini(MB_ADD, MV_U64, p, p, 1);
    bini(MB_ADD, MV_U64, q, q, 1);
    bini(MB_SUB, MV_U64, n, n, 1);
    jump_to(MIR_JNZ, n, top);
    place_label(end);
    if (pieces)
    {
        trap_part(at);
        jump_to(MIR_JNZ, left, again);
    }
    return at;
}

// A []u8 as a site's word, when it is one already: the text of an AST_SITE, or a site parameter's own
// word. 0: it is made while the program runs (trap_made).
static int site_known(NodeId a, MirSlot *out)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, a);
    MirSlot local;
    int ref;
    if (n->kind == AST_SITE)
    {
        char text[600], shown[600];
        int k = sema_site_text(u, a, text, sizeof(text));
        size_t len = trap_place(text, (size_t)k, shown, sizeof(shown)); // `trap N` in a binary
        *out = string_slot((const uint8_t *)shown, len);
        return 1;
    }
    if (n->kind == AST_IDENT && !u->refs[a] && find_local_ref(token_name(TOK(u, n->tok)), &local, &ref) &&
        ref == LOCAL_SITE)
    {
        *out = local;
        return 1;
    }
    return 0;
}

// The number a panic raised in fn has: std's assert stops with panic.assert.
static int raised_in(SymId fn)
{
    int len;
    const char *name = symbol_name(fn, &len);
    return len == 6 && memcmp(name, "assert", 6) == 0 && strstr(cx.units[SYM(fn)->unit].path, "std/") ? PANIC_ASSERT
                                                                                                     : PANIC_RAISED;
}

// The word the call at tok gives fn's `site` parameter.
static MirSlot site_word(NodeId a, uint32_t tok, SymId fn)
{
    MirSlot word;
    return site_known(a, &word) ? word : trap_made(lower_expr(a), 0, tok, raised_in(fn));
}

static MirSlot lower_call(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    const AstNode *callee = NODE(u, n->a);
    NodeId arglist = n->b;
    SymId fn = u->refs[id];

    SymId put = (n->flags & AST_F_SINK) ? u->refs[id] : 0;
    if (callee->kind == AST_IDENT && TOK(u, callee->tok)->kind == TOK_WRITE)
    {
        return lower_output(n->b, 0, put);
    }
    uint64_t size;
    if (sema_sizeof(u, id, &size))
    {
        return emit_const(size); // a constant of the target's layout
    }
    if (sema_primitive(u, id) == PRIM_TYPEID) // a typeof the struct paths did not take: in a block
    {
        uint32_t k = slots_of(u->types[id]);
        MirSlot block = temp_n(k);
        typeof_into(id, block, k);
        return block;
    }
    if (sema_primitive(u, id) == PRIM_LOAD && n->b) // load(T, p, offset): the T at p + offset
    {
        TypeId t = u->types[id];
        NodeId p = NEXT(u, n->b), off = NEXT(u, p);
        if (is_struct(t)) // a struct: into a block of its own, field by field
        {
            uint32_t k = slots_of(t);
            MirSlot block = temp_n(k);
            lower_struct_into(id, block);
            return block;
        }
        MirSlot at = lower_expr(p);
        uint64_t c;
        uint64_t imm = 0;
        if (const_value(off, &c) && c < 0x7fffffffull)
        {
            imm = c;
        }
        else
        {
            MirSlot o = lower_as(off, T_U64);
            MirSlot sum = temp();
            MirInst *add = inst(MIR_BIN);
            add->sub = MB_ADD;
            add->var = MV_U64;
            add->d = sum;
            add->a = at;
            add->b = o;
            at = sum;
        }
        MirInst *ld = inst(MIR_LOAD);
        ld->var = (uint8_t)mem_variant(t);
        ld->d = temp();
        ld->a = at;
        ld->imm = imm;
        return ld->d;
    }
    if (sema_primitive(u, id) == PRIM_UNANY && n->b) // point(a): a's address, when a holds a point
    {
        MirSlot p = lower_expr(n->b);
        MirInst *dl = inst(MIR_LOAD); // the descriptor's address, then its id
        dl->var = MV_U64;
        dl->d = temp();
        dl->a = p;
        dl->imm = 8;
        MirSlot desc = dl->d;
        MirSlot have = temp();
        MirInst *ld = inst(MIR_LOAD);
        ld->var = MV_U64;
        ld->d = have;
        ld->a = desc;
        ld->imm = 0;
        MirSlot want = emit_const(type_make(T_STRUCT, u->refs[id])); // before the compare reads it
        MirSlot same = temp();
        MirInst *eq = inst(MIR_BIN);
        eq->sub = MB_EQ;
        eq->var = MV_U64;
        eq->d = same;
        eq->a = have;
        eq->b = want;
        uint32_t ok = new_label();
        MirInst *j = inst(MIR_JNZ);
        j->a = same;
        j->imm = ok;
        int line, col;
        source_pos(u->src, TSTART(TOK(u, n->tok)), &line, &col);
        char place[540], shown[540], text[600];
        int pl = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
        trap_place(place, pl < 0 ? 0 : (size_t)pl >= sizeof(place) ? sizeof(place) - 1 : (size_t)pl, shown,
                   sizeof(shown));
        int tl = snprintf(text, sizeof(text), "%s: the *any holds another type\n", shown); // no type names
        MirSlot msg = string_slot((const uint8_t *)text, (size_t)(tl < 0 ? 0 : tl));
        trap_end(msg, PANIC_ANYTYPE);
        place_label(ok);
        MirInst *at = inst(MIR_LOAD);
        at->var = MV_U64;
        at->d = temp();
        at->a = p;
        at->imm = 0;
        return at->d;
    }
    if (sema_primitive(u, id) == PRIM_CONVERT && n->b)
    {
        return lower_as(n->b, u->types[id]); // the width changes: wraps, as a C cast
    }
    if (sema_primitive(u, id) == PRIM_TRAP)
    {
        // Literal text is joined into one message; anything else (a parameter, a `site`) is
        // written as a part, then the trap ends with what is left.
        size_t len = 0, room = 1;
        for (NodeId a = n->b; a; a = NEXT(u, a))
        {
            room += NODE(u, a)->kind == AST_STRING_LIT ? TOK(u, NODE(u, a)->tok)->len : 0;
        }
        char *text = (char *)arena_alloc(room);
        for (NodeId a = n->b; a; a = NEXT(u, a))
        {
            const AstNode *an = NODE(u, a);
            if (an->kind == AST_STRING_LIT)
            {
                len += decode_string(TOK(u, an->tok), (uint8_t *)text + len, room - len);
                continue;
            }
            if (len)
            {
                MirSlot joined = string_slot((const uint8_t *)text, len); // before the trap reads it
                trap_part(joined);
                len = 0;
            }
            MirSlot part;
            if (site_known(a, &part))
            {
                trap_part(part);
            }
            else
            {
                trap_made(lower_expr(a), 1, n->tok, raised_in(L.f->sym));
            }
        }
        MirSlot last = string_slot((const uint8_t *)text, len);
        trap_end(last, raised_in(L.f->sym));
        return temp();
    }
    if (callee->kind == AST_IDENT && sema_is_std_print(u, u->refs[n->a]))
    {
        return lower_output(n->b, 1, put);
    }
    if (callee->kind == AST_IDENT && sema_std_member(u, u->refs[n->a]) == STD_SYS_CALL)
    {
        return lower_sys_call(id);
    }
    if (callee->kind == AST_IDENT && sema_std_member(u, u->refs[n->a]) == STD_SYS_PUT)
    {
        MirSlot byte = lower_as(n->b, T_U8);
        MirInst *w = inst(MIR_WRITE);
        w->sub = MW_BYTE;
        w->a = byte;
        return temp();
    }
    if (sema_primitive(u, id) == PRIM_BOUND)
    {
        return lower_bound_call(id);
    }
    if (!fn || SYM(fn)->kind != SYM_METHOD)
    {
        unsupported(callee->tok, "calling something that is not a Modal function");
        return temp();
    }
    if (opt.audit)
    {
        audit_call(L.f->sym, fn); // inlined or not: what the caller reaches
    }

    // Each argument is computed straight into its window slot when nothing after it calls
    // anything (a call would reuse the window); otherwise into a temporary, copied at the end.
    // A call that is inlined keeps its arguments where they are computed.
    const Inlinable *inline_body = inlinable_for(fn);
    if (inline_body && ((inline_body->n > INLINE_MAX && !L.loops) || id == L.guard_call ||
                        (L.fork && body_stops(inline_body))))
    {
        inline_body = NULL; // larger than a call outside a loop is worth; a boundary, a fork's branch
    }
    // a literal's captures, after the arguments: the caller's locals of those names (in a
    // specialization made for that literal, its own copies); then, for a specialization made
    // for literals that read their callers' locals, those
    CaptureFrom *from_caps;
    uint32_t nc = captures_passed(fn, &from_caps);
    CallArgs ca = call_args(call_values(fn) + nc);
    MirSlot *args = ca.args;
    uint32_t *argk = ca.argk, *argw = ca.argw; // slots each value takes, and where in the window
    uint32_t win = 0;
    int nargs = 0;
    NodeId later_args = arglist;
    for (NodeId a = arglist; a; a = NEXT(u, a))
    {
        if (contains_call(a))
        {
            box_addressed(a);
        }
    }
    if (SYM(fn)->owner) // a method: the receiver comes first
    {
        MirSlot r;
        if (callee->kind == AST_SELECTOR)
        {
            TypeId base = u->types[callee->a];
            if (type_kind(base) == T_TYPE) // T.m(...): a fresh zero value, kept for the frame
            {
                uint32_t k = L.perm;
                L.perm += struct_slots(type_ref(base));
                MirInst *z = inst(MIR_ZERO);
                z->a = SLOT_PERM | k;
                z->imm = struct_slots(type_ref(base));
                MirInst *a = inst(MIR_ADDR);
                a->d = temp();
                a->a = SLOT_PERM | k;
                a->imm = struct_slots(type_ref(base));
                r = a->d;
            }
            else
            {
                r = lower_as(callee->a, type_make(T_PTR, type_make(T_STRUCT, SYM(fn)->owner)));
            }
        }
        else
        {
            r = 0; // a bare member name, through implicit self
        }
        int calls_after = 0;
        for (NodeId a = later_args; a; a = NEXT(u, a))
        {
            calls_after |= contains_call(a);
        }
        argk[nargs] = 1;
        argw[nargs] = win++;
        args[nargs++] = calls_after || inline_body ? r : into(r, SLOT_WIN | 0);
    }
    const Unit *home = &cx.units[SYM(fn)->unit]; // where the parameters are declared
    NodeId param = sema_fn_params(u, fn);
    for (NodeId a = arglist; a && param; a = NEXT(u, a), param = NEXT(home, param))
    {
        TypeId pt = sema_param_type(u, fn, param);
        if (type_kind(pt) == T_FUNC)
        {
            continue; // the function given: the specialization calls it by name, nothing is passed
        }
        int calls_after = 0;
        for (NodeId b = NEXT(u, a); b; b = NEXT(u, b))
        {
            calls_after |= contains_call(b);
        }
        argw[nargs] = win;
        if (is_site_param(home, param, pt)) // `site`: one word (LOCAL_SITE)
        {
            MirSlot r = site_word(a, n->tok, fn);
            args[nargs] = calls_after || inline_body ? r : into(r, SLOT_WIN | win);
            argk[nargs] = 1;
            win++;
            nargs++;
            continue;
        }
        if (is_dyn(pt)) // `[..]T`: the address and length of the array given, or the `[..]T` passed on
        {
            MirSlot b = calls_after || inline_body ? temp_n(2) : (SLOT_WIN | win);
            dyn_into(a, b);
            args[nargs] = b;
            argk[nargs] = 2;
            win += 2;
            nargs++;
            continue;
        }
        if (is_struct(pt)) // a struct value: its slots, copied
        {
            uint32_t k = slots_of(pt);
            MirSlot b = calls_after || inline_body ? temp_n(k) : (SLOT_WIN | win);
            lower_struct_into(a, b);
            args[nargs] = b;
            argk[nargs] = k;
            win += k;
            nargs++;
            continue;
        }
        MirSlot r = is_array(pt) ? array_addr(a, NODE(u, a)->tok) : lower_as(a, pt); // an array: its address
        args[nargs] = calls_after || inline_body ? r : into(r, SLOT_WIN | win);
        argk[nargs] = 1;
        win++;
        nargs++;
    }
    {
        for (uint32_t i = 0; i < nc; i++)
        {
            MirSlot from;
            int ref;
            if (!find_local_ref(from_caps[i].name, &from, &ref) || ref)
            {
                unsupported(callee->tok, "a literal that reads a local this call cannot see");
                break;
            }
            uint32_t ck = slots_of(from_caps[i].type);
            if (ck > 1) // a struct: its slots, copied
            {
                MirSlot b = inline_body ? temp_n(ck) : (SLOT_WIN | win);
                copy_slots(b, from, ck);
                args[nargs] = b;
                argk[nargs] = ck;
                argw[nargs] = win;
                win += ck;
                nargs++;
                continue;
            }
            MirSlot r = temp();
            into(from, r);
            args[nargs] = inline_body ? r : into(r, SLOT_WIN | win);
            argk[nargs] = 1;
            argw[nargs] = win++;
            nargs++;
        }
        free(from_caps);
    }
    MirSlot made = finish_call(id, fn, inline_body, args, argk, argw, nargs);
    call_args_free(&ca);
    return made;
}

static void guard_divisor(MirSlot b, uint32_t tok);
static MirSlot lower_view_equal(NodeId id, int ne);
static MirSlot lower_struct_equal(NodeId id, int ne);

// The value of an assignment in the form its store takes it: a struct's address, a slice's two
// words, or the value.
static MirSlot lower_given(NodeId value, TypeId to)
{
    if (is_dyn(to))
    {
        MirSlot words = temp_n(2);
        dyn_into(value, words);
        return words;
    }
    return is_struct(to) ? lower_struct_addr(value) : lower_as(value, to);
}

static MirSlot lower_binop(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    TypeId ta = u->types[n->a], tb = u->types[n->b];

    if (t->kind == TOK_AND || t->kind == TOK_OR) // short-circuit, as C's && and ||
    {
        MirSlot d = temp();
        into(lower_expr(n->a), d);
        uint32_t end = new_label();
        MirInst *j = inst(t->kind == TOK_AND ? MIR_JZ : MIR_JNZ);
        j->a = d;
        j->imm = end;
        MirSlot b = lower_expr(n->b);
        MirInst *c = inst(MIR_COPY);
        c->d = d;
        c->a = b;
        place_label(end);
        return d;
    }
    TypeId pa = type_kind(ta) == T_PTR ? type_ref(ta) : ta, pb = type_kind(tb) == T_PTR ? type_ref(tb) : tb;
    if ((t->kind == TOK_CMP || t->kind == TOK_NEQ) &&
        (is_dyn(ta) || is_dyn(tb) || (is_array(pa) && is_array(pb) && !(type_kind(ta) == T_PTR && type_kind(tb) == T_PTR))))
    {
        return lower_view_equal(id, t->kind == TOK_NEQ); // equal lengths and bytes
    }
    if (is_dyn(ta) || is_dyn(tb))
    {
        unsupported(n->tok, "an operator on strings");
        return temp();
    }
    if ((t->kind == TOK_CMP || t->kind == TOK_NEQ) && is_struct(ta) && is_struct(tb))
    {
        return lower_struct_equal(id, t->kind == TOK_NEQ); // field by field
    }

    BinPlan p = plan_binop(id);
    if (p.index < 0)
    {
        unsupported(n->tok, "this operator");
        return temp();
    }
    if (p.var < 0)
    {
        unsupported(n->tok, "an operator on values of this type");
        return temp();
    }

    uint8_t op = binops[p.index].op;
    NodeId left = n->a, right = n->b;
    if (contains_call(right))
    {
        box_addressed(right);
    }
    uint64_t k;
    if (p.mixed) // a u64 and a signed value: a negative one is below every u64
    {
        int signed_left = is_signed(int_variant(ta));
        MirSlot a = lower_expr(left), b = lower_expr(right);
        int lt = op == MB_LT || op == MB_LE, gt = op == MB_GT || op == MB_GE;
        uint64_t when_negative = op == MB_NE || (signed_left ? lt : gt);
        MirSlot neg = temp(), d = temp();
        bini(MB_LT, MV_I64, neg, signed_left ? a : b, 0);
        uint32_t compare = new_label(), end = new_label();
        MirInst *j = inst(MIR_JZ);
        j->a = neg;
        j->imm = compare;
        into(emit_const(when_negative), d);
        inst(MIR_JUMP)->imm = end;
        place_label(compare);
        MirInst *c = inst(MIR_BIN);
        c->sub = op;
        c->var = MV_U64;
        c->a = a;
        c->b = b;
        c->d = temp();
        into(c->d, d);
        place_label(end);
        return d;
    }
    // A constant on the left of a commutative or mirrored operator goes to the right.
    if (const_value(left, &k) && !const_value(right, &k) && op != MB_SUB && op != MB_DIV)
    {
        static const uint8_t mirror[MB__COUNT] = {
            [MB_ADD] = MB_ADD, [MB_MUL] = MB_MUL, [MB_EQ] = MB_EQ, [MB_NE] = MB_NE,
            [MB_LT] = MB_GT,   [MB_LE] = MB_GE,   [MB_GT] = MB_LT, [MB_GE] = MB_LE,
        };
        op = mirror[op];
        left = n->b;
        right = n->a;
    }
    MirSlot a = lower_expr(left);
    MirInst *i;
    if (const_value(right, &k) && mir_normalize(k, p.var) < 0x10000 &&
        !(op == MB_DIV && mir_normalize(k, p.var) == 0))
    {
        i = inst(MIR_BINI);
        i->imm = mir_normalize(k, p.var);
    }
    else
    {
        MirSlot b = lower_expr(right);
        // no guard for a known divisor that is not 0, or an arm's binding whose test excludes 0
        int nonzero = NODE(u, right)->kind == AST_IDENT && (NODE(u, right)->aux & IDENT_NONZERO);
        if (op == MB_DIV && !nonzero && !(const_value(right, &k) && mir_normalize(k, p.var) != 0))
        {
            guard_divisor(b, n->tok);
        }
        i = inst(MIR_BIN);
        i->b = b;
    }
    MirSlot d = temp();
    i->sub = op;
    i->var = (uint8_t)p.var;
    i->a = a;
    i->d = d;
    if (p.result >= 0)
    {
        MirInst *c = inst(MIR_NORM); // (moves the array: `i` is not used after this)
        c->var = (uint8_t)p.result;
        c->a = d;
        c->d = d;
    }
    return d;
}

// A divisor that may be zero: the program stops there, with the place, instead of doing what
// the CPU does (0 on arm64, a fault on x86-64, undefined in C). The C backend says the same.
static void guard_divisor(MirSlot b, uint32_t tok)
{
    Unit *u = L.u;
    int line, col;
    source_pos(u->src, TSTART(TOK(u, tok)), &line, &col);
    char text[600], place[540];
    int p = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
    char shown[540];
    trap_place(place, p < 0 ? 0 : (size_t)p >= sizeof(place) ? sizeof(place) - 1 : (size_t)p, shown, sizeof(shown));
    int n = snprintf(text, sizeof(text), "%s: division by zero\n", shown);
    n = n < 0 ? 0 : n >= (int)sizeof(text) ? (int)sizeof(text) - 1 : n;
    uint32_t ok = new_label();
    MirInst *j = inst(MIR_JNZ);
    j->a = b;
    j->imm = ok;
    MirSlot m = string_slot((const uint8_t *)text, (size_t)n);
    trap_end(m, PANIC_DIVISION);
    place_label(ok);
}

// ---- arrays (std.md §9) ---------------------------------------------------------------------------
//
// An array local is a block of slots holding its elements packed, as a struct holds its fields; a
// parameter holds its address. a[i] is a load or a store of the element's width at base + i *
// size. An index is checked against the length unless the checker proved it (a literal, or a
// local an arm knows is in range: INDEX_SAFE); out of range, the program stops with the place.

static MirSlot array_addr(NodeId arr, uint32_t tok)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, arr);
    if (n->kind == AST_PAREN_GROUP)
    {
        return array_addr(n->a, tok);
    }
    MirSlot base;
    int ref;
    if (type_kind(u->types[arr]) == T_PTR) // `p: *[N]T`: the address it holds
    {
        return lower_expr(arr);
    }
    if (n->kind == AST_IDENT && !u->refs[arr] && find_local_ref(token_name(TOK(u, n->tok)), &base, &ref))
    {
        if (ref)
        {
            return base;
        }
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = base;
        a->imm = slots_of(u->types[arr]);
        return a->d;
    }
    if (n->kind == AST_CALL && is_array(u->types[arr])) // `squares()[1]`: its result, kept in the frame
    {
        uint32_t k = slots_of(u->types[arr]);
        MirSlot blk = SLOT_PERM | L.perm;
        L.perm += k;
        copy_slots(blk, lower_call(arr), k);
        MirInst *a = inst(MIR_ADDR);
        a->d = temp();
        a->a = blk;
        a->imm = k;
        return a->d;
    }
    SymId field = n->kind == AST_SELECTOR ? u->refs[arr] : 0;
    if (field && SYM(field)->kind == SYM_FIELD) // `g.x`: the field where it is, inside g
    {
        int ok;
        MirSlot outer = lower_field_base(n->a, n->tok, &ok);
        if (!ok)
        {
            return outer;
        }
        MirSlot at = temp();
        bini(MB_ADD, MV_U64, at, outer, field_offset(field));
        return at;
    }
    unsupported(tok, "indexing an array that is not a local, a parameter or a field");
    return temp();
}

// An array local from `src` (`c := a`, `b: [4]u8 = a`): its own copy, a slot at a time (array
// storage is always whole slots).
// An array local of this frame held in its own slots (not a reference): where they start.
static int local_array_slots(NodeId arr, MirSlot *base)
{
    const AstNode *n = NODE(L.u, arr);
    if (n->kind == AST_PAREN_GROUP)
    {
        return local_array_slots(n->a, base);
    }
    int ref;
    return n->kind == AST_IDENT && is_array(L.u->types[arr]) && !L.u->refs[arr] &&
           find_local_ref(token_name(TOK(L.u, n->tok)), base, &ref) && !ref;
}

static void copy_array_into(NodeId src, MirSlot block, uint32_t k)
{
    if (NODE(L.u, src)->kind == AST_CALL && sema_primitive(L.u, src) == PRIM_NONE) // an array a call returns
    {
        copy_slots(block, lower_call(src), k); // its slots, in the window: taken at once
        return;
    }
    MirSlot local;
    if (local_array_slots(src, &local)) // a local's slots: copied as slots (one MIR_MOVE when many)
    {
        copy_slots(block, local, k);
        return;
    }
    MirSlot from = array_addr(src, NODE(L.u, src)->tok);
    for (uint32_t j = 0; j < k; j++)
    {
        MirInst *ld = inst(MIR_LOAD);
        ld->var = MV_U64;
        ld->d = block + j;
        ld->a = from;
        ld->imm = 8 * j;
    }
}

static void guard_index(MirSlot i, uint64_t len, uint32_t tok)
{
    Unit *u = L.u;
    int line, col;
    source_pos(u->src, TSTART(TOK(u, tok)), &line, &col);
    char text[600], place[540], shown[540];
    int p = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
    trap_place(place, p < 0 ? 0 : (size_t)p >= sizeof(place) ? sizeof(place) - 1 : (size_t)p, shown, sizeof(shown));
    int n = snprintf(text, sizeof(text), "%s: index out of range (0 to %llu)\n", shown,
                     (unsigned long long)(len - 1));
    n = n < 0 ? 0 : n >= (int)sizeof(text) ? (int)sizeof(text) - 1 : n;
    uint32_t ok = new_label();
    MirSlot t = temp();
    if (len < 0x10000)
    {
        bini(MB_LT, MV_U64, t, i, len);
    }
    else
    {
        MirSlot n = emit_const(len); // before the compare that reads it
        MirInst *c = inst(MIR_BIN);
        c->sub = MB_LT;
        c->var = MV_U64;
        c->d = t;
        c->a = i;
        c->b = n;
    }
    MirInst *j = inst(MIR_JNZ);
    j->a = t;
    j->imm = ok;
    MirSlot msg = string_slot((const uint8_t *)text, (size_t)n);
    trap_end(msg, PANIC_INDEX);
    place_label(ok);
}

// The address of a[i], and a constant offset to add to it (a literal index folds there).
static MirSlot element_addr(NodeId id, uint32_t *off)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    TypeId at = u->types[n->a];
    *off = 0;
    if (is_dyn(at)) // `xs[i]` of a `[..]T`: checked against the length slot, then address + i * size
    {
        MirSlot v = dyn_slots(n->a);
        MirSlot i = lower_as(n->b, T_U64);
        index_trap(MB_LT, i, v + 1, n->tok,
                   at == T_STR ? "index out of range (past the string's end)" : "index out of range (past the array's length)");
        uint32_t size = type_layout(type_ref(at)).size;
        MirSlot o = i;
        if (size != 1)
        {
            o = temp();
            bini(MB_MUL, MV_U64, o, i, size);
        }
        MirSlot addr = temp();
        MirInst *add = inst(MIR_BIN);
        add->sub = MB_ADD;
        add->var = MV_U64;
        add->d = addr;
        add->a = v;
        add->b = o;
        return addr;
    }
    MirSlot base = array_addr(n->a, n->tok);
    at = type_kind(at) == T_PTR ? type_ref(at) : at;
    uint32_t size = type_layout(type_ref(at)).size;
    uint64_t len = type_len(at);
    const AstNode *ix = NODE(u, n->b);
    uint64_t k;
    if (ix->kind == AST_NUMBER_LIT &&
        number_value(TSTART(TOK(u, ix->tok)), TOK(u, ix->tok)->len, &k, NULL) && k < len)
    {
        *off = (uint32_t)(k * size); // checked by the checker: in range
        return base;
    }
    MirSlot i = lower_as(n->b, T_U64);
    if (!(n->aux & INDEX_SAFE))
    {
        guard_index(i, len, n->tok);
    }
    MirSlot o = i;
    if (size != 1)
    {
        o = temp();
        bini(MB_MUL, MV_U64, o, i, size);
    }
    MirSlot addr = temp();
    MirInst *add = inst(MIR_BIN);
    add->sub = MB_ADD;
    add->var = MV_U64;
    add->d = addr;
    add->a = base;
    add->b = o;
    return addr;
}

// Every use of `name` from `id` on (a list when `list`) is `name.field`, read or written: the
// local never goes anywhere whole, so its fields can be locals of their own. Unknown shapes say no.
static int fields_only(NodeId id, NameId name, int list);
static int fields_only_node(NodeId id, NameId name)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    switch (n->kind)
    {
    case AST_IDENT:
        return token_name(TOK(u, n->tok)) != name;
    case AST_SELECTOR:
        if (NODE(u, n->a)->kind == AST_IDENT && token_name(TOK(u, NODE(u, n->a)->tok)) == name)
        {
            SymId m = u->refs[id];
            return m && SYM(m)->kind == SYM_FIELD && !is_multi(field_type(m));
        }
        return fields_only_node(n->a, name);
    case AST_NUMBER_LIT:
    case AST_STRING_LIT:
    case AST_SITE:
    case AST_SIDE:
        return 1;
    case AST_PATTERN:
        return (!n->a || fields_only_node(n->a, name)) && (!n->b || fields_only_node(n->b, name));
    case AST_BLOCK:
    case AST_STRUCT_LIT:
        return fields_only(n->a, name, 1);
    case AST_CALL:
        return fields_only_node(n->a, name) && fields_only(n->b, name, 1);
    case AST_MATCH:
        return fields_only(n->a, name, 1) && fields_only(n->b, name, 1);
    case AST_ARM:
        return fields_only(n->a, name, 1) && (!n->b || fields_only_node(n->b, name));
    case AST_IF:
    {
        const AstNode *br = NODE(u, n->b);
        return fields_only_node(n->a, name) && (!br->a || fields_only_node(br->a, name)) &&
               (!br->b || fields_only_node(br->b, name));
    }
    case AST_UNARY_OP:
        if (TOK(u, n->tok)->kind == TOK_AMP && NODE(u, n->a)->kind == AST_SELECTOR &&
            NODE(u, NODE(u, n->a)->a)->kind == AST_IDENT &&
            token_name(TOK(u, NODE(u, NODE(u, n->a)->a)->tok)) == name)
        {
            return 0; // `&p.x`: a field with an address is memory
        }
        return fields_only_node(n->a, name);
    case AST_FIELD_INIT:
    case AST_RETURN:
    case AST_PAREN_GROUP:
    case AST_DEFINE:
        return !n->a || fields_only_node(n->a, name);
    case AST_FIELD_DECL:
        return !(n->flags & AST_F_PLACED) && (!n->b || fields_only_node(n->b, name)) &&
               token_name(TOK(u, n->tok)) != name; // a new `name` here: give up
    case AST_ASSIGN:
    case AST_BIN_OP:
    case AST_INDEX:
        return fields_only_node(n->a, name) && fields_only_node(n->b, name);
    default:
        return 0; // a function literal (it may capture), or a shape this walk does not know
    }
}

static int fields_only(NodeId id, NameId name, int list)
{
    for (; id; id = list ? NEXT(L.u, id) : 0)
    {
        if (!fields_only_node(id, name))
        {
            return 0;
        }
    }
    return 1;
}

// Where field `member` sits among its struct's fields (declaration order), the slot it takes
// in a LOCAL_FIELDS local.
static uint32_t field_index(SymId member)
{
    const Unit *home = &cx.units[SYM(member)->unit];
    uint32_t i = 0;
    for (NodeId m = NODE(home, SYM(SYM(member)->owner)->decl)->a; m; m = NEXT(home, m))
    {
        if (m == SYM(member)->decl)
        {
            return i;
        }
        i += NODE(home, m)->kind == AST_FIELD_DECL;
    }
    return i;
}

static uint32_t field_count(TypeId t)
{
    SymId s = type_ref(t);
    const Unit *home = &cx.units[SYM(s)->unit];
    uint32_t i = 0;
    for (NodeId m = NODE(home, SYM(s)->decl)->a; m; m = NEXT(home, m))
    {
        i += NODE(home, m)->kind == AST_FIELD_DECL;
    }
    return i;
}

// `p := point{ x, y }` (or `p: point = ...`), statement `id`, when every later use is `p.field`:
// each field in a slot of its own. 0 when the local must be a block.
static int lower_fields_local(NodeId id, NodeId lit, uint32_t top)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    NameId name = token_name(TOK(u, n->tok));
    if (L.rest_of != id || !fields_only(L.rest, name, 1) || !fields_only_node(lit, name))
    {
        return 0;
    }
    for (NodeId f = NODE(u, lit)->a; f; f = NEXT(u, f))
    {
        if (!u->refs[f] || is_struct(field_type(u->refs[f])) || is_dyn(field_type(u->refs[f])))
        {
            return 0;
        }
    }
    uint32_t k = field_count(u->types[lit]);
    MirSlot values[64];
    uint32_t at[64];
    int nv = 0;
    Fork branches = fork_begin(lit);
    for (NodeId f = NODE(u, lit)->a; f && nv < 64; f = NEXT(u, f), nv++) // every value, then the slots
    {
        fork_branch(&branches, !NEXT(u, f));
        values[nv] = lower_as(NODE(u, f)->a, field_type(u->refs[f]));
        fork_branch_end(&branches);
        at[nv] = field_index(u->refs[f]);
    }
    fork_end(&branches);
    MirSlot slot = temp_n(k);
    if ((uint32_t)nv != k) // a union's literal gives one side: the others are zero
    {
        MirInst *z = inst(MIR_ZERO);
        z->a = slot;
        z->imm = k;
    }
    for (int i = 0; i < nv; i++)
    {
        into(values[i], slot + at[i]);
    }
    push_local_n(name, slot, k);
    L.locals[L.nlocals - 1].ref = LOCAL_FIELDS;
    L.top = top + k;
    return 1;
}

// `p.x` of a LOCAL_FIELDS local: the slot x lives in, or (MirSlot)-1.
static MirSlot fields_local_slot(NodeId selector)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, selector);
    const AstNode *b = NODE(u, n->a);
    MirSlot slot;
    int ref;
    SymId m = u->refs[selector];
    if (b->kind != AST_IDENT || u->refs[n->a] || !m || SYM(m)->kind != SYM_FIELD ||
        !find_local_ref(token_name(TOK(u, b->tok)), &slot, &ref) || ref != LOCAL_FIELDS)
    {
        return (MirSlot)-1;
    }
    return slot + field_index(m);
}

static MirSlot lower_field_base(NodeId base, uint32_t tok, int *ok)
{
    Unit *u = L.u;
    *ok = 1;
    if (is_self_ident(base) && L.has_self)
    {
        return 0;
    }
    const AstNode *b = NODE(u, base);
    if (b->kind == AST_CALL && sema_primitive(u, base) == PRIM_TYPEID && b->b && sema_is_any_ref(u->types[b->b]))
    {
        return any_descriptor(b->b); // `typeof(a).id`: read in place
    }
    SymId gvar;
    uint32_t goff;
    if ((b->kind == AST_IDENT || b->kind == AST_SELECTOR) && global_path(base, &gvar, &goff))
    {
        return global_addr(gvar, goff); // `g.corner.x`: inside the module-level variable itself
    }
    SymId inner = held_struct(base);
    if (inner) // `b.corner.x` (`corner.x` of self): corner's address is b's plus its offset, so a write reaches b itself
    {
        return held_struct_addr(base, inner, ok);
    }
    if (type_kind(u->types[base]) == T_PTR)
    {
        return lower_expr(base);
    }
    if (is_struct(u->types[base]))
    {
        return lower_struct_addr(base); // a struct value: through its address
    }
    unsupported(tok, "a field of this value");
    *ok = 0;
    return temp();
}

static int text_is_len(const Token *t)
{
    return t->len == 3 && memcmp(TSTART(t), "len", 3) == 0;
}

// The address a place is at, and an offset to add to it. 0: not one that a value is stored in.
static int place_addr(NodeId id, MirSlot *at, uint32_t *off)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    SymId s = u->refs[id];
    int ok = 1;
    *off = 0;
    if (n->kind == AST_INDEX)
    {
        *at = element_addr(id, off);
        return 1;
    }
    if (n->kind == AST_UNARY_OP && TOK(u, n->tok)->kind == TOK_STAR)
    {
        *at = lower_expr(n->a);
        return 1;
    }
    if (n->kind != AST_SELECTOR)
    {
        return 0;
    }
    const AstNode *inner = NODE(u, n->a);
    SymId held = u->refs[n->a];
    if (is_dyn(u->types[n->a]) && inner->kind == AST_SELECTOR && held && SYM(held)->kind == SYM_FIELD)
    {
        *at = lower_field_base(inner->a, inner->tok, &ok); // `b.xs.len`: a word of the slice the field holds
        *off = (uint32_t)field_offset(held) + (text_is_len(TOK(u, n->tok)) ? 8 : 0);
        return ok;
    }
    if (!s || SYM(s)->kind != SYM_FIELD)
    {
        return 0;
    }
    *at = lower_field_base(n->a, n->tok, &ok);
    *off = field_stored(s) ? (uint32_t)field_offset(s) : 0;
    return ok;
}

// `place = value` when it shows which runs first (study §1.3, R89): the place, with its limits
// checked; the value; and the store. When the value can move what the place is in, the place is
// found (and checked) again before the store, from the same indexes and the same reference.
static MirSlot assign_in_order(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    TypeId to = u->types[n->a];
    Hold parts = {0};
    Hold *outer = L.hold;
    MirSlot at;
    uint32_t off;
    if (contains_call(n->b))
    {
        box_addressed(n->b); // (what the place reads is read before the value runs)
    }
    parts.n = order_held(u, n->a, n->b, parts.id);
    if (parts.n > ORDER_HELD)
    {
        unsupported(NODE(u, n->a)->tok, "assigning to a place with this many indexes, from a call");
        return temp();
    }
    L.hold = parts.n ? &parts : NULL;
    int found = place_addr(n->a, &at, &off);
    L.hold = NULL;
    MirSlot value = lower_given(n->b, to);
    if (parts.n && found)
    {
        L.hold = &parts;
        found = place_addr(n->a, &at, &off);
    }
    L.hold = outer;
    if (!found)
    {
        unsupported(NODE(u, n->a)->tok, "assigning to this");
        return temp();
    }
    SymId s = NODE(u, n->a)->kind == AST_SELECTOR ? u->refs[n->a] : 0;
    int field = s && SYM(s)->kind == SYM_FIELD;
    if (is_struct(to))
    {
        copy_fields(at, off, value, 0, type_ref(to));
        return temp();
    }
    if (is_dyn(to))
    {
        store_words(at, off, value, 2);
        return value;
    }
    if (field && !field_stored(s))
    {
        return value; // nothing reads it, or it holds this constant already
    }
    MirInst *st = inst(MIR_STORE);
    st->var = (uint8_t)mem_variant(to);
    st->sub = field && field_is_register(s) ? MIR_MEM_DEVICE : 0;
    st->a = at;
    st->b = value;
    st->imm = off;
    return value;
}

static MirSlot lower_expr(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    TypeId type = u->types[id];
    uint64_t k;
    int part = hold_find(id);
    if (part >= 0 && !is_multi(type))
    {
        return hold_slot(part, 1, lower_expr);
    }

    if (is_dyn(type) && n->kind != AST_ASSIGN) // a slice, a []u8: its two slots (the address, then the length)
    {
        return dyn_slots(id);
    }
    if (const_value(id, &k))
    {
        return emit_const(k);
    }
    switch (n->kind)
    {
    case AST_MATCH:
        return lower_match(id, type == T_INT_LIT ? T_INT : type);
    case AST_IF: // the condition, a branch to `other` when false, `then`, a jump over `other`
    {
        const AstNode *br = NODE(u, n->b);
        uint32_t other = new_label(), end = br->b ? new_label() : other;
        uint32_t top = L.top;
        MirSlot cond = lower_as(n->a, T_BOOL);
        MirInst *j = inst(MIR_JZ);
        j->a = cond;
        j->imm = other;
        L.top = top;
        lower_stmt(br->a);
        if (br->b)
        {
            if (!L.f->n || !MIR_NO_FALLTHROUGH(&L.f->code[L.f->n - 1]))
            {
                inst(MIR_JUMP)->imm = end;
            }
            place_label(other);
            lower_stmt(br->b);
        }
        place_label(end);
        return temp();
    }
    case AST_NUMBER_LIT:
        unsupported(n->tok, "a fractional number");
        return temp();
    case AST_STRING_LIT:
        return lower_string(t);
    case AST_HELD: // the value, under its name until the match ends; then what is matched of it
    {
        uint32_t k = slots_of(u->types[n->a]);
        MirSlot slot = temp_n(k);
        lower_struct_into(n->a, slot);
        push_local_n(token_name(TOK(u, n->tok)), slot, k);
        return lower_expr(n->b);
    }
    case AST_SIDE: // a union's side, as its word holds it
        return emit_const(n->aux);
    case AST_SITE:
    {
        char text[600], shown[600];
        int k = sema_site_text(u, id, text, sizeof(text));
        size_t n = trap_place(text, (size_t)k, shown, sizeof(shown)); // `trap N` in a binary
        return text_pair(string_slot((const uint8_t *)shown, n), n);
    }
    case AST_IDENT:
    {
        SymId s = u->refs[id];
        MirSlot slot;
        if (is_self_ident(id) && L.has_self)
        {
            return 0;
        }
        if (s && SYM(s)->kind == SYM_FIELD) // a bare member name, through implicit self
        {
            if (is_struct(field_type(s)))
            {
                return held_struct_value(id); // a struct held in self: copied out
            }
            if (!field_stored(s))
            {
                return field_constant(s);
            }
            MirInst *i = inst(MIR_LOAD);
            i->var = (uint8_t)mem_variant(field_type(s));
            i->sub = field_is_register(s) ? MIR_MEM_DEVICE : 0;
            i->d = temp();
            i->a = 0;
            i->imm = field_offset(s);
            return i->d;
        }
        NodeId ginit;
        if (is_global(s, &ginit))
        {
            uint64_t computed;
            if (global_constant(s, &computed))
            {
                return global_constant_load(computed);
            }
            if (ginit && NODE(&cx.units[SYM(s)->unit], ginit)->kind != AST_NUMBER_LIT &&
                !sema_comptime_value(s, &computed) && !sema_comptime_aggregate(s))
            {
                unsupported(n->tok, "a module-level variable whose initializer is not a literal");
                return temp();
            }
            MirInst *i = inst(MIR_GLOAD);
            i->d = temp();
            i->imm = global_index(s);
            return i->d;
        }
        if (s && SYM(s)->kind == SYM_CONST && sema_device_address(s))
        {
            return emit_const(sema_device_address(s)); // a device: the address of its registers
        }
        if (s && SYM(s)->kind == SYM_CONST)
        {
            // A module-level constant: its initializer, if it is a literal.
            // (A number one was folded by const_value: here is what is left.)
            const Unit *home = &cx.units[SYM(s)->unit];
            const AstNode *decl = NODE(home, SYM(s)->decl);
            NodeId init = decl->kind == AST_FIELD_DECL ? decl->b : decl->a;
            if (!init || (decl->kind == AST_FIELD_DECL && (decl->flags & AST_F_MUT)))
            {
                unsupported(n->tok, "a module-level variable");
                return temp();
            }
            const ComptimeAggregate *computed = sema_comptime_aggregate(s);
            if (computed && type == T_STR)
            {
                return computed_string(computed);
            }
            if (NODE(home, init)->kind != AST_STRING_LIT)
            {
                unsupported(n->tok, "a module-level constant that is not a literal");
                return temp();
            }
            return lower_string(TOK(home, NODE(home, init)->tok));
        }
        if (s)
        {
            unsupported(n->tok, "using a function, a type or an import as a value");
            return temp();
        }
        if (type == T_BOOL && t->len == 4 && memcmp(TSTART(t), "true", 4) == 0)
        {
            return emit_const(1);
        }
        if (type == T_BOOL && t->len == 5 && memcmp(TSTART(t), "false", 5) == 0)
        {
            return emit_const(0);
        }
        if (type == T_NIL)
        {
            return emit_const(0);
        }
        int ref = 0;
        if (find_local_ref(token_name(t), &slot, &ref))
        {
            if (ref == LOCAL_BOXED)
            {
                MirInst *a = inst(MIR_ADDR);
                a->d = temp();
                a->a = slot;
                a->imm = 1;
                MirInst *ld = inst(MIR_LOAD);
                ld->var = (uint8_t)mem_variant(type);
                ld->d = temp();
                ld->a = a->d;
                return ld->d;
            }
            return slot;
        }
        if (type_kind(type) == T_FUNC)
        {
            unsupported(n->tok, "a function used as a value");
        }
        else if (SYM(L.f->sym)->flags & SYM_F_LITERAL)
        {
            unsupported(n->tok, "a function literal that uses a local of the function around it "
                                "(a closure)");
        }
        else
        {
            unsupported(n->tok, "this name");
        }
        return temp();
    }
    case AST_PAREN_GROUP:
        return lower_expr(n->a);
    case AST_UNARY_OP:
    {
        if (t->kind == TOK_AMP && is_self_ident(n->a) && L.has_self)
        {
            return 0; // &self: the reference itself
        }
        if (t->kind == TOK_AMP && is_array(u->types[n->a])) // &a: the array's address
        {
            return array_addr(n->a, n->tok);
        }
        if (t->kind == TOK_AMP && NODE(u, n->a)->kind == AST_INDEX && u->types[NODE(u, n->a)->a] != T_STR)
        {
            // &a[i]: the element's address (its index checked as a read's is)
            uint32_t off;
            MirSlot at = element_addr(n->a, &off);
            if (!off)
            {
                return at;
            }
            MirSlot moved = temp();
            bini(MB_ADD, MV_U64, moved, at, off);
            return moved;
        }
        if (t->kind == TOK_AMP && NODE(u, n->a)->kind == AST_IDENT && !u->refs[n->a] &&
            !is_struct(u->types[n->a]) && !is_array(u->types[n->a]) && !is_self_ident(n->a))
        {
            // &n of a number local: its slot, which is memory from now on (LOCAL_BOXED)
            NameId name = token_name(TOK(u, NODE(u, n->a)->tok));
            for (int i = local_index(name); i >= 0; i = -1)
            {
                {
                    if (L.locals[i].ref == 0)
                    {
                        L.locals[i].ref = LOCAL_BOXED;
                    }
                    if (L.locals[i].ref != LOCAL_BOXED)
                    {
                        break;
                    }
                    MirInst *a = inst(MIR_ADDR);
                    a->d = temp();
                    a->a = L.locals[i].slot;
                    a->imm = 1;
                    return a->d;
                }
            }
        }
        SymId gref;
        uint32_t gleaf;
        if (t->kind == TOK_AMP && global_path(n->a, &gref, &gleaf))
        {
            return global_addr(gref, gleaf); // the variable's own block
        }
        if (t->kind == TOK_AMP && is_struct(u->types[n->a]) &&
            ((NODE(u, n->a)->kind == AST_IDENT && !u->refs[n->a]) || NODE(u, n->a)->kind == AST_STRUCT_LIT))
            // &p of a struct local: its own block, so writes through it reach p. &T{ ... }: a
            // block of the frame (lower_struct_addr), which lives as long as the function
        {
            return lower_struct_addr(n->a);
        }
        SymId cref = u->refs[n->a];
        if (t->kind == TOK_AMP && is_struct(u->types[n->a]) && cref && SYM(cref)->kind == SYM_CONST &&
            sema_comptime_aggregate(cref))
            // &g of an immutable module struct: a copy in the constructor area. Nothing writes
            // through it (the checker refuses a writer, R52), so the copy reads as g does.
        {
            return lower_struct_addr(n->a);
        }
        if (t->kind == TOK_AMP && held_struct(n->a))
        {
            return lower_struct_addr(n->a); // &b.inner (&inner of self): the field where it is, inside b
        }
        if (t->kind == TOK_AMP && NODE(u, n->a)->kind == AST_SELECTOR && cref && SYM(cref)->kind == SYM_FIELD &&
            field_stored(cref)) // `&b.n`: the same, for a number's, a bool's or a slice's
        {
            int ok;
            MirSlot base = lower_field_base(NODE(u, n->a)->a, NODE(u, n->a)->tok, &ok);
            MirSlot at = temp();
            bini(MB_ADD, MV_U64, at, base, field_offset(cref));
            return at;
        }
        MirSlot a = lower_expr(n->a);
        int v = type == T_INT_LIT ? c_variant(id) : int_variant(type);
        MirInst *i;
        if (t->kind == TOK_BANG)
        {
            i = inst(MIR_NOT);
        }
        else if (t->kind == TOK_MINUS && v >= 0)
        {
            i = inst(MIR_NEG);
            i->var = (uint8_t)v;
        }
        else if (t->kind == TOK_STAR && !is_multi(type) && !is_array(type)) // `*p`: what p refers to
        {
            MirInst *ld = inst(MIR_LOAD);
            ld->var = (uint8_t)mem_variant(type);
            ld->d = temp();
            ld->a = a;
            return ld->d;
        }
        else
        {
            unsupported(n->tok, "this unary operator");
            return temp();
        }
        i->a = a;
        i->d = temp();
        return i->d;
    }
    case AST_BIN_OP:
        return lower_binop(id);
    case AST_SELECTOR:
    {
        if (is_dyn(u->types[n->a]) && text_is_len(TOK(u, n->tok))) // `xs.len` of a `[..]T`: its second slot
        {
            return dyn_slots(n->a) + 1;
        }
        if (is_dyn(u->types[n->a]) && TOK(u, n->tok)->len == 2 && !memcmp(TSTART(TOK(u, n->tok)), "at", 2))
        {
            return dyn_slots(n->a); // `xs.at`: its first slot, the address
        }
        SymId member = u->refs[id];
        int ok;
        NodeId sinit;
        SymId gvar;
        uint32_t leaf;
        if (member && SYM(member)->kind == SYM_FIELD && !is_struct(field_type(member)) &&
            global_path(id, &gvar, &leaf)) // `g.a.x` of a module-level struct variable: in its block
        {
            if (!field_stored(member))
            {
                return field_constant(member);
            }
            MirSlot base = global_addr(gvar, 0);
            if (is_array(field_type(member)))
            {
                MirSlot at = temp(); // an array goes by its address
                bini(MB_ADD, MV_U64, at, base, leaf);
                return at;
            }
            MirInst *i = inst(MIR_LOAD);
            i->var = (uint8_t)mem_variant(field_type(member));
            i->d = temp();
            i->a = base;
            i->imm = leaf;
            return i->d;
        }
        MirSlot own = fields_local_slot(id);
        if (own != (MirSlot)-1)
        {
            return own; // a field of a LOCAL_FIELDS local: its own slot
        }
        if (is_global(member, &sinit)) // a module-level variable of another module
        {
            uint64_t computed;
            if (global_constant(member, &computed))
            {
                return global_constant_load(computed);
            }
            if (sinit && NODE(&cx.units[SYM(member)->unit], sinit)->kind != AST_NUMBER_LIT &&
                !sema_comptime_value(member, &computed) && !sema_comptime_aggregate(member))
            {
                unsupported(n->tok, "a module-level variable whose initializer is not a literal");
                return temp();
            }
            MirInst *i = inst(MIR_GLOAD);
            i->d = temp();
            i->imm = global_index(member);
            return i->d;
        }
        if (member && SYM(member)->kind == SYM_CONST && sema_device_address(member))
        {
            return emit_const(sema_device_address(member)); // a device of another module
        }
        if (member && SYM(member)->kind == SYM_CONST) // a string constant of another module
        {
            const Unit *home = &cx.units[SYM(member)->unit];
            const AstNode *decl = NODE(home, SYM(member)->decl);
            NodeId init = decl->kind == AST_FIELD_DECL ? decl->b : decl->a;
            if (init && NODE(home, init)->kind == AST_STRING_LIT)
            {
                return lower_string(TOK(home, NODE(home, init)->tok));
            }
            const ComptimeAggregate *computed = sema_comptime_aggregate(member);
            if (computed && u->types[id] == T_STR)
            {
                return computed_string(computed);
            }
            unsupported(n->tok, "a module-level constant that is not a literal");
            return temp();
        }
        if (!member || SYM(member)->kind != SYM_FIELD)
        {
            unsupported(n->tok, "using a method as a value");
            return temp();
        }
        if (is_struct(field_type(member)))
        {
            return held_struct_value(id); // a struct held in another: copied out
        }
        if (!field_stored(member))
        {
            if (contains_call(n->a))
            {
                lower_expr(n->a); // `make().x`: the call still happens
            }
            return field_constant(member); // the value is never in memory
        }
        MirSlot base = lower_field_base(n->a, n->tok, &ok);
        if (!ok)
        {
            return base;
        }
        MirInst *i = inst(MIR_LOAD);
        i->var = (uint8_t)mem_variant(field_type(member));
        i->sub = field_is_register(member) ? MIR_MEM_DEVICE : 0;
        i->d = temp();
        i->a = base;
        i->imm = field_offset(member);
        return i->d;
    }
    case AST_CALL:
        return lower_call(id);
    case AST_ASSIGN: // the place, then the value; here the other way around, when nothing shows it
    {
        const AstNode *target = NODE(u, n->a);
        SymId s = u->refs[n->a];
        MirSlot slot;
        if (!is_array(u->types[n->a]) && order_shows(order_place_effects(u, n->a), order_effects(u, n->b)))
        {
            return assign_in_order(id);
        }
        if (contains_call(n->a))
        {
            box_addressed(n->a);
        }
        if (target->kind == AST_INDEX && is_struct(u->types[n->a])) // people[i] = person{ ... }: field by field
        {
            MirSlot value = lower_struct_addr(n->b); // computed first: it may read the array
            uint32_t off;
            MirSlot addr = element_addr(n->a, &off);
            copy_fields(addr, off, value, 0, type_ref(u->types[n->a]));
            return temp();
        }
        if (target->kind == AST_INDEX && is_dyn(u->types[n->a])) // names[i] = s: a []u8's two words
        {
            MirSlot value = temp_n(2);
            dyn_into(n->b, value); // computed first: it may read the array
            uint32_t off;
            MirSlot addr = element_addr(n->a, &off);
            store_words(addr, off, value, 2);
            return value;
        }
        if (target->kind == AST_INDEX) // a[i] = v: the element, in its width
        {
            MirSlot value = lower_as(n->b, u->types[n->a]);
            uint32_t off;
            MirSlot addr = element_addr(n->a, &off);
            MirInst *st = inst(MIR_STORE);
            st->var = (uint8_t)mem_variant(u->types[n->a]);
            st->a = addr;
            st->b = value;
            st->imm = off;
            return value;
        }
        if (target->kind == AST_IDENT && !s && find_local(token_name(TOK(u, target->tok)), &slot))
        {
            if (is_multi(u->types[n->a]))
            {
                lower_struct_into(n->b, slot);
                return temp();
            }
            return into(lower_as(n->b, u->types[n->a]), slot);
        }
        NodeId tinit;
        SymId gvar;
        uint32_t leaf;
        if ((target->kind == AST_IDENT || target->kind == AST_SELECTOR) && global_path(n->a, &gvar, &leaf))
        {
            TypeId tt = u->types[n->a];
            if (is_struct(tt) || is_array(tt)) // `g = p`, `g.a = q`: every field of the value, in place
            {
                MirSlot from = is_struct(tt) ? lower_struct_addr(n->b) : lower_as(n->b, tt);
                global_store_fields(gvar, leaf, from, 0, tt);
                return temp();
            }
            if (is_dyn(tt)) // a []u8 in it: its two words
            {
                MirSlot from = dyn_slots(n->b);
                store_words(global_addr(gvar, 0), leaf, from, 2);
                return temp();
            }
            MirSlot value = lower_as(n->b, tt);
            if (s && SYM(s)->kind == SYM_FIELD && !field_stored(s))
            {
                return value;
            }
            MirSlot base = global_addr(gvar, 0); // (before the store: it emits instructions)
            MirInst *g = inst(MIR_STORE);
            g->var = (uint8_t)mem_variant(tt);
            g->a = base;
            g->b = value;
            g->imm = leaf;
            return value;
        }
        if ((target->kind == AST_IDENT || target->kind == AST_SELECTOR) && is_global(s, &tinit) &&
            is_dyn(u->types[n->a])) // a module-level []u8: its two slots
        {
            MirSlot from = dyn_slots(n->b);
            for (uint32_t j = 0; j < 2; j++)
            {
                MirInst *i = inst(MIR_GSTORE);
                i->a = from + j;
                i->imm = global_index(s) + j;
            }
            return temp();
        }
        if ((target->kind == AST_IDENT || target->kind == AST_SELECTOR) && is_global(s, &tinit))
        {
            MirSlot value = lower_as(n->b, u->types[n->a]);
            MirInst *i = inst(MIR_GSTORE);
            i->a = value;
            i->imm = global_index(s);
            return value;
        }
        if (target->kind == AST_SELECTOR && is_dyn(u->types[target->a]) && NODE(u, target->a)->kind == AST_SELECTOR &&
            u->refs[target->a] && SYM(u->refs[target->a])->kind == SYM_FIELD)
        {
            // `xs.len = n`, `xs.at = a`: a word of the slice the field holds (R50)
            SymId f = u->refs[target->a];
            MirSlot value = lower_as(n->b, T_U64);
            int ok = 1;
            MirSlot base = lower_field_base(NODE(u, target->a)->a, NODE(u, target->a)->tok, &ok);
            if (ok)
            {
                MirInst *st = inst(MIR_STORE);
                st->var = MV_U64;
                st->a = base;
                st->b = value;
                st->imm = (uint32_t)field_offset(f) + (text_is_len(TOK(u, target->tok)) ? 8 : 0);
            }
            return value;
        }
        MirSlot own = target->kind == AST_SELECTOR ? fields_local_slot(n->a) : (MirSlot)-1;
        if (own != (MirSlot)-1)
        {
            return into(lower_as(n->b, u->types[n->a]), own);
        }
        if (target->kind == AST_SELECTOR || (target->kind == AST_IDENT && s && SYM(s)->kind == SYM_FIELD))
        {
            MirSlot base = 0;
            int ok = 1;
            if (target->kind == AST_SELECTOR)
            {
                base = lower_field_base(target->a, target->tok, &ok);
            }
            if (s && SYM(s)->kind == SYM_FIELD && is_dyn(field_type(s)) && ok)
            {
                MirSlot from = dyn_slots(n->b); // `h.items = &a[1..]`: the slice's two words
                store_words(base, (uint32_t)field_offset(s), from, 2);
                return temp();
            }
            if (s && SYM(s)->kind == SYM_FIELD && is_struct(field_type(s))) // `b.corner = g`
            {
                if (!ok || target->kind != AST_SELECTOR)
                {
                    unsupported(target->tok, "assigning to this");
                    return temp();
                }
                MirSlot from = lower_struct_addr(n->b);
                copy_fields(base, (uint32_t)field_offset(s), from, 0, type_ref(field_type(s)));
                return temp();
            }
            MirSlot value = lower_as(n->b, u->types[n->a]);
            if (!ok || !s || SYM(s)->kind != SYM_FIELD)
            {
                if (ok)
                {
                    unsupported(target->tok, "assigning to this");
                }
                return value;
            }
            if (!field_stored(s))
            {
                return value; // nothing reads it, or it holds this constant already
            }
            MirInst *i = inst(MIR_STORE);
            i->var = (uint8_t)mem_variant(field_type(s));
            i->sub = field_is_register(s) ? MIR_MEM_DEVICE : 0;
            i->a = base;
            i->imm = field_offset(s);
            i->b = value;
            return value;
        }
        if (is_self_ident(n->a) && L.has_self && is_struct(u->types[n->a])) // `self = v`: through its reference
        {
            copy_fields(0, 0, lower_struct_addr(n->b), 0, type_ref(u->types[n->a]));
            return temp();
        }
        if (target->kind == AST_UNARY_OP && TOK(u, target->tok)->kind == TOK_STAR) // `*p = v`
        {
            TypeId to = u->types[n->a];
            MirSlot at = lower_expr(target->a);
            if (is_struct(to))
            {
                copy_fields(at, 0, lower_struct_addr(n->b), 0, type_ref(to));
                return temp();
            }
            if (is_dyn(to))
            {
                store_words(at, 0, dyn_slots(n->b), 2);
                return temp();
            }
            MirSlot value = lower_as(n->b, to);
            MirInst *i = inst(MIR_STORE);
            i->var = (uint8_t)mem_variant(to);
            i->a = at;
            i->b = value;
            return value;
        }
        unsupported(target->tok, "assigning to this");
        return temp();
    }
    case AST_FN_LIT:
        unsupported(n->tok, "a function literal used as a value");
        return temp();
    case AST_INDEX:
    {
        uint32_t off;
        MirSlot addr = element_addr(id, &off);
        MirInst *ld = inst(MIR_LOAD);
        ld->var = (uint8_t)mem_variant(u->types[id]);
        ld->d = temp();
        ld->a = addr;
        ld->imm = off;
        return ld->d;
    }
    default:
        unsupported(n->tok, "this expression");
        return temp();
    }
}

// ---- statements and functions -----------------------------------------------------------------

static MirSlot lower_match_as(NodeId id, TypeId want, int returned);

// An error not handled here: when it is not nil, this function returns it (its value at zero).
static void error_up(MirSlot err)
{
    if (L.fork) // in a branch of a fork: the fork has it, when no branch failed before
    {
        Fork *k = L.fork;
        fork_used(k);
        k->errors = 1;
        uint32_t ok = new_label();
        jump_to(MIR_JZ, err, ok);
        MirSlot at = fork_block(k);
        jump_to(MIR_JNZ, fork_word(at, 0), k->next);
        fork_set(at, 1, err);
        fork_set(at, 0, emit_const(2));
        jump_to(MIR_JUMP, 0, k->next);
        place_label(ok);
        return;
    }
    if (!L.fails && L.ret != T_ERROR)
    {
        // nowhere to go up to: a module-level value, which the compiler computes; an error there
        // stops it (`'b' cannot be computed by the compiler: ... gives an error`)
        uint32_t ok = new_label();
        MirInst *j = inst(MIR_JZ);
        j->a = err;
        j->imm = ok;
        const char *text = "gets an error from a call, and nothing here handles it (at module level there is no `, e`)\n";
        MirSlot msg = string_slot((const uint8_t *)text, strlen(text));
        trap_end(msg, PANIC_UNHANDLED);
        place_label(ok);
        return;
    }
    uint32_t ok = new_label();
    MirInst *j = inst(MIR_JZ);
    j->a = err;
    j->imm = ok;
    uint32_t k = L.fails && L.ret != T_VOID ? slots_of(L.ret) : 0;
    into(err, k); // first: err may be one of the value's slots, which are zeroed next
    if (k)
    {
        MirInst *z = inst(MIR_ZERO);
        z->a = 0;
        z->imm = k;
    }
    inst(MIR_RET);
    place_label(ok);
}

static void lower_return(NodeId value)
{
    const AstNode *v = value ? NODE(L.u, value) : NULL;
    if (L.gives_nil) // `return nil`: the value at zero and 1; `return find(k)`: its two words; else the value and 0
    {
        uint32_t k = slots_of(L.ret);
        if (value && v->kind == AST_CALL && sema_fn_nil(L.u->refs[value]))
        {
            NodeId saved = L.handled_call;
            L.handled_call = value;
            L.handled_error = 0;
            MirSlot val = lower_expr(value);
            MirSlot side = L.handled_error;
            L.handled_call = saved;
            if (k > 1)
            {
                copy_slots(0, val, k);
            }
            else
            {
                into(val, 0);
            }
            into(side, k);
        }
        else if (value && L.u->types[value] == T_NIL)
        {
            into(emit_const(1), k); // first: the constant's slot may be one of the value's
            MirInst *z = inst(MIR_ZERO);
            z->a = 0;
            z->imm = k;
        }
        else
        {
            if (value)
            {
                value_into(value, L.ret, 0);
            }
            into(emit_const(0), k);
        }
        inst(MIR_RET);
        return;
    }
    if (L.fails) // `return x` gives no error; `return bad_input` an error and the value at zero
    {
        uint32_t k = L.ret == T_VOID ? 0 : slots_of(L.ret);
        if (value && L.u->types[value] == T_ERROR && L.ret != T_ERROR)
        {
            MirSlot err = temp();
            into(lower_as(value, T_ERROR), err);
            into(err, k); // first: err may be one of the value's slots, which are zeroed next
            if (k)
            {
                MirInst *z = inst(MIR_ZERO);
                z->a = 0;
                z->imm = k;
            }
        }
        else
        {
            if (value)
            {
                value_into(value, L.ret, 0); // a struct value: its slots, then no error
            }
            into(emit_const(0), k);
        }
        inst(MIR_RET);
        return;
    }
    if (v && v->kind == AST_MATCH && v->a && L.ret != T_VOID && !is_multi(L.ret))
    {
        // `return if n { 0: acc, _: s(n - 1, acc + n) }`: each arm returns its own value, so a call
        // there is a tail call (a jump), as in a body of arms.
        lower_match_as(value, L.ret, 1);
        return;
    }
    const AstNode *lit = v && v->kind == AST_UNARY_OP && TOK(L.u, v->tok)->kind == TOK_AMP ? NODE(L.u, v->a) : NULL;
    if (lit && lit->kind == AST_STRUCT_LIT && L.has_self)
    {
        // `return &point{ x, y }` in a `self: point` method: built in self's storage (the
        // caller's fresh value, at zero), and self's reference, already in slot 0, is the result.
        // Every value is computed before the first store: a value may read self.
        NodeId lid = v->a;
        Unit *u = L.u;
        MirSlot values[64];
        SymId members[64];
        int nv = 0;
        Fork branches = fork_begin(lid);
        for (NodeId f = NODE(u, lid)->a; f; f = NEXT(u, f))
        {
            SymId member = u->refs[f];
            if (!member || SYM(member)->kind != SYM_FIELD || nv == 64)
            {
                continue;
            }
            fork_branch(&branches, !NEXT(u, f));
            values[nv] = is_struct(field_type(member)) ? lower_struct_addr(NODE(u, f)->a) // copied below
                                                       : lower_as(NODE(u, f)->a, field_type(member));
            fork_branch_end(&branches);
            members[nv++] = member; // a store through self changes no local
        }
        fork_end(&branches);
        for (int i = 0; i < nv; i++)
        {
            if (!field_stored(members[i]))
            {
                continue;
            }
            if (is_struct(field_type(members[i])))
            {
                copy_fields(0, (uint32_t)field_offset(members[i]), values[i], 0, type_ref(field_type(members[i])));
                continue;
            }
            MirInst *st = inst(MIR_STORE);
            st->var = (uint8_t)mem_variant(field_type(members[i]));
            st->a = 0;
            st->b = values[i];
            st->imm = field_offset(members[i]);
        }
        inst(MIR_RET);
        return;
    }
    if (value && is_multi(L.ret))
    {
        lower_struct_into(value, 0);
    }
    else if (value && is_array(L.ret))
    {
        // an array result: its slots from slot 0 (a block of its own first: the value may read
        // the parameters the result goes over)
        uint32_t k = slots_of(L.ret);
        MirSlot local;
        if (local_array_slots(value, &local)) // `return out`: its slots, straight (a move may overlap)
        {
            copy_slots(0, local, k);
        }
        else if (NODE(L.u, value)->kind == AST_CALL && sema_primitive(L.u, value) == PRIM_NONE)
        {
            copy_slots(0, lower_call(value), k); // `return g()`: the window, above the frame (a tail call)
        }
        else
        {
            MirSlot tmp = temp_n(k);
            copy_array_into(value, tmp, k);
            copy_slots(0, tmp, k);
        }
    }
    else if (value)
    {
        into(lower_as(value, L.ret), 0);
    }
    inst(MIR_RET);
}

// `for` (study, I1; the checker's check_for says what it means). The index is a slot of its own
// that the loop moves on; a range ends at hi before it would move past it (so 0..255 of a u8
// ends), a collection when the index reaches the length. `x := xs[i]` is the checker's binding.
static void lower_for(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    const AstNode *h = NODE(u, n->a);
    const AstNode *w = NODE(u, h->a);
    uint32_t top = L.top;
    int locals = L.nlocals;
    TypeId t = u->types[n->a];
    int var = int_variant(t);
    uint32_t loop = new_label(), end = new_label();
    MirSlot i = temp(), last = temp();
    MirSlot len = last; // where the length is when the loop ends a turn
    int range = !h->b;
    box_addressed(n->b);
    if (range)
    {
        into(lower_as(w->a, t), i);
        into(lower_as(w->b, t), last);
    }
    else
    {
        TypeId at = u->types[h->a];
        at = type_kind(at) == T_PTR ? type_ref(at) : at;
        into(emit_const(0), i);
        if (is_dyn(at))
        {
            len = dyn_slots(h->a) + 1;
            into(len, last);
            len = len < top ? len : last; // (a local's own slot, not a temporary's)
        }
        else
        {
            into(emit_const(type_len(at)), last);
        }
    }
    L.top = top + 2;
    MirSlot skip = temp(); // nothing to walk: lo > hi, or a length of 0
    MirInst *c = inst(MIR_BIN);
    c->sub = range ? MB_GT : MB_GE;
    c->var = (uint8_t)(range ? var : MV_U64);
    c->d = skip;
    c->a = i;
    c->b = len;
    MirInst *j = inst(MIR_JNZ);
    j->a = skip;
    j->imm = end;
    L.top = top + 2;
    if (range)
    {
        bini(MB_ADD, var, last, last, 1); // one past it (see the end of the turn)
    }
    size_t first = L.f->n;
    place_label(loop);
    push_local(token_name(TOK(u, range || n->aux == 2 ? n->tok + 1 : n->tok)), i);
    int loops = L.loops;
    L.loops = 1; // a call in here is paid on every turn (INLINE_LOOP_MAX)
    if (!range)
    {
        lower_stmt(h->b); // `x := xs[i]`
    }
    lower_stmt(n->b);
    L.loops = loops;
    L.nlocals = locals + 1;
    L.top = top + 2;
    // A slice nobody gives another value in the loop: its own length, the one `xs[i]` is checked
    // against, which the optimizer then knows to be true. Else the length it had at the start.
    for (size_t k = first; k < L.f->n && len != last; k++)
    {
        len = slot_written(L.f, &L.f->code[k], len) ? last : len;
    }
    // A range goes on while i + 1 is not one past the last value: the same as asking i != last
    // before the sum, also when the last is the type's greatest and both sums wrap to its least.
    bini(MB_ADD, range ? var : MV_U64, i, i, 1);
    MirSlot more = temp();
    MirInst *e = inst(MIR_BIN);
    e->sub = range ? MB_NE : MB_LT;
    e->var = (uint8_t)(range ? var : MV_U64);
    e->d = more;
    e->a = i;
    e->b = len;
    MirInst *back = inst(MIR_JNZ);
    back->a = more;
    back->imm = loop;
    place_label(end);
    L.nlocals = locals;
    L.top = top;
}

static void lower_stmt(NodeId id)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    uint32_t top = L.top;

    switch (n->kind)
    {
    case AST_FOR:
        lower_for(id);
        return;
    case AST_BLOCK:
    {
        int locals = L.nlocals;
        uint32_t heap = L.nheap;
        NodeId rest_of = L.rest_of, rest = L.rest;
        for (NodeId s = n->a; s; s = NEXT(u, s))
        {
            L.rest_of = s;
            L.rest = NEXT(u, s);
            lower_stmt(s);
        }
        while (L.nheap > heap) // its `[n]T` locals end with it: their memory goes back
        {
            MirSlot p = L.heap_all[--L.nheap];
            give_heap(p);
            MirInst *z = inst(MIR_ZERO);
            z->a = p;
            z->imm = 1; // (a return after this gives nothing back for it)
        }
        L.rest_of = rest_of;
        L.rest = rest;
        L.nlocals = locals;
        return;
    }
    case AST_DEFINE:
    {
        if (n->b) // `n, e := f()`: the value and the error (guards.md §5)
        {
            TypeId vt = u->types[id];
            if (is_array(vt))
            {
                unsupported(n->tok, "an array value with its error");
                return;
            }
            uint32_t vk = is_multi(vt) ? slots_of(vt) : 1;
            MirSlot vs = vk > 1 ? temp_n(vk) : temp(), es = temp();
            NodeId saved = L.handled_call, saved_guard = L.guard_call;
            L.handled_call = n->a;
            L.guard_call = NODE(u, n->a)->kind == AST_CALL && !sema_raises_nothing(u->refs[n->a]) ? n->a : 0;
            L.handled_error = 0;
            // the arena, as it is at the call: given back on an error (DEFINE_ROLLBACK, the checker's)
            NodeId arena = (n->aux & DEFINE_ROLLBACK) ? arena_argument(n->a) : 0;
            MirSlot arena_at = 0, snapshot = 0;
            SymId arena_st = 0;
            if (arena)
            {
                arena_st = type_ref(type_ref(u->types[arena]));
                arena_at = temp();
                into(lower_expr(arena), arena_at);
                uint32_t k = L.perm;
                L.perm += struct_slots(arena_st);
                MirInst *ad = inst(MIR_ADDR);
                ad->d = temp();
                ad->a = SLOT_PERM | k;
                ad->imm = struct_slots(arena_st);
                snapshot = ad->d;
                copy_fields(snapshot, 0, arena_at, 0, arena_st);
            }
            MirSlot v = lower_expr(n->a);
            L.handled_call = saved;
            L.guard_call = saved_guard;
            if (vk > 1)
            {
                copy_slots(vs, v, vk); // a struct value: its slots
            }
            else if (vt != T_VOID && vt != T_NONE)
            {
                into(v, vs);
            }
            into(L.handled_error ? L.handled_error : emit_const(0), es); // a call that cannot fail: nil
            if (arena)
            {
                uint32_t kept = new_label();
                MirInst *j = inst(MIR_JZ);
                j->a = es;
                j->imm = kept;
                copy_fields(arena_at, 0, snapshot, 0, arena_st); // an error: the arena as it was
                place_label(kept);
            }
            push_local_n(token_name(TOK(u, n->tok)), vs, vk);
            push_local(token_name(TOK(u, n->b)), es);
            if (n->aux & DEFINE_UNREAD) // no line reads e: an error that reaches it stops the program
            {
                uint32_t ok = new_label();
                MirInst *j = inst(MIR_JZ);
                j->a = es;
                j->imm = ok;
                int line, col;
                source_pos(u->src, TSTART(TOK(u, n->b)), &line, &col);
                char place[540], shown[540], text[640];
                int pl = snprintf(place, sizeof(place), "%s:%d:%d", u->path, line, col);
                trap_place(place, pl < 0 ? 0 : (size_t)pl >= sizeof(place) ? sizeof(place) - 1 : (size_t)pl, shown,
                           sizeof(shown));
                const Token *et = TOK(u, n->b);
                int tl = snprintf(text, sizeof(text), "%s: panic.unhandled: the error in '%.*s' is not handled\n",
                                  shown, (int)et->len, TSTART(et));
                MirSlot msg = string_slot((const uint8_t *)text, (size_t)(tl < 0 ? 0 : tl));
                trap_end(msg, PANIC_UNHANDLED);
                place_label(ok);
            }
            L.top = top + vk + 1;
            return;
        }
        if (NODE(u, n->a)->kind == AST_FN_LIT)
        {
            return; // generated as a function of its own; calls to the local name it directly
        }
        if (type_kind(u->types[id]) == T_FUNC) // `f := double`: calls name it; `a := f(x)`: bound
        {
            if (NODE(u, n->a)->kind == AST_CALL)
            {
                lower_bound_args(id, top);
            }
            return;
        }
        if (is_dyn(u->types[id])) // `parte := x[2..]`: a slice, its address and length
        {
            MirSlot slot = temp_n(2);
            dyn_into(n->a, slot);
            push_local_n(token_name(TOK(u, n->tok)), slot, 2);
            L.top = top + 2;
            return;
        }
        if (is_array(u->types[id])) // `c := a`: a copy of a's elements
        {
            uint32_t k = slots_of(u->types[id]);
            MirSlot slot = temp_n(k);
            copy_array_into(n->a, slot, k);
            push_local_n(token_name(TOK(u, n->tok)), slot, k);
            L.top = top + k;
            return;
        }
        if (is_struct(u->types[id])) // a struct value: its own block of slots
        {
            if (NODE(u, n->a)->kind == AST_STRUCT_LIT && lower_fields_local(id, n->a, top))
            {
                return; // its fields in slots of their own
            }
            uint32_t k = slots_of(u->types[id]);
            MirSlot slot = temp_n(k);
            if (NODE(u, n->a)->kind == AST_STRUCT_LIT) // a new local: nothing reads it yet
            {
                struct_literal_at(n->a, slot);
            }
            else
            {
                lower_struct_into(n->a, slot);
            }
            push_local_n(token_name(TOK(u, n->tok)), slot, k);
            L.top = top + k;
            return;
        }
        MirSlot slot = temp(); // the local lives where the statement's temporaries began
        into(lower_as(n->a, u->types[id]), slot);
        push_local(token_name(TOK(u, n->tok)), slot);
        L.top = top + 1;
        return;
    }
    case AST_FIELD_DECL: // a local with its type: its value converted to it, or zero
    {
        TypeId t = u->types[id];
        if ((n->aux & FIELD_RUNTIME) && is_dyn(t) && L.nheap_all < 64)
        {
            // `[n]u8 buf` (R58): n * size zeroed bytes from local_take; buf is (address, n)
            MirSlot slot = temp_n(2); // first: the length's temporaries come after it
            into(lower_as(NODE(u, n->a)->b, T_U64), slot + 1);
            MirSlot p = SLOT_PERM | L.perm;
            L.perm += 2;
            uint32_t size = type_layout(type_ref(t)).size;
            if (size == 1)
            {
                MirInst *k = inst(MIR_COPY); // (not into: slot + 1 is a temp, and must keep the length)
                k->d = p + 1;
                k->a = slot + 1;
            }
            else
            {
                bini(MB_MUL, MV_U64, p + 1, slot + 1, size);
            }
            MirInst *c = inst(MIR_COPY);
            c->d = SLOT_WIN | 0;
            c->a = p + 1;
            inst(MIR_CALL)->imm = sema_local_heap(0);
            into(SLOT_WIN | 0, p);
            into(p, slot);
            L.heap_all[L.nheap_all++] = p;
            L.nheap++;
            push_local_n(token_name(TOK(u, n->tok)), slot, 2);
            L.top = top + 2;
            return;
        }
        if (is_dyn(t)) // `ys: [..]u32 = x`: a slice of its value, or empty
        {
            MirSlot slot = temp_n(2);
            if (n->b)
            {
                dyn_into(n->b, slot);
            }
            else
            {
                into(emit_const(0), slot);
                into(emit_const(0), slot + 1);
            }
            push_local_n(token_name(TOK(u, n->tok)), slot, 2);
            L.top = top + 2;
            return;
        }
        if (is_array(t)) // its elements start at zero, or are a copy of its value's
        {
            uint32_t k = slots_of(t);
            MirSlot slot = temp_n(k);
            if (n->b)
            {
                copy_array_into(n->b, slot, k);
            }
            else
            {
                MirInst *z = inst(MIR_ZERO);
                z->a = slot;
                z->imm = k;
            }
            push_local_n(token_name(TOK(u, n->tok)), slot, k);
            L.top = top + k;
            return;
        }
        if (is_struct(t))
        {
            if (n->b && NODE(u, n->b)->kind == AST_STRUCT_LIT && lower_fields_local(id, n->b, top))
            {
                return; // its fields in slots of their own
            }
            uint32_t k = slots_of(t);
            MirSlot slot = temp_n(k);
            if (n->b)
            {
                if (NODE(u, n->b)->kind == AST_STRUCT_LIT) // a new local: nothing reads it yet
                {
                    struct_literal_at(n->b, slot);
                }
                else
                {
                    lower_struct_into(n->b, slot);
                }
            }
            else
            {
                for (uint32_t i = 0; i < k; i++)
                {
                    into(emit_const(0), slot + i);
                }
            }
            push_local_n(token_name(TOK(u, n->tok)), slot, k);
            L.top = top + k;
            return;
        }
        MirSlot slot = temp();
        into(n->b ? lower_as(n->b, t) : emit_const(0), slot);
        push_local(token_name(TOK(u, n->tok)), slot);
        L.top = top + 1;
        return;
    }
    case AST_RETURN:
        lower_return(n->a);
        L.top = top;
        return;
    default:
    {
        MirSlot r = lower_expr(id);
        if (n->kind == AST_CALL && u->types[id] == T_ERROR && u->refs[id] && !sema_fn_fails(u->refs[id]))
        {
            error_up(r); // `run()` alone: its error goes up
        }
        L.top = top;
        return;
    }
    }
}

static const AstNode *fn_node(const Unit *u, SymId fn)
{
    const AstNode *n = NODE(u, SYM(fn)->decl);
    return n->kind == AST_DEFINE ? NODE(u, n->a) : n;
}

int mir_lowerable(Unit *u, SymId fn, int report)
{
    const AstNode *n = fn_node(u, fn);
    (void)report;
    return SYM(fn)->owner || !(n->flags & AST_F_SELF);
}

static MirSlot emit_const(uint64_t v);

// The leaves of a struct global from `leaf` on, from the bytes at off of the value the compiler
// computed (0 without one: a struct variable with no initializer starts at zero).
// A module-level struct's initial value, from the image the compiler computed (0 without one),
// stored in its block at base + off, field by field.
static void global_init_struct(MirSlot base, const ComptimeAggregate *c, uint32_t off, TypeId t)
{
    if (type_kind(t) == T_STRUCT)
    {
        SymId st = type_ref(t);
        Unit *home = &cx.units[SYM(st)->unit];
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind == AST_FIELD_DECL && !layout_member_gone(st, m))
            {
                global_init_struct(base, c, off + layout_member_offset(st, m),
                                   sema_type_of(home, NODE(home, m)->a, st));
            }
        }
        return;
    }
    uint32_t n = type_kind(t) == T_ARRAY ? type_len(t) : 1;
    TypeId et = type_kind(t) == T_ARRAY ? type_ref(t) : t;
    uint32_t w = type_layout(et).size;
    MirSlot mark = L.top; // (after base: the temporaries of each store are free again)
    for (uint32_t e = 0; e < n; e++)
    {
        uint32_t at = off + e * w;
        if (is_struct(et))
        {
            global_init_struct(base, c, at, et);
            continue;
        }
        if (is_dyn(et)) // a []u8: the address of its bytes, then how many
        {
            for (uint32_t j = 0; j < 2; j++)
            {
                uint64_t v = c && (at / 8 + j) < c->n ? c->slots[at / 8 + j] : 0;
                MirSlot word = emit_const(v);
                if (!j && c && at / 8 < c->n && c->str[at / 8])
                {
                    bini(MB_ADD, MV_U64, word, string_slot(c->str[at / 8], c->len[at / 8]), 8);
                }
                MirInst *st = inst(MIR_STORE);
                st->var = MV_U64;
                st->a = base;
                st->b = word;
                st->imm = at + 8 * j;
            }
            L.top = mark;
            continue;
        }
        uint64_t v = 0;
        if (c && at + w <= c->n * 8)
        {
            memcpy(&v, (const uint8_t *)c->slots + at, w > 8 ? 8 : w);
        }
        int var = int_variant(et);
        MirSlot k = emit_const(var >= 0 ? mir_normalize(v, var) : v);
        MirInst *st = inst(MIR_STORE);
        st->var = (uint8_t)mem_variant(et);
        st->a = base;
        st->b = k;
        st->imm = at;
        L.top = mark;
    }
}

// main's prologue: every module-level variable of the program gets its initial value (a literal,
// or 0). An initializer that is not a literal is reported where the variable is used.
static void init_globals(void)
{
    for (SymId s = 1; s < cx.syms.size; s++)
    {
        NodeId init;
        if (!is_global(s, &init))
        {
            continue;
        }
        uint64_t constant;
        if (global_constant(s, &constant))
        {
            continue; // nothing writes it: its loads are its value, and it has no slot
        }
        const Unit *home = &cx.units[SYM(s)->unit];
        uint64_t value = 0;
        uint64_t computed;
        const ComptimeAggregate *text = init ? sema_comptime_aggregate(s) : NULL;
        TypeId gt = sema_value_type((Unit *)home, s);
        if (is_struct(gt)) // a struct variable: each leaf from the value the compiler computed
        {
            MirSlot mark = L.top;
            global_init_struct(global_addr(s, 0), text, 0, gt);
            L.top = mark;
            continue;
        }
        if (is_dyn(gt)) // a []u8: the text the compiler computed, a literal, or empty
        {
            MirSlot mark = L.top, k;
            const AstNode *n = init ? NODE(home, init) : NULL;
            if (text && text->str[0])
            {
                k = computed_string(text);
            }
            else if (n && n->kind == AST_STRING_LIT)
            {
                Unit *saved = L.u;
                L.u = (Unit *)home; // (the text is read from its file's tokens)
                k = lower_string(TOK(home, n->tok));
                L.u = saved;
            }
            else if (!init)
            {
                k = temp_n(2);
                into(emit_const(0), k);
                into(emit_const(0), k + 1);
            }
            else
            {
                continue; // not a literal: not given a place, so a use of it is reported
            }
            for (uint32_t j = 0; j < 2; j++)
            {
                MirInst *st = inst(MIR_GSTORE);
                st->a = k + j;
                st->imm = global_index(s) + j;
            }
            L.top = mark;
            continue;
        }
        if (init && sema_comptime_value(s, &computed))
        {
            int v = int_variant(sema_value_type((Unit *)home, s));
            value = v >= 0 ? mir_normalize(computed, v) : computed;
        }
        else if (init)
        {
            const AstNode *n = NODE(home, init);
            const Token *t = TOK(home, n->tok);
            if (n->kind != AST_NUMBER_LIT || memchr(TSTART(t), '.', t->len))
            {
                continue; // not a literal: not given a place, so a use of it is reported
            }
            int v = int_variant(sema_value_type((Unit *)home, s));
            value = v >= 0 ? mir_normalize(literal_value(t), v) : literal_value(t);
        }
        MirSlot k = emit_const(value);
        MirInst *st = inst(MIR_GSTORE);
        st->a = k;
        st->imm = global_index(s);
        L.top = k; // the temporary is free again
    }
}

// A clause's test: go to `miss` when `slot <op> k` (in variant v).
static void miss_if(uint8_t op, int v, MirSlot slot, uint64_t k, uint32_t miss)
{
    MirSlot t = temp();
    if (k < 0x10000)
    {
        bini(op, v, t, slot, k);
    }
    else
    {
        MirSlot c = emit_const(k);
        MirInst *i = inst(MIR_BIN);
        i->sub = op;
        i->var = (uint8_t)v;
        i->d = t;
        i->a = slot;
        i->b = c;
    }
    MirInst *j = inst(MIR_JNZ);
    j->a = t;
    j->imm = miss;
    L.top = t; // the test's temporary is free again
}

// Go to `miss` unless the len bytes at the address in s are text: a word of 8 at a time, then
// the rest as one word ending at the end (it overlaps the last one), or as 4, 2 and 1 bytes,
// overlapping too (every target is little-endian and loads at any address).
static void miss_unless_bytes(MirSlot s, const uint8_t *text, size_t len, uint32_t miss)
{
    uint32_t top = L.top;
    MirSlot w = temp();
    for (size_t at = 0; at < len;)
    {
        size_t left = len - at;
        // the width of this load, and where it starts (back from the end: it overlaps)
        int width = left >= 8 || len >= 8 ? 8 : left >= 4 || len >= 4 ? 4 : left >= 2 || len >= 2 ? 2 : 1;
        size_t from = left >= (size_t)width ? at : len - (size_t)width;
        uint64_t k = 0;
        for (int b = 0; b < width; b++)
        {
            k |= (uint64_t)text[from + (size_t)b] << (8 * b);
        }
        int var = width == 8 ? MV_U64 : width == 4 ? MV_U32 : width == 2 ? MV_U16 : MV_U8;
        MirInst *ld = inst(MIR_LOAD);
        ld->var = (uint8_t)var;
        ld->d = w;
        ld->a = s;
        ld->imm = from;
        miss_if(MB_NE, var, w, k, miss);
        at = from + (size_t)width;
    }
    L.top = top;
}

// A string pattern: the length, then the bytes (a []u8 is the address of its bytes in s, their
// count in s + 1).
static void miss_unless_text(MirSlot s, uint32_t tok, uint32_t miss)
{
    uint8_t text[4096];
    size_t len = sema_pattern_text(L.u, tok, text, sizeof(text));
    if (len > sizeof(text))
    {
        unsupported(tok, "a string pattern longer than 4096 bytes");
        return;
    }
    miss_if(MB_NE, MV_U64, s + 1, len, miss);
    miss_unless_bytes(s, text, len, miss);
}

// ---- `==` of two views (a []u8, `[..]T`, an array): equal lengths, then equal bytes ----------------

// r = 1 when the n bytes at pa and at pb are the same, else 0: 8 at a time, then one at a time.
// pa, pb and n are moved on (temporaries, or the routine's own parameters).
static void bytes_loop(MirSlot pa, MirSlot pb, MirSlot n, MirSlot r)
{
    uint32_t words = new_label(), tail = new_label(), no = new_label(), done = new_label();
    into(emit_const(1), r);
    MirSlot x = temp(), y = temp(), t = temp();
    for (int wide = 1; wide >= 0; wide--)
    {
        place_label(wide ? words : tail);
        if (wide)
        {
            bini(MB_LT, MV_U64, t, n, 8);
        }
        MirInst *j = inst(wide ? MIR_JNZ : MIR_JZ);
        j->a = wide ? t : n;
        j->imm = wide ? tail : done;
        for (int side = 0; side < 2; side++)
        {
            MirInst *ld = inst(MIR_LOAD);
            ld->var = wide ? MV_U64 : MV_U8;
            ld->d = side ? y : x;
            ld->a = side ? pb : pa;
            ld->imm = 0;
        }
        MirInst *c = inst(MIR_BIN);
        c->sub = MB_NE;
        c->var = wide ? MV_U64 : MV_U8;
        c->d = t;
        c->a = x;
        c->b = y;
        j = inst(MIR_JNZ);
        j->a = t;
        j->imm = no;
        bini(MB_ADD, MV_U64, pa, pa, wide ? 8 : 1);
        bini(MB_ADD, MV_U64, pb, pb, wide ? 8 : 1);
        bini(MB_SUB, MV_U64, n, n, wide ? 8 : 1);
        inst(MIR_JUMP)->imm = wide ? words : tail;
    }
    place_label(no);
    into(emit_const(0), r);
    place_label(done);
}

// Go to miss unless the views in a and b (address, length) have the same length; then r, 1 when
// their bytes are the same (elements of size bytes).
static MirSlot views_same(MirSlot a, MirSlot b, uint32_t size, uint32_t miss)
{
    MirSlot t = temp();
    MirInst *c = inst(MIR_BIN);
    c->sub = MB_NE;
    c->var = MV_U64;
    c->d = t;
    c->a = a + 1;
    c->b = b + 1;
    MirInst *j = inst(MIR_JNZ);
    j->a = t;
    j->imm = miss;
    MirSlot bytes = a + 1;
    if (size != 1)
    {
        bytes = temp();
        bini(MB_MUL, MV_U64, bytes, a + 1, size);
    }
    SymId h = !L.for_compiler && !sema_capturing() ? routine(0, ROUTINE_EQUAL) : 0;
    MirSlot r = temp();
    if (h)
    {
        into(a, SLOT_WIN | 0);
        into(b, SLOT_WIN | 1);
        into(bytes, SLOT_WIN | 2);
        inst(MIR_CALL)->imm = h;
        into(SLOT_WIN | 0, r);
    }
    else // (the compiler's own runs: the interpreter has no routines)
    {
        MirSlot pa = into(a, temp()), pb = into(b, temp()), k = into(bytes, temp());
        bytes_loop(pa, pb, k, r);
    }
    return r;
}

// A literal this long or shorter is compared in place, word by word; a longer one, and two
// values the run makes, by the routine (bytes.equal, once per program).
#define EQUAL_INLINE 32

// `a == b` (ne: `a != b`) of two views whose elements are their bytes (the checker said so).
static MirSlot lower_view_equal(NodeId id, int ne)
{
    Unit *u = L.u;
    const AstNode *n = NODE(u, id);
    NodeId left = n->a, right = n->b;
    while (NODE(u, left)->kind == AST_PAREN_GROUP)
    {
        left = NODE(u, left)->a;
    }
    while (NODE(u, right)->kind == AST_PAREN_GROUP)
    {
        right = NODE(u, right)->a;
    }
    if (NODE(u, left)->kind == AST_STRING_LIT) // the literal on the right
    {
        NodeId k = left;
        left = right;
        right = k;
    }
    TypeId vt = is_dyn(u->types[left]) ? u->types[left] : u->types[right];
    vt = type_kind(vt) == T_PTR ? type_ref(vt) : vt;
    uint32_t size = type_layout(type_ref(vt)).size;
    MirSlot d = temp();
    uint32_t miss = new_label();
    uint8_t text[EQUAL_INLINE + 1];
    size_t len = NODE(u, right)->kind == AST_STRING_LIT && size == 1
                     ? decode_string(TOK(u, NODE(u, right)->tok), text, sizeof(text))
                     : sizeof(text);
    if (len <= EQUAL_INLINE)
    {
        MirSlot s = dyn_slots(left);
        into(emit_const(ne), d);
        miss_if(MB_NE, MV_U64, s + 1, len, miss);
        miss_unless_bytes(s, text, len, miss);
        into(emit_const(!ne), d);
        place_label(miss);
        return d;
    }
    MirSlot a = dyn_slots(left), b = dyn_slots(right);
    into(emit_const(ne), d);
    MirSlot r = views_same(a, b, size, miss);
    if (ne)
    {
        MirInst *x = inst(MIR_BINI);
        x->sub = MB_EQ;
        x->var = MV_U8;
        x->d = d;
        x->a = r;
        x->imm = 0;
    }
    else
    {
        into(r, d);
    }
    place_label(miss);
    return d;
}


// ---- `==` of two structs: field by field ----------------------------------------------------------

static void fields_equal(MirSlot pa, MirSlot pb, uint32_t off, SymId st, uint32_t miss);

// Go to miss unless the values of type t at pa + off and pb + off are equal: a struct field by
// field, an array of numbers or bools by its bytes (in place up to EQUAL_INLINE of them, else
// bytes.equal), an array of structs element by element.
static void typed_equal(MirSlot pa, MirSlot pb, uint32_t off, TypeId t, uint32_t miss)
{
    if (is_struct(t))
    {
        fields_equal(pa, pb, off, type_ref(t), miss);
        return;
    }
    uint32_t n = 1;
    TypeId et = t;
    while (is_array(et))
    {
        n *= type_len(et);
        et = type_ref(et);
    }
    uint32_t w = type_layout(et).size;
    if (is_struct(et))
    {
        for (uint32_t e = 0; e < n; e++)
        {
            fields_equal(pa, pb, off + e * w, type_ref(et), miss);
        }
        return;
    }
    if (n * w > EQUAL_INLINE)
    {
        MirSlot va = temp_n(2), vb = temp_n(2);
        bini(MB_ADD, MV_U64, va, pa, off);
        bini(MB_ADD, MV_U64, vb, pb, off);
        into(emit_const(n), va + 1);
        into(emit_const(n), vb + 1);
        MirInst *j = inst(MIR_JZ);
        j->a = views_same(va, vb, w, miss);
        j->imm = miss;
        return;
    }
    int var = mem_variant(et);
    for (uint32_t e = 0; e < n; e++)
    {
        MirSlot x = temp(), y = temp();
        for (int side = 0; side < 2; side++)
        {
            MirInst *ld = inst(MIR_LOAD);
            ld->var = (uint8_t)var;
            ld->d = side ? y : x;
            ld->a = side ? pb : pa;
            ld->imm = off + e * w;
        }
        MirSlot ne = temp();
        MirInst *c = inst(MIR_BIN);
        c->sub = MB_NE;
        c->var = (uint8_t)var;
        c->d = ne;
        c->a = x;
        c->b = y;
        MirInst *j = inst(MIR_JNZ);
        j->a = ne;
        j->imm = miss;
    }
}

// The fields of struct st with bytes (one with none is the same constant in both).
static void fields_equal(MirSlot pa, MirSlot pb, uint32_t off, SymId st, uint32_t miss)
{
    Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL || layout_member_gone(st, m))
        {
            continue;
        }
        typed_equal(pa, pb, off + layout_member_offset(st, m), sema_type_of(home, NODE(home, m)->a, st), miss);
    }
}

// `a == b` (ne: `a != b`) of two structs whose fields are numbers, bools, structs and arrays of
// those (the checker said so): each where it is, or a copy of a value the run makes.
static MirSlot lower_struct_equal(NodeId id, int ne)
{
    const AstNode *n = NODE(L.u, id);
    MirSlot pa = lower_struct_addr(n->a);
    MirSlot pb = lower_struct_addr(n->b);
    MirSlot d = temp();
    uint32_t miss = new_label();
    into(emit_const(ne), d);
    fields_equal(pa, pb, 0, type_ref(L.u->types[n->a]), miss);
    into(emit_const(!ne), d);
    place_label(miss);
    return d;
}

// Go to `miss` unless the value in `slot` (of type t) is one the pattern takes.
static void pattern_test(const Pattern *pat, TypeId t, MirSlot slot, uint32_t miss)
{
    if (pat->kind == PATTERN_TEXT)
    {
        miss_unless_text(slot, pat->tok, miss);
        return;
    }
    int v = int_variant(t);
    if (pat->kind == PATTERN_VALUE)
    {
        uint64_t k = mir_normalize(pat->lo, v);
        if (k == 0 || t == T_BOOL) // the branch asks the value itself
        {
            MirInst *j = inst(k ? MIR_JZ : MIR_JNZ);
            j->a = slot;
            j->imm = miss;
            return;
        }
        miss_if(MB_NE, v, slot, k, miss);
        return;
    }
    int is_signed = v >= MV_I8;
    uint64_t lo = mir_normalize(pat->lo, v), hi = mir_normalize(pat->hi, v);
    uint64_t min = is_signed ? mir_normalize(1ull << ((8u << (v - MV_I8)) - 1), v) : 0;
    uint64_t max = mir_normalize(is_signed ? (1ull << ((8u << (v - MV_I8)) - 1)) - 1
                                           : ~0ull >> (64 - (8u << (v - MV_U8))), v);
    if (lo != min)
    {
        miss_if(MB_LT, v, slot, lo, miss);
    }
    if (hi != max)
    {
        miss_if(MB_GT, v, slot, hi, miss);
    }
}

// A name pattern known only at run time: on to `miss` unless the value equals it.
static MirSlot views_same(MirSlot a, MirSlot b, uint32_t size, uint32_t miss);
static void miss_unless_equal(MirSlot slot, NodeId value, TypeId t, uint32_t miss)
{
    MirSlot top = L.top;
    if (t == T_STR) // a []u8: its length, then its bytes
    {
        MirSlot same = views_same(slot, dyn_slots(value), 1, miss);
        MirInst *j = inst(MIR_JZ);
        j->a = same;
        j->imm = miss;
        L.top = top;
        return;
    }
    int mixed;
    int exact = exact_compare_variant(t, L.u->types[value], &mixed); // another width: by value
    if (mixed) // a u64 and a signed value: a negative one is never equal
    {
        MirSlot v = lower_expr(value);
        int value_signed = is_signed(int_variant(L.u->types[value]));
        MirSlot neg = temp();
        bini(MB_LT, MV_I64, neg, value_signed ? v : slot, 0);
        MirInst *jn = inst(MIR_JNZ);
        jn->a = neg;
        jn->imm = miss;
        MirSlot r = temp();
        MirInst *i = inst(MIR_BIN);
        i->sub = MB_NE;
        i->var = MV_U64;
        i->d = r;
        i->a = slot;
        i->b = v;
        MirInst *j = inst(MIR_JNZ);
        j->a = r;
        j->imm = miss;
        L.top = top;
        return;
    }
    MirSlot v = exact >= 0 ? lower_expr(value) : lower_as(value, t);
    MirSlot r = temp();
    MirInst *i = inst(MIR_BIN);
    i->sub = MB_NE;
    i->var = (uint8_t)(exact >= 0 ? exact : int_variant(t));
    i->d = r;
    i->a = slot;
    i->b = v;
    MirInst *j = inst(MIR_JNZ);
    j->a = r;
    j->imm = miss;
    L.top = top;
}

// ---- arms (docs/std.md §8) ------------------------------------------------------------------------
//
// Each arm: its tests go on to the next arm when the value is not one it takes, a name binds the
// value's slot, then the result. On the parameters (a function body of arms) each result is the
// return; on a value, it goes to the match's slot (a value) or is a statement, and the arm goes to
// the end. The last arm has no test when the arms above leave it only its values (MATCH_LAST_FREE).
static MirSlot lower_match(NodeId id, TypeId want)
{
    return lower_match_as(id, want, 0);
}

// ---- dispatch by search (std.md §8: arms are disjoint, so their order is free) ---------------------
//
// One integer value and at least TREE_MIN arms whose patterns the compiler knows: the values are
// laid out as sorted segments (gaps going to `_`, or to the end), and a binary search over them
// picks the arm in log2 compares instead of one or two per arm.
#define TREE_MIN 4
#define TREE_MAX 64

typedef struct
{
    int64_t lo;       // ordering key of the first value (signed order; unsigned values biased)
    uint64_t lo_bits; // the first value, as the variant holds it
    uint32_t target;  // the arm's label
} Segment;

static void tree_emit(const Segment *s, int a, int b, int v, MirSlot slot)
{
    if (b - a == 1)
    {
        inst(MIR_JUMP)->imm = s[a].target;
        return;
    }
    int mid = (a + b) / 2;
    if (b - mid == 1) // the right side is one arm: branch straight to it
    {
        miss_if(MB_GE, v, slot, s[mid].lo_bits, s[mid].target);
        tree_emit(s, a, mid, v, slot);
        return;
    }
    uint32_t right = new_label();
    miss_if(MB_GE, v, slot, s[mid].lo_bits, right);
    tree_emit(s, a, mid, v, slot);
    place_label(right);
    tree_emit(s, mid, b, v, slot);
}

// MODAL_TREE=0 tests the arms one after another instead, to compare (the fuzzer runs both).
static int tree_mode(void)
{
    static int mode = -1;
    if (mode < 0)
    {
        const char *e = getenv("MODAL_TREE");
        mode = e && e[0] == '0' ? 0 : 1;
    }
    return mode;
}

typedef struct
{
    Segment seg[2 * TREE_MAX + 1];
    int n, variant;
} TreePlan;

// The first arm keeps its own test, in place, as written: the order says which arm to try first
// (a hot arm written first costs one compare and no jump), and the search covers the others. Its
// values never reach the search, so they go to whichever target is next to them.
static int match_tree(const AstNode *m, int ns, TypeId t, uint32_t miss, uint32_t *entry, TreePlan *plan)
{
    Unit *u = L.u;
    int v = int_variant(t);
    if (ns != 1 || v < 0 || t == T_BOOL || !tree_mode())
    {
        return 0;
    }
    int is_signed = v >= MV_I8, width = 8 << (is_signed ? v - MV_I8 : v - MV_U8);
    uint64_t bias = is_signed ? 0 : 1ull << 63;
    struct
    {
        int64_t lo, hi;
        uint64_t lo_bits;
        int arm;
    } in[TREE_MAX];
    int n = 0, i = 0, any = -1;
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm), i++)
    {
        NodeId pat = NODE(u, arm)->a;
        Pattern pt;
        if (i >= TREE_MAX || NEXT(u, pat))
        {
            return 0;
        }
        if (i == 0) // tested in place; checked like the others, so the shape is known
        {
            if (!(NODE(u, pat)->kind == AST_PATTERN && (NODE(u, pat)->aux & PAT_ANY)) &&
                (!sema_arm_pattern(u, pat, t, &pt) || pt.kind == PATTERN_TEXT))
            {
                return 0;
            }
            continue;
        }
        if (NODE(u, pat)->kind == AST_PATTERN && (NODE(u, pat)->aux & PAT_ANY))
        {
            any = i;
            continue;
        }
        if (!sema_arm_pattern(u, pat, t, &pt) || pt.kind == PATTERN_TEXT)
        {
            return 0; // a value known only at run time keeps its place: tested in order
        }
        uint64_t lo = mir_normalize(pt.lo, v), hi = pt.kind == PATTERN_RANGE ? mir_normalize(pt.hi, v) : lo;
        in[n].lo = (int64_t)(lo ^ bias);
        in[n].hi = (int64_t)(hi ^ bias);
        in[n].lo_bits = lo;
        in[n].arm = i;
        n++;
    }
    if (n + 1 < TREE_MIN)
    {
        return 0;
    }
    for (int k = 1; k < n; k++) // sorted by their first value (they are disjoint)
    {
        for (int j = k; j > 0 && in[j].lo < in[j - 1].lo; j--)
        {
            __typeof__(in[0]) x = in[j];
            in[j] = in[j - 1];
            in[j - 1] = x;
        }
    }
    for (int k = 0; k <= i; k++)
    {
        entry[k] = new_label();
    }
    uint32_t rest = any >= 0 ? entry[any] : miss;
    uint64_t umax = width == 64 ? ~0ull : (1ull << width) - 1;
    int64_t min = is_signed ? (int64_t)(0ull - (1ull << (width - 1))) : (int64_t)(0 ^ bias); // (not -x: INT64_MIN)
    int64_t max = is_signed ? (int64_t)((1ull << (width - 1)) - 1) : (int64_t)(umax ^ bias);
    Segment seg[2 * TREE_MAX + 1];
    int ns2 = 0, done = 0;
    int64_t at = min; // the first value not laid out yet
    for (int k = 0; k < n && !done; k++)
    {
        if (in[k].lo > at) // a gap before this arm's values: `_`'s, or nobody's
        {
            seg[ns2++] = (Segment){at, 0, rest};
        }
        seg[ns2++] = (Segment){in[k].lo, 0, entry[in[k].arm]};
        if (in[k].hi == max)
        {
            done = 1;
        }
        else
        {
            at = in[k].hi + 1;
        }
    }
    if (!done)
    {
        seg[ns2++] = (Segment){at, 0, rest};
    }
    // Neighbours with the same target are one segment.
    int w = 0;
    for (int k = 0; k < ns2; k++)
    {
        if (w && seg[w - 1].target == seg[k].target)
        {
            continue;
        }
        seg[w++] = seg[k];
    }
    // The values as the variant holds them (a signed key is already sign-extended).
    for (int k = 0; k < w; k++)
    {
        seg[k].lo_bits = is_signed ? (uint64_t)seg[k].lo : (uint64_t)seg[k].lo ^ bias;
    }
    memcpy(plan->seg, seg, (size_t)w * sizeof(Segment));
    plan->n = w;
    plan->variant = v;
    return 1;
}

// returned: the match is a `return`'s value; each arm returns (and the function ends there).
// The `arena` context a call takes: its argument (an identifier named like its struct), or 0.
static NodeId arena_argument(NodeId call)
{
    Unit *u = L.u;
    for (NodeId a = NODE(u, call)->b; a; a = NEXT(u, a))
    {
        TypeId at = u->types[a];
        const Token *t = TOK(u, NODE(u, a)->tok);
        if (NODE(u, a)->kind == AST_IDENT && type_kind(at) == T_PTR && type_kind(type_ref(at)) == T_STRUCT &&
            t->len == 5 && memcmp(TSTART(t), "arena", 5) == 0)
        {
            return a;
        }
    }
    return 0;
}

// A stage on a call that can fail (MATCH_ERRORS): its value and its error, each arm testing one
// side (sema_error_arm). What no arm takes goes on: an error up (or to `n, e :=`), a value as
// the stage's value. returned: the stage is the function's one-slot result; each arm returns its
// own value, so a call there is a tail call (mark_tail_calls), as in a body of arms.
static MirSlot lower_error_match(NodeId id, TypeId want, int returned)
{
    Unit *u = L.u;
    const AstNode *m = NODE(u, id);
    NodeId subject = m->a;
    TypeId vt = u->types[subject];
    int handled = L.handled_call == id; // `n, e := parse(s).(...)`
    int gives_nil = (m->aux & MATCH_NIL) != 0;
    NodeId saved = L.handled_call;
    L.handled_call = subject;
    L.handled_error = 0;
    MirSlot v0 = lower_expr(subject);
    MirSlot err0 = L.handled_error ? L.handled_error : emit_const(0);
    L.handled_call = saved;
    // a struct value takes its slots (`edge(k).(error: point{ ... })`)
    uint32_t vk = vt == T_VOID || vt == T_NONE ? 1 : slots_of(vt);
    MirSlot val = vk > 1 ? temp_n(vk) : temp(), err = temp();
    if (vk > 1)
    {
        copy_slots(val, v0, vk);
    }
    else
    {
        into(v0, val);
    }
    into(err0, err);
    int value = !(m->aux & MATCH_STATEMENT) && want != T_VOID && want != T_NONE;
    uint32_t rk = value ? slots_of(want) : 1;
    MirSlot r = value ? (rk > 1 ? temp_n(rk) : temp()) : 0;
    returned = returned && value && rk == 1 && !handled;
    uint32_t end = new_label(), top = L.top;
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        const AstNode *a = NODE(u, arm);
        uint32_t next = new_label();
        uint64_t eid;
        int cls = sema_error_arm(u, a->a, vt, &eid);
        if (gives_nil && cls == EARM_NAME)
        {
            cls = EARM_ERROR; // `nil:`: the other side
        }
        if (cls == EARM_ERROR || cls == EARM_VALUE_TYPE || cls == EARM_VALUE)
        {
            MirInst *j = inst(cls == EARM_ERROR ? MIR_JZ : MIR_JNZ); // an error / no error
            j->a = err;
            j->imm = next;
        }
        if (cls == EARM_NAME)
        {
            miss_if(MB_NE, MV_U64, err, eid, next);
        }
        if (cls == EARM_VALUE)
        {
            Pattern pt;
            NodeId name;
            if (sema_arm_pattern(u, a->a, vt, &pt))
            {
                pattern_test(&pt, vt, val, next);
            }
            else if ((name = sema_arm_name(u, a->a, vt)))
            {
                miss_unless_equal(val, name, vt, next);
            }
        }
        NodeId res = a->b;
        SymId given = NODE(u, res)->kind == AST_IDENT && u->refs[res] && SYM(u->refs[res])->kind == SYM_METHOD
                          ? u->refs[res]
                          : 0;
        if (given) // `u64: double`: the function is given the value
        {
            if (vk > 1)
            {
                copy_slots(SLOT_WIN | 0, val, vk);
            }
            else
            {
                into(val, SLOT_WIN | 0);
            }
            inst(MIR_CALL)->imm = given;
            if (value && rk > 1)
            {
                copy_slots(r, SLOT_WIN | 0, rk);
            }
            else if (value)
            {
                into(SLOT_WIN | 0, r);
            }
        }
        else if (returned)
        {
            int kind = NODE(u, res)->kind;
            if (kind == AST_BLOCK || kind == AST_RETURN || kind == AST_ASSIGN || kind == AST_FIELD_DECL ||
                kind == AST_IF || kind == AST_FOR)
            {
                lower_stmt(res);
            }
            else
            {
                lower_return(res);
            }
            if (!L.f->n || L.f->code[L.f->n - 1].op != MIR_RET)
            {
                inst(MIR_RET);
            }
        }
        else if (value)
        {
            value_into(res, want, r);
        }
        else
        {
            lower_stmt(res);
        }
        L.top = top;
        if (given && returned)
        {
            into(r, 0);
            inst(MIR_RET);
        }
        else if (!returned)
        {
            inst(MIR_JUMP)->imm = end;
        }
        place_label(next);
    }
    if (!handled && !gives_nil)
    {
        error_up(err); // an error no arm took
    }
    if (value && rk > 1)
    {
        copy_slots(r, val, rk); // a value no arm took goes on
    }
    else if (value)
    {
        into(val, r); // a value no arm took goes on
    }
    place_label(end);
    if (handled)
    {
        L.handled_error = err;
    }
    return value ? r : temp();
}

static MirSlot lower_match_as(NodeId id, TypeId want, int returned)
{
    if (NODE(L.u, id)->aux & MATCH_ERRORS)
    {
        MirSlot r = lower_error_match(id, want, returned);
        if (returned) // `return parse(s).(error: 1)` in a function without `, error`: its value, returned
        {
            into(r, 0);
            inst(MIR_RET);
        }
        return r;
    }
    Unit *u = L.u;
    const AstNode *m = NODE(u, id);
    MirSlot subj[16];
    TypeId types[16];
    int ns = 0;
    if (m->a)
    {
        for (NodeId e = m->a; e && ns < 16; e = NEXT(u, e), ns++)
        {
            types[ns] = u->types[e] == T_INT_LIT ? T_I64 : u->types[e]; // (as the checker matched it)
            if (is_multi(types[ns])) // a []u8: its two slots
            {
                subj[ns] = temp_n(slots_of(types[ns]));
                lower_struct_into(e, subj[ns]);
                continue;
            }
            MirSlot v = lower_as(e, types[ns]);
            subj[ns] = temp();
            into(v, subj[ns]);
        }
    }
    else
    {
        SymId fn = L.f->sym;
        MirSlot slot = SYM(fn)->owner != 0;
        for (NodeId p = sema_fn_params(u, fn); p && ns < 16; p = NEXT(u, p))
        {
            TypeId pt = sema_param_type(u, fn, p);
            const AstNode *pn = NODE(u, p);
            const Token *name = TOK(u, pn->tok);
            if (!(pn->flags & AST_F_CONTEXT) && !is_self_token(TSTART(name), (int)name->len))
            {
                types[ns] = pt;
                subj[ns++] = slot;
            }
            slot += param_slots_of(u, p, pt);
        }
    }
    int value = m->a && !returned && want != T_VOID && want != T_NONE;
    uint32_t rk = value ? slots_of(want) : 1;
    MirSlot r = value ? temp_n(rk) : 0;
    uint32_t end = new_label(), top = L.top;
    uint32_t entry[TREE_MAX];
    static TreePlan plan;
    NodeId only = sema_taken_arm(L.f->sym, id); // decided while compiling: that arm, untested
    // a value stage that takes some values only: the others go on as its value (std.md §14)
    int pass = value && (m->aux & MATCH_PASS) && !only;
    uint32_t miss = pass ? new_label() : end;
    int tree = only ? 0 : match_tree(m, ns, types[0], miss, entry, &plan);
    int index = 0;
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm), index++)
    {
        if (only && arm != only)
        {
            continue;
        }
        const AstNode *a = NODE(u, arm);
        int last = !NEXT(u, arm) || only;
        int searched = tree && index > 0; // reached through the search: no test of its own
        uint32_t next = searched ? 0 : last ? miss : new_label(); // (the last arm tests only when values are left)
        int locals = L.nlocals;
        int k = 0;
        if (searched)
        {
            place_label(entry[index]);
        }
        for (NodeId pat = a->a; pat && k < ns && !searched && !only; pat = NEXT(u, pat), k++)
        {
            Pattern pt; // (`_` is no test: sema_arm_pattern says 0)
            NodeId name;
            if (last && (m->aux & MATCH_LAST_FREE))
            {
                continue;
            }
            if (sema_arm_pattern(u, pat, types[k], &pt))
            {
                pattern_test(&pt, types[k], subj[k], next);
            }
            else if ((name = sema_arm_name(u, pat, types[k])))
            {
                miss_unless_equal(subj[k], name, types[k], next);
            }
            else if ((name = sema_arm_cond(u, pat))) // a condition: to the next arm when false
            {
                MirSlot top = L.top;
                MirSlot cond = lower_as(name, T_BOOL); // (its code first, then the branch on it)
                MirInst *j = inst(MIR_JZ);
                j->a = cond;
                j->imm = next;
                L.top = top;
            }
        }
        NodeId res = a->b;
        int kind = NODE(u, res)->kind;
        int statement = kind == AST_BLOCK || kind == AST_RETURN || kind == AST_ASSIGN || kind == AST_FIELD_DECL ||
                        kind == AST_IF || kind == AST_FOR;
        if (!m->a || returned) // on the parameters, or `return if ...`: the result is the return
        {
            if (!statement && L.ret != T_VOID)
            {
                lower_return(res);
            }
            else
            {
                lower_stmt(res);
                if (!L.f->n || L.f->code[L.f->n - 1].op != MIR_RET)
                {
                    inst(MIR_RET);
                }
            }
        }
        else
        {
            if (value)
            {
                value_into(res, want, r);
            }
            else
            {
                lower_stmt(res);
            }
            if (!last)
            {
                inst(MIR_JUMP)->imm = end;
            }
        }
        L.nlocals = locals;
        L.top = top;
        if (!last && !searched)
        {
            place_label(next);
            if (tree) // after the first arm: the search over the others
            {
                tree_emit(plan.seg, 0, plan.n, plan.variant, subj[0]);
            }
        }
    }
    if (pass)
    {
        inst(MIR_JUMP)->imm = end;
        place_label(miss);
        copy_slots(r, subj[0], rk);
    }
    place_label(end);
    if (returned)
    {
        inst(MIR_RET); // (reached by no arm when they take every value)
    }
    return value ? r : temp();
}

static void region_start(void);

static int lower_function(Unit *u, SymId fn, MirFunc *out)
{
    region_start(); // the previous function is done
    const AstNode *n = fn_node(u, fn);

    L.u = u;
    L.f = out;
    L.errors = 0;
    L.top = L.max_top = L.perm = 0;
    L.nheap_all = L.nheap = 0;
    L.nlocals = 0;
    L.ret = sema_fn_ret(u, fn);
    L.has_self = SYM(fn)->owner != 0;
    L.fails = sema_fn_fails(fn);
    L.gives_nil = sema_fn_nil(fn);
    L.two = L.fails || L.gives_nil;
    L.struct_abi = is_multi(L.ret) || is_array(L.ret) || L.two; // (a result with its error: never inlined, for now)
    L.loops = (SYM(fn)->flags & SYM_F_LOOPS) != 0; // it calls itself (the checker saw it)
    L.for_compiler = 0;
    L.tainted = 0;
    L.handled_call = 0;
    L.guard_call = 0;
    L.fork = NULL;
    *out = (MirFunc){.u = u, .sym = fn, .returns = L.ret != T_VOID || L.two,
                     .ret_slots = (L.ret == T_VOID ? 0 : slots_of(L.ret)) + (uint32_t)L.two};
    if (!mir_lowerable(u, fn, 0))
    {
        unsupported(SYM(fn)->tok, "a module-level function that takes `self`");
        return 0;
    }

    if (L.has_self)
    {
        temp(); // slot 0: self
    }
    // Parameters; a pattern has a slot but no name.
    uint32_t miss = 0;
    SymId next_clause = sema_next_clause(u, fn);
    int patterned = 0; // a clause with patterns and no clause after it: its miss returns (nil only)
    for (NodeId p = sema_fn_params(u, fn); p && !next_clause; p = NEXT(u, p))
    {
        Pattern pat;
        patterned |= sema_pattern_of(u, p, SYM(fn)->owner, &pat, 0);
    }
    if (next_clause || patterned)
    {
        miss = new_label();
    }
    // Parameters take consecutive slots (the caller's window puts them there), before the
    // tests need any temporary.
    MirSlot first_param = L.top;
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p))
    {
        TypeId pt = sema_param_type(u, fn, p);
        if (type_kind(pt) == T_FUNC)
        {
            continue; // `f: function(...)`: known while compiling, no slot (its calls name the function)
        }
        uint32_t k = param_slots_of(u, p, pt);
        L.struct_abi |= is_struct(pt); // (a struct argument: never inlined)
        MirSlot slot = temp_n(k);
        uint64_t value;
        if (!sema_pattern(u, p, SYM(fn)->owner, &value, 0))
        {
            push_local_n(token_name(TOK(u, NODE(u, p)->tok)), slot, k);
            L.locals[L.nlocals - 1].ref = is_site_param(u, p, pt) ? LOCAL_SITE : (uint8_t)is_array(pt); // an array parameter: its address
        }
    }
    {
        uint32_t nc; // what it reads of the function around it: parameters after its own
        Capture *caps = sema_captures_all(fn, &nc);
        for (uint32_t i = 0; i < nc; i++)
        {
            uint32_t ck = slots_of(caps[i].type); // a struct: its slots
            push_local_n(caps[i].name, ck > 1 ? temp_n(ck) : temp(), ck);
        }
        free(caps);
        const SymId *given; // a specialization for literals that read their callers' locals: those, too
        uint32_t ng = sema_spec_functions(fn, &given);
        for (uint32_t g = 0; g < ng; g++)
        {
            uint32_t gc;
            Capture *gcaps = sema_captures_all(given[g], &gc);
            for (uint32_t i = 0; i < gc; i++)
            {
                uint32_t ck = slots_of(gcaps[i].type);
                push_local_n(sema_capture_name(given[g], gcaps[i].name), ck > 1 ? temp_n(ck) : temp(), ck);
            }
            free(gcaps);
        }
    }
    uint32_t params_end = L.top;
    out->param_slots = params_end;
    MirSlot next_slot = first_param;
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p))
    {
        MirSlot slot = next_slot;
        if (type_kind(sema_param_type(u, fn, p)) == T_FUNC)
        {
            continue;
        }
        next_slot += param_slots_of(u, p, sema_param_type(u, fn, p));
        Pattern pat;
        if (!sema_pattern_of(u, p, SYM(fn)->owner, &pat, 0))
        {
            continue;
        }
        // The clause's test: an argument its pattern does not take sends the call on.
        pattern_test(&pat, sema_param_type(u, fn, p), slot, miss);
    }

    // A mutable array parameter (`[4]u8 a`) is the function's own copy: its elements are copied
    // in, so writing them changes nothing of the caller's (an immutable one is read in place).
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p))
    {
        TypeId pt = sema_param_type(u, fn, p);
        MirSlot from;
        int ref;
        NameId name = token_name(TOK(u, NODE(u, p)->tok));
        if (!is_array(pt) || !(NODE(u, p)->flags & AST_F_MUT) || !find_local_ref(name, &from, &ref))
        {
            continue;
        }
        uint32_t k = slots_of(pt);
        MirSlot block = temp_n(k);
        MirInst *ld = inst(MIR_LOADN); // one block copy, not a load per element
        ld->d = block;
        ld->a = from;
        ld->imm = k;
        push_local_n(name, block, k);
    }

    if (u->id == 0 && SYM(fn)->owner == 0 && scope_find(u->scope, "main", 4) == fn)
    {
        init_globals();
    }
    if (n->flags & AST_F_ONELINE)
    {
        lower_return(fn_body(u, (NodeId)(n - u->nodes.data)));
    }
    else
    {
        for (NodeId s = NODE(u, fn_body(u, (NodeId)(n - u->nodes.data)))->a; s; s = NEXT(u, s))
        {
            lower_stmt(s);
        }
        if (!out->n || out->code[out->n - 1].op != MIR_RET)
        {
            inst(MIR_RET);
        }
    }
    if (next_clause)
    {
        // The patterns did not match: the same arguments go to the next clause.
        place_label(miss);
        for (MirSlot i = 0; i < params_end; i++)
        {
            MirInst *c = inst(MIR_COPY);
            c->d = SLOT_WIN | i;
            c->a = i;
        }
        inst(MIR_CALL)->imm = next_clause;
        copy_slots(0, SLOT_WIN | 0, out->ret_slots);
        inst(MIR_RET);
    }
    else if (patterned) // no clause takes these values: the call does nothing
    {
        place_label(miss);
        inst(MIR_RET);
    }

    give_heap_at_returns();
    finish_frame(out);
    if (L.errors == 0)
    {
        mir_optimize(out);
    }
    keep_if_small(out); // a small body, kept to be spliced into later callers
    if (L.errors == 0)
    {
        mark_tail_calls(out); // after keeping: a spliced body must return to its caller
    }
    return L.errors == 0;
}

int mir_lower(Unit *u, SymId fn, MirFunc *out)
{
    Span was = span_enter(SPAN_LOWER);
    int r = lower_function(u, fn, out);
    span_leave(was);
    return r;
}

// The frame is complete: constructor values and the window get their places. It holds at
// least the result, which is written over the first slots on return.
static void finish_frame(MirFunc *out)
{
    if (L.max_top < out->ret_slots)
    {
        L.max_top = out->ret_slots;
    }
    out->frame_size = L.max_top + L.perm;
    memset(L.is_local, 0, L.max_top < MAX_TRACKED ? L.max_top : MAX_TRACKED); // for the next
    for (size_t i = 0; i < out->n; i++)
    {
        MirSlot *slots[3] = {&out->code[i].d, &out->code[i].a, &out->code[i].b};
        for (int k = 0; k < 3; k++)
        {
            if (*slots[k] & SLOT_PERM)
            {
                *slots[k] = L.max_top + (*slots[k] & ~SLOT_KIND);
            }
            else if (*slots[k] & SLOT_WIN)
            {
                *slots[k] = out->frame_size + (*slots[k] & ~SLOT_KIND);
            }
        }
    }
}

// ---- compile time ---------------------------------------------------------------------------------

// Lowering inside a lowering: the optimizer of one function asks the compiler to run a callee
// (sema/comptime.c), which may lower it now. The function being optimized keeps its MIR (the
// nested lowerings start after it in the region) and the lowering state comes back after.
static const void *nest_base; // where a nested lowering starts (NULL: not nested)
static Lower saved_L;

int mir_nest_begin(void)
{
    if (nest_base)
    {
        return 0; // one level only
    }
    nest_base = region_end(REGION_MIR);
    saved_L = L;
    L.pool = 1; // its own locals: saved_L's stay where they are
    L.locals = NULL;
    L.locals_cap = 0;
    L.lmap = NULL; // and its own map
    L.lmap_cap = L.lmap_used = 0;
    return 1;
}

// The region may move to a reservation of its own while a nested lowering grows it (what was
// handed out before stays where it is): the nested start is then the new region's end.
static int in_mir_region(const void *p)
{
    const Region *r = &cx.regions[REGION_MIR];
    return (const char *)p >= r->base && (const char *)p <= r->base + r->used;
}

void mir_nest_end(void)
{
    L = saved_L;
    if (in_mir_region(nest_base))
    {
        region_set_end(REGION_MIR, nest_base);
    }
    nest_base = NULL;
}

static void region_start(void)
{
    region_end(REGION_MIR); // reserves it on first use
    if (nest_base && !in_mir_region(nest_base))
    {
        nest_base = region_end(REGION_MIR);
    }
    region_set_end(REGION_MIR, nest_base ? nest_base : cx.regions[REGION_MIR].base);
}

// The slots a call to fn fills: self, then each parameter (a struct takes several). From the
// signature alone, so the optimizer can ask without lowering fn.
uint32_t mir_param_slots(SymId fn)
{
    Unit *u = &cx.units[SYM(fn)->unit];
    uint32_t k = SYM(fn)->owner != 0;
    uint32_t ncap; // a literal's captures, after its parameters
    Capture *caps = sema_captures_all(fn, &ncap);
    for (uint32_t i = 0; i < ncap; i++)
    {
        k += slots_of(caps[i].type);
    }
    free(caps);
    const SymId *given;
    uint32_t ng = sema_spec_functions(fn, &given);
    for (uint32_t g = 0; g < ng; g++)
    {
        uint32_t gc;
        Capture *gcaps = sema_captures_all(given[g], &gc);
        for (uint32_t i = 0; i < gc; i++)
        {
            k += slots_of(gcaps[i].type);
        }
        free(gcaps);
    }
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p))
    {
        TypeId pt = sema_param_type(u, fn, p);
        k += type_kind(pt) == T_FUNC ? 0 : param_slots_of(u, p, pt); // a function given while compiling: no slot; an array: its address
    }
    return k;
}

// A fresh compilation in the same process (--repeat; the compiler lowers while checking now):
// nothing kept from the last one.
void mir_reset(void)
{
    inlinable = NULL;
    inlinable_cap = 0;
    global_of = NULL;
    global_cap = 0;
    gconst = NULL;
    gconst_cap = 0;
    nglobals = 0;
    nsink_helpers = 0;
    nest_base = NULL;
    nheld = 0;
    ndescs = 0;
    desc_init = desc_start = 0;
    desc_written = start_written = 0;
}

// A module-level initializer as a function of no parameters that returns it (in slot 0), for the
// compiler to run (sema/comptime.c). The function `fn` it is lowered for names it in --mir.
static int lower_expr_alone(Unit *u, NodeId expr, TypeId type, SymId fn, MirFunc *out)
{
    region_start();
    L.u = u;
    L.f = out;
    L.errors = 0;
    L.top = L.max_top = L.perm = 0;
    L.nlocals = 0;
    L.ret = type;
    L.has_self = 0;
    L.struct_abi = 1; // never kept for inlining
    L.loops = 0;
    L.for_compiler = 1;
    L.fails = 0; // (an error with nowhere to go stops the compiler: error_up)
    L.handled_call = L.guard_call = 0;
    L.fork = NULL;
    *out = (MirFunc){.u = u, .sym = fn, .returns = 1, .ret_slots = slots_of(type), .label = "(compile time)"};
    if (type == T_VOID) // a statement (`assert(...)`, a call): run for what it checks
    {
        out->ret_slots = 0;
        out->returns = 0;
        lower_expr(expr);
        inst(MIR_RET);
        finish_frame(out);
        return L.errors == 0;
    }
    L.top = out->ret_slots; // from slot 0: the result
    if (is_multi(type))
    {
        lower_struct_into(expr, 0);
    }
    else
    {
        into(lower_as(expr, type), 0);
    }
    inst(MIR_RET);
    finish_frame(out);
    return L.errors == 0;
}

int mir_lower_expr(Unit *u, NodeId expr, TypeId type, SymId fn, MirFunc *out)
{
    Span was = span_enter(SPAN_LOWER);
    int r = lower_expr_alone(u, expr, type, fn, out);
    span_leave(was);
    return r;
}

// ---- --mir ----------------------------------------------------------------------------------------

void mir_print(const MirFunc *f, FILE *out)
{
    static const char *const ops[MIR__COUNT] = {
        "const", "copy", "addr", "zero", "load", "store", "bin", "bini", "neg",
        "not",   "norm", "label", "jz",  "jnz",  "call",  "ret", "str",  "write", "gload", "gstore",
        "trap",  "jump", "gaddr", "desc", "move", "loadn",
    };
    static const char *const bins[MB__COUNT] = {"add", "sub", "mul", "div", "eq",
                                                "ne",  "lt",  "le",  "gt",  "ge"};
    static const char *const vars[MV__COUNT] = {"u8", "u16", "u32", "u64",
                                                "i8", "i16", "i32", "i64"};
    static const char *const writes[] = {"str", "int", "uint", "bool", "space", "nl", "byte"};
    int len;
    const char *name = f->label ? f->label : symbol_name(f->sym, &len);
    if (f->label)
    {
        len = (int)strlen(f->label);
    }
    fprintf(out, "fn %.*s  frame %u\n", len, name, f->frame_size);
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        switch (in->op)
        {
        case MIR_BIN:
            fprintf(out, "    s%u = %s.%s s%u, s%u\n", in->d, bins[in->sub], vars[in->var], in->a, in->b);
            break;
        case MIR_BINI:
            fprintf(out, "    s%u = %s.%s s%u, %llu\n", in->d, bins[in->sub], vars[in->var], in->a,
                    (unsigned long long)in->imm);
            break;
        case MIR_LABEL:
            fprintf(out, "  L%llu:\n", (unsigned long long)in->imm);
            break;
        case MIR_WRITE:
            fprintf(out, "    write.%s s%u\n", writes[in->sub], in->a);
            break;
        case MIR_CALL:
        {
            if (in->sub == MIR_CALL_SYS)
            {
                fprintf(out, "    syscall\n");
                break;
            }
            int l;
            const char *callee = symbol_name((SymId)in->imm, &l);
            if (in->sub == MIR_CALL_TAIL)
            {
                fprintf(out, "    tail %.*s (%u slots)\n", l, callee, in->b);
                break;
            }
            fprintf(out, "    call %.*s\n", l, callee);
            break;
        }
        default:
            fprintf(out, "    %s d=s%u a=s%u b=s%u imm=%llu%s%s\n", ops[in->op], in->d, in->a, in->b,
                    (unsigned long long)in->imm,
                    in->op == MIR_NEG || in->op == MIR_NORM || in->op == MIR_LOAD || in->op == MIR_STORE
                        ? " ."
                        : "",
                    in->op == MIR_NEG || in->op == MIR_NORM || in->op == MIR_LOAD || in->op == MIR_STORE
                        ? vars[in->var]
                        : "");
            break;
        }
    }
}
