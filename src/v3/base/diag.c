// diag.c (v3): see diag.h.
#include "v3/base/diag.h"

#include <stdio.h>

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

void diag_position(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col)
{
    const char *src = files[file].src;
    uint32_t l = 1, line_start = 0;
    for (uint32_t i = 0; i < offset && i < files[file].len; i++)
    {
        if (src[i] == '\n')
        {
            l++;
            line_start = i + 1;
        }
    }
    *line = l;
    *col = offset - line_start + 1;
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

void diag_report(const Diag *d)
{
    int warning = diag_table[d->code].status == 0;
    if (warning && !diag_warnings)
    {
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
