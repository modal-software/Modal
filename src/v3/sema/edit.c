// edit.c (v3): see edit.h (docs/tear-arquitetura.md, 7: step 6c).
#include "v3/sema/edit.h"
#include "v3/base/diag.h"
#include "v3/base/vec.h"
#include "v3/sema/reads.h"
#include "v3/syntax/parser.h"

enum { AHEAD = 4 }; // how many tokens past its end a declaration is parsed by, at most

// A place where the file can be cut: a declaration that begins its line, with nothing open before it.
typedef struct
{
    Node *before, *at; // the declarations on its two sides (NULL: an end of the file)
    uint32_t tok, start;
} Place;

static int place_of(const Unit *u, Node *before, Node *d, Place *p)
{
    uint32_t tok = extent_of(d, NULL).from, start = u->toks[tok].start;
    if (start && u->src[start - 1] != '\n')
    {
        return 0;
    }
    if (before)
    {
        if (extent_of(before, NULL).to >= tok)
        {
            return 0;
        }
        for (uint32_t t = before->tok; t < tok; t++) // (over what is between brackets at once)
        {
            TokenKind k = (TokenKind)u->toks[t].kind;
            if (k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE)
            {
                t = u->toks[t].match;
                if (t >= tok)
                {
                    return 0;
                }
            }
        }
    }
    *p = (Place){before, d, tok, start};
    return 1;
}

int unit_edit(Unit *u, uint32_t file, const char *now, size_t len)
{
    size_t was = strlen(u->src), from = 0, same = 0;
    if (u->live || was + len + 2 > UINT32_MAX)
    {
        return 0;
    }
    size_t most = was < len ? was : len;
    while (from < most && u->src[from] == now[from])
    {
        from++;
    }
    while (same < most - from && u->src[was - 1 - same] == now[len - 1 - same])
    {
        same++;
    }
    // From the last place whose first word the edit does not touch, and one more: how a declaration ends may
    // hang on what is after it.
    Place at[2] = {{0}}, end = {NULL, NULL, u->ntoks - 1, (uint32_t)was};
    Node *before = NULL;
    int ended = 0;
    for (Node *d = u->root->Module.decls; d && !ended; before = d, d = d->next)
    {
        const Token *t = &u->toks[d->tok];
        Place p;
        if (t->start + t->len < from && place_of(u, before, d, &p))
        {
            at[0] = at[1], at[1] = p;
        }
        else if (t->start > was - same && place_of(u, before, d, &p) && p.start > was - same)
        {
            end = p, ended = 1;
        }
    }
    if (!ended)
    {
        end.before = before;
    }
    Place a = at[0];
    if (!a.at) // (the start of the file)
    {
        a = (Place){NULL, u->root->Module.decls, 0, 0};
    }
    // The text: what was, a line's end, and what is new.
    uint32_t put = (uint32_t)was + 1, n = (uint32_t)(len - (was - end.start)) - a.start;
    char *src = REGION_NEW(&regions[REGION_SOURCE], char, put + n + 2);
    memcpy(src, u->src, was);
    src[was] = '\n';
    memcpy(src + put, now + a.start, n);
    src[put + n] = src[put + n + 1] = 0; // (the scan goes over a line's end, and is to stop here)
    // The tokens: the ones that were, the new ones and, for who looks ahead, the first of what follows.
    uint32_t base = u->ntoks, count = 0;
    Token *found = REGION_NEW(&regions[REGION_PARSE], Token, n + 2);
    diag_hush(1);
    int whole = scan_piece(src, put, put + n, found, &count);
    if (diag_hush(0) || !whole)
    {
        return 0;
    }
    src[put + n] = '\n';
    Token *toks = REGION_NEW(&regions[REGION_PARSE], Token, base + count + AHEAD + 1);
    memcpy(toks, u->toks, base * sizeof(Token));
    scan_place(found, count, toks + base, base);
    uint32_t ntoks = base + count;
    for (uint32_t k = 0; k < AHEAD && end.tok + k < base; k++)
    {
        toks[ntoks++] = toks[end.tok + k];
    }
    toks[ntoks++] = toks[base - 1];
    List made = {0};
    diag_hush(1);
    whole = parse_piece(src, toks, base, base + count, &made);
    if (diag_hush(0) || !whole)
    {
        return 0;
    }
    if (made.tail)
    {
        made.tail->next = end.at;
    }
    *(a.before ? &a.before->next : &u->root->Module.decls) = made.head ? made.head : end.at;
    u->src = src, u->toks = toks, u->ntoks = ntoks;
    TokenSpan *live = REGION_NEW(&regions[REGION_PARSE], TokenSpan, 3);
    live[0] = (TokenSpan){0, a.tok};
    live[1] = (TokenSpan){base, base + count};
    live[2] = (TokenSpan){end.tok, base};
    u->live = live, u->nlive = 3;
    TextSpan *text = REGION_NEW(&regions[REGION_SOURCE], TextSpan, 3);
    text[0] = (TextSpan){0, a.start};
    text[1] = (TextSpan){put, put + n};
    text[2] = (TextSpan){end.start, (uint32_t)was};
    diag_edited(file, src, put + n + 1, text, 3);
    return 1;
}

uint32_t unit_upto(const Unit *u, uint32_t tok, const Node *next)
{
    for (uint32_t k = 0; k < u->nlive; k++)
    {
        const TokenSpan *s = &u->live[k];
        if (tok >= s->from && tok < s->to)
        {
            return next && next->tok >= s->from && next->tok < s->to ? next->tok : s->to;
        }
    }
    return next ? next->tok : UINT32_MAX;
}
