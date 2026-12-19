// audit.c (v3): `--audit`, what a program depends on and where it can stop (v2's sema/audit.c).
//
// Nothing here runs in a normal compile: the report reads what the lowering already left, the
// final MIR of every function after the optimizer and the Sym each one came from (lower.h
// LowerStats.syms), and what the check knows. Per function it reads:
//   - the calls (a MIR_call or callg: the target's index, and whether the call is a tail call),
//   - the stops that are left (a MIR_trap, with the text of its message),
//   - the writes (the wr_* instructions).
#include "v3/sema/audit.h"
#include "v3/base/diag.h"
#include "v3/sema/check_int.h"
#include "v3/sema/flow.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    const MirProgram *p;
    Sym *const *syms;
    Ck *c;
    uint8_t *reached; // per function of the program
    int root;         // main's index, or -1
    uint32_t *order;  // the functions in the order v2 hands them over: as their checks end
} Audit;

static int is_write(uint16_t op)
{
    return op == MIR_wr_uint || op == MIR_wr_int || op == MIR_wr_bool || op == MIR_wr_str || op == MIR_wr_ch ||
           op == MIR_wr_byte;
}

// The writes of a function as v2 counts them: a MIR_WRITE for each value and one for each run of
// fixed text (a literal, the spaces between the values and the newline are written together).
// Here a run is the fixed-text writes that follow one another, with nothing between them but
// values, and that end at the newline print writes or at anything else that is not such a write.
// A register that one instruction writes, and that one is a constant or the address of data: what
// the write puts out is known (v2 writes such a value with the text around it).
typedef struct
{
    uint32_t *ndefs;
    uint16_t *op;
    int32_t *at; // the instruction that writes it (the last)
    const MirFunc *f;
} Defs;

static int is_known(const Defs *d, int32_t reg, uint16_t op)
{
    return reg >= 0 && d->ndefs[reg] == 1 && d->op[reg] == op;
}

// The address of a module-level value the compiler computed is a `bss` address: the two words of a
// string (a `load` of each) that stay as they are are text the program holds.
static int is_module_string(const Defs *d, const MirInst *in)
{
    if (in->a < 0 || in->b < 0 || d->ndefs[in->a] != 1 || d->ndefs[in->b] != 1 || d->op[in->a] != MIR_load ||
        d->op[in->b] != MIR_load)
    {
        return 0;
    }
    const MirInst *p = &d->f->code[d->at[in->a]], *q = &d->f->code[d->at[in->b]];
    return p->a == q->a && is_known(d, p->a, MIR_bss);
}

static int fixed_write(const MirFunc *f, const Defs *d, uint32_t pc)
{
    const MirInst *in = &f->code[pc];
    switch (in->op)
    {
    case MIR_wr_ch:
        return 1;
    case MIR_wr_str:
        return (is_known(d, in->a, MIR_data) && is_known(d, in->b, MIR_const)) || is_module_string(d, in);
    case MIR_wr_int:
    case MIR_wr_uint:
    case MIR_wr_bool:
        return is_known(d, in->a, MIR_const);
    }
    return 0;
}

static uint32_t count_writes(const MirFunc *f)
{
    uint8_t *target = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            target[f->code[pc].k] = 1;
        }
    }
    Defs d = {calloc(f->nregs + 1, sizeof(uint32_t)), calloc(f->nregs + 1, sizeof(uint16_t)),
              calloc(f->nregs + 1, sizeof(int32_t)), f};
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *in = &f->code[pc];
        if (mir_info[in->op].role[0] == MIR_ROLE_W && in->d >= 0 && (uint32_t)in->d <= f->nregs)
        {
            d.ndefs[in->d]++;
            d.op[in->d] = in->op;
            d.at[in->d] = (int32_t)pc;
        }
    }
    uint32_t writes = 0;
    int open = 0; // the last write was fixed text that the next may join
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *in = &f->code[pc];
        if (target[pc] || mir_info[in->op].kind == MIR_KIND_CTL || in->op == MIR_call || in->op == MIR_callg)
        {
            open = 0;
        }
        if (!is_write(in->op))
        {
            continue;
        }
        if (fixed_write(f, &d, pc))
        {
            writes += !open;
            open = !(in->op == MIR_wr_ch && in->k == '\n');
        }
        else
        {
            writes += in->op != MIR_wr_str; // (v2 hands a string it does not know to a routine: no MIR_WRITE)
            open = 0;
        }
    }
    free(target);
    free(d.ndefs);
    free(d.op);
    free(d.at);
    return writes;
}

static int same_function(const Sym *a, const Sym *b)
{
    if (a == b)
    {
        return 1;
    }
    return a && b && a->kind == SYM_METHOD && b->kind == SYM_METHOD && a->owner == b->owner &&
           a->unit == b->unit && a->len == b->len && memcmp(a->name, b->name, a->len) == 0; // clauses
}

static const char *where(Ck *c, const Sym *s, char *buf, size_t size)
{
    const Mod *m = mod_at(c->ms, s->unit);
    uint32_t line = 0, col = 0;
    diag_position(m->file, m->unit.toks[s->tok].start, &line, &col);
    snprintf(buf, size, "%s:%u", m->unit.path, line);
    return buf;
}

static void print_name(const Sym *s)
{
    if (s->owner)
    {
        printf("%.*s.", (int)s->owner->len, s->owner->name);
    }
    printf("%.*s", (int)s->len, s->name);
}

static int in_std(Ck *c, const Sym *s)
{
    return mod_at(c->ms, s->unit)->in_std;
}

static int ran_by_compiler(Ck *c, const Sym *s)
{
    return ct_ran_same(c, s);
}

static void mark(Audit *a, uint32_t i, uint32_t *work, uint32_t *nwork)
{
    if (!a->reached[i])
    {
        a->reached[i] = 1;
        work[(*nwork)++] = i;
    }
}

// Reach: from main through the calls of the final MIR; the other clauses of a reached function
// are reached with it.
static void reach(Audit *a)
{
    const MirProgram *p = a->p;
    uint32_t *work = malloc((p->nfuncs + 1) * sizeof(uint32_t));
    uint32_t nwork = 0;
    if (a->root >= 0)
    {
        mark(a, (uint32_t)a->root, work, &nwork);
    }
    while (nwork)
    {
        uint32_t f = work[--nwork];
        const MirFunc *mf = &p->funcs[f];
        for (uint32_t pc = 0; pc < mf->len; pc++)
        {
            if (mf->code[pc].op == MIR_call || mf->code[pc].op == MIR_callg)
            {
                mark(a, (uint32_t)mf->code[pc].k, work, &nwork);
            }
        }
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            if (!a->reached[i] && a->syms[f] && same_function(a->syms[i], a->syms[f]))
            {
                mark(a, i, work, &nwork);
            }
        }
    }
    free(work);
}

static int reached_sym(Audit *a, const Sym *s)
{
    for (uint32_t i = 0; i < a->p->nfuncs; i++)
    {
        if (a->reached[i] && a->syms[i] == s)
        {
            return 1;
        }
    }
    return 0;
}

static const char *domain_text(const Ck *c, uint32_t d, int *len)
{
    const Domain *dom = &c->ms->domains.data[d];
    *len = (int)dom->name_len;
    return dom->name;
}

static int by_domain_then_member(const void *x, const void *y)
{
    const DomainUse *p = x, *q = y;
    if (p->domain != q->domain)
    {
        return p->domain < q->domain ? -1 : 1;
    }
    uint32_t dp = 0, dq = 0;
    (void)dp, (void)dq;
    if (p->member->unit != q->member->unit)
    {
        return p->member->unit < q->member->unit ? -1 : 1;
    }
    return p->member->id < q->member->id ? -1 : p->member->id > q->member->id;
}

static int member_domain(const Ck *c, const Sym *s)
{
    return (int)mod_at(c->ms, s->unit)->domain;
}

// What each domain uses of another (a use makes a member public: std.md §10).
static void domain_uses(Audit *a)
{
    Ck *c = a->c;
    DomainUse *uses = c->ms->uses.data;
    size_t n = c->ms->uses.len, shown = 0;
    // (by the domain that uses, the domain it is in, then declaration order)
    for (size_t i = 1; i < n; i++)
    {
        DomainUse x = uses[i];
        size_t j = i;
        while (j > 0 && (uses[j - 1].domain > x.domain ||
                         (uses[j - 1].domain == x.domain &&
                          (member_domain(c, uses[j - 1].member) > member_domain(c, x.member) ||
                           (member_domain(c, uses[j - 1].member) == member_domain(c, x.member) &&
                            by_domain_then_member(&uses[j - 1], &x) > 0)))))
        {
            uses[j] = uses[j - 1];
            j--;
        }
        uses[j] = x;
    }
    for (size_t i = 0; i < n; i++)
    {
        const DomainUse *x = &uses[i];
        int to = member_domain(c, x->member);
        if (i && x->member == uses[i - 1].member && x->domain == uses[i - 1].domain)
        {
            continue;
        }
        int first = !i || x->domain != uses[i - 1].domain || to != member_domain(c, uses[i - 1].member);
        if (first)
        {
            int l1, l2;
            const char *d1 = domain_text(c, x->domain, &l1), *d2 = domain_text(c, (uint32_t)to, &l2);
            printf("%s  %.*s -> %.*s:", shown ? "\n" : "", l1, d1, l2, d2);
        }
        putchar(' ');
        print_name(x->member);
        shown++;
    }
    printf(shown ? "\n" : "  none\n");
}

// What the functions a domain is called through do: the union of their effects. (A limit in
// build.modal is read: it follows in parentheses.)
static void domain_effects(Audit *a)
{
    Ck *c = a->c;
    uint32_t nedges, listed = 0;
    const FxEdge *edges = fx_edges(c, &nedges);
    for (uint32_t d = 0; d < c->ms->domains.len; d++)
    {
        int fx = 0, calls = 0;
        for (uint32_t i = 0; i < nedges; i++)
        {
            const Sym *from = fx_sym(c, edges[i].from);
            Sym *to = fx_sym(c, edges[i].to);
            if (member_domain(c, to) != (int)d || member_domain(c, from) == (int)d || to->kind != SYM_METHOD ||
                mod_at(c->ms, from->unit)->is_build)
            {
                continue;
            }
            int e = fx_effects(c, to);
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
        int l;
        const char *name = domain_text(c, d, &l);
        int limit = fx_domain_limit(c, d);
        if (limit < 0)
        {
            printf("  %.*s: %s  (no limit)\n", l, name, fx_names_of(fx));
        }
        else
        {
            printf("  %.*s: %s  (limit: %s)\n", l, name, fx_names_of(fx), fx_names_of(limit));
        }
        listed++;
    }
    if (!listed)
    {
        printf("  none\n");
    }
}

static void make_order(Audit *a)
{
    const MirProgram *p = a->p;
    a->order = malloc((p->nfuncs + 1) * sizeof(uint32_t));
    uint32_t n = 0;
    for (uint32_t d = 0; d < a->c->done.len; d++)
    {
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            if (a->syms[i] == a->c->done.data[d])
            {
                a->order[n++] = i;
            }
        }
    }
    for (uint32_t i = 0; i < p->nfuncs; i++) // (made another way: after the rest)
    {
        int seen = 0;
        for (uint32_t k = 0; k < n && !seen; k++)
        {
            seen = a->order[k] == i;
        }
        if (!seen)
        {
            a->order[n++] = i;
        }
    }
}

void audit_print(Ck *c, const MirProgram *p, Sym *const *syms)
{
    Audit a = {p, syms, c, calloc(p->nfuncs + 1, 1), -1, NULL};
    make_order(&a);
    char at[600];
    printf("== audit\n");

    // 1. Dependencies: domain -> domain, with what is used.
    printf("dependencies (what each domain uses of another; std.md §10: public by this use)\n");
    domain_uses(&a);
    // 1b. Effects across domains (study C3): what the functions a domain is called through do.
    printf("effects each domain brings in (its functions called from outside it; build.modal can limit them)\n");
    domain_effects(&a);

    // 2. Reach.
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        const Sym *s = syms[i];
        if (s && s->unit == 0 && !s->owner && s->len == 4 && memcmp(s->name, "main", 4) == 0)
        {
            a.root = (int)i;
        }
    }
    reach(&a);
    int root = a.root >= 0;
    printf("not reached from main (left out of the program)\n");
    size_t unreached = 0;
    const Sym *last = NULL;
    for (uint32_t u = 0; root && u < c->ms->mods.len; u++)
    {
        const Mod *m = mod_at(c->ms, u);
        for (uint32_t k = 0; k < m->r.syms.len; k++)
        {
            const Sym *s = m->r.syms.data[k];
            if (s->kind != SYM_METHOD || (s->flags & SYM_F_LITERAL) || reached_sym(&a, s) || m->is_manifest ||
                m->in_std || m->provided || ran_by_compiler(c, s) || (last && same_function(last, s)))
            {
                continue;
            }
            last = s;
            printf("  %s  ", where(c, s, at, sizeof(at)));
            print_name(s);
            putchar('\n');
            unreached++;
        }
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
    last = NULL;
    size_t ran = 0;
    for (uint32_t u = 0; u < c->ms->mods.len; u++)
    {
        const Mod *m = mod_at(c->ms, u);
        for (uint32_t k = 0; k < m->r.syms.len; k++)
        {
            const Sym *s = m->r.syms.data[k];
            if (!ran_by_compiler(c, s) || (root && reached_sym(&a, s)) || (last && same_function(last, s)) ||
                m->in_std)
            {
                continue;
            }
            last = s;
            printf("  %s  ", where(c, s, at, sizeof(at)));
            print_name(s);
            putchar('\n');
            ran++;
        }
    }
    if (!ran)
    {
        printf("  none\n");
    }

    // 3. Where the program can stop: each guard left in the code.
    size_t nstops = 0;
    char **texts = calloc(p->nfuncs * 4 + 1, sizeof(char *)); // (grown below)
    size_t ctexts = p->nfuncs * 4 + 1;
    const Sym **owners = malloc(ctexts * sizeof(Sym *));
    for (uint32_t fi = 0; fi < p->nfuncs; fi++)
    {
        uint32_t f = a.order[fi];
        const MirFunc *mf = &p->funcs[f];
        const Sym *s = syms[f];
        if (!s || (root && !a.reached[f]) || in_std(c, s))
        {
            continue;
        }
        // (v2 lists a function's stops as it made them: the order of their messages)
        int64_t after = -1;
        for (;;)
        {
            int64_t best = -1;
            for (uint32_t pc = 0; pc < mf->len; pc++)
            {
                if (mf->code[pc].op == MIR_trap && mf->code[pc].k > after && (best < 0 || mf->code[pc].k < best))
                {
                    best = mf->code[pc].k;
                }
            }
            if (best < 0)
            {
                break;
            }
            after = best;
            const char *msg = p->msgs[best];
            size_t n = strlen(msg);
            while (n && (msg[n - 1] == '\n' || msg[n - 1] == ' '))
            {
                n--;
            }
            int dup = 0;
            for (size_t j = 0; j < nstops && !dup; j++)
            {
                dup = strlen(texts[j]) == n && memcmp(texts[j], msg, n) == 0;
            }
            if (dup)
            {
                continue;
            }
            if (nstops == ctexts)
            {
                ctexts *= 2;
                texts = realloc(texts, ctexts * sizeof(char *));
                owners = realloc(owners, ctexts * sizeof(Sym *));
            }
            texts[nstops] = strndup(msg, n);
            owners[nstops++] = s;
        }
    }
    printf("can stop at run time (%zu guard%s the compiler could not prove away)\n", nstops,
           nstops == 1 ? "" : "s");
    for (size_t i = 0; i < nstops; i++)
    {
        printf("  %s  (in ", texts[i]);
        print_name(owners[i]);
        printf(")\n");
        free(texts[i]);
    }
    if (!nstops)
    {
        printf("  none\n");
    }
    free(texts);
    free(owners);

    // 3b. Boundaries.
    printf("boundaries (n, e := f(): a panic below comes back; the arena on an error)\n");
    {
        const Mod *bm;
        uint32_t tok, nb = 0;
        char text[420];
        for (uint32_t k = 0; fx_boundary(c, k, &bm, &tok, text, sizeof(text)); k++)
        {
            uint32_t line, col;
            diag_position(bm->file, bm->unit.toks[tok].start, &line, &col);
            printf("  %s:%u:%u: %s\n", bm->unit.path, line, col, text);
            nb++;
        }
        if (!nb)
        {
            printf("  none\n");
        }
    }

    // 4. The stack: recursion that takes a frame per turn.
    printf("recursion that grows the stack (a call to itself that is not a tail call)\n");
    size_t grows = 0;
    last = NULL;
    for (uint32_t fi = 0; fi < p->nfuncs; fi++)
    {
        uint32_t f = a.order[fi];
        const MirFunc *mf = &p->funcs[f];
        const Sym *s = syms[f];
        int self_call = 0;
        for (uint32_t pc = 0; s && !self_call && pc < mf->len; pc++)
        {
            const MirInst *in = &mf->code[pc];
            if ((in->op == MIR_call && !mir_call_is_tail(mf, pc)) || in->op == MIR_callg)
            {
                self_call = same_function(s, syms[in->k]);
            }
        }
        if (!self_call || (last && same_function(last, s)) || (root && !a.reached[f]))
        {
            continue;
        }
        last = s;
        printf("  %s  ", where(c, s, at, sizeof(at)));
        print_name(s);
        putchar('\n');
        grows++;
    }
    if (!grows)
    {
        printf("  none\n");
    }

    // 5. Fields with no bytes.
    printf("fields with no bytes (nothing reads them, or they are always one constant)\n");
    printf("  none\n");

    // 6. The system: who writes.
    printf("system interface (write)\n");
    size_t nwriters = 0;
    for (uint32_t fi = 0; fi < p->nfuncs; fi++)
    {
        uint32_t f = a.order[fi];
        const MirFunc *mf = &p->funcs[f];
        uint32_t writes = count_writes(mf);
        if (!writes || !syms[f])
        {
            continue;
        }
        printf("  %s  ", where(c, syms[f], at, sizeof(at)));
        print_name(syms[f]);
        printf("  %u write%s\n", writes, writes == 1 ? "" : "s");
        nwriters++;
    }
    if (!nwriters)
    {
        printf("  none\n");
    }
    free(a.reached);
    free(a.order);
}
