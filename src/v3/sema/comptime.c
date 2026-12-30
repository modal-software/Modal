// comptime.c (v3): the compiler runs what the position says it runs (docs/comptime.md §1, docs/v3.md
// §3 item 1). A module-level initializer (`limit: u64 = fact(10)`) and a module-level statement
// (`assert(sizeof(header) == 16)`, `tables()`) are compile-time positions: the call is lowered to
// MIR, on demand, with what it reaches (mir/lower.c, lower_comptime), and run by the interpreter
// that has its program (mir/vm.c), with the budgets of build.modal (`comptime_steps`,
// `comptime_depth`) and the errors a running program would hit as compile errors. The value that
// comes back is kept as a constant fact: a number, or the bytes of a struct or a string, which the
// lowering of the program writes as data (typed_const).
//
// It runs once the bodies are checked (check_set), unit by unit in the order of the imports: the
// bodies the call reaches have their facts, and no body is checked twice.
#include "v3/sema/check_int.h"

#include "v3/base/diag.h"
#include "v3/mir/lower.h"
#include "v3/sema/typed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the values computed ------------------------------------------------------------------------

typedef struct
{
    const Sym *sym;
    TypedConst k;
} CtEntry;

struct CtStore
{
    CtEntry *tab; // open addressing by the symbol's address; a power of two
    uint32_t cap, used;
    VEC(const Sym *) ran; // the functions a run for a value reached (--sig says so under each)
    int unsure;           // (ct_unsure)
    int placed, typed;    // (ct_placed, ct_numbers_types)
    VEC(uint8_t) held; // what the programs wrote while the compiler ran them: the build's output
    uint32_t said;     // how much of it ct_release wrote (nothing is held after it)
};

static uint32_t slot_of(const Sym *s, uint32_t cap)
{
    return (uint32_t)(((uintptr_t)s >> 4) * 0x9E3779B1u) & (cap - 1);
}

static struct CtStore *store(Ck *c)
{
    if (!c->ct)
    {
        c->ct = REGION_ZNEW(CHECK, struct CtStore, 1);
    }
    return c->ct;
}

// The build's output is held until the compilation ends (v2 holds it too): the errors reach the
// error output as they are found, this reaches the output after them.
int ct_ran(const Ck *c, const Sym *fn)
{
    const struct CtStore *st = c->ct;
    for (size_t i = 0; st && i < st->ran.len; i++)
    {
        if (st->ran.data[i] == fn)
        {
            return 1;
        }
    }
    return 0;
}

// ... or one that is another clause of the same function (--audit says what only the compiler ran).
int ct_ran_same(const Ck *c, const Sym *fn)
{
    const struct CtStore *st = c->ct;
    for (size_t i = 0; st && i < st->ran.len; i++)
    {
        const Sym *r = st->ran.data[i];
        if (r == fn || (r->kind == SYM_METHOD && fn->kind == SYM_METHOD && r->owner == fn->owner &&
                        r->unit == fn->unit && r->len == fn->len && memcmp(r->name, fn->name, fn->len) == 0))
        {
            return 1;
        }
    }
    return 0;
}

static void note_ran(Ck *c, const LowerCt *lc)
{
    struct CtStore *st = store(c);
    for (uint32_t i = 0; i < lc->prog.nfuncs; i++)
    {
        if (lc->syms[i] && !ct_ran(c, lc->syms[i]))
        {
            VEC_PUSH(CHECK, &st->ran, lc->syms[i]);
        }
    }
}

int ct_unsure(const Ck *c)
{
    return c->ct && c->ct->unsure;
}

int ct_placed(const Ck *c)
{
    return c->ct && c->ct->placed;
}

int ct_numbers_types(const Ck *c)
{
    return c->ct && c->ct->typed;
}

void ct_release(Ck *c)
{
    struct CtStore *st = c->ct;
    if (st && st->held.len)
    {
        fwrite(st->held.data, 1, st->held.len, stdout);
        fflush(stdout);
        st->said = st->held.len;
        st->held.len = c->open ? st->held.len : 0; // (said at each answer)
    }
}

const uint8_t *ct_said(const Ck *c, size_t *n)
{
    *n = c->ct ? c->ct->said : 0;
    return c->ct ? c->ct->held.data : NULL;
}

static void ct_put(Ck *c, const Sym *s, const TypedConst *k)
{
    struct CtStore *st = store(c);
    if ((st->used + 1) * 2 > st->cap)
    {
        CtEntry *old = st->tab;
        uint32_t old_cap = st->cap;
        st->cap = old_cap ? old_cap * 2 : 64;
        st->tab = REGION_ZNEW(CHECK, CtEntry, st->cap);
        for (uint32_t i = 0; i < old_cap; i++)
        {
            if (old[i].sym)
            {
                uint32_t j = slot_of(old[i].sym, st->cap);
                while (st->tab[j].sym)
                {
                    j = (j + 1) & (st->cap - 1);
                }
                st->tab[j] = old[i];
            }
        }
    }
    uint32_t j = slot_of(s, st->cap);
    while (st->tab[j].sym && st->tab[j].sym != s)
    {
        j = (j + 1) & (st->cap - 1);
    }
    if (!st->tab[j].sym)
    {
        st->used++;
    }
    st->tab[j] = (CtEntry){s, *k};
}

int ct_find(const Ck *c, const Sym *s, TypedConst *out)
{
    const struct CtStore *st = c->ct;
    if (!st || !st->cap)
    {
        return 0;
    }
    for (uint32_t j = slot_of(s, st->cap); st->tab[j].sym; j = (j + 1) & (st->cap - 1))
    {
        if (st->tab[j].sym == s)
        {
            *out = st->tab[j].k;
            return 1;
        }
    }
    return 0;
}

// ---- one run ------------------------------------------------------------------------------------

typedef struct
{
    Ck *c;
    Typed *t;
    Mod *m;
    uint64_t steps;
    uint32_t depth;
} CtRun;

// What the program writes while the compiler runs it goes to the build's output, once the run ends
// (a run that is stopped writes what it wrote before).
typedef struct
{
    VEC(uint8_t) bytes;
} Journal;

static void journal_write(void *ctx, const uint8_t *bytes, size_t n)
{
    Journal *j = ctx;
    for (size_t i = 0; i < n; i++)
    {
        VEC_PUSH(&regions[REGION_LOWER], &j->bytes, bytes[i]);
    }
}

// A budget of build.modal (`comptime_steps := 100000`): a whole number bound in it.
static uint64_t build_int(Ck *c, const char *key, uint64_t fallback)
{
    for (uint32_t i = 0; i < c->ms->mods.len; i++)
    {
        Mod *b = mod_at(c->ms, i);
        if (!b->is_build || b->broken || !b->unit.root)
        {
            continue;
        }
        for (const Node *d = b->unit.root->Module.decls; d; d = d->next)
        {
            Exact e;
            if (d->kind == AST_Define && ck_tok_is(b, d->tok, key) &&
                d->Define.value->kind == AST_NumberLit && exact_value(c, b, d->Define.value, &e) &&
                e >= 0)
            {
                return (uint64_t)e;
            }
        }
    }
    return fallback;
}

uint64_t ct_steps(Ck *c)
{
    return build_int(c, "comptime_steps", 1000000);
}

uint64_t ct_depth(Ck *c)
{
    return build_int(c, "comptime_depth", 1000);
}

uint64_t ct_stack(Ck *c)
{
    return build_int(c, "stack", MIR_STACK);
}

uint64_t ct_fork_message(Ck *c)
{
    for (uint32_t i = 0; i < c->ms->mods.len; i++) // (`fork_message := "all"`)
    {
        const Mod *b = mod_at(c->ms, i);
        for (const Node *d = b->is_build && b->unit.root ? b->unit.root->Module.decls : NULL; d; d = d->next)
        {
            if (d->kind == AST_Define && ck_tok_is(b, d->tok, "fork_message") &&
                d->Define.value->kind == AST_StringLit)
            {
                return UINT64_MAX;
            }
        }
    }
    return build_int(c, "fork_message", 1024);
}

// Can a value of this type leave the compiler for the program? Numbers, bools, errors, strings, and
// structs of these can: their bytes are the same in both. A reference cannot (it would point into the
// compiler), nor can a device's registers. NULL: it can; else why not. *kind: 1 a number, 2 bytes.
static const char *portable(Ck *c, Typed *t, TypeId ty, int depth)
{
    if ((type_is_int(ty) && ty != T_INT_LIT) || ty == T_BOOL || ty == T_ERROR || ty == T_STR)
    {
        return NULL;
    }
    TypeKind k = type_kind(&c->ts, ty);
    if (k == T_STRUCT && depth < 16)
    {
        Sym *st = type_symbol(&c->ts, ty);
        if (st->flags & SYM_F_REGISTERS)
        {
            return "a block of device registers";
        }
        uint32_t n = typed_nfields(t, st);
        for (uint32_t i = 0; i < n; i++)
        {
            const char *why = portable(c, t, typed_field_type(t, st, i), depth + 1);
            if (why)
            {
                return why;
            }
        }
        return NULL;
    }
    if (k == T_PTR)
    {
        return "a reference (it would point into the compiler)";
    }
    return "a value of this type";
}

// The slices of a value of type `ty` that lies at byte `at` of `bytes`: each is a string the program
// has in its data (a literal), kept as text; its two words become zero.
typedef struct
{
    MirVm *vm;
    uint8_t *bytes; // the value, a copy
    VEC(TypedText) texts;
    int lost;
} Gather;

static void gather(Ck *c, Typed *t, Gather *g, TypeId ty, uint32_t at)
{
    if (ty == T_STR)
    {
        uint64_t ptr, len;
        memcpy(&ptr, g->bytes + at, 8);
        memcpy(&len, g->bytes + at + 8, 8);
        if (!ptr && !len)
        {
            return;
        }
        // a string the program holds in its data: not one that was in a frame of the run
        uint64_t data = (uint64_t)(uintptr_t)g->vm->mem, stack = (uint64_t)(uintptr_t)g->vm->stack;
        if (ptr < data || ptr > stack || len > stack - ptr)
        {
            g->lost = 1;
            return;
        }
        uint8_t *text = REGION_NEW(CHECK, uint8_t, len + 1);
        memcpy(text, (const void *)(uintptr_t)ptr, len);
        TypedText x = {at, (uint32_t)len, text};
        VEC_PUSH(CHECK, &g->texts, x);
        memset(g->bytes + at, 0, 16);
        return;
    }
    if (type_kind(&c->ts, ty) == T_STRUCT)
    {
        Sym *st = type_symbol(&c->ts, ty);
        uint32_t n = typed_nfields(t, st);
        for (uint32_t i = 0; i < n; i++)
        {
            gather(c, t, g, typed_field_type(t, st, i), at + typed_field_offset(t, st, i));
        }
    }
}

// The reason a stopped run gives, in the words of the error.
static const char *stop_reason(CtRun *r, const LowerCt *lc, const MirVm *vm, uint32_t *tok_unused)
{
    (void)tok_unused;
    char *buf = REGION_NEW(CHECK, char, 600);
    const Sym *at = vm->at_fn < lc->prog.nfuncs ? lc->syms[vm->at_fn] : NULL;
    char name[120] = "";
    if (at)
    {
        snprintf(name, sizeof(name), "'%.*s' ", (int)(at->len > 100 ? 100 : at->len), at->name);
    }
    switch (vm->stop)
    {
    case MVM_STEPS:
        snprintf(buf, 600,
                 "takes more steps than comptime_steps = %llu (build.modal) allows: it was in %s",
                 (unsigned long long)r->steps, at ? name : "its expression");
        break;
    case MVM_DEPTH:
        snprintf(buf, 600,
                 "calls nest deeper than comptime_depth = %u (build.modal) allows: it was in %s",
                 r->depth, at ? name : "its expression");
        break;
    case MVM_MEMORY:
        snprintf(buf, 600, "%sreads or writes memory the compiler does not have", name);
        break;
    case MVM_STACK:
        snprintf(buf, 600, "%suses more value stack than the compiler gives it", name);
        break;
    case MVM_TRAP:
    {
        uint32_t kind = vm->trap_kind;
        char *own = vm->trap_dyn ? NULL : mir_msg_text(&lc->prog, vm->trap_msg);
        const char *msg = own ? own : vm->trap_text;
        if (kind == LOWER_CT_STOP_VARIABLE)
        {
            snprintf(buf, 600, "%s%s", name, msg);
        }
        else if (kind == 1)
        {
            snprintf(buf, 600, "%sdivides by zero", name);
        }
        else
        {
            size_t n = strlen(msg);
            while (n && msg[n - 1] == '\n')
            {
                n--;
            }
            snprintf(buf, 600, "%.*s", (int)(n > 560 ? 560 : n), msg);
        }
        free(own);
        break;
    }
    default:
        snprintf(buf, 600, "%sdoes what the compiler cannot run", name);
        break;
    }
    return buf;
}

enum
{
    CT_VALUE_KIND, // a module-level value: the result is kept
    CT_STATEMENT_KIND,
};

// Runs `expr` (written in unit r->m) of type `type`. For a value of symbol s, the result is kept.
// at: the token the error is reported at.
static void ct_eval(CtRun *r, const Node *expr, TypeId type, const Sym *s, uint32_t at, int kind)
{
    Ck *c = r->c;
    RegionMark me = region_mark(&regions[REGION_EMIT]), ml = region_mark(&regions[REGION_LOWER]);
    LowerCt lc;
    const char *why = NULL;
    if (lower_comptime(r->t, r->m, expr, type, &lc, &why))
    {
        // a construct the lowering does not cover yet (a function of std, say): not an error of the
        // program, and not a program this stage can say anything of
        if (getenv("MODAL3_CT_WHY"))
        {
            fprintf(stderr, "comptime: not run: %s\n", why);
        }
        ck_note_out(c, OUT_COMPTIME_CALL);
        store(c)->unsure = 1;
        region_release(&regions[REGION_LOWER], ml);
        region_release(&regions[REGION_EMIT], me);
        return;
    }
    note_ran(c, &lc);
    store(c)->placed |= lc.reads_line, store(c)->typed |= lc.reads_type;
    MirVm vm;
    Journal j = {{0}};
    mir_vm_init(&vm, &lc.prog, r->steps, r->depth, (size_t)512 << 10);
    vm.out = journal_write;
    vm.out_ctx = &j;
    int64_t result = 0;
    int stopped = 0;
    if (lc.prog.init != UINT32_MAX)
    {
        stopped = mir_vm_run(&vm, lc.prog.init, NULL, 0, &result);
    }
    if (!stopped)
    {
        stopped = mir_vm_run(&vm, 0, NULL, 0, &result);
    }
    struct CtStore *st = store(c);
    for (uint32_t i = 0; i < j.bytes.len; i++)
    {
        VEC_PUSH(CHECK, &st->held, j.bytes.data[i]);
    }
    if (stopped)
    {
        const char *reason = stop_reason(r, &lc, &vm, NULL);
        if (kind == CT_VALUE_KIND)
        {
            ck_error(c, DIAG_CT_VALUE, at, ck_text(r->m, at), reason, NULL, NULL);
        }
        else
        {
            ck_error(c, DIAG_CT_STATEMENT, at, reason, NULL, NULL, NULL);
        }
    }
    else if (kind == CT_VALUE_KIND)
    {
        TypedConst k = {0};
        int keep = 1;
        if (type_is_int(type) || type == T_BOOL || type == T_ERROR)
        {
            k.number = result;
        }
        else
        {
            uint32_t size = typed_size(r->t, type);
            Gather g = {&vm, REGION_NEW(CHECK, uint8_t, size ? size : 1), {0}, 0};
            memcpy(g.bytes, vm.bss + lc.result_off, size);
            gather(c, r->t, &g, type, 0);
            if (g.lost)
            {
                ck_error(c, DIAG_CT_VALUE, at, ck_text(r->m, at),
                         "it holds a string that was never made", NULL, NULL);
                keep = 0;
            }
            k.bytes = g.bytes;
            k.size = size;
            k.texts = g.texts.data;
            k.ntexts = g.texts.len;
        }
        if (keep)
        {
            ct_put(c, s, &k);
        }
    }
    region_release(&regions[REGION_LOWER], ml);
    region_release(&regions[REGION_EMIT], me);
}

// ---- the limits of build.modal (study C2) --------------------------------------------------------

// The field `name` of struct st (not its accessor of the same name).
static Sym *field_named(Sym *st, const char *name)
{
    for (Sym *f = scope_find(st->members, name, (uint32_t)strlen(name)); f; f = f->next)
    {
        if (f->kind == SYM_FIELD && f->len == strlen(name) && !memcmp(f->name, name, f->len))
        {
            return f;
        }
    }
    return NULL;
}

// Is s a value of std's `build.limit` that the compiler computed (`net := build.domain("net").allow(...)`)?
// Then its domain's name (kept as text: a string of the program's data) and the effects it allows
// (FX_ bits).
int ct_limit(Ck *c, Sym *s, const char **domain, uint32_t *dlen, int *allowed)
{
    static const char *const fields[] = {"prints", "device", "global", "fails", "stops", "allocates", "system"};
    static const int bits[] = {FX_PRINTS, FX_DEVICE, FX_GLOBAL, FX_ERROR, FX_STOPS, FX_ALLOCATES, FX_SYSTEM};
    Typed *t = typed_open(c);
    TypedConst k;
    Sym *st = typed_struct_of(t, typed_value_type(t, s));
    if (!st || st->kind != SYM_STRUCT || st->len != 5 || memcmp(st->name, "limit", 5) ||
        !typed_mod(t, st->unit)->in_std || !ct_find(c, s, &k) || !k.bytes)
    {
        return 0;
    }
    *domain = "";
    *dlen = 0;
    *allowed = 0;
    Sym *d = field_named(st, "domain");
    uint32_t off = d ? typed_field_offset(t, st, (uint32_t)typed_field_index(t, st, d)) : 0;
    for (uint32_t i = 0; d && i < k.ntexts; i++)
    {
        if (k.texts[i].off == off)
        {
            *domain = (const char *)k.texts[i].text;
            *dlen = k.texts[i].len;
        }
    }
    for (int i = 0; i < 7; i++)
    {
        Sym *f = field_named(st, fields[i]);
        off = f ? typed_field_offset(t, st, (uint32_t)typed_field_index(t, st, f)) : k.size;
        if (off < k.size && k.bytes[off])
        {
            *allowed |= bits[i];
        }
    }
    return 1;
}

// ---- a unit's module level ----------------------------------------------------------------------

// `vec(u64) seen = {}`: the zero value, as `vec(u64) seen` starts, whatever it is of.
static int is_zero(const Node *decl, const Node *init)
{
    return decl->kind == AST_FieldDecl && init->kind == AST_StructLit && init->aux == 3;
}

// An initializer the backends take as it is: a literal, an import, a function.
static int written_out(Ck *c, Mod *m, Node *init)
{
    if (init->kind == AST_NumberLit || init->kind == AST_StringLit || init->kind == AST_FnLit)
    {
        return 1;
    }
    if (init->kind == AST_Ident)
    {
        return ck_tok_is(m, init->tok, "true") || ck_tok_is(m, init->tok, "false");
    }
    (void)c;
    return ast_import_root(init) != NULL;
}

void ct_unit(Ck *c, Mod *m)
{
    begin_unit(c, m);
    CtRun r = {c, typed_open(c), m, ct_steps(c), (uint32_t)ct_depth(c)};
    for (Node *d = m->unit.root->Module.decls; d; d = d->next)
    {
        if (d->kind == AST_Call) // a statement: run for what it does (its output, its asserts)
        {
            TypeId type = typed_type(r.t, d);
            type = type == T_BOOL || (type_is_int(type) && type != T_INT_LIT) ? type : T_VOID;
            ct_eval(&r, d, type, NULL, d->Call.callee->tok, CT_STATEMENT_KIND);
            continue;
        }
        if (d->kind != AST_FieldDecl && d->kind != AST_Define)
        {
            continue;
        }
        Node *init = d->kind == AST_FieldDecl ? d->FieldDecl.init : d->Define.value;
        if (!init || (d->flags & AST_F_PLACED) || (d->kind == AST_Define && d->Define.second) ||
            written_out(c, m, init))
        {
            continue;
        }
        const Token *name = ck_tok(m, d->tok);
        Sym *s = scope_find(m->r.scope, m->unit.src + name->start, name->len);
        if (!s || s->decl != d || (s->kind != SYM_CONST && s->kind != SYM_FIELD))
        {
            continue;
        }
        TypeId type = value_type(c, s);
        if (type == T_VOID && init->kind == AST_Call) // no value: run for what it does
        {
            ct_eval(&r, init, T_VOID, NULL, init->Call.callee->tok, CT_STATEMENT_KIND);
            continue;
        }
        if (type == T_INT_LIT || type == T_NONE || type == T_EXTERN)
        {
            continue; // unsized: its exact value is the checker's
        }
        const char *why = portable(c, r.t, type, 0);
        if (why)
        {
            TypeKind k = type_kind(&c->ts, type);
            if ((k == T_PTR || k == T_STRUCT) && !is_zero(d, init))
            {
                char *text = REGION_NEW(CHECK, char, 160);
                snprintf(text, 160, "it is %s", why);
                ck_error(c, DIAG_CT_VALUE, d->tok, ck_text(m, d->tok), text, NULL, NULL);
            }
            continue; // a function, a type, an import: nothing to compute
        }
        ct_eval(&r, init, type, s, d->tok, CT_VALUE_KIND);
    }
}
