// parser.c (v3): the parser's state, errors, recovery and lists, and the program loop.
#include "v3/syntax/parser.h"
#include "v3/base/region.h"

#include <string.h>

const char *parse_src;

int token_is(const Token *t, const char *word)
{
    size_t n = strlen(word);
    return t->kind == TOK_IDENTIFIER && t->len == n && memcmp(text_of(t), word, n) == 0;
}

const char *tok_str(const Token *t)
{
    char *s = REGION_NEW(&regions[REGION_PARSE], char, (size_t)t->len + 1);
    memcpy(s, text_of(t), t->len);
    s[t->len] = 0;
    return s;
}

void parser_advance(Parser *p)
{
    p->previous = p->current;
    if (p->current->kind != TOK_EOF)
    {
        p->current++;
    }
}

int parser_match(Parser *p, TokenKind kind)
{
    if (p->current->kind == kind)
    {
        parser_advance(p);
        return 1;
    }
    return 0;
}

int parser_consume(Parser *p, TokenKind kind, DiagCode code)
{
    if (p->current->kind == kind)
    {
        parser_advance(p);
        return 1;
    }
    parser_error(p, p->current, code, 0, 0);
    return 0;
}

void parser_error(Parser *p, const Token *tok, DiagCode code, const char *a0, const char *a1)
{
    if (p->panic)
    {
        return; // no cascades: one report until the parser has resynchronised
    }
    p->panic = 1;
    p->err_tok = tok;
    diag_report(&(Diag){.code = code,
                        .at = {p->file, tok->start, tok->start + (tok->len ? tok->len : 1)},
                        .args = {a0, a1}});
}

void parser_skip_one(Parser *p)
{
    const Token *t = p->current;
    if ((t->kind == TOK_LPAREN || t->kind == TOK_LBRACKET || t->kind == TOK_LBRACE) &&
        t->match > tok_idx(p, t))
    {
        p->current = p->toks + t->match; // the scanner matched it: jump to the closer
    }
    parser_advance(p);
}

// Skips to the next place a declaration or statement can start: a new line, a separator, or the
// '}' of the enclosing body. Bracketed groups are jumped over whole.
void parser_synchronize(Parser *p)
{
    p->panic = 0;
    if (p->current == p->err_tok && p->current->kind != TOK_RBRACE)
    {
        parser_skip_one(p); // always make progress past the offending token
    }
    while (p->current->kind != TOK_EOF)
    {
        if (p->current->nl || p->current->kind == TOK_RBRACE)
        {
            return;
        }
        if (p->current->kind == TOK_SEMICOLON || p->current->kind == TOK_COMMA)
        {
            parser_advance(p);
            return;
        }
        parser_skip_one(p);
    }
}

int parser_enter(Parser *p)
{
    if (p->depth >= PARSE_MAX_DEPTH)
    {
        parser_error(p, p->current, DIAG_NESTING_TOO_DEEP, "200", 0);
        return 0;
    }
    p->depth++;
    return 1;
}

void parser_leave(Parser *p)
{
    p->depth--;
}

void list_push(List *list, Node *n)
{
    if (!n)
    {
        return;
    }
    n->next = NULL;
    if (list->tail)
    {
        list->tail->next = n;
    }
    else
    {
        list->head = n;
    }
    list->tail = n;
    list->count++;
}

Node *list_nth(const List *list, uint32_t i)
{
    Node *n = list->head;
    while (i--)
    {
        n = n->next;
    }
    return n;
}

void list_truncate(List *list, uint32_t count)
{
    if (count >= list->count)
    {
        return;
    }
    list->tail = count ? list_nth(list, count - 1) : NULL;
    if (list->tail)
    {
        list->tail->next = NULL;
    }
    else
    {
        list->head = NULL;
    }
    list->count = count;
}

static Node *parse_program(Parser *p)
{
    List decls = {0};
    while (p->current->kind != TOK_EOF)
    {
        if (parser_match(p, TOK_SEMICOLON))
        {
            continue;
        }
        if (p->current->kind == TOK_RBRACE)
        {
            parser_error(p, p->current, DIAG_UNEXPECTED_RBRACE, 0, 0);
            parser_advance(p);
            p->panic = 0;
            continue;
        }

        parse_declaration(p, DECL_TOP, &decls);
        if (p->panic)
        {
            parser_synchronize(p);
            continue;
        }
        if (p->current->kind != TOK_EOF && p->current->kind != TOK_SEMICOLON && !p->current->nl)
        {
            parser_error(p, p->current, DIAG_AFTER_DECLARATION, 0, 0);
            parser_synchronize(p);
        }
    }
    return new_Module(0, decls.head);
}

Node *parse(uint32_t file, const char *src, const TokenList *toks)
{
    Parser p = {.file = file, .src = src, .toks = toks->data, .current = toks->data};
    parse_src = src;
    return parse_program(&p);
}
