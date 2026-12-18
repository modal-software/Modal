// results.c (v3): a result that can fail (`, error`) or be absent (`, nil`), by what the checker
// must know of the functions that say so (guards.md §5): who takes the error, who is told it goes
// up, what `n, e := f()` binds. What a call can raise is a fact of the call graph (stage 3e).
#include "v3/sema/check_int.h"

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

// The number of an error's name: unique in the program, and never 0 (nil: no error).
uint64_t error_id(const Sym *s)
{
    return ((uint64_t)s->unit << 24 | s->id) + 1;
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
    push_local(c, n->Define.second->tok, T_ERROR, 0);
    Local *e = &c->locals.data[c->locals.len - 1];
    e->bound = 1;
    e->err_of = callee && value->kind == AST_Call ? callee : NULL;
    if (callee && value->kind == AST_Call && !fn_fails(callee))
    {
        ck_note_out(c, OUT_ERROR_SETS); // what the call can raise: a fact of the call graph
    }
    return type;
}
