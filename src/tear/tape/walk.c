// walk.c: see walk.h.
#include "tear/tape/walk.h"
#include "tear/tape/lanes.h"

#include <string.h>

typedef struct Chunk Chunk;
struct Chunk
{
    Chunk *before, *after;
    size_t used, size;
    _Alignas(16) char at[];
};

typedef struct
{
    TearAt *a;
    TearWalk *w;
    Chunk *top; // the frames of the calls, one on another
} Walk;

static void *push(Walk *k, size_t size)
{
    size = (size + 15) & ~(size_t)15;
    while (k->top->size - k->top->used < size)
    {
        if (!k->top->after)
        {
            size_t more = k->top->size * 2 > size ? k->top->size * 2 : size;
            Chunk *c = tear_temp_bytes(k->a, sizeof *c + more, 16);
            *c = (Chunk){.before = k->top, .size = more};
            k->top->after = c;
        }
        k->top = k->top->after;
        k->top->used = 0;
    }
    k->top->used += size;
    return k->top->at + k->top->used - size;
}

static int64_t read_at(int ty, const char *p)
{
    int64_t v = 0;
    memcpy(&v, p, tear_bits[ty] / 8);
    return tear_fit(ty, v);
}

typedef struct
{
    const TearTape *t;
    int64_t *val, *var;
    char **area;
} At;

static char *place_at(Walk *k, const At *f, TearRef r, int writes)
{
    if (!ref_is_place(r))
    {
        return (char *)(intptr_t)(ref_is_var(r) ? f->var[r & ~REF_VAR] : f->val[r]);
    }
    return r & REF_FRAME ? f->area[r & REF_MASK] : k->w->data(k->w->ctx, r & REF_MASK, writes);
}

// The elements of a LANES, one at a time.
static int lanes(Walk *k, const At *f, const TearLine *d, int64_t *sum)
{
    const TearLine *l = d - d->a;
    int64_t v[LANES_MOST] = {0};
    char *at[LANES_MOST] = {0};
    uint64_t all = 0;
    for (uint32_t q = 0; q < d->a; q++)
    {
        if (l[q].cc == OP_LOADX || l[q].cc == OP_STOREX)
        {
            at[q] = place_at(k, f, line_high(&l[q]), l[q].cc == OP_STOREX);
            if (!at[q])
            {
                return 0;
            }
            at[q] += line_low(&l[q]);
        }
    }
    for (int64_t i = 0; i < d->b; i++)
    {
        for (uint32_t q = 0; q < d->a; q++)
        {
            int64_t a = l[q].a < LANES_MOST ? v[l[q].a] : 0, b = l[q].b;
            if (!l[q].imm)
            {
                b = v[b];
            }
            switch (l[q].cc)
            {
            case OP_CONST:
                break;
            case OP_PARAM:
                b = ref_is_var(l[q].a) ? f->var[l[q].a & ~REF_VAR] : f->val[l[q].a];
                break;
            case OP_LOADX:
                b = read_at(l[q].ty, at[q] + i * 4);
                break;
            case OP_STOREX:
                memcpy(at[q] + i * 4, &a, 4);
                break;
            case OP_EQ:
            case OP_GT: // (with a sign, whatever the lines were)
                b = -tear_value(l[q].cc, TY_I32, (int32_t)a, (int32_t)b);
                break;
            case OP_CSET:
                b = b ? a : 0;
                break;
            case OP_JF:
                b = b ? 0 : a;
                break;
            default:
                b = tear_value(l[q].cc, l[q].ty, tear_fit(l[q].ty, a), tear_fit(l[q].ty, b));
            }
            v[q] = b;
        }
        int64_t one = v[d->a - 1];
        all += d->cc ? (uint64_t)(int64_t)(int32_t)one : (uint64_t)(uint32_t)one;
    }
    *sum = tear_fit(d->ty, (int64_t)all);
    return 1;
}

static int stopped(Walk *k, WalkEnd end, const TearLine *line, uint64_t who)
{
    k->w->end = end;
    k->w->line = line;
    k->w->in = who;
    return 0;
}

static int run(Walk *k, const TearTape *t, uint64_t who, const int64_t *arg, int64_t *gives,
               uint32_t depth)
{
    TearWalk *w = k->w;
    if (depth >= w->calls)
    {
        return stopped(k, WALK_DEEP, t->line, who);
    }
    Chunk *top = k->top;
    size_t used = top->used;
    At f = {t, push(k, t->n * 8ul), push(k, t->nvar * 8ul), push(k, t->narea * sizeof(char *))};
    int64_t *now = push(k, t->given * 8ul + 8);
    uint32_t *label = push(k, t->nlabel * 4ul);
    for (uint32_t i = 0; i < t->narea; i++)
    {
        f.area[i] = push(k, t->area[i]);
    }
    for (uint32_t i = 0; i < t->n; i++)
    {
        if (t->line[i].op == OP_LABEL)
        {
            label[t->line[i].a] = i;
        }
    }
    for (uint32_t i = 0; i < t->params; i++)
    {
        f.val[i] = arg[i];
    }
#define REF(r) (ref_is_var(r) ? f.var[(r) & ~REF_VAR] : f.val[r])
#define B(d) ((d)->imm ? (d)->b : REF(line_low(d)))
    const TearLine *cmp = NULL;
    for (uint32_t i = 0;; i++)
    {
        const TearLine *d = &t->line[i];
        char *at;
        if (!w->lines--)
        {
            w->lines = 0;
            return stopped(k, WALK_LONG, d, who);
        }
        switch (d->op)
        {
        case OP_CONST:
            f.val[i] = d->b;
            break;
        case OP_LOAD:
        case OP_LOADX:
            at = place_at(k, &f, d->op == OP_LOAD ? d->a : line_low(d), 0);
            if (!at)
            {
                return stopped(k, WALK_CANNOT, d, who);
            }
            at += d->op == OP_LOAD
                      ? d->b
                      : (int64_t)(int32_t)line_high(d) + REF(d->a) * (tear_bits[d->ty] / 8);
            f.val[i] = read_at(d->ty, at);
            break;
        case OP_STORE:
        case OP_STOREX:
        {
            at = place_at(k, &f, d->op == OP_STORE ? d->a : line_high(d), 1);
            if (!at)
            {
                return stopped(k, WALK_CANNOT, d, who);
            }
            at += d->op == OP_STORE ? (int32_t)line_high(d) : REF(d->a) * (tear_bits[d->ty] / 8);
            int64_t v = d->imm ? (int32_t)line_low(d) : REF(line_low(d));
            memcpy(at, &v, tear_bits[d->ty] / 8);
            break;
        }
        case OP_ADDR:
            at = place_at(k, &f, d->a, 1);
            if (!at)
            {
                return stopped(k, WALK_CANNOT, d, who);
            }
            f.val[i] = (intptr_t)(at + d->b);
            break;
        case OP_TEXT:
            f.val[i] = (intptr_t)(t->text + d->a);
            break;
        case OP_BOUND:
            if ((uint64_t)REF(d->a) >= (uint64_t)B(d))
            {
                return stopped(k, WALK_STOPPED, d + 1, who);
            }
            break;
        case OP_SET:
            f.var[d->a] = B(d);
            break;
        case OP_CMP:
            cmp = d;
            break;
        case OP_JF:
            if (!tear_value(d->cc, cmp->ty, REF(cmp->a), B(cmp)))
            {
                i = label[d->a];
            }
            break;
        case OP_CSET:
            // (a CSET may write what the comparison read: all of them ask what was before)
            if (d[-1].op == OP_CMP)
            {
                now[0] = tear_value(d->cc, cmp->ty, REF(cmp->a), B(cmp));
            }
            if (now[0])
            {
                f.var[d->a & ~REF_VAR] = REF(line_low(d));
            }
            break;
        case OP_JUMP:
            i = label[d->a];
            break;
        case OP_NEXT:
            if (f.var[d->a] + d->cc != B(d))
            {
                f.var[d->a] = tear_fit(d->ty, f.var[d->a] + 1);
                break;
            }
            while (t->line[i].op != OP_BACK)
            {
                i++;
            }
            break;
        case OP_BACK:
            i = d->a;
            break;
        case OP_ZERO:
            memset(f.area[d->a & REF_MASK], 0, (size_t)d->b);
            break;
        case OP_LANES:
            if (!lanes(k, &f, d, &f.val[i]))
            {
                return stopped(k, WALK_CANNOT, d, who);
            }
            w->lines -= w->lines < (uint64_t)d->b ? w->lines : (uint64_t)d->b;
            break;
        case OP_AGAIN:
        {
            for (uint32_t q = 0; q < d->a; q++)
            {
                const TearLine *g = d - d->a + q;
                now[q] = B(g);
            }
            memcpy(f.val, now, d->a * 8ul);
            i = t->params - 1;
            break;
        }
        case OP_CALL:
        case OP_WAIT:
        {
            const TearTape *to = w->tape(w->ctx, (uint64_t)d->b);
            if (!to)
            {
                return stopped(k, WALK_CANNOT, d, who);
            }
            for (uint32_t q = 0; q < d->a; q++)
            {
                const TearLine *g = d - d->a + q;
                now[q] = B(g);
            }
            if (!run(k, to, (uint64_t)d->b, now, &f.val[i], depth + 1))
            {
                return 0;
            }
            break;
        }
        case OP_RET:
            *gives = d->cc ? B(d) : 0;
            k->top = top;
            top->used = used;
            return 1;
        case OP_SYSCALL:
        case OP_FUNC:
            return stopped(k, WALK_CANNOT, d, who);
        default:
            if (d->op < OP_PURE)
            {
                int64_t b = B(d);
                if (d->op == OP_DIV && !b)
                {
                    return stopped(k, WALK_STOPPED, d + 1, who);
                }
                f.val[i] = tear_value(d->op, d->ty, REF(d->a), b);
            }
        }
    }
#undef REF
#undef B
}

WalkEnd tear_walk(TearAt *a, TearWalk *w, const TearTape *t, const int64_t *arg)
{
    Chunk *first = tear_temp_bytes(a, sizeof *first + 4096, 16);
    *first = (Chunk){.size = 4096};
    Walk k = {a, w, first};
    w->end = WALK_DONE;
    run(&k, t, WALK_FIRST, arg, &w->value, 0);
    return w->end;
}
