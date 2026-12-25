#define _XOPEN_SOURCE 700
// MAP_ANONYMOUS / MAP_NORESERVE are outside plain XOPEN: glibc wants _DEFAULT_SOURCE,
// macOS wants _DARWIN_C_SOURCE.
#define _DEFAULT_SOURCE
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#include "v2/compiler/cx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

context cx = {.ok = 1};
Options opt;
FILE *compile_out, *compile_err;
int diag_redo;
int diag_quiet_warnings; // the program is compiled again (main.c): its warnings were reported by the first

// ---- regions ---------------------------------------------------------------------------------

// Address space reserved per region. Only what is written is ever backed by memory, so these
// are limits, not costs. If the system refuses a reservation (a strict overcommit policy),
// smaller ones are tried down to REGION_MIN.
static const size_t region_reserve[REGION__COUNT] = {
    [REGION_ARENA] = (size_t)1 << 30,  [REGION_TOKENS] = (size_t)1 << 32,
    [REGION_NODES] = (size_t)1 << 30,  [REGION_SYMS] = (size_t)1 << 28,
    [REGION_TYPES] = (size_t)1 << 28,  [REGION_SCOPES] = (size_t)1 << 28,
    [REGION_NAMES] = (size_t)1 << 30,  [REGION_SYMNAMES] = (size_t)1 << 28,
    [REGION_CODE] = (size_t)1 << 30,   [REGION_MIR] = (size_t)1 << 30,
    [REGION_FNS] = (size_t)1 << 28,    [REGION_CALLS] = (size_t)1 << 28,
    [REGION_RTCALLS] = (size_t)1 << 28, [REGION_EXTERNS] = (size_t)1 << 28,
    [REGION_JUMPS] = (size_t)1 << 26,  [REGION_STAGE] = (size_t)1 << 28,
};
#define REGION_MIN ((size_t)1 << 22)

static const char *const region_names[REGION__COUNT] = {"arena", "tokens", "nodes",
                                                        "symbols", "types", "scopes",
                                                        "names",  "symbol names", "code", "mir",
                                                        "fn ranges", "calls", "runtime calls",
                                                        "lib calls", "branches", "list stage"};

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

// The regions that start in the shared page, and their slices of it (one 16 KB page in all).
// Only these: every array in them is reached through a pointer region_grow_array reassigns, and
// no caller keeps a pointer into them across a growth (backend/native/emit.c, mir/lower.c, the
// parser's list stage).
static const uint16_t region_share[REGION__COUNT] = {
    [REGION_CODE] = 2048,    [REGION_MIR] = 2048,   [REGION_FNS] = 2048,
    [REGION_CALLS] = 2048,   [REGION_RTCALLS] = 1024, [REGION_EXTERNS] = 1024,
    [REGION_JUMPS] = 2048,   [REGION_STAGE] = 2048,
};
#define SHARED_PAGE 16384u

// Built with -DREGION_SHARE_TEST=N: every shared region gets an N-byte slice on pages of its
// own, made inaccessible when the region moves out, so any pointer kept into it across the move
// faults. The suite and the fuzzers are run with several N. (Not the MIR: its strings are
// several arrays, which may stay referenced in the slice for the rest of the function.)
#ifdef REGION_SHARE_TEST
#define SHARE_SIZE(id) ((size_t)(REGION_SHARE_TEST))
#else
#define SHARE_SIZE(id) ((size_t)region_share[id])
#endif

static char *shared_page;

// The size of the table of files and domains (context_init), in whole 64 KB: it starts on a
// page boundary wherever it is placed.
static size_t files_table_size(void)
{
    size_t size = (size_t)MAX_UNITS * sizeof(Unit) +
                  (size_t)MAX_DOMAINS * (2 * sizeof(const char *) + sizeof(uint32_t) + 1);
    return (size + 0xffff) & ~(size_t)0xffff;
}

// Every region's reservation, the shared page and the table of files are laid out in one
// reservation, made the first time any of them is needed: one mmap and one madvise, where each
// took a pair of its own (~1.5 us a region, ~10 in the smallest compile). Where the system
// refuses it (a strict overcommit policy), each is reserved on its own as before.
static char *space;
static size_t space_size;
static uint8_t space_refused, space_dropped; // dropped: arena_drop gave its regions back
static size_t space_at[REGION__COUNT];        // where each region starts in it
#define SPACE_SHARED (space_size - files_table_size() - SHARED_PAGE)
#define SPACE_FILES (space_size - files_table_size())

static int space_reserve(void)
{
    if (space || space_refused)
    {
        return space != NULL;
    }
    size_t at = 0;
    for (int i = 0; i < REGION__COUNT; i++)
    {
        space_at[i] = at;
        at += region_reserve[i];
    }
    at += SHARED_PAGE + files_table_size();
    void *p = mmap(NULL, at, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1, 0);
    if (p == MAP_FAILED)
    {
        space_refused = 1;
        return 0;
    }
#ifdef MADV_NOHUGEPAGE
    // Small pages: with transparent huge pages on (`always`, the default of several systems),
    // the first write to a region is a 2 MB page made zero, ~0.4 ms each, where a program uses
    // a few KB of most regions. That was most of a small compile.
    madvise(p, at, MADV_NOHUGEPAGE);
#endif
    space = (char *)p;
    space_size = at;
    return 1;
}

// The space, for the regions and the shared page: not once arena_drop gave them back.
static int space_for_regions(void)
{
    return !space_dropped && space_reserve();
}

static int region_take_share(Region *r, RegionId id)
{
    if (!region_share[id])
    {
        return 0;
    }
#ifdef REGION_SHARE_TEST
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *p = mmap(NULL, (SHARE_SIZE(id) + page - 1) / page * page, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
    {
        return 0;
    }
    r->base = (char *)p;
#else
    if (!shared_page && space_for_regions())
    {
        shared_page = space + SPACE_SHARED;
    }
    else if (!shared_page)
    {
        void *p = mmap(NULL, SHARED_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
        {
            return 0;
        }
        shared_page = (char *)p;
    }
    size_t at = 0;
    for (int i = 0; i < (int)id; i++)
    {
        at += region_share[i];
    }
    r->base = shared_page + at;
#endif
    r->reserved = SHARE_SIZE(id);
    r->shared = 1;
    return 1;
}

// Its own reservation; or, the first time a region is used, its slice of the shared page.
static void region_reserve_own(Region *r, RegionId id);

static void region_reserve_space(Region *r, RegionId id)
{
    if (!region_take_share(r, id))
    {
        region_reserve_own(r, id);
    }
}

static void region_reserve_own(Region *r, RegionId id)
{
    if (space_for_regions())
    {
        r->base = space + space_at[id];
        r->reserved = region_reserve[id];
        r->shared = 0;
        return;
    }
    for (size_t size = region_reserve[id]; size >= REGION_MIN; size /= 2)
    {
        void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                       -1, 0);
        if (p != MAP_FAILED)
        {
#ifdef MADV_NOHUGEPAGE
            madvise(p, size, MADV_NOHUGEPAGE); // small pages: see space_reserve
#endif
            r->base = (char *)p;
            r->reserved = size;
            r->shared = 0;
            return;
        }
    }
    fprintf(stderr, "fatal: cannot reserve address space for the %s\n", region_names[id]);
    exit(2);
}

// A shared region that needs more than its slice moves to a reservation of its own. What was
// handed out in the slice stays where it is (the slice is not given to anyone else); an array
// still growing is copied out by region_grow_array.
#ifdef REGION_SHARE_TEST
static char *retired[REGION__COUNT]; // the slice left, made inaccessible once copied out of
static size_t retired_size[REGION__COUNT];

static void region_retire(RegionId id)
{
    if (retired[id] && id != REGION_MIR)
    {
        size_t page = (size_t)sysconf(_SC_PAGESIZE);
        mprotect(retired[id], (retired_size[id] + page - 1) / page * page, PROT_NONE);
    }
    retired[id] = NULL;
}
#else
#define region_retire(id) ((void)0)
#endif

static void region_leave_share(Region *r, RegionId id)
{
#ifdef REGION_SHARE_TEST
    retired[id] = r->base;
    retired_size[id] = r->reserved;
#endif
    r->base = NULL;
    r->used = 0;
    r->peak = 0;
    region_reserve_own(r, id);
}

void *region_push(RegionId id, size_t bytes)
{
    Region *r = &cx.regions[id];
    if (!r->base)
    {
        region_reserve_space(r, id);
    }
    if (r->shared && bytes > r->reserved - r->used)
    {
        region_leave_share(r, id);
    }
    if (bytes > r->reserved - r->used)
    {
        fprintf(stderr, "fatal: out of memory: the %s need more than %zu MB\n", region_names[id],
                r->reserved >> 20);
        exit(2);
    }
    void *mem = r->base + r->used;
    r->used += bytes;
    if (r->used > r->peak)
    {
        r->peak = r->used;
    }
    return mem;
}

void *region_end(RegionId id)
{
    Region *r = &cx.regions[id];
    if (!r->base)
    {
        region_reserve_space(r, id);
    }
    return r->base + r->used;
}

void *region_room(RegionId id, size_t bytes)
{
    Region *r = &cx.regions[id];
    region_end(id);
    if (r->shared && bytes > r->reserved - r->used)
    {
        region_leave_share(r, id);
    }
    char *end = r->base + r->used;
    if (bytes > r->reserved - r->used)
    {
        fprintf(stderr, "fatal: out of memory: the %s need more than %zu MB\n", region_names[id],
                r->reserved >> 20);
        exit(2);
    }
    return end;
}

void region_set_end(RegionId id, const void *end)
{
    Region *r = &cx.regions[id];
    r->used = (size_t)((const char *)end - r->base);
    if (r->used > r->reserved)
    {
        fprintf(stderr, "fatal: out of memory: the %s need more than %zu MB\n", region_names[id],
                r->reserved >> 20);
        exit(2);
    }
    if (r->used > r->peak)
    {
        r->peak = r->used;
    }
}

void *region_grow_array(RegionId id, void *data, size_t elem, size_t *cap, size_t need)
{
    if (need <= *cap)
    {
        return data;
    }
    size_t new_cap = *cap * 2 > need ? *cap * 2 : need;
    if (new_cap < 64)
    {
        new_cap = 64;
    }
    Region *r = &cx.regions[id];
    if (data && (char *)data + *cap * elem == (char *)region_end(id) &&
        (new_cap - *cap) * elem <= r->reserved - r->used) // and the growth fits where it is
    {
        region_push(id, (new_cap - *cap) * elem); // the last array in its region: in place
        *cap = new_cap;
        return data;
    }
    void *moved = region_push(id, new_cap * elem);
    if (data && *cap)
    {
        memcpy(moved, data, *cap * elem);
    }
    region_retire(id); // (REGION_SHARE_TEST) the slice it may have left, now copied out of
    *cap = new_cap;
    return moved;
}

size_t regions_used(void)
{
    size_t used = 0;
    for (int i = 0; i < REGION__COUNT; i++)
    {
        used += cx.regions[i].used;
    }
    return used;
}

// Bytes of [base, base + len) the system has supplied pages for (mincore).
static size_t resident(const char *base, size_t len)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t pages = (len + page - 1) / page, touched = 0;
    unsigned char vec[4096];
    for (size_t first = 0; first < pages; first += sizeof(vec))
    {
        size_t n = pages - first < sizeof(vec) ? pages - first : sizeof(vec);
        if (mincore((void *)(base + first * page), n * page, (void *)vec) != 0)
        {
            touched += n * page; // cannot ask: count the whole range
            continue;
        }
        for (size_t k = 0; k < n; k++)
        {
            touched += (vec[k] & 1) ? page : 0;
        }
    }
    return touched;
}

// Pages actually resident: reserved room that was never written is not counted, and the
// shared page once. Regions never give pages back, so this is also the peak.
size_t regions_touched(void)
{
    size_t touched = shared_page ? resident(shared_page, SHARED_PAGE) : 0;
    for (int i = 0; i < REGION__COUNT; i++)
    {
        const Region *r = &cx.regions[i];
        if (r->base && !r->shared)
        {
            touched += resident(r->base, r->peak);
        }
    }
    return touched;
}

// Each region's peak and the pages it touched, for --stats.
void regions_print(FILE *out)
{
    for (int i = 0; i < REGION__COUNT; i++)
    {
        const Region *r = &cx.regions[i];
        if (!r->peak)
        {
            continue;
        }
        if (r->shared)
        {
            fprintf(out, "  %-13s %9.1f KB peak  in the shared page\n", region_names[i],
                    (double)r->peak / 1024.0);
            continue;
        }
        fprintf(out, "  %-13s %9.1f KB peak  %9.1f KB resident\n", region_names[i],
                (double)r->peak / 1024.0, (double)resident(r->base, r->peak) / 1024.0);
    }
    if (shared_page)
    {
        fprintf(out, "  %-13s %9.1f KB size  %9.1f KB resident\n", "shared page",
                SHARED_PAGE / 1024.0, (double)resident(shared_page, SHARED_PAGE) / 1024.0);
    }
}

// ---- arena -----------------------------------------------------------------------------------

void *arena_alloc(size_t sz)
{
    return region_push(REGION_ARENA, (sz + 7u) & ~(size_t)7u);
}

ArenaMark arena_mark(void)
{
    return (ArenaMark){cx.regions[REGION_ARENA].used};
}

void arena_release(ArenaMark mark)
{
    cx.regions[REGION_ARENA].used = mark.used;
}

void arena_shrink(void *ptr, size_t old_size, size_t new_size)
{
    Region *r = &cx.regions[REGION_ARENA];
    old_size = (old_size + 7u) & ~(size_t)7u;
    new_size = (new_size + 7u) & ~(size_t)7u;
    if (r->base && (char *)ptr + old_size == r->base + r->used)
    {
        r->used -= old_size - new_size;
    }
}

void *arena_grow(void *data, size_t elem, size_t *cap)
{
    size_t need = *cap ? *cap * 2 : 16;
    size_t bytes = (*cap * elem + 7u) & ~(size_t)7u;
    Region *r = &cx.regions[REGION_ARENA];
    if (data && (char *)data + bytes == r->base + r->used)
    {
        // the most recent allocation: extend it where it is
        region_push(REGION_ARENA, ((need * elem + 7u) & ~(size_t)7u) - bytes);
        *cap = need;
        return data;
    }
    void *grown = arena_alloc(need * elem);
    if (*cap)
    {
        memcpy(grown, data, *cap * elem);
    }
    *cap = need;
    return grown;
}

void context_init(void)
{
    if (cx.units)
    {
        return;
    }
    size_t units = (size_t)MAX_UNITS * sizeof(Unit);
    char *p = space_reserve() ? space + SPACE_FILES : NULL;
    if (!p)
    {
        p = (char *)mmap(NULL, files_table_size(), PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED)
        {
            fprintf(stderr, "fatal: cannot reserve the table of files\n");
            exit(2);
        }
#ifdef MADV_NOHUGEPAGE
        // a page at a time: with transparent huge pages, the first touch of each table zeroed
        // 2 MB (startup went from 1.3 to 2.1 ms)
        madvise(p, files_table_size(), MADV_NOHUGEPAGE);
#endif
    }
    cx.units = (Unit *)p;
    p += units;
    cx.domains = (const char **)p;
    p += (size_t)MAX_DOMAINS * sizeof(const char *);
    cx.domain_names = (const char **)p;
    p += (size_t)MAX_DOMAINS * sizeof(const char *);
    cx.manifest_unit = (uint32_t *)p;
    p += (size_t)MAX_DOMAINS * sizeof(uint32_t);
    cx.domain_manifest = (uint8_t *)p;
}

void context_reset(void)
{
    Region regions[REGION__COUNT];
    memcpy(regions, cx.regions, sizeof(regions));
    // the tables stay; what the last compilation wrote in them is emptied
    Unit *units = cx.units;
    const char **domains = cx.domains, **domain_names = cx.domain_names;
    uint8_t *domain_manifest = cx.domain_manifest;
    uint32_t *manifest_unit = cx.manifest_unit;
    if (units)
    {
        memset(units, 0, (size_t)cx.nunits * sizeof(Unit));
        memset(domains, 0, (size_t)cx.ndomains * sizeof(const char *));
        memset(domain_names, 0, (size_t)cx.ndomains * sizeof(const char *));
        memset(domain_manifest, 0, cx.ndomains);
        memset(manifest_unit, 0, (size_t)cx.ndomains * sizeof(uint32_t));
    }
    module_tables_reset(); // (module.c's tables name the units and symbols emptied here)
    audit_reset();         // (--audit's records, of those symbols)
    memset(&cx, 0, sizeof(cx)); // (the command line's options are `opt`, kept)
    cx.units = units;
    cx.domains = domains;
    cx.domain_names = domain_names;
    cx.domain_manifest = domain_manifest;
    cx.manifest_unit = manifest_unit;
    cx.ok = 1;
    for (int i = 0; i < REGION__COUNT; i++)
    {
        cx.regions[i] = regions[i];
        cx.regions[i].used = 0;
    }
}

void arena_drop(void)
{
    for (int i = 0; i < REGION__COUNT; i++)
    {
        Region *r = &cx.regions[i];
        if (r->base && !r->shared)
        {
            munmap(r->base, r->reserved); // (a slice of the shared page goes with the page)
        }
        *r = (Region){0};
    }
    if (shared_page)
    {
        munmap(shared_page, SHARED_PAGE);
        shared_page = NULL;
    }
    space_dropped = space != NULL; // its regions are gone: later ones are reserved on their own
}

uint64_t clock_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

Span span_now;
static uint64_t span_ns[SPAN__COUNT], span_from, span_main;
static uint32_t span_times[SPAN__COUNT];
static uint64_t span_first_run; // when the program was first entered

Span span_switch(Span to)
{
    uint64_t now = clock_ns();
    Span was = span_now;
    span_ns[was] += now - span_from;
    span_from = now;
    span_now = to;
    span_times[to]++;
    if (to == SPAN_RUN && !span_first_run)
    {
        span_first_run = now;
    }
    return was;
}

void span_start(uint64_t at)
{
    span_main = span_from = at;
}

// One line each: `span NAME NANOSECONDS TIMES-ENTERED`, then `at NAME MOMENT`, on the system's
// monotonic clock, which the process that started this one can read too (tools/spans.py).
void span_print(void)
{
    static const char *const names[SPAN__COUNT] = {"driver", "read",  "parse", "check", "vm",     "lower", "optimize", "emit",
                                                   "cache",  "cc",    "load",  "protect", "thread", "run",   "publish"};
    span_switch(SPAN_DRIVER);
    uint64_t end = span_from;
    for (int i = 0; i < SPAN__COUNT; i++)
    {
        fprintf(stderr, "span %s %llu %u\n", names[i], (unsigned long long)span_ns[i], span_times[i]);
    }
    fprintf(stderr, "at main %llu\nat program %llu\nat end %llu\n", (unsigned long long)span_main,
            (unsigned long long)span_first_run, (unsigned long long)end);
    // what the system counted for this process (Linux; elsewhere there is nothing to read). Its peak
    // memory is read here because a parent's count of a child starts with the parent's own.
    static const struct
    {
        const char *file, *field, *as;
    } counts[] = {{"/proc/self/status", "VmHWM:", "peak_kb"}, {"/proc/self/io", "rchar:", "read"}, {"/proc/self/io", "wchar:", "written"}};
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
    {
        FILE *f = fopen(counts[i].file, "r");
        char line[256];
        while (f && fgets(line, sizeof(line), f))
        {
            size_t n = strlen(counts[i].field);
            if (strncmp(line, counts[i].field, n) == 0)
            {
                fprintf(stderr, "used %s %llu\n", counts[i].as, strtoull(line + n, NULL, 10));
            }
        }
        if (f)
        {
            fclose(f);
        }
    }
}

void diag_vat(Unit *u, uint32_t tok, const char *level, const char *fmt, va_list ap)
{
    diag_vtok(u, TOK(u, tok), level, fmt, ap);
}

// The same, at a token held by value: for a report made after the token's body was freed (the
// token points into the source, which lives to the end).
void diag_tok(Unit *u, const Token *t, const char *level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag_vtok(u, t, level, fmt, ap);
    va_end(ap);
}

void diag_again(void)
{
    diag_redo = DIAG_REDO_LITERALS;
    cx.errors++;
    cx.ok = 0;
}

void diag_vtok(Unit *u, const Token *t, const char *level, const char *fmt, va_list ap)
{
    if (cx.quiet)
    {
        cx.quiet_errors += level[0] == 'e';
        return;
    }
    if (level[0] == 'w' && (!opt.warn || diag_quiet_warnings)) // kept for --warn (and, later, the build's setting)
    {
        cx.warnings++;
        return;
    }
    if (level[0] == 'e' && !cx.errors && opt.put_back)
    {
        // With every body checked the reports may say more (where a call is), in their own order:
        // the program is compiled again with none put back (main.c), and that one reports.
        uint32_t checked, back;
        codegen_body_counts(&checked, &back);
        diag_redo = back != 0;
    }
    if (diag_redo)
    {
        u->errors += level[0] == 'e';
        cx.errors += level[0] == 'e';
        cx.ok = 0;
        return;
    }

    // After MAX_REPORTED errors the rest are counted but not printed: a mistake repeated
    // across a large file should not bury the first reports or cost seconds of output.
    if (level[0] == 'e' && cx.errors >= MAX_REPORTED)
    {
        u->errors++;
        cx.errors++;
        cx.ok = 0;
        return;
    }

    int line, col;
    source_pos(u->src, TSTART(t), &line, &col);

    fprintf(COMPILE_ERR, "\n%s [%s:%d:%d]: ", level, u->path, line, col);
    vfprintf(COMPILE_ERR, fmt, ap);
    fputc('\n', COMPILE_ERR);

    // Whole source line for context: the token points straight into the source buffer.
    const char *line_start = TSTART(t);
    while (line_start > u->src && line_start[-1] != '\n')
    {
        line_start--;
    }
    const char *line_end = TSTART(t);
    while (*line_end && *line_end != '\n')
    {
        line_end++;
    }
    // The caret line is built in memory and written once: tabs stay tabs so it lines up.
    char caret[256];
    size_t n = 0;
    fprintf(COMPILE_ERR, "%4d | %.*s\n     | ", line, (int)(line_end - line_start), line_start);
    for (const char *c = line_start; c < TSTART(t); c++)
    {
        if (n == sizeof(caret) - 2) // a very long line: write what is built and go on
        {
            fwrite(caret, 1, n, COMPILE_ERR);
            n = 0;
        }
        caret[n++] = *c == '\t' ? '\t' : ' ';
    }
    caret[n++] = '^';
    caret[n++] = '\n';
    fwrite(caret, 1, n, COMPILE_ERR);

    if (level[0] == 'e')
    {
        u->errors++;
        cx.errors++;
        cx.ok = 0;
    }
}

void diag_at(Unit *u, uint32_t tok, const char *level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag_vat(u, tok, level, fmt, ap);
    va_end(ap);
}
