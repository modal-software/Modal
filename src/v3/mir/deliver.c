// deliver.c (v3): see deliver.h.
//
// The file is a sum of parts, and each has to say why it is there:
//
//   headers   what the system asks for: the text (read and run), the memory (read and written, and
//             nothing of it in the file, since it starts zero), and that no stack is to be run
//   data      the texts that the functions below name
//   house     what the program does not do itself: only the pieces it uses (house.h)
//   code      the functions that main leads to, one right after the other
//   tables    a line for each message it can stop with, the names of the errors when it says them,
//             and the texts of both
//
// First comes a program with only what is reached (reached_only): the rest is made of that one, as
// a program in memory is. Its functions have the addresses of the data and of the memory in them,
// which are the same for every program; everything else is found by a distance, and has its place
// here.
//
// The stack. A process is given 8 MB, and its frames are in the memory above: that is enough for a
// program whose functions are on the stack once each. When one may be there again (`growing`), both
// are in memory of the program's own, one from each end, and that function asks, as it starts, how
// much is left between them. The others ask nothing.
#include "v3/mir/deliver.h"
#include "v3/base/ptime.h"
#include "v3/mir/house.h"
#include "v3/mir/pieces.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
    BASE = 0x400000,     // where the file is in memory,
    MEMORY = 0x10000000, // ... and what the program writes
    MEMORY_END = 0x7fff0000,
    HEADER = 64,
    PART = 56,
    HEADERS = HEADER + 3 * PART,
    PAGE = 4096,
    CALLS_MOST = 4 << 20, // of the stack the process is given, what is counted on
    // Under a frame: the values given to a call, and what a piece of the house takes.
    UNDER = 64 * 8 + HOUSE_STACK,
};
#define NONE UINT32_MAX

static void *some(size_t n, size_t size) // (it starts zero)
{
    void *p = calloc(n ? n : 1, size);
    if (!p)
    {
        fprintf(stderr, "modal3: no memory for the program's file\n");
        exit(70);
    }
    return p;
}

// ---- only what main reaches ---------------------------------------------------------------------

typedef struct
{
    uint32_t to;
    uint8_t tail;
} Edge;

// Who calls whom: the edges of function i are from first[i] to first[i + 1].
typedef struct
{
    uint32_t n, *first;
    Edge *edge;
} Graph;

static void graph_end(Graph *g)
{
    free(g->first), free(g->edge);
}

static Graph graph_of(const MirProgram *p)
{
    Graph g = {.n = p->nfuncs, .first = some(p->nfuncs + 1, sizeof(uint32_t))};
    uint32_t n = 0;
    for (int write = 0; write < 2; write++)
    {
        g.edge = write ? some(n, sizeof(Edge)) : NULL, n = 0;
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            const MirFunc *f = &p->funcs[i];
            g.first[i] = n;
            for (uint32_t pc = 0; pc < f->len; pc++)
            {
                const MirInst *x = &f->code[pc];
                if (!mir_is_call(x->op) && !mir_is_sink(x->op))
                {
                    continue;
                }
                if (write)
                {
                    g.edge[n] =
                        (Edge){(uint32_t)x->k, x->op == MIR_call && mir_call_is_tail(f, pc)};
                }
                n++;
            }
        }
        g.first[g.n] = n;
    }
    return g;
}

// Who has to ask how much stack there is: at each turn of a recursion the stack has one more of a
// function that is called, and not as the last thing of who calls, by what it leads to. That one
// asks; or, when it cannot (`asks`), the one that calls it. Either way its message is what is said
// (docs/issues.md, PERF-13): for each function, 1 + the one whose message it says, 0 when it does
// not ask. (Tarjan's components, with a stack of its own.)
static uint32_t *growing(const Graph *g, const uint8_t *asks)
{
    uint32_t *grows = some(g->n, sizeof(uint32_t));
    uint32_t *mem = some(6 * (size_t)g->n + 1, sizeof(uint32_t));
    uint32_t *seen = mem, *low = mem + g->n, *comp = mem + 2 * (size_t)g->n; // (0: not known yet)
    uint32_t *open = mem + 3 * (size_t)g->n, *path = mem + 4 * (size_t)g->n,
             *next = mem + 5 * (size_t)g->n;
    uint32_t count = 0, nopen = 0;
    for (uint32_t root = 0; root < g->n; root++)
    {
        uint32_t deep = 0;
        if (!seen[root])
        {
            seen[root] = low[root] = ++count;
            next[root] = g->first[root];
            open[nopen++] = path[deep++] = root;
        }
        while (deep)
        {
            const uint32_t f = path[deep - 1];
            if (next[f] < g->first[f + 1])
            {
                const uint32_t to = g->edge[next[f]++].to;
                if (!seen[to])
                {
                    seen[to] = low[to] = ++count;
                    next[to] = g->first[to];
                    open[nopen++] = path[deep++] = to;
                }
                else if (!comp[to] && seen[to] < low[f])
                {
                    low[f] = seen[to];
                }
                continue;
            }
            deep--;
            if (deep && low[f] < low[path[deep - 1]])
            {
                low[path[deep - 1]] = low[f];
            }
            if (low[f] == seen[f])
            {
                uint32_t one;
                do
                {
                    one = open[--nopen];
                    comp[one] = f + 1;
                } while (one != f);
            }
        }
    }
    for (uint32_t f = 0; f < g->n; f++)
    {
        for (uint32_t e = g->first[f]; e < g->first[f + 1]; e++)
        {
            const uint32_t to = g->edge[e].to;
            if (g->edge[e].tail || comp[to] != comp[f])
            {
                continue;
            }
            if (asks[to])
            {
                grows[to] = to + 1;
            }
            else if (!grows[f])
            {
                grows[f] = to + 1;
            }
        }
    }
    free(mem);
    return grows;
}

// The message of f for it. NONE: it has none.
static uint32_t full_msg(const MirFunc *f)
{
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (f->code[pc].op == MIR_stack)
        {
            return (uint32_t)f->code[pc].k;
        }
    }
    return NONE;
}

// The functions whose code asks: they have the instruction for it, and something is on the stack
// above them (backward.c drops it from one that calls nobody but as its last thing).
static uint8_t *asking(const MirProgram *p)
{
    uint8_t *asks = some(p->nfuncs, 1);
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        const MirFunc *f = &p->funcs[i];
        for (uint32_t pc = full_msg(f) == NONE ? f->len : 0; !asks[i] && pc < f->len; pc++)
        {
            asks[i] = mir_is_call(f->code[pc].op) &&
                      !(f->code[pc].op == MIR_call && mir_call_is_tail(f, pc));
        }
    }
    return asks;
}

static int names_msg(int op)
{
    return op == MIR_trap || op == MIR_trap_str || op == MIR_hold || op == MIR_hold_str ||
           op == MIR_stack;
}

// What a program of the file is made of, that is not in the MirProgram it is.
typedef struct
{
    MirProgram prog;
    MirFunc *funcs;
    MirMsg *msgs;
    uint8_t *kinds, *data;
    MirInst *code; // of all the functions
} Small;

static void small_end(Small *s)
{
    free(s->funcs), free(s->msgs), free(s->kinds), free(s->data), free(s->code);
    *s = (Small){0};
}

static int by_off(const void *a, const void *b)
{
    const MirText *x = a, *y = b;
    return x->off < y->off ? -1 : x->off > y->off;
}

// The texts of p, in the order they are in the data, and where each goes: only those that are
// named.
typedef struct
{
    MirText *text;
    uint32_t n, *to; // (NONE: nowhere)
} Texts;

static uint32_t text_at(const Texts *t, uint32_t off)
{
    uint32_t lo = 0, hi = t->n;
    while (hi - lo > 1)
    {
        const uint32_t mid = lo + (hi - lo) / 2;
        *(off < t->text[mid].off ? &hi : &lo) = mid;
    }
    return lo < t->n && off - t->text[lo].off < t->text[lo].len ? lo : NONE;
}

// The program with the functions that p's entry and init lead to, and of the messages and the data
// what these name. checks: every function asks how much stack there is, and not only those that
// need to. 0: a place in the data is of no text.
static int reached_only(const MirProgram *p, int checks, Small *s)
{
    Graph g = graph_of(p);
    uint32_t *number = some(p->nfuncs, sizeof(uint32_t)), *todo = some(p->nfuncs, sizeof(uint32_t));
    uint32_t left = 0, n = 0, len = 0, nmsgs = 0;
    number[p->entry] = 1, todo[left++] = p->entry;
    if (p->init != NONE && !number[p->init])
    {
        number[p->init] = 1, todo[left++] = p->init;
    }
    while (left)
    {
        const uint32_t f = todo[--left];
        for (uint32_t e = g.first[f]; e < g.first[f + 1]; e++)
        {
            const uint32_t to = g.edge[e].to;
            if (!number[to])
            {
                number[to] = 1, todo[left++] = to;
            }
        }
    }
    for (uint32_t i = 0; i < p->nfuncs; i++) // (they stay in the order of the program)
    {
        len += number[i] ? p->funcs[i].len : 0;
        number[i] = number[i] ? n++ : NONE;
    }
    uint8_t *asks = asking(p);
    uint32_t *grows = growing(&g, asks);
    free(asks);
    *s = (Small){.funcs = some(n, sizeof(MirFunc)), .code = some(len, sizeof(MirInst))};

    // The code, and which messages and texts it names.
    uint32_t *msg = some(p->nmsgs + 1, sizeof(uint32_t));
    Texts t = {.text = some(p->ntexts, sizeof(MirText)), .to = some(p->ntexts, sizeof(uint32_t))};
    for (uint32_t i = 0; i < p->ntexts; i++)
    {
        if (p->texts[i].len)
        {
            t.text[t.n++] = p->texts[i];
        }
    }
    qsort(t.text, t.n, sizeof(MirText), by_off);
    int good = 1;
    MirInst *code = s->code;
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        if (number[i] == NONE)
        {
            continue;
        }
        MirFunc *f = &s->funcs[number[i]];
        *f = p->funcs[i];
        f->code = memcpy(code, f->code, f->len * sizeof(MirInst));
        code += f->len;
        if (!checks && !grows[i])
        {
            uint8_t *dead = some(f->len, 1);
            int any = 0;
            for (uint32_t pc = 0; pc < f->len; pc++)
            {
                any |= dead[pc] = f->code[pc].op == MIR_stack;
            }
            f->len = any ? mir_compact(f, dead) : f->len;
            free(dead);
        }
        const uint32_t says = checks || !grows[i] ? NONE : full_msg(&p->funcs[grows[i] - 1]);
        for (uint32_t pc = 0; says != NONE && pc < f->len; pc++)
        {
            f->code[pc].k = f->code[pc].op == MIR_stack ? says : f->code[pc].k;
        }
        uint32_t args = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *x = &f->code[pc];
            args += x->op == MIR_arg;
            if (names_msg(x->op))
            {
                const int parts = x->op == MIR_trap_str || x->op == MIR_hold_str;
                for (uint32_t k = 0; k <= (parts ? args / 2 : 0); k++)
                {
                    msg[x->k + k] = 1;
                }
            }
            else if (x->op == MIR_data)
            {
                const uint32_t at = text_at(&t, (uint32_t)x->k);
                good &= at != NONE || !x->k; // (an empty text is nowhere)
                if (at != NONE)
                {
                    t.to[at] = 1;
                }
            }
            args = mir_is_call(x->op) || x->op == MIR_sys || x->op == MIR_trap_str ||
                           x->op == MIR_hold_str
                       ? 0
                       : args;
        }
    }

    // Their places, in the order they had: the parts of a message are one after the other.
    s->msgs = some(p->nmsgs, sizeof(MirMsg)), s->kinds = some(p->nmsgs, 1);
    for (uint32_t k = 0; k < p->nmsgs; k++)
    {
        if (msg[k])
        {
            s->msgs[nmsgs] = p->msgs[k];
            s->kinds[nmsgs] = p->kinds ? p->kinds[k] : 0;
            msg[k] = nmsgs++;
        }
    }
    uint32_t bytes = 0;
    s->data = some(p->data_len, 1);
    for (uint32_t k = 0; k < t.n; k++)
    {
        if (t.to[k])
        {
            memcpy(s->data + bytes, p->data + t.text[k].off, t.text[k].len);
            t.to[k] = bytes;
            bytes += t.text[k].len;
        }
    }
    for (uint32_t i = 0; good && i < n; i++)
    {
        MirFunc *f = &s->funcs[i];
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            MirInst *x = &f->code[pc];
            if (mir_is_call(x->op) || mir_is_sink(x->op))
            {
                x->k = number[x->k];
            }
            else if (names_msg(x->op))
            {
                x->k = msg[x->k];
            }
            else if (x->op == MIR_data)
            {
                const uint32_t at = text_at(&t, (uint32_t)x->k);
                x->k = at == NONE ? 0 : t.to[at] + (x->k - t.text[at].off);
            }
        }
    }
    s->prog = *p;
    s->prog.funcs = s->funcs, s->prog.nfuncs = n;
    s->prog.entry = number[p->entry], s->prog.init = p->init == NONE ? NONE : number[p->init];
    s->prog.data = s->data, s->prog.data_len = s->prog.data_init = bytes;
    s->prog.msgs = s->msgs, s->prog.kinds = s->kinds, s->prog.nmsgs = nmsgs;
    s->prog.texts = NULL, s->prog.ntexts = 0;
    free(t.text), free(t.to), free(msg), free(grows), free(number), free(todo);
    graph_end(&g);
    return good;
}

// ---- the bytes ----------------------------------------------------------------------------------

typedef struct
{
    uint8_t *data;
    size_t len, cap;
} Bytes;

static uint8_t *more(Bytes *b, size_t n)
{
    if (b->len + n > b->cap)
    {
        b->cap = 2 * (b->len + n) + PAGE;
        b->data = realloc(b->data, b->cap);
        if (!b->data)
        {
            fprintf(stderr, "modal3: no memory for the program's file\n");
            exit(70);
        }
    }
    b->len += n;
    return memset(b->data + b->len - n, 0, n);
}

static uint32_t add(Bytes *b, const void *p, size_t n)
{
    const uint32_t at = (uint32_t)b->len;
    memcpy(more(b, n), p, n);
    return at;
}

static void put32(uint8_t *to, uint64_t v)
{
    const uint32_t x = (uint32_t)v;
    memcpy(to, &x, 4);
}

// Texts, each once: where one is, from the first of them on.
typedef struct
{
    Bytes bytes;
    uint32_t *slot, n, cap; // 1 + where the text is, by its hash; a zero ends each text
} Pool;

static uint32_t pooled(Pool *t, const char *text)
{
    const size_t len = strlen(text);
    if (2 * (t->n + 1) > t->cap)
    {
        const uint32_t *old = t->slot, had = t->cap;
        t->cap = had ? 2 * had : 64;
        t->slot = some(t->cap, sizeof(uint32_t)), t->n = 0;
        for (uint32_t i = 0; i < had; i++)
        {
            if (old[i])
            {
                const char *is = (const char *)t->bytes.data + old[i] - 1;
                uint32_t h = 2166136261u;
                for (const char *c = is; *c; c++)
                {
                    h = (h ^ (uint8_t)*c) * 16777619u;
                }
                for (h &= t->cap - 1; t->slot[h]; h = (h + 1) & (t->cap - 1))
                {
                }
                t->slot[h] = old[i], t->n++;
            }
        }
        free((void *)(uintptr_t)old);
    }
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++)
    {
        h = (h ^ (uint8_t)text[i]) * 16777619u;
    }
    for (h &= t->cap - 1; t->slot[h]; h = (h + 1) & (t->cap - 1))
    {
        if (!strcmp((const char *)t->bytes.data + t->slot[h] - 1, text))
        {
            return t->slot[h] - 1;
        }
    }
    const uint32_t at = add(&t->bytes, text, len + 1);
    t->slot[h] = at + 1, t->n++;
    return at;
}

static void headers(Bytes *b, uint32_t parts, uint32_t text, uint32_t start, uint64_t memory)
{
    uint8_t *h = b->data;
    static const uint8_t ident[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    const uint16_t kind[] = {2, 62}, sizes[] = {HEADER, PART, (uint16_t)parts, 64};
    const uint64_t at[] = {BASE + start, HEADER};
    memcpy(h, ident, sizeof(ident)), memcpy(h + 16, kind, sizeof(kind)), put32(h + 20, 1);
    memcpy(h + 24, at, sizeof(at)), memcpy(h + 52, sizes, sizeof(sizes));
    const struct
    {
        uint32_t type, flags;
        uint64_t off, at, also, in_file, in_memory, align;
    } part[] = {{1, 5, 0, BASE, BASE, text, text, PAGE},
                {0x6474e551, 6, 0, 0, 0, 0, 0, 16}, // (GNU_STACK)
                {1, 6, 0, MEMORY, MEMORY, 0, memory, PAGE}};
    _Static_assert(sizeof(part[0]) == PART, "as the system reads it");
    memcpy(h + HEADER, part, parts * PART);
}

// ---- the pieces of the house --------------------------------------------------------------------

typedef struct
{
    uint8_t in[HOUSE__COUNT];
    uint32_t at[HOUSE__COUNT];
    HousePiece trap; // which of them this program's stops go by
    int kept, places, state;
} House;

// The piece that is there for `p`: a program that does more has one that does more in its place.
static HousePiece house_for(const House *h, uint32_t p)
{
    switch (p)
    {
    case HOUSE_TEXT:
        return h->kept ? HOUSE_TEXT_KEPT : HOUSE_TEXT;
    case HOUSE_UINT:
        return h->in[HOUSE_INT] ? HOUSE_UINT_TOO : HOUSE_UINT;
    case HOUSE_SAY:
        return h->places ? HOUSE_PLACE : HOUSE_SAY;
    case HOUSE_PTRAP:
        return h->trap;
    default:
        return (HousePiece)p;
    }
}

static void house_add(House *h, HousePiece p) // (this very one)
{
    if (h->in[p])
    {
        return;
    }
    h->in[p] = 1;
    uint32_t n;
    const HouseHole *hole = house_holes(p, &n);
    for (uint32_t k = 0; k < n; k++)
    {
        h->state |= hole[k].what == HOUSE_AT_STATE;
        if (hole[k].what < HOUSE__COUNT)
        {
            house_add(h, house_for(h, hole[k].what));
        }
    }
    if (house_falls(p) && p > HOUSE_EXIT)
    {
        house_add(h, (HousePiece)(p + 1));
    }
}

// Which piece does an instruction. (HOUSE__COUNT: none.)
static HousePiece house_does(const House *h, int op)
{
    static const uint8_t does[MIR__COUNT] = {
        [MIR_wr_str] = 1 + HOUSE_TEXT,   [MIR_wr_ch] = 1 + HOUSE_CH,
        [MIR_wr_byte] = 1 + HOUSE_BYTE,  [MIR_wr_uint] = 1 + HOUSE_UINT,
        [MIR_wr_int] = 1 + HOUSE_INT,    [MIR_wr_bool] = 1 + HOUSE_BOOL,
        [MIR_hold] = 1 + HOUSE_HOLD,     [MIR_hold_str] = 1 + HOUSE_KEEP,
        [MIR_raise] = 1 + HOUSE_RAISE,   [MIR_copy] = 1 + HOUSE_COPY,
        [MIR_zero] = 1 + HOUSE_ZERO,     [MIR_err_name] = 1 + HOUSE_ERR_NAME,
        [MIR_sk_ch] = 1 + HOUSE_SK_CH,   [MIR_sk_uint] = 1 + HOUSE_SK_UINT,
        [MIR_sk_int] = 1 + HOUSE_SK_INT, [MIR_sk_bool] = 1 + HOUSE_SK_BOOL,
        [MIR_sk_str] = 1 + HOUSE_SK_STR, [MIR_trap_str] = 1 + HOUSE_PTRAP,
        [MIR_sys] = 1 + HOUSE_SYS,       [MIR_trap] = 1 + HOUSE_PTRAP,
        [MIR_stack] = 1 + HOUSE_PTRAP,
    };
    if (!does[op])
    {
        return HOUSE__COUNT;
    }
    if ((op == MIR_trap || op == MIR_stack) && h->trap >= HOUSE_PTRAP)
    {
        return HOUSE_WHOLE;
    }
    if (op == MIR_sys && h->in[HOUSE_LAST_WRITTEN])
    {
        return HOUSE_SYS_WRITTEN;
    }
    return house_for(h, does[op] - 1u);
}

// ---- the program --------------------------------------------------------------------------------

// Does every recursion, as the code calls (it may not end in a call where the MIR does), go by a
// function that asks?
static int all_ask(const MirProgram *p, const Piece *piece)
{
    Graph g = {.n = p->nfuncs, .first = some(p->nfuncs + 1, sizeof(uint32_t))};
    uint32_t n = 0;
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        n += piece[i].ncalls;
    }
    g.edge = some(n, sizeof(Edge)), n = 0;
    uint8_t *asks = some(p->nfuncs, 1);
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        g.first[i] = n;
        for (uint32_t k = 0; k < piece[i].ncalls; k++)
        {
            const X64Call *x = &piece[i].calls[k];
            asks[i] |= x->fn == (X64_HELP | MIR_stack);
            if (!(x->fn & X64_HELP))
            {
                g.edge[n++] = (Edge){x->fn, piece[i].code[x->at - 1] == 0xe9}; // (a jump)
            }
        }
    }
    g.first[g.n] = n;
    uint32_t *grows = growing(&g, asks);
    int good = 1;
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        good &= !grows[i] || asks[i];
    }
    free(grows), free(asks);
    graph_end(&g);
    return good;
}

typedef struct
{
    uint64_t frames, top, state, msgs, errors;
    uint32_t init, entry; // in the file
} Places;

static void house_put(const House *h, Bytes *b, const Places *to)
{
    for (uint32_t p = 0; p < HOUSE__COUNT; p++)
    {
        if (!h->in[p])
        {
            continue;
        }
        size_t len;
        const uint8_t *code = house_piece((HousePiece)p, &len);
        const uint8_t *from = house_piece((HousePiece)0, &(size_t){0});
        uint8_t *at = b->data + h->at[p];
        memcpy(at, code, len);
        uint32_t n;
        const HouseHole *hole = house_holes((HousePiece)p, &n);
        for (uint32_t k = 0; k < n; k++)
        {
            const uint32_t in = hole[k].at - (uint32_t)(code - from), here = h->at[p] + in + 4;
            uint64_t v = hole[k].add;
            switch (hole[k].what)
            {
            case HOUSE_TO_INIT:
                v = to->init - here;
                break;
            case HOUSE_TO_MAIN:
                v = to->entry - here;
                break;
            case HOUSE_AT_STATE:
                v += to->state;
                break;
            case HOUSE_AT_FRAMES:
                v += to->frames;
                break;
            case HOUSE_AT_TOP:
                v += to->top;
                break;
            case HOUSE_AT_MSGS:
                v += to->msgs;
                break;
            case HOUSE_AT_ERRORS:
                v += to->errors;
                break;
            default:
                v = h->at[house_for(h, hole[k].what)] - here;
            }
            put32(at + in, v);
        }
    }
}

// The text of message k, as the file has it: with its place in it (whole) or without. *path: where
// it is, NULL when it says no place. (free is for who asks.)
static char *msg_text(const MirProgram *p, uint32_t k, int whole, const char **path, uint32_t *line,
                      uint32_t *col)
{
    const MirMsg *m = &p->msgs[k];
    *path = m->file == MIR_NO_PLACE ? NULL : p->where(m->file, m->at, line, col);
    char *text = some(strlen(m->what) + (*path ? strlen(*path) : 0) + 32, 1);
    if (*path && whole)
    {
        sprintf(text, "%s:%u:%u: %s\n", *path, *line, *col, m->what);
    }
    else
    {
        sprintf(text, *path ? " %s\n" : "%s", m->what);
    }
    return text;
}

// Do the pieces that write a place take less than the places written in each message? (Of a program
// with more than a few they do.) digits: the piece that writes a number is there anyway.
static int places_pay(const MirProgram *p, int digits)
{
    if (p->nmsgs > 16)
    {
        return 1;
    }
    Pool parts = {0}, whole = {0};
    for (uint32_t k = 0; k < p->nmsgs; k++)
    {
        const char *path;
        uint32_t line = 0, col = 0;
        char *a = msg_text(p, k, 0, &path, &line, &col), *b = msg_text(p, k, 1, &path, &line, &col);
        pooled(&parts, a), pooled(&whole, b);
        path ? pooled(&parts, path) : 0;
        free(a), free(b);
    }
    size_t place, number, one;
    house_piece(HOUSE_PLACE, &place), house_piece(HOUSE_UINT, &number), house_piece(HOUSE_CH, &one);
    const int pay = parts.bytes.len + place + (digits ? 0 : number + one) < whole.bytes.len;
    free(parts.bytes.data), free(parts.slot), free(whole.bytes.data), free(whole.slot);
    return pay;
}

// The messages and the names of the errors, after everything else.
static void tables_put(const MirProgram *p, const House *h, Bytes *b, Places *to)
{
    Pool texts = {0};
    const uint32_t msgs = h->trap || h->in[HOUSE_KEEP] ? p->nmsgs : 0;
    const uint32_t errors = h->in[HOUSE_ERR_NAME] ? p->nerrors : 0;
    const uint32_t at = (uint32_t)b->len, names = at + msgs * (uint32_t)sizeof(HouseMsg);
    const uint32_t first = names + errors * (uint32_t)sizeof(HouseError);
    more(b, first - at);
    to->msgs = BASE + (uint64_t)at, to->errors = BASE + (uint64_t)names;
    for (uint32_t k = 0; k < msgs; k++)
    {
        HouseMsg e = {.kind = p->kinds[k]};
        uint32_t line = 0, col = 0;
        const char *path;
        char *text = msg_text(p, k, !h->places, &path, &line, &col);
        e.what = BASE + first + pooled(&texts, text);
        if (path && h->places)
        {
            e.path = BASE + first + pooled(&texts, path);
            e.line = line, e.col = col & 0xffffff;
        }
        free(text);
        memcpy(b->data + at + k * sizeof(e), &e, sizeof(e));
    }
    for (uint32_t k = 0; k < errors; k++)
    {
        const MirError *m = &p->errors[k];
        char *text = some(m->len + 1, 1);
        memcpy(text, m->name, m->len);
        const HouseError e = {m->number, BASE + first + pooled(&texts, text), m->len};
        memcpy(b->data + names + k * sizeof(e), &e, sizeof(e));
        free(text);
    }
    add(b, texts.bytes.data ? texts.bytes.data : (const uint8_t *)"", texts.bytes.len);
    free(texts.bytes.data), free(texts.slot);
}

static uint8_t *file_of(const MirProgram *p, const DeliverHow *how, int checks, Tear *tear,
                        size_t *len, DeliverStats *stats, const char **why)
{
    Small s;
    if (!reached_only(p, checks, &s))
    {
        small_end(&s);
        *why = "a text that is not in the program's data";
        return NULL;
    }
    const MirProgram *q = &s.prog;
    ptime_mark("deliver: what is reached");

    // What it does, and with that who does it.
    House h = {0};
    uint8_t does[MIR__COUNT] = {0};
    size_t once = 0; // the frames of all, one of each
    for (uint32_t i = 0; i < q->nfuncs; i++)
    {
        for (uint32_t pc = 0; pc < q->funcs[i].len; pc++)
        {
            does[q->funcs[i].code[pc].op] = 1;
        }
        once += x64_frame_most(&q->funcs[i]);
    }
    uint8_t help[MIR__COUNT] = {0};
    for (int op = 0; op < MIR__COUNT; op++)
    {
        help[op] = house_does(&h, op) != HOUSE__COUNT;
    }
    const size_t margin =
        once + (size_t)q->nfuncs * (7 * 8 + UNDER) + PAGE; // (and what each pushes)
    const uint64_t bss = MEMORY + sizeof(HouseState),
                   frames = (bss + q->bss_len + 15) & ~(uint64_t)15;
    if (BASE + HEADERS + (uint64_t)q->data_len >= MEMORY || margin > INT32_MAX ||
        frames + once + margin > MEMORY_END || q->stack > MEMORY_END - frames - once - margin)
    {
        small_end(&s);
        *why = "a program with more memory than 1.5 GB";
        return NULL;
    }
    const X64Program with = {.run = (const void *)(uintptr_t)MEMORY,
                             .boundary = offsetof(HouseState, boundary),
                             .keep = offsetof(HouseState, keep),
                             .margin = (int32_t)margin,
                             .data = BASE + HEADERS,
                             .bss = bss,
                             .help = help,
                             .exact = how->small};
    Pieces *made = pieces_make(&with, q, tear);
    ptime_mark("deliver: code");
    if (!made)
    {
        small_end(&s);
        *why = "a function that machine code is not made of yet";
        return NULL;
    }
    const Piece *piece = pieces_of(made);
    if (!checks && !all_ask(q, piece))
    {
        pieces_end(made), small_end(&s);
        return file_of(p, how, 1, tear, len, stats, why);
    }
    int64_t stack = UNDER;
    uint64_t code = 0;
    uint8_t called[MIR__COUNT] = {0};
    for (uint32_t i = 0; i < q->nfuncs; i++)
    {
        stack += piece[i].stack, code += piece[i].size;
        for (uint32_t k = 0; k < piece[i].ncalls; k++)
        {
            const uint32_t fn = piece[i].calls[k].fn;
            called[fn & X64_HELP ? fn & ~X64_HELP : MIR_const] |= (fn & X64_HELP) != 0;
        }
    }
    const int back = does[MIR_callg] || does[MIR_callf];
    const int writes = called[MIR_wr_str] || called[MIR_wr_ch] || called[MIR_wr_byte] ||
                       called[MIR_wr_uint] || called[MIR_wr_int] || called[MIR_wr_bool];
    const int parts = called[MIR_trap_str] || called[MIR_hold_str];
    h.kept = does[MIR_callf] || called[MIR_hold] || called[MIR_hold_str] || called[MIR_raise];
    h.trap = h.kept   ? HOUSE_PTRAP_KEPT
             : back   ? parts ? HOUSE_PTRAP_BACK : HOUSE_TRAP_BACK
             : writes ? parts ? HOUSE_PTRAP_WRITTEN : HOUSE_TRAP_WRITTEN
             : parts  ? HOUSE_PTRAP
                      : HOUSE_TRAP;
    for (uint32_t k = 0; k < q->nmsgs; k++)
    {
        h.places |= q->msgs[k].file != MIR_NO_PLACE;
    }
    h.places = h.places && places_pay(q, called[MIR_wr_uint] || called[MIR_wr_int]);
    h.state = back;
    const int own = called[MIR_stack] || stack > CALLS_MOST;
    h.in[HOUSE_INT] = called[MIR_wr_int];       // (UINT asks for it)
    h.in[HOUSE_LAST_WRITTEN] = (uint8_t)writes; // (... and SYS)
    int stops = 0;
    for (int op = 0; op < MIR__COUNT; op++)
    {
        if (called[op])
        {
            const HousePiece does_it = house_does(&h, op);
            h.in[does_it] = 0;
            house_add(&h, does_it);
            stops |= names_msg(op);
        }
    }
    house_add(&h, HOUSE_EXIT);
    house_add(&h, HOUSE_MAIN);
    house_add(&h, HOUSE_FRAMES);
    h.in[HOUSE_LAST_WRITTEN] = 0;
    house_add(&h, writes ? HOUSE_LAST_WRITTEN : HOUSE_LAST);
    if (own)
    {
        house_add(&h, HOUSE_TOP);
    }
    if (q->init != NONE)
    {
        house_add(&h, HOUSE_INIT);
    }
    h.trap = stops ? h.trap : 0;

    // Every place.
    Bytes b = {0};
    more(&b, HEADERS);
    add(&b, q->data, q->data_len);
    const uint32_t house = (uint32_t)b.len;
    for (uint32_t k = 0; k < HOUSE__COUNT; k++)
    {
        size_t n;
        house_piece((HousePiece)k, &n);
        h.at[k] = (uint32_t)b.len;
        more(&b, h.in[k] ? n : 0);
    }
    const uint32_t text = (uint32_t)b.len;
    uint32_t *at = some(q->nfuncs, sizeof(uint32_t));
    if (b.len + code + (uint64_t)q->nmsgs * 512 >= MEMORY - BASE)
    {
        *why = "a program with more code than 250 MB";
        free(at), free(b.data), pieces_end(made), small_end(&s);
        return NULL;
    }
    for (uint32_t i = 0; i < q->nfuncs; i++)
    {
        at[i] = add(&b, piece[i].code, piece[i].size);
    }
    for (uint32_t i = 0; i < q->nfuncs; i++)
    {
        for (uint32_t k = 0; k < piece[i].ncalls; k++)
        {
            const X64Call *x = &piece[i].calls[k];
            const uint32_t here = at[i] + x->at + 4;
            const uint32_t goes =
                x->fn & X64_HELP ? h.at[house_does(&h, (int)(x->fn & ~X64_HELP))] : at[x->fn];
            put32(b.data + here - 4, goes - here);
        }
    }
    const uint32_t tables = (uint32_t)b.len;
    const uint64_t room = own ? q->stack + once + margin : (uint64_t)stack;
    Places to = {.frames = frames,
                 .top = (frames + room) & ~(uint64_t)15,
                 .state = MEMORY,
                 .init = q->init == NONE ? 0 : at[q->init],
                 .entry = at[q->entry]};
    tables_put(q, &h, &b, &to);
    house_put(&h, &b, &to);
    headers(&b, 3, (uint32_t)b.len, house, to.top + 16 - MEMORY);
    *stats = (DeliverStats){.bytes = (uint32_t)b.len,
                            .headers = HEADERS,
                            .data = q->data_len,
                            .house = text - house,
                            .code = tables - text,
                            .tables = (uint32_t)b.len - tables,
                            .funcs = q->nfuncs,
                            .of = p->nfuncs,
                            .msgs = h.trap ? q->nmsgs : 0};
    *len = b.len;
    free(at), pieces_end(made), small_end(&s);
    ptime_mark("deliver: places");
    return b.data;
}

// ---- a program that ran already -----------------------------------------------------------------

typedef struct
{
    Bytes bytes;
    size_t most;
    int over;
} Wrote;

static void wrote(void *ctx, const uint8_t *bytes, size_t n)
{
    Wrote *w = ctx;
    w->over |= n > w->most - w->bytes.len;
    if (!w->over)
    {
        add(&w->bytes, bytes, n);
    }
}

// The code that writes n bytes to fd. The address of the bytes is for who knows it: where it goes.
static uint32_t writes_put(Bytes *b, uint32_t n, uint8_t fd)
{
    // push fd; pop rdi; mov esi, the bytes
    const uint8_t start[] = {0x6a, fd, 0x5f, 0xbe}, small[] = {0x6a, (uint8_t)n, 0x5a},
                  big[] = {0xba};
    // 1: push 1; pop rax; syscall; test rax, rax; jle 2f; add rsi, rax; sub rdx, rax; jnz 1b; 2:
    static const uint8_t again[] = {0x6a, 1,    0x58, 0x0f, 0x05, 0x48, 0x85, 0xc0, 0x7e,
                                    8,    0x48, 0x01, 0xc6, 0x48, 0x29, 0xc2, 0x75, 0xee};
    add(b, start, sizeof(start));
    const uint32_t field = (uint32_t)b->len;
    more(b, 4);
    if (n < 128) // edx: how many
    {
        add(b, small, sizeof(small));
    }
    else
    {
        add(b, big, sizeof(big));
        put32(more(b, 4), n);
    }
    add(b, again, sizeof(again));
    return field;
}

// When it asks nothing of the system and ends in few steps, what it writes is known, and how it
// ends: the file that writes that and ends so, when it is not bigger than `most` bytes.
static uint8_t *file_that_says(const MirProgram *p, const DeliverHow *how, size_t most, size_t *len,
                               DeliverStats *stats)
{
    MirVm vm;
    Wrote w = {.most = most};
    mir_vm_init(&vm, p, how->steps, how->depth, (size_t)16 << 20);
    vm.out = wrote, vm.out_ctx = &w;
    int64_t r = 0;
    const int stopped = (p->init != NONE && mir_vm_run(&vm, p->init, NULL, 0, &r)) ||
                        mir_vm_run(&vm, p->entry, NULL, 0, &r);
    const char *why = !stopped ? "" : vm.trap_dyn ? vm.trap_text : mir_msg_text(p, vm.trap_msg);
    const uint32_t n = (uint32_t)w.bytes.len, first = HEADERS - PART, nwhy = (uint32_t)strlen(why);
    if (w.over || (stopped && vm.stop != MVM_TRAP) || nwhy + 1 >= sizeof(vm.trap_text))
    {
        free(w.bytes.data);
        return NULL;
    }
    Bytes b = {0};
    more(&b, first);
    const uint32_t out = n ? writes_put(&b, n, 1) : 0, err = nwhy ? writes_put(&b, nwhy, 2) : 0;
    const uint8_t status = stopped ? 1 : (uint8_t)r;
    const uint8_t zero[] = {0x31, 0xff}, few[] = {0x6a, status, 0x5f},
                  any[] = {0xbf, status, 0, 0, 0};
    status > 127 ? add(&b, any, sizeof(any)) // edi
    : status     ? add(&b, few, sizeof(few))
                 : add(&b, zero, sizeof(zero));
    static const uint8_t end[] = {0x31, 0xc0, 0xb0,
                                  231,  0x0f, 0x05}; // xor eax, eax; mov al, 231; syscall
    add(&b, end, sizeof(end));
    const uint32_t code = (uint32_t)b.len - first;
    if (n)
    {
        put32(b.data + out, BASE + b.len);
        add(&b, w.bytes.data, n);
    }
    if (nwhy)
    {
        put32(b.data + err, BASE + b.len);
        add(&b, why, nwhy);
    }
    free(w.bytes.data);
    if (b.len > most)
    {
        free(b.data);
        return NULL;
    }
    headers(&b, 2, (uint32_t)b.len, first, 0);
    *stats = (DeliverStats){.bytes = (uint32_t)b.len,
                            .headers = first,
                            .data = n + nwhy,
                            .code = code,
                            .of = p->nfuncs,
                            .ran = 1};
    *len = b.len;
    return b.data;
}

uint8_t *deliver_make(const MirProgram *p, const DeliverHow *how, Tear *tear, size_t *len,
                      DeliverStats *stats, const char **why)
{
    size_t n;
    if (!house_piece(HOUSE_EXIT, &n))
    {
        *why = "a file for this machine";
        return NULL;
    }
    uint8_t *file = file_of(p, how, 0, tear, len, stats, why);
    // (The interpreter knows of no stack that the project says is small.)
    if (file && how->steps && p->stack >= MIR_STACK)
    {
        uint8_t *says = file_that_says(p, how, *len, len, stats);
        ptime_mark("deliver: run");
        if (says)
        {
            free(file);
            return says;
        }
    }
    return file;
}

int deliver_write(const char *path, const uint8_t *bytes, size_t len, const char **why)
{
    struct stat is;
    if (!stat(path, &is) && !S_ISREG(is.st_mode))
    {
        *why = "it is not a file";
        return 0;
    }
    char *beside = some(strlen(path) + 32, 1);
    sprintf(beside, "%s.%ld.new", path, (long)getpid());
    const int fd = open(beside, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0777); // (less the umask)
    size_t at = 0;
    while (fd >= 0 && at < len)
    {
        const ssize_t n = write(fd, bytes + at, len - at);
        if (n <= 0)
        {
            break;
        }
        at += (size_t)n;
    }
    const int good = fd >= 0 && at == len && !close(fd) && !rename(beside, path);
    if (!good)
    {
        *why = strerror(errno);
        if (fd >= 0)
        {
            unlink(beside);
        }
    }
    free(beside);
    return good;
}
