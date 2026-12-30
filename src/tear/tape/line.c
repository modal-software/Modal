// line.c: see line.h. What is known of every kind of line, from the two tables.
#include "tear/tape/line.h"
#include "tear/work/strand.h"

#include <stdio.h>
#include <string.h>

const uint8_t tear_bits[] = {
#define T(name, bits, sign) bits,
    TEAR_TYPES(T)
#undef T
};
const uint8_t tear_signed[] = {
#define T(name, bits, sign) sign,
    TEAR_TYPES(T)
#undef T
};
const char *const tear_type_name[] = {"nil", "bool", "u8",  "u16", "u32",
                                      "u64", "i8",   "i16", "i32", "i64"};

const char *const tear_op_name[] = {
#define P(name, commutes, value) #name,
    TEAR_PURE(P)
#undef P
#define L(name, reads) #name,
        TEAR_LINES(L)
#undef L
};
const uint8_t tear_reads[] = {
#define P(name, commutes, value) READS_A | READS_B,
    TEAR_PURE(P)
#undef P
#define L(name, reads) reads,
        TEAR_LINES(L)
#undef L
};
const uint8_t tear_commutes[] = {
#define P(name, commutes, value) commutes,
    TEAR_PURE(P)
#undef P
};

int64_t tear_fit(int ty, int64_t v)
{
    int s = 64 - tear_bits[ty];
    if (ty == TY_NIL)
    {
        return 0;
    }
    return tear_signed[ty] ? (int64_t)((uint64_t)v << s) >> s : (int64_t)((uint64_t)v << s >> s);
}

int64_t tear_value(int op, int ty, int64_t A, int64_t B)
{
    int S = tear_signed[ty];
    switch (op)
    {
#define P(name, commutes, value)                                                                   \
    case OP_##name:                                                                                \
        return op >= OP_EQ ? (value) : tear_fit(ty, (value));
        TEAR_PURE(P)
#undef P
    }
    return 0;
}

int tear_flip(int cc)
{
    return cc == OP_LT   ? OP_GT
           : cc == OP_GT ? OP_LT
           : cc == OP_LE ? OP_GE
           : cc == OP_GE ? OP_LE
                         : cc;
}

int tear_negate(int cc)
{
    static const uint8_t other[] = {[OP_EQ] = OP_NE, [OP_NE] = OP_EQ, [OP_LT] = OP_GE,
                                    [OP_GE] = OP_LT, [OP_LE] = OP_GT, [OP_GT] = OP_LE};
    return other[cc];
}

int tear_refs(TearLine *d, uint32_t *at[3])
{
    int n = 0;
    uint8_t reads = tear_reads[d->op];
    uint32_t *half = (uint32_t *)(void *)&d->b;
    if (d->op == OP_LANE) // (lanes.c: a value from outside; the others count LANE lines)
    {
        reads = d->cc == OP_PARAM ? READS_A : 0;
    }
    if (d->op == OP_RET && !d->cc)
    {
        reads = 0;
    }
    if ((reads & READS_A) && !ref_is_place(d->a))
    {
        at[n++] = &d->a;
    }
    if (((reads & READS_LOW) || ((reads & READS_B) && !d->imm)) && !ref_is_place(half[0]))
    {
        at[n++] = &half[0];
    }
    if ((reads & READS_HIGH) && !ref_is_place(half[1]))
    {
        at[n++] = &half[1];
    }
    return n;
}

// What memory a line reads or writes: its place, and from where to where in it.
typedef struct
{
    TearRef place;
    int64_t from, to; // (to INT64_MAX: anywhere)
} Span;

static Span span_of(const TearLine *d)
{
    int size = tear_bits[d->ty] / 8;
    switch (d->op)
    {
    case OP_LOAD:
        return (Span){d->a, d->b, d->b + size};
    case OP_STORE:
        return (Span){d->a, (int32_t)line_high(d), (int32_t)line_high(d) + size};
    case OP_LOADX:
        return (Span){line_low(d), INT64_MIN, INT64_MAX};
    case OP_STOREX:
    case OP_LANE:
        return (Span){line_high(d), INT64_MIN, INT64_MAX};
    }
    return (Span){d->a, INT64_MIN, INT64_MAX};
}

int tear_spoils(const TearTape *t, const TearLine *w, const TearLine *r)
{
    Span read = span_of(r), wrote;
    int hidden = ref_is_place(read.place) && (read.place & REF_FRAME) && !t->escapes;
    switch (w->op)
    {
    case OP_CALL:
    case OP_SYSCALL:
    case OP_WAIT:
        return !hidden;
    case OP_LANE:
        if (w->cc != OP_STOREX)
        {
            return 0;
        }
        break;
    case OP_STORE:
    case OP_STOREX:
    case OP_ZERO:
        break;
    default:
        return 0;
    }
    wrote = span_of(w);
    if (wrote.place == read.place)
    {
        return wrote.from < read.to && read.from < wrote.to;
    }
    if (ref_is_place(wrote.place))
    {
        return !ref_is_place(read.place) && (!(wrote.place & REF_FRAME) || t->escapes);
    }
    return !hidden;
}

TearTape *tear_tape_keep(TearAt *a, const TearTape *t)
{
    TearTape *k = TEAR_KEEP(a, TearTape, 1);
    *k = *t;
#define COPY(T, field, count)                                                                      \
    k->field = TEAR_KEEP(a, T, (count) + 1);                                                       \
    if (count)                                                                                     \
    {                                                                                              \
        memcpy(k->field, t->field, sizeof(T) * (count));                                           \
    }
    COPY(TearLine, line, t->n);
    COPY(uint32_t, weight, t->n);
    COPY(TearVar, var, t->nvar);
    COPY(uint32_t, call, t->ncall);
    COPY(uint32_t, area, t->narea);
    COPY(char, text, t->ntext);
#undef COPY
    return k;
}

int tear_tape_same(const TearTape *a, const TearTape *b)
{
    return a->n == b->n && a->nvar == b->nvar && a->narea == b->narea && a->ntext == b->ntext &&
           a->ret == b->ret && !memcmp(a->line, b->line, a->n * sizeof *a->line) &&
           !memcmp(a->text, b->text, a->ntext);
}

static void show_ref(TearRef r, FILE *o)
{
    fprintf(o, "%s%u",
            ref_is_var(r)   ? "v"
            : r & REF_DATA  ? "data"
            : r & REF_FRAME ? "frame"
                            : "",
            ref_is_var(r) || ref_is_place(r) ? r & REF_MASK : r);
}

void tear_tape_show(const TearTape *t, void *file)
{
    FILE *o = file;
    for (uint32_t i = 0; i < t->n; i++)
    {
        const TearLine *d = &t->line[i];
        uint8_t reads = tear_reads[d->op];
        fprintf(o, "%5u  %-7s %-4s ", i, tear_op_name[d->op], d->ty ? tear_type_name[d->ty] : "");
        if (d->op == OP_JF || d->op == OP_CSET || d->op == OP_LANE)
        {
            fprintf(o, "%s ", tear_op_name[d->cc]);
        }
        else if (d->cc)
        {
            fprintf(o, "(%u) ", d->cc);
        }
        if (reads & READS_A)
        {
            show_ref(d->a, o);
        }
        else
        {
            fprintf(o, "%u", d->a);
        }
        fputs(", ", o);
        if ((reads & READS_LOW) || ((reads & READS_B) && !d->imm))
        {
            show_ref(line_low(d), o);
        }
        else if (d->op == OP_STORE || d->op == OP_STOREX || d->op == OP_SITE || d->op == OP_LANE)
        {
            fprintf(o, "#%d", (int32_t)line_low(d));
        }
        else if (d->op != OP_CALL)
        {
            fprintf(o, "#%lld", (long long)d->b);
        }
        if (reads & READS_HIGH || d->op == OP_LANE)
        {
            fputs(" at ", o);
            show_ref(line_high(d), o);
        }
        else if (line_high(d) && (d->op == OP_STORE || d->op == OP_LOADX || d->op == OP_SITE))
        {
            fprintf(o, " +%d", (int32_t)line_high(d));
        }
        fputc('\n', o);
    }
}
