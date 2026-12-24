// sig.c (v3): `--sig`, the contract of every domain, as far as stage 3a knows it: what each
// function is called and takes and gives (the line of its type). What it can do (its kind, its
// effects and the errors it can raise) comes from the analysis over the call graph (3e).
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

typedef struct
{
    char *buf;
    size_t cap, len;
} Str;

static void put(Str *s, const char *text, size_t n)
{
    if (s->len + 1 >= s->cap)
    {
        return;
    }
    if (n > s->cap - 1 - s->len)
    {
        n = s->cap - 1 - s->len;
    }
    memcpy(s->buf + s->len, text, n);
    s->len += n;
    s->buf[s->len] = 0;
}

static void puts_(Str *s, const char *text)
{
    put(s, text, strlen(text));
}

// A type as it is written (a dotted name, `[N]T` with N's first token, `[]T`, `*T`).
static void str_type(Str *s, const Mod *m, const Node *type)
{
    while (type)
    {
        switch (type->kind)
        {
        case AST_TypeSlice:
            puts_(s, "[]");
            type = type->TypeSlice.elem;
            continue;
        case AST_TypeArray:
        {
            // (a `[.]T` has no length node: v2 shows the file's first token there, as `--ast` does)
            const Token *len = ck_tok(m, type->TypeArray.length ? type->TypeArray.length->tok : 0);
            puts_(s, "[");
            put(s, m->unit.src + len->start, len->len);
            puts_(s, "]");
            type = type->TypeArray.elem;
            continue;
        }
        case AST_TypePtr:
            puts_(s, "*");
            type = type->TypePtr.pointee;
            continue;
        case AST_TypeUnion:
            for (const Node *side = type->TypeUnion.sides; side; side = side->next)
            {
                const Token *t = ck_tok(m, side->tok);
                puts_(s, side == type->TypeUnion.sides ? "" : ", ");
                put(s, m->unit.src + t->start, t->len);
            }
            return;
        case AST_TypeStruct:
            puts_(s, "struct {...}");
            return;
        case AST_TypeName:
        {
            const Token *first = ck_tok(m, type->tok),
                        *last = ck_tok(m, type->tok + 2u * type->aux);
            put(s, m->unit.src + first->start, (last->start + last->len) - first->start);
            return;
        }
        default:
            puts_(s, "?");
            return;
        }
    }
}

static void str_params(Str *s, const Mod *m, const Node *param)
{
    puts_(s, "(");
    for (int first = 1; param; param = param->next, first = 0)
    {
        const Token *name = ck_tok(m, param->tok);
        if (!first)
        {
            puts_(s, ", ");
        }
        if (param->flags & AST_F_MUT) // type first: a mutable parameter
        {
            str_type(s, m, param->Param.type);
            puts_(s, " ");
            put(s, m->unit.src + name->start, name->len);
            continue;
        }
        put(s, m->unit.src + name->start, name->len);
        if (param->Param.type)
        {
            puts_(s, ": ");
            str_type(s, m, param->Param.type);
        }
    }
    puts_(s, ")");
}

// `name(params): T`, or `T name(params)` for the type-first form: a declaration's line of type.
int sig_type_of(Ck *c, const Node *decl, char *buf, size_t cap)
{
    const Mod *m = c->m;
    Str s = {buf, cap, 0};
    const Token *name = ck_tok(m, decl->tok);
    if (decl->kind == AST_FieldDecl) // a name a module gives, not a function: `division(error)`
    {
        buf[0] = 0;
        put(&s, m->unit.src + name->start, name->len);
        puts_(&s, "(");
        str_type(&s, m, decl->FieldDecl.type);
        puts_(&s, ")");
        return (int)s.len;
    }
    const Node *fn = decl->kind == AST_Define ? decl->Define.value : decl;
    const Node *sig = fn->kid[1];
    const Node *ret = sig ? sig->Sig.ret : NULL;
    int type_first = (decl->flags & AST_F_MUT) != 0;
    buf[0] = 0;
    if (type_first)
    {
        str_type(&s, m, ret);
        puts_(&s, " ");
    }
    put(&s, m->unit.src + name->start, name->len);
    str_params(&s, m, fn->kid[0]);
    if (!type_first && ret)
    {
        puts_(&s, ": ");
        str_type(&s, m, ret);
        if (sig->aux & SIG_FAILS)
        {
            puts_(&s, ", error");
        }
        if (sig->aux & SIG_NIL)
        {
            puts_(&s, ", nil");
        }
    }
    return (int)s.len;
}

static int is_config(const Node *d)
{
    return d->kind == AST_Define && d->Define.value && d->Define.value->kind != AST_FnLit &&
           !ast_import_root(d->Define.value);
}

// One line of a contract: the signature, then its kind in a column (two spaces at least).
static void sig_line(const char *indent, const char *sig, const char *kind)
{
    int w = printf("%s%s", indent, sig);
    if (*kind)
    {
        printf("%*s%s", w <= 38 ? 40 - w : 2, "", kind);
    }
    putchar('\n');
}

static const char *const panic_names[] = {"division",  "index",  "assert", "anytype",
                                          "unhandled", "raised", "stack"};

// A function's kind as `--sig` prints it: "both", "run time  (prints, at util.modal:8)", "" when its
// body was not checked here.
static const char *fn_kind(Ck *c, Sym *fn)
{
    int k = fx_kinds(c, fn);
    if (k < 0)
    {
        return "";
    }
    k &= FX_KIND;
    if (!k)
    {
        return "both";
    }
    // the reason given: output first, then a device, then a system call, then a variable
    int fx = k & FX_PRINTS ? FX_PRINTS : k & FX_DEVICE ? FX_DEVICE : k & FX_SYSTEM ? FX_SYSTEM : FX_GLOBAL;
    char *buf = REGION_NEW(CHECK, char, 420);
    snprintf(buf, 420, "run time  (%s)", fx_reason(c, fn, fx));
    return buf;
}

static void sig_effects_card(Ck *c, Sym *fn, const char *indent, int fx);

// The effect card and the errors under a function's line.
static void sig_effects(Ck *c, Sym *fn, const char *indent, int contract)
{
    int fx = fx_effects(c, fn);
    if (fx < 0)
    {
        return;
    }
    if (contract) // a domain's contract says the card only (v2: effects_line); the rest is for `functions:`
    {
        printf("%seffects: %s\n", indent, fx_names_of(fx));
        return;
    }
    sig_effects_card(c, fn, indent, fx);
    if (ct_ran(c, fn))
    {
        printf("      ran while compiling, for a value the program uses (a module-level binding, a type, ...)\n");
    }
}

static void sig_effects_card(Ck *c, Sym *fn, const char *indent, int fx)
{
    printf("%seffects: %s\n", indent, fx_names_of(fx));
    FxSet set;
    fx_error_set(c, fn, &set);
    if (set.panics || set.n || set.any)
    {
        printf("      errors: "); // (v2 puts it under a specialization's line at the function's depth)
        const char *sep = "";
        for (uint32_t i = 0; i < set.n; i++)
        {
            if (set.names[i])
            {
                printf("%s%.*s", sep, (int)set.names[i]->len, set.names[i]->name);
            }
            else
            {
                printf("%spanic.%s", sep, panic_names[set.ids[i] - 1]);
            }
            sep = ", ";
        }
        for (int k = 0; k < 7; k++)
        {
            if (set.panics & (1u << k))
            {
                printf("%spanic.%s", sep, panic_names[k]);
                sep = ", ";
            }
        }
        if (set.any)
        {
            printf("%san error it holds", sep);
        }
        putchar('\n');
    }
}

// A specialization as it was made: `first(type, u32, u32): u32`.
static void spec_text(Ck *c, Sym *fn, char *buf, size_t cap)
{
    size_t n = 0;
    if (fn->owner)
    {
        n += (size_t)snprintf(buf + n, cap - n, "%.*s.", (int)fn->owner->len, fn->owner->name);
    }
    n += (size_t)snprintf(buf + n, cap - n, "%.*s(", (int)fn->len, fn->name);
    const char *sep = "";
    for (const Node *p = fn_params(c, fn); p && n < cap; p = p->next, sep = ", ")
    {
        n += (size_t)snprintf(buf + n, cap - n, "%s%s", sep, ck_type(c, sym_param_type(c, fn, p)));
    }
    TypeId ret = fn_ret_type(c, fn);
    snprintf(buf + n, cap - n, ")%s%s", ret != T_VOID ? ": " : "", ret != T_VOID ? ck_type(c, ret) : "");
}

static void sig_line_of(Ck *c, Mod *m, const char *indent, const Node *decl, Sym *fn, const char *kind,
                        int contract)
{
    char sig[256];
    Mod *saved = c->m;
    c->m = m;
    sig_type_of(c, decl, sig, sizeof(sig));
    if (!kind && fn && fn->kind == SYM_METHOD && generic_of(c, fn))
    {
        // (a face's line has no kind for it: v2 asks the kind of a generic and gets none)
        sig_line(indent, sig, contract ? "" : "generic: made once per type, below");
        c->m = saved;
        return;
    }
    sig_line(indent, sig, kind ? kind : fn && fn->kind == SYM_METHOD ? fn_kind(c, fn) : "");
    if (fn && fn->kind == SYM_METHOD)
    {
        sig_effects(c, fn, *indent && indent[1] && indent[2] && indent[3] ? "        " : "      ", contract);
    }
    c->m = saved;
}

void sig_print(Ck *c)
{
    ModuleSet *ms = c->ms;
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        Mod *m = mod_at(ms, i);
        if (!m->is_manifest)
        {
            continue;
        }
        const Domain *dom = &ms->domains.data[m->domain];
        printf("== contract: %.*s  (%s)\n", (int)dom->name_len, dom->name, m->unit.path);
        for (const Node *d = m->unit.root->Module.decls; d; d = d->next)
        {
            if (is_config(d))
            {
                const Token *k = ck_tok(m, d->tok), *v = ck_tok(m, d->Define.value->tok);
                printf("config %.*s = %.*s\n", (int)k->len, m->unit.src + k->start, (int)v->len,
                       m->unit.src + v->start);
            }
            else if (d->kind == AST_MethodDecl ||
                     (d->kind == AST_Define && !ast_import_root(d->Define.value)))
            {
                sig_line_of(c, m, "", d, NULL,
                            d->kind == AST_MethodDecl ? "compile time  (declared in mod.modal)" : "", 1);
            }
        }
        for (uint32_t j = 0; j < ms->mods.len; j++)
        {
            Mod *u = mod_at(ms, j);
            if (u->domain != m->domain || u->is_manifest)
            {
                continue;
            }
            // What other domains use of this module (public by use, std.md §10).
            int header = 0;
            for (uint32_t k = 0; k < u->r.syms.len; k++)
            {
                const Sym *s = u->r.syms.data[k];
                if (!(s->flags & SYM_F_PUBLIC))
                {
                    continue;
                }
                if (!header)
                {
                    printf("module %.*s\n", (int)u->unit.name_len, u->unit.name);
                    header = 1;
                }
                if (s->kind == SYM_STRUCT)
                {
                    printf("  type %.*s\n", (int)s->len, s->name);
                }
                else if (s->kind == SYM_FIELD)
                {
                    Mod *saved = c->m;
                    c->m = u;
                    printf("    %.*s: %s%s\n", (int)s->len, s->name,
                           ck_type(c, value_type(c, (Sym *)s)),
                           (s->flags & SYM_F_MUT) ? "  (writable)" : "");
                    c->m = saved;
                }
                else if (s->kind == SYM_METHOD || s->decl->kind == AST_FieldDecl)
                { // a function, or an error a module names (`division: error`)
                    sig_line_of(c, u, s->owner ? "    " : "  ", s->decl, (Sym *)s, NULL, 1);
                }
            }
        }
        putchar('\n');
    }
    // Files no contract covers (no mod.modal binds them, as an entry file): their functions.
    for (uint32_t j = 0; j < ms->mods.len; j++)
    {
        Mod *u = mod_at(ms, j);
        if (u->is_manifest || u->bound)
        {
            continue;
        }
        int header = 0;
        for (uint32_t k = 0; k < u->r.syms.len; k++)
        {
            const Sym *s = u->r.syms.data[k];
            if (s->kind != SYM_METHOD)
            {
                continue;
            }
            if (!header)
            {
                printf("== functions: %s\n", u->unit.path);
                header = 1;
            }
            sig_line_of(c, u, "  ", s->decl, (Sym *)s, NULL, 0);
        }
        // the made ones, under their generics: v2 makes a function's next clause when it checks the
        // one before, so the first clauses come first, then the second ones
        for (uint32_t rank = 0, more = 1; more; rank++)
        {
            more = 0;
            for (uint32_t k = 0; k < c->specs.len; k++)
            {
                Sym *sp = spec_sym(c, k);
                uint32_t at = sp->unit == u->id ? spec_clause(c, k) : 0;
                more |= sp->unit == u->id && at > rank;
                if (sp->unit != u->id || at != rank)
                {
                    continue;
                }
                char text[300];
                spec_text(c, sp, text, sizeof text);
                sig_line("    ", text, fn_kind(c, sp));
                sig_effects(c, sp, "        ", 0);
            }
        }
        if (header)
        {
            putchar('\n');
        }
    }
}
