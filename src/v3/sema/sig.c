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
            puts_(s, "[");
            if (type->TypeArray.length)
            {
                const Token *len = ck_tok(m, type->TypeArray.length->tok);
                put(s, m->unit.src + len->start, len->len);
            }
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

static void sig_line_of(Ck *c, Mod *m, const char *indent, const Node *decl)
{
    char sig[256];
    Mod *saved = c->m;
    c->m = m;
    sig_type_of(c, decl, sig, sizeof(sig));
    c->m = saved;
    printf("%s%s\n", indent, sig);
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
                sig_line_of(c, m, "", d);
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
                    sig_line_of(c, u, s->owner ? "    " : "  ", s->decl);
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
            sig_line_of(c, u, "  ", s->decl);
        }
        if (header)
        {
            putchar('\n');
        }
    }
}
