// resolve.c (v3): the declaration pass (see resolve.h). Everything it makes is cut from
// REGION_CHECK; every error is a diagnostic from diag.def.
#include "v3/sema/resolve.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK (&regions[REGION_CHECK])

// ---- diagnostics -------------------------------------------------------------------------------

static void report(Resolver *r, DiagCode code, uint32_t tok, const char *a0, const char *a1)
{
    const Token *t = res_tok(r, tok);
    diag_report(&(Diag){.code = code,
                        .at = {r->file, t->start, t->start + (t->len ? t->len : 1)},
                        .args = {a0, a1}});
}

void resolve_error(Resolver *r, DiagCode code, uint32_t tok, const char *a0, const char *a1)
{
    r->errors++;
    report(r, code, tok, a0, a1);
}

void resolve_warning(Resolver *r, DiagCode code, uint32_t tok, const char *a0, const char *a1)
{
    report(r, code, tok, a0, a1);
}

const char *resolve_text(const Resolver *r, uint32_t tok)
{
    const Token *t = res_tok(r, tok);
    char *s = REGION_NEW(CHECK, char, (size_t)t->len + 1);
    memcpy(s, r->u->src + t->start, t->len);
    s[t->len] = 0;
    return s;
}

const char *resolve_line(const Resolver *r, uint32_t tok)
{
    uint32_t line, col;
    diag_position(r->file, res_tok(r, tok)->start, &line, &col);
    char *s = REGION_NEW(CHECK, char, 12);
    snprintf(s, 12, "%u", line);
    return s;
}

static void redeclared(Resolver *r, DiagCode code, uint32_t tok, const Sym *previous)
{
    resolve_error(r, code, tok, resolve_text(r, tok), resolve_line(r, previous->tok));
}

// ---- the callable behind a declaration
// -----------------------------------------------------------

// `name := (params) T { }` is a Define holding a function literal; a method is the function itself.
static const Node *callable_node(const Node *decl)
{
    return decl->kind == AST_Define ? decl->Define.value : decl;
}

Node *callable_params(const Node *decl)
{
    return callable_node(decl)->MethodDecl.params;
}

Node *callable_ret(const Node *decl)
{
    const Node *sig = callable_node(decl)->MethodDecl.sig;
    return sig ? sig->Sig.ret : NULL;
}

// ---- symbols ---------------------------------------------------------------------------------

static Sym *sym_new(Resolver *r, SymKind kind, uint8_t flags, uint32_t tok, Sym *owner, Node *decl)
{
    const Token *t = res_tok(r, tok);
    Sym *s = REGION_ZNEW(CHECK, Sym, 1);
    s->kind = (uint8_t)kind;
    s->flags = flags;
    s->id = r->syms.len;
    s->tok = tok;
    s->name = r->u->src + t->start;
    s->len = t->len;
    s->hash = (uint32_t)sym_hash(s->name, s->len, 0);
    s->owner = owner;
    s->decl = decl;
    VEC_PUSH(CHECK, &r->syms, s);
    return s;
}

static Sym *find_tok(const Resolver *r, const Scope *scope, uint32_t tok)
{
    return scope_find(scope, r->u->src + res_tok(r, tok)->start, res_tok(r, tok)->len);
}

static void declare_value(Resolver *r, Scope *scope, Sym *owner, SymKind kind, uint8_t flags,
                          uint32_t tok, Node *decl)
{
    Sym *previous = find_tok(r, scope, tok);
    if (previous)
    {
        redeclared(r, DIAG_REDECLARED, tok, previous);
        return;
    }
    scope_insert(scope, sym_new(r, kind, flags, tok, owner, decl));
}

// `outside` is 1 for a method written outside its struct's braces, 0 otherwise.
static void declare_callable(Resolver *r, Scope *scope, Sym *owner, uint32_t tok, Node *decl,
                             int overloadable, int outside)
{
    uint8_t flags = (uint8_t)(overloadable ? SYM_F_MUT : 0);
    Sym *first = find_tok(r, scope, tok);
    if (!first)
    {
        scope_insert(scope, sym_new(r, SYM_METHOD, flags, tok, owner, decl));
        return;
    }
    if (first->kind == SYM_FIELD && outside)
    {
        // An accessor may carry the name of the field it reads: `u8 n1(self: T): self.n1`.
        // `x.n1(...)` is the method and `x.n1` the field, so the name is never ambiguous.
        // It is inserted in front of the field, which is what a lookup then finds.
        scope_insert(scope, sym_new(r, SYM_METHOD, flags, tok, owner, decl));
        return;
    }
    if (first->kind != SYM_METHOD)
    {
        redeclared(r, DIAG_REDECLARED, tok, first);
        return;
    }
    if (!overloadable || !(first->flags & SYM_F_MUT))
    {
        redeclared(r, DIAG_REDECLARED_ONCE, tok, first);
        return;
    }

    // Clauses: definitions with as many parameters are tried in order, so one without patterns
    // catches everything and must come last. The group's index answers "the same signature?" and
    // "a catch-all of these types?" by hash, so n clauses cost n, not n².
    Node *mine = callable_params(decl);
    Sym *other;
    switch (clause_conflict(r, first, mine, &other))
    {
    case CLAUSE_SAME:
        redeclared(r, clause_has_patterns(mine) ? DIAG_REDECLARED_PATTERNS : DIAG_REDECLARED_TYPES,
                   tok, other);
        return;
    case CLAUSE_SHADOWED:
        redeclared(r, DIAG_CLAUSE_NEVER_RUNS, tok, other);
        return;
    default:
        break;
    }
    clause_link(r, first, sym_new(r, SYM_METHOD, flags, tok, owner, decl), mine);
}

// ---- where a callable lives
// ----------------------------------------------------------------------

typedef struct
{
    Scope *scope; // NULL: it has no home (an error was reported, or it waits for a type.each)
    Sym *owner;   // the struct it is a member of, or NULL for the module
    int each;     // it waits for the struct `type.each` makes (r->each_methods)
} Home;

static int tok_equals(const Resolver *r, uint32_t a, uint32_t b)
{
    const Token *x = res_tok(r, a), *y = res_tok(r, b);
    return x->len == y->len && memcmp(r->u->src + x->start, r->u->src + y->start, x->len) == 0;
}

static int tok_is(const Resolver *r, uint32_t tok, const char *word, size_t n)
{
    const Token *t = res_tok(r, tok);
    return t->len == n && memcmp(r->u->src + t->start, word, n) == 0;
}

// `grid := type.each(...)` bound in this file under the name at token `name`.
static int bound_to_each(const Resolver *r, uint32_t name)
{
    for (const Node *d = r->u->root->Module.decls; d; d = d->next)
    {
        const Node *v = d->kind == AST_Define ? d->Define.value : NULL;
        if (v && v->kind == AST_Call && v->Call.callee->kind == AST_Selector &&
            tok_equals(r, d->tok, name) && tok_is(r, v->Call.callee->tok, "each", 4))
        {
            return 1;
        }
    }
    return 0;
}

// Where does a top-level callable live? On an error, the scope is NULL.
static Home callable_home(Resolver *r, Node *params)
{
    Home home = {r->scope, NULL, 0};
    if (!params || !is_self_name(r, params->tok) || !params->Param.type)
    {
        return home; // no self, or a bare `self`: the module owns it
    }
    const Node *type = params->Param.type;
    if (type->kind == AST_TypeName && type->aux == 0)
    {
        // A struct wins over the module when they share a name (counter.modal declaring
        // `counter: struct`): the file exists to hold that type.
        Sym *target = find_tok(r, r->scope, type->tok);
        if (target && target->kind == SYM_STRUCT)
        {
            return (Home){target->members, target, 0};
        }
        // `show(self: grid)` with `grid := type.each(...)` bound in this file: the struct is made
        // after every file is declared, and the method is attached to it then.
        if (bound_to_each(r, type->tok))
        {
            return (Home){NULL, NULL, 1};
        }
        const Token *t = res_tok(r, type->tok);
        if (is_self_name(r, type->tok) ||
            (t->len == r->u->name_len && tok_is(r, type->tok, r->u->name, r->u->name_len)) ||
            (t->len == r->domain_len && tok_is(r, type->tok, r->domain, r->domain_len)))
        {
            return home; // `self: <module>` spelled out
        }
    }
    resolve_error(r, DIAG_SELF_TYPE_FOREIGN, type->tok, NULL, NULL);
    return (Home){NULL, NULL, 0};
}

// Inside a struct body, `self` may be left bare or typed with the struct's own name.
static void check_member_self(Resolver *r, const Sym *owner, const Node *params)
{
    if (!params || !params->Param.type || !is_self_name(r, params->tok))
    {
        return;
    }
    const Node *type = params->Param.type;
    if (type->kind == AST_TypeName && type->aux == 0 &&
        (is_self_name(r, type->tok) || tok_equals(r, type->tok, owner->tok)))
    {
        return;
    }
    const char *name = resolve_text(r, owner->tok);
    resolve_error(r, DIAG_SELF_TYPE_IN_STRUCT, type->tok, name, NULL);
}

static void declare_define(Resolver *r, Scope *scope, Sym *owner, Node *decl, int top_level)
{
    Node *value = decl->Define.value;
    if (value && value->kind == AST_FnLit)
    {
        Node *params = value->FnLit.params;
        if (top_level)
        {
            Home home = callable_home(r, params);
            if (!home.scope)
            {
                return;
            }
            scope = home.scope;
            owner = home.owner;
        }
        else
        {
            check_member_self(r, owner, params);
        }
        declare_callable(r, scope, owner, decl->tok, decl, 0, top_level && owner);
        return;
    }
    declare_value(r, scope, owner, value && ast_import_root(value) ? SYM_IMPORT : SYM_CONST, 0,
                  decl->tok, decl);
}

static void declare_import_items(Resolver *r, Node *item)
{
    for (; item; item = item->next)
    {
        Node *alias = item->ImportItem.alias;
        declare_value(r, r->scope, NULL, SYM_IMPORT, 0, alias ? alias->tok : item->tok, item);
    }
}

// A scope's hash table is sized once, from the number of declarations it will hold, so lookups
// stay O(1) in a file with thousands of declarations and small scopes stay small.
static uint32_t bucket_count(const Node *first, uint32_t minimum)
{
    uint32_t n = 0, buckets = minimum;
    for (const Node *d = first; d; d = d->next)
    {
        n++;
    }
    while (buckets < n)
    {
        buckets *= 2;
    }
    return buckets;
}

// Nesting is bounded by the parser's depth limit, so this recursion is too.
static void declare_struct(Resolver *r, Scope *scope, Sym *owner, Node *decl)
{
    Sym *previous = find_tok(r, scope, decl->tok);
    if (previous)
    {
        redeclared(r, DIAG_REDECLARED, decl->tok, previous);
        return;
    }
    Sym *self = sym_new(r, SYM_STRUCT, 0, decl->tok, owner, decl);
    self->members = scope_new(CHECK, self, bucket_count(decl->StructDecl.members, 8));
    scope_insert(scope, self);

    Scope *members = self->members;
    int is_union = (decl->aux & DECL_UNION) != 0;
    for (Node *m = decl->StructDecl.members; m; m = m->next)
    {
        switch (m->kind)
        {
        case AST_StructDecl:
            declare_struct(r, members, self, m);
            break;
        case AST_FieldDecl:
            if (is_union && find_tok(r, members, m->tok))
            {
                resolve_error(r, DIAG_UNION_SIDE_TWICE, m->tok, resolve_text(r, decl->tok),
                              resolve_text(r, m->tok));
                break;
            }
            declare_value(r, members, self, SYM_FIELD, (m->flags & AST_F_MUT) ? SYM_F_MUT : 0,
                          m->tok, m);
            if (m->flags & AST_F_PLACED)
            {
                self->flags |= SYM_F_REGISTERS; // read at every field
            }
            break;
        case AST_MethodDecl:
            check_member_self(r, self, m->MethodDecl.params);
            declare_callable(r, members, self, m->tok, m, m->flags & AST_F_MUT, 0); // inside
            break;
        case AST_Define:
            declare_define(r, members, self, m, 0);
            break;
        default:
            break;
        }
    }
}

// The name of the folder the file is in: `self: <folder>` names the module too.
static void domain_of(Resolver *r, const char *path)
{
    static char canon[PATH_MAX];
    const char *full = realpath(path, canon) ? canon : path;
    const char *base = strrchr(full, '/');
    r->domain = "";
    r->domain_len = 0;
    if (!base || base == full)
    {
        return;
    }
    const char *end = base; // the '/' before the file's name
    const char *start = end;
    while (start > full && start[-1] != '/')
    {
        start--;
    }
    r->domain = start;
    r->domain_len = (uint32_t)(end - start);
}

int resolve_unit(Resolver *r, const Unit *u, uint32_t file)
{
    *r = (Resolver){.u = u, .file = file};
    domain_of(r, u->path);
    r->scope = scope_new(CHECK, NULL, bucket_count(u->root->Module.decls, 16));

    // Pass 1: structs, so that `name(self: T)` can attach to a T declared further down.
    for (Node *d = u->root->Module.decls; d; d = d->next)
    {
        if (d->kind == AST_StructDecl)
        {
            declare_struct(r, r->scope, NULL, d);
        }
    }

    // Pass 2: everything else at the top level.
    for (Node *d = u->root->Module.decls; d; d = d->next)
    {
        switch (d->kind)
        {
        case AST_TypefnDecl: // `vec(T: type): struct { ... }`
            declare_value(r, r->scope, NULL, SYM_TYPEFN, 0, d->tok, d);
            break;
        case AST_FieldDecl:
            declare_value(r, r->scope, NULL, SYM_CONST, (d->flags & AST_F_MUT) ? SYM_F_MUT : 0,
                          d->tok, d);
            break;
        case AST_TypeAlias: // `text: []u8`
            declare_value(r, r->scope, NULL, SYM_CONST, 0, d->tok, d);
            break;
        case AST_MethodDecl:
        {
            Home home = callable_home(r, d->MethodDecl.params);
            if (home.scope)
            {
                declare_callable(r, home.scope, home.owner, d->tok, d, d->flags & AST_F_MUT,
                                 home.owner != NULL);
            }
            else if (home.each)
            {
                VEC_PUSH(CHECK, &r->each_methods, ((EachMethod){d, NULL}));
            }
            break;
        }
        case AST_Define:
            declare_define(r, r->scope, NULL, d, 1);
            break;
        case AST_ValDecl:
            declare_import_items(r, d->ValDecl.items);
            break;
        case AST_ImportPick: // bare import(x).(a, b as c)
            declare_import_items(r, d->ImportPick.items);
            break;
        case AST_StructLit: // the face line of before: visibility follows use now
            resolve_error(r, DIAG_FACE_LINE, d->tok, NULL, NULL);
            break;
        default:
            break;
        }
    }
    clause_check(r);
    return r->errors;
}
