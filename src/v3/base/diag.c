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

static int first_status;
static int reported;

void diag_report(const Diag *d)
{
    const char *t = diag_table[d->code].text;
    fputs("error: ", stderr);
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
    fputc('\n', stderr);
    if (!reported++)
    {
        first_status = diag_table[d->code].status;
    }
}

int diag_status(void)
{
    return first_status;
}

int diag_count(void)
{
    return reported;
}
