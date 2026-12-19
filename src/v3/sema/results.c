// results.c (v3): a result that can fail (`, error`) or be absent (`, nil`), by what the checker
// must know of the functions that say so (guards.md §5): who takes the error, who is told it goes
// up, what `n, e := f()` binds. What a call can raise is a fact of the call graph (stage 3e).
#include "v3/sema/flow.h"

static const Node *fn_sig(const Sym *fn)
{
    return fn && fn->kind == SYM_METHOD && fn->decl ? fn_node(fn)->kid[1] : NULL;
}

int fn_fails(Sym *fn)
{
    const Node *sig = fn_sig(fn);
    return sig && (sig->aux & SIG_FAILS);
}

int fn_nil(Sym *fn)
{
    const Node *sig = fn_sig(fn);
    return sig && (sig->aux & SIG_NIL);
}

// An error that is not handled here goes up: the function must say so.
void error_goes_up(Ck *c, uint32_t at, Sym *fn)
{
    if (c->fails || c->ret == T_ERROR || !c->in_body)
    {
        return;
    }
    const char *name = ck_text_n(fn->name, fn->len);
    ck_error(c, DIAG_ERROR_GOES_UP, at, name, c->fn ? ck_text_n(c->fn->name, c->fn->len) : "", NULL,
             NULL);
}

// The number of an error's name: unique in the program, and never 0 (nil: no error). std's panics
// (std/panic.modal: `division: error`, ...) are the numbers 1 to 7, in the order the file names
// them; a program's own errors start at 16, so they never meet these.
uint64_t error_id(Ck *c, const Sym *s)
{
    static const char *const panics[] = {
#define PANIC(name) #name,
#include "v3/defs/panic.def"
#undef PANIC
    };
    const Mod *m = mod_at(c->ms, s->unit);
    if (m->in_std && !s->owner)
    {
        const char *unit;
        uint32_t ul;
        unit_name_of(m->canon, &unit, &ul);
        if (ul == 5 && memcmp(unit, "panic", 5) == 0)
        {
            for (unsigned k = 0; k < sizeof(panics) / sizeof(panics[0]); k++)
            {
                if (s->len == strlen(panics[k]) && memcmp(s->name, panics[k], s->len) == 0)
                {
                    return k + 1;
                }
            }
        }
    }
    return ((uint64_t)s->unit << 24 | s->id) + 16;
}

// Is the name at name_tok read after it, before the end of its block? (`n, e := f()`: an e no line
// reads is an error no one handles.)
static int error_mentioned_later(Ck *c, uint32_t name_tok)
{
    const Unit *u = &c->m->unit;
    int depth = 0;
    for (size_t i = name_tok + 1; u->toks[i].kind != TOK_EOF; i++)
    {
        const Token *t = &u->toks[i];
        if (t->kind == TOK_RBRACE && --depth < 0)
        {
            return 0;
        }
        if (t->kind == TOK_LBRACE)
        {
            depth++;
        }
        else if (t->kind == TOK_IDENTIFIER && same_text(c->m, (uint32_t)i, name_tok) &&
                 u->toks[i - 1].kind != TOK_DOT)
        {
            return 1;
        }
    }
    return 0;
}

// `n, e := f(...)` where f takes the `arena` context: does an error give the arena back? Only when
// nothing the call allocates can stay reachable after it: its value holds no reference, no other
// argument is one, and neither f nor a function it calls uses a mutable module variable (the last
// is decided once the call graph is closed, effects.c).
static void arena_note(Ck *c, const Node *define, const Node *call, Sym *callee, TypeId vt)
{
    const Mod *home = mod_at(c->ms, callee->unit);
    const Node *params = fn_params(c, callee), *a = call->Call.args;
    int arity = 0, contexts = 0, arena = 0, blocked = 0;
    for (const Node *p = params; p; p = p->next)
    {
        arity++;
        contexts += (p->flags & AST_F_CONTEXT) != 0;
    }
    int given = 0;
    for (const Node *x = a; x; x = x->next)
    {
        given++;
    }
    int fills = contexts && given < arity;
    for (const Node *p = params; p; p = p->next)
    {
        if (p->flags & AST_F_CONTEXT)
        {
            if (ck_tok_is(home, p->tok, "arena"))
            {
                const Node *x = fills ? NULL : a;
                while (x && x->kind == AST_ParenGroup)
                {
                    x = x->ParenGroup.expr;
                }
                if (!fills && !(x && x->kind == AST_Ident && ck_tok_is(c->m, x->tok, "arena")))
                {
                    return; // an arena that is not the caller's `arena`: nothing is given back
                }
                arena = 1;
            }
            a = fills ? a : (a ? a->next : a);
            continue;
        }
        if (spec_of(c, callee) && spec_type_param(spec_of(c, callee), p))
        {
            a = a ? a->next : a;
            continue;
        }
        TypeId pt = sym_param_type(c, callee, p);
        if (type_kind(&c->ts, pt) == T_PTR || pt == T_STR)
        {
            blocked = 1; // (an argument that is a reference)
        }
        a = a ? a->next : a;
    }
    if (!arena)
    {
        return;
    }
    if (!blocked && !(type_is_int(vt) || vt == T_BOOL || vt == T_ERROR || vt == T_VOID || vt == T_NONE))
    {
        blocked = 2; // (the value)
    }
    fx_arena_note(c, define, callee, blocked, call->tok);
}

// `n, e := f()`: the value is bound, then the error; `type` is the type of the call.
TypeId define_with_error(Ck *c, Node *n, TypeId type)
{
    uint32_t name = n->tok;
    Node *value = n->Define.value;
    const char *second = ck_text(c->m, n->Define.second->tok);
    const NodeInfo *vi = ck_info(c, value, 0);
    Sym *callee = vi && (value->kind == AST_Call || value->kind == AST_Match) ? vi->ref : NULL;
    if (!callee || callee->kind != SYM_METHOD)
    {
        ck_error(c, DIAG_DEFINE_ERROR_NOT_CALL, n->Define.second->tok, second, NULL, NULL, NULL);
    }
    else if (fn_nil(callee))
    {
        ck_error(c, DIAG_DEFINE_ERROR_NIL, n->Define.second->tok,
                 ck_text_n(callee->name, callee->len), second, NULL, NULL);
    }
    else if (type == T_ERROR && !fn_fails(callee))
    {
        ck_error(c, DIAG_DEFINE_ERROR_ONLY, n->Define.second->tok, second, NULL, NULL, NULL);
    }
    if (type == T_INT_LIT)
    {
        type = T_INT;
    }
    push_local(c, name, type == T_VOID ? T_NONE : type, 0);
    c->locals.data[c->locals.len - 1].bound = 1;
    pw_bind(c, name, value);
    dies_bind(c, &c->locals.data[c->locals.len - 1], type, value,
              0); // what it views, through the call
    push_local(c, n->Define.second->tok, T_ERROR, 0);
    Local *e = &c->locals.data[c->locals.len - 1];
    e->bound = 1;
    e->err_of = callee && value->kind == AST_Call ? callee : NULL;
    if (callee && value->kind == AST_Call)
    {
        arena_note(c, n, value, callee, type);
    }
    int nothing = 0; // what the call can raise, when it is known already
    if (callee && value->kind == AST_Call && !fn_fails(callee))
    {
        FxSet set;
        fx_error_set(c, callee, &set);
        nothing = set.whole && !set.panics && !set.n && !set.any;
        if (!set.whole && set.std_unseen)
        {
            ck_note_out(c, OUT_ERROR_SETS); // a function of std, whose body is not checked here
        }
    }
    if (nothing)
    {
        ck_error(c, DIAG_DEFINE_ALWAYS_NIL, n->Define.second->tok, second,
                 ck_text_n(callee->name, callee->len), NULL, NULL);
    }
    else if (!error_mentioned_later(c, n->Define.second->tok))
    {
        fx_panic(c, PANIC_UNHANDLED); // an error that reaches it stops the program
    }
    return type;
}
