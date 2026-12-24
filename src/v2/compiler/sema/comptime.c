// sema/comptime.c (v2): the compiler runs code (docs/comptime.md, step 1).
//
// A module-level initializer is a compile-time position: `limit: u64 = fact(10)` is computed
// while compiling, and every backend then sees the number, as if it were written there. The
// engine is an interpreter over the MIR, the same instructions the machine-code backends
// generate from, with the same arithmetic (mir_compute: the wrap of every backend). So a function
// gives the same result in the compiler as in the program.
//
// Compile time is a machine without capabilities: output, a device register, a mutable module
// variable, a trap (a division by zero) stop the evaluation with an error that says which
// function did it. Budgets in build.modal bound it: `comptime_steps` instructions (1,000,000 by
// default) and `comptime_depth` nested calls (1,000).
//
// A function the evaluation calls is checked again, quietly (it is checked and reported in its
// own turn), and lowered on the spot (sema_lower_for_comptime); its MIR is kept for the rest of
// the compilation, so a function runs as many times as needed for the price of one lowering.
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/sema/types.h"
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

typedef struct
{
    MirInst *code;
    size_t n;
    MirString *strings;
    uint32_t nstrings;
    uint32_t frame_size;
    uint32_t uses;   // slots it touches, its call windows included
    uint32_t params; // the slots its caller writes (its parameters, self included)
    uint32_t ret_slots;
    uint32_t *label; // instruction index of each label
    uint8_t state;   // 0 not lowered, 1 lowered, 2 cannot be lowered
    const char *why; // what could not be lowered
} CtFunc;

// The functions the compiler has lowered to run, by symbol: few, so a small open-addressing map
// (a table per symbol would be 64 B for each of a big program's 54,000 functions).
static SymId *fn_keys;
static CtFunc **fn_vals;
static size_t fn_cap, fn_count;
static uint64_t *values; // per symbol: its computed value
static uint8_t *known;   // 1: a number in values; 2: a string or struct in aggregates
static ComptimeAggregate **aggregates;
static size_t values_cap;
static CtFunc *capture_into; // where comptime_capture copies the function it is handed
static SymId capture_sym;    // which one (a function literal inside it is checked first)

static struct Folds *folds;
static uint64_t fold_steps; // spent by the optimizer's folds in this compilation
static uint32_t fold_count; // calls replaced by their result

uint32_t comptime_folded(void)
{
    return fold_count;
}

static void vms_reset(void);
static int nct_descs;
static uint32_t *ct_desc_hash; // 1 + an index in ct_descs; 0: empty. A power of two, half full at most
static uint32_t ct_desc_hash_cap;
static uint8_t *fold_notes;
static size_t fold_notes_cap;

// For the cache's products (F1): per unit, its module level computed (comptime_unit_hash); the
// functions lowered to run while a value's product records; its final output in the VM journal.
static uint8_t *unit_done;
static uint64_t *unit_hash; // comptime_unit_hash of each done file; 0: not asked yet
static size_t unit_done_cap;
static SymId *lowered;
static uint32_t nlowered, lowered_cap;
static int watching;
static size_t value_output;
static uint32_t units_done;

// A new compilation (modules_link): what the arena held is gone with it.
void comptime_reset(void)
{
    mir_reset();
    vms_reset();
    nct_descs = 0;
    if (ct_desc_hash)
    {
        memset(ct_desc_hash, 0, ct_desc_hash_cap * sizeof(uint32_t));
    }
    fold_notes = NULL;
    fold_notes_cap = 0;
    if (unit_done)
    {
        memset(unit_done, 0, unit_done_cap);
    }
    units_done = 0;
    nlowered = 0;
    watching = 0;
    folds = NULL;
    fold_steps = 0;
    fold_count = 0;
    fn_keys = NULL;
    fn_vals = NULL;
    fn_cap = fn_count = 0;
    values = NULL;
    known = NULL;
    aggregates = NULL;
    values_cap = 0;
    capture_into = NULL;
}

static CtFunc *ct_func(SymId fn)
{
    if (2 * (fn_count + 1) > fn_cap)
    {
        size_t cap = fn_cap ? fn_cap * 2 : 64;
        SymId *keys = (SymId *)arena_alloc(cap * sizeof(SymId));
        CtFunc **vals = (CtFunc **)arena_alloc(cap * sizeof(CtFunc *));
        memset(keys, 0, cap * sizeof(SymId));
        for (size_t i = 0; i < fn_cap; i++)
        {
            if (fn_keys[i])
            {
                size_t j = fn_keys[i] * 2654435761u & (cap - 1);
                while (keys[j])
                {
                    j = (j + 1) & (cap - 1);
                }
                keys[j] = fn_keys[i];
                vals[j] = fn_vals[i];
            }
        }
        fn_keys = keys;
        fn_vals = vals;
        fn_cap = cap;
    }
    size_t j = fn * 2654435761u & (fn_cap - 1);
    while (fn_keys[j] && fn_keys[j] != fn)
    {
        j = (j + 1) & (fn_cap - 1);
    }
    if (!fn_keys[j])
    {
        fn_keys[j] = fn;
        fn_vals[j] = (CtFunc *)arena_alloc(sizeof(CtFunc));
        memset(fn_vals[j], 0, sizeof(CtFunc));
        fn_count++;
    }
    return fn_vals[j];
}

// The tables of computed values, per symbol: made when the first value is stored.
static void fit(void)
{
    size_t cap = cx.syms.cap;
    if (values_cap < cap)
    {
        uint64_t *v = (uint64_t *)arena_alloc(cap * sizeof(uint64_t));
        uint8_t *k = (uint8_t *)arena_alloc(cap);
        ComptimeAggregate **a = (ComptimeAggregate **)arena_alloc(cap * sizeof(*a));
        memset(k, 0, cap);
        memset(a, 0, cap * sizeof(*a));
        if (values_cap)
        {
            memcpy(v, values, values_cap * sizeof(uint64_t));
            memcpy(k, known, values_cap);
            memcpy(a, aggregates, values_cap * sizeof(*a));
        }
        values = v;
        known = k;
        aggregates = a;
        values_cap = cap;
    }
}

// An error's number: std's panics (std/panic.modal) have fixed ones, PANIC_* (the code the
// backends give each guard carries them); every other error its symbol's, past them.
static uint64_t error_number(const Unit *u, uint32_t name_tok, SymId s)
{
    size_t pl = strlen(u->path);
    if (pl >= 15 && strcmp(u->path + pl - 15, "std/panic.modal") == 0)
    {
        static const char *const names[] = {"division", "index", "assert", "anytype", "unhandled", "raised", "stack"};
        const Token *t = TOK(u, name_tok);
        for (int i = 0; i < 7; i++)
        {
            if (t->len == strlen(names[i]) && memcmp(TSTART(t), names[i], t->len) == 0)
            {
                return (uint64_t)(PANIC_DIVISION + i);
            }
        }
    }
    return (uint64_t)s + ERROR_FIRST;
}

static int comptime_value(SymId s, uint64_t *out);
static void comptime_unit_values(Unit *u);

// A product (F2) logs each value it reads: a constant's value, and an error's number (its symbol's,
// which another file's new declaration can move).
int sema_comptime_value(SymId s, uint64_t *out)
{
    int known = comptime_value(s, out);
    if (product_recording())
    {
        product_log(PL_VALUE, s, (uint64_t)known, known ? *out : 0);
    }
    return known;
}

static int comptime_value(SymId s, uint64_t *out)
{
    if ((s >= values_cap || known[s] != 1) && s && SYM(s)->kind == SYM_CONST && !SYM(s)->owner)
    {
        // `bad_input: error` of a file not computed yet (an import): its number needs nothing else
        Unit *home = &cx.units[SYM(s)->unit];
        const AstNode *d = NODE(home, SYM(s)->decl);
        if (d->kind == AST_FIELD_DECL && !d->b && !(d->flags & (AST_F_MUT | AST_F_PLACED)) &&
            sema_value_type(home, s) == T_ERROR)
        {
            *out = error_number(home, d->tok, s);
            return 1;
        }
    }
    if (s >= values_cap || known[s] != 1)
    {
        return 0;
    }
    *out = values[s];
    return 1;
}

uint64_t sema_comptime_aggregate_hash(SymId s)
{
    const ComptimeAggregate *a = s < values_cap && known[s] == 2 ? aggregates[s] : NULL;
    if (!a)
    {
        return 0;
    }
    uint64_t h = hash_bytes(a->slots, a->n * sizeof(uint64_t), a->n + 1);
    for (uint32_t j = 0; j < a->n; j++)
    {
        h = a->str && a->str[j] ? hash_bytes(a->str[j], a->len[j], h ^ j) : h;
    }
    return h;
}

const ComptimeAggregate *sema_comptime_aggregate(SymId s)
{
    if (product_recording())
    {
        product_log(PL_AGGREGATE, s, sema_comptime_aggregate_hash(s), 0);
    }
    return s < values_cap && known[s] == 2 ? aggregates[s] : NULL;
}

// Can a value of type t leave the compiler for the program? Numbers, bools, strings, and
// structs of these can: their bytes are the same in both. A reference cannot (it would point
// into the compiler), nor can a device's registers. The slot holding a string's address is
// marked (its length is the next one's number).
static const char *portable(TypeId t, uint32_t off, uint8_t *is_str, uint32_t k)
{
    if (type_is_int(t) || t == T_BOOL || t == T_ERROR)
    {
        return NULL;
    }
    if (t == T_STR)
    {
        if (target_get()->ptr_size != 8 || off % 8 || off / 8 + 1 >= k)
        {
            return "a string on a target whose pointers are not 8 bytes";
        }
        is_str[off / 8] = 1;
        return NULL;
    }
    if (type_kind(t) == T_STRUCT)
    {
        SymId st = type_ref(t);
        if (sema_is_register_block(st))
        {
            return "a block of device registers";
        }
        Unit *home = &cx.units[SYM(st)->unit];
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind != AST_FIELD_DECL || layout_member_gone(st, m))
            {
                continue;
            }
            const char *why = portable(sema_type_of(home, NODE(home, m)->a, st),
                                       off + layout_member_offset(st, m), is_str, k);
            if (why)
            {
                return why;
            }
        }
        return NULL;
    }
    if (type_kind(t) == T_PTR)
    {
        return "a reference (it would point into the compiler)";
    }
    return "a value of this type";
}

// The function lives in REGION_MIR until the next one is lowered: a copy in the arena is kept.
static void keep(CtFunc *to, const MirFunc *f)
{
    to->n = f->n;
    to->code = (MirInst *)arena_alloc(f->n * sizeof(MirInst) + sizeof(MirInst));
    memcpy(to->code, f->code, f->n * sizeof(MirInst));
    to->nstrings = (uint32_t)f->nstrings;
    to->strings = (MirString *)arena_alloc(f->nstrings * sizeof(MirString) + sizeof(MirString));
    for (size_t i = 0; i < f->nstrings; i++)
    {
        uint8_t *b = (uint8_t *)arena_alloc(f->strings[i].len + 8);
        memcpy(b, f->strings[i].bytes, f->strings[i].len);
        to->strings[i] = (MirString){b, f->strings[i].len, f->strings[i].panic};
    }
    to->frame_size = f->frame_size;
    to->params = f->param_slots;
    to->ret_slots = f->ret_slots;
    uint32_t uses = f->frame_size > f->ret_slots ? f->frame_size : f->ret_slots;
    to->label = (uint32_t *)arena_alloc((f->nlabels + 1) * sizeof(uint32_t));
    for (size_t k = 0; k < f->n; k++)
    {
        const MirInst *in = &f->code[k];
        uint32_t top = in->d > in->a ? in->d : in->a;
        top = in->b > top ? in->b : top;
        if (in->op == MIR_ZERO || in->op == MIR_ADDR)
        {
            top = in->a + (uint32_t)in->imm > top ? in->a + (uint32_t)in->imm - 1 : top;
        }
        if (in->op == MIR_MOVE)
        {
            uint32_t hi = (in->d > in->a ? in->d : in->a) + (uint32_t)in->imm - 1;
            top = hi > top ? hi : top;
        }
        if (in->op == MIR_LOADN)
        {
            uint32_t hi = in->d + (uint32_t)in->imm - 1;
            top = hi > top ? hi : top;
        }
        uses = top + 1 > uses ? top + 1 : uses;
        if (in->op == MIR_LABEL && in->imm < f->nlabels)
        {
            to->label[in->imm] = (uint32_t)k;
        }
    }
    to->uses = uses;
    to->state = 1;
}

void comptime_capture(Unit *u, SymId fn)
{
    MirFunc f;
    if (!capture_into || fn != capture_sym)
    {
        return; // a function literal inside it: not run here
    }
    CtFunc *to = capture_into;
    capture_into = NULL;
    mir_vm_form(1); // the compiler's copy keeps its loads of a variable nobody writes: run-time only to read
    int lowered = mir_lower(u, fn, &f);
    mir_vm_form(0);
    if (lowered)
    {
        keep(to, &f);
    }
    else
    {
        to->state = 2;
        to->why = f.fail_what ? f.fail_what : "something that cannot be generated";
    }
}

static void fold_note(SymId fn, uint8_t bit);
static int evaluating; // running a value the program asks for while compiling (not a fold) // running a value the program asks for while compiling (not a fold)

static const CtFunc *function(SymId fn)
{
    audit_comptime(fn);
    if (evaluating)
    {
        fold_note(fn, FOLD_NOTE_VALUE); // for --sig: it computed a value while compiling
    }
    CtFunc *f = ct_func(fn); // (its address stays: each is allocated on its own)
    if (f->state == 0)
    {
        f->state = 2;
        f->why = "a body with an error";
        capture_into = f;
        capture_sym = fn;
        if (!sema_lower_for_comptime(fn))
        {
            f->state = 2;
        }
        capture_into = NULL;
        if (watching && f->state == 1) // lowered for the value being recorded: its kept body goes too
        {
            if (nlowered == lowered_cap)
            {
                lowered_cap = lowered_cap ? lowered_cap * 2 : 16;
                lowered = (SymId *)realloc(lowered, lowered_cap * sizeof(SymId));
            }
            lowered[nlowered++] = fn;
        }
    }
    return f;
}

// ---- the interpreter ---------------------------------------------------------------------------

typedef struct
{
    uint64_t *stack;
    size_t cap;
    uint64_t steps, max_steps;
    uint32_t max_depth;
    uint8_t overflow; // stopped for want of value stack: run again with more
    uint8_t trapped;  // stopped by a trap: its text is in trap_text
    struct CtFrame *frames; // the interpreter's own call stack (no C recursion per Modal call)
    uint32_t frames_cap;
    uint64_t *fork; // the block of the fork whose branch runs (MIR_TRAP_OPEN)
    char trap_text[400];
    int trap_len;
    char why[512];    // the reason it stopped
    struct
    {
        const uint8_t *at;
        size_t n;
        const void *from; // the literal it was made from: made once, read only
    } blocks[64]; // strings made at compile time (their address is a value)
    int nblocks;
    const uint8_t **kept; // the messages its forks keep (`fork_message := "all"`)
    uint32_t nkept, kept_cap;
} Vm;

static int stop(Vm *vm, SymId fn, const char *what)
{
    int len = 0;
    const char *name = fn ? symbol_name(fn, &len) : "";
    if (!vm->why[0])
    {
        if (fn)
        {
            snprintf(vm->why, sizeof(vm->why), "'%.*s' %s", len, name, what);
        }
        else
        {
            snprintf(vm->why, sizeof(vm->why), "%s", what);
        }
    }
    return 0;
}

// stop() with a formatted reason. Its buffer lives here, not in run(): run recurses once per
// Modal call (comptime_depth deep), so its frame must stay small.
static __attribute__((noinline, format(printf, 3, 4))) int stopf(Vm *vm, SymId fn, const char *fmt, ...)
{
    char what[480];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof(what), fmt, ap);
    va_end(ap);
    return stop(vm, fn, what);
}

// Descriptors (std's type, then its member table) in the compiler's memory, made once per type
// with real addresses: the interpreter's MIR_DESC. Each evaluation that reaches one may read them.
// No limit on how many (study §4.2: a fixed 256 stopped a DSL over 255 structs): the table grows,
// and a hash of TypeId finds an entry without walking it. Each entry's words are in the arena, so
// the addresses the evaluations hold stay put while the table moves.
typedef struct
{
    TypeId t;
    uint64_t *at;
    uint32_t words;
} CtDesc;
static CtDesc *ct_descs;
static int ct_descs_cap;

static uint32_t *ct_desc_slot(TypeId t)
{
    uint32_t mask = ct_desc_hash_cap - 1, h = (uint32_t)(t * 2654435761u) & mask;
    while (ct_desc_hash[h] && ct_descs[ct_desc_hash[h] - 1].t != t)
    {
        h = (h + 1) & mask;
    }
    return &ct_desc_hash[h];
}

static void ct_desc_grow(void)
{
    if (nct_descs == ct_descs_cap)
    {
        ct_descs_cap = ct_descs_cap ? ct_descs_cap * 2 : 64;
        ct_descs = (CtDesc *)realloc(ct_descs, (size_t)ct_descs_cap * sizeof(CtDesc));
    }
    if ((uint32_t)(nct_descs + 1) * 2 > ct_desc_hash_cap)
    {
        uint32_t cap = ct_desc_hash_cap ? ct_desc_hash_cap * 2 : 128;
        free(ct_desc_hash);
        ct_desc_hash = (uint32_t *)calloc(cap, sizeof(uint32_t));
        ct_desc_hash_cap = cap;
        for (int i = 0; i < nct_descs; i++)
        {
            *ct_desc_slot(ct_descs[i].t) = (uint32_t)i + 1;
        }
    }
    if (!ct_descs || !ct_desc_hash)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
}

static int ct_desc_index(TypeId t)
{
    if (ct_desc_hash_cap && *ct_desc_slot(t))
    {
        return (int)*ct_desc_slot(t) - 1;
    }
    ct_desc_grow();
    uint64_t d[4];
    sema_type_desc(t, d);
    int me = nct_descs++;
    uint32_t words = 5 + 2 * (uint32_t)d[3];
    uint64_t *w = (uint64_t *)arena_alloc(words * 8);
    memset(w, 0, words * 8);
    ct_descs[me].t = t;
    *ct_desc_slot(t) = (uint32_t)me + 1;
    ct_descs[me].at = w;
    ct_descs[me].words = words;
    memcpy(w, d, 4 * 8);
    w[4] = d[3] ? (uint64_t)(uintptr_t)(w + 5) : 0;
    if (type_kind(t) == T_STRUCT)
    {
        SymId st = type_ref(t);
        Unit *home = &cx.units[SYM(st)->unit];
        uint32_t k = 0;
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind != AST_FIELD_DECL)
            {
                continue;
            }
            int of = ct_desc_index(sema_type_of(home, NODE(home, m)->a, st));
            w[5 + 2 * k] = layout_member_offset(st, m);
            w[6 + 2 * k] = of >= 0 ? (uint64_t)(uintptr_t)ct_descs[of].at : 0;
            k++;
        }
    }
    return me;
}

// Is [p, p + n) memory the evaluation owns (its value stack, a string it made, a descriptor)?
static int reachable(const Vm *vm, uint64_t p, uint64_t n)
{
    uint64_t lo = (uint64_t)(uintptr_t)vm->stack, hi = lo + vm->cap * 8;
    if (p >= lo && p + n <= hi && p + n >= p)
    {
        return 1;
    }
    for (int i = 0; i < vm->nblocks; i++)
    {
        uint64_t b = (uint64_t)(uintptr_t)vm->blocks[i].at;
        if (p >= b && p + n <= b + vm->blocks[i].n + 8)
        {
            return 1;
        }
    }
    for (int i = 0; i < nct_descs; i++) // (read only: a store there is refused by the checker's types)
    {
        uint64_t b = (uint64_t)(uintptr_t)ct_descs[i].at;
        if (p >= b && p + n <= b + ct_descs[i].words * 8ull)
        {
            return 1;
        }
    }
    return 0;
}

// The text of a trap, or of a part of one, whose address is `at`; NULL: the evaluation has none
// there. *n: its length; *top: the top byte of its length word (a panic's number, or FORK_MADE).
static const uint8_t *trap_bytes(const Vm *vm, uint64_t at, uint64_t *n, uint32_t *top)
{
    uint64_t word;
    int known = 0;
    for (uint32_t i = 0; i < vm->nkept && !known; i++)
    {
        known = (uint64_t)(uintptr_t)vm->kept[i] == at;
    }
    if (!known && !reachable(vm, at, 8))
    {
        return NULL;
    }
    memcpy(&word, (const void *)(uintptr_t)at, 8);
    *top = (uint32_t)(word >> 56);
    *n = word & (FORK_OWNED - 1);
    return known || reachable(vm, at + 8, *n) ? (const uint8_t *)(uintptr_t)(at + 8) : NULL;
}

// Puts a message, or a part of one, in the block of a fork: the first failure only, as build.modal's
// `fork_message` says (mir.h, MIR_TRAP_OPEN; the program does the same: stencils.c, rt_fork_hold).
static void fork_hold(Vm *vm, uint64_t *fork, uint64_t at, const uint8_t *bytes, uint64_t n, uint32_t panic)
{
    uint64_t keep = build_fork_message();
    if (fork[0])
    {
        return;
    }
    if (!keep)
    {
        if (panic == 0 || panic == FORK_MADE >> 56)
        {
            if (!fork[3] && !fork[4])
            {
                if (panic)
                {
                    memcpy(&fork[4], bytes - 16, 8); // the word before its length word
                }
                else
                {
                    fork[3] = at;
                }
            }
            return;
        }
        fork[4] = fork[4] ? fork[4] : at;
    }
    else if (keep == FORK_MESSAGE_ALL)
    {
        uint64_t len = 0;
        uint32_t none;
        const uint8_t *have = fork[3] ? trap_bytes(vm, fork[3], &len, &none) : NULL;
        uint64_t word = (len + n) | FORK_OWNED | (uint64_t)panic << 56;
        uint8_t *more = (uint8_t *)arena_alloc(8 + len + n);
        memcpy(more, &word, 8);
        if (have)
        {
            memcpy(more + 8, have, (size_t)len);
        }
        memcpy(more + 8 + len, bytes, (size_t)n);
        if (vm->nkept == vm->kept_cap)
        {
            uint32_t cap = vm->kept_cap ? 2 * vm->kept_cap : 16;
            const uint8_t **list = (const uint8_t **)arena_alloc(cap * sizeof(*list));
            for (uint32_t i = 0; i < vm->nkept; i++)
            {
                list[i] = vm->kept[i];
            }
            vm->kept = list;
            vm->kept_cap = cap;
        }
        vm->kept[vm->nkept++] = more;
        fork[3] = (uint64_t)(uintptr_t)more;
    }
    else
    {
        uint64_t len = fork[3] & ((1ull << FORK_CAP) - 1);
        n = n > keep - len ? keep - len : n;
        memmove((uint8_t *)(fork + 4) + len, bytes, (size_t)n);
        fork[3] = (len + n) | (panic ? (uint64_t)panic << 56 : keep << FORK_CAP);
    }
    fork[0] = panic != 0;
}

// The text of a trap, or of a part of one, at `at`: to the message the evaluation ends with, or to
// the block of the fork that keeps it. `panic`: its number; 0 and not a part: the text has it, and
// it is given back.
static void trap_gather(Vm *vm, uint64_t at, uint64_t *fork, uint32_t *panic)
{
    uint64_t n;
    uint32_t top;
    const uint8_t *bytes = trap_bytes(vm, at, &n, &top);
    if (!bytes)
    {
        return;
    }
    *panic = *panic || top == FORK_MADE >> 56 ? *panic : top;
    if (fork)
    {
        fork_hold(vm, fork, at, bytes, n, top == FORK_MADE >> 56 ? top : *panic);
        return;
    }
    int room = (int)sizeof(vm->trap_text) - 1 - vm->trap_len;
    int take = n < (uint64_t)room ? (int)n : room;
    memcpy(vm->trap_text + vm->trap_len, bytes, (size_t)take);
    vm->trap_len += take;
}

// A caller waiting for its callee: the interpreter keeps these itself, so a Modal call is not a
// C call and comptime_depth is not bounded by the compiler's own stack.
struct CtFrame
{
    SymId sym;
    const CtFunc *f;
    size_t fp, k; // its frame, and the call it is at
    uint8_t guard; // the call is a boundary (MIR_CALL_GUARD): its var, + 1 (0: an ordinary call)
    uint64_t *fork; // a call in a branch of a fork (MIR_CALL_FORK): the fork's block
};

// What an evaluation prints is kept in a journal until its attempt is the last one: when the
// value stack must grow, evaluate_value runs the expression again from the start, and the text
// the abandoned attempt wrote is dropped, not printed twice (study §4.2). The outermost
// evaluation publishes the journal when it ends, with its value or with its error.
char *volatile ct_journal; // (read by main.c's signal handler: a write is in it before the length counts it)
volatile size_t ct_journal_len;
static size_t ct_journal_cap;
static int ct_journal_depth; // evaluations under way (one may start while another runs)

static void ct_out(const void *bytes, size_t n)
{
    if (!ct_journal_depth)
    {
        fwrite(bytes, 1, n, COMPILE_OUT);
        return;
    }
    if (ct_journal_len + n > ct_journal_cap)
    {
        size_t cap = ct_journal_cap ? ct_journal_cap : 256;
        while (cap < ct_journal_len + n)
        {
            cap *= 2;
        }
        ct_journal = (char *)realloc(ct_journal, cap);
        if (!ct_journal)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        ct_journal_cap = cap;
    }
    memcpy(ct_journal + ct_journal_len, bytes, n);
    ct_journal_len += n;
}

// One write of the program, made by the compiler (its stdout), in the program's format: the same
// text the program would print. Returns 0 for a string it does not hold.
static int ct_write(const Vm *vm, uint8_t sub, uint64_t v)
{
    char num[24];
    int n;
    switch (sub)
    {
    case MW_STR:
    {
        for (int b = 0; b < vm->nblocks; b++)
        {
            if ((uint64_t)(uintptr_t)vm->blocks[b].at == v)
            {
                ct_out(vm->blocks[b].at + 8, vm->blocks[b].n);
                return 1;
            }
        }
        return 0;
    }
    case MW_BOOL:
        ct_out(v ? "true" : "false", v ? 4 : 5);
        return 1;
    case MW_UINT:
        n = snprintf(num, sizeof(num), "%llu", (unsigned long long)v);
        break;
    case MW_INT:
        n = snprintf(num, sizeof(num), "%lld", (long long)v);
        break;
    case MW_BYTE:
    {
        uint8_t byte = (uint8_t)v;
        ct_out(&byte, 1);
        return 1;
    }
    default:
        return 0;
    }
    ct_out(num, (size_t)n);
    return 1;
}

// A budget ran out: where the work was, the function running and the calls under way to it,
// innermost first, a run of calls of one function told once with its count (study E4).
static __attribute__((noinline)) int stop_budget(Vm *vm, SymId sym, uint32_t depth, int steps)
{
    char where[400];
    size_t n = 0;
    int len;
    const char *name = symbol_name(sym, &len);
    n += (size_t)snprintf(where + n, sizeof(where) - n, ": it was in '%.*s'", len, name);
    NameId last = cx.sym_names[sym]; // (a function's clauses are symbols of one name)
    for (uint32_t d = depth; d > 0 && n < sizeof(where) - 80;)
    {
        SymId caller = vm->frames[d - 1].sym;
        uint32_t times = 0;
        while (d > 0 && vm->frames[d - 1].sym && cx.sym_names[vm->frames[d - 1].sym] == cx.sym_names[caller])
        {
            times++;
            d--;
        }
        if (!times) // the evaluation itself, below every call
        {
            d--;
            continue;
        }
        name = symbol_name(caller, &len);
        if (cx.sym_names[caller] == last)
        {
            n += (size_t)snprintf(where + n, sizeof(where) - n, ", which called itself %u time%s in a row", times,
                                  times == 1 ? "" : "s");
        }
        else
        {
            n += (size_t)snprintf(where + n, sizeof(where) - n, ", called by '%.*s'", len, name);
            if (times > 1)
            {
                n += (size_t)snprintf(where + n, sizeof(where) - n, " (itself %u times in a row)", times - 1);
            }
        }
        last = cx.sym_names[caller];
    }
    if (!steps)
    {
        return stopf(vm, 0, "calls nest deeper than comptime_depth = %u (build.modal) allows%s", vm->max_depth,
                     where);
    }
    return stopf(vm, 0, "takes more steps than comptime_steps = %llu (build.modal) allows%s",
                 (unsigned long long)vm->max_steps, where);
}

static int run(Vm *vm, SymId sym, const CtFunc *f, size_t fp)
{
    uint32_t depth = 0;
    if (fp + f->uses + 1 > vm->cap)
    {
        vm->overflow = 1;
        return stop(vm, 0, "uses more value stack than the compiler gives it");
    }
    uint64_t *s = vm->stack + fp;
    for (size_t k = 0;; k++)
    {
        if (k >= f->n)
        {
            return stop(vm, sym, "ends without returning");
        }
        const MirInst *in = &f->code[k];
        if (++vm->steps > vm->max_steps)
        {
            return stop_budget(vm, sym, depth, 1);
        }
        uint64_t r;
        switch (in->op)
        {
        case MIR_CONST:
            s[in->d] = in->imm;
            break;
        case MIR_COPY:
            s[in->d] = s[in->a];
            break;
        case MIR_ADDR:
            s[in->d] = (uint64_t)(uintptr_t)&s[in->a];
            break;
        case MIR_ZERO:
            memset(&s[in->a], 0, in->imm * 8);
            break;
        case MIR_MOVE:
            memmove(&s[in->d], &s[in->a], in->imm * 8);
            break;
        case MIR_LOADN:
            memmove(&s[in->d], (const void *)(uintptr_t)s[in->a], in->imm * 8);
            break;
        case MIR_LOAD:
        case MIR_STORE:
        {
            uint64_t size = 1ull << (in->var & 3), at = s[in->a] + in->imm;
            if (in->sub == MIR_MEM_DEVICE)
            {
                return stop(vm, sym, "uses a device register (it runs only in the program)");
            }
            if (!reachable(vm, at, size))
            {
                return stop(vm, sym, "reads or writes memory the compiler does not have");
            }
            void *p = (void *)(uintptr_t)at;
            if (in->op == MIR_LOAD)
            {
                uint64_t raw = 0;
                memcpy(&raw, p, size); // little-endian on every target, and in the compiler
                s[in->d] = mir_normalize(raw, in->var);
            }
            else
            {
                memcpy(p, &s[in->b], size);
            }
            break;
        }
        case MIR_BIN:
        case MIR_BINI:
        {
            uint64_t a = s[in->a], b = in->op == MIR_BINI ? in->imm : s[in->b];
            if (in->sub == MB_DIV)
            {
                uint64_t nb = mir_normalize(b, in->var);
                if (nb == 0)
                {
                    return stop(vm, sym, "divides by zero");
                }
                if (in->var >= MV_I8 && (int64_t)nb == -1)
                {
                    s[in->d] = mir_normalize(0 - a, in->var); // the smallest value wraps, as in the program
                    break;
                }
            }
            if (!mir_compute(in->sub, in->var, a, b, &r))
            {
                return stop(vm, sym, "computes what the compiler cannot");
            }
            s[in->d] = r;
            break;
        }
        case MIR_NEG:
            s[in->d] = mir_normalize(0 - s[in->a], in->var);
            break;
        case MIR_NOT:
            s[in->d] = s[in->a] == 0;
            break;
        case MIR_NORM:
            s[in->d] = mir_normalize(s[in->a], in->var);
            break;
        case MIR_LABEL:
            break;
        case MIR_JUMP:
            k = f->label[in->imm];
            break;
        case MIR_JZ:
        case MIR_JNZ:
            if ((s[in->a] == 0) == (in->op == MIR_JZ))
            {
                k = f->label[in->imm]; // the label itself: the loop goes on after it
            }
            break;
        case MIR_CALL:
        {
            if (in->sub == MIR_CALL_SYS)
            {
                return stop(vm, sym, "makes a system call (std.sys.call), which the compiler does not make");
            }
            SymId callee = (SymId)in->imm;
            const CtFunc *g = function(callee);
            if (g->state != 1)
            {
                int len;
                const char *name = symbol_name(callee, &len);
                return stopf(vm, sym, "calls '%.*s', which the compiler cannot run (%s)", len, name, g->why);
            }
            if (in->sub == MIR_CALL_TAIL) // in this frame's place: no deeper
            {
                if (fp + g->uses + 1 > vm->cap)
                {
                    vm->overflow = 1;
                    return stop(vm, 0, "uses more value stack than the compiler gives it");
                }
                memmove(s, s + f->frame_size, in->b * sizeof(uint64_t));
                sym = callee;
                f = g;
                k = (size_t)-1;
                break;
            }
            if (depth + 1 > vm->max_depth)
            {
                return stop_budget(vm, sym, depth, 0);
            }
            size_t callee_fp = fp + f->frame_size;
            if (callee_fp + g->uses + 1 > vm->cap)
            {
                vm->overflow = 1;
                return stop(vm, 0, "uses more value stack than the compiler gives it");
            }
            if (depth == vm->frames_cap)
            {
                uint32_t cap = vm->frames_cap ? vm->frames_cap * 2 : 64;
                struct CtFrame *grown = (struct CtFrame *)arena_alloc(cap * sizeof(struct CtFrame));
                if (depth)
                {
                    memcpy(grown, vm->frames, depth * sizeof(struct CtFrame));
                }
                vm->frames = grown;
                vm->frames_cap = cap;
            }
            vm->frames[depth++] =
                (struct CtFrame){sym, f, fp, k, (uint8_t)(in->sub == MIR_CALL_GUARD ? (in->var & 0xff) + 1 : 0),
                                 in->sub == MIR_CALL_FORK ? vm->fork : NULL};
            sym = callee;
            f = g;
            fp = callee_fp;
            s = vm->stack + fp;
            k = (size_t)-1; // the loop goes on at the callee's first instruction
            break;
        }
        case MIR_RET:
        {
            if (!depth)
            {
                return 1;
            }
            const struct CtFrame *back = &vm->frames[--depth];
            sym = back->sym;
            f = back->f;
            fp = back->fp;
            k = back->k; // the loop goes on after the call
            s = vm->stack + fp;
            if (back->guard && !((back->guard - 1) & 1)) // a boundary on a call that cannot fail: e = nil
            {
                s[f->frame_size + ((back->guard - 1) >> 1)] = 0;
            }
            break;
        }
        case MIR_STR:
        {
            const MirString *str = &f->strings[in->imm];
            int again = -1; // a literal made before (a loop): the same block, strings are read only
            for (int b = 0; b < vm->nblocks && again < 0; b++)
            {
                again = vm->blocks[b].from == (const void *)str ? b : -1;
            }
            uint64_t skip = in->sub == MIR_STR_BYTES ? 8 : 0; // a []u8's: the address of its bytes
            if (again >= 0)
            {
                s[in->d] = (uint64_t)(uintptr_t)vm->blocks[again].at + skip;
                break;
            }
            if (vm->nblocks == 64)
            {
                return stop(vm, sym, "makes more strings than the compiler keeps");
            }
            uint8_t *b = (uint8_t *)arena_alloc(str->len + 8);
            uint64_t len = str->len | (uint64_t)str->panic << 56;
            memcpy(b, &len, 8);
            memcpy(b + 8, str->bytes, str->len);
            vm->blocks[vm->nblocks].at = b;
            vm->blocks[vm->nblocks].from = str;
            vm->blocks[vm->nblocks++].n = str->len;
            s[in->d] = (uint64_t)(uintptr_t)b + skip;
            break;
        }
        case MIR_DESC:
        {
            // a type's descriptor: its number and address are this run's (the order types are
            // made in), so what is computed from it is not kept by the cache (F1, F2)
            product_refuse();
            int k = ct_desc_index((TypeId)in->imm);
            if (k < 0)
            {
                return stop(vm, sym, "describes more types than the compiler keeps");
            }
            s[in->d] = (uint64_t)(uintptr_t)ct_descs[k].at;
            break;
        }
        case MIR_WRITE:
            // From a compile-time position (a module-level value or statement), output goes to
            // the compiler's own: the build prints it, the program does not. A fold (the
            // optimizer computing a call of the program) never prints: the call stays.
            if (!evaluating)
            {
                return stop(vm, sym, "prints (it runs only in the program)");
            }
            if (!ct_write(vm, in->sub, s[in->a]))
            {
                return stop(vm, sym, "prints a string the compiler does not hold");
            }
            break;
        case MIR_GLOAD:
        case MIR_GSTORE:
        case MIR_GADDR:
            return stop(vm, sym, "uses a mutable module variable (in the compiler it has only its first value)");
        case MIR_TRAP:
        {
            if (in->sub == MIR_TRAP_OPEN)
            {
                vm->fork = (uint64_t *)(uintptr_t)s[in->a];
                break;
            }
            uint32_t panic = (uint32_t)in->imm; // (0 with no part: what a fork kept, its number in the text)
            if (in->sub == MIR_TRAP_KEEP)
            {
                trap_gather(vm, s[in->a], vm->fork, &panic);
                break;
            }
            // The text the program would print: its parts gather until the final trap. A
            // division by zero says so; any other (a failed assert) is given as it is. The nearest
            // boundary takes it (guards.md §5), and it says nothing; or the fork it is in a branch of.
            int caught = -1;
            for (int d = (int)depth - 1; d >= 0 && caught < 0; d--)
            {
                caught = vm->frames[d].guard || vm->frames[d].fork ? d : -1;
            }
            uint64_t *kept = caught >= 0 ? vm->frames[caught].fork : NULL;
            if (caught < 0 || kept || !panic)
            {
                trap_gather(vm, s[in->a], kept, &panic);
            }
            if (in->sub == MIR_TRAP_PART)
            {
                vm->trap_len = caught >= 0 ? 0 : vm->trap_len;
                break;
            }
            if (caught >= 0)
            {
                const struct CtFrame *back = &vm->frames[caught];
                depth = (uint32_t)caught;
                sym = back->sym;
                f = back->f;
                fp = back->fp;
                k = back->k;
                s = vm->stack + fp;
                vm->trap_len = 0;
                if (kept)
                {
                    kept[2] = 1;
                    break;
                }
                uint32_t nv = (uint32_t)((back->guard - 1) >> 1);
                for (uint32_t i = 0; i < nv; i++)
                {
                    s[f->frame_size + i] = 0;
                }
                s[f->frame_size + nv] = panic; // the panic's number is the error
                break;
            }
            vm->trapped = 1;
            unsigned code = 0;
            int used = 0;
            if (sscanf(vm->trap_text, "trap %u%n", &code, &used) == 1 && trap_code_text(code))
            {
                // in the compiler the place is known: `trap N` back to the text it stands for
                char whole[sizeof(vm->trap_text)];
                int k = snprintf(whole, sizeof(whole), "%s%.*s", trap_code_text(code), vm->trap_len - used,
                                 vm->trap_text + used);
                k = k < 0 ? 0 : k >= (int)sizeof(whole) ? (int)sizeof(whole) - 1 : k;
                memcpy(vm->trap_text, whole, (size_t)k);
                vm->trap_len = k;
            }
            int len = vm->trap_len;
            const char *text = vm->trap_text;
            len -= len && text[len - 1] == '\n';
            vm->trap_text[len] = 0;
            vm->trap_len = len;
            if (len >= 16 && memcmp(text + len - 16, "division by zero", 16) == 0)
            {
                return stop(vm, sym, "divides by zero");
            }
            if (panic == PANIC_UNHANDLED && len >= 5 && memcmp(text, "gets ", 5) == 0)
            {
                return stopf(vm, 0, "%.*s", len, text); // an error with nowhere to go (a module-level value)
            }
            return stopf(vm, sym, "fails at %.*s", len, text);
        }
        default:
            return stop(vm, sym, "does what the compiler cannot run");
        }
    }
}

// ---- module-level initializers --------------------------------------------------------------------

// An initializer the backends already take as it is: a literal, an import, a function.
static int run_timed(Vm *vm, SymId fn, const CtFunc *f)
{
    Span was = span_enter(SPAN_VM);
    int ok = run(vm, fn, f, 0);
    span_leave(was);
    return ok;
}

static int written_out(const Unit *u, NodeId init)
{
    uint8_t k = NODE(u, init)->kind;
    if (k == AST_NUMBER_LIT || k == AST_STRING_LIT || k == AST_FN_LIT)
    {
        return 1;
    }
    if (k == AST_IDENT)
    {
        const Token *t = TOK(u, NODE(u, init)->tok);
        return (t->len == 4 && memcmp(TSTART(t), "true", 4) == 0) ||
               (t->len == 5 && memcmp(TSTART(t), "false", 5) == 0);
    }
    return ast_import_root(u, init) != 0;
}

// The value stack starts small (8 KB) and is given 4 times more when an evaluation needs it,
// up to 512 KB: the evaluation then runs again (it is deterministic). It cannot grow in place,
// since the evaluation keeps addresses into it.
#define VM_FIRST_SLOTS 1024u
#define VM_MAX_SLOTS (1u << 16)

static void vm_ready(Vm *vm, const Unit *u)
{
    if (!vm->stack)
    {
        vm->cap = VM_FIRST_SLOTS;
        vm->stack = (uint64_t *)arena_alloc(vm->cap * 8);
        vm->max_steps = build_config_int("comptime_steps", 1000000);
        vm->max_depth = (uint32_t)build_config_int("comptime_depth", 1000);
        (void)u;
    }
    vm->steps = 0;
    vm->why[0] = 0;
    vm->nblocks = 0;
    vm->nkept = 0;
    vm->overflow = 0;
    vm->trapped = 0;
    vm->trap_len = 0;
}

// Runs `expr` of `type` in the compiler; its value is in vm->stack from slot 0. 0: it could not
// be run, and *why (or vm->why) says why.
static int evaluate_value(Vm *vm, Unit *u, NodeId expr, TypeId type, SymId s, const char **why);
static int evaluate(Vm *vm, Unit *u, NodeId expr, TypeId type, SymId s, const char **why)
{
    int outer = evaluating;
    evaluating = 1;
    ct_journal_depth++;
    int ok = evaluate_value(vm, u, expr, type, s, why);
    if (--ct_journal_depth == 0) // the outermost: what its last attempt printed is published
    {
        // value_done consumes these bytes before the next outer evaluation.
        if (watching)
        {
            value_output = ct_journal_len;
        }
        if (ct_journal_len)
        {
            cache_output(ct_journal, ct_journal_len);
            fwrite(ct_journal, 1, ct_journal_len, COMPILE_OUT);
        }
        ct_journal_len = 0;
    }
    evaluating = outer;
    return ok;
}

static int evaluate_value(Vm *vm, Unit *u, NodeId expr, TypeId type, SymId s, const char **why)
{
    MirFunc f;
    *why = NULL;
    if (!mir_lower_expr(u, expr, type, s, &f))
    {
        *why = f.fail_what ? f.fail_what : "its expression";
        return 0;
    }
    if (opt.show_mir)
    {
        mir_print(&f, COMPILE_OUT);
    }
    CtFunc top;
    memset(&top, 0, sizeof(top));
    keep(&top, &f);
    size_t mark = ct_journal_len; // where this evaluation's text starts in the journal
    for (;;)
    {
        ct_journal_len = mark; // an attempt again from the start: the last one's text is dropped
        vm_ready(vm, u);
        if (top.uses + 1 <= vm->cap)
        {
            memset(vm->stack, 0, (top.uses + 1) * 8);
            if (run_timed(vm, 0, &top))
            {
                return 1;
            }
        }
        else
        {
            vm->overflow = 1;
        }
        if (!vm->overflow || vm->cap >= VM_MAX_SLOTS)
        {
            if (vm->overflow && !vm->why[0])
            {
                stop(vm, 0, "uses more value stack than the compiler gives it");
            }
            return 0;
        }
        vm->cap *= 4;
        vm->stack = (uint64_t *)arena_alloc(vm->cap * 8);
    }
}

// A number known while compiling that the checker could not fold (it calls std code, as
// `T.at(i).offset` does): run now by the interpreter. 0 when it cannot be.
static Vm nvm, tvm; // their stacks are in the arena: comptime_reset forgets them

static void vms_reset(void)
{
    memset(&nvm, 0, sizeof(nvm));
    memset(&tvm, 0, sizeof(tvm));
}

int comptime_value_u64(Unit *u, NodeId expr, uint64_t *out)
{
    const char *why;
    int nested = mir_nest_begin();
    int ok = nested && evaluate(&nvm, u, expr, u->types[expr], 0, &why);
    if (nested)
    {
        mir_nest_end();
    }
    if (ok)
    {
        *out = nvm.stack[0];
    }
    return ok;
}

// The type a value of std's type stands for (`T.at(i).of`, a `type` or a `*type`), run now by
// the interpreter: its id. 0 when it cannot be run while compiling.
static char type_value_why[400];

const char *comptime_type_value_why(void)
{
    return type_value_why;
}

int comptime_type_value(Unit *u, NodeId expr, TypeId *out)
{
    type_value_why[0] = 0;
    TypeId t = u->types[expr];
    const char *why;
    int nested = mir_nest_begin();
    int ok = nested && evaluate(&tvm, u, expr, t, 0, &why);
    if (nested)
    {
        mir_nest_end();
    }
    if (!ok)
    {
        snprintf(type_value_why, sizeof(type_value_why), "%s", tvm.trapped ? tvm.trap_text : tvm.why);
        return 0;
    }
    uint64_t v = tvm.stack[0];
    if (type_kind(t) == T_PTR) // a *type: the descriptor it points to, one of the compiler's own
    {
        for (int i = 0; i < nct_descs; i++)
        {
            if ((uint64_t)(uintptr_t)ct_descs[i].at == v)
            {
                *out = ct_descs[i].t;
                return 1;
            }
        }
        return 0;
    }
    *out = (TypeId)v; // a type value: its id is the first word
    return 1;
}

// A module-level statement: `assert(sizeof(header) == 16)`, or any call (a function run for
// the asserts inside it). The compiler runs it (docs/comptime.md §1). When it traps with its own
// place (std's assert takes a `site`), the trap's text is the error, and a comparison as its first
// argument gets both sides' values. Nothing here knows assert by name.
static int statement(Vm *vm, Unit *u, NodeId d)
{
    const AstNode *n = NODE(u, d);
    uint32_t at = NODE(u, n->a)->tok;
    const char *why;
    TypeId type = u->types[d];
    type = type == T_BOOL || type_is_int(type) ? type : T_VOID;
    if (evaluate(vm, u, d, type == T_INT_LIT ? T_I64 : type, 0, &why))
    {
        return 1;
    }
    if (why || !vm->trapped)
    {
        diag_at(u, at, "error", "the compiler cannot run this statement: %s%s", why ? why : vm->why,
                why ? " is not supported yet" : "");
        return 0;
    }
    char here[600];
    int line, col;
    source_pos(u->src, TSTART(TOK(u, at)), &line, &col);
    int k = snprintf(here, sizeof(here), "%s:%d:%d: ", u->path, line, col);
    if (k <= 0 || strncmp(vm->trap_text, here, (size_t)k) != 0)
    {
        diag_at(u, at, "error", "the compiler cannot run this statement: %s", vm->why);
        return 0;
    }
    char text[400];
    snprintf(text, sizeof(text), "%s", vm->trap_text + k);
    char values[200] = "";
    NodeId cond = n->b;
    const AstNode *c = cond ? NODE(u, cond) : NULL;
    const Token *op = c ? TOK(u, c->tok) : NULL;
    TypeId lt = c && c->kind == AST_BIN_OP ? u->types[c->a] : T_NONE;
    if (c && c->kind == AST_BIN_OP && (type_is_int(lt) || lt == T_BOOL) &&
        (op->kind == TOK_LT || op->kind == TOK_GT || op->kind == TOK_LE || op->kind == TOK_GE ||
         op->kind == TOK_NEQ || (op->len == 2 && memcmp(TSTART(op), "==", 2) == 0)))
    {
        // both sides, as the program would compute them
        uint64_t v[2];
        NodeId side[2] = {c->a, c->b};
        int ok = 1;
        for (int i = 0; i < 2 && ok; i++)
        {
            TypeId t = u->types[side[i]] == T_INT_LIT ? T_I64 : u->types[side[i]];
            ok = evaluate(vm, u, side[i], t, 0, &why);
            v[i] = vm->stack[0];
        }
        int is_signed = lt == T_I8 || lt == T_I16 || lt == T_I32 || lt == T_I64 || lt == T_INT || lt == T_INT_LIT;
        if (ok)
        {
            snprintf(values, sizeof(values), is_signed ? " (%lld %.*s %lld)" : " (%llu %.*s %llu)",
                     (long long)v[0], op->len, TSTART(op), (long long)v[1]);
        }
    }
    diag_at(u, at, "error", "%s%s", text, values);
    return 0;
}

// ---- module-level values as products of the cache (study §5.3: comptime(declaration), F1) ------
//
// With --cache and code generated, a value the module level computes is kept: its value (a number,
// a struct's slots and strings) or, for a statement, that it ran; the log of what the evaluation
// asked of the whole program (registry.c); and the bodies its evaluation lowered and kept for
// inlining, which a cold build would have. Its key is what the file's module level reaches
// (cache.c). An evaluation that made a symbol or failed is not kept.

typedef struct
{
    uint32_t kind; // 1 a number, 2 a struct or string (its slots), 3 a statement that ran
    uint32_t k;    // slots
    uint64_t nout; // committed bytes immediately after this header, padded to 8
} ValueHead;

typedef struct
{
    uint32_t syms;
    int on;
} ValueWatch;

static void value_watch(ValueWatch *w)
{
    w->on = product_begin();
    value_output = 0;
    w->syms = (uint32_t)cx.syms.size;
    nlowered = 0;
    watching = w->on;
}

static void put_bytes(uint8_t **b, size_t *len, size_t *cap, const void *p, size_t n)
{
    size_t padded = (n + 7) & ~(size_t)7;
    if (*len + padded > *cap)
    {
        *cap = (*len + padded) * 2 + 64;
        *b = (uint8_t *)realloc(*b, *cap);
    }
    if (n)
    {
        memcpy(*b + *len, p, n);
    }
    memset(*b + *len + n, 0, padded - n);
    *len += padded;
}

// The evaluation at d is done (ok: it gave its value, in values/aggregates for s): its product.
static void value_done(ValueWatch *w, const Unit *u, NodeId d, SymId s, uint32_t kind, int ok)
{
    watching = 0;
    if (!w->on)
    {
        return;
    }
    // A type it made (checking a function it ran) is made again by whoever needs it: a type's
    // number is never in the program, as products of functions, which skip the lowering that made
    // types, show. A symbol it made (a specialization) could be: none may be made.
    int keep = ok && cx.syms.size == w->syms;
    uint8_t *value = NULL, *kept = NULL;
    size_t nvalue = 0, vcap = 0, nkept = 0, kcap = 0;
    if (keep)
    {
        const ComptimeAggregate *a = kind == 2 ? aggregates[s] : NULL;
        ValueHead h = {kind, a ? a->n : 1, value_output};
        put_bytes(&value, &nvalue, &vcap, &h, sizeof(h));
        if (value_output)
        {
            put_bytes(&value, &nvalue, &vcap, ct_journal, value_output);
        }
        if (kind == 1)
        {
            put_bytes(&value, &nvalue, &vcap, &values[s], 8);
        }
        else if (a)
        {
            put_bytes(&value, &nvalue, &vcap, a->slots, a->n * sizeof(uint64_t));
            uint32_t *lens = (uint32_t *)calloc(a->n + 1, sizeof(uint32_t));
            for (uint32_t j = 0; j < a->n; j++)
            {
                lens[j] = a->str && a->str[j] ? a->len[j] + 1 : 0; // +1: a string (it may be empty)
            }
            put_bytes(&value, &nvalue, &vcap, lens, a->n * sizeof(uint32_t));
            free(lens);
            for (uint32_t j = 0; j < a->n; j++)
            {
                if (a->str && a->str[j])
                {
                    put_bytes(&value, &nvalue, &vcap, a->str[j], a->len[j]);
                }
            }
        }
        for (uint32_t i = 0; i < nlowered; i++)
        {
            uint8_t *body;
            size_t n = mir_inline_export(lowered[i], &body);
            if (!n)
            {
                continue; // not small: not kept
            }
            uint32_t head[2] = {product_sym_index(lowered[i]), (uint32_t)n};
            put_bytes(&kept, &nkept, &kcap, head, sizeof(head));
            put_bytes(&kept, &nkept, &kcap, body, n);
            free(body);
        }
    }
    uint8_t *blob;
    const SymId *syms;
    uint32_t nsyms;
    size_t len = product_finish(keep, value, nvalue, kept, nkept, &blob, &syms, &nsyms);
    if (len)
    {
        cache_comptime_keep(u, d, syms, nsyms, blob, len);
    }
    free(blob);
    free(value);
    free(kept);
}

// A value's product used, or (MODAL_CACHE_VERIFY=1) found and then computed again: what it held,
// to compare. 1: the evaluation is not needed.
typedef struct
{
    int found;
    uint8_t known;
    uint64_t value;
    const uint8_t *out;
    size_t nout;
} ValueCheck;

// The value at d, from its product, when one holds now: 1, and it is in values/aggregates for s.
static int value_kept(const Unit *u, NodeId d, SymId s, uint32_t kind, uint32_t k, ValueCheck *c)
{
    const CacheRef *refs;
    uint32_t nrefs;
    const uint8_t *blob, *value, *kept;
    size_t len, nvalue, nkept;
    if (!cache_comptime_find(u, d, &refs, &nrefs, &blob, &len) ||
        !product_accept(refs, nrefs, blob, len, &value, &nvalue, &kept, &nkept))
    {
        return 0;
    }
    ValueHead h;
    if (nvalue < sizeof(h))
    {
        return 0;
    }
    memcpy(&h, value, sizeof(h));
    size_t at = sizeof(h);
    if (h.kind != kind || (kind == 2 && h.k != k) || h.nout > nvalue - at || nvalue % 8)
    {
        return 0;
    }
    c->out = value + at;
    c->nout = h.nout;
    at += (c->nout + 7) & ~(size_t)7;
    if (kind == 1)
    {
        if (nvalue < at + 8)
        {
            return 0;
        }
        fit();
        memcpy(&values[s], value + at, 8);
        known[s] = 1;
    }
    else if (kind == 2)
    {
        size_t slots = (size_t)k * 8, lens = ((size_t)k * 4 + 7) & ~(size_t)7;
        if (nvalue < at + slots + lens)
        {
            return 0;
        }
        ComptimeAggregate *agg = (ComptimeAggregate *)arena_alloc(sizeof(*agg));
        uint64_t *sl = (uint64_t *)arena_alloc(k * sizeof(uint64_t));
        const uint8_t **str = (const uint8_t **)arena_alloc(k * sizeof(*str));
        uint32_t *ln = (uint32_t *)arena_alloc(k * sizeof(uint32_t));
        memcpy(sl, value + at, slots);
        const uint8_t *lp = value + at + slots;
        at += slots + lens;
        for (uint32_t j = 0; j < k; j++)
        {
            uint32_t n;
            memcpy(&n, lp + 4 * j, 4);
            str[j] = NULL;
            ln[j] = 0;
            if (!n)
            {
                continue;
            }
            n--;
            if (nvalue - at < n)
            {
                return 0;
            }
            uint8_t *b = (uint8_t *)arena_alloc(n + 8);
            memcpy(b, value + at, n);
            str[j] = b;
            ln[j] = n;
            at += (n + 7) & ~(size_t)7;
        }
        *agg = (ComptimeAggregate){k, sl, str, ln};
        fit();
        aggregates[s] = agg;
        known[s] = 2;
    }
    for (size_t at2 = 0; at2 + 8 <= nkept;) // the bodies its evaluation kept for inlining
    {
        uint32_t head[2];
        memcpy(head, kept + at2, 8);
        at2 += 8;
        if (nkept - at2 < head[1])
        {
            break;
        }
        SymId fn = product_sym(head[0]);
        if (fn)
        {
            mir_inline_import(fn, kept + at2, head[1]);
        }
        at2 += ((size_t)head[1] + 7) & ~(size_t)7;
    }
    cache_comptime_used(u, d);
    return 1;
}

static int value_reuse(const Unit *u, NodeId d, SymId s, uint32_t kind, uint32_t k, ValueCheck *c)
{
    c->found = value_kept(u, d, s, kind, k, c);
    if (!c->found)
    {
        return 0;
    }
    if (!product_verifying())
    {
        if (c->nout)
        {
            fwrite(c->out, 1, c->nout, COMPILE_OUT);
        }
        return 1;
    }
    c->known = s && s < values_cap ? known[s] : 0;
    c->value = c->known == 1 ? values[s] : c->known == 2 ? sema_comptime_aggregate_hash(s) : 0;
    return 0;
}

static void value_compare(const Unit *u, NodeId d, SymId s, const ValueCheck *c)
{
    if (!c->found)
    {
        return;
    }
    uint8_t k = s && s < values_cap ? known[s] : 0;
    uint64_t v = k == 1 ? values[s] : k == 2 ? sema_comptime_aggregate_hash(s) : 0;
    if (k != c->known || v != c->value || c->nout != value_output ||
        (c->nout && memcmp(c->out, ct_journal, c->nout) != 0))
    {
        int line, col;
        source_pos(u->src, TSTART(TOK(u, NODE(u, d)->tok)), &line, &col);
        fprintf(stderr, "cache verify: the value at %s:%d:%d: the kept product differs from a fresh one\n",
                u->path, line, col);
        product_differs();
    }
}

uint64_t comptime_unit_hash(uint32_t unit)
{
    if (unit >= unit_done_cap || !unit_done[unit])
    {
        return 0;
    }
    if (unit_hash[unit])
    {
        return unit_hash[unit]; // (what a done file's values are does not change)
    }
    Unit *u = &cx.units[unit];
    uint64_t h = 0x7A1u;
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        const AstNode *n = NODE(u, d);
        if (n->kind != AST_FIELD_DECL && n->kind != AST_DEFINE)
        {
            continue;
        }
        SymId s = scope_find_token(u->scope, TOK(u, n->tok));
        if (!s || s >= values_cap || !known[s] || (known[s] == 1 && sema_value_type(u, s) == T_ERROR))
        {
            continue; // (an error's number is its symbol's: logged where it is read)
        }
        uint64_t w[3] = {d, known[s], known[s] == 1 ? values[s] : sema_comptime_aggregate_hash(s)};
        h = hash_bytes(w, sizeof(w), h);
    }
    return unit_hash[unit] = h ? h : 1;
}

void comptime_unit(Unit *u)
{
    if (u->id >= unit_done_cap)
    {
        size_t cap = unit_done_cap ? unit_done_cap : 64;
        while (cap <= u->id)
        {
            cap *= 2;
        }
        unit_done = (uint8_t *)realloc(unit_done, cap);
        memset(unit_done + unit_done_cap, 0, cap - unit_done_cap);
        unit_hash = (uint64_t *)realloc(unit_hash, cap * sizeof(uint64_t));
        memset(unit_hash + unit_done_cap, 0, (cap - unit_done_cap) * sizeof(uint64_t));
        unit_done_cap = cap;
    }
    comptime_unit_values(u);
    unit_done[u->id] = 1;
    unit_hash[u->id] = 0;
    units_done++;
}

uint32_t comptime_units_done(void)
{
    return units_done;
}

static void comptime_unit_values(Unit *u)
{
    Vm vm = {0};
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        const AstNode *n = NODE(u, d);
        ValueCheck vc;
        ValueWatch w;
        if (n->kind == AST_CALL)
        {
            if (value_reuse(u, d, 0, 3, 0, &vc))
            {
                continue;
            }
            value_watch(&w);
            int ok = statement(&vm, u, d);
            value_done(&w, u, d, 0, 3, ok);
            if (ok)
            {
                value_compare(u, d, 0, &vc);
            }
            continue;
        }
        NodeId init = n->kind == AST_FIELD_DECL ? n->b : n->kind == AST_DEFINE ? n->a : 0;
        if (!init && n->kind == AST_FIELD_DECL && !(n->flags & (AST_F_MUT | AST_F_PLACED)))
        {
            // `bad_input: error`: an error of the program, a number of its own (guards.md §5)
            SymId es = scope_find_token(u->scope, TOK(u, n->tok));
            if (es && SYM(es)->kind == SYM_CONST && sema_value_type(u, es) == T_ERROR)
            {
                fit();
                values[es] = error_number(u, n->tok, es);
                known[es] = 1;
            }
            continue;
        }
        if (!init || (n->flags & AST_F_PLACED) || written_out(u, init))
        {
            continue;
        }
        SymId s = scope_find_token(u->scope, TOK(u, n->tok));
        if (!s || (SYM(s)->kind != SYM_CONST && SYM(s)->kind != SYM_FIELD))
        {
            continue;
        }
        TypeId type = sema_value_type(u, s);
        const Token *name = TOK(u, n->tok);
        if (type == T_VOID && NODE(u, init)->kind == AST_CALL)
        {
            if (value_reuse(u, d, 0, 3, 0, &vc))
            {
                continue;
            }
            value_watch(&w);
            // no value: it runs here for what it does (its output, its asserts)
            int ok = statement(&vm, u, init);
            value_done(&w, u, d, 0, 3, ok);
            if (ok)
            {
                value_compare(u, d, 0, &vc);
            }
            continue;
        }
        if (type == T_INT_LIT)
        {
            continue; // unsized: its exact value is the checker's (sema_unsized_value)
        }
        uint32_t k = 1;
        if (type_kind(type) == T_STRUCT || type == T_STR)
        {
            uint32_t size = type_layout(type).size;
            if (!size)
            {
                continue; // no layout: the checker reported why
            }
            k = (size + 7) / 8;
        }
        uint8_t *is_str = (uint8_t *)arena_alloc(k);
        memset(is_str, 0, k);
        const char *why = portable(type, 0, is_str, k);
        if (why)
        {
            if (type_kind(type) == T_PTR || type_kind(type) == T_STRUCT)
            {
                diag_at(u, n->tok, "error", "'%.*s' cannot be computed by the compiler: it is %s", name->len,
                        TSTART(name), why);
            }
            continue; // a function, a type, an import: nothing to compute
        }
        uint32_t kind = type_kind(type) == T_STRUCT || type == T_STR ? 2 : 1;
        if (value_reuse(u, d, s, kind, k, &vc))
        {
            continue;
        }
        value_watch(&w);
        const char *cannot;
        if (!evaluate(&vm, u, init, type, s, &cannot))
        {
            value_done(&w, u, d, s, kind, 0);
            if (cannot)
            {
                diag_at(u, n->tok, "error", "'%.*s' cannot be computed by the compiler: %s is not supported yet",
                        name->len, TSTART(name), cannot);
            }
            else
            {
                diag_at(u, n->tok, "error", "'%.*s' cannot be computed by the compiler: %s", name->len,
                        TSTART(name), vm.why);
            }
            continue;
        }
        fit();
        if (type_kind(type) == T_STRUCT || type == T_STR)
        {
            ComptimeAggregate *agg = (ComptimeAggregate *)arena_alloc(sizeof(*agg));
            uint64_t *slots = (uint64_t *)arena_alloc(k * sizeof(uint64_t));
            const uint8_t **str = (const uint8_t **)arena_alloc(k * sizeof(*str));
            uint32_t *len = (uint32_t *)arena_alloc(k * sizeof(uint32_t));
            int lost = 0;
            for (uint32_t j = 0; j < k; j++)
            {
                slots[j] = vm.stack[j];
                str[j] = NULL;
                len[j] = 0;
                if (!is_str[j])
                {
                    continue;
                }
                uint64_t at = slots[j], n = vm.stack[j + 1];
                if (!at && !n)
                {
                    continue; // empty, at no address
                }
                int b = 0; // the text it is in (all of it, or a slice)
                while (b < vm.nblocks && !(at >= (uint64_t)(uintptr_t)vm.blocks[b].at + 8 &&
                                           at + n <= (uint64_t)(uintptr_t)vm.blocks[b].at + 8 + vm.blocks[b].n))
                {
                    b++;
                }
                if (b == vm.nblocks)
                {
                    lost = 1;
                    break;
                }
                str[j] = (const uint8_t *)(uintptr_t)at;
                len[j] = (uint32_t)n;
                slots[j] = 0; // the program has its own address for it
            }
            if (lost)
            {
                value_done(&w, u, d, s, kind, 0);
                diag_at(u, n->tok, "error", "'%.*s' cannot be computed by the compiler: it holds a string "
                        "that was never made", name->len, TSTART(name));
                continue;
            }
            *agg = (ComptimeAggregate){k, slots, str, len};
            aggregates[s] = agg;
            known[s] = 2;
            value_done(&w, u, d, s, kind, 1);
            value_compare(u, d, s, &vc);
            continue;
        }
        int v = type == T_BOOL ? MV_U8 : type_kind(type) == T_INT_LIT ? MV_I64 : -1;
        if (v < 0)
        {
            // the variant of a sized integer type: the slot rule's extension of its width
            static const struct
            {
                TypeId t;
                int v;
            } map[] = {{T_U8, MV_U8}, {T_U16, MV_U16}, {T_U32, MV_U32}, {T_U64, MV_U64},
                       {T_I8, MV_I8}, {T_I16, MV_I16}, {T_I32, MV_I32}, {T_I64, MV_I64}, {T_INT, MV_I32}};
            for (size_t i = 0; i < sizeof(map) / sizeof(map[0]) && v < 0; i++)
            {
                v = map[i].t == type ? map[i].v : -1;
            }
        }
        values[s] = v >= 0 ? mir_normalize(vm.stack[0], v) : vm.stack[0];
        known[s] = 1;
        value_done(&w, u, d, s, kind, 1);
        value_compare(u, d, s, &vc);
    }
}

// ---- the optimizer's folds (p.md B5) -------------------------------------------------------------
//
// A call whose arguments are all known constants is run here, while the caller is optimized:
// the call becomes its result. It is the same interpreter as for module-level values, so the
// result is the program's (the differential test checks it on every backend). The fold is an
// optimization, never an error: whatever the interpreter refuses (output, a trap, a mutable
// module variable, a budget) leaves the call where it is. Each fold has a small budget, and a
// compilation has a total, so the compiler's own time stays bounded. Results are kept per
// (function, arguments): a call made again costs a lookup.
#define FOLD_STEPS 20000         // per call
#define FOLD_TOTAL 2000000       // per compilation
#define FOLD_ARGS 8
#define FOLD_SLOTS 64            // the memo of results

typedef struct
{
    SymId fn;
    uint32_t nargs;
    uint64_t args[FOLD_ARGS];
    uint8_t ok, nresult;
    uint64_t result;
} Fold;

struct Folds
{
    Fold slot[FOLD_SLOTS];
    Vm vm;
};

static int foldable_type(TypeId t)
{
    return t == T_VOID || t == T_BOOL || type_is_int(t);
}

// Prepares fn for folding (lowered once, kept): its argument slots, or -1.
int comptime_param_slots(SymId fn)
{
    if (!fn || SYM(fn)->kind != SYM_METHOD || !foldable_type(sema_fn_ret(&cx.units[SYM(fn)->unit], fn)) ||
        cx.units[SYM(fn)->unit].broken || cx.quiet || fold_steps >= FOLD_TOTAL)
    {
        return -1;
    }
    if (ct_func(fn)->state == 0)
    {
        if (!mir_nest_begin())
        {
            return -1; // a fold inside a fold: not here
        }
        function(fn);
        mir_nest_end();
    }
    const CtFunc *g = ct_func(fn);
    return g->state == 1 && g->ret_slots <= 1 && g->params <= FOLD_ARGS ? (int)g->params : -1;
}

// What the folds of each function came to, for --sig: FOLD_NOTE_* bits, by symbol.

static void fold_note(SymId fn, uint8_t bit)
{
    if (fn >= fold_notes_cap)
    {
        size_t cap = fold_notes_cap ? fold_notes_cap : 256;
        while (cap <= fn)
        {
            cap *= 2;
        }
        uint8_t *grown = (uint8_t *)arena_alloc(cap);
        memset(grown, 0, cap);
        if (fold_notes)
        {
            memcpy(grown, fold_notes, fold_notes_cap);
        }
        fold_notes = grown;
        fold_notes_cap = cap;
    }
    fold_notes[fn] |= bit;
}

int comptime_fold_notes(SymId fn, uint32_t *budget)
{
    *budget = FOLD_STEPS;
    return fn < fold_notes_cap ? fold_notes[fn] : 0;
}

int comptime_fold_call(SymId fn, const uint64_t *args, uint32_t nargs, uint64_t *result, uint32_t *nresult)
{
    if (comptime_param_slots(fn) != (int)nargs)
    {
        return 0;
    }
    if (!folds)
    {
        folds = (struct Folds *)arena_alloc(sizeof(*folds));
        memset(folds, 0, sizeof(*folds));
        folds->vm.cap = 1024; // 8 KB of value stack: a fold is small or it is not done
        folds->vm.stack = (uint64_t *)arena_alloc(folds->vm.cap * 8);
    }
    uint64_t h = hash_bytes(args, nargs * sizeof(uint64_t), fn);
    Fold *m = &folds->slot[h % FOLD_SLOTS];
    if (m->fn == fn && m->nargs == nargs && memcmp(m->args, args, nargs * sizeof(uint64_t)) == 0)
    {
        *result = m->result;
        *nresult = m->nresult;
        fold_count += m->ok;
        return m->ok;
    }
    const CtFunc *g = ct_func(fn);
    Vm *vm = &folds->vm;
    vm->steps = 0;
    vm->max_steps = FOLD_STEPS;
    vm->max_depth = 200;
    vm->why[0] = 0;
    vm->nblocks = 0;
    vm->trapped = 0;
    vm->trap_len = 0;
    memset(vm->stack, 0, (g->uses + 1) * 8);
    memcpy(vm->stack, args, nargs * sizeof(uint64_t));
    // the callees it reaches are lowered as it runs: nested, like the function itself
    int nested = mir_nest_begin();
    int outer = evaluating;
    evaluating = 0; // a fold computes a call of the program: its output stays the program's
    int ok = nested && run_timed(vm, fn, g);
    evaluating = outer;
    if (nested)
    {
        mir_nest_end();
    }
    fold_steps += vm->steps;
    fold_note(fn, ok ? FOLD_NOTE_DONE : vm->steps >= vm->max_steps ? FOLD_NOTE_BUDGET : FOLD_NOTE_REFUSED);
    *m = (Fold){.fn = fn, .nargs = nargs, .ok = (uint8_t)ok, .nresult = (uint8_t)g->ret_slots,
                .result = vm->stack[0]};
    memcpy(m->args, args, nargs * sizeof(uint64_t));
    *result = m->result;
    *nresult = m->nresult;
    fold_count += (uint32_t)ok;
    return ok;
}
