// say.c: see say.h.
#include "v4/say/say.h"

#include <string.h>

void say_fault(Say *s, const Fault *f)
{
    if (!f || !f->text)
    {
        return;
    }
    const Program *p = s->p;
    uint32_t line, column, from, len;
    program_place(p, f->at, &line, &column);
    if (f->unsupported)
    {
        s->unsupported++;
        fprintf(s->to, "%s: unsupported: %s (%s:%u:%u)\n", p->file, f->text, p->file, line, column);
        return;
    }
    s->errors++;
    from = f->at - (column - 1);
    len = (uint32_t)strcspn(p->text + from, "\n");
    fprintf(s->to, "\nerror [%s:%u:%u]: %s\n%4u | %.*s\n     | ", p->file, line, column, f->text,
            line, (int)len, p->text + from);
    for (uint32_t i = from; i < f->at; i++)
    {
        fputc(p->text[i] == '\t' ? '\t' : ' ', s->to);
    }
    fputs("^\n", s->to);
}

void say_end(Say *s)
{
    if (s->errors)
    {
        fprintf(s->to, "\n%u error%s\n", s->errors, s->errors == 1 ? "" : "s");
    }
}
