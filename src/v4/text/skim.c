// skim.c: the items of a program: what is declared at the top of the file, by name, and where the
// text of each is. A body is only stepped over: to find its `}` is all that is done with it here.
// It writes the items, once; program_free gives them back.
#include "v4/program.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    Program *p;
    Scan s;
    uint32_t cap;
    uint64_t inside; // the struct whose methods are read now: the hash of its name (0: none)
} Skim;

static void *grown(void *at, size_t size)
{
    at = realloc(at, size);
    if (!at)
    {
        fputs("no memory\n", stderr);
        exit(1);
    }
    return at;
}

static int wrong(Skim *k, uint32_t at, int unsupported, const char *what)
{
    if (!k->p->fault.text)
    {
        snprintf(k->p->says, sizeof k->p->says, "%s", what);
        k->p->fault = (Fault){at, unsupported, k->p->says};
    }
    return 0;
}

static int not_yet(Skim *k, const char *what)
{
    return wrong(k, k->s.at, 1, what);
}

static int is(const Skim *k, const char *name)
{
    return k->s.kind == T_NAME && k->s.len == strlen(name) &&
           !memcmp(k->s.text + k->s.at, name, k->s.len);
}

// import("std").io.print: the names of std that the compiler knows. Any other is not read yet.
static int import(Skim *k, Item *it)
{
    Scan *s = &k->s;
    static const struct
    {
        const char *path;
        int which;
    } known[] = {{"io.print", STD_PRINT},
                 {"map", STD_MAP},
                 {"fold", STD_FOLD},
                 {"type", STD_TYPE},
                 {"T", STD_T}};
    int which = 0;
    scan_next(s);
    int open = s->kind == '(';
    scan_next(s);
    int std = is(k, "std") ||
              (s->kind == T_TEXT && s->len == 5 && !memcmp(s->text + s->at, "\"std\"", 5));
    scan_next(s);
    if (!open || !std || s->kind != ')')
    {
        return not_yet(k, "a module that is not std");
    }
    scan_next(s);
    for (uint32_t i = 0; i < sizeof known / sizeof *known && s->kind == '.'; i++)
    {
        size_t n = strlen(known[i].path);
        const char *after = s->text + s->at + 1;
        if (!strncmp(after, known[i].path, n))
        {
            Scan t = *s;
            scan_from(&t, s->at + 1 + (uint32_t)n);
            if (t.at > s->at + n && (t.line || t.kind == ';' || t.kind == T_END))
            {
                which = known[i].which;
                *s = t;
            }
        }
    }
    if (!which)
    {
        return not_yet(k, "this name of std");
    }
    it->kind = ITEM_STD;
    it->which = (uint8_t)which;
    return 1;
}

// Steps over a value that ends with its line. (A bracket keeps the line open, and so does a sign
// that waits for what comes after it.) `body`: it is of a function, and may have arms.
static int value(Skim *k, int body)
{
    Scan *s = &k->s;
    uint32_t open = 0;
    if (!body && s->kind == T_IF)
    {
        return not_yet(k, "this value");
    }
    for (int first = 1, waits = 1;; first = 0)
    {
        if (k->inside && !open && !first && (s->kind == ',' || s->kind == '}'))
        {
            return 1;
        }
        if (s->kind == T_END || (!open && s->kind == ';') || (!open && !waits && s->line))
        {
            return open || first ? not_yet(k, "this value") : 1;
        }
        if (s->kind == '{')
        {
            const uint32_t end = scan_close(s->text, k->p->len, s->at + 1);
            if (!end)
            {
                return not_yet(k, "a `{` that nothing closes");
            }
            scan_from(s, end + 1);
            waits = body && s->kind == '.' && s->p[0] == '(';
            continue;
        }
        if (s->kind == '}' || s->kind == T_STRANGE || s->kind >= T_RESERVED)
        {
            return not_yet(k, "this value");
        }
        open += s->kind == '(' || s->kind == '[';
        if (s->kind == ')' || s->kind == ']')
        {
            if (!open--)
            {
                return not_yet(k, "this value");
            }
        }
        waits = (s->kind < T_END && strchr("+-*/=<>!,", (int)s->kind)) ||
                (s->kind >= T_EQ && s->kind <= T_GE) || s->kind == T_AND || s->kind == T_OR;
        scan_next(s);
        waits |= body && s->kind == '.' && s->p[0] == '('; // (a stage may be on the next line)
    }
}

uint64_t program_method(uint64_t name, uint64_t of)
{
    uint64_t h = (name ^ (of << 7 | of >> 57)) * 0x9e3779b97f4a7c15u;
    return h ^ h >> 31;
}

static int function(Skim *k, Item *it)
{
    Scan *s = &k->s;
    uint32_t open = 1;
    it->kind = ITEM_FUNCTION;
    it->open = s->at + 1;
    if (!memcmp(s->p, "self", 4) && !scan_is_name(s->p[4]))
    {
        Scan self = *s;
        scan_next(&self);
        scan_next(&self);
        const int typed = self.kind == ':';
        scan_next(&self);
        if (typed ? self.kind != T_NAME : !k->inside)
        {
            return not_yet(k, "a method of this");
        }
        k->p->methods++;
        it->of = typed ? self.hash : k->inside;
        it->hash = program_method(it->hash, it->of);
    }
    while (open)
    {
        scan_next(s);
        if (s->kind == T_END || s->kind == '{' || s->kind == '}')
        {
            return not_yet(k, "these parameters");
        }
        open += s->kind == '(';
        open -= s->kind == ')';
    }
    scan_next(s);
    if (s->kind == ':')
    {
        scan_next(s);
        Scan after = *s;
        scan_over_type(&after);
        while (after.kind == ',' && !after.line) // `: u64, nil`
        {
            scan_next(&after);
            scan_over_type(&after);
        }
        const int type = !it->type_first && after.kind == '{' && !after.line;
        if (it->type_first || (it->literal && !type)) // `T name(...): expression`
        {
            it->line = 1;
            it->body = s->at;
            int ok = value(k, 1);
            it->end = s->at;
            return ok;
        }
        *s = after;
    }
    if (s->kind != '{')
    {
        return not_yet(k, "a function like this");
    }
    it->body = s->at + 1;
    it->end = scan_close(s->text, k->p->len, it->body);
    if (!it->end)
    {
        return not_yet(k, "a `{` that nothing closes");
    }
    scan_from(s, it->end + 1);
    return 1;
}

static int is_literal(const Scan *at) // `(x: u64): x + 1`, and not `(a + b) * c`
{
    Scan s = *at;
    if (s.kind != '(')
    {
        return 0;
    }
    uint32_t open = 0;
    do
    {
        open += s.kind == '(';
        open -= s.kind == ')';
        scan_next(&s);
    } while (open && s.kind != T_END && s.kind != '{' && s.kind != '}');
    return s.kind == ':' || s.kind == '{';
}

static Item *added(Skim *k)
{
    Program *p = k->p;
    if (p->nitem == k->cap)
    {
        k->cap = k->cap ? k->cap * 2 : 256;
        p->item = grown(p->item, k->cap * sizeof *p->item);
    }
    Item *it = &p->item[p->nitem];
    memset(it, 0, sizeof *it);
    it->from = k->s.at;
    return it;
}

static void named(Skim *k, Item *it, int typed) // at its name, to after it
{
    const Scan *s = &k->s;
    it->hash = s->hash;
    it->name = s->at;
    it->len = s->len;
    it->type_first = (uint8_t)typed;
    k->p->nitem++;
    scan_next(&k->s);
}

static int is_method(const Scan *name) // `sum(self`
{
    Scan s = *name;
    scan_next(&s);
    return name->kind == T_NAME && s.kind == '(' && !memcmp(s.p, "self", 4) &&
           !scan_is_name(s.p[4]);
}

// The methods that are written inside a struct are items too, after it. Its fields are stepped
// over.
static int members(Skim *k, uint64_t hash, uint32_t open, uint32_t end)
{
    Scan *s = &k->s;
    int ok = 1;
    k->inside = hash;
    for (scan_from(s, open); ok && s->at < end;)
    {
        Scan name = *s;
        if (!is_method(&name))
        {
            scan_over_type(&name);
        }
        if (is_method(&name))
        {
            Item *it = added(k);
            const int typed = name.at != s->at;
            *s = name;
            named(k, it, typed);
            ok = function(k, it);
        }
        else // a field: at least one word of it
        {
            for (uint32_t in = 0, first = 1;
                 s->at < end && (in || first || (s->kind != ',' && !s->line)); first = 0)
            {
                in += s->kind == '(' || s->kind == '[';
                in -= s->kind == ')' || s->kind == ']';
                scan_next(s);
            }
        }
        if (s->kind == ',')
        {
            scan_next(s);
        }
    }
    k->inside = 0;
    if (ok)
    {
        scan_from(s, end + 1);
    }
    return ok;
}

static int item(Skim *k)
{
    Scan *s = &k->s;
    Program *p = k->p;
    Item *it = added(k);
    int typed = 0;
    if (s->kind == '[' || s->kind == '*')
    {
        scan_over_type(s);
        typed = 1;
    }
    else if (s->kind == T_NAME)
    {
        Scan after = *s;
        scan_next(&after);
        if (after.kind == T_NAME && !after.line)
        {
            *s = after;
            typed = 1;
        }
    }
    if (s->kind != T_NAME)
    {
        return not_yet(k, "this declaration");
    }
    it->kind = typed ? ITEM_VARIABLE : ITEM_CONSTANT;
    named(k, it, typed);
    int ok = 1;
    if (s->kind == '(')
    {
        ok = function(k, it);
    }
    else if (typed)
    {
        if (s->kind == '=')
        {
            scan_next(s);
            it->open = s->at;
            ok = value(k, 0);
        }
        while (ok && s->kind == ',') // `u64 a, b`: they have one type
        {
            const uint32_t from = it->from;
            scan_next(s);
            it = added(k);
            it->from = from;
            it->kind = ITEM_VARIABLE;
            if (s->kind != T_NAME)
            {
                return not_yet(k, "this declaration");
            }
            named(k, it, 1);
        }
    }
    else if (s->kind == T_DEFINE)
    {
        scan_next(s);
        it->open = s->at;
        it->literal = (uint8_t)is_literal(s);
        ok = it->literal ? function(k, it) : s->kind == T_IMPORT ? import(k, it) : value(k, 0);
    }
    else if (s->kind == ':')
    {
        scan_next(s);
        const Scan type = *s;
        if (s->kind == T_RESERVED && s->len == 6 && !memcmp(s->text + s->at, "struct", 6))
        {
            scan_next(s);
            it->kind = ITEM_STRUCT;
            it->open = s->at + 1;
            it->end = s->kind == '{' ? scan_close(s->text, p->len, it->open) : 0;
            if (!it->end)
            {
                return not_yet(k, "a struct like this");
            }
            ok = members(k, it->hash, it->open, it->end);
            goto after;
        }
        scan_over_type(s);
        if (s->at == type.at || type.kind >= T_RESERVED)
        {
            return not_yet(k, "this declaration");
        }
        if (s->kind == '=')
        {
            scan_next(s);
            it->open = s->at;
            ok = value(k, 0);
        }
        else // `K: type`, or a name for a type: names() sees which
        {
            it->kind = ITEM_TYPE;
            it->open = type.at;
            while (s->kind == ',' && !s->line) // `u64, text, nil`
            {
                scan_next(s);
                scan_over_type(s);
            }
        }
    }
    else
    {
        return not_yet(k, "this declaration");
    }
after:
    if (ok && s->kind != T_END && s->kind != ';' && !s->line)
    {
        return not_yet(k, "two declarations in one line");
    }
    while (s->kind == ';')
    {
        scan_next(s);
    }
    return ok;
}

uint32_t program_find(const Program *p, uint64_t hash)
{
    for (uint32_t i = (uint32_t)(hash >> 32) & p->mask;; i = (i + 1) & p->mask)
    {
        const uint64_t is = p->slot[i];
        if (!is)
        {
            return UINT32_MAX;
        }
        if (is >> 32 == (uint32_t)hash && p->item[(uint32_t)is - 1].hash == hash)
        {
            return (uint32_t)is - 1;
        }
    }
}

// What the parameters of `T name(...)` are, but not their names: two clauses of one function have
// it equal.
static uint64_t signature(const Program *p, const Item *it)
{
    Scan s = {.text = p->text};
    uint64_t all = 1;
    scan_from(&s, it->open);
    while (s.kind != ')' && s.kind != T_END)
    {
        uint32_t names = 0;
        for (Scan t = s; t.kind == T_NAME; scan_next(&t)) // x, y: T
        {
            scan_next(&t);
            names++;
            if (t.kind == ':')
            {
                scan_next(&t);
                s = t;
                break;
            }
            if (t.kind != ',')
            {
                names = 0;
                break;
            }
        }
        Scan t = s;
        uint64_t one = 1;
        scan_over_type(&s);
        for (; t.at < s.at; scan_next(&t))
        {
            one = (one ^ (t.kind == T_NAME ? t.hash : t.kind + t.number)) * 0x9e3779b97f4a7c15u;
            one ^= one >> 29;
        }
        for (uint32_t i = 0; i < (names ? names : 1); i++)
        {
            all = (all ^ one) * 0xff51afd7ed558ccdu;
            all ^= all >> 32;
        }
        for (uint32_t open = 0; s.kind != T_END && (open || (s.kind != ',' && s.kind != ')'));)
        {
            open += s.kind == '(' || s.kind == '[';
            open -= s.kind == ')' || s.kind == ']';
            scan_next(&s);
        }
        if (s.kind == ',')
        {
            scan_next(&s);
        }
    }
    return all;
}

typedef struct
{
    uint32_t *last;  // of the first of each name: 1 + its last function; of a head: its last clause
    uint64_t *types; // of a head whose name has others: its signature
} Chains;

// The item n has the name of `was`, that is before it, and is one more function or clause.
static void one_more(Program *p, Chains *c, uint32_t was, uint32_t n)
{
    if (!c->last)
    {
        c->last = memset(grown(NULL, p->nitem * 4ul), 0, p->nitem * 4ul);
        c->types = memset(grown(NULL, p->nitem * 8ul), 0, p->nitem * 8ul);
    }
    if (!c->types[was])
    {
        c->types[was] = signature(p, &p->item[was]);
    }
    const uint64_t types = signature(p, &p->item[n]);
    uint32_t head = was, end = was;
    for (; c->types[head] != types; head = p->item[head].next)
    {
        end = head;
        if (!p->item[head].next)
        {
            p->item[end].next = n;
            c->types[n] = types;
            return;
        }
    }
    p->item[n].head = head;
    p->item[c->last[head] ? c->last[head] : head].clause = n;
    c->last[head] = n;
}

static void names(Skim *k)
{
    Chains chains = {0};
    Program *p = k->p;
    uint32_t cap = 16;
    while (cap < p->nitem * 2)
    {
        cap *= 2;
    }
    p->mask = cap - 1;
    p->slot = memset(grown(NULL, cap * 8ul), 0, cap * 8ul);
    for (uint32_t n = 0; n < p->nitem; n++)
    {
        const Item *it = &p->item[n];
        uint32_t i = (uint32_t)(it->hash >> 32) & p->mask;
        p->item[n].head = n;
        for (; p->slot[i]; i = (i + 1) & p->mask)
        {
            if (p->slot[i] >> 32 == (uint32_t)it->hash &&
                p->item[(uint32_t)p->slot[i] - 1].hash == it->hash)
            {
                break;
            }
        }
        if (p->slot[i])
        {
            const uint32_t first = (uint32_t)p->slot[i] - 1;
            const Item *was = &p->item[first];
            if (was->kind == ITEM_FUNCTION && it->kind == ITEM_FUNCTION && was->type_first &&
                it->type_first)
            {
                one_more(p, &chains, first, n);
                continue;
            }
            char what[160];
            uint32_t line, column;
            int both = was->kind == ITEM_FUNCTION && it->kind == ITEM_FUNCTION;
            program_place(p, was->name, &line, &column);
            snprintf(what, sizeof what, "'%.*s' is already declared at line %u%s",
                     it->len > 40 ? 40 : (int)it->len, p->text + it->name, line,
                     !both ? ""
                           : " (only the type-first form `T name(...)` can be overloaded; "
                             "`name(...): T` and `name := (...)` are defined once)");
            wrong(k, it->name, 0, what);
            break;
        }
        p->slot[i] = it->hash << 32 | (n + 1);
    }
    free(chains.last);
    free(chains.types);
    for (uint32_t n = 0; n < p->nitem; n++)
    {
        uint64_t hash;
        Item *it = &p->item[n];
        if (it->kind == ITEM_TYPE)
        {
            scan_name(p->text + it->open, &hash);
            uint32_t of = program_find(p, hash);
            if (of == UINT32_MAX || p->item[of].kind != ITEM_STD || p->item[of].which != STD_TYPE)
            {
                const char *of_it = p->text + it->open;
                const uint32_t len = scan_name(of_it, &hash);
                it->kind =
                    of == UINT32_MAX && len == 5 && !memcmp(of_it, "error", 5) && of_it[5] != ','
                        ? ITEM_ERROR
                        : ITEM_NAMED;
            }
        }
    }
}

void program_place(const Program *p, uint32_t at, uint32_t *line, uint32_t *column)
{
    uint32_t lo = 0, hi = p->nline;
    if (!p->line_at)
    {
        *line = 1;
        for (uint32_t i = 0; i < at; i++)
        {
            *line += p->text[i] == '\n';
            lo = p->text[i] == '\n' ? i + 1 : lo;
        }
        *column = at - lo + 1;
        return;
    }
    while (hi - lo > 1)
    {
        uint32_t mid = (lo + hi) / 2;
        *(p->line_at[mid] <= at ? &lo : &hi) = mid;
    }
    *line = lo + 1;
    *column = at - p->line_at[lo] + 1;
}

void program_lines(Program *p)
{
    uint32_t cap = 1024;
    if (p->line_at)
    {
        return;
    }
    p->line_at = grown(NULL, cap * 4ul);
    p->line_at[p->nline++] = 0;
    for (const char *c = p->text; (c = memchr(c, '\n', p->len - (size_t)(c - p->text)));)
    {
        if (p->nline == cap)
        {
            p->line_at = grown(p->line_at, (cap *= 2) * 4ul);
        }
        p->line_at[p->nline++] = (uint32_t)(++c - p->text);
    }
}

void program_skim(Program *p)
{
    Skim k = {.p = p, .s = {.text = p->text, .p = p->text}};
    scan_next(&k.s);
    while (k.s.kind != T_END && item(&k))
    {
    }
    names(&k);
    p->main = program_find(p, scan_hash("main"));
}

void program_free(Program *p)
{
    free(p->item);
    free(p->slot);
    free(p->line_at);
}
