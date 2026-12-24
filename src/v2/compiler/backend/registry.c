#include "v2/compiler/backend/backend.h"
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/ast/symbol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

void codegen_start(const struct Backend *backend, void *out_file, const char *path)
{
    codegen.backend = backend;
    codegen.job.out = (FILE *)out_file;
    codegen.job.path = path;
    codegen.begun = 0;
    module_reachable_reset(); // found again for this program
    failures = NULL; // (in the arena: a program compiled again starts a new one, main.c)
    failures_cap = 0;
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
    if (opt.show_mir)
    {
        mir_print(f, COMPILE_OUT);
    }
    audit_function(f);
    note_trap_codes(f);
    Span was = span_enter(SPAN_EMIT);
    codegen.backend->function_mir(&codegen.job, f);
    span_leave(was);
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
            codegen.backend->function_mir(&codegen.job, &f);
        }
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
