// constant.c (v3): constants, exactly (Go's rule). An expression of literals is evaluated in 128
// bits and must fit the sized type it meets: `x: u8 = 300` and `f(256)` for a u8 parameter are
// errors, never a silent wrap.
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

// The value of an integer literal: decimal, or hexadecimal after 0x, `_` allowed between digits.
// 0 if the text is not one (a fraction); *overflow when it does not fit 64 bits.
int number_value(const char *s, uint32_t len, uint64_t *out, int *overflow)
{
    uint64_t v = 0;
    int over = 0, base = 10, any = 0;
    uint32_t i = 0;
    if (len > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        base = 16;
        i = 2;
    }
    for (; i < len; i++)
    {
        char ch = s[i];
        if (ch == '_')
        {
            continue;
        }
        int d = ch >= '0' && ch <= '9'                 ? ch - '0'
                : base == 16 && ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                : base == 16 && ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                       : -1;
        if (d < 0)
        {
            return 0;
        }
        over |= v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base;
        v = v * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    *out = v;
    *overflow = over;
    return any;
}

// The range and width of a sized integer type; 0 for any other.
int type_range(TypeId t, Exact *lo, Exact *hi, int *bits)
{
    static const struct
    {
        TypeId type;
        int bits, is_signed;
    } sizes[] = {
        {T_U8, 8, 0},   {T_U16, 16, 0}, {T_U32, 32, 0}, {T_U64, 64, 0}, {T_I8, 8, 1},
        {T_I16, 16, 1}, {T_I32, 32, 1}, {T_INT, 32, 1}, {T_I64, 64, 1},
    };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        if (sizes[i].type == t)
        {
            *bits = sizes[i].bits;
            *lo = sizes[i].is_signed ? -((Exact)1 << (*bits - 1)) : 0;
            *hi = sizes[i].is_signed ? ((Exact)1 << (*bits - 1)) - 1 : ((Exact)1 << *bits) - 1;
            return 1;
        }
    }
    return 0;
}

// Is `home`'s identifier `n` a local of the body being checked (so it is no constant)?
static int is_local(Ck *c, const Mod *home, const Node *n)
{
    if (home != c->m || !c->in_body)
    {
        return 0;
    }
    const Token *t = ck_tok(home, n->tok);
    for (uint32_t i = c->locals.len; i-- > 0;)
    {
        const Token *l = ck_tok(home, c->locals.data[i].tok);
        if (l->len == t->len &&
            memcmp(home->unit.src + l->start, home->unit.src + t->start, t->len) == 0)
        {
            return 1;
        }
    }
    return 0;
}

// An unsized module-level constant (`n := 5`, `k := n * 3`): its declaration's value node.
static const Node *unsized_const(Ck *c, Sym *s, Mod **home)
{
    if (!s || s->kind != SYM_CONST || s->owner || !s->decl || s->decl->kind != AST_Define ||
        value_type(c, s) != T_INT_LIT)
    {
        return NULL;
    }
    *home = mod_at(c->ms, s->unit);
    return s->decl->Define.value;
}

// The string literal a name of a constant is bound to (`target.arch`, `arch := "arm64"`), or a
// string literal itself: its token, in *home. NULL for anything else.
static const Token *const_text(Ck *c, Mod *home, const Node *n, Mod **at)
{
    if (n->kind == AST_StringLit)
    {
        *at = home;
        return ck_tok(home, n->tok);
    }
    if ((n->kind != AST_Ident && n->kind != AST_Selector) || is_local(c, home, n))
    {
        return NULL;
    }
    Sym *s;
    if (n->kind == AST_Ident)
    {
        const Token *t = ck_tok(home, n->tok);
        s = scope_find(home->r.scope, home->unit.src + t->start, t->len);
    }
    else if (n->Selector.target->kind == AST_Ident || n->Selector.target->kind == AST_Selector)
    {
        s = module_member(c->ms, home, n->Selector.target, n->tok);
    }
    else
    {
        return NULL;
    }
    if (!s || s->kind != SYM_CONST || s->owner || !s->decl || s->decl->kind != AST_Define ||
        !s->decl->Define.value || s->decl->Define.value->kind != AST_StringLit)
    {
        return NULL;
    }
    *at = mod_at(c->ms, s->unit);
    return ck_tok(*at, s->decl->Define.value->tok);
}

static int exact1(Ck *c, Mod *home, const Node *n, Exact *out, int depth, int top)
{
    const Token *t = ck_tok(home, n->tok);
    switch (n->kind)
    {
    case AST_Match:
    {
        // `n := if target.arch { "arm64": 63, _: 7 }`: the arm a subject the compiler knows takes (a
        // number, or a string a constant is bound to), and that arm's value when it is exact
        const Node *subject = n->Match.subject;
        if (!subject || subject->next || depth > 64)
        {
            return 0;
        }
        Exact num = 0;
        Mod *th = NULL;
        int is_num = exact1(c, home, subject, &num, depth + 1, 0);
        const Token *text = is_num ? NULL : const_text(c, home, subject, &th);
        if (!is_num && !text)
        {
            return 0;
        }
        for (const Node *arm = n->Match.arms; arm; arm = arm->next)
        {
            const Node *pn = arm->Arm.patterns;
            if (arm->kind != AST_Arm || !pn || pn->next || pn->kind != AST_Pattern)
            {
                return 0;
            }
            const Token *pt = ck_tok(home, pn->tok);
            int hit;
            if (pn->aux & PAT_ANY)
            {
                hit = 1;
            }
            else if (pn->aux & (PAT_NAME | PAT_ENDS | PAT_COND | PAT_RANGE))
            {
                return 0;
            }
            else if (text)
            {
                hit = pt->kind == TOK_STRING && pt->len == text->len &&
                      memcmp(home->unit.src + pt->start, th->unit.src + text->start, pt->len) == 0;
            }
            else
            {
                uint64_t v;
                int overflow;
                if (pt->kind != TOK_NUMBER ||
                    !number_value(home->unit.src + pt->start, pt->len, &v, &overflow) || overflow)
                {
                    return 0;
                }
                hit = num == (Exact)v;
            }
            if (hit)
            {
                return arm->Arm.result && exact1(c, home, arm->Arm.result, out, depth + 1, 0);
            }
        }
        return 0;
    }
    case AST_Ident:
    case AST_Selector:
    {
        uint64_t bound;
        if (top && n->kind == AST_Selector && (c->in_body || (c->resolving_signature && c->binding)) &&
            ck_tok_is(home, n->tok, "len") &&
            spec_bound_len(c, home, n->Selector.target, &bound))
        {
            *out = (Exact)bound; // `xs.len` of `xs: []T`: the length this one was made for
            return 1;
        }
        if (depth > 64 || is_local(c, home, n->kind == AST_Selector ? n->Selector.target : n))
        {
            return 0;
        }
        Sym *s;
        if (n->kind == AST_Ident)
        {
            s = scope_find(home->r.scope, home->unit.src + t->start, t->len);
        }
        else if (n->Selector.target->kind == AST_Ident || n->Selector.target->kind == AST_Selector)
        {
            s = module_member(c->ms, home, n->Selector.target, n->tok);
        }
        else
        {
            return 0;
        }
        Mod *h;
        const Node *init = unsized_const(c, s, &h);
        return init && exact1(c, h, init, out, depth + 1, 0);
    }
    case AST_NumberLit:
    {
        uint64_t v;
        int overflow;
        if (!number_value(home->unit.src + t->start, t->len, &v, &overflow))
        {
            return 0;
        }
        *out = overflow ? (Exact)UINT64_MAX + 1 : (Exact)v; // too large for any type
        return 1;
    }
    case AST_ParenGroup:
        return exact1(c, home, n->ParenGroup.expr, out, depth, top);
    case AST_StructLit: // `{}` given to a number: 0
    {
        const NodeInfo *i = n->aux == 3 && top ? ck_info(c, n, 0) : NULL;
        if (i && (type_is_int(i->type) || i->type == T_BOOL))
        {
            *out = 0;
            return 1;
        }
        return 0;
    }
    case AST_Call:
    {
        const NodeInfo *i = ck_info(c, n, 0);
        if (i && i->known)
        {
            *out = i->value;
            return 1;
        }
        return 0;
    }
    case AST_UnaryOp:
        if (t->kind == TOK_MINUS && exact1(c, home, n->UnaryOp.operand, out, depth, 0))
        {
            *out = -*out;
            return 1;
        }
        return 0;
    case AST_BinOp:
    {
        Exact a, b;
        // (an operation of a sized type wraps in it: not a constant here)
        if (!exact1(c, home, n->BinOp.left, &a, depth, 0) ||
            !exact1(c, home, n->BinOp.right, &b, depth, 0))
        {
            return 0;
        }
        switch (t->kind)
        {
        case TOK_PLUS:
            return !__builtin_add_overflow(a, b, out);
        case TOK_MINUS:
            return !__builtin_sub_overflow(a, b, out);
        case TOK_STAR:
            return !__builtin_mul_overflow(a, b, out);
        case TOK_SLASH:
            return b != 0 && (*out = a / b, 1);
        default:
            return 0;
        }
    }
    default:
        return 0;
    }
}

int exact_value(Ck *c, Mod *home, const Node *n, Exact *out)
{
    return exact1(c, home, n, out, 0, 1);
}

// An array's written length: an exact value, or a module's immutable constant (`[N + 1]T`). A type
// is resolved before any body is checked, so a name is looked up among the module's constants.
int length_value(Ck *c, Mod *home, const Node *n, Exact *out)
{
    if (exact_value(c, home, n, out))
    {
        return 1;
    }
    switch (n->kind)
    {
    case AST_ParenGroup:
        return length_value(c, home, n->ParenGroup.expr, out);
    case AST_Ident:
    {
        const Token *t = ck_tok(home, n->tok);
        Sym *s = scope_find(home->r.scope, home->unit.src + t->start, t->len);
        if (!s || s->kind != SYM_CONST || s->owner)
        {
            return 0;
        }
        Mod *h = mod_at(c->ms, s->unit);
        const Node *d = s->decl;
        const Node *init = d->kind == AST_Define                                 ? d->Define.value
                           : d->kind == AST_FieldDecl && !(d->flags & AST_F_MUT) ? d->FieldDecl.init
                                                                                 : NULL;
        if (!init || c->depth >= 64)
        {
            return 0;
        }
        c->depth++;
        int ok = length_value(c, h, init, out);
        c->depth--;
        return ok;
    }
    case AST_BinOp:
    {
        Exact a, b;
        if (!length_value(c, home, n->BinOp.left, &a) || !length_value(c, home, n->BinOp.right, &b))
        {
            return 0;
        }
        switch (ck_tok(home, n->tok)->kind)
        {
        case TOK_PLUS:
            return !__builtin_add_overflow(a, b, out);
        case TOK_MINUS:
            return !__builtin_sub_overflow(a, b, out);
        case TOK_STAR:
            return !__builtin_mul_overflow(a, b, out);
        case TOK_SLASH:
            return b != 0 && (*out = a / b, 1);
        default:
            return 0;
        }
    }
    default:
        return 0;
    }
}

// Does argument `n`, if its value is known now, fit `type`'s range? (No report: choosing among
// overloads, where `u8 f` and `u64 f` both take an unsized literal and its value decides.)
int in_bounds(Ck *c, const Node *n, TypeId type)
{
    Exact v, lo, hi;
    int bits;
    if (!type_range(type, &lo, &hi, &bits) || !exact_value(c, c->m, n, &v))
    {
        return 1;
    }
    return v >= lo && v <= hi;
}

static void exact_text(Exact v, char *out)
{
    char tmp[48];
    int k = 47;
    Exact m = v < 0 ? -v : v;
    tmp[k] = 0;
    do
    {
        tmp[--k] = (char)('0' + (int)(m % 10));
        m /= 10;
    } while (m);
    if (v < 0)
    {
        tmp[--k] = '-';
    }
    strcpy(out, tmp + k);
}

// Reports a constant that does not fit `type`. Returns 1 if it fits (or is no constant).
int check_bounds(Ck *c, const Node *n, TypeId type)
{
    Exact v, lo, hi;
    int bits;
    if (!n || !type_range(type, &lo, &hi, &bits) || !exact_value(c, c->m, n, &v) ||
        (v >= lo && v <= hi))
    {
        return 1;
    }
    char value[48], range[160], from[48];
    exact_text(v, value);
    exact_text(lo, from);
    char to[48];
    snprintf(to, sizeof(to), "%llu", (unsigned long long)(uint64_t)hi);
    snprintf(range, sizeof(range), "%s to %s, %d bits", from, to, bits);
    char *vs = REGION_NEW(CHECK, char, 48), *rs = REGION_NEW(CHECK, char, 160);
    strcpy(vs, value);
    strcpy(rs, range);
    ck_error(c, DIAG_CONSTANT_BOUNDS, n->tok, vs, ck_type(c, type), rs, NULL);
    return 0;
}
