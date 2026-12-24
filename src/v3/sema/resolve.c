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
    if (r->file == RESOLVE_NO_FILE)
    {
        return "?";
    }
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
    s->unit = r->unit;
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

static int is_function(const Node *decl)
{
    return decl->kind == AST_MethodDecl || (decl->kind == AST_Define && decl->Define.value &&
                                            decl->Define.value->kind == AST_FnLit);
}

// A function: type-first (`T name(...)`), it may be defined again.
static Sym *function_new(Resolver *r, Sym *owner, Node *decl)
{
    int again = decl->kind == AST_MethodDecl && decl->flags & AST_F_MUT;
    int patterns = clause_has_patterns(callable_params(decl));
    return sym_new(r, SYM_METHOD,
                   (uint8_t)((again ? SYM_F_MUT : 0) | (patterns ? SYM_F_PATTERNS : 0)), decl->tok,
                   owner, decl);
}

static Sym *import_new(Resolver *r, Node *item)
{
    const Node *alias = item->ImportItem.alias;
    return sym_new(r, SYM_IMPORT, 0, alias ? alias->tok : item->tok, NULL, item);
}

// What a declaration makes that is not a struct, nor a list of imports; NULL: nothing.
static Sym *value_new(Resolver *r, Sym *owner, Node *d)
{
    Node *value = d->kind == AST_Define ? d->Define.value : NULL;
    switch (d->kind)
    {
    case AST_TypefnDecl: // `vec(T: type): struct { ... }`
        return sym_new(r, SYM_TYPEFN, 0, d->tok, owner, d);
    case AST_FieldDecl:
    {
        Sym *s = sym_new(r, owner ? SYM_FIELD : SYM_CONST, (d->flags & AST_F_MUT) ? SYM_F_MUT : 0,
                         d->tok, owner, d);
        const Node *type = d->FieldDecl.type;
        if (!owner && !(d->flags & AST_F_MUT) && !d->FieldDecl.init && type &&
            type->kind == AST_TypeName && res_tok(r, type->tok)->len == 5 &&
            memcmp(res_chars(r, type->tok), "error", 5) == 0)
        {
            s->flags |= SYM_F_ERROR;
            VEC_PUSH(CHECK, &r->names, s);
        }
        return s;
    }
    case AST_TypeAlias: // `text: []u8`
        return sym_new(r, SYM_CONST, 0, d->tok, owner, d);
    case AST_Define:
        return sym_new(r, value && ast_import_root(value) ? SYM_IMPORT : SYM_CONST, 0, d->tok,
                       owner, d);
    default:
        return NULL;
    }
}

static int put_value(Resolver *r, Scope *scope, Sym *s)
{
    const Sym *previous = scope_same(scope, s);
    if (previous)
    {
        redeclared(r, DIAG_REDECLARED, s->tok, previous);
        return 0;
    }
    scope_insert(scope, s);
    return 1;
}

// `outside` is 1 for a method written outside its struct's braces, 0 otherwise.
static int put_function(Resolver *r, Scope *scope, Sym *s, int outside)
{
    Sym *first = scope_same(scope, s);
    if (!first || (first->kind == SYM_FIELD && outside))
    {
        // An accessor may carry the name of the field it reads: `u8 n1(self: T): self.n1`.
        // `x.n1(...)` is the method and `x.n1` the field, so the name is never ambiguous.
        // It is inserted in front of the field, which is what a lookup then finds.
        scope_insert(scope, s);
        if (s->flags & SYM_F_MUT && s->flags & SYM_F_PATTERNS)
        {
            VEC_PUSH(CHECK, &r->groups, s);
        }
        return 1;
    }
    if (first->kind != SYM_METHOD)
    {
        redeclared(r, DIAG_REDECLARED, s->tok, first);
        return 0;
    }
    if (!(s->flags & first->flags & SYM_F_MUT))
    {
        redeclared(r, DIAG_REDECLARED_ONCE, s->tok, first);
        return 0;
    }

    // Clauses: definitions with as many parameters are tried in order, so one without patterns
    // catches everything and must come last. The group's index answers "the same signature?" and
    // "a catch-all of these types?" by hash, so n clauses cost n, not n².
    Node *mine = callable_params(s->decl);
    Sym *other;
    switch (clause_conflict(r, first, mine, &other))
    {
    case CLAUSE_SAME:
        redeclared(r, s->flags & SYM_F_PATTERNS ? DIAG_REDECLARED_PATTERNS : DIAG_REDECLARED_TYPES,
                   s->tok, other);
        return 0;
    case CLAUSE_SHADOWED:
        redeclared(r, DIAG_CLAUSE_NEVER_RUNS, s->tok, other);
        return 0;
    default:
        break;
    }
    clause_link(r, first, s, mine);
    return 1;
}

// A symbol takes its place in a scope. 0: it has none there, and it was said why.
static int put(Resolver *r, Scope *scope, Sym *s, int outside)
{
    return s->kind == SYM_METHOD ? put_function(r, scope, s, outside) : put_value(r, scope, s);
}

// The same for the one just made: without a place, its number is the next one's.
static int declare(Resolver *r, Scope *scope, Sym *s, int outside)
{
    int placed = put(r, scope, s, outside);
    r->syms.len -= !placed;
    return placed;
}

// ---- where a callable lives
// ----------------------------------------------------------------------

typedef struct
{
    Scope *scope; // NULL: it has no home (an error was reported, or it waits for a type.each)
    Sym *owner;   // the struct it is a member of, or NULL for the module
    Node *each;   // it waits for the struct `type.each` makes: the binding (r->each_methods)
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

// The `grid := type.each(...)` bound in this file under the name at token `name`, or NULL.
static Node *bound_to_each(Resolver *r, uint32_t name)
{
    if (r->each == 1)
    {
        return NULL;
    }
    r->each = 1;
    for (Node *d = r->u->root->Module.decls; d; d = d->next)
    {
        const Node *v = d->kind == AST_Define ? d->Define.value : NULL;
        if (v && v->kind == AST_Call && v->Call.callee->kind == AST_Selector &&
            tok_is(r, v->Call.callee->tok, "each", 4))
        {
            r->each = 2;
            if (tok_equals(r, d->tok, name))
            {
                return d;
            }
        }
    }
    return NULL;
}

// Where does a top-level callable live? On an error, the scope is NULL.
static Home callable_home(Resolver *r, Node *params)
{
    Home home = {r->scope, NULL, NULL};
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
            return (Home){target->members, target, NULL};
        }
        // `show(self: grid)` with `grid := type.each(...)` bound in this file: the struct is made
        // after every file is declared, and the method is attached to it then.
        Node *binding = bound_to_each(r, type->tok);
        if (binding)
        {
            return (Home){NULL, NULL, binding};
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
    return (Home){NULL, NULL, NULL};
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

static void declare_members(Resolver *r, Sym *self, Node *decl);

static Sym *struct_new(Resolver *r, uint32_t name_tok, Sym *owner, Node *decl)
{
    Sym *self = sym_new(r, SYM_STRUCT, 0, name_tok, owner, decl);
    self->members = scope_new(self, bucket_count(decl->StructDecl.members, 8));
    return self;
}

// Nesting is bounded by the parser's depth limit, so this recursion is too.
static void declare_struct(Resolver *r, Scope *scope, Sym *owner, Node *decl)
{
    Sym *self = struct_new(r, decl->tok, owner, decl);
    if (declare(r, scope, self, 0))
    {
        declare_members(r, self, decl);
    }
}

// The members of `self`, a struct declared by `decl`: its fields, structs and methods.
static void declare_members(Resolver *r, Sym *self, Node *decl)
{
    Scope *members = self->members;
    int is_union = (decl->aux & DECL_UNION) != 0;
    for (Node *m = decl->StructDecl.members; m; m = m->next)
    {
        if (is_function(m))
        {
            check_member_self(r, self, callable_params(m));
            declare(r, members, function_new(r, self, m), 0);
        }
        else if (m->kind == AST_StructDecl)
        {
            declare_struct(r, members, self, m);
        }
        else if (m->kind == AST_FieldDecl && is_union && find_tok(r, members, m->tok))
        {
            resolve_error(r, DIAG_UNION_SIDE_TWICE, m->tok, resolve_text(r, decl->tok),
                          resolve_text(r, m->tok));
        }
        else if (m->kind == AST_FieldDecl || m->kind == AST_Define)
        {
            declare(r, members, value_new(r, self, m), 0);
            if (m->flags & AST_F_PLACED && m->kind == AST_FieldDecl)
            {
                self->flags |= SYM_F_REGISTERS; // read at every field
            }
        }
    }
}

// The struct a type function gives for one set of types (typefn.c): `decl` is the struct of the
// function, `name_tok` the function's name. Declared in the scope of its own, named by no scope; the
// symbols it makes are not added to the unit's list (the unit's face is what is written in it).
Sym *resolve_made_struct(Resolver *r, uint32_t name_tok, Node *decl)
{
    uint32_t kept = r->syms.len;
    Sym *self = struct_new(r, name_tok, NULL, decl);
    declare_members(r, self, decl);
    r->syms.len = kept;
    return self;
}

void resolve_attach(Resolver *r, Sym *made, Node *method)
{
    declare(r, made->members, function_new(r, made, method), 1);
}

void resolve_place(Resolver *r, const Unit *u, uint32_t file, ModuleSet *ms, uint32_t unit)
{
    r->u = u;
    r->file = file;
    r->ms = ms;
    for (uint32_t i = 0; unit != r->unit && i < r->syms.len; i++)
    {
        r->syms.data[i]->unit = unit;
    }
    r->unit = unit;
}

static Node *import_items(const Node *d)
{
    return d->kind == AST_ValDecl      ? d->ValDecl.items
           : d->kind == AST_ImportPick ? d->ImportPick.items // bare import(x).(a, b as c)
                                       : NULL;
}

// A declaration at the top level that is not a struct.
static void declare_top(Resolver *r, Node *d)
{
    for (Node *item = import_items(d); item; item = item->next)
    {
        declare(r, r->scope, import_new(r, item), 0);
    }
    if (is_function(d))
    {
        Home home = callable_home(r, callable_params(d));
        if (home.scope)
        {
            declare(r, home.scope, function_new(r, home.owner, d), home.owner != NULL);
        }
        else if (home.each && d->kind == AST_MethodDecl)
        {
            VEC_PUSH(CHECK, &r->each_methods, ((EachMethod){d, home.each}));
        }
        return;
    }
    if (d->kind == AST_StructLit) // the face line of before: visibility follows use now
    {
        resolve_error(r, DIAG_FACE_LINE, d->tok, NULL, NULL);
    }
    Sym *s = value_new(r, NULL, d);
    if (s)
    {
        declare(r, r->scope, s, 0);
    }
}

int resolve_unit(Resolver *r, const Unit *u, uint32_t file, ModuleSet *ms, uint32_t unit,
                 const char *domain, uint32_t domain_len)
{
    *r = (Resolver){
        .u = u, .ms = ms, .unit = unit, .file = file, .domain = domain, .domain_len = domain_len};
    r->scope = scope_new(NULL, bucket_count(u->root->Module.decls, 16));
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
        if (d->kind != AST_StructDecl)
        {
            declare_top(r, d);
        }
    }
    clause_check(r);
    return r->errors;
}

// ---- a file declared in pieces -----------------------------------------------------------------
//
// Each piece makes the symbols of its declarations: that asks nothing of the others, and is most of
// the work. The module's table is then made in parts, by one worker each. A name is always in the
// same part, and a part takes the pieces in order, so of two definitions of a name the one written
// first is the first here too. A method written outside its struct goes in the part of the struct.
//
// Whatever is wrong is found by the same functions, but in no order: then the file is declared
// again by resolve_unit, which says it.

static uint32_t part_of(uint32_t hash)
{
    return hash >> (32 - RESOLVE_PART_BITS); // (the top of the hash, as a scope's buckets)
}

static void line_up(SymLine *l, Sym *s)
{
    *(l->last ? &l->last->next : &l->first) = s;
    l->last = s;
}

void resolve_piece(ResolvePiece *p, const Unit *u, Node *decls)
{
    *p = (ResolvePiece){.structs = {.u = u, .file = RESOLVE_NO_FILE},
                        .rest = {.u = u, .file = RESOLVE_NO_FILE}};
    Resolver *r = &p->rest;
    for (Node *d = decls; d; d = d->next)
    {
        for (Node *item = import_items(d); item; item = item->next)
        {
            Sym *s = import_new(r, item);
            line_up(&p->names[part_of(s->hash)], s);
        }
        const Node *params = is_function(d) ? callable_params(d) : NULL;
        const Node *of = params && is_self_name(r, params->tok) ? params->Param.type : NULL;
        Sym *s = NULL;
        if (d->kind == AST_StructDecl)
        {
            s = struct_new(&p->structs, d->tok, NULL, d);
            declare_members(&p->structs, s, d);
        }
        else
        {
            s = is_function(d) ? function_new(r, NULL, d) : value_new(r, NULL, d);
        }
        if (of)
        {
            const Token *t = res_tok(r, of->tok);
            uint32_t hash = (uint32_t)sym_hash(r->u->src + t->start, t->len, 0);
            line_up(&p->methods[part_of(hash)], s);
        }
        else if (s)
        {
            line_up(&p->names[part_of(s->hash)], s);
        }
        r->errors += d->kind == AST_StructLit;
    }
}

void resolve_pieces(Resolver *r, const Unit *u, const char *domain, uint32_t domain_len,
                    ResolvePiece *p, uint32_t n, ResolvePart *part)
{
    *r = (Resolver){.u = u, .file = RESOLVE_NO_FILE, .domain = domain, .domain_len = domain_len};
    uint32_t structs = 0, rest = 0, buckets = 1u << RESOLVE_PART_BITS;
    for (uint32_t i = 0; i < n; i++)
    {
        structs += p[i].structs.syms.len;
    }
    for (uint32_t i = 0, at = 0; i < n; i++)
    {
        p[i].structs_at = at;
        p[i].rest_at = structs + rest;
        at += p[i].structs.syms.len;
        rest += p[i].rest.syms.len;
        r->errors += p[i].structs.errors + p[i].rest.errors;
    }
    r->syms.len = r->syms.cap = structs + rest;
    r->syms.data = REGION_NEW(CHECK, Sym *, r->syms.len + 1);
    while (buckets < r->syms.len)
    {
        buckets *= 2;
    }
    r->scope = scope_new(NULL, buckets);
    for (uint32_t i = 0; i < RESOLVE_PARTS; i++)
    {
        part[i] = (ResolvePart){.table = *r->scope, .r = *r};
        part[i].r.scope = &part[i].table; // (the same buckets, and its own count)
    }
}

void resolve_listed(Resolver *r, const ResolvePiece *p)
{
    const Resolver *in = &p->structs, *rest = &p->rest;
    for (uint32_t i = 0; i < in->syms.len; i++)
    {
        in->syms.data[i]->id += p->structs_at;
        r->syms.data[p->structs_at + i] = in->syms.data[i];
    }
    if (rest->syms.len) // (their part, that has them in its core's cache, gives them their numbers)
    {
        memcpy(&r->syms.data[p->rest_at], rest->syms.data, rest->syms.len * sizeof(Sym *));
    }
}

void resolve_part(ResolvePart *part, uint32_t k, const ResolvePiece *p, uint32_t n)
{
    Resolver *r = &part->r;
    for (uint32_t i = 0; i < n; i++)
    {
        for (Sym *s = p[i].names[k].first, *next; s; s = next)
        {
            next = s->next;
            if (s->kind != SYM_STRUCT) // (a struct's is given by resolve_listed, maybe now)
            {
                s->id += p[i].rest_at;
            }
            put(r, r->scope, s, 0);
        }
    }
    for (uint32_t i = 0; i < n; i++)
    {
        for (Sym *s = p[i].methods[k].first, *next; s; s = next)
        {
            next = s->next;
            s->id += p[i].rest_at;
            const Node *type = callable_params(s->decl)->Param.type;
            Sym *of = type->kind == AST_TypeName && type->aux == 0
                          ? find_tok(r, r->scope, type->tok)
                          : NULL;
            if (of && of->kind == SYM_STRUCT)
            {
                s->owner = of;
                put(r, of->members, s, 1);
            }
            else
            {
                VEC_PUSH(CHECK, &part->left, s);
            }
        }
    }
}

static void groups_add(Resolver *r, const Resolver *of)
{
    for (uint32_t i = 0; i < of->groups.len; i++)
    {
        VEC_PUSH(CHECK, &r->groups, of->groups.data[i]);
    }
}

int resolve_end(Resolver *r, const ResolvePiece *p, uint32_t n, const ResolvePart *part)
{
    VEC(Sym *) left = {0};
    for (uint32_t i = 0; i < n; i++)
    {
        groups_add(r, &p[i].structs);
        for (uint32_t k = 0; k < p[i].rest.names.len; k++)
        {
            VEC_PUSH(CHECK, &r->names, p[i].rest.names.data[k]);
        }
    }
    for (uint32_t i = 0; i < RESOLVE_PARTS; i++)
    {
        r->errors += part[i].r.errors;
        r->scope->count += part[i].table.count;
        groups_add(r, &part[i].r);
        for (uint32_t k = 0; k < part[i].left.len; k++)
        {
            VEC_PUSH(CHECK, &left, part[i].left.data[k]);
        }
    }
    if (left.len > 1)
    {
        qsort(left.data, left.len, sizeof(Sym *), sym_order);
    }
    for (uint32_t i = 0; i < left.len && !r->errors; i++) // `self: <module>`
    {
        Home home = callable_home(r, callable_params(left.data[i]->decl));
        if (!home.scope || scope_same(home.scope, left.data[i]))
        {
            return 0; // (definitions of one name are put in the order they are written)
        }
        put(r, home.scope, left.data[i], 0);
    }
    if (!r->errors)
    {
        clause_check(r);
    }
    return !r->errors;
}
