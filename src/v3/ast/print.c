// print.c (v3): `--ast`, the tree as indented text. The kind's word, the children it shows and the
// flags it prints come from defs/ast.def; what is written after the word for each style is here.
#include "v3/ast/ast.h"

#include <stdio.h>
#include <string.h>

// A fixed buffer that stops taking text when full (a line of the tree is cut, never overrun).
typedef struct
{
    char *buf;
    size_t cap, len;
} Str;

static void str_put(Str *s, const char *text, size_t n)
{
    if (s->len + 1 >= s->cap)
    {
        return;
    }
    size_t room = s->cap - 1 - s->len;
    if (n > room)
    {
        n = room;
    }
    memcpy(s->buf + s->len, text, n);
    s->len += n;
    s->buf[s->len] = 0;
}

static void str_puts(Str *s, const char *text)
{
    str_put(s, text, strlen(text));
}

static const Token *tok(const Unit *u, uint32_t i)
{
    return &u->toks[i];
}

static void str_type(Str *s, const Unit *u, const Node *type)
{
    while (type)
    {
        switch (type->kind)
        {
        case AST_TypeSlice:
            str_puts(s, "[]");
            type = type->TypeSlice.elem;
            continue;
        case AST_TypeArray:
        {
            // (a `[.]T` has no length node: v2 shows the file's first token there)
            const Token *len = tok(u, type->TypeArray.length ? type->TypeArray.length->tok : 0);
            str_puts(s, "[");
            str_put(s, tok_text(u->src, len), len->len);
            str_puts(s, "]");
            type = type->TypeArray.elem;
            continue;
        }
        case AST_TypePtr:
            str_puts(s, "*");
            type = type->TypePtr.pointee;
            continue;
        case AST_TypeUnion:
            for (const Node *side = type->TypeUnion.sides; side; side = side->next)
            {
                const Token *t = tok(u, side->tok);
                str_puts(s, side == type->TypeUnion.sides ? "" : ", ");
                str_put(s, tok_text(u->src, t), t->len);
            }
            return;
        case AST_TypeStruct:
            str_puts(s, "struct {...}");
            return;
        case AST_TypeName:
        {
            const Token *first = tok(u, type->tok);
            const Token *last = tok(u, type->tok + 2u * type->aux);
            str_put(s, tok_text(u->src, first), (last->start + last->len) - first->start);
            return;
        }
        default:
            str_puts(s, "?");
            return;
        }
    }
}

static void str_params(Str *s, const Unit *u, const Node *param)
{
    str_puts(s, "(");
    for (int first = 1; param; param = param->next, first = 0)
    {
        const Token *name = tok(u, param->tok);
        if (!first)
        {
            str_puts(s, ", ");
        }
        if (param->flags & AST_F_MUT) // type first: a mutable parameter
        {
            str_type(s, u, param->Param.type);
            str_puts(s, " ");
            str_put(s, tok_text(u->src, name), name->len);
            continue;
        }
        str_put(s, tok_text(u->src, name), name->len);
        if (param->Param.type)
        {
            str_puts(s, ": ");
            str_type(s, u, param->Param.type);
        }
    }
    str_puts(s, ")");
}

// The return type of a method or function literal: its signature node's first child.
static const Node *fn_ret(const Node *fn)
{
    return fn->kid[1] ? fn->kid[1]->Sig.ret : NULL;
}

typedef struct
{
    const Unit *u;
} Print;

static unsigned print_visit(const Node *n, unsigned depth, void *ctx)
{
    const Unit *u = ((Print *)ctx)->u;
    const AstKindInfo *k = &ast_kinds[n->kind];
    const Token *t = tok(u, n->tok);
    const char *text_of_tok = tok_text(u->src, t);
    char text[256];
    Str s = {text, sizeof(text), 0};
    unsigned skip = ~k->shown & 3u;
    text[0] = 0;

    printf("%*s%s", (int)depth * 2, "", k->printed);
    switch (k->style)
    {
    case AST_STYLE_MODULE:
        printf(" %.*s", (int)u->name_len, u->name);
        break;
    case AST_STYLE_FIELD:
        str_type(&s, u, n->kid[0]);
        printf(" %.*s: %s", (int)t->len, text_of_tok, text);
        // An inline struct type keeps its members as children; plain types are fully shown.
        if (!n->kid[0] || n->kid[0]->kind != AST_TypeStruct)
        {
            skip |= S0;
        }
        break;
    case AST_STYLE_METHOD:
        str_params(&s, u, n->MethodDecl.params);
        if (fn_ret(n))
        {
            str_puts(&s, ": ");
            str_type(&s, u, fn_ret(n));
        }
        printf(" %.*s%s", (int)t->len, text_of_tok, text);
        break;
    case AST_STYLE_FN:
        str_params(&s, u, n->FnLit.params);
        if (fn_ret(n))
        {
            str_puts(&s, " ");
            str_type(&s, u, fn_ret(n));
        }
        printf(" %s", text);
        break;
    case AST_STYLE_TYPE:
        str_type(&s, u, n);
        printf(" %s", text);
        break;
    case AST_STYLE_ITEM:
        printf(" %.*s", (int)t->len, text_of_tok);
        if (n->ImportItem.alias)
        {
            const Token *alias = tok(u, n->ImportItem.alias->tok);
            printf(" as %.*s", (int)alias->len, tok_text(u->src, alias));
        }
        break;
    case AST_STYLE_TOK:
        printf(" %.*s", (int)t->len, text_of_tok);
        break;
    case AST_STYLE_DOT:
        printf(" .%.*s", (int)t->len, text_of_tok);
        break;
    default:
        break;
    }
    for (unsigned bit = 0; bit < AST_F__COUNT; bit++)
    {
        if ((n->flags >> bit & 1) && ast_flag_printed[bit])
        {
            printf("  [%s]", ast_flag_printed[bit]);
        }
    }
    putchar('\n');
    return skip;
}

void ast_print_unit(const Unit *u)
{
    Print p = {u};
    printf("== ast: %s\n", u->path);
    ast_walk(u->root, print_visit, &p);
    putchar('\n');
}
