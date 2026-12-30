// read.c: what every part of the reading uses: words, names and messages.
#include "v4/body/read.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static _Noreturn void ended(Reader *r, uint32_t at, int unsupported, const char *text)
{
    Fault *f = TEAR_KEEP(r->at, Fault, 1);
    char *t = text ? strcpy(TEAR_KEEP(r->at, char, strlen(text) + 1), text) : NULL;
    *f = (Fault){at, unsupported, t};
    r->fault = f;
    longjmp(r->out, 1);
}

void read_wrong(Reader *r, uint32_t at, const char *text, ...)
{
    char b[512];
    va_list l;
    va_start(l, text);
    vsnprintf(b, sizeof b, text, l);
    va_end(l);
    ended(r, at, 0, b);
}

void read_not_yet(Reader *r, const char *what)
{
    ended(r, r->s.at, 1, what);
}

void read_leave(Reader *r)
{
    ended(r, 0, 0, NULL);
}

void read_deeper(Reader *r)
{
    if (++r->deep > READ_DEEP)
    {
        read_not_yet(r, "more than 2000 levels, one inside the other");
    }
}

int read_accept(Reader *r, uint32_t kind)
{
    if (r->s.kind != kind)
    {
        return 0;
    }
    scan_next(&r->s);
    return 1;
}

void read_expect(Reader *r, uint32_t kind)
{
    if (!read_accept(r, kind))
    {
        read_not_yet(r, "what is written here");
    }
}

// ---- names --------------------------------------------------------------------------------------

const Name *read_name(const Reader *r, uint64_t hash)
{
    for (uint32_t i = r->slot[hash % NAME_SLOTS]; i; i = r->name[i - 1].before)
    {
        if (r->name[i - 1].hash == hash)
        {
            return &r->name[i - 1];
        }
    }
    return NULL;
}

Name *read_bind(Reader *r, uint64_t hash, uint32_t at, int kind)
{
    const Name *was = read_name(r, hash);
    if (was && was->block == r->block && hash)
    {
        uint64_t h;
        uint32_t n = scan_name(r->s.text + at, &h);
        read_wrong(r, at, "'%.*s' is already declared in this block", (int)n, r->s.text + at);
    }
    if (r->nname == r->name_cap)
    {
        r->name_cap = r->name_cap ? r->name_cap * 2 : 64;
        Name *more = TEAR_TEMP(r->at, Name, r->name_cap);
        if (r->nname)
        {
            memcpy(more, r->name, r->nname * sizeof *more);
        }
        r->name = more;
    }
    Name *n = &r->name[r->nname];
    *n = (Name){.hash = hash,
                .at = at,
                .before = r->slot[hash % NAME_SLOTS],
                .block = r->block,
                .kind = kind};
    r->slot[hash % NAME_SLOTS] = ++r->nname;
    return n;
}

void read_forget(Reader *r, uint32_t names)
{
    while (r->nname > names)
    {
        const Name *n = &r->name[--r->nname];
        r->slot[n->hash % NAME_SLOTS] = n->before;
    }
}

const Face *read_face(Reader *r, uint32_t item)
{
    const Face *f = tear_ask(r->at, tear_numbered(r->at, item), STEP_FACE);
    if (f->fault) // it says so itself
    {
        read_leave(r);
    }
    return f;
}

const Face *read_face_of(Reader *r, const Type *f)
{
    const Face *k = tear_ask(r->at, type_strand(r->at, f), STEP_FACE);
    if (k->fault)
    {
        read_leave(r);
    }
    return k;
}

void reader_begin(Reader *r, TearAt *a, const Program *p, Gate *g, int how)
{
    memset(r, 0, sizeof *r);
    r->s.text = p->text;
    r->at = a;
    r->p = p;
    r->g = g;
    r->how = how;
}
