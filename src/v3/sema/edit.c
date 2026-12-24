// edit.c (v3): see edit.h.
#include "v3/sema/edit.h"
#include "v3/sema/reads.h"
#include "v3/syntax/parser.h"

#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

enum
{
    AHEAD = 4,     // how many tokens past its end a declaration is parsed by, at most
    NODE_UNIT = 8, // (what every node starts at a multiple of)
    TREE_UNITS = 64 / NODE_UNIT, // for each byte of text: more than its nodes take (front.c)
};
#define KEPT (&regions[REGION_CHECK])

UnitEdits *unit_edits(Unit *u, uint32_t file)
{
    UnitEdits *e = REGION_ZNEW(KEPT, UnitEdits, 1);
    e->u = u, e->file = file;
    e->text = (Blocks){.region = &regions[REGION_SOURCE], .origin = (char *)u->src, .unit = 1};
    e->toks = (Blocks){.region = &regions[REGION_PARSE], .origin = (char *)u->toks, .unit = sizeof(Token)};
    e->nodes = (Blocks){.region = &regions[REGION_PARSE], .origin = region_base(&regions[REGION_PARSE]), .unit = NODE_UNIT};
    for (const Node *d = u->root->Module.decls; d; d = d->next)
    {
        e->ndecls++;
    }
    e->decls = REGION_NEW(KEPT, Node *, e->ndecls + 1);
    e->names = REGION_NEW(KEPT, uint32_t, e->ndecls + 1);
    uint32_t i = 0;
    for (Node *d = u->root->Module.decls; d; d = d->next, i++)
    {
        e->decls[i] = d;
        e->names[i] = u->toks[d->tok].start;
    }
    VEC_PUSH(KEPT, &e->spans, ((TextSpan){0, (uint32_t)strlen(u->src)}));
    u->edits = e;
    return e;
}

// ---- where the text is not what it was ----------------------------------------------------------

// The file as it is now is read a block at a time, each compared as it comes: it is never here whole.
#define BLOCK ((size_t)32 << 10)

typedef struct
{
    const UnitEdits *e;
    int file;
    size_t was, len; // the text's length, before and now
    size_t blocks;
    _Atomic size_t head, tail; // how many bytes are the same at the start and at the end: no more than this
    _Atomic int unread;
} Compare;

static int read_at(int file, char *to, size_t at, size_t n)
{
    while (n)
    {
        ssize_t got = pread(file, to, n, (off_t)at);
        if (got <= 0)
        {
            return 0;
        }
        to += got, at += (size_t)got, n -= (size_t)got;
    }
    return 1;
}

// The first of n bytes that is not the one of the text as it was from `at` on (n: they all are); last: the
// last one, and how many are after it.
static size_t differ(const UnitEdits *e, size_t at, const char *now, size_t n, int last)
{
    size_t before = 0, after = n;
    for (uint32_t k = 0; k < e->spans.len && before < at + n; k++)
    {
        TextSpan s = e->spans.data[k];
        size_t from = before > at ? before : at, to = before + (s.to - s.from);
        to = to < at + n ? to : at + n;
        const char *was = e->u->src + s.from + (from - before), *is = now + (from - at);
        if (from < to && memcmp(was, is, to - from))
        {
            size_t same = 0, many = to - from;
            if (!last)
            {
                for (; was[same] == is[same]; same++)
                {
                }
                return from - at + same;
            }
            for (; was[many - 1 - same] == is[many - 1 - same]; same++)
            {
            }
            after = at + n - to + same;
        }
        before += s.to - s.from;
    }
    return after;
}

static void at_most(_Atomic size_t *v, size_t most)
{
    for (size_t was = atomic_load(v); most < was && !atomic_compare_exchange_weak(v, &was, most);)
    {
    }
}

static void compare_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    Compare *c = ctx;
    size_t most = c->was < c->len ? c->was : c->len;
    int last = i >= c->blocks;
    size_t from = (last ? i - c->blocks : i) * BLOCK, n = most - from < BLOCK ? most - from : BLOCK;
    if (atomic_load(last ? &c->tail : &c->head) <= from)
    {
        return; // (one before it is not the same)
    }
    char now[BLOCK];
    if (!read_at(c->file, now, last ? c->len - from - n : from, n))
    {
        atomic_store(&c->unread, 1);
        return;
    }
    size_t same = differ(c->e, last ? c->was - from - n : from, now, n, last);
    if (same < n)
    {
        at_most(last ? &c->tail : &c->head, from + same);
    }
}

static size_t length_of(const UnitEdits *e)
{
    size_t n = 0;
    for (uint32_t k = 0; k < e->spans.len; k++)
    {
        n += e->spans.data[k].to - e->spans.data[k].from;
    }
    return n;
}

// How many bytes are the same at the start, and at the end, of the text as it was and as it is.
static int compare(const UnitEdits *e, Tear *tear, int file, size_t len, size_t was, size_t *head, size_t *tail)
{
    size_t most = was < len ? was : len;
    Compare c = {.e = e, .file = file, .was = was, .len = len, .blocks = (most + BLOCK - 1) / BLOCK};
    atomic_init(&c.head, most), atomic_init(&c.tail, most);
    tear_run(tear, (uint32_t)(2 * c.blocks), 4, compare_job, &c);
    *head = atomic_load(&c.head);
    *tail = atomic_load(&c.tail);
    *tail = *tail < most - *head ? *tail : most - *head;
    return !atomic_load(&c.unread);
}

// ---- the body that is around it -----------------------------------------------------------------

static Node *body_of(const Node *fn)
{
    return fn && fn->kid[1] && fn->kid[1]->kind == AST_Sig ? fn->kid[1]->Sig.body : NULL;
}

// The function a place is in: the last one that begins before it, in a declaration or in a member of it.
static Node *function_at(const Unit *u, Node *d, uint32_t start)
{
    if (d->kind == AST_MethodDecl)
    {
        return d;
    }
    if (d->kind == AST_Define)
    {
        return d->Define.value && d->Define.value->kind == AST_FnLit ? d->Define.value : NULL;
    }
    if (d->kind != AST_StructDecl)
    {
        return NULL;
    }
    Node *in = NULL;
    for (Node *m = d->StructDecl.members; m; m = m->next)
    {
        in = u->toks[m->tok].start <= start ? m : in;
    }
    return in ? function_at(u, in, start) : NULL;
}

static int is_opener(uint32_t k)
{
    return k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE;
}

static int is_closer(uint32_t k)
{
    return k == TOK_RPAREN || k == TOK_RBRACKET || k == TOK_RBRACE;
}

// The tokens of a body, with the brackets no node names.
static TokenSpan tokens_of(const Unit *u, const Node *body)
{
    const Token *t = u->toks;
    if (body->kind == AST_Block && t[body->tok].kind == TOK_LBRACE)
    {
        return (TokenSpan){body->tok, t[body->tok].match + 1};
    }
    Extent x = extent_of(body, NULL);
    while (x.from && is_opener(t[x.from - 1].kind))
    {
        x.from--;
    }
    for (;; x.to++)
    {
        uint32_t next = x.to + 1 + (t[x.to + 1].kind == TOK_COMMA);
        if (!is_closer(t[next].kind) || t[next].match < x.from || !t[next].match)
        {
            return (TokenSpan){x.from, x.to + 1};
        }
        x.to = next - 1;
    }
}

static TextSpan text_place(const Unit *u, TokenSpan t)
{
    const Token *last = &u->toks[t.to - 1];
    return (TextSpan){u->toks[t.from].start, last->start + last->len};
}

// The body that has all that is between two places of the text as it is, its braces apart. In its
// EditedBody if it has one (*known), or in a new one.
static int body_around(const UnitEdits *e, uint32_t from, uint32_t to, EditedBody *out, uint32_t *at, int *known)
{
    const Unit *u = e->u;
    uint32_t before = 0; // of the text as it is
    *known = 0;
    for (uint32_t k = 0; k < e->spans.len; k++)
    {
        TextSpan s = e->spans.data[k];
        uint32_t n = s.to - s.from, nth = k / 2;
        if (k % 2) // (between two of the parts it was opened with, an edited body)
        {
            const EditedBody *b = &e->bodies.data[nth];
            int brace = u->src[s.from] == '{';
            if (from >= before + (uint32_t)brace && to + (uint32_t)brace <= before + n)
            {
                *out = *b, *at = nth, *known = 1;
                return 1;
            }
        }
        else if (from >= before && to <= before + n)
        {
            uint32_t start = s.from + (from - before), end = s.from + (to - before);
            uint32_t lo = 0, hi = e->ndecls;
            while (lo < hi) // the first that begins after it
            {
                uint32_t mid = lo + (hi - lo) / 2;
                *(e->names[mid] <= start ? &lo : &hi) = e->names[mid] <= start ? mid + 1 : mid;
            }
            Node *d = lo ? e->decls[lo - 1] : NULL, *fn = d ? function_at(u, d, start) : NULL;
            const Node *body = body_of(fn);
            if (body)
            {
                EditedBody b = {.decl = d, .fn = fn};
                b.was = b.toks = tokens_of(u, body);
                b.cut = b.text = text_place(u, b.was);
                uint32_t brace = u->src[b.cut.from] == '{';
                if (start >= b.cut.from + brace && end + brace <= b.cut.to)
                {
                    *out = b, *at = nth;
                    return 1;
                }
            }
        }
        before += n;
    }
    return 0;
}

// ---- the new one --------------------------------------------------------------------------------

// The function that is in one tree where fn is in another, if they have the same members.
static Node *counterpart(Node *a, Node *b, const Node *fn)
{
    if (a->kind != b->kind)
    {
        return NULL;
    }
    if (a == fn)
    {
        return b;
    }
    if (a->kind == AST_Define)
    {
        return a->Define.value == fn && b->Define.value && b->Define.value->kind == fn->kind ? b->Define.value : NULL;
    }
    if (a->kind != AST_StructDecl)
    {
        return NULL;
    }
    Node *found = NULL, *x = a->StructDecl.members, *y = b->StructDecl.members;
    for (; x && y; x = x->next, y = y->next)
    {
        found = found ? found : counterpart(x, y, fn);
    }
    return x || y ? NULL : found;
}

typedef struct
{
    uint32_t lo, hi;
} NodeRange;

static unsigned range_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    NodeRange *r = ctx;
    uint32_t at = (uint32_t)(((const char *)n - region_base(&regions[REGION_PARSE])) / NODE_UNIT);
    uint32_t end = at + (uint32_t)((offsetof(Node, kid) + ast_kinds[n->kind].nkids * sizeof(Node *)) / NODE_UNIT);
    r->lo = at < r->lo ? at : r->lo;
    r->hi = end > r->hi ? end : r->hi;
    return 0;
}

// The nodes of a body the file was opened with: they were made one after the other, and nobody else's are
// among them. (Not when a new chunk of memory began in the middle: those stay where they are.)
static Block nodes_of(const Node *body, uint32_t text)
{
    NodeRange r = {UINT32_MAX, 0};
    ast_walk(body, range_visit, &r);
    return r.hi - r.lo <= (text + 8) * TREE_UNITS ? (Block){r.lo, r.hi - r.lo} : (Block){0, 0};
}

static void spans_make(UnitEdits *e)
{
    uint32_t end = e->spans.data[e->spans.len - 1].to, at = 0;
    e->spans.len = 0;
    for (uint32_t i = 0; i < e->bodies.len; i++)
    {
        const EditedBody *b = &e->bodies.data[i];
        VEC_PUSH(KEPT, &e->spans, ((TextSpan){at, b->cut.from}));
        VEC_PUSH(KEPT, &e->spans, b->text);
        at = b->cut.to;
    }
    VEC_PUSH(KEPT, &e->spans, ((TextSpan){at, end}));
    diag_edited(e->file, e->spans.data, e->spans.len);
}

static uint32_t lines_in(const char *p, size_t n)
{
    uint32_t lines = 0;
    for (const char *end = p + n; (p = memchr(p, '\n', (size_t)(end - p))); p++)
    {
        lines++;
    }
    return lines;
}

EditKind unit_edit(UnitEdits *e, Tear *tear, int file, size_t len, BodyEdit *out)
{
    Unit *u = e->u;
    size_t was = length_of(e), head, tail;
    if (len > UINT32_MAX / 2 || !compare(e, tear, file, len, was, &head, &tail))
    {
        return EDIT_REST;
    }
    if (head == was && was == len)
    {
        return EDIT_NONE;
    }
    EditedBody b;
    uint32_t at;
    int known;
    if (!body_around(e, (uint32_t)head, (uint32_t)(was - tail), &b, &at, &known))
    {
        return EDIT_REST;
    }
    // The declaration it is in, whole, as it is now: it is read again to know that the body is one.
    const Node *old = body_of(b.fn);
    uint32_t first = extent_of(b.decl, b.decl->kind == AST_StructDecl ? NULL : old).from, last = b.was.to - 1;
    if (b.decl->kind == AST_StructDecl)
    {
        first = b.decl->tok, last = b.decl->tok;
        while (u->toks[last].kind != TOK_LBRACE && u->toks[last].kind != TOK_EOF)
        {
            last++;
        }
        last = u->toks[last].match;
    }
    if ((first && !u->toks[first].nl) || last < b.was.to - 1)
    {
        return EDIT_REST;
    }
    uint32_t start = diag_place(e->file, u->toks[first].start);
    uint32_t end = last == b.was.to - 1 ? diag_place(e->file, b.text.from) + (b.text.to - b.text.from)
                                        : diag_place(e->file, u->toks[last].start) + u->toks[last].len;
    uint32_t n = end - start + (uint32_t)len - (uint32_t)was;
    EditedBody made = {.decl = b.decl, .fn = b.fn, .cut = b.cut, .was = b.was};
    made.own_text = block_take(&e->text, n + n / 4 + 64); // (the next edit is of this body, most times)
    made.own_toks = block_take(&e->toks, n + AHEAD + 3);
    Block nodes = block_take(&e->nodes, (n + 64) * TREE_UNITS);
    if (!made.own_text.n || !made.own_toks.n || !nodes.n)
    {
        return EDIT_REST;
    }
    char *text = block_at(&e->text, made.own_text);
    text[n] = 0;
    if (!read_at(file, text, start, n))
    {
        return EDIT_REST;
    }
    // (the token before it, its own, and the first ones after it, for who looks around)
    Token *toks = (Token *)u->toks;
    uint32_t base = made.own_toks.from + 1, count = 0;
    toks[base - 1] = first ? toks[first - 1] : (Token){.kind = TOK_EOF};
    diag_hush(1);
    int whole = scan_piece(u->src, made.own_text.from, made.own_text.from + n, toks + base, &count);
    if (diag_hush(0) || !whole)
    {
        return EDIT_REST;
    }
    text[n] = '\n';
    scan_place(toks + base, count, toks + base, base);
    uint32_t put = base + count;
    for (uint32_t k = 1; k <= AHEAD && toks[last + k].kind != TOK_EOF; k++)
    {
        toks[put++] = toks[last + k];
    }
    toks[put++] = (Token){.start = made.own_text.from + n, .kind = TOK_EOF, .nl = 1};
    made.own_toks = block_trim(&e->toks, made.own_toks, put - made.own_toks.from);
    node_chunk_at = block_at(&e->nodes, nodes);
    node_chunk_end = node_chunk_at + (size_t)nodes.n * NODE_UNIT;
    const char *chunk = node_chunk_end;
    List list = {0};
    diag_hush(1);
    whole = parse_piece(u->src, toks, base, base + count, &list);
    if (diag_hush(0) || !whole || node_chunk_end != chunk || !list.head || list.head->next)
    {
        return EDIT_REST;
    }
    Node *fn = counterpart(b.decl, list.head, b.fn), *body = body_of(fn);
    if (!body)
    {
        return EDIT_REST;
    }
    Extent x = extent_of(b.fn, old), y = extent_of(fn, body);
    if (x.shape != y.shape || x.to - x.from != y.to - y.from)
    {
        return EDIT_REST; // (what is around the body reads in another way)
    }
    // From here on the program is another.
    TokenSpan t = tokens_of(u, body);
    uint32_t in = diag_place(e->file, b.text.from) - start; // the body begins where it did
    made.toks = t;
    made.text = (TextSpan){made.own_text.from + in, 0};
    made.text.to = made.text.from + (b.text.to - b.text.from) + (uint32_t)len - (uint32_t)was;
    made.own_nodes = nodes;
    const char *p = u->src;
    *out = (BodyEdit){.decl = b.decl, .fn = b.fn, .was = old, .now = body, .fresh = nodes, .body = t};
    out->lines_moved = lines_in(p + b.text.from, b.text.to - b.text.from) !=
                       lines_in(p + made.text.from, made.text.to - made.text.from);
    for (const char *q = p + b.cut.to; !out->lines_moved && *q && *q != '\n'; q++)
    {
        out->lines_moved = *q != ' ' && *q != '\t' && *q != '\r'; // (something more on its last line)
    }
    if (known)
    {
        out->text = b.own_text, out->toks = b.own_toks, out->nodes = b.own_nodes;
        e->bodies.data[at] = made;
    }
    else
    {
        out->text = (Block){b.cut.from, b.cut.to - b.cut.from};
        out->toks = (Block){b.was.from, b.was.to - b.was.from};
        out->nodes = nodes_of(old, b.cut.to - b.cut.from);
        VEC_PUSH(KEPT, &e->bodies, made);
        memmove(&e->bodies.data[at + 1], &e->bodies.data[at], (e->bodies.len - 1 - at) * sizeof(EditedBody));
        e->bodies.data[at] = made;
    }
    b.fn->kid[1]->Sig.body = body;
    spans_make(e);
    return EDIT_BODY;
}

void unit_edit_end(UnitEdits *e, BodyEdit *b)
{
    block_give(&e->text, b->text);
    block_give(&e->toks, b->toks);
    block_give(&e->nodes, b->nodes);
    for (uint32_t i = 0; i < e->bodies.len; i++)
    {
        EditedBody *x = &e->bodies.data[i];
        if (x->fn == b->fn && node_chunk_end == (char *)block_at(&e->nodes, b->fresh) + (size_t)b->fresh.n * NODE_UNIT)
        {
            uint32_t used = (uint32_t)((node_chunk_at - (char *)block_at(&e->nodes, b->fresh)) / NODE_UNIT);
            x->own_nodes = block_trim(&e->nodes, b->fresh, used);
        }
    }
    node_chunk_at = node_chunk_end = NULL;
}

int unit_tokens(const Unit *u, const Node *decl, const Node *next, TokenSpan out[2])
{
    uint32_t end = next ? next->tok : UINT32_MAX;
    for (uint32_t i = 0; u->edits && i < u->edits->bodies.len; i++)
    {
        const EditedBody *b = &u->edits->bodies.data[i];
        if (b->decl == decl && decl->kind != AST_StructDecl)
        {
            out[0] = (TokenSpan){decl->tok, b->was.from};
            out[1] = b->toks;
            return 2;
        }
    }
    out[0] = (TokenSpan){decl->tok, end};
    return 1;
}
