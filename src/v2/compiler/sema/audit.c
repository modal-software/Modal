// audit.c (v2): `--audit`, what a program depends on and where it can stop (std.md §12).
//
// Nothing here runs in a normal compile: every hook returns at once unless opt.audit is set, and
// the report is made only of what the compiler knows anyway.
//   - dependencies: each use of a member of another domain (check.c note_use, module.c may_see)
//   - reach: the calls in each function's final MIR, followed from main
//   - stops at run time: the MIR_TRAPs left after optimization (a guard the compiler could not
//     prove away), with the place and the reason the trap's message carries
//   - the stack: a function that calls itself not as a tail call takes a frame per turn
//   - the system: the writes each function makes
#include "v2/compiler/cx.h"
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/syntax/scanner.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    SymId member;
    uint32_t domain; // the domain that uses it
} Use;

typedef struct
{
    SymId from, to;
} Edge;

typedef struct
{
    SymId fn;
    char *text; // "path:line:col: reason"
} Stop;

static struct
{
    Use *uses;
    size_t nuses, cuses;
    Edge *edges;
    size_t nedges, cedges;
    Stop *stops;
    size_t nstops, cstops;
    SymId *self_calls; // functions that call themselves not as a tail call
    size_t nself, cself;
    SymId *writers;
    uint32_t *writes;
    size_t nwriters, cwriters;
    SymId *lowered;
    size_t nlowered, clowered;
    SymId *ran; // functions the compiler ran (module-level values, asserts)
    size_t nran, cran;
    char **bounds; // "path:line:col: ..." per boundary (guards.md §5): what an error gives back
    size_t nbounds, cbounds;
} A;

#define PUSH(arr, n, cap, value)                                                                   \
    do                                                                                             \
    {                                                                                              \
        if ((n) == (cap))                                                                          \
        {                                                                                          \
            (cap) = (cap) ? (cap) * 2 : 64;                                                        \
            (arr) = realloc((arr), (cap) * sizeof(*(arr)));                                        \
        }                                                                                          \
        (arr)[(n)++] = (value);                                                                    \
    } while (0)

// A program compiled again (main.c): what the last compilation recorded is of its symbols.
void audit_reset(void)
{
    for (size_t i = 0; i < A.nstops; i++)
    {
        free(A.stops[i].text);
    }
    for (size_t i = 0; i < A.nbounds; i++)
    {
        free(A.bounds[i]);
    }
    A.nuses = A.nedges = A.nstops = A.nself = A.nwriters = A.nlowered = A.nran = A.nbounds = 0;
}

void audit_use(SymId member, uint32_t domain)
{
    if (!opt.audit)
    {
        return;
    }
    for (size_t i = A.nuses; i > 0 && i + 16 > A.nuses; i--) // the same use, just before: once
    {
        if (A.uses[i - 1].member == member && A.uses[i - 1].domain == domain)
        {
            return;
        }
    }
    PUSH(A.uses, A.nuses, A.cuses, ((Use){member, domain}));
}

void audit_call(SymId from, SymId to)
{
    if (!opt.audit || !from)
    {
        return;
    }
    for (size_t i = A.nedges; i > 0 && i + 16 > A.nedges; i--)
    {
        if (A.edges[i - 1].from == from && A.edges[i - 1].to == to)
        {
            return;
        }
    }
    PUSH(A.edges, A.nedges, A.cedges, ((Edge){from, to}));
}

void audit_boundary(Unit *u, uint32_t tok, const char *text)
{
    if (!opt.audit)
    {
        return;
    }
    int line, col;
    source_pos(u->src, TSTART(TOK(u, tok)), &line, &col);
    char buf[700];
    snprintf(buf, sizeof(buf), "%s:%d:%d: %s", u->path, line, col, text);
    char *copy = strdup(buf);
    PUSH(A.bounds, A.nbounds, A.cbounds, copy);
}

void audit_comptime(SymId fn)
{
    if (!opt.audit)
    {
        return;
    }
    for (size_t i = 0; i < A.nran; i++)
    {
        if (A.ran[i] == fn)
        {
            return;
        }
    }
    PUSH(A.ran, A.nran, A.cran, fn);
}

// The text a slot holds, when an MIR_STR before instruction `at` made it.
static const MirString *string_of(const MirFunc *f, size_t at, MirSlot s)
{
    for (size_t i = at; i > 0; i--)
    {
        const MirInst *in = &f->code[i - 1];
        if (in->op == MIR_STR && in->d == s)
        {
            return &f->strings[in->imm];
        }
    }
    return NULL;
}

static int same_function(SymId a, SymId b)
{
    if (a == b)
    {
        return 1;
    }
    int la, lb;
    const char *na = symbol_name(a, &la), *nb = symbol_name(b, &lb);
    return SYM(a)->kind == SYM_METHOD && SYM(b)->kind == SYM_METHOD && SYM(a)->owner == SYM(b)->owner &&
           SYM(a)->unit == SYM(b)->unit && la == lb && memcmp(na, nb, (size_t)la) == 0; // clauses
}

void audit_function(const MirFunc *f)
{
    if (!opt.audit || !f->sym)
    {
        return;
    }
    PUSH(A.lowered, A.nlowered, A.clowered, f->sym);
    char msg[700];
    size_t len = 0;
    uint32_t writes = 0;
    int self_call = 0;
    for (size_t i = 0; i < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->op == MIR_CALL && in->sub != MIR_CALL_SYS)
        {
            SymId to = (SymId)in->imm;
            audit_call(f->sym, to);
            self_call |= in->sub != MIR_CALL_TAIL && same_function(f->sym, to);
        }
        else if (in->op == MIR_WRITE)
        {
            writes++;
        }
        else if (in->op == MIR_TRAP)
        {
            const MirString *s = string_of(f, i, in->a);
            size_t n = s ? s->len : 3;
            if (len + n >= sizeof(msg))
            {
                n = sizeof(msg) - 1 - len;
            }
            memcpy(msg + len, s ? (const char *)s->bytes : "...", n);
            len += n;
            if (in->sub == MIR_TRAP_PART)
            {
                continue;
            }
            while (len && (msg[len - 1] == '\n' || msg[len - 1] == ' '))
            {
                len--;
            }
            msg[len] = 0;
            PUSH(A.stops, A.nstops, A.cstops, ((Stop){f->sym, strdup(msg)}));
            len = 0;
        }
    }
    if (self_call)
    {
        PUSH(A.self_calls, A.nself, A.cself, f->sym);
    }
    if (writes)
    {
        if (A.nwriters == A.cwriters)
        {
            A.cwriters = A.cwriters ? A.cwriters * 2 : 64;
            A.writers = realloc(A.writers, A.cwriters * sizeof(*A.writers));
            A.writes = realloc(A.writes, A.cwriters * sizeof(*A.writes));
        }
        A.writers[A.nwriters] = f->sym;
        A.writes[A.nwriters++] = writes;
    }
}

static const char *where(SymId s, char *buf, size_t size)
{
    const Unit *u = &cx.units[SYM(s)->unit];
    int line = 0, col = 0;
    source_pos(u->src, TSTART(TOK(u, SYM(s)->tok)), &line, &col);
    snprintf(buf, size, "%s:%d", u->path, line);
    return buf;
}

static void print_name(SymId s)
{
    int len;
    const char *name = symbol_name(s, &len);
    if (SYM(s)->owner)
    {
        int olen;
        const char *owner = symbol_name(SYM(s)->owner, &olen);
        printf("%.*s.", olen, owner);
    }
    printf("%.*s", len, name);
}

static int ran_by_compiler(SymId s)
{
    for (size_t i = 0; i < A.nran; i++)
    {
        if (same_function(A.ran[i], s))
        {
            return 1;
        }
    }
    return 0;
}

static int is_std(const Unit *u)
{
    return opt.std_dir && strcmp(cx.domains[u->domain], opt.std_dir) == 0;
}

static int by_domain_then_member(const void *a, const void *b)
{
    const Use *x = a, *y = b;
    uint32_t dx = cx.units[SYM(x->member)->unit].domain, dy = cx.units[SYM(y->member)->unit].domain;
    if (x->domain != y->domain)
    {
        return x->domain < y->domain ? -1 : 1;
    }
    if (dx != dy)
    {
        return dx < dy ? -1 : 1;
    }
    return x->member < y->member ? -1 : x->member > y->member;
}

void audit_print(void)
{
    char at[600];
    printf("== audit\n");

    // 1. Dependencies: domain -> domain, with what is used.
    printf("dependencies (what each domain uses of another; std.md §10: public by this use)\n");
    if (A.nuses) // (none: no array, and qsort is not given NULL)
    {
        qsort(A.uses, A.nuses, sizeof(*A.uses), by_domain_then_member);
    }
    size_t shown = 0;
    for (size_t i = 0; i < A.nuses; i++)
    {
        const Use *x = &A.uses[i];
        uint32_t to = cx.units[SYM(x->member)->unit].domain;
        if (i && x->member == A.uses[i - 1].member && x->domain == A.uses[i - 1].domain)
        {
            continue;
        }
        int first = !i || x->domain != A.uses[i - 1].domain ||
                    to != cx.units[SYM(A.uses[i - 1].member)->unit].domain;
        if (first)
        {
            printf("%s  %s -> %s:", shown ? "\n" : "", domain_name(x->domain), domain_name(to));
        }
        putchar(' ');
        print_name(x->member);
        shown++;
    }
    printf(shown ? "\n" : "  none\n");

    // 1b. Effects across domains (study C3): what the functions a domain is called through do.
    // A limit in build.modal refuses more; without one, this is where a new effect shows.
    printf("effects each domain brings in (its functions called from outside it; build.modal can limit them)\n");
    {
        static const char *const names[] = {"prints", "device", "global", "error", "stops", "allocates", "system"};
        static const int bits[] = {EFFECT_PRINTS, EFFECT_DEVICE, EFFECT_GLOBAL, EFFECT_ERROR, EFFECT_STOPS,
                                   EFFECT_ALLOCATES, EFFECT_SYSTEM};
        size_t listed = 0;
        for (uint32_t d = 0; d < cx.ndomains; d++)
        {
            size_t at = 0;
            SymId caller, callee;
            int fx = 0, calls = 0;
            while (sema_call_into(d, &at, &caller, &callee))
            {
                int e = cx.units[SYM(caller)->unit].is_build ? -1 : sema_effects(callee);
                if (e >= 0)
                {
                    fx |= e;
                    calls = 1;
                }
            }
            if (!calls)
            {
                continue;
            }
            printf("  %s:", domain_name(d));
            const char *sep = " ";
            for (int k = 0; k < 7; k++)
            {
                if (fx & bits[k])
                {
                    printf("%s%s", sep, names[k]);
                    sep = ", ";
                }
            }
            if (!fx)
            {
                printf(" none");
            }
            int limit = module_domain_limit(d);
            if (limit < 0)
            {
                printf("  (no limit)\n");
                listed++;
                continue;
            }
            printf("  (limit:");
            sep = " ";
            for (int k = 0; k < 7; k++)
            {
                if (limit & bits[k])
                {
                    printf("%s%s", sep, names[k]);
                    sep = ", ";
                }
            }
            printf("%s)\n", limit ? "" : " none");
            listed++;
        }
        if (!listed)
        {
            printf("  none\n");
        }
    }

    // 2. Reach: from main through the calls. What is not reached is not in the program.
    SymId root = 0;
    for (size_t i = 0; i < A.nlowered; i++)
    {
        int len;
        const char *name = symbol_name(A.lowered[i], &len);
        if (SYM(A.lowered[i])->unit == 0 && !SYM(A.lowered[i])->owner && len == 4 && memcmp(name, "main", 4) == 0)
        {
            root = A.lowered[i];
        }
    }
    uint8_t *reached = calloc(cx.syms.size + 1, 1);
    SymId *work = malloc((cx.syms.size + 1) * sizeof(SymId));
    size_t nwork = 0;
    if (root)
    {
        reached[root] = 1;
        work[nwork++] = root;
    }
    while (nwork)
    {
        SymId s = work[--nwork];
        for (size_t i = 0; i < A.nedges; i++)
        {
            if (A.edges[i].to < cx.syms.size && !reached[A.edges[i].to] && same_function(A.edges[i].from, s))
            {
                reached[A.edges[i].to] = 1;
                work[nwork++] = A.edges[i].to;
            }
        }
        // the other clauses of a reached function are reached with it
        for (size_t i = 0; i < A.nlowered; i++)
        {
            if (!reached[A.lowered[i]] && same_function(A.lowered[i], s))
            {
                reached[A.lowered[i]] = 1;
                work[nwork++] = A.lowered[i];
            }
        }
    }
    printf("not reached from main (left out of the program)\n");
    size_t unreached = 0;
    SymId last = 0;
    for (SymId s = 1; root && s < cx.syms.size; s++)
    {
        const Symbol *sym = SYM(s);
        const Unit *u = &cx.units[sym->unit];
        if (sym->kind != SYM_METHOD || (sym->flags & SYM_F_LITERAL) || reached[s] || u->is_manifest || is_std(u) ||
            u->provided || ran_by_compiler(s) || (last && same_function(last, s)))
        {
            continue;
        }
        last = s;
        printf("  %s  ", where(s, at, sizeof(at)));
        print_name(s);
        putchar('\n');
        unreached++;
    }
    if (!root)
    {
        printf("  (no main: every function is kept)\n");
    }
    else if (!unreached)
    {
        printf("  none\n");
    }
    printf("run only while compiling (not in the program)\n");
    last = 0;
    size_t ran = 0;
    for (SymId s = 1; s < cx.syms.size; s++)
    {
        if (!ran_by_compiler(s) || (root && reached[s]) || (last && same_function(last, s)) ||
            is_std(&cx.units[SYM(s)->unit]))
        {
            continue;
        }
        last = s;
        printf("  %s  ", where(s, at, sizeof(at)));
        print_name(s);
        putchar('\n');
        ran++;
    }
    if (!ran)
    {
        printf("  none\n");
    }

    // 3. Where the program can stop: each guard left in the code.
    size_t nstops = 0;
    for (size_t i = 0; i < A.nstops; i++)
    {
        int keep = !(A.stops[i].fn < cx.syms.size && root && !reached[A.stops[i].fn]) &&
                   !is_std(&cx.units[SYM(A.stops[i].fn)->unit]); // std's own: each caller's copy is listed
        for (size_t j = 0; keep && j < i; j++)
        {
            keep = A.stops[j].text == NULL || strcmp(A.stops[j].text, A.stops[i].text) != 0;
        }
        if (!keep)
        {
            free(A.stops[i].text);
            A.stops[i].text = NULL;
            continue;
        }
        nstops++;
    }
    printf("can stop at run time (%zu guard%s the compiler could not prove away)\n", nstops,
           nstops == 1 ? "" : "s");
    for (size_t i = 0; i < A.nstops; i++)
    {
        if (!A.stops[i].text)
        {
            continue;
        }
        printf("  %s  (in ", A.stops[i].text);
        print_name(A.stops[i].fn);
        printf(")\n");
    }
    if (!nstops)
    {
        printf("  none\n");
    }

    // 3b. Boundaries: `n, e := f()`, and whether an error gives the arena back.
    printf("boundaries (n, e := f(): a panic below comes back; the arena on an error)\n");
    for (size_t i = 0; i < A.nbounds; i++)
    {
        printf("  %s\n", A.bounds[i]);
    }
    if (!A.nbounds)
    {
        printf("  none\n");
    }

    // 4. The stack: recursion that takes a frame per turn.
    printf("recursion that grows the stack (a call to itself that is not a tail call)\n");
    size_t grows = 0;
    for (size_t i = 0; i < A.nself; i++)
    {
        if ((i && same_function(A.self_calls[i], A.self_calls[i - 1])) || (root && !reached[A.self_calls[i]]))
        {
            continue;
        }
        printf("  %s  ", where(A.self_calls[i], at, sizeof(at)));
        print_name(A.self_calls[i]);
        putchar('\n');
        grows++;
    }
    if (!grows)
    {
        printf("  none\n");
    }

    // 5. Fields with no bytes (std.md §10): what the program does with them, read from its tokens.
    printf("fields with no bytes (nothing reads them, or they are always one constant)\n");
    size_t gone = 0;
    for (SymId f = 1; f < cx.syms.size; f++)
    {
        const Symbol *sym = SYM(f);
        uint64_t v = 0;
        if (sym->kind != SYM_FIELD || !sym->owner || is_std(&cx.units[sym->unit]) ||
            cx.units[sym->unit].is_manifest)
        {
            continue;
        }
        int use = layout_field_use(f, &v);
        if (use == FIELD_KEPT)
        {
            continue;
        }
        printf("  %s  ", where(f, at, sizeof(at)));
        print_name(f);
        if (use == FIELD_UNREAD)
        {
            printf("  never read: its writes are dropped\n");
        }
        else
        {
            printf("  always %lld: its reads are the constant\n", (long long)v);
        }
        gone++;
    }
    if (!gone)
    {
        printf("  none\n");
    }

    // 6. The system: who writes.
    printf("system interface (write)\n");
    for (size_t i = 0; i < A.nwriters; i++)
    {
        printf("  %s  ", A.writers[i] < cx.syms.size ? where(A.writers[i], at, sizeof(at)) : "?");
        print_name(A.writers[i]);
        printf("  %u write%s\n", A.writes[i], A.writes[i] == 1 ? "" : "s");
    }
    if (!A.nwriters)
    {
        printf("  none\n");
    }
    free(reached);
    free(work);
}
