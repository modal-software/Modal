// check.c (v3): names, invocations, expressions and statements inside bodies (stage 3a).
//
// Before anything can be generated, every body is resolved and typed:
//   - a name is a local, a parameter, `self`, a module-level declaration, an import binding, a
//     member reached through implicit self (when the domain enables it), or it is an error
//   - `f(args)` must name a function; the number of arguments selects the definition (any of
//     them, for an overload set) and each argument must fit its parameter
//   - `value.name` and `value.name(args)` are resolved through the type of `value`, which is also
//     where use across domains is recorded: a member another domain uses is public
//   - `T.name(args)` on a struct type calls the method on a fresh zero value (a constructor)
//   - a local takes the type of its initializer; a return must fit the declared type
// What this stage does not cover (arms, unions, views, literals of functions...) is not an error:
// the part of the program that holds it is typed as "anything" and its category is noted (check.h).
#include "v3/base/ptime.h"
#include "v3/sema/bodies.h"
#include "v3/sema/edit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- diagnostics ----------------------------------------------------------------------------


void ck_error(Ck *c, DiagCode code, uint32_t tok, const char *a0, const char *a1, const char *a2,
              const char *a3)
{
    const Token *t = ck_tok(c->m, tok);
    if (c->quiet)
    {
        return;
    }
    if (!job_loud(c))
    {
        ck_alone(c);
    }
    checked_said(c, code, tok, (const char *const[]){a0, a1, a2, a3});
    if (!diag_is_warning(code))
    {
        // after 20 the rest are counted but not printed (v2's MAX_REPORTED): a mistake repeated
        // across a large file should not bury the first reports
        int enough = c->errors >= CK_MAX_REPORTED;
        c->errors++;
        c->m->errors += !c->job; // (a job writes nothing of the program's)
        if (enough && !diag_keeping()) // (one that is kept is counted when it is said)
        {
            return;
        }
    }
    diag_report(&(Diag){.code = code,
                        .at = {c->m->file, t->start, t->start + (t->len ? t->len : 1)},
                        .args = {a0, a1, a2, a3}});
}

const char *ck_text(const Mod *m, uint32_t tok)
{
    const Token *t = ck_tok(m, tok);
    char *s = REGION_NEW(CHECK, char, (size_t)t->len + 1);
    memcpy(s, m->unit.src + t->start, t->len);
    s[t->len] = 0;
    return s;
}

const char *ck_type(Ck *c, TypeId t)
{
    char *s = REGION_NEW(CHECK, char, 128);
    return type_str(&c->ts, t, s, 128);
}

const char *ck_text_n(const char *s, uint32_t len)
{
    char *r = REGION_NEW(CHECK, char, (size_t)len + 1);
    memcpy(r, s, len);
    r[len] = 0;
    return r;
}

void ck_note_out_at(Ck *c, uint32_t category, const char *f, int l)
{
    if (getenv("MODAL3_OUT_WHY")) // which line of the checker left a program out (a debugging aid)
    {
        fprintf(stderr, "out %x at %s:%d\n", category, f, l);
    }
    c->out |= category;
}

// ---- the table of what is known of a node ---------------------------------------------------

// A node is at least 16 bytes, on 8: its place in the parse region is its number. The region is
// address space, so the table by number costs memory only where there are nodes.
#define NODE_PLACE(c, n) (((uintptr_t)(n) - (uintptr_t)(c)->nodes) >> 3)
#define NODE_PLACES (REGION_RESERVE >> 3) // (the files parsed by other workers are in it: front.c)

static uint32_t info_new(Ck *c)
{
    Region *r = &regions[REGION_INFO];
    if (!c->infos)
    {
        region_slices(r, sizeof(NodeInfo)); // (a worker's part has its own place in the one table)
        c->infos = REGION_ZNEW(r, NodeInfo, 1); // (0 is none)
        c->node_at = (uint32_t *)region_base(&regions[REGION_NODEAT]);
        c->nodes = region_base(&regions[REGION_PARSE]);
        region_whole(&regions[REGION_NODEAT]);
    }
    return (uint32_t)(REGION_ZNEW(r, NodeInfo, 1) - c->infos);
}

void ck_info_start(Ck *c)
{
    if (!c->infos)
    {
        info_new(c);
    }
}

static uint32_t spec_slot(const Ck *c, const Node *n, uint32_t spec)
{
    uint32_t mask = c->spec_cap - 1;
    uint32_t i = (uint32_t)(((uintptr_t)n >> 3) + spec * 0x85EBCA6Bu) & mask; // (nodes near in memory stay near)
    while (c->spec_at[i].node && (c->spec_at[i].node != n || c->spec_at[i].spec != spec))
    {
        i = (i + 1) & mask;
    }
    return i;
}

static void spec_put(Ck *c, const Node *n, uint32_t spec, uint32_t at)
{
    if ((c->spec_used + 1) * 2 > c->spec_cap)
    {
        SpecInfo *old = c->spec_at;
        uint32_t old_cap = c->spec_cap;
        c->spec_cap = old_cap ? old_cap * 2 : 1024;
        c->spec_at = REGION_ZNEW(CHECK, SpecInfo, c->spec_cap);
        for (uint32_t k = 0; k < old_cap; k++)
        {
            if (old[k].node)
            {
                c->spec_at[spec_slot(c, old[k].node, old[k].spec)] = old[k];
            }
        }
    }
    c->spec_used++;
    c->spec_at[spec_slot(c, n, spec)] = (SpecInfo){n, spec, at};
}

void ck_info_beside(Ck *c, const Node *n, uint32_t spec, uint32_t at)
{
    spec_put(c, n, spec, at);
}

static NodeInfo *spec_info(Ck *c, const Node *n, uint32_t spec, int add)
{
    uint32_t i = c->spec_cap ? spec_slot(c, n, spec) : 0;
    if (c->spec_cap && c->spec_at[i].node)
    {
        return &c->infos[c->spec_at[i].at];
    }
    if (c->job) // what the bodies of the rounds before left is in the program's table
    {
        const Ck *p = job_program(c);
        uint32_t k = p->spec_cap ? spec_slot(p, n, spec) : 0;
        if (p->spec_cap && p->spec_at[k].node)
        {
            return &c->infos[p->spec_at[k].at];
        }
    }
    if (!add)
    {
        return NULL;
    }
    uint32_t at = info_new(c);
    spec_put(c, n, spec, at);
    if (c->job)
    {
        job_beside(c, n, spec, at);
    }
    return &c->infos[at];
}

// What is known of a node, in the specialization being checked (none: the node as written).
NodeInfo *ck_info(Ck *c, const Node *n, int add)
{
    if (!c->infos)
    {
        if (!add)
        {
            return NULL;
        }
        info_new(c);
    }
    if (c->spec_id || NODE_PLACE(c, n) >= NODE_PLACES) // (or a node that is not of the parse region)
    {
        return spec_info(c, n, c->spec_id, add);
    }
    uint32_t *at = &c->node_at[NODE_PLACE(c, n)];
    if (!*at)
    {
        if (!add)
        {
            return NULL;
        }
        *at = info_new(c);
        if (c->job)
        {
            job_placed(c, (uint32_t)NODE_PLACE(c, n));
        }
    }
    return &c->infos[*at];
}

uint32_t *ck_info_place(const Ck *c, const Node *n)
{
    return NODE_PLACE(c, n) < NODE_PLACES ? &c->node_at[NODE_PLACE(c, n)] : NULL;
}

void ck_info_forget(Ck *c, const void *nodes, size_t bytes)
{
    memset(&c->node_at[NODE_PLACE(c, nodes)], 0, (bytes >> 3) * sizeof(uint32_t));
}

TypeId set_type(Ck *c, const Node *n, TypeId t)
{
    ck_info(c, n, 1)->type = t;
    return t;
}

// ---- locals ---------------------------------------------------------------------------------

int same_text(const Mod *m, uint32_t a, uint32_t b)
{
    const Token *x = ck_tok(m, a), *y = ck_tok(m, b);
    return x->len == y->len && memcmp(m->unit.src + x->start, m->unit.src + y->start, x->len) == 0;
}

int local_find(Ck *c, uint32_t tok)
{
    for (int i = (int)c->locals.len - 1; i >= 0; i--)
    {
        if (same_text(c->m, c->locals.data[i].tok, tok))
        {
            return i;
        }
    }
    return -1;
}

void push_local(Ck *c, uint32_t tok, TypeId type, int mut)
{
    for (int i = (int)c->locals.len - 1; i >= (int)c->block_base; i--)
    {
        if (same_text(c->m, c->locals.data[i].tok, tok))
        {
            ck_error(c, DIAG_LOCAL_REDECLARED, tok, ck_text(c->m, tok), NULL, NULL, NULL);
            return;
        }
    }
    VEC_PUSH(CHECK, &c->locals,
             ((Local){.tok = tok,
                      .type = type,
                      .mut = (uint8_t)mut,
                      // (the body's own block ends with the function, as its parameters do)
                      .key = c->in_body && pw_may_carry(c, type) ? pw_new_key(c) : 0,
                      .block = c->block_base == c->body_base ? c->fn_base : c->block_base}));
    if (!c->mv_on && type >= T__PRIM_COUNT &&
        (type_kind(&c->ts, type) == T_STRUCT || type_kind(&c->ts, type) == T_ARRAY))
    {
        c->mv_on = type_owns(c, type); // an owner: its moves are followed from here on
    }
}

// ---- names ----------------------------------------------------------------------------------

TypeId self_type(Ck *c)
{
    return c->owner ? type_sym(&c->ts, T_STRUCT, c->owner) : T_MODULE;
}

static const Scope *self_scope(Ck *c)
{
    return c->owner ? c->owner->members : c->m->r.scope;
}

static Sym *domain_function(Ck *c, uint32_t tok) // a function of the domain's mod.modal
{
    const Mod *man = c->ms->domains.data[c->m->domain].manifest;
    const Token *t = ck_tok(c->m, tok);
    Sym *s =
        man && man != c->m ? scope_find(man->r.scope, c->m->unit.src + t->start, t->len) : NULL;
    if (s && s->kind == SYM_CONST && s->decl->kind == AST_Define && s->decl->Define.value &&
        s->decl->Define.value->kind != AST_FnLit && !ast_import_root(s->decl->Define.value))
    {
        return s; // the domain's configuration: a compile-time value (`max_ram`)
    }
    return s && s->kind == SYM_METHOD ? s : NULL;
}

// Is the name brought in by a `.*` import of the file?
int wildcard_provides(Ck *c, uint32_t tok)
{
    reads_beyond(tok, 0);
    for (const Node *d = c->m->unit.root->Module.decls; d; d = d->next)
    {
        const Node *w = d->kind == AST_ImportAll ? d
                        : d->kind == AST_Define  ? d->Define.value
                                                 : NULL;
        if (w && w->kind == AST_ImportAll &&
            (!module_chain_known(c->ms, c->m, w) || module_member(c->ms, c->m, w, tok)))
        {
            return 1; // (an external module's names cannot be listed: it may provide this one)
        }
    }
    return 0;
}

static int is_int_name(Ck *c, uint32_t tok)
{
    return type_is_int(prim_type(c->m, tok));
}

NameKind find_name(Ck *c, uint32_t tok, Sym **sym, TypeId *type)
{
    const Mod *m = c->m;
    const Token *t = ck_tok(m, tok);
    const char *s = m->unit.src + t->start;
    *sym = NULL;
    *type = T_EXTERN;
    if (ck_tok_is(m, tok, "self"))
    {
        *type = self_type(c);
        return c->has_self ? NAME_SELF : NAME_MISSING;
    }
    int li = local_find(c, tok);
    if (li >= 0)
    {
        if (c->literal && (uint32_t)li < c->fn_base)
        {
            fnlit_read_outer(c, tok, li); // a capture: the literal reads a local around it
        }
        *type = c->locals.data[li].type;
        return NAME_LOCAL;
    }
    if ((s[0] == 't' && ck_tok_is(m, tok, "true")) || (s[0] == 'f' && ck_tok_is(m, tok, "false")))
    {
        *type = T_BOOL;
        return NAME_BUILTIN;
    }
    if (s[0] == 'n' && ck_tok_is(m, tok, "nil"))
    {
        *type = T_NIL;
        return NAME_BUILTIN;
    }
    if (t->kind == TOK_WRITE)
    {
        return NAME_BUILTIN;
    }
    if ((*sym = scope_find(m->r.scope, s, t->len)))
    {
        return NAME_SYMBOL;
    }
    if (c->implicit_self && c->has_self && c->owner &&
        (*sym = scope_find(self_scope(c), s, t->len)))
    {
        return NAME_MEMBER;
    }
    if ((*sym = domain_function(c, tok)))
    {
        return NAME_SYMBOL;
    }
    // the language's primitives, after every declaration: a program's own wins
    if (ck_tok_is(m, tok, "sizeof") || ck_tok_is(m, tok, "alignof") ||
        ck_tok_is(m, tok, "offsetof") || ck_tok_is(m, tok, "fieldsof") ||
        ck_tok_is(m, tok, "load") || ck_tok_is(m, tok, "typeof") || ck_tok_is(m, tok, "trap") ||
        ck_tok_is(m, tok, "panic") || is_int_name(c, tok))
    {
        return NAME_BUILTIN;
    }
    return wildcard_provides(c, tok) ? NAME_WILDCARD : NAME_MISSING;
}

// The first member of that name of a struct of this file, in order of declaration.
const Sym *member_named(const Ck *c, uint32_t tok)
{
    reads_beyond(tok, 1);
    const Mod *m = c->m;
    const Token *t = ck_tok(m, tok);
    for (uint32_t i = 0; i < m->r.syms.len; i++)
    {
        const Sym *s = m->r.syms.data[i];
        if (s->owner && s->len == t->len && !memcmp(s->name, m->unit.src + t->start, t->len))
        {
            return s;
        }
    }
    return NULL;
}

// If some struct of this file has a member with this name, says how to reach it.
static void report_missing(Ck *c, uint32_t tok, int is_call)
{
    const Mod *m = c->m;
    if (ck_tok_is(m, tok, "self"))
    {
        ck_error(c, DIAG_SELF_NOT_DECLARED, tok, NULL, NULL, NULL, NULL);
        return;
    }
    const Sym *s = member_named(c, tok);
    if (s)
    {
        ck_error(
            c, s->owner == c->owner && c->has_self ? DIAG_MEMBER_NEEDS_SELF : DIAG_MEMBER_NOT_FREE,
            tok, ck_text(m, tok), fn_name(s->owner), NULL, NULL);
        return;
    }
    ck_error(c, is_call ? DIAG_NOT_DECLARED_CALL : DIAG_NOT_DECLARED, tok, ck_text(m, tok), NULL,
             NULL, NULL);
}

// `print := import("std").io.print`, `put := import("std").sys.put`: the std functions the compiler
// knows by their path.
static int is_std_path(Ck *c, Sym *s, const char *member, const char *module)
{
    if (!s || s->kind != SYM_IMPORT || s->decl->kind != AST_Define)
    {
        return 0;
    }
    const Mod *home = mod_at(c->ms, s->unit);
    const Node *v = s->decl->Define.value;
    if (!v || v->kind != AST_Selector || !ck_tok_is(home, v->tok, member))
    {
        return 0;
    }
    v = v->Selector.target;
    if (v->kind != AST_Selector || !ck_tok_is(home, v->tok, module))
    {
        return 0;
    }
    v = v->Selector.target;
    return v->kind == AST_Import &&
           (ck_tok_is(home, v->tok, "std") || ck_tok_is(home, v->tok, "\"std\""));
}

static int is_std_print(Ck *c, Sym *s)
{
    return is_std_path(c, s, "print", "io");
}

static void compile_time_value(Ck *c, Sym *s, uint32_t tok);
static void note_global(Ck *c, Sym *s, uint32_t tok);
static void note_field(Ck *c, const Sym *field, uint32_t tok);

// ---- members and types ----------------------------------------------------------------------

void ck_note_use(Ck *c, Sym *member)
{
    if (mod_at(c->ms, member->unit)->domain != c->m->domain)
    {
        module_use(c->ms, member, mod_at(c->ms, member->unit)->provided ? UINT32_MAX : c->m->domain);
        checked_fact(c, 'u', member, 0, 0);
    }
}

static Sym *find_member(Ck *c, Sym *st, uint32_t tok, int is_call)
{
    const Token *t = ck_tok(c->m, tok);
    const char *name = c->m->unit.src + t->start;
    Sym *member = scope_find(st->members, name, t->len);
    if (member && !is_call && member->kind == SYM_METHOD) // `x.n1`: the field, not its accessor
    {
        for (Sym *o = member->next; o; o = o->next)
        {
            if (o->kind == SYM_FIELD && o->len == t->len && memcmp(o->name, name, t->len) == 0)
            {
                member = o;
                break;
            }
        }
    }
    if (!member)
    {
        ck_error(c, DIAG_NO_MEMBER, tok, fn_name(st), ck_text(c->m, tok), NULL, NULL);
        return NULL;
    }
    ck_note_use(c, member);
    return member;
}

static void say_of_body(void *to, DiagCode code, uint32_t tok, const char *a0, const char *a1)
{
    ck_error(to, code, tok, a0, a1, NULL, NULL);
}

// Is `target.name` a path through modules that leads nowhere, or out of reach? Then it is said.
static int path_refused(Ck *c, const Node *target, uint32_t name)
{
    const Node *base = target;
    while (base->kind == AST_Selector)
    {
        base = base->Selector.target;
    }
    if (base->kind == AST_Ident && local_find(c, base->tok) >= 0)
    {
        return 0; // (a local with the name of an import is not the import)
    }
    return module_path_refused(c->ms, c->m, target, name, &(PathSay){say_of_body, c});
}

// An import written in a body: may it be from here, and are the names it picks there?
static void check_import(Ck *c, const Node *n)
{
    if (n->kind == AST_Import)
    {
        module_import_refused(c->ms, c->m, n, &(PathSay){say_of_body, c});
    }
    else if (n->kind == AST_ImportPick)
    {
        check_expr(c, n->ImportPick.chain);
        for (const Node *item = n->ImportPick.items; item; item = item->next)
        {
            path_refused(c, n->ImportPick.chain, item->tok);
        }
    }
    else if (n->kind == AST_ImportAll)
    {
        check_expr(c, n->ImportAll.chain);
    }
}

// ---- invocations ----------------------------------------------------------------------------

static int count_list(const Node *n)
{
    int k = 0;
    for (; n; n = n->next)
    {
        k++;
    }
    return k;
}

static int arity_of(Ck *c, Sym *fn)
{
    return count_list(fn_params(c, fn));
}

static int count_contexts(Ck *c, Sym *fn)
{
    int k = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        k += (p->flags & AST_F_CONTEXT) != 0;
    }
    return k;
}

// How few arguments take a call: the parameters after the last that has no default may be left out.
static int least_args(Ck *c, Sym *fn)
{
    int n = 0, k = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        k++;
        if (!p->Param.deflt || (p->flags & AST_F_PATTERN))
        {
            n = k;
        }
    }
    return n;
}

static int takes_count(Ck *c, Sym *fn, int argc)
{
    int arity = arity_of(c, fn), contexts = count_contexts(c, fn);
    return argc == arity || (contexts && arity - contexts == argc) ||
           (argc < arity && argc >= least_args(c, fn) && !contexts);
}

// Do two definitions of one name take the same parameter types (one group of clauses)?
static int same_group(Ck *c, Sym *a, Sym *b)
{
    const Node *pa = fn_params(c, a), *pb = fn_params(c, b);
    for (; pa && pb; pa = pa->next, pb = pb->next)
    {
        if (sym_param_type(c, a, pa) != sym_param_type(c, b, pb))
        {
            return 0;
        }
    }
    return !pa && !pb;
}

// The clause a pattern that does not match goes on to: the next definition of the same types.
static Sym *next_clause(Ck *c, Sym *fn)
{
    reads_found(fn); // (its face has the ones of its name that are after it)
    int patterns = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        patterns |= (p->flags & AST_F_PATTERN) != 0;
    }
    for (Sym *s = patterns ? fn->next_overload : NULL; s; s = s->next_overload)
    {
        if (s->kind == SYM_METHOD && same_group(c, fn, s))
        {
            return s;
        }
    }
    return NULL;
}

static int typed_overloads(Ck *c, Sym *first, int argc)
{
    Sym *seen = NULL;
    for (Sym *s = first; s; s = s->kind == SYM_METHOD ? s->next_overload : NULL)
    {
        if (s->kind != SYM_METHOD || !takes_count(c, s, argc))
        {
            continue;
        }
        if (!seen)
        {
            seen = s;
        }
        else if (!same_group(c, seen, s))
        {
            return 1;
        }
    }
    return 0;
}

static void param_list_text(Ck *c, Sym *fn, char *buf, size_t cap)
{
    size_t n = (size_t)snprintf(buf, cap, "(");
    for (const Node *p = fn_params(c, fn); p && n < cap; p = p->next)
    {
        n += (size_t)snprintf(buf + n, cap - n, "%s%s", p == fn_params(c, fn) ? "" : ", ",
                              ck_type(c, sym_param_type(c, fn, p)));
    }
    if (n < cap)
    {
        snprintf(buf + n, cap - n, ")");
    }
}

static const char *place_of(Ck *c, Sym *s) // `file:line`
{
    Mod *home = mod_at(c->ms, s->unit);
    uint32_t line, col;
    diag_position(home->file, ck_tok(home, s->tok)->start, &line, &col);
    reads_place_of(s);
    char *r = REGION_NEW(CHECK, char, 600);
    snprintf(r, 600, "%s:%u", home->unit.path, line);
    return r;
}

// Picks the definition whose parameter count matches (any one, for an overload set). Returns NULL
// after reporting when none does.
static Sym *select_overload(Ck *c, uint32_t at, Sym *first, int argc)
{
    for (Sym *s = first; s; s = s->next_overload)
    {
        if (takes_count(c, s, argc))
        {
            return s;
        }
    }
    char *accepted = REGION_NEW(CHECK, char, 96);
    size_t len = 0;
    int defs = 0;
    accepted[0] = 0;
    for (Sym *s = first; s; s = s->next_overload)
    {
        if (len < 88)
        {
            len += (size_t)snprintf(accepted + len, 96 - len, "%s%d", defs ? " or " : "",
                                    arity_of(c, s));
        }
        defs++;
    }
    char *takes = REGION_NEW(CHECK, char, 128), *given = REGION_NEW(CHECK, char, 32);
    snprintf(takes, 128, "%s argument%s", accepted,
             (defs == 1 && accepted[0] == '1' && !accepted[1]) ? "" : "s");
    snprintf(given, 32, "%d %s given", argc, argc == 1 ? "is" : "are");
    ck_error(c, DIAG_ARGUMENT_COUNT, at, fn_name(first), takes, given, place_of(c, first));
    return NULL;
}

// How a value is written, for a report: a name, a path of names (`p.x`), a literal as it is in the
// source; NULL for anything longer.
const char *value_text(Ck *c, const Node *n)
{
    const Token *t = ck_tok(c->m, n->tok);
    if (n->kind == AST_Ident || n->kind == AST_NumberLit || n->kind == AST_StringLit)
    {
        return ck_text(c->m, n->tok);
    }
    if (n->kind == AST_Selector)
    {
        const char *base = value_text(c, n->Selector.target);
        if (!base)
        {
            return NULL;
        }
        char *s = REGION_NEW(CHECK, char, strlen(base) + t->len + 2);
        sprintf(s, "%s.%.*s", base, (int)t->len, c->m->unit.src + t->start);
        return s;
    }
    return NULL;
}

// What a value-for-reference mismatch adds: how to write what is meant, with the value's text.
static const char *reference_hint(Ck *c, TypeId from, TypeId to, const char *text)
{
    char *b = REGION_NEW(CHECK, char, 200);
    b[0] = 0;
    const Types *ts = &c->ts;
    if (type_kind(ts, to) == T_PTR && type_ref(ts, to) == from)
    {
        snprintf(b, 200, ": pass a reference to it, `&%s`", text ? text : "x");
    }
    else if (type_kind(ts, from) == T_PTR && type_ref(ts, from) == to)
    {
        snprintf(b, 200, ": it is a reference, and `*%s` is the value it points to",
                 text ? text : "x");
    }
    else if (is_std_type(c, to) && from != to)
    {
        snprintf(b, 200, ": a value where a type is taken; its type is `typeof(%s)`",
                 text ? text : "x");
    }
    return b;
}

static void not_the_type(Ck *c, const Node *a, int index, Sym *fn, const Node *param, TypeId at,
                         TypeId pt)
{
    Mod *home = mod_at(c->ms, fn->unit);
    char *idx = REGION_NEW(CHECK, char, 12);
    snprintf(idx, 12, "%d", index);
    const char *text = value_text(c, a);
    const char *hint = reference_hint(c, at, pt, text);
    char *got = REGION_NEW(CHECK, char, 300), *fname = REGION_NEW(CHECK, char, 200);
    snprintf(got, 300, "%s%s", ck_type(c, at), hint);
    if (text)
    {
        snprintf(fname, 200, "argument %d of '%s', parameter '%s'", index, fn_name(fn),
                 ck_text(home, param->tok));
        ck_error(c, DIAG_ARGUMENT_FITS_NAMED, a->tok, text, ck_type(c, pt), got, fname);
    }
    else
    {
        snprintf(fname, 200, "'%s' (parameter '%s')", fn_name(fn), ck_text(home, param->tok));
        ck_error(c, DIAG_ARGUMENT_FITS, a->tok, idx, fname, ck_type(c, pt), got);
    }
}

TypeId default_type(const Node *v)
{
    return v->kind == AST_StringLit ? T_STR : v->kind == AST_Ident ? T_BOOL : T_INT_LIT;
}

// What a call leaves out is a literal of the function's own file, and it is there that one which
// does not fit is said. It is shared by every call: nothing is noted in it.
static void check_default(Ck *c, Sym *fn, const Node *param, int index)
{
    const Node *v = param->Param.deflt;
    TypeId at = default_type(v), pt = sym_param_type(c, fn, param);
    Mod *caller = c->m;
    c->m = mod_at(c->ms, fn->unit);
    if (union_type(c, pt))
    {
        check_side(c, v, at, pt);
    }
    else if (!fits(c, at, pt))
    {
        not_the_type(c, v, index, fn, param, at, pt);
    }
    else
    {
        check_bounds(c, v, pt);
    }
    c->m = caller;
}

static void check_args(Ck *c, Node *args, Sym *fn, const TypeId *pretyped, int skip_contexts)
{
    const Node *param = fn ? fn_params(c, fn) : NULL;
    int index = 1;
    for (Node *a = args; a; a = a->next, index++)
    {
        while (skip_contexts && param && (param->flags & AST_F_CONTEXT))
        {
            param = param->next; // the call leaves it out: it is the caller's own
        }
        const Spec *made = fn ? spec_of(c, fn) : NULL;
        if (param && made && spec_type_param(made, param))
        {
            c->type_arg = a->kind == AST_Ident; // a type the call gave: the specialization is for it
            check_expr(c, a);
            c->type_arg = 0;
            param = param->next;
            continue;
        }
        TypeId pt = param ? sym_param_type(c, fn, param) : T_NONE;
        TypeId named;
        if (param && a->kind == AST_Ident && is_std_type(c, pt) && is_named_type(c, a, &named))
        {
            // `describe(point)`, `describe(u32)`: a type where std's type is taken is its
            // descriptor, a value the compiler makes (as typeof(point) is)
            if (prim_type(c->m, a->tok) == T_NONE)
            {
                c->type_arg = 1;
                check_expr(c, a);
                c->type_arg = 0;
            }
            set_type(c, a, pt);
            param = param->next;
            continue;
        }
        if (param && a->kind == AST_StructLit &&
            a->aux == 3) // `sum({})`: the parameter's zero value
        {
            c->expect = pt;
        }
        TypeId into = param && union_type(c, pt) ? pt : T_NONE; // given one of its sides
        if (into != T_NONE && !pretyped)
        {
            c->expect = into;
        }
        TypeId at = pretyped ? pretyped[index - 1] : check_expr(c, a);
        if (pretyped && into != T_NONE && at != into && at != T_NONE && at != T_VOID &&
            at != T_EXTERN)
        {
            at = set_type(c, a, give_side(c, a, at, into));
        }
        if (at == T_VOID)
        {
            char *n = REGION_NEW(CHECK, char, 12);
            snprintf(n, 12, "%d", index);
            ck_error(c, DIAG_ARGUMENT_NO_VALUE, a->tok, n, NULL, NULL, NULL);
        }
        if (at >= T__PRIM_COUNT && type_kind(&c->ts, at) == T_STRUCT)
        {
            fx_frame(c, at); // given by value: a copy
        }
        if (!param)
        {
            continue;
        }
        if (fn && fits(c, at, pt) &&
            (type_kind(&c->ts, pt) == T_STRUCT || type_kind(&c->ts, pt) == T_ARRAY))
        {
            mv_take(c, a, 0, MV_ARG, fn); // by value: an owner moves to the parameter
        }
        if (fits(c, at, pt) && !check_bounds(c, a, pt))
        {
            param = param->next;
            continue;
        }
        if (!fits(c, at, pt))
        {
            if (param->flags & AST_F_PATTERN) // a pattern has no name: say the type
            {
                char *idx = REGION_NEW(CHECK, char, 12);
                snprintf(idx, 12, "%d", index);
                ck_error(c, DIAG_ARGUMENT_FITS_PATTERN, a->tok, idx, fn_name(fn), ck_type(c, at),
                         ck_type(c, pt));
                param = param->next;
                continue;
            }
            not_the_type(c, a, index, fn, param, at, pt);
        }
        param = param->next;
    }
    for (; param; param = param->next, index++)
    {
        if (param->Param.deflt)
        {
            check_default(c, fn, param, index);
        }
    }
}

// A call that leaves its context arguments out gets them from the caller: each is its own value of
// that name (a local or a parameter; `site` is where the call is). 0 after saying which is missing.
static int fill_contexts(Ck *c, Sym *fn, uint32_t at)
{
    Mod *home = mod_at(c->ms, fn->unit);
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        if (!(p->flags & AST_F_CONTEXT))
        {
            continue;
        }
        const Token *name = ck_tok(home, p->tok);
        int found = 0;
        for (int i = (int)c->locals.len - 1; i >= 0 && !found; i--)
        {
            const Token *l = ck_tok(c->m, c->locals.data[i].tok);
            found = l->len == name->len &&
                    !memcmp(c->m->unit.src + l->start, home->unit.src + name->start, name->len);
        }
        if (!found && name->len == 4 && !memcmp(home->unit.src + name->start, "site", 4) &&
            resolve_type(c, home, p->Param.type, fn->owner, 0) == T_STR)
        {
            continue; // the compiler knows where this call is
        }
        if (!found)
        {
            const char *w = ck_text(home, p->tok);
            ck_error(c, DIAG_CONTEXT_MISSING, at, fn_name(fn), w, NULL, NULL);
            return 0;
        }
    }
    return 1;
}

// Overloads of one count told apart by the function they are given (study, I1): a literal of one
// parameter fits `function(T)`, one of two `function(u64, T)` (`xs.each(x: ...)`, `xs.each((i, x):
// ...)`). The first definition, in the order written, every literal fits; NULL when no argument is
// a literal given to a `function(...)`, or none fits (the usual way decides).
static Sym *select_by_literals(Ck *c, const Node *args, Sym *first, int argc)
{
    int literals = 0;
    for (const Node *a = args; a; a = a->next)
    {
        literals += a->kind == AST_FnLit;
    }
    if (!literals || !first->next_overload)
    {
        return NULL;
    }
    for (Sym *s = first; s; s = s->kind == SYM_METHOD ? s->next_overload : NULL)
    {
        if (s->kind != SYM_METHOD || arity_of(c, s) != argc)
        {
            continue;
        }
        int ok = 1, told = 0;
        const Node *p = fn_params(c, s);
        for (const Node *a = args; a && p && ok; a = a->next, p = p->next)
        {
            const Node *pt = p->Param.type;
            if (a->kind != AST_FnLit || !pt || pt->kind != AST_TypeFunc)
            {
                continue;
            }
            told = 1;
            ok = count_list(a->kid[0]) == count_list(pt->TypeFunc.params);
        }
        if (ok && told)
        {
            return s;
        }
    }
    return NULL;
}

// What the call of fn gives. When nobody wrote its type and its body was not checked yet, it is not known:
// that is said here, where it is asked (inferred.c puts them in an order in which this is rare).
static TypeId result_of_call(Ck *c, Sym *fn, uint32_t at)
{
    TypeId t = fn_ret_type(c, fn);
    uint32_t turn;
    if (t == T_NONE && fn && fn->vstate != 2 && fn->decl && inferred_fn(c, fn->decl, &turn))
    {
        ck_error(c, DIAG_RESULT_UNKNOWN, at, ck_text_n(fn->name, fn->len), NULL, NULL, NULL);
        return T_EXTERN; // (said once: nothing more about the value)
    }
    return t;
}

TypeId call_function(Ck *c, Node *call, uint32_t at, Sym *first)
{
    if (call->flags & AST_F_STAGED)
    {
        stage_by_address(c, call, first, T_NONE); // `xs.(push: v)` is push(&xs, v)
    }
    Node *args = call->Call.args;
    int argc = count_list(args);
    Sym *fn = select_by_literals(c, args, first, argc);
    if (fn)
    {
        // `xs.each(x: ...)` or `xs.each((i, x): ...)`: the literal's parameter count told which
    }
    else if (typed_overloads(c, first, argc))
    {
        // overloads of one arity are told by the types of the arguments
        TypeId types[64];
        int n = 0;
        for (Node *a = args; a; a = a->next)
        {
            TypeId t = check_expr(c, a);
            if (n < 64)
            {
                types[n++] = t;
            }
        }
        fn = NULL;
        for (Sym *s = first; s && !fn; s = s->next_overload)
        {
            if (s->kind != SYM_METHOD || !takes_count(c, s, argc))
            {
                continue;
            }
            int head = 1, ok = 1;
            for (Sym *e = first; e != s; e = e->next_overload)
            {
                head = head && !(takes_count(c, e, argc) && same_group(c, e, s));
            }
            if (!head)
            {
                continue;
            }
            const Node *p = fn_params(c, s);
            int i = 0;
            for (Node *a = args; a && p && ok; a = a->next, p = p->next, i++)
            {
                TypeId pt = sym_param_type(c, s, p);
                ok = fits(c, types[i], pt) && in_bounds(c, a, pt);
            }
            if (ok)
            {
                fn = s;
            }
        }
        if (!fn)
        {
            char *got = REGION_NEW(CHECK, char, 200), *takes = REGION_NEW(CHECK, char, 400);
            size_t len = (size_t)snprintf(got, 200, "(");
            int i = 0;
            for (Node *a = args; a && len < 190; a = a->next, i++)
            {
                len += (size_t)snprintf(got + len, 200 - len, "%s%s", i ? ", " : "",
                                        ck_type(c, types[i]));
            }
            snprintf(got + len, 200 - len, ")");
            len = 0;
            takes[0] = 0;
            for (Sym *s = first; s && len < 300; s = s->next_overload)
            {
                if (s->kind == SYM_METHOD && takes_count(c, s, argc))
                {
                    char one[160];
                    param_list_text(c, s, one, sizeof(one));
                    len += (size_t)snprintf(takes + len, 400 - len, "%s%s", len ? ", " : "", one);
                }
            }
            ck_error(c, DIAG_NO_OVERLOAD, at, fn_name(first), got, takes, NULL);
            return T_NONE;
        }
        check_args(c, args, fn, types, 0);
    }
    else
    {
        fn = select_overload(c, at, first, argc);
        if (!fn)
        {
            check_args(c, args, NULL, NULL, 0);
            return T_NONE;
        }
    }
    if (fn && mod_at(c->ms, fn->unit)->is_manifest && c->fn &&
        !mod_at(c->ms, c->fn->unit)->is_manifest)
    {
        ck_error(c, DIAG_COMPILER_ONLY_FUNCTION, at, ck_text(c->m, at), NULL, NULL, NULL);
    }
    if (fn && !spec_of(c, fn) && fn_is_generic(c, fn)) // made once per type at its calls
    {
        GenericInfo *g = generic_of(c, fn);
        if (!g)
        {
            ck_note_out(c, OUT_TYPEFNS); // (a kind of generic not made yet: 3d)
            check_args(c, args, NULL, NULL, 0);
            return T_EXTERN;
        }
        fn = specialize(c, fn, g, args, at);
        if (!fn)
        {
            for (Node *a = args; a; a = a->next)
            {
                if (a->kind != AST_FnLit && !ck_info(c, a, 0))
                {
                    check_expr(c, a); // (a literal is typed by the call that was reported: not again)
                }
            }
            return T_NONE;
        }
    }
    int fills = fn && count_contexts(c, fn) && argc < arity_of(c, fn);
    if (fills && !fill_contexts(c, fn, at))
    {
        check_args(c, args, NULL, NULL, 0);
        ck_info(c, call, 1)->ref = fn;
        return result_of_call(c, fn, at);
    }
    if (!(typed_overloads(c, first, argc)))
    {
        check_args(c, args, fn, NULL, fills);
    }
    ck_info(c, call, 1)->ref = fn; // the function the call calls
    spec_constant_assert(c, call, fn);
    pw_call(c, call, fn);          // what it is given, as its parameters (G1)
    vw_stores(c, call, fn);        // a view given to a call that keeps it (R71)
    if (fn_fails(fn) && c->handled != call)
    {
        error_goes_up(c, at, fn); // `n := parse(s)`: an error of parse goes up
    }
    if (fn_nil(fn) && c->handled != call)
    {
        ck_error(c, DIAG_NIL_NOT_TAKEN, at, ck_text_n(fn->name, fn->len), NULL, NULL, NULL);
    }
    fx_edge(c, fn,
            (uint8_t)((fn_fails(fn) && c->handled != call ? EE_ERRORS : 0) |
                      (c->guard != call ? EE_PANICS : 0) |
                      (fx_tail_jumps(c, call, fn) ? 0 : EE_GROWS) | EE_CALLS));
    return result_of_call(c, fn, at);
}

// ---- the language's primitives ---------------------------------------------------------------

static uint32_t struct_nfields(Sym *st)
{
    uint32_t n = 0;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        n += m->kind == AST_FieldDecl;
    }
    return n;
}

// `sizeof(u32)`, `alignof(header)`, `fieldsof(p)`: what is asked about is a type, or a value (its
// type). The result is an unsized constant: nothing is left for run time. (v2 lays a struct out
// without the fields nobody reads, but a query keeps all of them: it is the whole struct's.)
static Sym *field_named(Sym *st, const Mod *m, uint32_t tok);
static TypeId check_type_query(Ck *c, Node *call, uint32_t at, const char *what)
{
    Node *arg = call->Call.args;
    int is_offset = !strcmp(what, "offsetof");
    if (!arg || arg->next)
    {
        ck_error(c, DIAG_QUERY_ARGUMENTS, at, what, NULL, NULL, NULL);
        for (Node *a = arg; a; a = a->next)
        {
            check_expr(c, a);
        }
        return T_NONE;
    }
    if (is_offset) // `offsetof(header.len)`: where a field of a struct lies
    {
        Sym *st = arg->kind == AST_Selector ? struct_of(c, check_expr(c, arg->Selector.target))
                                            : NULL;
        Sym *field = st ? field_named(st, c->m, arg->tok) : NULL;
        if (!field)
        {
            ck_error(c, DIAG_QUERY_OFFSETOF, arg->tok, NULL, NULL, NULL, NULL);
            return T_NONE;
        }
        if (st->flags & SYM_F_REGISTERS)
        {
            ck_note_out(c, OUT_PLACEMENT); // a register block's fields say where they are
            return T_INT_LIT;
        }
        uint32_t index = 0;
        for (const Node *m = st->decl->StructDecl.members; m && m != field->decl; m = m->next)
        {
            index += m->kind == AST_FieldDecl;
        }
        uint32_t at = layout_offset(&c->lay, st, index);
        if (at == UINT32_MAX)
        {
            ck_error(c, DIAG_TYPE_ARGUMENT_FIELD, arg->tok, ck_type(c, type_sym(&c->ts, T_STRUCT, st)),
                     NULL, NULL, NULL);
            return T_NONE;
        }
        ck_info(c, arg, 1)->ref = field;
        NodeInfo *info = ck_info(c, call, 1);
        info->value = at;
        info->known = 1;
        return T_INT_LIT;
    }
    TypeId t = arg->kind == AST_Ident ? prim_type(c->m, arg->tok) : T_NONE;
    if (t == T_NONE && arg->kind == AST_Ident)
    {
        Sym *s;
        TypeId vt;
        NameKind k = find_name(c, arg->tok, &s, &vt);
        if (k == NAME_SYMBOL || k == NAME_MEMBER)
        {
            Sym *target = resolve_target(c, s);
            TypeId bound = bound_type(c, c->m, arg->tok); // `sizeof(T)`: what T is in this one
            t = bound != T_NONE                        ? bound
                : is_alias(c, s)                       ? alias_type(c, s)
                : target && target->kind == SYM_STRUCT ? type_sym(&c->ts, T_STRUCT, target)
                                                       : check_expr(c, arg);
        }
        else
        {
            t = check_expr(c, arg);
        }
    }
    else if (t == T_NONE)
    {
        t = check_expr(c, arg);
    }
    if (t == T_NONE)
    {
        return T_NONE;
    }
    if (type_kind(&c->ts, t) == T_TYPE)
    {
        t = type_make(&c->ts, T_STRUCT, type_ref(&c->ts, t));
    }
    if (!strcmp(what, "typeof")) // a value of std's type: its descriptor (id, size, fields)
    {
        reads_std_type();
        Sym *st = module_std_type(c->ms);
        if (!st)
        {
            ck_error(c, DIAG_TYPEOF_STD_TYPE, at, NULL, NULL, NULL, NULL);
            return T_NONE;
        }
        if (t == T_INT_LIT)
        {
            ck_error(c, DIAG_QUERY_UNSIZED, arg->tok, what, NULL, NULL, NULL);
            return T_NONE;
        }
        set_type(c, arg, t); // (the lowering reads what it describes there)
        return type_sym(&c->ts, T_STRUCT, st);
    }
    NodeInfo *info = ck_info(c, call, 1);
    if (!strcmp(what, "fieldsof"))
    {
        info->value = type_kind(&c->ts, t) == T_STRUCT ? struct_nfields(type_symbol(&c->ts, t)) : 0;
        info->known = 1;
        return T_INT_LIT;
    }
    Layout l = t == T_EXTERN || t == T_INT_LIT ? (Layout){0, 1} : layout_of(&c->lay, t);
    if (!l.size && type_kind(&c->ts, t) == T_STRUCT && !struct_nfields(type_symbol(&c->ts, t)))
    {
        l = (Layout){1, 1}; // an empty struct still has one byte: two values never share an address
    }
    if (!l.size)
    {
        ck_error(c, t == T_INT_LIT ? DIAG_QUERY_UNSIZED : DIAG_TYPE_ARGUMENT_FIELD, arg->tok,
                 t == T_INT_LIT ? what : ck_type(c, t), NULL, NULL, NULL);
        return T_NONE;
    }
    info->value = !strcmp(what, "alignof") ? l.align : l.size;
    info->known = 1;
    return T_INT_LIT;
}

// `trap(a, b, ...)`, `panic(...)`: strings to the error output, after the program's own output,
// then stop. (v2: std's assert stops as `assert`, any other as `raised`.)
static TypeId check_trap(Ck *c, Node *call, uint32_t at)
{
    if (c->fn)
    {
        fx_panic(c, c->m->in_std && c->fn->len == 6 && memcmp(c->fn->name, "assert", 6) == 0
                        ? PANIC_ASSERT
                        : PANIC_RAISED);
    }
    if (!call->Call.args)
    {
        ck_error(c, DIAG_TRAP_MESSAGE, at, NULL, NULL, NULL, NULL);
    }
    for (Node *a = call->Call.args; a; a = a->next)
    {
        TypeId t = check_expr(c, a);
        if (t != T_STR && t != T_NONE && t != T_EXTERN)
        {
            ck_error(c, DIAG_TRAP_TYPE, a->tok, ck_type(c, t), NULL, NULL, NULL);
        }
    }
    return T_VOID;
}

// `load(T, p, offset)`: the T at p + offset bytes, the one primitive that reads memory as a type
// (std's reflection is written over it). T is known while compiling: a type's name.
static TypeId check_load(Ck *c, Node *call, uint32_t at)
{
    Node *tn = call->Call.args, *p = tn ? tn->next : NULL, *off = p ? p->next : NULL;
    if (!tn || !p || !off || off->next)
    {
        ck_error(c, DIAG_LOAD_ARGUMENTS, at, NULL, NULL, NULL, NULL);
        for (Node *a = tn; a; a = a->next)
        {
            check_expr(c, a);
        }
        return T_NONE;
    }
    TypeId texpr = check_expr(c, tn); // (a struct's name resolves here)
    TypeId t = T_NONE;
    if (tn->kind == AST_Ident)
    {
        Sym *s;
        TypeId vt;
        NameKind k = find_name(c, tn->tok, &s, &vt);
        t = prim_type(c->m, tn->tok);
        t = t == T_NONE ? bound_type(c, c->m, tn->tok) : t; // `load(T, p, 0)`: what T is in this one
        if (t == T_NONE && (k == NAME_SYMBOL || k == NAME_MEMBER))
        {
            Sym *target = resolve_target(c, s);
            t = is_alias(c, s)                         ? alias_type(c, s)
                : target && target->kind == SYM_STRUCT ? type_sym(&c->ts, T_STRUCT, target)
                                                       : T_NONE;
        }
        if (t == T_NONE && type_kind(&c->ts, texpr) == T_TYPE) // `T` of a specialization
        {
            t = type_make(&c->ts, T_STRUCT, type_ref(&c->ts, texpr));
        }
    }
    int described = 0; // `T.at(i).of`: a descriptor, read while compiling (the interpreter's)
    if (t == T_NONE && tn->kind != AST_Ident)
    {
        Sym *st = type_kind(&c->ts, texpr) == T_PTR ? type_symbol(&c->ts, type_ref(&c->ts, texpr))
                                                    : type_symbol(&c->ts, texpr);
        described = st && st->name && st->len == 4 && !memcmp(st->name, "type", 4) && st->owner == NULL;
    }
    if (t == T_NONE && !described)
    {
        ck_error(c, DIAG_LOAD_TYPE, tn->tok, NULL, NULL, NULL, NULL);
        check_expr(c, p);
        check_expr(c, off);
        return T_NONE;
    }
    TypeId pt = check_expr(c, p);
    if (type_kind(&c->ts, pt) != T_PTR)
    {
        ck_error(c, DIAG_LOAD_REFERENCE, p->tok, ck_type(c, pt), NULL, NULL, NULL);
        return T_NONE;
    }
    TypeId ot = check_expr(c, off);
    if (!type_is_int(ot) && ot != T_NONE)
    {
        ck_error(c, DIAG_LOAD_OFFSET, off->tok, NULL, NULL, NULL, NULL);
    }
    if (described)
    {
        ck_note_out(c, OUT_COMPTIME_CALL); // its type is a value the compiler evaluates (3i)
        return T_EXTERN;
    }
    return t;
}

// `u8(x)`: an integer (or bool) converted to the type named, wrapping as a C cast does.
static TypeId check_convert(Ck *c, Node *call, TypeId to)
{
    Node *arg = call->Call.args;
    if (!arg || arg->next)
    {
        ck_error(c, DIAG_CONVERT_ARGUMENTS, call->Call.callee->tok, ck_type(c, to), NULL, NULL,
                 NULL);
        for (Node *a = arg; a; a = a->next)
        {
            check_expr(c, a);
        }
        return to;
    }
    TypeId t = check_expr(c, arg);
    if (!type_is_int(t) && t != T_BOOL && t != T_NONE && t != T_EXTERN)
    {
        ck_error(c, DIAG_CONVERT_TYPE, arg->tok, ck_type(c, to), ck_type(c, t), NULL, NULL);
    }
    return to;
}

// print and write go to the `out` in scope: a local (or the context parameter `out: out`); with
// none, to the system's output, unless this file declares an `out` of its own.
static void route_output(Ck *c, uint32_t at)
{
    fx_note(c, FX_PRINTS, at);
    int li = -1;
    for (int i = (int)c->locals.len - 1; i >= 0 && li < 0; i--)
    {
        if (ck_tok_is(c->m, c->locals.data[i].tok, "out"))
        {
            li = i;
        }
    }
    Sym *declared = scope_find(c->m->r.scope, "out", 3);
    int file_has_out = declared && declared->kind == SYM_STRUCT;
    if (li < 0)
    {
        if (file_has_out)
        {
            ck_error(c, DIAG_OUTPUT_NO_OUT, at, NULL, NULL, NULL, NULL);
        }
        return;
    }
    Sym *st = struct_of(c, c->locals.data[li].type);
    if (st && st->len == 3 && !memcmp(st->name, "out", 3))
    {
        for (Sym *m = scope_find(st->members, "put", 3); m;
             m = m->kind == SYM_METHOD ? m->next_overload : NULL)
        {
            if (m->kind == SYM_METHOD && arity_of(c, m) == 1)
            {
                return;
            }
        }
        if (file_has_out && st == declared)
        {
            ck_error(c, DIAG_OUTPUT_NEEDS_PUT, at, NULL, NULL, NULL, NULL);
        }
    }
}

static TypeId check_sys_put(Ck *c, Node *call, uint32_t at)
{
    fx_note(c, FX_PRINTS, at);
    Node *args = call->Call.args;
    if (!args || args->next)
    {
        ck_error(c, DIAG_SYS_PUT_ONE, at, NULL, NULL, NULL, NULL);
        check_args(c, args, NULL, NULL, 0);
        return T_VOID;
    }
    TypeId t = check_expr(c, args);
    if (!fits(c, t, T_U8))
    {
        ck_error(c, DIAG_SYS_PUT_TYPE, args->tok, ck_type(c, t), NULL, NULL, NULL);
        return T_VOID;
    }
    check_bounds(c, args, T_U8);
    return T_VOID;
}

// `call := import("std").sys.call`, `call(n, a, ...)`: a system call's number and up to six
// arguments, each a number, a reference (`&buf`), a []u8 or a bool. Its value is an i64.
static void check_sys_call(Ck *c, Node *args, uint32_t at)
{
    unsigned n = 0;
    for (Node *a = args; a; a = a->next)
    {
        n++;
    }
    if (n < 1 || n > 7)
    {
        ck_error(c, DIAG_SYS_CALL_ARGUMENTS, at, NULL, NULL, NULL, NULL);
        check_args(c, args, NULL, NULL, 0);
        return;
    }
    for (Node *a = args; a; a = a->next)
    {
        TypeId t = check_expr(c, a);
        TypeKind k = type_kind(&c->ts, t);
        if (t != T_NONE &&
            (a == args ? !type_is_int(t) : !(type_is_int(t) || k == T_PTR || t == T_STR || t == T_BOOL)))
        {
            ck_error(c, a == args ? DIAG_SYS_CALL_NUMBER : DIAG_SYS_CALL_ARGUMENT, a->tok,
                     ck_type(c, t), NULL, NULL, NULL);
        }
    }
    pw_sys_args(c, args, at);
}

// ---- calls ----------------------------------------------------------------------------------

static TypeId check_call(Ck *c, Node *n)
{
    Node *callee = n->Call.callee, *args = n->Call.args;
    if (callee->kind == AST_Ident)
    {
        Sym *sym;
        TypeId type;
        uint32_t tok = callee->tok;
        NameKind kind = find_name(c, tok, &sym, &type);
        Sym *target = kind == NAME_SYMBOL ? resolve_target(c, sym) : NULL;
        if (kind == NAME_SYMBOL && target && target->kind == SYM_TYPEFN)
        {
            return typefn_call(c, target, n);
        }
        if (kind == NAME_MISSING)
        {
            const NodeInfo *made = ck_info(c, callee, 0);
            if (made && made->ref && made->ref->kind == SYM_METHOD)
            {
                return call_function(c, n, tok, made->ref); // a stage made into a call
            }
            TypeId staged;
            if (typefn_stage_call(c, n, &staged))
            {
                return staged; // `xs.(pop)` of a vec: pop of the file that declares it
            }
            report_missing(c, tok, 1);
            check_args(c, args, NULL, NULL, 0);
            return T_NONE;
        }
        if (kind == NAME_SYMBOL || kind == NAME_MEMBER)
        {
            ck_info(c, callee, 1)->ref = sym;
            TypeId as_int = alias_type(c, sym);
            if (type_is_int(as_int)) // `id(x)`, with `id: u64`
            {
                return check_convert(c, n, as_int);
            }
            Sym *st = sym->kind == SYM_STRUCT                ? sym
                      : target && target->kind == SYM_STRUCT ? target
                                                             : NULL;
            if (st && args && !args->next)
            {
                TypeId at = check_expr(c, args);
                if (is_any_ref(c, at)) // `point(a)`: what a points to, as a point
                {
                    fx_panic(c, PANIC_ANYTYPE);
                    return type_make(&c->ts, T_PTR, type_sym(&c->ts, T_STRUCT, st));
                }
                ck_error(c, DIAG_TYPE_NOT_FUNCTION, tok, ck_text(c->m, tok), NULL, NULL, NULL);
                return T_NONE;
            }
            if (sym->kind == SYM_METHOD)
            {
                return call_function(c, n, tok, sym);
            }
            if (st)
            {
                ck_error(c, DIAG_TYPE_NOT_FUNCTION, tok, ck_text(c->m, tok), NULL, NULL, NULL);
                check_args(c, args, NULL, NULL, 0);
                return T_NONE;
            }
            if (sym->kind != SYM_IMPORT && value_type(c, sym) != T_EXTERN)
            {
                ck_error(c, DIAG_NOT_A_FUNCTION, tok, ck_text(c->m, tok), NULL, NULL, NULL);
                check_args(c, args, NULL, NULL, 0);
                return T_NONE;
            }
            if (ck_tok_is(c->m, tok, "panic") && sym->kind == SYM_IMPORT && !target)
            {
                return check_trap(c, n, tok); // `panic := import("std").panic`
            }
            if (sym->kind == SYM_IMPORT && !is_std_print(c, sym) &&
                !is_std_path(c, sym, "put", "sys") && target && target->kind == SYM_METHOD)
            {
                return call_function(c, n, tok, target); // `f := import("./a").f`
            }
        }
        else if (kind == NAME_LOCAL && type_kind(&c->ts, type) == T_FUNC &&
                 c->locals.data[local_find(c, tok)].call)
        {
            Sym *fn = type_symbol(&c->ts, type); // `a := loop(u64, 1)`; `a()`: that call
            if (args)
            {
                ck_error(c, DIAG_BOUND_CALL_ARGS, tok, ck_text(c->m, tok), NULL, NULL, NULL);
                check_args(c, args, NULL, NULL, 0);
            }
            ck_info(c, n, 1)->ref = fn;
            fx_edge(c, fn, EE_CALLS | EE_PANICS);
            return result_of_call(c, fn, tok);
        }
        else if (kind == NAME_LOCAL && type_kind(&c->ts, type) == T_FUNC)
        {
            Sym *held = type_symbol(&c->ts, type);
            if (!held) // `function(...)` of a parameter: a function given while compiling (3d)
            {
                ck_note_out(c, OUT_FNLITS);
                check_args(c, args, NULL, NULL, 0);
                return T_EXTERN;
            }
            fnlit_call_waiting(c, held, args);     // `(0..10) { ... }`: typed by this call
            return call_function(c, n, tok, held); // f := double; f(1)
        }
        else if (kind == NAME_LOCAL && type != T_EXTERN && type != T_NONE)
        {
            ck_error(c, DIAG_NOT_A_FUNCTION, tok, ck_text(c->m, tok), NULL, NULL, NULL);
        }
        if (kind == NAME_BUILTIN && ck_tok(c->m, tok)->kind != TOK_WRITE)
        {
            static const char *const queries[] = {"sizeof", "alignof", "offsetof", "fieldsof",
                                                  "typeof"};
            for (unsigned i = 0; i < 5; i++)
            {
                if (ck_tok_is(c->m, tok, queries[i]))
                {
                    return check_type_query(c, n, tok, queries[i]);
                }
            }
            if (ck_tok_is(c->m, tok, "load"))
            {
                return check_load(c, n, tok);
            }
            if (ck_tok_is(c->m, tok, "trap") || ck_tok_is(c->m, tok, "panic"))
            {
                return check_trap(c, n, tok);
            }
            TypeId to = prim_type(c->m, tok);
            if (type_is_int(to))
            {
                return check_convert(c, n, to);
            }
        }
        if (kind == NAME_SYMBOL && is_std_path(c, sym, "put", "sys"))
        {
            return check_sys_put(c, n, tok);
        }
        if (kind == NAME_SYMBOL && is_std_path(c, sym, "call", "sys"))
        {
            fx_note(c, FX_SYSTEM, tok);
            fork_sys_call(c, tok);
            check_sys_call(c, args, tok);
            return T_I64;
        }
        if (kind == NAME_BUILTIN ||
            (kind == NAME_SYMBOL && is_std_print(c, sym))) // write(...), print
        {
            route_output(c, tok);
            check_args(c, args, NULL, NULL, 0);
            return T_VOID;
        }
        check_args(c, args, NULL, NULL, 0);
        return T_EXTERN;
    }

    if (callee->kind == AST_Selector)
    {
        Node *target = callee->Selector.target;
        uint32_t name = callee->tok;
        int self_target = target->kind == AST_Ident && ck_tok_is(c->m, target->tok, "self") &&
                          c->has_self && !c->self_side;
        TypeId base = self_target ? self_type(c) : check_expr(c, target);
        Sym *s = struct_of(c, base);
        if (s)
        {
            const Token *nt = ck_tok(c->m, name);
            Sym *tf = scope_find(s->members, c->m->unit.src + nt->start, nt->len)
                          ? NULL
                          : typefn_function(c, base, name);
            if (tf) // `xs.push(v)` of a pair(u8): push(&xs, v) of the file of the type function
            {
                return typefn_method_call(c, n, tf, base);
            }
            Sym *member = find_member(c, s, name, 1);
            if (member && member->kind != SYM_METHOD)
            {
                ck_error(c, DIAG_FIELD_NOT_METHOD, name, ck_text(c->m, name), NULL, NULL, NULL);
                member = NULL;
            }
            if (!member)
            {
                check_args(c, args, NULL, NULL, 0);
                return T_NONE;
            }
            ck_info(c, callee, 1)->ref = member;
            return call_function(c, n, name, member);
        }
        if (base == T_MODULE) // `self.f()` in a module-level function: a name of the module
        {
            const Token *t = ck_tok(c->m, name);
            Sym *member = scope_find(c->m->r.scope, c->m->unit.src + t->start, t->len);
            if (!member)
            {
                ck_error(c, DIAG_NO_MEMBER, name, ck_text_n(c->m->unit.name, c->m->unit.name_len),
                         ck_text(c->m, name), NULL, NULL);
            }
            else if (member->kind == SYM_METHOD)
            {
                return call_function(c, n, name, member);
            }
        }
        else if (base == T_EXTERN)
        {
            Sym *member = module_member(c->ms, c->m, target, name);
            if (path_refused(c, target, name))
            {
                check_args(c, args, NULL, NULL, 0);
                return T_NONE;
            }
            Sym *fn = member && member->kind == SYM_IMPORT ? resolve_target(c, member) : member;
            if (fn && fn->kind == SYM_METHOD)
            {
                ck_info(c, callee, 1)->ref = fn;
                return call_function(c, n, name, fn);
            }
        }
        else if (base != T_NONE && std_stage_function(c, base, name))
        {
            // The language's arrays ([N]T, []T, []u8) are raw: no methods (the owner, R39). std's
            // functions over them are reached through a stage, `xs.(each(f))`.
            const char *fname = ck_text(c->m, name);
            ck_error(c, DIAG_ARRAY_RAW_METHOD, name, ck_type(c, base), fname,
                     ck_text(c->m, target->tok), fname);
            c->quiet++; // (its literal, untyped without the function: nothing more to say about it)
            check_args(c, args, NULL, NULL, 0);
            c->quiet--;
            return T_NONE;
        }
        else if (base != T_NONE)
        {
            ck_error(c, DIAG_VALUE_NO_METHOD, name, ck_type(c, base), ck_text(c->m, name), NULL,
                     NULL);
        }
        check_args(c, args, NULL, NULL, 0);
        return base == T_NONE ? T_NONE : T_EXTERN;
    }
    check_expr(c, callee);
    check_args(c, args, NULL, NULL, 0);
    return T_EXTERN;
}

static TypeId check_selector(Ck *c, Node *n)
{
    Node *target = n->Selector.target;
    uint32_t name = n->tok;
    int self_target = target->kind == AST_Ident && ck_tok_is(c->m, target->tok, "self") &&
                      c->has_self && !c->self_side;
    TypeId base = self_target ? self_type(c) : check_expr(c, target);
    Sym *s = struct_of(c, base);
    const Types *ts = &c->ts;
    if ((ck_tok_is(c->m, name, "len") || ck_tok_is(c->m, name, "at")) && s && body_field(c, base))
    {
        const Token *t = ck_tok(c->m, name);
        if (!scope_find(s->members, c->m->unit.src + t->start, t->len))
        {
            base = to_body(c, n, base); // `xs.len` of a vec: its body's
            s = struct_of(c, base);
        }
    }
    if (ck_tok_is(c->m, name, "len") &&
        (base == T_STR || type_kind(ts, base) == T_ARRAY || type_is_slice(ts, base) ||
         (type_kind(ts, base) == T_PTR && type_kind(ts, type_ref(ts, base)) == T_ARRAY)))
    {
        return T_U64; // every collection's length (an array's: a constant)
    }
    if (ck_tok_is(c->m, name, "at") && type_is_slice(ts, base))
    {
        return T_U64; // a slice's address: where its first element is
    }
    if (s)
    {
        if (union_sym(s))
        {
            const Token *t = ck_tok(c->m, name);
            Sym *f = scope_find(s->members, c->m->unit.src + t->start, t->len);
            if (f && f->kind == SYM_FIELD)
            {
                ck_error(c, DIAG_UNION_SIDE_UNKNOWN, name, ck_text_n(s->name, s->len),
                         ck_text(c->m, name), NULL, NULL);
                return T_NONE;
            }
        }
        Sym *member = find_member(c, s, name, 0);
        if (!member)
        {
            return T_NONE;
        }
        ck_info(c, n, 1)->ref = member;
        if (member->kind == SYM_METHOD)
        {
            ck_error(c, DIAG_METHOD_NOT_FIELD, name, ck_text(c->m, name), fn_name(s), NULL, NULL);
            return T_NONE;
        }
        note_field(c, member, name);
        return symbol_type(c, member);
    }
    if (base == T_MODULE)
    {
        const Token *t = ck_tok(c->m, name);
        Sym *member = scope_find(c->m->r.scope, c->m->unit.src + t->start, t->len);
        if (!member)
        {
            ck_error(c, DIAG_NO_MEMBER, name, ck_text_n(c->m->unit.name, c->m->unit.name_len),
                     ck_text(c->m, name), NULL, NULL);
            return T_NONE;
        }
        ck_info(c, n, 1)->ref = member;
        note_global(c, member, name);
        return symbol_type(c, member);
    }
    if (base == T_EXTERN)
    {
        // `util.limit`: a constant of an imported module has its own type
        Sym *member = module_member(c->ms, c->m, target, name);
        if (path_refused(c, target, name))
        {
            return T_NONE;
        }
        if (member && member->kind == SYM_CONST)
        {
            ck_info(c, n, 1)->ref = member;
            ck_note_use(c, member); // `panic.division`: another domain's, so part of its face
            compile_time_value(c, member, name);
            return symbol_type(c, member);
        }
    }
    if (base != T_EXTERN && base != T_NONE)
    {
        ck_error(c, DIAG_VALUE_NO_MEMBER, name, ck_type(c, base), ck_text(c->m, name), NULL, NULL);
        return T_NONE;
    }
    return base;
}

// ---- expressions and statements ---------------------------------------------------------------

static int dyn_only(Ck *c, TypeId t)
{
    return type_is_slice(&c->ts, t) && t != T_STR;
}

static int is_zero_literal(const Node *n)
{
    return n->kind == AST_StructLit && n->aux == 3;
}

static void check_string(Ck *c, const Node *n)
{
    const Token *t = ck_tok(c->m, n->tok);
    const char *s = c->m->unit.src + t->start;
    for (uint32_t i = 1; i + 1 < t->len; i++) // the escapes a string may contain
    {
        if (s[i] == '\\')
        {
            char esc = s[++i];
            if (!esc || !strchr("ntr0\\\"", esc))
            {
                char *e = REGION_NEW(CHECK, char, 2);
                e[0] = esc;
                e[1] = 0;
                ck_error(c, DIAG_UNKNOWN_ESCAPE, n->tok, e, NULL, NULL, NULL);
                return;
            }
        }
    }
}

// A name that is a module-level field: a device, or a mutable variable, is an effect.
static void note_global(Ck *c, Sym *s, uint32_t tok)
{
    if ((s->kind != SYM_FIELD && s->kind != SYM_CONST) || s->owner)
    {
        return;
    }
    if (s->decl && (s->decl->flags & AST_F_PLACED))
    {
        fx_note(c, FX_DEVICE, tok);
    }
    else if (s->flags & SYM_F_MUT)
    {
        fx_note(c, FX_GLOBAL, tok);
        fx_global(c); // what the function allocates could stay there
    }
}

// A field of a struct: a register (placed with `@`) is an effect.
static void note_field(Ck *c, const Sym *field, uint32_t tok)
{
    if (field->kind == SYM_FIELD && field->owner && field->decl && (field->decl->flags & AST_F_PLACED))
    {
        fx_note(c, FX_DEVICE, tok);
    }
}

// The domain's configuration (`max_ram`) and the target's facts are compile-time values: a
// module-level position reads them; a body cannot.
static void compile_time_value(Ck *c, Sym *s, uint32_t tok)
{
    note_global(c, s, tok);
    const Mod *home = mod_at(c->ms, s->unit);
    if (!c->fn || s->kind != SYM_CONST || (!home->provided && !home->is_manifest) ||
        mod_at(c->ms, c->fn->unit)->is_manifest)
    {
        return;
    }
    ck_error(c, DIAG_COMPILE_TIME_VALUE, tok, ck_text(c->m, tok),
             home->provided ? "a fact of the target" : "configuration of the domain", NULL, NULL);
}

static TypeId check_ident(Ck *c, Node *n, int types_too)
{
    Sym *sym;
    TypeId type;
    NameKind kind = find_name(c, n->tok, &sym, &type);
    if (kind == NAME_LOCAL)
    {
        Local *l = &c->locals.data[local_find(c, n->tok)];
        if (l->moved && !c->mv_target)
        {
            mv_used(c, n, l);
        }
        if (l->side) // in an arm that opened it: the side's value
        {
            return read_open(c, n, type, l->side - 1);
        }
    }
    if (kind == NAME_SELF && c->self_side)
    {
        return read_open(c, n, type, c->self_side - 1);
    }
    if (kind == NAME_MISSING)
    {
        report_missing(c, n->tok, 0);
        return T_NONE;
    }
    if (kind == NAME_SYMBOL || kind == NAME_MEMBER)
    {
        ck_info(c, n, 1)->ref = sym;
        type = symbol_type(c, sym);
        if (c->open_var == sym && sym)
        {
            return read_open(c, n, type, c->var_side - 1);
        }
        if (is_alias(c, sym) && type == T_NONE && !types_too)
        {
            TypeId at = alias_type(c, sym);
            char *how = REGION_NEW(CHECK, char, 80);
            snprintf(how, 80, "%s%s", at == T_NONE ? "" : ", ", at == T_NONE ? "" : ck_type(c, at));
            ck_error(c, DIAG_NOT_AN_ARRAY_VALUE, n->tok, ck_text(c->m, n->tok), how, NULL, NULL);
        }
        compile_time_value(c, sym, n->tok);
        note_field(c, sym, n->tok); // a bare member name (implicit_self)
        return type;
    }
    if (ck_tok(c->m, n->tok)->kind == TOK_WRITE)
    {
        ck_error(c, DIAG_WRITE_NEEDS_CALL, n->tok, NULL, NULL, NULL, NULL);
        return T_NONE;
    }
    return type;
}

static TypeId check_unary(Ck *c, Node *n)
{
    TypeId operand = check_expr(c, n->UnaryOp.operand);
    TokenKind op = (TokenKind)ck_tok(c->m, n->tok)->kind;
    if (operand == T_VOID)
    {
        ck_error(c, DIAG_OPERAND_NO_VALUE, n->tok, NULL, NULL, NULL, NULL);
        return T_NONE;
    }
    if (operand == T_NONE || operand == T_EXTERN)
    {
        return operand;
    }
    if (op == TOK_AMP && type_is_slice(&c->ts, operand))
    {
        // `&x[1..]`: a slice that writes
        return writable_slice(c, n->UnaryOp.operand)
                   ? type_make(&c->ts, T_DYN_MUT, type_ref(&c->ts, operand))
                   : T_NONE;
    }
    if (op == TOK_AMP)
    {
        if (n->UnaryOp.operand->kind == AST_StructLit &&
            !(c->returning_ref && c->has_self && c->owner &&
              operand == type_sym(&c->ts, T_STRUCT, c->owner)) &&
            !c->local_ref)
        {
            ck_error(c, DIAG_REFERENCE_TO_LITERAL, n->tok, ck_text(c->m, n->UnaryOp.operand->tok),
                     NULL, NULL, NULL);
        }
        return type_make(&c->ts, T_PTR, operand);
    }
    if (op == TOK_STAR)
    {
        if (type_kind(&c->ts, operand) != T_PTR)
        {
            ck_error(c, DIAG_DEREF_NOT_POINTER, n->tok, NULL, NULL, NULL, NULL);
            return T_NONE;
        }
        return type_ref(&c->ts, operand);
    }
    if ((op == TOK_MINUS && !type_is_int(operand)) || (op == TOK_BANG && operand != T_BOOL))
    {
        ck_error(c, DIAG_UNARY_TYPE, n->tok, op == TOK_MINUS ? "-" : "!", ck_type(c, operand),
                 op == TOK_MINUS ? "a number" : "a bool", NULL);
        return T_NONE;
    }
    return operand;
}

static TypeId check_binary(Ck *c, Node *n)
{
    TypeId l = check_expr(c, n->BinOp.left);
    TypeId r = check_expr(c, n->BinOp.right);
    TokenKind op = (TokenKind)ck_tok(c->m, n->tok)->kind;
    int compare = op == TOK_CMP || op == TOK_NEQ || op == TOK_LT || op == TOK_GT || op == TOK_LE ||
                  op == TOK_GE;
    int logic = op == TOK_AND || op == TOK_OR;
    if (l == T_NONE || r == T_NONE)
    {
        return T_NONE;
    }
    if (l == T_EXTERN || r == T_EXTERN)
    {
        return (compare || logic) ? T_BOOL : T_EXTERN;
    }
    // `<` `>` `<=` `>=` order numbers; bools, strings and structs have no order. Two integers of
    // any widths and signs compare by their values, exactly. Arithmetic and assignment stay
    // explicit.
    int order = op == TOK_LT || op == TOK_GT || op == TOK_LE || op == TOK_GE;
    int ints = type_is_int(l) && type_is_int(r);
    int ok = logic     ? (l == T_BOOL && r == T_BOOL)
             : order   ? ints
             : compare ? (ints || fits(c, l, r) || fits(c, r, l))
                       : (type_is_int(l) && type_is_int(r) && fits(c, l, r));
    if (!ok)
    {
        const Token *t = ck_tok(c->m, n->tok);
        ck_error(c, DIAG_BINARY_TYPES, n->tok, ck_text_n(c->m->unit.src + t->start, t->len),
                 ck_type(c, l), ck_type(c, r), NULL);
        return T_NONE;
    }
    const Types *ts = &c->ts;
    if (compare && (type_is_slice(ts, l) || type_is_slice(ts, r) ||
                    (type_kind(ts, l) == T_ARRAY && type_kind(ts, r) == T_ARRAY)))
    {
        TypeId elem = type_ref(ts, type_is_slice(ts, l) || type_kind(ts, l) == T_ARRAY ? l : r);
        if (!type_is_int(elem) && elem != T_BOOL)
        {
            const Token *t = ck_tok(c->m, n->tok);
            ck_error(c, DIAG_BINARY_VIEWS, n->tok, ck_text_n(c->m->unit.src + t->start, t->len),
                     ck_type(c, l), ck_type(c, r), NULL);
            return T_NONE;
        }
    }
    if (compare && type_kind(ts, l) == T_STRUCT && type_kind(ts, r) == T_STRUCT)
    {
        // `==` of two structs: field by field, when every field is a number, a bool, a struct of
        // those or an array of them (a view or an owner has no one meaning of equal)
        char path[200] = "";
        int owner = 0;
        TypeId bad = struct_eq_refusal(c, l, path, sizeof(path), &owner);
        if (bad != T_NONE)
        {
            const Token *t = ck_tok(c->m, n->tok);
            ck_error(c, owner ? DIAG_EQ_STRUCT_OWNER : DIAG_EQ_STRUCT_FIELD, n->tok,
                     ck_text_n(c->m->unit.src + t->start, t->len), ck_type(c, l),
                     ck_text_n(path, (uint32_t)strlen(path)), ck_type(c, bad));
            return T_BOOL;
        }
    }
    Exact divisor;
    if (op == TOK_SLASH && exact_value(c, c->m, n->BinOp.right, &divisor) && divisor == 0)
    {
        ck_error(c, DIAG_DIVISION_BY_ZERO, n->BinOp.right->tok, NULL, NULL, NULL, NULL);
        return T_NONE;
    }
    if (op == TOK_SLASH)
    {
        const Local *dl = n->BinOp.right->kind == AST_Ident ? local_named(c, n->BinOp.right) : NULL;
        if (!(exact_value(c, c->m, n->BinOp.right, &divisor) && divisor != 0) &&
            !(dl && dl->nonzero))
        {
            fx_panic(c, PANIC_DIVISION); // a divisor the compiler cannot prove not zero
        }
    }
    if (l == T_INT_LIT && r != T_INT_LIT)
    {
        check_bounds(c, n->BinOp.left, r);
    }
    else if (r == T_INT_LIT && l != T_INT_LIT)
    {
        check_bounds(c, n->BinOp.right, l);
    }
    if (compare || logic)
    {
        return T_BOOL;
    }
    return l == T_INT_LIT ? r : l;
}

// `xs[i]`: the element's type; *base is the type of what is indexed.
static TypeId check_index(Ck *c, Node *n, TypeId *base_out)
{
    TypeId base = check_expr(c, n->Index.target);
    base = to_body(c, n, base); // `xs[i]` of a vec: its body's element
    TypeId index = check_expr(c, n->Index.index);
    const Types *ts = &c->ts;
    *base_out = base;
    if (base == T_NONE || base == T_EXTERN)
    {
        return base;
    }
    if (!type_is_int(index))
    {
        ck_error(c, DIAG_INDEX_NOT_INTEGER, n->Index.index->tok, ck_type(c, index), NULL, NULL,
                 NULL);
        return T_NONE;
    }
    if (n->aux & (INDEX_FROM | INDEX_TO))
    {
        return check_slice(c, n, base);
    }
    if (base == T_STR)
    {
        fx_panic(c, PANIC_INDEX);
        return T_U8;
    }
    if (type_is_slice(ts, base)) // `xs[i]` of a `[..]T`: its length is checked when it runs
    {
        fx_panic(c, PANIC_INDEX);
        return type_ref(ts, base);
    }
    if (type_kind(ts, base) == T_PTR && type_kind(ts, type_ref(ts, base)) == T_ARRAY)
    {
        base = type_ref(ts, base); // `p: *[24]u8`: p[i] is the array's element, in place
    }
    if (type_kind(ts, base) != T_ARRAY)
    {
        ck_error(c, DIAG_INDEX_NOT_ARRAY, n->tok, ck_type(c, base), NULL, NULL, NULL);
        return T_NONE;
    }
    Exact k;
    if (exact_value(c, c->m, n->Index.index, &k) && (k < 0 || k >= (Exact)type_len(ts, base)))
    {
        char *v = REGION_NEW(CHECK, char, 32), *hi = REGION_NEW(CHECK, char, 16);
        snprintf(v, 32, "%lld", (long long)k);
        snprintf(hi, 16, "%u", type_len(ts, base) - 1);
        ck_error(c, DIAG_INDEX_OUT_OF_RANGE, n->Index.index->tok, v, ck_type(c, base), hi, NULL);
    }
    const Local *il = n->Index.index->kind == AST_Index ? NULL : local_named(c, n->Index.index);
    if (!(il && il->below && il->below <= type_len(ts, base)) &&
        !(exact_value(c, c->m, n->Index.index, &k) && k >= 0 && k < (Exact)type_len(ts, base)))
    {
        fx_panic(c, PANIC_INDEX); // (a local an arm took in range needs no bounds check)
    }
    return type_ref(ts, base);
}

static Sym *field_named(Sym *st, const Mod *m, uint32_t tok)
{
    const Token *t = ck_tok(m, tok);
    for (Sym *x = scope_find(st->members, m->unit.src + t->start, t->len); x; x = x->next)
    {
        if (x->kind == SYM_FIELD && x->owner == st && x->len == t->len &&
            memcmp(x->name, m->unit.src + t->start, t->len) == 0)
        {
            return x;
        }
    }
    return NULL;
}

// `bytes.{ grow: grow }` is `grow(bytes)` as the parser reads it; when `grow` names no function in
// scope but a method of bytes' struct, it is `bytes.grow()`.
static void fork_method(Ck *c, Node *value, uint32_t lit_tok)
{
    Node *fn = value->kind == AST_Call ? value->Call.callee : NULL, *recv = value->Call.args;
    if (!fn || !recv || recv->next || fn->kind != AST_Ident || recv->kind != AST_Ident ||
        recv->tok >= lit_tok)
    {
        return;
    }
    Sym *sym;
    TypeId type;
    if (find_name(c, fn->tok, &sym, &type) != NAME_MISSING)
    {
        return;
    }
    Local *l = local_named(c, recv);
    Sym *st = l ? struct_of(c, l->type) : NULL;
    const Token *t = ck_tok(c->m, fn->tok);
    Sym *m = st ? scope_find(st->members, c->m->unit.src + t->start, t->len) : NULL;
    if (m && m->kind == SYM_METHOD)
    {
        job_writes(c, &value->Call.callee, sizeof value->Call.callee);
        job_writes(c, &value->Call.args, sizeof value->Call.args);
        Node *sel = node_make(AST_Selector, fn->tok, recv, NULL);
        value->Call.callee = sel; // `grow(bytes)` becomes `bytes.grow()`
        value->Call.args = NULL;
    }
}

static TypeId check_struct_lit(Ck *c, Node *n, TypeId want)
{
    Sym *s;
    if (n->StructLit.type) // `pair(u8){ a: 1 }`: a type function's struct
    {
        TypeId made = resolve_type(c, c->m, n->StructLit.type, NULL, 1);
        if (type_kind(&c->ts, made) != T_STRUCT)
        {
            for (Node *f = n->StructLit.inits; f; f = f->next)
            {
                check_expr(c, f->FieldInit.value);
            }
            return T_NONE;
        }
        s = type_symbol(&c->ts, made);
    }
    else if (n->aux == 2) // `bytes.{ crc: crc32 }`: the struct of the place it goes
    {
        s = type_kind(&c->ts, want) == T_STRUCT ? type_symbol(&c->ts, want) : NULL;
        if (!s)
        {
            if (want == T_NONE)
            {
                ck_error(c, DIAG_FORK_NO_TYPE, n->tok, NULL, NULL, NULL, NULL);
            }
            else
            {
                ck_error(c, DIAG_FORK_NOT_STRUCT, n->tok, ck_type(c, want), NULL, NULL, NULL);
            }
            return T_NONE;
        }
    }
    else
    {
        TypeId found;
        NameKind kind = find_name(c, n->tok, &s, &found);
        if (kind == NAME_MISSING)
        {
            report_missing(c, n->tok, 0);
            return T_NONE;
        }
        if (s && type_kind(&c->ts, alias_type(c, s)) == T_STRUCT) // `pair: point`
        {
            s = type_symbol(&c->ts, alias_type(c, s));
        }
        if (s && s->kind == SYM_IMPORT)
        {
            s = resolve_target(c, s);
        }
        if (!s || s->kind != SYM_STRUCT)
        {
            ck_error(c, DIAG_LITERAL_NOT_STRUCT, n->tok, ck_text(c->m, n->tok), NULL, NULL, NULL);
            return T_NONE;
        }
    }
    int fork = n->aux != 0; // `bytes.summary{ crc: crc32 }`, `bytes.{ crc: crc32 }` (parse_fork)
    if (union_sym(s))
    {
        char *sides = REGION_NEW(CHECK, char, 256);
        sides_text(c, s, sides, 256);
        ck_error(c, DIAG_UNION_LITERAL, n->tok, ck_text_n(s->name, s->len), sides, NULL, NULL);
        return T_NONE;
    }
    const char *sname = fn_name(s);
    Mod *home = mod_at(c->ms, s->unit);
    for (Node *f = n->StructLit.inits; f; f = f->next)
    {
        Sym *body = f->aux == 2 ? body_field(c, type_sym(&c->ts, T_STRUCT, s)) : NULL;
        Sym *field = f->aux == 2 ? body : field_named(s, c->m, f->tok);
        if (f->aux == 2 && !field)
        {
            ck_error(c, DIAG_NAMELESS_NONE, f->tok, sname, NULL, NULL, NULL);
            check_expr(c, f->FieldInit.value);
            continue;
        }
        if (fork)
        {
            fork_method(c, f->FieldInit.value, n->tok);
        }
        c->pw_fork += fork; // a branch: it only reads what it shares
        c->expect = field ? symbol_type(c, field) : T_NONE; // `outer{ inner: v.{ ... } }`
        TypeId vt = check_expr(c, f->FieldInit.value);
        c->pw_fork -= fork;
        if (!field)
        {
            ck_error(c, DIAG_LITERAL_NO_FIELD, f->tok, sname, ck_text(c->m, f->tok), NULL, NULL);
            continue;
        }
        for (Node *g = n->StructLit.inits; g != f; g = g->next)
        {
            const NodeInfo *gi = ck_info(c, g, 0);
            if (gi && gi->ref == field)
            {
                ck_error(c, DIAG_LITERAL_FIELD_TWICE, f->tok, ck_text(c->m, f->tok), NULL, NULL,
                         NULL);
                break;
            }
        }
        ck_info(c, f, 1)->ref = field;
        no_kept_write_ref(c, f->FieldInit.value); // `h{ p: &w }`
        mv_take(c, f->FieldInit.value, f->tok, MV_FIELD, NULL);
        ck_note_use(c, field);
        TypeId ft = symbol_type(c, field);
        if (vt != T_NONE && vt != T_EXTERN && !fits(c, vt, ft))
        {
            ck_error(c, DIAG_LITERAL_FIELD_FITS, f->tok, ck_text(c->m, f->tok), ck_type(c, ft),
                     ck_type(c, vt), NULL);
        }
        else if (vt == T_INT_LIT)
        {
            check_bounds(c, f->FieldInit.value, ft);
        }
    }
    for (const Node *m = s->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind != AST_FieldDecl || m->aux == FIELD_BODY)
        {
            continue;
        }
        int given = 0;
        for (const Node *f = n->StructLit.inits; f && !given; f = f->next)
        {
            given =
                f->aux != 2 && ck_tok(c->m, f->tok)->len == ck_tok(home, m->tok)->len &&
                !memcmp(c->m->unit.src + ck_tok(c->m, f->tok)->start,
                        home->unit.src + ck_tok(home, m->tok)->start, ck_tok(home, m->tok)->len);
        }
        if (!given)
        {
            ck_error(c, DIAG_LITERAL_FIELD_MISSING, n->tok, ck_text(home, m->tok), sname, NULL,
                     NULL);
        }
    }
    return type_sym(&c->ts, T_STRUCT, s);
}

// Is the local read after `tok` as `name()` before its block ends? (`a := f(x)` then `a()`.)
static int called_bare_later(Ck *c, uint32_t name_tok)
{
    const Unit *u = &c->m->unit;
    int depth = 0;
    for (size_t i = name_tok + 1; u->toks[i].kind != TOK_EOF; i++)
    {
        const Token *t = &u->toks[i];
        if (t->kind == TOK_LBRACE)
        {
            depth++;
        }
        else if (t->kind == TOK_RBRACE && --depth < 0)
        {
            return 0;
        }
        else if (t->kind == TOK_IDENTIFIER && same_text(c->m, (uint32_t)i, name_tok) &&
                 u->toks[i - 1].kind != TOK_DOT && u->toks[i + 1].kind == TOK_LPAREN &&
                 u->toks[i + 2].kind == TOK_RPAREN)
        {
            return 1;
        }
    }
    return 0;
}

int always_returns(const Node *n)
{
    if (n->kind == AST_Return)
    {
        return 1;
    }
    if (n->kind == AST_If) // both branches return
    {
        const Node *br = n->If.branches;
        return br->Branch.other && always_returns(br->Branch.then) &&
               always_returns(br->Branch.other);
    }
    if (n->kind == AST_Match) // every arm returns: on parameters, a value is the return
    {
        for (const Node *arm = n->Match.arms; arm; arm = arm->next)
        {
            const Node *r = arm->Arm.result;
            if (!(n->Match.subject == NULL && !is_statement(r)) && !always_returns(r))
            {
                return 0;
            }
        }
        return 1;
    }
    if (n->kind != AST_Block)
    {
        return 0;
    }
    for (const Node *s = n->Block.stmts; s; s = s->next)
    {
        if (always_returns(s))
        {
            return 1;
        }
    }
    return 0;
}

// `return bad_input`: the error is one of the function's set; one it holds (a parameter, a local)
// is one that is not known here.
static void note_returned_error(Ck *c, const Node *value)
{
    while (value->kind == AST_ParenGroup)
    {
        value = value->ParenGroup.expr;
    }
    const NodeInfo *i =
        (value->kind == AST_Ident || value->kind == AST_Selector) ? ck_info(c, value, 0) : NULL;
    if (i && i->ref && (i->ref->flags & SYM_F_ERROR))
    {
        uint32_t id = error_id(c->ms, i->ref);
        fx_error(c, id, id <= PANIC_STACK ? NULL : i->ref);
    }
    else if (value->kind == AST_Ident && ck_tok_is(c->m, value->tok, "nil") && !(i && i->ref))
    {
        return; // `return nil`: no error
    }
    else
    {
        fx_any(c); // an error it holds: which one is not known here
    }
}

void check_return(Ck *c, const Node *at, Node *value)
{
    const Node *saved_handled = c->handled;
    if (c->gives_nil && value && value->kind == AST_Call && call_gives_nil(c, value))
    {
        c->handled =
            value; // `return find(k)` in a function that says `, nil`: its nil passes through
    }
    const Node *vv = value;
    c->returning_ref = vv && vv->kind == AST_UnaryOp && ck_tok(c->m, vv->tok)->kind == TOK_AMP &&
                       vv->UnaryOp.operand->kind == AST_StructLit;
    c->expect = value ? c->ret : T_NONE;
    uint32_t saved_tails = c->tails.len;
    fx_tail_mark(c, value);
    TypeId got = value ? check_expr(c, value) : T_VOID;
    c->tails.len = saved_tails;
    c->handled = saved_handled;
    c->returning_ref = 0;
    if (value)
    {
        no_kept_write_ref(c, value);           // `return &w`
        mv_take(c, value, 0, MV_RETURN, NULL); // (out of a place: an error)
        heap_kept(c, value, c->ret, the_result);
        vw_result(c, value);
    }
    if (c->gives_nil && got == T_NIL)
    {
        return; // `return nil`: the nil side
    }
    if (c->gives_nil && value && value->kind == AST_Call)
    {
        const NodeInfo *i = ck_info(c, value, 0);
        if (i && fn_nil(i->ref))
        {
            if (got != c->ret)
            {
                ck_error(c, DIAG_RETURN_NIL_CALL, value->tok, ck_type(c, got), ck_type(c, c->ret),
                         NULL, NULL);
            }
            return;
        }
    }
    if (value && got == T_ERROR && (c->fails || c->ret == T_ERROR))
    {
        note_returned_error(c, value);
    }
    if (c->fails && got == T_ERROR && c->ret != T_ERROR)
    {
        return; // `return bad_input` in `parse(...): u64, error` (guards.md §5)
    }
    if (value && is_any_ref(c, c->ret) && type_kind(&c->ts, got) == T_PTR && !is_any_ref(c, got))
    {
        ck_error(c, DIAG_RETURN_ANY_MADE, value->tok, NULL, NULL, NULL, NULL);
    }
    Local *made = value ? local_named(c, value) : NULL;
    if (made && made->frame && is_any_ref(c, made->type))
    {
        ck_error(c, DIAG_ANY_MADE_HERE, value->tok, ck_text(c->m, value->tok), NULL, NULL, NULL);
    }
    else if (value && frame_reference(c, value) == 2)
    {
        ck_error(c, DIAG_RETURN_LITERAL_REF, value->tok, ck_text(c->m, value->tok), NULL, NULL,
                 NULL);
    }
    if (c->ret == T_NONE || !c->in_body)
    {
        return;
    }
    if (c->ret == T_VOID && value && got != T_VOID)
    {
        ck_error(c, DIAG_RETURN_NOTHING, at->tok, ck_type(c, got), NULL, NULL, NULL);
    }
    else if (c->ret != T_VOID && !fits(c, got, c->ret))
    {
        const char *text = value ? value_text(c, value) : NULL;
        const char *hint = reference_hint(c, got, c->ret, text);
        if (text)
        {
            ck_error(c, DIAG_RETURN_FITS_NAMED, at->tok, text, ck_type(c, c->ret), ck_type(c, got),
                     hint);
        }
        else
        {
            ck_error(c, DIAG_RETURN_FITS, at->tok, ck_type(c, c->ret), ck_type(c, got), hint, NULL);
        }
    }
    else if (c->ret != T_VOID)
    {
        check_bounds(c, value, c->ret);
    }
}

static void check_for(Ck *c, Node *n)
{
    Node *head = n->For.head;
    Node *what = head->ForHead.walked;
    int names = n->aux;
    uint32_t for_tok = n->tok, first = for_tok + 1, second = for_tok + 3;
    uint32_t saved = c->locals.len, saved_base = c->block_base;
    c->block_base = c->locals.len;
    int range = what->kind == AST_BinOp && ck_tok(c->m, what->tok)->kind == TOK_DOTDOT;
    if (range)
    {
        TypeId lo = check_expr(c, what->BinOp.left), hi = check_expr(c, what->BinOp.right),
               t = T_NONE;
        Exact k;
        if (names == 2)
        {
            ck_error(c, DIAG_FOR_RANGE_ONE_NAME, second, NULL, NULL, NULL, NULL);
        }
        if (lo == T_NONE || hi == T_NONE)
        {
            t = T_NONE;
        }
        else if (!type_is_int(lo) || !type_is_int(hi))
        {
            ck_error(c, DIAG_FOR_RANGE_INTEGERS, what->tok, ck_type(c, lo), ck_type(c, hi), NULL,
                     NULL);
        }
        else if (lo == T_INT_LIT && hi == T_INT_LIT)
        {
            t = (exact_value(c, c->m, what->BinOp.left, &k) && k < 0) ||
                        (exact_value(c, c->m, what->BinOp.right, &k) && k < 0)
                    ? T_I64
                    : T_U64;
        }
        else if (lo == T_INT_LIT || hi == T_INT_LIT)
        {
            t = lo == T_INT_LIT ? hi : lo;
            check_bounds(c, lo == T_INT_LIT ? what->BinOp.left : what->BinOp.right, t);
        }
        else if (fits(c, lo, hi) || ((lo == T_INT || lo == T_I32) && (hi == T_INT || hi == T_I32)))
        {
            t = lo;
        }
        else
        {
            ck_error(c, DIAG_FOR_RANGE_ONE_TYPE, what->tok, ck_type(c, lo), ck_type(c, hi), NULL,
                     NULL);
        }
        push_local(c, first, t == T_NONE ? T_U64 : t, 0);
    }
    else
    {
        const Types *ts = &c->ts;
        TypeId xt = check_expr(c, what);
        if (body_field(c, xt))
        {
            xt = to_body(c, head, xt); // `for x: xs` of a vec: its body
        }
        TypeId at = type_kind(ts, xt) == T_PTR ? type_ref(ts, xt) : xt;
        TypeId elem =
            at == T_STR ? T_U8
            : type_kind(ts, at) == T_ARRAY || type_kind(ts, at) == T_SLICE || type_is_slice(ts, at)
                ? type_ref(ts, at)
                : T_NONE;
        if (xt != T_NONE && xt != T_EXTERN && elem == T_NONE)
        {
            ck_error(c, DIAG_FOR_WALKS, what->tok, ck_type(c, xt), NULL, NULL, NULL);
        }
        else if (elem != T_NONE && what->kind != AST_Ident && what->kind != AST_Selector)
        {
            ck_error(c, DIAG_FOR_BY_NAME, what->tok, NULL, NULL, NULL, NULL);
            elem = T_NONE;
        }
        uint32_t index_tok = names == 2 ? first : for_tok;
        push_local(c, index_tok, T_U64, 0);
        if (type_kind(ts, at) == T_ARRAY)
        {
            c->locals.data[c->locals.len - 1].below = type_len(ts, at); // xs[i]: in range
        }
        if (elem != T_NONE)
        {
            if (type_kind(ts, at) != T_ARRAY)
            {
                fx_panic(c, PANIC_INDEX); // `xs[i]` of a slice or a string: its length is checked
            }
            push_local(c, names == 2 ? second : first, elem, 0);
        }
    }
    for (uint32_t k = saved; k < c->locals.len; k++)
    {
        c->locals.data[k].bound = 2; // the loop's names: the loop moves them on
    }
    uint32_t saved_loop = c->loop_base;
    c->loop_base = saved; // a local from before the loop moved in its body: an error
    check_expr(c, n->For.body);
    c->loop_base = saved_loop;
    c->locals.len = saved;
    c->block_base = saved_base;
}

// ---- assignment

static TypeId sel_target_type(Ck *c, const Node *sel)
{
    const NodeInfo *i = ck_info(c, sel->Selector.target, 0);
    return i ? i->type : T_NONE;
}

// What an assignment does to the moves and the views: an owner copied moves (R54); a view of
// memory that ends is not kept in a place that outlives it (R69).
static void assign_moves_and_views(Ck *c, const Node *t, const Node *value, TypeId target)
{
    if (t->kind == AST_Index)
    {
        mv_take(c, value, t->tok, MV_ELEM, NULL); // `vs[i] = xs`
    }
    if (t->kind == AST_Ident || t->kind == AST_Selector)
    {
        mv_take(c, value, t->tok, t->kind == AST_Ident ? MV_LOCAL : MV_FIELD, NULL);
        Local *revived = local_named(c, t);
        if (revived && revived->mut)
        {
            revived->moved = 0;
        }
        if (t->kind == AST_Ident && !revived)
        {
            heap_kept(c, value, target, "a module's variable");
            vw_store(c, t, value, target); // (and what it views of the parameters)
        }
        else if (t->kind == AST_Ident)
        {
            dies_bind(c, revived, target, value, 1); // `t = a[..1]`: t views a now
        }
    }
    if (t->kind == AST_Selector || t->kind == AST_Index)
    {
        Local *whole = place_local(c, t); // `h.b = v` of a local h: h holds the view now
        if (whole)
        {
            dies_bind(c, whole, target, value, 1);
        }
        else
        {
            heap_kept(c, value, target,
                      t->kind == AST_Selector ? "a field"
                                              : "an element that outlives the function");
            vw_store(c, t, value, target);
        }
    }
    if (t->kind == AST_UnaryOp && ck_tok(c->m, t->tok)->kind == TOK_STAR)
    {
        heap_kept(c, value, target, "what a reference points to");
        vw_store(c, t, value, target);             // `*h = holder{ b: s }`
        mv_take(c, value, t->tok, MV_FIELD, NULL); // `*h = holder{ b: s }`
    }
}

static void check_assign(Ck *c, Node *n)
{
    Node *t = n->Assign.target, *value = n->Assign.value;
    const Types *ts = &c->ts;
    c->mv_target = t->kind == AST_Ident; // `xs = ys` revives a moved xs
    TypeId base = T_NONE,
           target = t->kind == AST_Index ? check_index(c, t, &base) : check_expr(c, t);
    c->mv_target = 0;
    c->expect = target;
    TypeId vt = check_expr(c, value);
    no_kept_write_ref(c, value);
    pw_assign(c, t, value, n->tok);
    assign_moves_and_views(c, t, value, target);
    fork_assign(c, t, n->tok);
    {
        const Node *base = t; // `pick(0, &w).k = 9`: written through what a call gives back
        while (base->kind == AST_Selector || base->kind == AST_Index ||
               base->kind == AST_ParenGroup || base->kind == AST_UnaryOp)
        {
            base = base->kind == AST_Selector  ? base->Selector.target
                   : base->kind == AST_Index   ? base->Index.target
                   : base->kind == AST_UnaryOp ? base->UnaryOp.operand
                                               : base->ParenGroup.expr;
        }
        if (base->kind == AST_Call)
        {
            uint32_t first = pw_relay_mark(c);
            relay_note(c, base, NULL, 0);
            pw_relay_field(c, first, t);
        }
    }
    int li = -1;
    const Node *named = t->kind == AST_Index ? t->Index.target : t;
    Sym *body = t->kind == AST_Index && ck_info(c, t, 0) ? ck_info(c, t, 0)->body : NULL;
    if (named->kind == AST_Ident && !body) // (`xs[i]` of a struct's body: an element of a field)
    {
        li = local_find(c, named->tok);
    }
    const Local *local = li >= 0 ? &c->locals.data[li] : NULL;
    if (local && c->literal && (uint32_t)li < c->fn_base)
    {
        ck_error(c, DIAG_LITERAL_ASSIGN, n->tok, ck_text(c->m, named->tok), NULL, NULL, NULL);
    }
    Sym *field = t->kind == AST_Selector ? (ck_info(c, t, 0) ? ck_info(c, t, 0)->ref : NULL) : NULL;
    Sym *afield = NULL;
    if (body && type_kind(ts, base) == T_ARRAY)
    {
        afield = body;
    }
    else if (t->kind == AST_Index && named->kind == AST_Selector && type_kind(ts, base) == T_ARRAY)
    {
        const NodeInfo *i = ck_info(c, named, 0);
        afield = i && i->ref && i->ref->kind == SYM_FIELD ? i->ref : NULL;
    }
    int by_pointer =
        t->kind == AST_Index &&
        ((type_kind(ts, base) == T_PTR && type_kind(ts, type_ref(ts, base)) == T_ARRAY) ||
         type_kind(ts, base) == T_DYN_MUT);
    const char *name = ck_text(c->m, t->kind == AST_Index ? named->tok : t->tok);
    if (check_immutable_target(c, n, t))
    {
        // `v.k = 7`, `c[0].k = 7`: said
    }
    else if (afield)
    {
        if (!(afield->flags & SYM_F_MUT))
        {
            ck_error(c, DIAG_IMMUTABLE_ELEMENTS, n->tok, "", name, NULL, NULL);
        }
        else if (!fits(c, vt, target))
        {
            ck_error(c, DIAG_ASSIGN_FITS, n->tok, ck_type(c, vt), ck_type(c, target), NULL, NULL);
        }
        else
        {
            check_bounds(c, value, target);
        }
    }
    else if (t->kind == AST_Selector && type_is_slice(ts, sel_target_type(c, t)) &&
             (ck_tok_is(c->m, t->tok, "len") || ck_tok_is(c->m, t->tok, "at")))
    {
        // `xs.len = n`, `xs.at = a` (R50): the words of a slice a field holds, as std's vec grows
        // and shrinks its body. Nothing checks them: the struct keeps its own bounds.
        const Node *sl = t->Selector.target;
        const NodeInfo *si = ck_info(c, sl, 0);
        Sym *sf = sl->kind == AST_Selector && si ? si->ref : NULL;
        if (!sf || sf->kind != SYM_FIELD)
        {
            ck_error(c, DIAG_ASSIGN_WORDS_NOT_FIELD, n->tok, NULL, NULL, NULL, NULL);
        }
        else if (!(sf->flags & SYM_F_MUT))
        {
            ck_error(c, DIAG_ASSIGN_WORDS_IMMUTABLE, n->tok, ck_text_n(sf->name, sf->len), NULL,
                     NULL, NULL);
        }
        else if (!fits(c, vt, T_U64))
        {
            ck_error(c, DIAG_ASSIGN_WORDS_FIT, n->tok, ck_type(c, vt), ck_text(c->m, t->tok), NULL,
                     NULL);
        }
    }
    else if (by_pointer)
    {
        if (!fits(c, vt, target))
        {
            ck_error(c, DIAG_ASSIGN_FITS, n->tok, ck_type(c, vt), ck_type(c, target), NULL, NULL);
        }
    }
    else if (t->kind == AST_Index &&
             (named->kind != AST_Ident || !local || type_kind(ts, base) != T_ARRAY))
    {
        ck_error(c,
                 base == T_STR                        ? DIAG_ASSIGN_BYTES
                 : type_is_slice(ts, base)            ? DIAG_ASSIGN_SLICE
                 : base == T_NONE || base == T_EXTERN ? DIAG_ASSIGN_ELEMENTS_OF
                                                      : DIAG_ASSIGN_ELEMENTS_OF,
                 n->tok, NULL, NULL, NULL, NULL);
    }
    else if (t->kind == AST_Index)
    {
        if (!local->mut)
        {
            ck_error(c, DIAG_IMMUTABLE_ELEMENTS, n->tok, local->param ? "parameter " : "local ",
                     name, NULL, NULL);
        }
        else if (!fits(c, vt, target))
        {
            ck_error(c, DIAG_ASSIGN_FITS, n->tok, ck_type(c, vt), ck_type(c, target), NULL, NULL);
        }
        else
        {
            check_bounds(c, value, target);
        }
    }
    else if (type_kind(ts, target) == T_ARRAY)
    {
        ck_error(c, DIAG_ASSIGN_ARRAY, n->tok, NULL, NULL, NULL, NULL);
    }
    else if (t->kind == AST_UnaryOp && ck_tok(c->m, t->tok)->kind == TOK_STAR && target != T_NONE)
    {
        if (!fits(c, vt, target))
        {
            ck_error(c, DIAG_ASSIGN_FITS, n->tok, ck_type(c, vt), ck_type(c, target), NULL, NULL);
        }
        else
        {
            check_bounds(c, value, target);
        }
    }
    else if (t->kind != AST_Ident && t->kind != AST_Selector)
    {
        ck_error(c, DIAG_ASSIGN_TARGET, n->tok, NULL, NULL, NULL, NULL);
    }
    else if (!local && t->kind == AST_Ident && ck_info(c, t, 0) && ck_info(c, t, 0)->ref &&
             ck_info(c, t, 0)->ref->kind == SYM_CONST &&
             !(ck_info(c, t, 0)->ref->flags & SYM_F_MUT))
    {
        ck_error(c, DIAG_IMMUTABLE_DECLARED, n->tok, "", name, NULL, NULL);
    }
    else if (local && local->context)
    {
        ck_error(c, DIAG_ASSIGN_CONTEXT, n->tok, name, NULL, NULL, NULL);
    }
    else if (local && local->bound == 2)
    {
        ck_error(c, DIAG_ASSIGN_FOR_NAME, n->tok, name, NULL, NULL, NULL);
    }
    else if (local && local->bound)
    {
        ck_error(c, DIAG_IMMUTABLE_BOUND, n->tok, name, NULL, NULL, NULL);
    }
    else if (local && local->heap)
    {
        ck_error(c, DIAG_ASSIGN_HEAP, n->tok, name, NULL, NULL, NULL);
    }
    else if (local && !local->mut)
    {
        ck_error(c, DIAG_IMMUTABLE_DECLARED, n->tok, local->param ? "parameter " : "local ", name,
                 NULL, NULL);
    }
    else if (field && field->kind == SYM_FIELD && !(field->flags & SYM_F_MUT))
    {
        ck_error(c, DIAG_IMMUTABLE_DECLARED, n->tok, "", name, NULL, NULL);
    }
    else if (!fits(c, vt, target))
    {
        ck_error(c, DIAG_ASSIGN_FITS, n->tok, ck_type(c, vt), ck_type(c, target), NULL, NULL);
    }
    else
    {
        check_bounds(c, value, target);
    }
}

// ---- check_expr ------------------------------------------------------------------------------

// The call `a := f(x)` can be bound: a Modal function, no primitive, and no array argument (an
// array is passed by its address, which would not be the value it had at the binding).
// 1: it can; 0: not a call to bind; -1: it cannot, reported.
static int bindable_call(Ck *c, Node *call)
{
    const NodeInfo *ci = ck_info(c, call, 0);
    Sym *fn = ci ? ci->ref : NULL;
    if (!fn || fn->kind != SYM_METHOD)
    {
        return 0;
    }
    const Node *callee = call->Call.callee;
    const NodeInfo *ti =
        callee->kind == AST_Selector ? ck_info(c, callee->Selector.target, 0) : NULL;
    if (ti && type_kind(&c->ts, ti->type) == T_TYPE)
    {
        return 0; // `T.m()`: a fresh value per call, not one bound
    }
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        if (type_kind(&c->ts, sym_param_type(c, fn, p)) == T_ARRAY)
        {
            ck_error(c, DIAG_CALL_BOUND_ARRAY, call->tok, NULL, NULL, NULL, NULL);
            return -1;
        }
    }
    return 1;
}

static TypeId check_define(Ck *c, Node *n)
{
    uint32_t name = n->tok;
    Node *value = n->Define.value;
    const Node *saved_handled = c->handled, *saved_guard = c->guard;
    if (n->Define.second && (value->kind == AST_Call || value->kind == AST_Match))
    {
        c->handled = value; // `n, e := f()`: f's error is e's (also through a stage on f)
        c->guard = value->kind == AST_Call ? value : NULL;
    }
    int frame = frame_reference(c, value);
    c->local_ref = frame == 1;
    c->literal_name = value->kind == AST_FnLit ? n->tok : 0; // named by its binding
    TypeId type = check_expr(c, value);
    no_kept_write_ref(c, value);
    c->local_ref = 0;
    c->handled = saved_handled;
    c->guard = saved_guard;
    if (n->Define.second) // `n, e := f()`: the value, then the error (guards.md §5)
    {
        return define_with_error(c, n, type);
    }
    int bound_call = 0; // `a := loop(u64, 1)`, then `a()`: the call, its arguments computed now
    if (type != T_NONE && value->kind == AST_Call && called_bare_later(c, name))
    {
        int bindable = bindable_call(c, value);
        if (bindable == 1)
        {
            bound_call = 1;
            type = type_sym(&c->ts, T_FUNC, ck_info(c, value, 0)->ref);
        }
        else if (bindable < 0)
        {
            type = T_NONE;
        }
    }
    if (type == T_VOID || type == T_NIL)
    {
        ck_error(c, DIAG_DEFINE_NO_VALUE, name, ck_text(c->m, name), NULL, NULL, NULL);
        type = T_NONE;
    }
    else if (type == T_INT_LIT)
    {
        type = T_INT; // an integer literal on its own is an int
    }
    check_bounds(c, value, type); // `x := 3000000000` does not fit the int it becomes
    mv_take(c, value, name, MV_LOCAL, NULL);
    // the local that holds the value: a copy of an array is this function's memory, and a view of
    // memory that ends makes it hold one too
    const Node *viewed_at;
    Local *viewed = kept_view_of(c, value, type, &viewed_at);
    fx_frame(c, type);
    push_local(c, name, type, 0); // immutable, as at module level; visible after its value
    pw_bind(c, name, value);
    Local *l = &c->locals.data[c->locals.len - 1];
    l->bound = 1;
    l->call = (uint8_t)bound_call;
    l->frame = frame != 0;
    l->heap = (uint8_t)(viewed && viewed->dies == DIES_GIVEN ? 2 : 0);
    l = &c->locals.data[c->locals.len - 1]; // (the table may have moved)
    if (type_kind(&c->ts, type) == T_ARRAY)
    {
        dies_mark(c, l, DIES_LOCAL);
        dies_bind(c, l, type, value, 0);
    }
    else
    {
        dies_bind(c, l, type, value, 0);
        if (!l->dies && holds_array(c, type)) // `s := box{ ... }`: s.arr is its own
        {
            dies_mark(c, l, DIES_STRUCT);
        }
    }
    return type;
}

// A local with its type: `name: T = v`, `T name [= v]`.
static TypeId check_local_decl(Ck *c, Node *n)
{
    const Node *tn = n->FieldDecl.type;
    if (tn->kind == AST_TypeArray && tn->TypeArray.length)
    {
        Exact known;
        if (!length_value(c, c->m, tn->TypeArray.length, &known) && !c->resolving_signature)
        {
            return check_runtime_array(c, n); // `[n]T buf`, n known when it runs (R58)
        }
    }
    TypeId declared = resolve_type(c, c->m, tn, c->owner, 1);
    if (dyn_only(c, declared) && (n->flags & AST_F_MUT))
    {
        ck_error(c, DIAG_DYN_ONLY, n->tok, NULL, NULL, NULL, NULL); // `[..]u32 ys = xs` waits
        declared = T_NONE;
    }
    Node *init = n->FieldDecl.init;
    if (init && is_zero_literal(init)) // `c: [3]u16 = {}`: the zero value, as `[3]u16 c` starts
    {
        init = NULL;
    }
    if (declared == T_VOID || declared == T_NIL)
    {
        ck_error(c, DIAG_LOCAL_TYPE_NO_VALUE, n->tok, ck_text(c->m, n->tok), NULL, NULL, NULL);
        declared = T_NONE;
    }
    int frame = init ? frame_reference(c, init) : 0;
    TypeId got = T_NONE;
    if (init)
    {
        c->local_ref = frame == 1;
        c->expect = declared;
        got = check_expr(c, init);
        no_kept_write_ref(c, init);
        c->local_ref = 0;
        if (!fits(c, got, declared))
        {
            const char *text = value_text(c, init);
            const char *hint = reference_hint(c, got, declared, text);
            ck_error(c, DIAG_INITIALIZE_FITS, init->tok, ck_type(c, declared), ck_type(c, got),
                     hint, NULL);
        }
        else
        {
            check_bounds(c, init, declared);
        }
        mv_take(c, init, n->tok, MV_LOCAL, NULL);
    }
    fx_frame(c, declared);
    push_local(c, n->tok, declared, (n->flags & AST_F_MUT) != 0); // after its own value
    pw_bind(c, n->tok, init);
    if (c->locals.len && c->locals.data[c->locals.len - 1].tok == n->tok && c->fn)
    {
        Local *l = &c->locals.data[c->locals.len - 1];
        if (type_kind(&c->ts, declared) == T_ARRAY) // `[3]u8 a = {}`: this function's memory
        {
            dies_mark(c, l, DIES_LOCAL);
            dies_bind(c, l, declared, init, 0); // (what its elements view)
        }
        else
        {
            dies_bind(c, l, declared, init, 0);       // `[]u8 v = a`
            if (!l->dies && holds_array(c, declared)) // `box s`: s.arr is its own
            {
                dies_mark(c, l, DIES_STRUCT);
            }
        }
    }
    // an *any made here (`a: *any = &p`) is a pair in this frame, as a literal's reference is
    int made_any = init && is_any_ref(c, declared) && !is_any_ref(c, got);
    if (c->locals.len)
    {
        c->locals.data[c->locals.len - 1].frame = frame != 0 || made_any;
    }
    return declared;
}

static TypeId check_zero_literal(Ck *c, Node *n, TypeId want)
{
    if (type_is_int(want) || want == T_BOOL || type_kind(&c->ts, want) == T_STRUCT ||
        type_is_slice(&c->ts, want))
    {
        return want; // `p = {}`, `f({})`, `return {}`
    }
    if (want == T_NONE)
    {
        ck_error(c, DIAG_ZERO_NO_TYPE, n->tok, NULL, NULL, NULL, NULL);
    }
    else
    {
        ck_error(c, DIAG_ZERO_BAD_TYPE, n->tok, ck_type(c, want),
                 type_kind(&c->ts, want) == T_ARRAY
                     ? " (an array is not assigned whole: `T a = {}` declares one zero)"
                     : "",
                 NULL, NULL);
    }
    return T_NONE;
}

TypeId check_expr(Ck *c, Node *n)
{
    TypeId want = c->expect; // for this expression only, not for those inside it
    c->expect = T_NONE;
    if (!n)
    {
        return T_VOID;
    }
    TypeId type = T_VOID;
    switch (n->kind)
    {
    case AST_NumberLit:
        type = T_INT_LIT;
        break;
    case AST_StringLit:
        check_string(c, n);
        type = T_STR;
        break;
    case AST_Ident:
        type = check_ident(c, n, c->type_arg);
        break;
    case AST_Call:
        type = check_call(c, n);
        break;
    case AST_Selector:
        type = check_selector(c, n);
        break;
    case AST_BinOp:
        type = check_binary(c, n);
        break;
    case AST_UnaryOp:
        type = check_unary(c, n);
        break;
    case AST_ParenGroup:
        c->expect = want;
        type = check_expr(c, n->ParenGroup.expr);
        break;
    case AST_StructLit:
        type = n->aux == 3 ? check_zero_literal(c, n, want) : check_struct_lit(c, n, want);
        break;
    case AST_Match:
        type = check_arms(c, n, want);
        break;
    case AST_Side: // a value of the side of a union the checker made: its type is set
    {
        const NodeInfo *i = ck_info(c, n, 0);
        type = i && i->type ? i->type : T_U64;
        break;
    }
    case AST_For:
        check_for(c, n);
        break;
    case AST_If: // if cond then [else other]: a statement
    {
        TypeId cond = check_expr(c, n->If.cond);
        if (cond != T_BOOL && cond != T_NONE && cond != T_EXTERN)
        {
            ck_error(c, DIAG_IF_CONDITION, n->If.cond->tok, ck_type(c, cond), NULL, NULL, NULL);
        }
        const Node *br = n->If.branches;
        MvFork fork;
        mv_fork(c, &fork);
        check_expr(c, br->Branch.then);
        mv_arm(c, &fork, br->Branch.then);
        if (br->Branch.other)
        {
            check_expr(c, br->Branch.other);
            mv_arm(c, &fork, br->Branch.other);
        }
        mv_join(c, &fork, br->Branch.other != NULL);
        break;
    }
    case AST_Index:
    {
        TypeId base;
        type = check_index(c, n, &base);
        break;
    }
    case AST_Assign:
        check_assign(c, n);
        break;
    case AST_Define:
        type = check_define(c, n);
        break;
    case AST_FieldDecl:
        type = check_local_decl(c, n);
        break;
    case AST_Return:
        check_return(c, n, n->Return.value);
        break;
    case AST_Block:
    {
        uint32_t saved = c->locals.len, saved_base = c->block_base;
        c->block_base = c->locals.len;
        for (Node *s = n->Block.stmts; s; s = s->next)
        {
            TypeId st = check_expr(c, s);
            const NodeInfo *si = st == T_ERROR && s->kind == AST_Call ? ck_info(c, s, 0) : NULL;
            if (si && si->ref && !fn_fails(si->ref))
            {
                error_goes_up(c, s->tok, si->ref); // `run()` alone: its error goes up
                fx_edge(c, si->ref, EE_ERRORS);
            }
        }
        c->locals.len = saved; // a block's locals end with the block
        c->block_base = saved_base;
        break;
    }
    case AST_FnLit:
        type = fnlit_expr(c, n);
        break;
    default:
        check_import(c, n);
        type = T_EXTERN;
        break;
    }
    // A part of what another function holds (`xs[i]`, `p.at`, a parameter, a module's variable) is
    // no value of this frame until it is copied: a local (check_define) or an argument
    // (check_args).
    if (type >= T__PRIM_COUNT && n->kind != AST_Index && n->kind != AST_Selector)
    {
        const NodeInfo *ni = n->kind == AST_Ident ? ck_info(c, n, 0) : NULL;
        const Local *nl = n->kind == AST_Ident ? local_named(c, n) : NULL;
        if (!(n->kind == AST_Ident &&
              ((ni && ni->ref) || (nl && nl->param && !nl->mut && !nl->frame))))
        {
            fx_frame(c, type);
        }
    }
    if (union_type(c, want) && type != want && type != T_NONE && type != T_ERROR &&
        type != T_EXTERN && type != T_VOID)
    {
        type = give_side(c, n, type, want); // `value v = 5`: the side that is 5
    }
    return set_type(c, n, type);
}

// ---- callables and declarations ---------------------------------------------------------------

// The body of a function: the parameters are locals, then the statements.
void check_callable(Ck *c, Node *decl, Sym *owner, Sym *sym)
{
    Node *f = decl->kind == AST_Define ? decl->Define.value : decl;
    Node *sig = f->kid[1];
    if (sym && sym->kind == SYM_METHOD && !spec_of(c, sym) && fn_is_generic(c, sym))
    {
        if (!generic_of(c, sym)) // (made once per type at its calls: only its specializations)
        {
            ck_note_out(c, OUT_TYPEFNS);
        }
        return;
    }
    Sym *saved_owner = c->owner, *saved_fn = c->fn;
    int saved_self = c->has_self, saved_in = c->in_body;
    TypeId saved_ret = c->ret;
    int saved_fails = c->fails, saved_nil = c->gives_nil;
    uint32_t saved_locals = c->locals.len, saved_base = c->block_base;
    int saved_mv_on = c->mv_on, saved_heap_on = c->heap_on;
    uint32_t saved_loop = c->loop_base, saved_body = c->body_base, saved_fn_base = c->fn_base;
    int saved_fork = c->pw_fork, saved_vw_on = c->vw_on;
    Sym *saved_literal = c->literal;
    int literal = f->kind == AST_FnLit && fn_is_literal(sym);
    VwBody vw_body;
    c->pw_fork = 0;
    if (!literal) // (a literal moves none of the locals around it, but follows its own owners)
    {
        c->mv_on = c->heap_on = 0;
    }
    c->loop_base = 0;
    c->body_base = UINT32_MAX; // (the parameters' block is the function's: see push_local)
    c->fn_base = c->locals.len;
    c->owner = owner;
    c->fn = sym;
    if (literal)
    {
        fnlit_enter(c, sym);
    }
    uint32_t saved_tail_base = c->tail_base, saved_tails = c->tails.len;
    c->tail_base = c->tails.len;
    if (sym)
    {
        fx_seen(c, sym); // its body: what it can raise is noted as it is checked
        if (sym->kind == SYM_METHOD)
        {
            // a pattern that does not match goes on to the next clause: what it does, raises and
            // lets fail, the call does
            fx_edge(c, next_clause(c, sym), EE_ERRORS | EE_PANICS | EE_CALLS);
            vw_next_clause(c, sym, next_clause(c, sym)); // and what its result views
        }
    }
    c->has_self = (f->flags & AST_F_SELF) != 0 || (literal && saved_self);
    vw_body_begin(c, &vw_body, sym);
    void *pw_body = pw_body_begin(c, literal);
    c->in_body = 1;
    Sym *outer_result = c->result_of;
    c->result_of = literal ? NULL : sym; // `[.]T`: what the body returns
    c->ret = resolve_type(c, c->m, sig ? sig->Sig.ret : NULL, owner, 1);
    c->result_of = outer_result;
    if (f->kind == AST_FnLit && (f->flags & AST_F_ONELINE) && !(sig && sig->Sig.ret))
    {
        c->ret = T_NONE; // `(a, b: u8): expr`: typed by its body
    }
    if (dyn_only(c, c->ret))
    {
        ck_error(c, DIAG_DYN_ONLY, sig->Sig.ret->tok, NULL, NULL, NULL, NULL);
        c->ret = T_NONE;
    }
    c->fails = sig && (sig->aux & SIG_FAILS);
    c->gives_nil = sig && (sig->aux & SIG_NIL);
    c->block_base = c->locals.len;
    int param_at = 0; // its place among the parameters, `self` apart
    for (Node *p = f->kid[0]; p; p = p->next)
    {
        if (p->flags & AST_F_PATTERN)
        {
            // a pattern binds no name: only its fit is checked
            pattern_check_param(c, p, param_type(c, c->m, p, owner, 0));
            param_at++;
            continue;
        }
        if (ck_tok_is(c->m, p->tok, "self"))
        {
            continue;
        }
        TypeId pt = param_type(c, c->m, p, owner, 1);
        if (dyn_only(c, pt) && (p->flags & AST_F_MUT))
        {
            ck_error(c, DIAG_DYN_ONLY, p->tok, NULL, NULL, NULL,
                     NULL); // `[..]u32 xs`: read, never written
        }
        if (p->flags & AST_F_MUT)
        {
            fx_frame(c, pt); // the body's own copy
        }
        push_local(c, p->tok, pt, (p->flags & AST_F_MUT) != 0);
        Local *l = &c->locals.data[c->locals.len - 1];
        l->param = 1;
        l->context = (p->flags & AST_F_CONTEXT) != 0;
        if (l->context)
        {
            Sym *st = struct_of(c, pt);
            if (st && st->len == 5 && !memcmp(st->name, "arena", 5))
            {
                fx_note(c, FX_ALLOCATES, p->tok); // it can allocate
            }
        }
        if ((p->flags & AST_F_MUT) && type_kind(&c->ts, pt) == T_ARRAY) // `[3]u8 a`: its own copy
        {
            dies_mark(c, l, DIES_COPY);
        }
        else if (holds_array(c, pt)) // a struct given by value: its arrays are the function's copy
        {
            dies_mark(c, l, DIES_STRUCT);
        }
        pw_param(c, l, param_at);
        vw_param(c, l, pt, param_at++);
    }
    c->body_base = c->locals.len;
    Node *body = sig ? sig->Sig.body : NULL;
    if (body && (c->ret == T_VOID || (f->flags & AST_F_ONELINE)))
    {
        fx_tail_mark(c, body);
    }
    if (body && (f->flags & AST_F_ONELINE) && f->kind == AST_FnLit && !(sig && sig->Sig.ret))
    {
        // `(k: u64): k * limit`: its result's type is the expression's, once its body is checked
        TypeId made = check_expr(c, body);
        if (sym && sym->vstate != 3) // (nobody is told the one of a circle: it would depend on who asks when)
        {
            TypeId t = made == T_INT_LIT ? T_INT : made == T_NONE ? T_VOID : made;
            if (c->job)
            {
                job_result(c, sym, t);
            }
            else
            {
                sym->vtype = t;
                sym->vstate = 2;
            }
        }
        TypeId declared = c->ret;
        c->ret = made; // (what it views of its parameters is its function's, as a `return` of it)
        heap_kept(c, body, made, the_result);
        vw_result(c, body);
        c->ret = declared;
    }
    else if (body && (f->flags & AST_F_ONELINE))
    {
        check_return(c, body, body); // `T name(params): expr` returns the expression
    }
    else if (body)
    {
        check_expr(c, body);
        if (c->ret != T_VOID && c->ret != T_NONE && !always_returns(body))
        {
            const char *name = sym ? ck_text_n(sym->name, sym->len) : ck_text(c->m, f->tok);
            ck_error(c, DIAG_MISSING_RETURN, f->tok, name, ck_type(c, c->ret), NULL, NULL);
        }
    }
    c->tails.len = saved_tails;
    c->tail_base = saved_tail_base;
    c->locals.len = saved_locals;
    c->block_base = saved_base;
    vw_body_end(c, &vw_body, saved_locals);
    pw_body_end(c, pw_body, sym);
    c->vw_on = saved_vw_on;
    c->pw_fork = saved_fork;
    c->mv_on = saved_mv_on;
    c->heap_on = saved_heap_on;
    if (literal)
    {
        fnlit_leave(c);
    }
    c->literal = saved_literal;
    c->loop_base = saved_loop;
    c->body_base = saved_body;
    c->fn_base = saved_fn_base;
    c->owner = saved_owner;
    c->fn = saved_fn;
    c->has_self = saved_self;
    c->in_body = saved_in;
    c->ret = saved_ret;
    c->fails = saved_fails;
    c->gives_nil = saved_nil;
    if (sym && c->ms->audit && !c->m->is_manifest) // (--audit: the order bodies end in)
    {
        VEC_PUSH(CHECK, &c->done, sym);
    }
}

// A field or a module-level variable: its type is resolved loudly, its initializer must fit it.
void check_field_decl(Ck *c, Node *decl, Sym *owner)
{
    TypeId declared = resolve_type(c, c->m, decl->FieldDecl.type, owner, 1);
    Node *init = decl->FieldDecl.init;
    if (decl->aux == FIELD_BODY && owner)
    {
        check_body_decl_field(c, decl, owner, declared); // the nameless field: the struct's body
    }
    if (dyn_only(c, declared) && !owner) // a module variable of it: a field holds one
    {
        ck_error(c, DIAG_DYN_ONLY, decl->tok, NULL, NULL, NULL, NULL);
        return;
    }
    if (init && !(decl->flags & AST_F_PLACED) && is_zero_literal(init)) // `u64 total = {}`
    {
        set_type(c, init, declared);
        return;
    }
    if (owner)
    {
        check_register(c, decl, owner, declared);
    }
    if (decl->flags & AST_F_PLACED)
    {
        if (!owner)
        {
            check_device(c, decl, declared);
        }
        return;
    }
    if (init)
    {
        c->expect = declared;
        TypeId got = check_expr(c, init);
        if (!fits(c, got, declared))
        {
            ck_error(c, DIAG_INITIALIZE_FITS, init->tok, ck_type(c, declared), ck_type(c, got), "",
                     NULL);
        }
        else
        {
            check_bounds(c, init, declared);
        }
    }
}

static Sym *decl_symbol(Ck *c, Sym *owner, const Node *decl)
{
    const Token *t = ck_tok(c->m, decl->tok);
    const Scope *scope = owner ? owner->members : c->m->r.scope;
    for (Sym *first = scope_find(scope, c->m->unit.src + t->start, t->len); first;)
    {
        for (Sym *o = first; o; o = o->kind == SYM_METHOD ? o->next_overload : NULL)
        {
            if (o->decl == decl)
            {
                return o;
            }
        }
        Sym *s = first->next;
        while (s && !(s->len == t->len && !memcmp(s->name, c->m->unit.src + t->start, t->len)))
        {
            s = s->next;
        }
        first = s;
    }
    return NULL;
}

// A struct that holds itself by value has no size: each is walked once (vstate: 1 being walked, 2
// done), and a field that leads back to one being walked closes the circle.
static void check_holds(Ck *c, Sym *st)
{
    if (st->vstate)
    {
        return;
    }
    st->vstate = 1;
    Mod *home = mod_at(c->ms, st->unit);
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind != AST_FieldDecl)
        {
            continue;
        }
        const Token *name = ck_tok(home, m->tok);
        Sym *f = scope_find(st->members, home->unit.src + name->start, name->len);
        TypeId t = f ? value_type(c, f) : T_NONE;
        while (type_kind(&c->ts, t) == T_ARRAY)
        {
            t = type_ref(&c->ts, t);
        }
        if (type_kind(&c->ts, t) != T_STRUCT)
        {
            continue;
        }
        Sym *in = type_symbol(&c->ts, t);
        if (in->vstate == 1)
        {
            const char *held = ck_text_n(in->name, in->len);
            Mod *saved = c->m;
            c->m = home;
            ck_error(c, DIAG_STRUCT_HOLDS_ITSELF, m->tok, held, ck_text_n(st->name, st->len), held,
                     NULL);
            c->m = saved;
            continue;
        }
        check_holds(c, in);
    }
    st->vstate = 2;
}

// The declarations of a unit that are not bodies: module values, fields, aliases, the statements.
static void check_decl_pass(Ck *c, Node *decl, Sym *enclosing)
{
    switch (decl->kind)
    {
    case AST_Define:
    {
        Node *v = decl->Define.value;
        if (v->kind == AST_FnLit || (!enclosing && each_binding(c, decl)))
        {
            break; // (a `grid := type.each(...)` is the struct it made: no value to check)
        }
        Sym *s = enclosing ? NULL
                           : scope_find(c->m->r.scope, ck_text(c->m, decl->tok),
                                        ck_tok(c->m, decl->tok)->len);
        TypeId t = check_expr(c, v);
        if (s && s->decl == decl)
        {
            s->vtype = t;
            s->vstate = 2;
        }
        Exact e;
        if (!enclosing && t == T_INT_LIT && !c->m->is_manifest &&
            (!exact_value(c, c->m, v, &e) || e < -(Exact)0x8000000000000000ull ||
             e > (Exact)UINT64_MAX))
        {
            ck_error(c, DIAG_CONSTANT_TOO_LARGE, decl->tok, ck_text(c->m, decl->tok), NULL, NULL,
                     NULL);
        }
        break;
    }
    case AST_FieldDecl:
        check_field_decl(c, decl, enclosing);
        break;
    case AST_StructDecl:
    {
        const Token *t = ck_tok(c->m, decl->tok);
        const Scope *scope = enclosing ? enclosing->members : c->m->r.scope;
        Sym *self = scope_find(scope, c->m->unit.src + t->start, t->len);
        if (self && self->kind == SYM_STRUCT)
        {
            for (Node *m = decl->StructDecl.members; m; m = m->next)
            {
                check_decl_pass(c, m, self);
            }
            if (union_sym(self))
            {
                check_union_decl(c, decl, self);
            }
            check_holds(c, self);
        }
        break;
    }
    case AST_TypeAlias:
    {
        if (resolve_type(c, c->m, decl->TypeAlias.type, NULL, 1) == T_NONE &&
            decl->TypeAlias.type->kind == AST_TypeName &&
            ck_tok(c->m, decl->TypeAlias.type->tok)->len == ck_tok(c->m, decl->tok)->len &&
            same_text(c->m, decl->TypeAlias.type->tok, decl->tok))
        {
            ck_error(c, DIAG_TYPE_ALIAS_SELF, decl->tok, ck_text(c->m, decl->tok), NULL, NULL,
                     NULL);
        }
        break;
    }
    case AST_MethodDecl:
    case AST_ValDecl:
    case AST_TypefnDecl:
    case AST_ImportAll:
    case AST_ImportPick:
        break;
    case AST_Call:
        check_expr(c, decl);
        break;
    default:
        check_expr(c, decl);
        break;
    }
}

static void check_body_decl(Ck *c, Node *decl, Sym *enclosing)
{
    switch (decl->kind)
    {
    case AST_MethodDecl:
    {
        Sym *sym = decl_symbol(c, enclosing ? enclosing : NULL, decl);
        if (!sym && !enclosing)
        {
            // attached to a struct of the file: `show(self: point)`
            Node *p = decl->MethodDecl.params;
            if (p && p->Param.type && p->Param.type->kind == AST_TypeName)
            {
                const Token *t = ck_tok(c->m, p->Param.type->tok);
                Sym *st = scope_find(c->m->r.scope, c->m->unit.src + t->start, t->len);
                if (st && st->kind == SYM_STRUCT)
                {
                    sym = decl_symbol(c, st, decl);
                }
            }
        }
        check_callable(c, decl, sym ? sym->owner : enclosing, sym);
        break;
    }
    case AST_Define:
        if (decl->Define.value->kind == AST_FnLit)
        {
            Sym *sym = decl_symbol(c, enclosing, decl);
            if (!sym && !enclosing)
            {
                Node *p = decl->Define.value->FnLit.params;
                if (p && p->Param.type && p->Param.type->kind == AST_TypeName)
                {
                    const Token *t = ck_tok(c->m, p->Param.type->tok);
                    Sym *st = scope_find(c->m->r.scope, c->m->unit.src + t->start, t->len);
                    if (st && st->kind == SYM_STRUCT)
                    {
                        sym = decl_symbol(c, st, decl);
                    }
                }
            }
            check_callable(c, decl, sym ? sym->owner : enclosing, sym);
        }
        break;
    case AST_StructDecl:
    {
        const Token *t = ck_tok(c->m, decl->tok);
        const Scope *scope = enclosing ? enclosing->members : c->m->r.scope;
        Sym *self = scope_find(scope, c->m->unit.src + t->start, t->len);
        if (self && self->kind == SYM_STRUCT)
        {
            for (Node *m = decl->StructDecl.members; m; m = m->next)
            {
                uint32_t turn;
                if (!inferred_fn(c, m, &turn)) // (it is a body by itself: jobs.c)
                {
                    check_body_decl(c, m, self);
                }
            }
        }
        break;
    }
    default:
        break;
    }
}

void check_body(Ck *c, Node *decl, Sym *in)
{
    check_body_decl(c, decl, in);
}

// Is there anything check_body does with it?
int has_body(const Node *d)
{
    return d->kind == AST_MethodDecl || d->kind == AST_StructDecl ||
           (d->kind == AST_Define && d->Define.value->kind == AST_FnLit);
}

// ---- the order bodies are checked in ------------------------------------------------------------
//
// A function's body after the functions it calls: what a body calls is read from its tokens (a
// name followed by `(`) and, when the name is a function of the file, that one is placed first.

static uint32_t text_hash(const char *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
    {
        h = (h ^ (uint8_t)p[i]) * 16777619u;
    }
    return h | 1u;
}

static int is_function_decl(const Node *d)
{
    return d->kind == AST_MethodDecl ||
           (d->kind == AST_Define && d->Define.value && d->Define.value->kind == AST_FnLit);
}

// The functions of the unit by name: what a lookup compares is in the entry, so a name that is not
// there, or is found, costs one place of memory and its text.
typedef struct
{
    uint32_t hash, start, len;
    uint32_t first; // 1 + the first declaration of the name (0: free)
} OrderName;

typedef struct
{
    const uint32_t *to; // the first declaration of each name its body calls, in order
    uint32_t n;
} OrderCalls;

typedef struct
{
    const Mod *m;
    Node **decls;
    uint32_t n, mask;
    const OrderName *names;
    OrderCalls *calls;
} Order;

static OrderName *order_name(OrderName *names, uint32_t mask, const char *src, const Token *t)
{
    uint32_t h = text_hash(src + t->start, t->len);
    OrderName *e = &names[h & mask];
    while (e->first && !(e->hash == h && e->len == t->len && !memcmp(src + e->start, src + t->start, t->len)))
    {
        e = e == &names[mask] ? names : e + 1;
    }
    e->hash = e->first ? e->hash : h; // (a free entry: the caller may take it)
    return e;
}

static void calls_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    const Order *o = ctx;
    if (!is_function_decl(o->decls[i]))
    {
        return;
    }
    const char *src = o->m->unit.src;
    TokenSpan parts[2];
    int nparts = unit_tokens(&o->m->unit, o->decls[i], i + 1 < o->n ? o->decls[i + 1] : NULL, parts);
    uint32_t kept[32], n = 0, cap = 32, *to = kept;
    for (int k = 0; k < nparts; k++)
    {
        uint32_t end = parts[k].to, first = parts[k].from + !k; // (its own name is not a call)
        const Token *t = ck_tok(o->m, first);
        for (uint32_t at = first; at < end && t->kind != TOK_EOF; at++, t++)
        {
            if (t->kind != TOK_IDENTIFIER || at + 1 >= end || t[1].kind != TOK_LPAREN)
            {
                continue;
            }
            uint32_t h = text_hash(src + t->start, t->len);
            const OrderName *e = &o->names[h & o->mask];
            while (e->first && !(e->hash == h && e->len == t->len && !memcmp(src + e->start, src + t->start, t->len)))
            {
                e = e == &o->names[o->mask] ? o->names : e + 1;
            }
            if (!e->first)
            {
                continue;
            }
            if (n == cap)
            {
                uint32_t *more = REGION_NEW(CHECK, uint32_t, 2 * (size_t)cap);
                to = memcpy(more, to, n * sizeof(uint32_t));
                cap *= 2;
            }
            to[n++] = e->first - 1;
        }
    }
    if (n)
    {
        o->calls[i] = (OrderCalls){memcpy(REGION_NEW(CHECK, uint32_t, n), to, n * sizeof(uint32_t)), n};
    }
}

uint32_t body_order(Ck *c, Node ***out)
{
    const Mod *m = c->m;
    uint32_t n = (uint32_t)count_list(m->unit.root->Module.decls);
    Node **decls = REGION_NEW(CHECK, Node *, n + 1), **placed = REGION_NEW(CHECK, Node *, n + 1);
    uint32_t *next = REGION_ZNEW(CHECK, uint32_t, n + 1); // 1 + the next declaration of its name
    uint32_t *last = REGION_NEW(CHECK, uint32_t, n + 1);  // (of a name's first)
    uint32_t cap = 16;
    while (cap < n * 2 + 2)
    {
        cap *= 2;
    }
    OrderName *names = REGION_ZNEW(CHECK, OrderName, cap);
    uint32_t i = 0;
    for (Node *d = m->unit.root->Module.decls; d; d = d->next, i++)
    {
        decls[i] = d;
        if (!is_function_decl(d))
        {
            continue;
        }
        const Token *t = ck_tok(m, d->tok);
        OrderName *e = order_name(names, cap - 1, m->unit.src, t);
        if (e->first) // another definition of the name: chained after the last
        {
            next[last[e->first - 1]] = i + 1;
        }
        else
        {
            e->start = t->start, e->len = t->len, e->first = i + 1;
        }
        last[e->first - 1] = i;
    }
    Order o = {m, decls, n, cap - 1, names, REGION_ZNEW(CHECK, OrderCalls, n + 1)};
    tear_run(c->tear, n, 64, calls_job, &o);
    struct
    {
        uint32_t i, at, chain; // the declaration, its next call, the next definition of the last one
    } *stack = region_alloc(CHECK, (n + 1) * sizeof *stack, _Alignof(uint32_t));
    uint8_t *seen = REGION_ZNEW(CHECK, uint8_t, n + 1);
    uint32_t nout = 0;
    for (uint32_t root = 0; root < n; root++)
    {
        if (seen[root])
        {
            continue;
        }
        seen[root] = 1;
        uint32_t sp = 0;
        stack[sp].i = root, stack[sp].at = stack[sp].chain = 0, sp++;
        while (sp)
        {
            uint32_t me = stack[sp - 1].i, to;
            if (stack[sp - 1].chain)
            {
                to = stack[sp - 1].chain - 1;
            }
            else if (stack[sp - 1].at < o.calls[me].n)
            {
                to = o.calls[me].to[stack[sp - 1].at++];
            }
            else
            {
                placed[nout++] = decls[me];
                sp--;
                continue;
            }
            stack[sp - 1].chain = next[to];
            if (!seen[to])
            {
                seen[to] = 1;
                stack[sp].i = to, stack[sp].at = stack[sp].chain = 0, sp++;
            }
        }
    }
    *out = placed;
    return nout;
}

// ---- std's bodies that are reached -------------------------------------------------------------
//
// A body of std is checked only when something reaches it (its facts are read by the callers; --sig
// lists them all). Reached is read from the tokens, by name: a function of std is reached when a
// name it carries is written in a program file, in a declaration of std that is not a function, or
// in the body of a function of std that is reached. A name is an over-approximation (a body that is
// checked and never called says what any body says), never an under-approximation: a call, a stage
// `xs.(push: v)` and a function passed as a value all write the name.

typedef struct
{
    Mod *m;
    Node *d;
    uint32_t from, to; // the tokens of the declaration, as body_order reads them
    uint32_t next;     // 1 + the next declaration of the same name
} StdFn;
typedef struct
{
    const char *p;
    uint32_t len, first; // first: 1 + the first declaration
    uint8_t reached;
} StdName;
typedef struct
{
    const Mod *m;
    uint32_t from, to;
} StdPiece;
typedef struct StdReach
{
    StdFn *fns;
    StdName *names;
    uint32_t cap;
    uint32_t *work, nwork;
    uint64_t seen[4]; // (first byte, length) of the names: most words are not any
    StdPiece *pieces; // the tokens of the program, and the names each piece uses (cap / 64 words)
    uint64_t *hits;
} StdReach;

static unsigned std_key(const char *p, uint32_t len)
{
    return ((uint8_t)p[0] * 7u + len) & 255u;
}

static int std_fn_reached(StdReach *r, const Mod *m, const Node *d);

enum { STD_PIECE = 8192 }; // how many tokens of the program one job reads

// Where the name is, or would be.
static StdName *std_slot(const StdReach *r, const char *p, uint32_t len)
{
    uint32_t s = text_hash(p, len) & (r->cap - 1);
    while (r->names[s].p && (r->names[s].len != len || memcmp(r->names[s].p, p, len)))
    {
        s = (s + 1) & (r->cap - 1);
    }
    return &r->names[s];
}

static const StdName *std_name(const StdReach *r, const char *p, uint32_t len)
{
    const StdName *e = std_slot(r, p, len);
    return e->p ? e : NULL;
}

// The names used in some tokens: a bit in `hit` for each (its place in r->names). Nothing else is
// written, so the pieces of the program are read by jobs.
static void std_scan(const StdReach *r, const Mod *m, uint32_t from, uint32_t to, uint64_t *hit)
{
    for (uint32_t t = from; t < to; t++)
    {
        const Token *k = ck_tok(m, t);
        if (k->kind == TOK_EOF)
        {
            break;
        }
        if (k->kind != TOK_IDENTIFIER)
        {
            continue;
        }
        unsigned key = std_key(m->unit.src + k->start, k->len);
        if (!(r->seen[key >> 6] >> (key & 63) & 1))
        {
            continue;
        }
        // a use of a function: a call `f(...)`, a member `x.f`, a stage `.(f: ...)` or `.(f)`, a
        // name given as a value (after `:=`, `=`, `:` or `return`, or alone among arguments) and a
        // pick (`val (f as g): import(...)`: a use in the file that renames it)
        int prev = t ? (int)ck_tok(m, t - 1)->kind : TOK_EOF, next = (int)ck_tok(m, t + 1)->kind;
        int use = next == TOK_LPAREN || next == TOK_AS || prev == TOK_AS || prev == TOK_DOT ||
                  (prev == TOK_LPAREN && t >= 2 && ck_tok(m, t - 2)->kind == TOK_DOT) ||
                  ((prev == TOK_LPAREN || prev == TOK_COMMA) &&
                   (next == TOK_COMMA || next == TOK_RPAREN)) ||
                  prev == TOK_DEFINE || prev == TOK_EQ || prev == TOK_COLON || prev == TOK_RETURN;
        if (!use)
        {
            continue;
        }
        const StdName *e = std_name(r, m->unit.src + k->start, k->len);
        if (e)
        {
            size_t at = (size_t)(e - r->names);
            hit[at >> 6] |= 1ull << (at & 63);
        }
    }
}

// The names of `hit` are reached, and `hit` is empty again.
static void std_hit(StdReach *r, uint64_t *hit)
{
    for (uint32_t w = 0; w < r->cap / 64; w++)
    {
        for (; hit[w]; hit[w] &= hit[w] - 1)
        {
            StdName *e = &r->names[w * 64 + (uint32_t)__builtin_ctzll(hit[w])];
            for (uint32_t f = e->reached ? 0 : e->first; f; f = r->fns[f - 1].next)
            {
                r->work[r->nwork++] = f - 1;
            }
            e->reached = 1;
        }
    }
}

static void std_scan_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    const StdReach *r = ctx;
    const StdPiece *p = &r->pieces[i];
    std_scan(r, p->m, p->from, p->to, r->hits + (size_t)i * (r->cap / 64));
}

static StdReach *std_reach(Ck *c, uint32_t n)
{
    ModuleSet *ms = c->ms;
    uint32_t nfn = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        Mod *m = mod_at(ms, i);
        if (!m->broken && m->in_std && m->unit.root)
        {
            for (Node *d = m->unit.root->Module.decls; d; d = d->next)
            {
                nfn += is_function_decl(d);
            }
        }
    }
    StdReach *r = REGION_ZNEW(CHECK, StdReach, 1);
    r->cap = 64; // (a whole word of `hits`)
    while (r->cap < nfn * 2 + 2)
    {
        r->cap *= 2;
    }
    r->fns = REGION_NEW(CHECK, StdFn, nfn + 1);
    r->names = REGION_ZNEW(CHECK, StdName, r->cap);
    r->work = REGION_NEW(CHECK, uint32_t, nfn + 1);
    nfn = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        Mod *m = mod_at(ms, i);
        if (m->broken || !m->in_std || !m->unit.root)
        {
            continue;
        }
        for (Node *d = m->unit.root->Module.decls; d; d = d->next)
        {
            if (!is_function_decl(d))
            {
                continue;
            }
            const Token *t = ck_tok(m, d->tok);
            StdName *e = std_slot(r, m->unit.src + t->start, t->len);
            e->p = m->unit.src + t->start;
            e->len = t->len;
            unsigned key = std_key(m->unit.src + t->start, t->len);
            r->seen[key >> 6] |= 1ull << (key & 63);
            StdFn *f = &r->fns[nfn++];
            f->m = m;
            f->d = d;
            f->from = d->tok + 1;
            f->to = d->next ? d->next->tok : UINT32_MAX;
            f->next = e->first;
            e->first = nfn;
        }
    }
    // the roots: the files of the program, and what std declares that is not a function
    uint32_t npiece = 0, words = r->cap / 64;
    for (uint32_t i = 0; i < n; i++)
    {
        Mod *m = mod_at(ms, i);
        npiece += m->broken || m->in_std || !m->unit.root ? 0 : (m->unit.ntoks + STD_PIECE - 1) / STD_PIECE;
    }
    r->pieces = REGION_NEW(CHECK, StdPiece, npiece + 1);
    r->hits = REGION_ZNEW(CHECK, uint64_t, (size_t)(npiece + 1) * words); // (and one for std's)
    uint64_t *hit = r->hits + (size_t)npiece * words;
    npiece = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        Mod *m = mod_at(ms, i);
        if (m->broken || !m->unit.root)
        {
            continue;
        }
        if (!m->in_std)
        {
            for (uint32_t at = 0; at < m->unit.ntoks; at += STD_PIECE)
            {
                uint32_t left = m->unit.ntoks - at;
                r->pieces[npiece++] = (StdPiece){m, at, at + (left < STD_PIECE ? left : STD_PIECE)};
            }
            continue;
        }
        for (Node *d = m->unit.root->Module.decls; d; d = d->next)
        {
            uint32_t from = d->tok + 1, to = d->next ? d->next->tok : UINT32_MAX;
            if (!is_function_decl(d) &&
                !(d->kind == AST_Define && d->Define.value && ast_import_root(d->Define.value)))
            {
                std_scan(r, m, from, to, hit); // (an alias, `map := import(array).map`, names, reaches nothing)
            }
        }
    }
    tear_run(c->tear, npiece, 1, std_scan_job, r);
    for (uint32_t i = 0; i <= npiece; i++)
    {
        std_hit(r, r->hits + (size_t)i * words);
    }
    while (r->nwork)
    {
        const StdFn *f = &r->fns[r->work[--r->nwork]];
        std_scan(r, f->m, f->from, f->to, hit);
        std_hit(r, hit);
    }
    return r;
}

// Do these tokens name a function of std that nothing did? (Of a program kept open: its body was not checked.)
int std_newly_reached(const Ck *c, const Mod *m, TokenSpan t)
{
    const StdReach *r = c->reach;
    uint32_t words = r ? r->cap / 64 : 0;
    int found = 0;
    uint64_t *hit = calloc(words + 1, sizeof(uint64_t));
    if (r && hit)
    {
        std_scan(r, m, t.from, t.to, hit);
    }
    for (uint32_t w = 0; hit && w < words; w++)
    {
        for (; hit[w]; hit[w] &= hit[w] - 1)
        {
            found |= !r->names[w * 64 + (uint32_t)__builtin_ctzll(hit[w])].reached;
        }
    }
    free(hit);
    return found || !hit || !r;
}

// a file of std with a body to check (one with none has no declarations to settle before it)
static int std_unit_reached(StdReach *r, const Mod *m)
{
    for (Node *d = m->unit.root->Module.decls; d; d = d->next)
    {
        if (is_function_decl(d) && std_fn_reached(r, m, d))
        {
            return 1;
        }
    }
    return 0;
}

static int std_fn_reached(StdReach *r, const Mod *m, const Node *d)
{
    if (!is_function_decl(d))
    {
        return 1;
    }
    const Token *t = ck_tok(m, d->tok);
    const StdName *e = std_name(r, m->unit.src + t->start, t->len);
    return e && e->reached;
}

// ---- the units ---------------------------------------------------------------------------------

static int domain_bool(Ck *c, const Mod *m, const char *key, int fallback)
{
    const Mod *man = c->ms->domains.data[m->domain].manifest;
    if (!man)
    {
        return fallback;
    }
    for (const Node *d = man->unit.root->Module.decls; d; d = d->next)
    {
        if (d->kind == AST_Define && d->Define.value && d->Define.value->kind == AST_Ident &&
            ck_tok_is(man, d->tok, key))
        {
            return ck_tok_is(man, d->Define.value->tok, "true");
        }
    }
    return fallback;
}

// The units in the order their bodies are checked: a file a file imports before it.
static void unit_order(ModuleSet *ms, uint32_t i, uint8_t *state, uint32_t *out, uint32_t *nout)
{
    if (state[i])
    {
        return;
    }
    state[i] = 1;
    Mod *m = mod_at(ms, i);
    for (uint32_t k = 0; k < m->imports.len; k++)
    {
        if (m->imports.data[k])
        {
            unit_order(ms, m->imports.data[k]->id, state, out, nout);
        }
    }
    out[(*nout)++] = i;
}

static Ck *check_new(ModuleSet *ms)
{
    Ck *c = REGION_ZNEW(CHECK, Ck, 1);
    c->ms = ms;
    c->open = ms->open;
    types_init(&c->ts);
    layout_env_init(c);
    return c;
}

void begin_unit(Ck *c, Mod *m)
{
    c->m = m;
    c->owner = NULL;
    c->fn = NULL;
    c->in_body = 0;
    c->has_self = 0;
    c->locals.len = 0;
    c->block_base = 0;
    c->expect = T_NONE;
    c->implicit_self = domain_bool(c, m, "implicit_self", 0);
}

// The units loaded while the bodies were checked (std/local.modal for a `[n]T` local, and what it
// imports): declared and checked now, out loud as v2 does, before the facts over the call graph.
static void late_units(Ck *c)
{
    ModuleSet *ms = c->ms;
    uint32_t out_was = c->out; // (what std's own bodies leave out is not the program's)
    while (c->units_done < ms->mods.len)
    {
        uint32_t from = c->units_done, to = ms->mods.len;
        c->units_done = to;
        for (uint32_t i = from; i < to; i++)
        {
            Mod *m = mod_at(ms, i);
            if (m->broken || !m->unit.root)
            {
                continue;
            }
            begin_unit(c, m);
            for (Node *d = m->unit.root->Module.decls; d; d = d->next)
            {
                check_decl_pass(c, d, NULL);
            }
        }
        for (uint32_t i = from; i < to; i++)
        {
            Mod *m = mod_at(ms, i);
            if (m->broken || !m->unit.root)
            {
                continue;
            }
            begin_unit(c, m);
            Node **decls;
            uint32_t nd = body_order(c, &decls);
            for (uint32_t k = 0; k < nd; k++)
            {
                check_body_decl(c, decls[k], NULL);
            }
        }
    }
    c->out = out_was;
}

uint32_t check_out(const Ck *checked)
{
    return checked->out;
}

int check_set(ModuleSet *ms, uint32_t *out, int sig, Tear *tear, Ck **checked)
{
    Ck *c = check_new(ms);
    c->tear = tear;
    *checked = c;
    uint32_t n = ms->mods.len;
    c->units_done = n;
    // every file's declarations first (load order), then the bodies: callees' files first
    uint8_t *clean = REGION_ZNEW(CHECK, uint8_t, n + 1); // no error in the declarations of the unit
    for (uint32_t i = 0; i < n; i++)
    {
        Mod *m = mod_at(ms, i);
        if (m->broken || m->in_std || !m->unit.root)
        {
            continue;
        }
        begin_unit(c, m);
        int before = c->errors;
        for (Node *d = m->unit.root->Module.decls; d; d = d->next)
        {
            check_decl_pass(c, d, NULL);
        }
        clean[i] = c->errors == before && !m->errors;
    }
    ptime_mark("decls");
    uint8_t *state = REGION_ZNEW(CHECK, uint8_t, n + 1);
    uint32_t *order = REGION_NEW(CHECK, uint32_t, n + 1), norder = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        unit_order(ms, i, state, order, &norder);
    }
    ptime_mark("order");
    // std's bodies, checked without a word, before the program's: a call of one has its facts.
    // --sig lists them all; otherwise only the ones reached are checked (std_reach).
    {
        uint32_t out_was = c->out;
        int errors_was = c->errors;
        c->quiet++;
        StdReach *reach = c->reach = sig ? NULL : std_reach(c, n); // (--sig lists every body of std)
        ptime_mark("std_reach");
        for (uint32_t i = 0; i < n; i++)
        {
            Mod *m = mod_at(ms, i);
            if (m->broken || !m->in_std || !m->unit.root || (reach && !std_unit_reached(reach, m)))
            {
                continue;
            }
            begin_unit(c, m);
            for (Node *d = m->unit.root->Module.decls; d; d = d->next)
            {
                check_decl_pass(c, d, NULL);
            }
        }
        for (uint32_t k = 0; k < norder; k++)
        {
            Mod *m = mod_at(ms, order[k]);
            if (m->broken || !m->in_std || !m->unit.root || (reach && !std_unit_reached(reach, m)))
            {
                continue;
            }
            begin_unit(c, m);
            Node **decls;
            uint32_t nd = body_order(c, &decls);
            for (uint32_t i = 0; i < nd; i++)
            {
                if (!reach || std_fn_reached(reach, m, decls[i]))
                {
                    check_body_decl(c, decls[i], NULL);
                }
            }
        }
        c->quiet--;
        c->out = out_was;
        c->errors = errors_was;
    }
    ptime_mark("std_bodies");
    Mod **units = REGION_NEW(CHECK, Mod *, norder + 1);
    uint32_t nunits = 0;
    for (uint32_t k = 0; k < norder; k++)
    {
        Mod *m = mod_at(ms, order[k]);
        if (!m->broken && !m->in_std && m->unit.root)
        {
            units[nunits++] = m;
        }
    }
    inferred_start(c, units, nunits);
    bodies_check(c, units, nunits, sig != 0);
    inferred_say(c);
    ptime_mark("bodies");
    late_units(c);
    ptime_mark("late_units");
    for (uint32_t done = ~0u; done != c->specs.len + c->made.len + c->ms->each.len;)
    {
        done = c->specs.len + c->made.len + c->ms->each.len;
        each_drain(c);
        specs_drain(c); // the functions made once per type, each once, where its generic is written
        typefn_drain(c); // the structs type functions made: their fields, once
    }
    ptime_mark("drain");
    checks_say(c);
    // Here every body is checked and the facts a body decides on its own are settled (moves, memory
    // that ends, what may be written, forks). What v2 settles over the call graph after its bodies
    // is settled here, once: the graph of calls the bodies noted (effects.c) serves the passes
    // that follow it.
    // The compiler runs the module level of each unit that has no error in its declarations (v2
    // does it before the bodies; here they are checked, so what a call reaches has its facts).
    for (uint32_t k = 0; k < norder; k++)
    {
        Mod *m = mod_at(ms, order[k]);
        if (clean[order[k]] && !m->broken && !m->in_std && m->unit.root)
        {
            ct_unit(c, m);
        }
    }
    ptime_mark("ct_unit");
    if (!getenv(
            "MODAL3_STOP_BEFORE_SETTLE")) // (check_diff.sh: the oracle without --settle stops here)
    {
        (c->open ? open_finish : fx_finish)(c);
    }
    ptime_mark("fx_finish");
    if (out)
    {
        *out = c->out;
    }
    if (!c->open) // (it is said with each answer)
    {
        ct_release(c);
    }
    ptime_mark("ct_release"); // (v2 prints what the compile ran before the contract)
    if (sig == 1)
    {
        sig_print(c);
        if (getenv("MODAL3_SIG_MARK")) // (check_diff.sh: where the contract ends and the build's output begins)
        {
            printf("== end sig\n");
        }
    }
    return c->errors;
}
