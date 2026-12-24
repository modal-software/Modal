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

typedef struct
{
    uint32_t n;
    uint32_t at[];
} Lines;
static _Atomic(Lines *) lines_made[MAX_FILES];

void diag_edited(uint32_t file, const TextSpan *spans, uint32_t n)
{
    files[file].spans = spans, files[file].nspans = n;
    free(atomic_exchange(&lines_made[file], NULL)); // (they are of the text before)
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

static _Thread_local DiagKept *kept;

// The parts of a file's text, in order (one, when it was not edited).
static uint32_t parts_of(uint32_t file, const TextSpan **parts, TextSpan *whole)
{
    *whole = (TextSpan){0, (uint32_t)files[file].len};
    *parts = files[file].nspans ? files[file].spans : whole;
    return files[file].nspans ? files[file].nspans : 1;
}

// Where each line of a file starts (in the text as it reads now), made the first time a place in it is asked
// for. Two threads may make it at once: both are the same, and the one that comes second gives its own up.
static const Lines *lines_of(uint32_t file)
{
    Lines *l = atomic_load_explicit(&lines_made[file], memory_order_acquire);
    if (l)
    {
        return l;
    }
    TextSpan whole;
    const TextSpan *parts;
    uint32_t nparts = parts_of(file, &parts, &whole), n = 1;
    for (int put = 0; put < 2; put++)
    {
        uint32_t before = 0;
        for (uint32_t k = 0; k < nparts; k++)
        {
            const char *from = files[file].src + parts[k].from, *end = files[file].src + parts[k].to;
            for (const char *p = from; p < end && (p = memchr(p, '\n', (size_t)(end - p))); p++)
            {
                if (put)
                {
                    l->at[l->n++] = before + (uint32_t)(p - from) + 1;
                }
                n += !put;
            }
            before += parts[k].to - parts[k].from;
        }
        if (!put)
        {
            l = malloc(sizeof(Lines) + n * sizeof(uint32_t));
            if (!l)
            {
                fprintf(stderr, "modal: no memory for the lines of %s\n", files[file].name);
                exit(70);
            }
            l->n = 1;
            l->at[0] = 0;
        }
    }
    Lines *first = NULL;
    if (!atomic_compare_exchange_strong_explicit(&lines_made[file], &first, l, memory_order_acq_rel, memory_order_acquire))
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
    if (kept)
    {
        kept->lines = 1;
    }
    const Lines *l = lines_of(file);
    uint32_t place = diag_place(file, offset), at = line_in(l, place);
    *line = at + 1;
    *col = place - l->at[at] + 1;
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
    TextSpan whole;
    const TextSpan *parts;
    uint32_t nparts = parts_of(at->file, &parts, &whole), before = 0;
    uint32_t start = lines_of(at->file)->at[line - 1];
    fprintf(stderr, "%4u | ", line);
    for (uint32_t k = 0, ended = 0; k < nparts && !ended; k++)
    {
        uint32_t n = parts[k].to - parts[k].from;
        if (before + n > start)
        {
            uint32_t skip = start > before ? start - before : 0;
            const char *p = files[at->file].src + parts[k].from + skip, *nl = memchr(p, '\n', n - skip);
            fwrite(p, 1, nl ? (size_t)(nl - p) : n - skip, stderr);
            ended = nl != NULL;
        }
        before += n;
    }
    fprintf(stderr, "\n     | %*s^\n", (int)(col - 1), "");
}

static _Thread_local int hush, hushed;

int diag_hush(int on)
{
    int n = hushed;
    hush = on;
    hushed = 0;
    return n;
}

void diag_keep(DiagKept *k)
{
    kept = k;
}

int diag_keeping(void)
{
    return kept != NULL;
}

void diag_reset(void)
{
    first_status = reported = 0;
}

static void keep(const Diag *d)
{
    Diag x = *d;
    for (int i = 0; i < DIAG_MAX_ARGS; i++) // (many are written in a buffer that is used again)
    {
        x.args[i] = d->args[i] ? strcpy(region_alloc(kept->region, strlen(d->args[i]) + 1, 1), d->args[i]) : NULL;
    }
    VEC_PUSH(kept->region, &kept->said, x);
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
    if (kept)
    {
        keep(d);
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
