// arms.c (v3): matches (docs/std.md §8). `if v { 0: a, 1..9: b, _: c }` tests one value (or,
// written without a value, the parameters of the function whose body it is) against patterns, in
// order. What is checked here is what the program would do wrongly or never: an arm that cannot
// run, arms that overlap, values no arm takes, arms that give other types; and, for a union, that
// its sides are named (unions.c). A stage on a call that can fail (`f(x).(error: 0, u64: v)`) takes
// its value or its error, each arm on one side (check_error_match).
#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

// What the arms above take, as sorted disjoint ranges of one subject's values (an integer or a
// bool, in the type's own order: signed types as signed), or the strings taken so far. It says
// whether an arm can still run, and whether every value is taken.
#define MAX_COVER 256
#define OPEN_SELF -2
#define OPEN_VAR -3
typedef struct
{
    TypeId type;
    int all; // a name took every value
    int n;
    int nstr;
    int overflow;
    int sides; // a union's side word: how many sides there are (0: not one)
    struct
    {
        Exact lo, hi;
    } r[MAX_COVER];
    uint32_t str[MAX_COVER]; // string literal tokens
} Cover;

static Exact cover_top(const Cover *cv) // the last value there is to take
{
    return cv->sides ? cv->sides - 1 : cv_max(cv->type);
}

static int cover_has(const Cover *cv, Exact lo, Exact hi) // is [lo, hi] taken already?
{
    if (cv->all)
    {
        return 1;
    }
    for (int i = 0; i < cv->n && lo <= hi; i++)
    {
        if (cv->r[i].lo <= lo && lo <= cv->r[i].hi)
        {
            lo = cv->r[i].hi + 1;
        }
    }
    return lo > hi;
}

static void cover_add(Cover *cv, Exact lo, Exact hi)
{
    if (cv->n == MAX_COVER)
    {
        cv->overflow = 1;
        return;
    }
    int at = 0;
    while (at < cv->n && cv->r[at].lo < lo)
    {
        at++;
    }
    memmove(&cv->r[at + 1], &cv->r[at], (size_t)(cv->n - at) * sizeof(cv->r[0]));
    cv->r[at].lo = lo;
    cv->r[at].hi = hi;
    cv->n++;
    int k = 0; // merge what touches
    for (int i = 1; i < cv->n; i++)
    {
        if (cv->r[i].lo <= cv->r[k].hi + 1)
        {
            cv->r[k].hi = cv->r[i].hi > cv->r[k].hi ? cv->r[i].hi : cv->r[k].hi;
        }
        else
        {
            k++;
            cv->r[k].lo = cv->r[i].lo;
            cv->r[k].hi = cv->r[i].hi;
        }
    }
    cv->n = k + 1;
}

// The first part of [lo, hi] an arm above takes, when only part of it is taken.
static int cover_overlap(const Cover *cv, Exact lo, Exact hi, Exact *olo, Exact *ohi)
{
    for (int i = 0; i < cv->n; i++)
    {
        if (cv->r[i].lo <= hi && lo <= cv->r[i].hi)
        {
            *olo = cv->r[i].lo > lo ? cv->r[i].lo : lo;
            *ohi = cv->r[i].hi < hi ? cv->r[i].hi : hi;
            return 1;
        }
    }
    return 0;
}

static void exact_text(Exact v, char *out, size_t cap)
{
    if (v < 0)
    {
        snprintf(out, cap, "%lld", (long long)v);
    }
    else
    {
        snprintf(out, cap, "%llu", (unsigned long long)v);
    }
}

// Takes one arm's pattern into the cover. 0: it adds nothing (the arms above took all of it).
// 2: part of it is taken already (arms take disjoint values: written to `overlap`).
static int cover_take(Ck *c, Cover *cv, const Node *pat, char *overlap, size_t cap)
{
    if (cv->all)
    {
        return 0;
    }
    if (pat->aux & PAT_ANY)
    {
        int full = cv->type != T_STR && cover_has(cv, cv_min(cv->type), cover_top(cv));
        cv->all = 1;
        return !full;
    }
    CkPattern pt;
    if (!arm_pattern(c, pat, cv->type, &pt))
    {
        return 1; // an error, reported
    }
    if (pt.kind == PATTERN_TEXT)
    {
        for (int i = 0; i < cv->nstr; i++)
        {
            if (same_text(c->m, cv->str[i], pt.tok))
            {
                return 0;
            }
        }
        if (cv->nstr < MAX_COVER)
        {
            cv->str[cv->nstr++] = pt.tok;
        }
        return 1;
    }
    Exact lo = cv_value(cv->type, pt.lo),
          hi = pt.kind == PATTERN_RANGE ? cv_value(cv->type, pt.hi) : lo;
    if (cover_has(cv, lo, hi))
    {
        return 0;
    }
    Exact olo, ohi;
    if (cover_overlap(cv, lo, hi, &olo, &ohi))
    {
        char a[48], b[48];
        exact_text(olo, a, sizeof(a));
        exact_text(ohi, b, sizeof(b));
        if (olo == ohi)
        {
            snprintf(overlap, cap, "%s", cv->type == T_BOOL ? (olo ? "true" : "false") : a);
        }
        else
        {
            snprintf(overlap, cap, "%s..%s", a, b);
        }
        cover_add(cv, lo, hi);
        return 2;
    }
    cover_add(cv, lo, hi);
    return 1;
}

static int cover_full(const Cover *cv)
{
    return cv->all ||
           (cv->type != T_STR && !cv->overflow && cover_has(cv, cv_min(cv->type), cover_top(cv)));
}

// "10..255, 300": the values no arm takes (the first few gaps).
static void cover_gaps(const Cover *cv, char *out, size_t cap)
{
    size_t len = 0;
    int shown = 0;
    Exact at = cv_min(cv->type), end = cover_top(cv);
    out[0] = 0;
    for (int i = 0; i <= cv->n && at <= end && len < cap; i++)
    {
        Exact stop = i < cv->n ? cv->r[i].lo - 1 : end;
        if (stop >= at)
        {
            if (shown == 3)
            {
                len += (size_t)snprintf(out + len, cap - len, ", ...");
                return;
            }
            const char *sep = shown ? ", " : "";
            char a[48], b[48];
            exact_text(at, a, sizeof(a));
            exact_text(stop, b, sizeof(b));
            if (cv->type == T_BOOL)
            {
                len += (size_t)snprintf(out + len, cap - len, "%s%s", sep, at ? "true" : "false");
            }
            else if (stop == at)
            {
                len += (size_t)snprintf(out + len, cap - len, "%s%s", sep, a);
            }
            else
            {
                len += (size_t)snprintf(out + len, cap - len, "%s%s..%s", sep, a, b);
            }
            shown++;
        }
        if (i < cv->n)
        {
            at = cv->r[i].hi + 1;
        }
    }
}

// The covers of a match's subjects (16). A match inside an arm of another has its own: the outer
// one goes on counting after it.
static Cover *covers_at(Ck *c, int depth)
{
    if (depth >= CK_COVER_LEVELS)
    {
        return REGION_NEW(CHECK, Cover, 16);
    }
    if (!c->covers[depth])
    {
        c->covers[depth] = REGION_NEW(CHECK, Cover, 16);
    }
    return c->covers[depth];
}

int is_statement(const Node *r)
{
    int k = r->kind;
    return k == AST_Block || k == AST_Return || k == AST_Assign || k == AST_FieldDecl ||
           k == AST_If || k == AST_For;
}

static int is_param_skipped(Ck *c, const Node *p)
{
    return (p->flags & AST_F_CONTEXT) || ck_tok_is(c->m, p->tok, "self");
}

// The subjects a match tests: its values, or (none written) the parameters of the function whose
// body it is, `self` and context parameters aside. Returns how many, with their types (and, for
// parameters, their nodes).
static int match_subjects(Ck *c, Node *m, TypeId *types, const Node **params, int cap)
{
    if (m->Match.subject) // the values written after `if`, one column each
    {
        int k = 0;
        for (Node *v = m->Match.subject; v && k < cap; v = v->next, k++)
        {
            types[k] = check_expr(c, v);
            types[k] = types[k] == T_INT_LIT ? T_I64 : types[k]; // an unsized value: an i64
            params[k] = NULL;
        }
        return k;
    }
    if (!c->fn || !c->in_body)
    {
        ck_error(c, DIAG_MATCH_NO_SUBJECT, m->tok, NULL, NULL, NULL, NULL);
        return 0;
    }
    int k = 0;
    for (const Node *p = fn_params(c, c->fn); p && k < cap; p = p->next)
    {
        if (is_param_skipped(c, p))
        {
            continue;
        }
        types[k] = sym_param_type(c, c->fn, p);
        params[k++] = p;
    }
    return k;
}

// A name used as a pattern: it must exist, fit the value matched, and not be that value. 1 when
// the compiler knows its value (a constant: it counts like a literal), 0 when the program does.
static int name_pattern(Ck *c, const Node *pn, TypeId type, uint32_t subject_tok)
{
    TypeId nt = check_expr(c, pn->Pattern.lo);
    if (subject_tok && same_text(c->m, pn->tok, subject_tok))
    {
        ck_error(c, DIAG_PATTERN_IS_SUBJECT, pn->tok, ck_text(c->m, pn->tok), NULL, NULL, NULL);
        return 0;
    }
    if (nt == T_NONE || nt == T_EXTERN)
    {
        return 0;
    }
    if (!fits(c, nt, type) && !(type_is_int(nt) && type_is_int(type))) // integers compare by value
    {
        ck_error(c, DIAG_PATTERN_TYPE, pn->tok, ck_text(c->m, pn->tok), ck_type(c, nt),
                 ck_type(c, type), NULL);
        return 0;
    }
    uint64_t v;
    if (!pattern_const(c, pn->Pattern.lo, type, &v))
    {
        return 0;
    }
    if (nt != type && type_is_int(nt) && type_is_int(type)) // a constant of another width
    {
        Exact val;
        if (nt != T_INT_LIT || !exact_value(c, c->m, pn->Pattern.lo, &val))
        {
            val = ty_signed(nt) ? (Exact)(int64_t)v : (Exact)v;
        }
        if (val < cv_min(type) || val > cv_max(type))
        {
            ck_error(c, DIAG_PATTERN_FIT_NAME, pn->tok, ck_text(c->m, pn->tok), ck_type(c, type),
                     NULL, NULL);
            return 0;
        }
    }
    return 1;
}

// ---- calls that can fail ----------------------------------------------------------------------

static int call_with(Ck *c, const Node *call, int (*is)(Sym *))
{
    const Node *cn = call->Call.callee;
    Sym *sym = NULL;
    TypeId type;
    if (cn->kind == AST_Selector) // `b.grow(4)`: a method of the receiver's struct
    {
        const Node *t = cn->Selector.target;
        int li = t->kind == AST_Ident ? local_find(c, t->tok) : -1;
        TypeId rt = li >= 0 ? c->locals.data[li].type : T_NONE;
        if (type_kind(&c->ts, rt) == T_PTR)
        {
            rt = type_ref(&c->ts, rt);
        }
        if (type_kind(&c->ts, rt) != T_STRUCT)
        {
            return 0;
        }
        const Token *tk = ck_tok(c->m, cn->tok);
        Sym *m = scope_find(type_symbol(&c->ts, rt)->members, c->m->unit.src + tk->start, tk->len);
        if (m)
        {
            return m->kind == SYM_METHOD && is(m);
        }
        return 0;
    }
    if (cn->kind != AST_Ident)
    {
        return 0;
    }
    NameKind k = find_name(c, cn->tok, &sym, &type);
    const NodeInfo *made = k == NAME_MISSING ? ck_info(c, cn, 0) : NULL;
    if (made && made->ref) // the callee of a stage made into a call (`xs.(find(f))`)
    {
        sym = made->ref;
        k = NAME_SYMBOL;
    }
    if (k == NAME_SYMBOL && sym->kind == SYM_IMPORT)
    {
        Sym *t = resolve_target(c, sym);
        sym = t && t->kind == SYM_METHOD ? t : sym;
    }
    for (Sym *f = (k == NAME_SYMBOL || k == NAME_MEMBER) ? sym : NULL; f; f = f->next_overload)
    {
        if (f->kind == SYM_METHOD && is(f))
        {
            return 1;
        }
    }
    return 0;
}

int call_gives_nil(Ck *c, const Node *call)
{
    return call_with(c, call, fn_nil);
}

int call_fails(Ck *c, Node *call)
{
    return call_with(c, call, fn_fails) || call_with(c, call, fn_nil);
}

// What an arm of a stage on a call that can fail tests (guards.md §5): a type as a pattern says
// which side, an error's name one error, anything else the value.
typedef enum
{
    EARM_ANY,
    EARM_ERROR,
    EARM_NAME, // an error's name (nil: no error): *id
    EARM_VALUE_TYPE,
    EARM_VALUE,
} ErrorArm;

static ErrorArm error_arm(Ck *c, const Node *pat, uint64_t *id)
{
    *id = 0;
    if (pat->aux & PAT_ANY)
    {
        return EARM_ANY;
    }
    const Node *e = pat->Pattern.lo;
    if (!(pat->aux & PAT_NAME) || !e || (e->kind != AST_Ident && e->kind != AST_Selector))
    {
        return EARM_VALUE;
    }
    if (e->kind == AST_Selector) // `panic.division`: a module's error
    {
        const NodeInfo *i = ck_info(c, e, 0);
        if (i && i->ref && i->ref->kind == SYM_CONST && value_type(c, i->ref) == T_ERROR)
        {
            *id = error_id(c, i->ref);
            return EARM_NAME;
        }
        return EARM_VALUE;
    }
    if (ck_tok_is(c->m, e->tok, "error"))
    {
        return EARM_ERROR;
    }
    if (ck_tok_is(c->m, e->tok, "nil"))
    {
        return EARM_NAME; // no error: 0
    }
    TypeId prim = prim_type(c->m, e->tok);
    if (prim != T_NONE && prim != T_VOID)
    {
        return EARM_VALUE_TYPE;
    }
    TypeId named;
    if (is_named_type(c, e, &named))
    {
        return EARM_VALUE_TYPE; // `text: ...`, as a union's arm names its side
    }
    const NodeInfo *i = ck_info(c, e, 0);
    if (i && i->ref && i->ref->kind == SYM_CONST && value_type(c, i->ref) == T_ERROR)
    {
        *id = error_id(c, i->ref);
        return EARM_NAME;
    }
    return EARM_VALUE;
}

// A match or stage that is an arm's whole result was parsed as a statement (MATCH_STATEMENT: it
// may give nothing); in a match that is a value, it is the arm's value, and so are its own arms.
static void arm_stages_are_values(Ck *c, Node *m)
{
    if (m->aux & MATCH_STATEMENT)
    {
        return;
    }
    for (Node *arm = m->Match.arms; arm; arm = arm->next)
    {
        Node *r = arm->Arm.result;
        if (r->kind == AST_Match && (r->aux & MATCH_STATEMENT))
        {
            job_writes(c, &r->aux, sizeof r->aux);
            r->aux &= (uint16_t)~MATCH_STATEMENT;
        }
    }
}

// A stage on a call that can fail: its value and its error, each arm on one side. What no arm
// takes goes on: a value passes (it must fit the arms), an error goes up (or to `n, e :=`).
TypeId check_error_match(Ck *c, Node *m)
{
    TypeId arm_want = c->arm_want;
    c->arm_want = T_NONE;
    arm_stages_are_values(c, m);
    Node *subject = m->Match.subject;
    const Node *saved = c->handled;
    c->handled = subject; // the stage takes the call's error
    TypeId vt = check_expr(c, subject);
    c->handled = saved;
    const NodeInfo *si = ck_info(c, subject, 0);
    Sym *fn = si ? si->ref : NULL;
    int errors_taken = 0, values_taken = 0, value_arms = 1;
    int gives_nil = fn && fn_nil(fn); // `find(k).(u64: ..., nil: 0)`: the other side is nil
    TypeId result = T_NONE;
    MvFork fork;
    mv_fork(c, &fork);
    for (Node *arm = m->Match.arms; arm; arm = arm->next)
    {
        Node *pat = arm->Arm.patterns;
        if (pat->next)
        {
            ck_error(c, DIAG_ERRARM_ONE_PATTERN, arm->tok, NULL, NULL, NULL, NULL);
            continue;
        }
        if (pat->aux & PAT_COND)
        {
            ck_error(c, DIAG_ERRARM_COND, pat->tok, NULL, NULL, NULL, NULL);
            continue;
        }
        Node *e = pat->Pattern.lo;
        if ((pat->aux & PAT_NAME) && e && e->kind == AST_Selector)
        {
            check_expr(c, e); // `panic.division`
        }
        if ((pat->aux & PAT_NAME) && e && e->kind == AST_Ident)
        {
            TypeId named;
            int type_name = prim_type(c->m, e->tok) == T_NONE && is_named_type(c, e, &named);
            if (union_type(c, vt) && (prim_type(c->m, e->tok) != T_NONE || type_name))
            {
                ck_error(c, DIAG_ERRARM_UNION_VALUE, pat->tok, ck_type(c, vt), NULL, NULL, NULL);
                mv_join(c, &fork, 0);
                return T_NONE;
            }
            if (!type_name && !ck_tok_is(c->m, e->tok, "error") &&
                !ck_tok_is(c->m, e->tok, "nil") && prim_type(c->m, e->tok) == T_NONE)
            {
                check_expr(c, e); // a name: it must exist (an error, or a value)
            }
        }
        uint64_t eid;
        ErrorArm cls = error_arm(c, pat, &eid);
        CkPattern pt;
        if (gives_nil && (cls == EARM_ERROR || (cls == EARM_NAME && eid)))
        {
            ck_error(c, DIAG_ERRARM_NIL_ONLY, pat->tok, ck_text_n(fn->name, fn->len), NULL, NULL,
                     NULL);
            continue;
        }
        if (gives_nil && cls == EARM_NAME)
        {
            errors_taken = 1; // `nil:`
        }
        else if (cls == EARM_ANY)
        {
            errors_taken = values_taken = 1;
        }
        else if (cls == EARM_ERROR)
        {
            errors_taken = 1;
        }
        else if (cls == EARM_VALUE_TYPE)
        {
            TypeId named = prim_type(c->m, e->tok);
            if (named == T_NONE)
            {
                is_named_type(c, e, &named);
            }
            if (named != vt)
            {
                ck_error(c, DIAG_ERRARM_NOT_VALUE_TYPE, pat->tok, ck_text(c->m, e->tok),
                         ck_type(c, vt), NULL, NULL);
            }
            values_taken = 1;
        }
        else if (cls == EARM_VALUE && !arm_pattern(c, pat, vt, &pt) &&
                 !((pat->aux & PAT_NAME) && !pattern_const(c, e, vt, &eid)))
        {
            ck_error(c, DIAG_ERRARM_NOT_FIT, pat->tok, ck_type(c, vt), NULL, NULL, NULL);
        }
        Node *r = arm->Arm.result;
        c->expect = arm_want;
        TypeId t = check_expr(c, r);
        mv_arm(c, &fork, r);
        if (type_kind(&c->ts, t) == T_FUNC && r->kind == AST_Ident) // `u64: double`
        {
            Sym *f = type_symbol(&c->ts, t);
            const Node *p = f ? fn_params(c, f) : NULL;
            if (!p || p->next ||
                !fits(c, vt, sym_param_type(c, f, p)))
            {
                ck_error(c, DIAG_ERRARM_FN_PARAM, r->tok, ck_type(c, vt), NULL, NULL, NULL);
            }
            fx_edge(c, f, EE_CALLS | EE_PANICS);
            pw_pass_expr(c, subject, f, pw_bit(0), r->tok); // given the call's value
            t = fn_ret_type(c, f);
        }
        if (is_statement(r) || t == T_VOID)
        {
            value_arms = 0;
            continue;
        }
        if (result == T_NONE || result == T_INT_LIT)
        {
            result = t == T_NONE ? result : t;
        }
        else if (!fits(c, t, result) && t != T_NONE)
        {
            ck_error(c, DIAG_ERRARM_RESULT, arm->tok, ck_type(c, t), ck_type(c, result), NULL,
                     NULL);
        }
    }
    mv_join(c, &fork, 0);
    ck_info(c, m, 1)->ref = fn; // `n, e := f().(...)`: the call whose error the stage takes
    if (gives_nil && !errors_taken && c->handled != m)
    {
        ck_error(c, DIAG_ERRARM_NIL_UNTAKEN, m->tok, ck_text_n(fn->name, fn->len), NULL, NULL,
                 NULL);
    }
    else if (!gives_nil && !errors_taken && c->handled != m && fn)
    {
        error_goes_up(c, m->tok, fn);
        fx_edge(c, fn, EE_ERRORS);
    }
    if (!value_arms || (m->aux & MATCH_STATEMENT))
    {
        return T_VOID;
    }
    if (result == T_INT_LIT && (!values_taken || type_is_int(vt)))
    {
        result = vt; // (`_: 5` on a text: a number, of the type wanted here)
    }
    if (!values_taken)
    {
        if (!fits(c, vt, result))
        {
            ck_error(c, DIAG_ERRARM_PASS, m->tok, ck_type(c, vt), ck_type(c, result), NULL, NULL);
        }
    }
    return result;
}

// ---- the match ----------------------------------------------------------------------------------

// `u64: double` on a union: the arm's function is given the side's value. Checked as the call it
// is.
static TypeId check_side_call(Ck *c, Node *r, TypeId side_ty)
{
    Node *given = new_Side(r->tok);
    ck_info(c, given, 1)->type = side_ty;
    Node *call = new_Call(r->tok, r, given);
    TypeId t = check_expr(c, call);
    ck_info(c, r, 1)->type = t;
    return t;
}

static int names_method(Ck *c, const Node *r)
{
    Sym *sym;
    TypeId type;
    if (r->kind != AST_Ident)
    {
        return 0;
    }
    NameKind k = find_name(c, r->tok, &sym, &type);
    if (k == NAME_SYMBOL && sym->kind == SYM_IMPORT)
    {
        Sym *t = resolve_target(c, sym);
        sym = t ? t : sym;
    }
    return (k == NAME_SYMBOL || k == NAME_MEMBER) && sym->kind == SYM_METHOD;
}

// Does n assign to the local named at tok (a statement it holds, not the names it reads)?
static int assigns_to(const Node *n, const Mod *m, uint32_t tok)
{
    if (!n)
    {
        return 0;
    }
    switch (n->kind)
    {
    case AST_For:
        return assigns_to(n->For.body, m, tok);
    case AST_Assign:
        if (n->Assign.target->kind == AST_Ident && same_text(m, n->Assign.target->tok, tok))
        {
            return 1;
        }
        return assigns_to(n->Assign.target, m, tok) || assigns_to(n->Assign.value, m, tok);
    case AST_Block:
        for (const Node *s = n->Block.stmts; s; s = s->next)
        {
            if (assigns_to(s, m, tok))
            {
                return 1;
            }
        }
        return 0;
    case AST_Call:
        for (const Node *s = n->Call.args; s; s = s->next)
        {
            if (assigns_to(s, m, tok))
            {
                return 1;
            }
        }
        return 0;
    case AST_Match:
        for (const Node *v = n->Match.subject; v; v = v->next)
        {
            if (assigns_to(v, m, tok))
            {
                return 1;
            }
        }
        for (const Node *a = n->Match.arms; a; a = a->next)
        {
            if (assigns_to(a->Arm.result, m, tok))
            {
                return 1;
            }
        }
        return 0;
    case AST_If:
        return assigns_to(n->If.cond, m, tok) || assigns_to(n->If.branches->Branch.then, m, tok) ||
               assigns_to(n->If.branches->Branch.other, m, tok);
    case AST_BinOp:
        return assigns_to(n->BinOp.left, m, tok) || assigns_to(n->BinOp.right, m, tok);
    case AST_Index:
        return assigns_to(n->Index.target, m, tok) || assigns_to(n->Index.index, m, tok);
    case AST_UnaryOp:
        return assigns_to(n->UnaryOp.operand, m, tok);
    case AST_Return:
        return assigns_to(n->Return.value, m, tok);
    case AST_Define:
        return assigns_to(n->Define.value, m, tok);
    case AST_Selector:
        return assigns_to(n->Selector.target, m, tok);
    case AST_ParenGroup:
        return assigns_to(n->ParenGroup.expr, m, tok);
    case AST_FieldDecl:
        return assigns_to(n->FieldDecl.init, m, tok);
    default:
        return 0;
    }
}

TypeId check_match(Ck *c, Node *m)
{
    TypeId arm_want = c->arm_want;
    c->arm_want = T_NONE;
    arm_stages_are_values(c, m);
    TypeId types[16];
    const Node *params[16];
    int ns = match_subjects(c, m, types, params, 16);
    int open_local;
    Sym *open_var = NULL;
    Sym *opened = open_union(c, m, ns, types, &open_local, &open_var);
    int on_params = m->Match.subject == NULL;
    if (!ns)
    {
        MvFork fork;
        mv_fork(c, &fork);
        for (Node *arm = m->Match.arms; arm; arm = arm->next)
        {
            check_expr(c, arm->Arm.result);
            mv_arm(c, &fork, arm->Arm.result);
        }
        mv_join(c, &fork, 0);
        return T_NONE;
    }
    // One cover per subject; an arm adds to the subject it tests when the others are names
    // (one column decides). With several literal columns only the last arm is followed.
    Cover *covers = covers_at(c, c->match_depth);
    for (int s = 0; s < ns; s++)
    {
        // the counts only: lo, hi and str are read below n and nstr (a whole Cover is 9 KB)
        Cover *cv = &covers[s];
        cv->type = types[s];
        cv->all = cv->n = cv->nstr = cv->overflow = 0;
        cv->sides = opened ? union_sides(c, opened) : 0;
    }
    // The name each subject is (a name matched, or a parameter): a pattern may not be it.
    uint32_t subj_tok[16];
    for (int k = 0; k < ns; k++)
    {
        const Node *value = m->Match.subject;
        for (int j = 0; value && j < k; j++)
        {
            value = value->next;
        }
        subj_tok[k] = on_params ? (params[k] && c->fn->unit == c->m->id ? params[k]->tok : 0)
                      : value && value->kind == AST_Ident ? value->tok
                                                          : 0;
    }
    // The local each subject is (a name matched, or a parameter): its range fact in an arm.
    int subj_local[16];
    for (int k = 0; k < ns; k++)
    {
        subj_local[k] = subj_tok[k] ? local_find(c, subj_tok[k]) : -1;
    }
    TypeId result = T_NONE;
    int value_arms = 1, all_names_last = 0;
    uint32_t takes_all =
        0; // the arm with `_` in each place (or `else:`): an arm after it never runs
    const Node *takes_all_arm = NULL;
    Node *last_arm = NULL;
    MvFork fork;
    mv_fork(c, &fork);
    for (Node *arm = m->Match.arms; arm; arm = arm->next)
    {
        last_arm = arm;
        uint32_t saved = c->locals.len, saved_base = c->block_base;
        c->block_base = c->locals.len;
        int np = 0, literal_col = -1, literals = 0, runtime = 0;
        const Node *first = arm->Arm.patterns;
        int lone_any = !arm->aux && (first->aux & PAT_ANY) && !first->next;
        for (Node *pat = arm->Arm.patterns; pat; pat = pat->next, np++)
        {
            if (np >= ns || (pat->aux & PAT_ANY))
            {
                continue;
            }
            if (pat->aux & PAT_COND)
            {
                TypeId ct = check_expr(c, pat->Pattern.lo);
                if (ct != T_BOOL && ct != T_NONE)
                {
                    ck_error(c, DIAG_ARM_COND_NOT_BOOL, pat->tok, ck_type(c, ct), NULL, NULL, NULL);
                }
                runtime++; // tested when the program runs: it takes no values the compiler counts
                continue;
            }
            const NodeInfo *pi = ck_info(c, pat, 0);
            if (pi && pi->side)
            {
                // a union's side: a value of the side word
            }
            else if (pat->aux & PAT_NAME)
            {
                if (!name_pattern(c, pat, types[np], subj_tok[np]))
                {
                    runtime++; // compared when the program runs: nothing the compiler can count
                    continue;
                }
            }
            else if (pat->aux & PAT_ENDS)
            {
                for (Node *e = pat->Pattern.lo; e;
                     e = e == pat->Pattern.lo ? pat->Pattern.hi : NULL)
                {
                    check_expr(c, e);
                }
                CkPattern pt;
                if (!ends_pattern(c, pat, types[np], &pt, 1))
                {
                    literals = 2; // reported: no cover from this arm
                }
            }
            else
            {
                CkPattern pt;
                arm_pattern_loud(c, pat, types[np], &pt);
            }
            literals++;
            literal_col = np;
        }
        if (lone_any)
        {
            np = ns; // `_` alone: every value of every parameter
        }
        else if (ns > 1 && !arm->aux)
        {
            char *n = REGION_NEW(CHECK, char, 12);
            snprintf(n, 12, "%d", ns);
            ck_error(c, DIAG_ARM_MANY_VALUES, arm->tok, n, NULL, NULL, NULL);
            np = ns;
            literals = 2; // reported: no cover
        }
        if (np != ns)
        {
            char *a = REGION_NEW(CHECK, char, 12), *b = REGION_NEW(CHECK, char, 12);
            char *tail = REGION_NEW(CHECK, char, 64);
            snprintf(a, 12, "%d", np);
            snprintf(b, 12, "%d", ns);
            snprintf(tail, 64, "%s (%s)", ns == 1 ? "" : "s",
                     on_params ? "one per parameter" : "one per value after `if`");
            ck_error(c, DIAG_ARM_PATTERN_COUNT, arm->tok, a, np == 1 ? "" : "s", b, tail);
        }
        else if (all_names_last)
        {
            const Token *all = ck_tok(c->m, takes_all);
            char *line = REGION_NEW(CHECK, char, 12);
            uint32_t ln, col;
            diag_position(c->m->file, all->start, &ln, &col);
            reads_own_place();
            snprintf(line, 12, "%u", ln);
            ck_error(c, DIAG_ARM_NEVER_RUNS_ALL, arm->tok, line,
                     all->kind == TOK_ELSE ? "`else:`" : "`_` in each place", NULL, NULL);
        }
        else if (runtime)
        {
            // A value known only at run time: the arm is tested in its place, first wins, and the
            // compiler counts nothing from it (neither coverage nor overlap).
        }
        else if (literals <= 1)
        {
            int col = literals ? literal_col : 0;
            const Node *pat = arm->Arm.patterns;
            for (int k = 0; k < col; k++)
            {
                pat = pat->next;
            }
            if (literals == 0)
            {
                all_names_last = 1;
                takes_all = arm->tok;
                takes_all_arm = arm;
                int full = ns == 1 && cover_full(&covers[0]);
                if (full)
                {
                    ck_error(c, DIAG_ARM_NEVER_RUNS_FULL, arm->tok, NULL, NULL, NULL, NULL);
                }
            }
            else
            {
                char overlap[100];
                int took = cover_take(c, &covers[col], pat, overlap, sizeof(overlap));
                if (!took)
                {
                    ck_error(c, DIAG_ARM_NEVER_RUNS_TAKEN, arm->tok, NULL, NULL, NULL, NULL);
                }
                else if (took == 2)
                {
                    ck_error(c, DIAG_ARM_OVERLAP, arm->tok,
                             ck_text_n(overlap, (uint32_t)strlen(overlap)), NULL, NULL, NULL);
                }
            }
        }
        (void)takes_all_arm;
        Node *r = arm->Arm.result;
        // Inside the arm, the value keeps its name and is known to be in the arm's values: when
        // those exclude 0 and the arm does not assign to it, a division by it needs no guard, and
        // an index below hi + 1 needs no bounds check.
        int fact = -1, fact_below = -1;
        if (literals == 1 && literal_col >= 0 && subj_local[literal_col] >= 0 && !runtime &&
            np == ns)
        {
            const Node *pat = arm->Arm.patterns;
            for (int k = 0; k < literal_col; k++)
            {
                pat = pat->next;
            }
            CkPattern pt;
            const Local *lc = &c->locals.data[subj_local[literal_col]];
            if (!(pat->aux & (PAT_ANY | PAT_COND)) &&
                arm_pattern(c, pat, types[literal_col], &pt) && pt.kind != PATTERN_TEXT &&
                types[literal_col] != T_BOOL)
            {
                Exact lo = cv_value(types[literal_col], pt.lo),
                      hi = pt.kind == PATTERN_RANGE ? cv_value(types[literal_col], pt.hi) : lo;
                int unchanged = !assigns_to(r, c->m, lc->tok);
                if ((lo > 0 || hi < 0) && !lc->nonzero && unchanged)
                {
                    fact = subj_local[literal_col];
                    c->locals.data[fact].nonzero = 1;
                }
                if (lo >= 0 && !lc->below && unchanged)
                {
                    fact_below = subj_local[literal_col];
                    c->locals.data[fact_below].below = (uint64_t)hi + 1;
                }
            }
        }
        TypeId t;
        if (on_params && !is_statement(r) && c->ret != T_VOID)
        {
            check_return(c, arm, r);
            t = c->ret;
        }
        else
        {
            const NodeInfo *pi = opened && np == 1 ? ck_info(c, arm->Arm.patterns, 0) : NULL;
            int side = pi && pi->side && open_local != -1 ? pi->side : 0;
            int self_side = c->self_side, var_side = c->var_side;
            Sym *var = c->open_var;
            if (side && open_local == OPEN_SELF)
            {
                c->self_side = side;
            }
            else if (side && open_local == OPEN_VAR)
            {
                c->open_var = open_var;
                c->var_side = side;
            }
            else if (side)
            {
                c->locals.data[open_local].side = (uint8_t)side;
            }
            c->expect = arm_want;
            if (pi && pi->side && names_method(c, r) && pi->side - 1 != union_nil(opened))
            {
                t = check_side_call(c, r, side_type(c, opened, pi->side - 1));
            }
            else
            {
                t = check_expr(c, r);
            }
            c->self_side = self_side;
            c->open_var = var;
            c->var_side = var_side;
            if (side && open_local >= 0)
            {
                c->locals.data[open_local].side = 0;
            }
            if (is_statement(r) || t == T_VOID)
            {
                value_arms = 0;
            }
        }
        mv_arm(c, &fork, on_params ? NULL : r);
        if (value_arms && !on_params)
        {
            if (result == T_NONE || result == T_INT_LIT)
            {
                if (result == T_INT_LIT && !fits(c, T_INT_LIT, t) && t != T_NONE)
                {
                    ck_error(c, DIAG_ARM_RESULT_NUMBER, arm->tok, ck_type(c, t), NULL, NULL, NULL);
                }
                result = t == T_NONE ? result : t;
            }
            else if (!fits(c, t, result) && t != T_NONE)
            {
                ck_error(c, DIAG_ARM_RESULT_TYPE, arm->tok, ck_type(c, t), ck_type(c, result), NULL,
                         NULL);
            }
        }
        if (fact >= 0)
        {
            c->locals.data[fact].nonzero = 0;
        }
        if (fact_below >= 0)
        {
            c->locals.data[fact_below].below = 0;
        }
        c->locals.len = saved;
        c->block_base = saved_base;
    }
    // Every value must be taken: `_` last, or literals that cover the whole type.
    int full = all_names_last;
    for (int s = 0; s < ns && !full; s++)
    {
        full = ns == 1 && cover_full(&covers[s]);
    }
    // A statement may leave values untaken (it does nothing for them): a warning. A value, or a
    // body that returns one, takes them all.
    int warning = !opened && ((m->aux & MATCH_STATEMENT) || (on_params && c->ret == T_VOID));
    Sym *err_callee = NULL; // `if e { ... }` with `n, e := f()`: checked against f's set (3e)
    if (!full && ns == 1 && types[0] == T_ERROR && m->Match.subject &&
        m->Match.subject->kind == AST_Ident && !(m->aux & MATCH_PARTIAL))
    {
        int at = local_find(c, m->Match.subject->tok);
        if (at >= 0)
        {
            err_callee = c->locals.data[at].err_of;
        }
    }
    if (err_callee)
    {
        // checked against f's set once every body is checked (fx_finish)
        uint64_t taken[32];
        uint32_t ntaken = 0;
        for (const Node *arm = m->Match.arms; arm && ntaken < 32; arm = arm->next)
        {
            uint64_t id;
            if (error_arm(c, arm->Arm.patterns, &id) == EARM_NAME)
            {
                taken[ntaken++] = id;
            }
        }
        fx_match(c, m->tok, err_callee, !(m->aux & MATCH_STATEMENT) && value_arms, taken, ntaken);
    }
    else if (!full &&
             opened) // every side, also in a statement or a stage: a side left out is not seen
    {
        char *gaps = REGION_NEW(CHECK, char, 256);
        gaps[0] = 0;
        char one[64];
        size_t len = 0;
        for (int k = 0, n = union_sides(c, opened); k < n && len < 256; k++)
        {
            if (!cover_has(&covers[0], k, k))
            {
                side_text(c, opened, k, one, sizeof(one));
                len += (size_t)snprintf(gaps + len, 256 - len, "%s%s", len ? ", " : "", one);
            }
        }
        ck_error(c, DIAG_MATCH_SIDES_UNTAKEN, m->tok, ck_text_n(opened->name, opened->len), gaps,
                 NULL, NULL);
    }
    else if (!full && (m->aux & MATCH_PARTIAL)) // a pipe stage: what no arm takes goes on
    {
        if (value_arms && result != T_NONE && !(m->aux & MATCH_STATEMENT))
        {
            if (ns != 1 || !(fits(c, types[0], result) ||
                             (types[0] == T_INT_LIT && fits(c, T_INT_LIT, result))))
            {
                ck_error(c, DIAG_MATCH_STAGE_PASS, m->tok, ck_type(c, types[0]), ck_type(c, result),
                         NULL, NULL);
            }
        }
    }
    else if (!full)
    {
        char *gaps = REGION_NEW(CHECK, char, 160);
        gaps[0] = 0;
        if (ns == 1 && types[0] != T_STR && (type_is_int(types[0]) | (types[0] == T_BOOL)))
        {
            cover_gaps(&covers[0], gaps, 160);
        }
        if (gaps[0])
        {
            ck_error(c, warning ? DIAG_MATCH_UNTAKEN_GAPS_WARNING : DIAG_MATCH_UNTAKEN_GAPS, m->tok,
                     gaps, NULL, NULL, NULL);
        }
        else
        {
            ck_error(c, warning ? DIAG_MATCH_UNTAKEN_WARNING : DIAG_MATCH_UNTAKEN, m->tok, NULL,
                     NULL, NULL, NULL);
        }
    }
    (void)last_arm;
    mv_join(c, &fork, 0);
    if (on_params)
    {
        return T_VOID;
    }
    return value_arms ? (result == T_NONE ? T_NONE : result) : T_VOID;
}

// ---- stages that are calls
// ------------------------------------------------------------------------

Node *copy_node(const Node *n)
{
    const AstKindInfo *k = &ast_kinds[n->kind];
    Node *x = node_make((AstKind)n->kind, n->tok, k->nkids > 0 ? n->kid[0] : NULL,
                        k->nkids > 1 ? n->kid[1] : NULL);
    x->flags = n->flags;
    x->aux = n->aux;
    return x;
}

// Does a value of this type reach std's functions of arrays and bytes by `xs.(f ...)`?
static int array_like(Ck *c, TypeId t)
{
    const Types *ts = &c->ts;
    return t == T_STR || type_kind(ts, t) == T_ARRAY || type_is_slice(ts, t) ||
           (type_kind(ts, t) == T_PTR && type_kind(ts, type_ref(ts, t)) == T_ARRAY);
}

// The function `tok` names in std's array.modal (an array's) or bytes.modal (a string's), loaded when
// first asked for: a value of type t reaches it by a stage, `xs.(each(f))`. NULL if there is none.
static Sym *std_function_in(Ck *c, const char *file, uint32_t tok)
{
    ck_alone(c);
    Mod *m = module_std_file(c->ms, file);
    const Token *name = ck_tok(c->m, tok);
    Sym *s = m ? scope_find(m->r.scope, c->m->unit.src + name->start, name->len) : NULL;
    return s && s->kind == SYM_METHOD ? s : NULL;
}

Sym *std_stage_function(Ck *c, TypeId t, uint32_t tok)
{
    if (t == T_STR)
    {
        return std_function_in(c, "bytes", tok);
    }
    return array_like(c, t) ? std_function_in(c, "array", tok) : NULL;
}

// Does std's array.modal or bytes.modal have a function by this name?
static int std_array_name(Ck *c, uint32_t tok)
{
    return std_function_in(c, "array", tok) || std_function_in(c, "bytes", tok);
}

// `xs.(each(f))`: a stage that is a call, its function no free one but an array's method, is that
// method on the stage's value, `each(xs, f)` (3d). The call is made beside the tree (the match's
// NodeInfo holds it, `made`) with the value first and the arguments written after it, and its
// callee is a name of that call alone, with the function as its ref. Not checked here. NULL when
// the stage is not one.
static Node *stage_method_made(Ck *c, Node *m)
{
    Node *arm = m->Match.arms;
    if (m->aux || !m->Match.subject || m->Match.subject->next || !arm || arm->next)
    {
        return NULL;
    }
    Node *call = arm->Arm.result;
    if (arm->Arm.patterns->aux != PAT_ANY || arm->Arm.patterns->next || call->kind != AST_Call ||
        call->Call.callee->kind != AST_Ident || call->tok != m->tok)
    {
        return NULL;
    }
    Sym *sym;
    TypeId ft;
    if (find_name(c, call->Call.callee->tok, &sym, &ft) != NAME_MISSING)
    {
        return NULL;
    }
    Node *value = m->Match.subject; // (its type tells which file: array.modal's or bytes.modal's)
    TypeId vt = check_expr(c, value);
    Sym *fn = array_like(c, vt) ? std_stage_function(c, vt, call->Call.callee->tok)
                                : typefn_function(c, vt, call->Call.callee->tok);
    if (!fn) // (a type a type function made: `xs.(pop)` is pop of the file that declares it)
    {
        return NULL;
    }
    Node *first = copy_node(value);
    first->next = call->Call.args; // (the arguments written are shared, not changed)
    Node *callee = node_make(AST_Ident, call->Call.callee->tok, NULL, NULL);
    Node *made = new_Call(call->tok, callee, first);
    ck_info(c, callee, 1)->ref = fn;
    ck_info(c, m, 1)->made = made;
    return made;
}

static int stage_method(Ck *c, Node *m, TypeId *type)
{
    Node *made = stage_method_made(c, m);
    if (!made)
    {
        return 0;
    }
    Sym *fn = ck_info(c, made->Call.callee, 0)->ref;
    *type = call_function(c, made, made->Call.callee->tok, fn);
    return 1;
}

// The stage as the call it is, `push(xs, v)`, made beside the tree (the AST stays as parsed): the
// match's NodeInfo holds it (`made`), and the lowering reads it there. `tf`: the function of the
// file of a type function, which the name written does not reach from this file. Same returns as
// stage_call_arm.
static Node *stage_call_build(Ck *c, Node *m, Sym *tf)
{
    Node *arm = m->Match.arms;
    Node *pn = arm->Arm.patterns;
    Node *first = copy_node(m->Match.subject), *second = copy_node(arm->Arm.result);
    first->next = second;
    second->next = NULL;
    Node *callee = tf ? node_make(AST_Ident, pn->Pattern.lo->tok, NULL, NULL) : pn->Pattern.lo;
    Node *call = new_Call(pn->Pattern.lo->tok, callee, first);
    call->flags |= AST_F_STAGED;
    if (tf)
    {
        ck_info(c, callee, 1)->ref = tf;
    }
    return call;
}

static int stage_call(Ck *c, Node *m, Sym *tf, TypeId *type, Node **rest)
{
    Node *arm = m->Match.arms;
    Node *pn = arm->Arm.patterns;
    Node *call = stage_call_build(c, m, tf);
    if (arm->next) // `xs.(find: f).(nil: 0)`: the arms after it take its value and its nil, so
    {              // the call is checked as their subject
        *type = T_NONE;
    }
    else if (tf)
    {
        *type = call_function(c, call, pn->Pattern.lo->tok, tf);
    }
    else
    {
        *type = check_expr(c, call);
    }
    NodeInfo *info = ck_info(c, m, 1);
    if (arm->next)
    {
        Node *rest_match = new_Match(m->tok, call, arm->next);
        rest_match->aux = m->aux;
        *rest = rest_match;
        info->made = rest_match;
        return 2;
    }
    info->made = call;
    return 1;
}

// `xs.(find: f)` where `find` is no name in scope but a function of std's array.modal or
// bytes.modal for the value's type: that function, or NULL. A single arm, as the chain's inner stage.
static Sym *stage_arm_std(Ck *c, Node *m)
{
    Node *arm = m->Match.arms;
    if (!(m->aux & MATCH_STAGE) || !m->Match.subject || m->Match.subject->next || !arm ||
        arm->next || !arm->Arm.patterns || arm->Arm.patterns->next || !arm->Arm.result)
    {
        return NULL;
    }
    Node *pn = arm->Arm.patterns;
    Sym *sym;
    TypeId ft;
    if (pn->aux != PAT_NAME || !pn->Pattern.lo || pn->Pattern.lo->kind != AST_Ident ||
        find_name(c, pn->Pattern.lo->tok, &sym, &ft) != NAME_MISSING ||
        ck_tok_is(c->m, pn->Pattern.lo->tok, "error") ||
        ck_tok_is(c->m, pn->Pattern.lo->tok, "nil") || !std_array_name(c, pn->Pattern.lo->tok))
    {
        return NULL;
    }
    TypeId vt = check_expr(c, m->Match.subject);
    return array_like(c, vt) ? std_stage_function(c, vt, pn->Pattern.lo->tok) : NULL;
}

// `xs.(push: v)`: a stage of one arm whose pattern names a function, not a value, is that function
// given the stage's value and then the arm's, `push(xs, v)`. A name of a value stays a pattern:
// `n.(limit: 0)` takes n when it equals limit. Returns 1 when it is a call (*type), 2 when it is
// one and more arms follow: the match of the other arms on the call's value is in *rest.
static int stage_call_arm(Ck *c, Node *m, TypeId *type, Node **rest)
{
    Node *arm = m->Match.arms;
    if (!(m->aux & MATCH_STAGE) || !m->Match.subject || m->Match.subject->next || !arm ||
        !arm->Arm.patterns || arm->Arm.patterns->next || !arm->Arm.result)
    {
        return 0;
    }
    Node *pn = arm->Arm.patterns;
    if (pn->aux != PAT_NAME || !pn->Pattern.lo || pn->Pattern.lo->kind != AST_Ident)
    {
        return 0;
    }
    Sym *sym;
    TypeId ft;
    NameKind k = find_name(c, pn->Pattern.lo->tok, &sym, &ft);
    if (k == NAME_SYMBOL && sym->kind == SYM_IMPORT)
    {
        Sym *t = resolve_target(c, sym);
        sym = t ? t : sym;
    }
    int function = (k == NAME_SYMBOL || k == NAME_MEMBER) && sym->kind == SYM_METHOD;
    Node *value = m->Match.subject;
    if (!function)
    {
        if (k != NAME_MISSING || ck_tok_is(c->m, pn->Pattern.lo->tok, "error") ||
            ck_tok_is(c->m, pn->Pattern.lo->tok, "nil"))
        {
            return 0;
        }
        // a std function by its name alone: the value is not checked here, since an arm after it
        // may be what takes its error (`parse(s).(error: 5)`)
        int std_fn = std_array_name(c, pn->Pattern.lo->tok);
        if (!std_fn && value->kind != AST_Ident && value->kind != AST_Selector)
        {
            return 0;
        }
        TypeId vt = check_expr(c, value);
        Sym *tf = std_fn ? NULL : typefn_function(c, vt, pn->Pattern.lo->tok);
        if (tf) // `xs.(push: v)` of a pair(u8): push(&xs, v) of the type function's file
        {
            return stage_call(c, m, tf, type, rest);
        }
        if (!std_fn &&
            vt != T_EXTERN) // (a value of a type made by a type function: `xs.(push: v)`)
        {
            return 0;
        }
        Sym *sf = std_fn && array_like(c, vt) ? std_stage_function(c, vt, pn->Pattern.lo->tok)
                                              : NULL;
        if (sf) // `xs.(find: f)`: array.modal's or bytes.modal's function, given the value then f
        {
            return stage_call(c, m, sf, type, rest);
        }
        ck_note_out(c, std_fn ? OUT_ARRAY_METHODS : OUT_TYPEFNS);
        check_expr(c, arm->Arm.result);
        *type = T_EXTERN;
        return 1;
    }
    return stage_call(c, m, NULL, type, rest);
}

// A match, a stage, or what a stage is: a call.
TypeId check_arms(Ck *c, Node *n, TypeId want)
{
    TypeId type;
    if (stage_method(c, n, &type))
    {
        return type;
    }
    Node *inner = NULL;
    if ((n->aux & MATCH_STAGE) && n->Match.subject && !n->Match.subject->next &&
        n->Match.subject->kind == AST_Match)
    {
        Node *sub = n->Match.subject;
        inner = stage_method_made(c, sub);
        Sym *sf = inner ? NULL : stage_arm_std(c, sub);
        if (sf)
        {
            inner = stage_call_build(c, sub, sf);
            ck_info(c, sub, 1)->made = inner;
        }
    }
    if (inner) // `xs.(find(f)).(nil: 0)`: the arms take the call's value, and its nil
    {
        Node *outer = new_Match(n->tok, inner, n->Match.arms);
        outer->aux = n->aux;
        ck_info(c, n, 1)->made = outer;
        return check_expr(c, outer);
    }
    Node *rest = NULL;
    int made = stage_call_arm(c, n, &type, &rest);
    if (made == 1)
    {
        return type;
    }
    if (made == 2)
    {
        return check_expr(c, rest); // `xs.(find: f).(nil: 0)`: the other arms take the call's value
    }
    c->arm_want = union_type(c, want) ? want : T_NONE; // `valor v = if k { 0: 5, _: nil }`
    uint32_t saved_locals = c->locals.len;
    c->match_depth++;
    Node *subject = n->Match.subject;
    type = (n->aux & MATCH_STAGE) && subject && !subject->next && subject->kind == AST_Call &&
                   call_fails(c, subject)
               ? check_error_match(c, n)
               : check_match(c, n);
    c->match_depth--;
    c->locals.len = saved_locals;
    return type;
}
