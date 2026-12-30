// arm_at.c: is what is written here an arm? Said by its words alone: nothing is read, and no name
// is looked for.
#include "v4/body/arms.h"

#include <string.h>

int arm_is_any(const Scan *s)
{
    return s->kind == T_NAME && s->len == 1 && s->text[s->at] == '_';
}

static int says(const Scan *s, const char *word)
{
    return s->kind == T_NAME && s->len == strlen(word) && !memcmp(s->text + s->at, word, s->len);
}

int arm_is_bool(const Scan *s)
{
    return says(s, "true") || says(s, "false");
}

static int is_name(const Scan *s)
{
    return s->kind == T_NAME && !arm_is_any(s) && !arm_is_bool(s);
}

int arm_over(Scan *s, uint32_t kind)
{
    if (s->kind != kind)
    {
        return 0;
    }
    scan_next(s);
    return 1;
}

int arm_over_end(Scan *s) // of a range: a number or a name, and maybe a `-` before
{
    Scan t = *s;
    arm_over(&t, '-');
    if (t.kind != T_NUMBER && !is_name(&t))
    {
        return 0;
    }
    scan_next(&t);
    *s = t;
    return 1;
}

int arm_over_pattern(Scan *s)
{
    Scan t = *s;
    int minus = arm_over(&t, '-'), named = is_name(&t), number = t.kind == T_NUMBER;
    if (!minus && (arm_is_any(&t) || arm_is_bool(&t) || t.kind == T_TEXT))
    {
        scan_next(s);
        return 1;
    }
    if (!named && !number)
    {
        return 0;
    }
    scan_next(&t);
    if (arm_over(&t, T_RANGE))
    {
        arm_over_end(&t);
        *s = t;
        return 1;
    }
    if (minus && named)
    {
        return 0;
    }
    if (named && t.kind == '(') // a value that is known: fieldsof(T)
    {
        uint32_t open = 0;
        do
        {
            open += t.kind == '(';
            open -= t.kind == ')';
            if (t.kind == T_END || t.kind == '{' || t.kind == '}')
            {
                return 0;
            }
            scan_next(&t);
        } while (open);
    }
    else if (named && t.kind == '.')
    {
        scan_next(&t);
        if (t.kind != T_NAME)
        {
            return 0;
        }
        scan_next(&t);
    }
    *s = t;
    return 1;
}

// `k > a.len: ...`: in one line, up to a `:`, a `,` or a `)`, with a comparison outside brackets.
int arm_over_condition(Scan *s)
{
    Scan t = *s;
    uint32_t open = 0;
    int compares = 0;
    for (int first = 1;; first = 0, scan_next(&t))
    {
        if (t.kind == T_END || (!first && t.line && !open))
        {
            return 0;
        }
        if (!open && (t.kind == ':' || t.kind == ',' || t.kind == ')'))
        {
            *s = compares ? t : *s;
            return compares;
        }
        switch (t.kind)
        {
        case '(':
        case '[':
            open++;
            break;
        case ')':
        case ']':
            open--;
            break;
        case '{':
        case '}':
        case '=':
        case ';':
        case T_DEFINE:
        case T_RETURN:
        case T_IF:
        case T_ELSE:
            return 0;
        case '<':
        case '>':
        case T_EQ:
        case T_NE:
        case T_LE:
        case T_GE:
        case T_AND:
        case T_OR:
            compares |= !open;
            break;
        default:
            break;
        }
    }
}

// `name: T = v` and the like: it declares a name, and is not an arm.
static int declares(const Scan *name)
{
    Scan s = *name;
    if (s.type || says(&s, "nil")) // `u64: *p + 1`: a side
    {
        return 0;
    }
    scan_next(&s);
    scan_next(&s);
    if (s.kind == '*')
    {
        while (arm_over(&s, '*'))
        {
        }
        if (s.kind != T_NAME)
        {
            return 1;
        }
        scan_next(&s);
        while (arm_over(&s, '.') && arm_over(&s, T_NAME))
        {
        }
        return s.line || s.kind == '=' || s.kind == '(' || s.kind == '}';
    }
    if (s.kind == '[')
    {
        return 1;
    }
    if (s.kind != T_NAME)
    {
        return says(&s, "struct");
    }
    int type = s.type != 0;
    scan_next(&s);
    if (s.kind == '(' && !s.line)
    {
        uint32_t open = 0;
        do
        {
            open += s.kind == '(' || s.kind == '[';
            open -= s.kind == ')' || s.kind == ']';
            scan_next(&s);
            if (s.line || s.kind == T_END)
            {
                return 0;
            }
        } while (open);
        return s.kind == '=';
    }
    return type || s.kind == '=';
}

int read_arm_at(const Scan *at)
{
    Scan s = *at;
    if (s.kind == T_RETURN || s.kind == T_IF || s.kind == T_FOR || s.kind == '{' || s.kind == '}')
    {
        return 0;
    }
    if (arm_over(&s, T_ELSE))
    {
        return s.kind == ':';
    }
    if (s.kind == T_NAME) // (almost every statement: this says so at once)
    {
        scan_next(&s);
        if (s.line || s.kind == '=' || s.kind == T_DEFINE || s.kind == T_NAME)
        {
            return 0;
        }
        s = *at;
    }
    if (arm_over(&s, '('))
    {
        while (arm_over_condition(&s) || arm_over_pattern(&s))
        {
            if (arm_over(&s, ','))
            {
                continue;
            }
            if (arm_over(&s, ')') && s.kind == ':')
            {
                return 1;
            }
            break;
        }
        s = *at;
    }
    if (arm_over_pattern(&s) && s.kind == ':')
    {
        return !is_name(at) || !declares(at);
    }
    s = *at;
    return arm_over_condition(&s) && s.kind == ':';
}
