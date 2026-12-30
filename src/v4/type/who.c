// who.c: from a strand to the function it is of, and to its name.
#include "v4/program.h"

#include <string.h>

const Type *strand_type(TearAt *a, const Program *p, const TearStrand *s)
{
    uint32_t len;
    const uint8_t *code = tear_name(s, &len);
    if (code)
    {
        return type_of_code(a, code + (*code == STRAND_TAPE));
    }
    Type *t = TEAR_TEMP(a, Type, 1);
    (void)p;
    *t = (Type){.kind = TYPE_FUNCTION, .item = s->number};
    return t;
}

int strand_made_of(const TearStrand *s, uint32_t *item, uint32_t *at)
{
    uint32_t len;
    const uint8_t *code = tear_name(s, &len);
    *item = s->number;
    *at = 0;
    if (!code)
    {
        return 0;
    }
    int tape = *code == STRAND_TAPE;
    type_code_who(code + tape, item, at);
    return tape;
}

const char *strand_name(const Program *p, const Type *f, uint32_t *len)
{
    const char *t = p->text;
    uint64_t hash;
    if (!f->at)
    {
        *len = p->item[f->item].len;
        return t + p->item[f->item].name;
    }
    uint32_t at = f->at;
    while (at && (t[at - 1] == ' ' || t[at - 1] == '\t'))
    {
        at--;
    }
    if (at > 2 && t[at - 1] == '=' && t[at - 2] == ':')
    {
        at -= 2;
        while (at && (t[at - 1] == ' ' || t[at - 1] == '\t'))
        {
            at--;
        }
        while (at && scan_is_name(t[at - 1]))
        {
            at--;
        }
    }
    else
    {
        at = f->at;
    }
    *len = scan_name(t + at, &hash);
    *len = *len ? *len : 1;
    return t + at;
}
