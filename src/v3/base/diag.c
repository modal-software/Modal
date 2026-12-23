// diag.c (v3): see diag.h.
#include "v3/base/diag.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct
{
    const char *name;
    int status;
    const char *text;
} diag_table[DIAG__COUNT] = {
#define DIAG(name, status, text) {#name, status, text},
#include "v3/defs/diag.def"
#undef DIAG
};

#define MAX_FILES 4096
static struct
{
    const char *name;
    const char *src;
    size_t len;
    const TextSpan *spans; // (NULL: all of it, as it is)
    uint32_t nspans;
} files[MAX_FILES];
static uint32_t nfiles;

int diag_warnings;
static int first_status;
static int reported;

uint32_t diag_add_file(const char *name, const char *src, size_t len)
{
    if (nfiles == MAX_FILES)
    {
        fprintf(stderr, "modal: too many source files\n");
        return 0;
    }
    files[nfiles].name = name;
    files[nfiles].src = src;
    files[nfiles].len = len;
    return nfiles++;
}

void diag_edited(uint32_t file, const char *src, size_t len, const TextSpan *spans, uint32_t n)
{
    files[file].src = src, files[file].len = len;
    files[file].spans = spans, files[file].nspans = n;
}

uint32_t diag_place(uint32_t file, uint32_t offset)
{
    uint32_t before = 0;
    for (uint32_t k = 0; k < files[file].nspans; k++)
    {
        const TextSpan *s = &files[file].spans[k];
        if (offset >= s->from && offset < s->to)
        {
            return before + offset - s->from;
        }
        before += s->to - s->from;
    }
    return files[file].nspans ? before : offset;
}

// Where each line of a file starts, made the first time a place in it is asked for. Two threads may
// make it at once: both are the same, and the one that comes second gives its own up.
typedef struct
{
    uint32_t n;
    uint32_t at[];
} Lines;

static const Lines *lines_of(uint32_t file)
{
    static _Atomic(Lines *) made[MAX_FILES];
    Lines *l = atomic_load_explicit(&made[file], memory_order_acquire);
    if (l)
    {
        return l;
    }
    const char *src = files[file].src, *end = src + files[file].len;
    uint32_t n = 1;
    for (const char *p = src; p < end && (p = memchr(p, '\n', (size_t)(end - p))); p++)
    {
        n++;
    }
    l = malloc(sizeof(Lines) + n * sizeof(uint32_t));
    if (!l)
    {
        fprintf(stderr, "modal: no memory for the lines of %s\n", files[file].name);
        exit(70);
    }
    l->n = 1;
    l->at[0] = 0;
    for (const char *p = src; p < end && (p = memchr(p, '\n', (size_t)(end - p))); p++)
    {
        l->at[l->n++] = (uint32_t)(p - src) + 1;
    }
    Lines *first = NULL;
    if (!atomic_compare_exchange_strong_explicit(&made[file], &first, l, memory_order_acq_rel, memory_order_acquire))
    {
        free(l);
        return first;
    }
    return l;
}

// The place in l->at of the line an offset is in.
static uint32_t line_in(const Lines *l, uint32_t offset)
{
    // (no jump depends on what is compared: the processor cannot guess it, half the times it is wrong)
    const uint32_t *lo = l->at;
    for (uint32_t n = l->n; n > 1;)
    {
        uint32_t half = n / 2;
        lo = lo[half] <= offset ? lo + half : lo;
        n -= half;
    }
    return (uint32_t)(lo - l->at);
}

void diag_position(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col)
{
    const Lines *l = lines_of(file);
    uint32_t at = line_in(l, offset);
    *line = at + 1;
    *col = offset - l->at[at] + 1;
    uint32_t before = 0;
    for (uint32_t k = 0; k < files[file].nspans; k++)
    {
        const TextSpan *s = &files[file].spans[k];
        uint32_t first = line_in(l, s->from);
        if (offset >= s->from && offset < s->to)
        {
            *line = before + at - first + 1;
            return;
        }
        before += line_in(l, s->to) - first;
    }
}

const char *diag_where(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col)
{
    diag_position(file, offset, line, col);
    return files[file].name;
}

static void print_text(const Diag *d)
{
    const char *t = diag_table[d->code].text;
    for (; *t; t++)
    {
        if (t[0] == '{' && t[1] >= '0' && t[1] < '0' + DIAG_MAX_ARGS && t[2] == '}')
        {
            const char *a = d->args[t[1] - '0'];
            fputs(a ? a : "?", stderr);
            t += 2;
            continue;
        }
        fputc(*t, stderr);
    }
}

// The line of the source the span starts on, and a caret under its first byte.
static void print_context(const Span *at, uint32_t line, uint32_t col)
{
    const char *src = files[at->file].src;
    uint32_t start = at->start - (col - 1), end = at->start;
    while (end < files[at->file].len && src[end] != '\n')
    {
        end++;
    }
    fprintf(stderr, "%4u | %.*s\n     | %*s^\n", line, (int)(end - start), src + start,
            (int)(col - 1), "");
}

static _Thread_local int hush, hushed;

int diag_hush(int on)
{
    int n = hushed;
    hush = on;
    hushed = 0;
    return n;
}

void diag_report(const Diag *d)
{
    int warning = diag_table[d->code].status == 0;
    if (warning && !diag_warnings)
    {
        return;
    }
    if (hush)
    {
        hushed++;
        return;
    }
    if (d->at.end)
    {
        uint32_t line, col;
        diag_position(d->at.file, d->at.start, &line, &col);
        fprintf(stderr, "\n%s [%s:%u:%u]: ", warning ? "warning" : "error", files[d->at.file].name,
                line, col);
        print_text(d);
        fputc('\n', stderr);
        print_context(&d->at, line, col);
    }
    else
    {
        fputs(warning ? "warning: " : "error: ", stderr);
        print_text(d);
        fputc('\n', stderr);
    }
    if (warning)
    {
        return;
    }
    if (!reported++)
    {
        first_status = diag_table[d->code].status;
    }
}

int diag_is_warning(DiagCode code)
{
    return diag_table[code].status == 0;
}

int diag_status(void)
{
    return first_status;
}

int diag_count(void)
{
    return reported;
}
