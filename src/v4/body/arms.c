// arms.c: `if v { 0: a, 1..9: b, _: c }`, the stages `v.(0: a).(_: b)`, and a body that is arms on
// its parameters. The arms are tried in order, and each is written as it is read. What each takes
// is counted (cover.c): an arm that never runs, two that take the same, and a value that no arm
// takes are errors of who wrote it.
//
// As a value, all arms give one type. A number has none: until some arm says which, those that are
// only a number are written after the others.
#include "v4/body/cover.h"
#include "v4/body/number.h"

#include <stddef.h>
#include <string.h>

#define VALUES_MOST 16 // `if a, b, c { ... }`

typedef struct
{
    uint32_t label, at;
    __int128 n;
} Later;

typedef struct
{
    uint32_t at, which;
    __int128 lo, hi;
} Clause;

struct Match
{
    Reader *r;
    uint32_t at; // of the match, for messages
    uint32_t n;  // values that are matched
    int stage, on_params;
    int last;          // what an arm gives is what the function does
    int gives;         // it is a value, so far
    const Type *t;     // of what the arms give (NULL: nobody said yet)
    const Type *want;  // where it goes
    int from_want;     // t is that
    uint32_t var, end; // where the value is; after all the arms
    uint32_t sees;     // as of Expr, of the value
    Later *later;
    uint32_t nlater, later_cap;
    uint32_t all;   // the arm that takes every value (0: none yet)
    int full, ends; // no value is left; every arm so far gives back
    Clause *clause; // that take only some values of one parameter, for messages
    uint32_t nclause, clause_cap;
    Expr value[VALUES_MOST];      // (from here on, only of the n are written)
    uint64_t name[VALUES_MOST];   // of each, when it is a name
    Cover cover[VALUES_MOST + 1]; // (the last is of clauses with many patterns: each is a number)
};

// ---- what is an arm, by its words
// ----------------------------------------------------------------

static int is_any(const Scan *s)
{
    return s->kind == T_NAME && s->len == 1 && s->text[s->at] == '_';
}

static int says(const Scan *s, const char *word)
{
    return s->kind == T_NAME && s->len == strlen(word) && !memcmp(s->text + s->at, word, s->len);
}

static int is_bool(const Scan *s)
{
    return says(s, "true") || says(s, "false");
}

static int is_name(const Scan *s)
{
    return s->kind == T_NAME && !is_any(s) && !is_bool(s);
}

static int over(Scan *s, uint32_t kind)
{
    if (s->kind != kind)
    {
        return 0;
    }
    scan_next(s);
    return 1;
}

static int over_end(Scan *s) // of a range: a number or a name, and maybe a `-` before
{
    Scan t = *s;
    over(&t, '-');
    if (t.kind != T_NUMBER && !is_name(&t))
    {
        return 0;
    }
    scan_next(&t);
    *s = t;
    return 1;
}

static int over_pattern(Scan *s)
{
    Scan t = *s;
    int minus = over(&t, '-'), named = is_name(&t), number = t.kind == T_NUMBER;
    if (!minus && (is_any(&t) || is_bool(&t) || t.kind == T_TEXT))
    {
        scan_next(s);
        return 1;
    }
    if (!named && !number)
    {
        return 0;
    }
    scan_next(&t);
    if (over(&t, T_RANGE))
    {
        over_end(&t);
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
static int over_condition(Scan *s)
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
        while (over(&s, '*'))
        {
        }
        if (s.kind != T_NAME)
        {
            return 1;
        }
        scan_next(&s);
        while (over(&s, '.') && over(&s, T_NAME))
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
    if (over(&s, T_ELSE))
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
    if (over(&s, '('))
    {
        while (over_condition(&s) || over_pattern(&s))
        {
            if (over(&s, ','))
            {
                continue;
            }
            if (over(&s, ')') && s.kind == ':')
            {
                return 1;
            }
            break;
        }
        s = *at;
    }
    if (over_pattern(&s) && s.kind == ':')
    {
        return !is_name(at) || !declares(at);
    }
    s = *at;
    return over_condition(&s) && s.kind == ':';
}

// ---- what an arm takes --------------------------------------------------------------------------

static int subject_type(const Expr *e) // NIL: not a number or a bool
{
    return e->kind != EXPR_VALUE || e->t ? TY_NIL : e->v.kind == GATE_COMPARE ? TY_BOOL : e->v.ty;
}

// A value that is written, or that the module has as a constant: the compiler counts with it.
static int is_known(const Reader *r, const Scan *first, const Expr *e)
{
    Scan s = *first;
    over(&s, '-');
    if (s.kind == T_NAME && read_name(r, s.hash))
    {
        return 0;
    }
    return e->kind == EXPR_NUMBER || (e->kind == EXPR_VALUE && e->v.kind == GATE_NUMBER);
}

static __int128 known_value(const Expr *e)
{
    return e->kind == EXPR_NUMBER ? e->n
           : tear_signed[e->v.ty] ? (__int128)e->v.n
                                  : (__int128)(uint64_t)e->v.n;
}

static int fits(__int128 n, int ty)
{
    return n >= number_least(ty) && n <= number_most(ty);
}

typedef struct
{
    enum
    {
        TAKES_ANY,
        TAKES_KNOWN,  // lo..hi
        TAKES_RUNNING // only the program knows
    } kind;
    __int128 lo, hi;
} Takes;

static _Noreturn void is_subject(Reader *r, const Scan *name)
{
    read_wrong(r, name->at,
               "'%.*s' is the value being matched, so this pattern takes every value: write `_`",
               (int)name->len, name->text + name->at);
}

static Expr range_end(Reader *r, int ty)
{
    const Scan first = r->s;
    Expr e = read_expr(r, READ_ONE);
    if (!is_known(r, &first, &e))
    {
        read_wrong(r, first.at,
                   "'%.*s' is not known while compiling: a range's ends are literals or constants",
                   (int)first.len, first.text + first.at);
    }
    if (!fits(known_value(&e), ty))
    {
        read_wrong(r, first.at, "this end of the range does not fit %s",
                   read_type_says(r, type_plain(ty)));
    }
    return e;
}

static Takes text_pattern(Match *m, uint32_t i, uint32_t no) // `"a": ...`, or a name of a text
{
    Reader *r = m->r;
    const Scan first = r->s;
    const Expr *v = &m->value[i];
    if (first.kind == T_NAME && m->name[i] == first.hash)
    {
        is_subject(r, &first);
    }
    Expr e = read_made_expr(r, READ_ONE);
    if (r->s.kind == T_RANGE)
    {
        read_wrong(r, first.at, "a range pattern needs an integer value to match, not %s",
                   read_expr_says(r, v));
    }
    if (e.kind == EXPR_NUMBER)
    {
        read_wrong(r, first.at, "a number pattern needs an integer value to match, not %s",
                   read_expr_says(r, v));
    }
    if (is_bool(&first))
    {
        read_wrong(r, first.at, "the pattern '%.*s' is a bool, but the value matched is not",
                   (int)first.len, first.text + first.at);
    }
    if (!read_goes(&e, &type_text) || read_expr_type(v) != &type_text)
    {
        read_wrong(r, first.at, "the pattern '%.*s' is %s, but the value matched is %s",
                   (int)first.len, first.text + first.at, read_expr_says(r, &e),
                   read_expr_says(r, v));
    }
    if (e.kind == EXPR_TEXT && m->n == 1) // (two texts with one number of 64 bits: none is known)
    {
        uint32_t n;
        char part[100];
        const char *b = read_text(r, (uint32_t)e.n, &n);
        uint64_t hash = n;
        for (uint32_t j = 0; j < n; j++)
        {
            hash = (hash ^ (uint8_t)b[j]) * 0x9e3779b97f4a7c15u;
            hash ^= hash >> 32;
        }
        if (cover_take(r->at, &m->cover[0], hash, hash, part, sizeof part) != COVER_ALL)
        {
            read_wrong(
                r, first.at,
                "this arm never runs: the arms above already take every value it takes. Move "
                "it above them, or remove it");
        }
    }
    gate_jump_false(r->g, read_same_text(r, read_parts(r, v), read_parts(r, &e)), no);
    return (Takes){.kind = TAKES_RUNNING};
}

// Reads one pattern of the value i, and jumps to `no` if it does not take it. When it takes all
// that is left, it does not ask.
static Takes pattern(Match *m, uint32_t i, uint32_t no)
{
    Reader *r = m->r;
    Gate *g = r->g;
    Scan *s = &r->s;
    const Scan first = *s;
    Scan after = first;
    const Expr *v = &m->value[i];
    const int ty = subject_type(v);
    Takes t = {.kind = TAKES_RUNNING};
    if (over_condition(&after))
    {
        r->paren++;
        Expr c = read_expr(r, 0);
        r->paren--;
        if (read_expr_type(&c) != type_plain(TY_BOOL))
        {
            read_wrong(r, first.at, "a condition as a pattern is a bool; this one is %s",
                       read_expr_says(r, &c));
        }
        gate_jump_false(g, c.v, no);
        return t;
    }
    if (is_any(s) || s->kind == T_ELSE)
    {
        scan_next(s);
        t.kind = TAKES_ANY;
        return t;
    }
    if (read_is_slice(v))
    {
        return text_pattern(m, i, no);
    }
    if (!ty)
    {
        read_not_yet(r, "arms on this value");
    }
    after = first;
    over(&after, '-');
    scan_next(&after);
    if (after.kind == T_RANGE)
    {
        if (ty == TY_BOOL)
        {
            read_wrong(r, first.at, "a range pattern needs an integer value to match, not bool");
        }
        Expr lo = range_end(r, ty);
        scan_next(s);
        t.kind = TAKES_KNOWN;
        t.lo = known_value(&lo);
        t.hi = number_most(ty);
        after = *s;
        if (over_end(&after))
        {
            Expr hi = range_end(r, ty);
            t.hi = known_value(&hi);
        }
        if (t.hi < t.lo)
        {
            read_wrong(r, first.at, "this range takes no value: its high end is below its low end");
        }
        return t;
    }
    if (s->kind == T_TEXT)
    {
        read_wrong(r, first.at, "a string pattern needs a []u8 value to match");
    }
    if (s->kind == T_NAME && m->name[i] == s->hash)
    {
        is_subject(r, &first);
    }
    Expr e = read_made_expr(r, READ_ONE);
    int te = e.kind == EXPR_NUMBER ? TY_I64 : subject_type(&e);
    if (!te || (te == TY_BOOL) != (ty == TY_BOOL))
    {
        if (e.kind == EXPR_NUMBER)
        {
            read_wrong(r, first.at, "a number pattern needs an integer value to match, not %s",
                       read_expr_says(r, v));
        }
        if (is_bool(&first))
        {
            read_wrong(r, first.at, "the pattern '%.*s' is a bool, but the value matched is not",
                       (int)first.len, first.text + first.at);
        }
        read_wrong(r, first.at, "the pattern '%.*s' is %s, but the value matched is %s",
                   (int)first.len, first.text + first.at, read_expr_says(r, &e),
                   read_expr_says(r, v));
    }
    if (is_known(r, &first, &e))
    {
        t.kind = TAKES_KNOWN;
        t.lo = t.hi = known_value(&e);
        if (ty != TY_BOOL && !fits(t.lo, ty))
        {
            if (first.kind == T_NAME)
            {
                read_wrong(r, first.at, "the pattern '%.*s' does not fit %s", (int)first.len,
                           first.text + first.at, read_expr_says(r, v));
            }
            read_wrong(r, first.at, "the pattern %.*s does not fit %s", (int)(s->at - first.at),
                       first.text + first.at, read_expr_says(r, v));
        }
        return t;
    }
    Expr is = *v;
    read_operation(r, &is, OP_EQ, first.at, first.len, &e);
    gate_jump_false(g, is.v, no);
    return t;
}

// The value i is in lo..hi, or it goes to `no`.
static void test(Match *m, uint32_t i, const Takes *t, uint32_t no)
{
    Gate *g = m->r->g;
    const GateVal v = m->value[i].v;
    const int ty = subject_type(&m->value[i]);
    if (ty == TY_BOOL)
    {
        gate_jump_false(g, t->lo ? v : gate_not(g, v), no);
        return;
    }
    if (t->lo == t->hi)
    {
        gate_jump_false(g, gate_op(g, OP_EQ, ty, v, gate_number(ty, (int64_t)t->lo)), no);
        return;
    }
    if (t->lo > number_least(ty))
    {
        gate_jump_false(g, gate_op(g, OP_GE, ty, v, gate_number(ty, (int64_t)t->lo)), no);
    }
    if (t->hi < number_most(ty))
    {
        gate_jump_false(g, gate_op(g, OP_LE, ty, v, gate_number(ty, (int64_t)t->hi)), no);
    }
}

static void counts(Match *m, uint32_t i, const Takes *t, uint32_t at)
{
    Reader *r = m->r;
    char part[100];
    switch (cover_take(r->at, &m->cover[i], t->lo, t->hi, part, sizeof part))
    {
    case COVER_NOTHING:
        read_wrong(r, at,
                   "this arm never runs: the arms above already take every value it takes. Move it "
                   "above them, or remove it");
    case COVER_PART:
        read_wrong(r, at,
                   "this arm overlaps an arm above on %s: arms take disjoint values, so what each "
                   "takes is what it says. Leave %s out of this one",
                   part, part);
    default:
        break;
    }
}

// From the start of an arm to after its `:`. Goes to the label it gives if the arm is not it.
static uint32_t patterns(Match *m)
{
    Reader *r = m->r;
    Scan *s = &r->s;
    const Scan first = *s;
    const uint32_t no = gate_label(r->g);
    Scan after = first;
    int group = !(over_condition(&after) && after.kind == ':') && read_accept(r, '(');
    uint32_t n = 0, known = 0, running = 0, which = 0;
    Takes t, one = {0};
    if (m->all)
    {
        uint32_t line, column;
        program_place(r->p, m->all, &line, &column);
        read_wrong(r, first.at,
                   "this arm never runs: the arm at line %u (%s) takes every value. Move it above "
                   "that arm, or remove it",
                   line, first.text[m->all] == 'e' ? "`else:`" : "`_` in each place");
    }
    do
    {
        if (n >= m->n)
        {
            Scan t2 = *s;
            if (!over_condition(&t2) && !over_pattern(&t2))
            {
                read_not_yet(r, "this pattern");
            }
            *s = t2;
            n++;
            continue;
        }
        t = pattern(m, n, no);
        running += t.kind == TAKES_RUNNING;
        if (t.kind == TAKES_KNOWN)
        {
            known++;
            which = n;
            one = t;
            if (m->n > 1)
            {
                test(m, n, &t, no);
            }
        }
        n++;
    } while (group && read_accept(r, ','));
    if (group)
    {
        read_expect(r, ')');
    }
    int alone = !group && t.kind == TAKES_ANY;
    if (m->n > 1 && !group && !alone)
    {
        read_wrong(r, first.at,
                   "this match has %u values: write one pattern for each, in parentheses (`(0, _): "
                   "...`), or `_` alone for all of them",
                   m->n);
    }
    if (n != m->n && !alone)
    {
        read_wrong(r, first.at, "this arm has %u pattern%s, but the match has %u value%s (%s)", n,
                   n == 1 ? "" : "s", m->n, m->n == 1 ? "" : "s",
                   m->on_params ? "one per parameter" : "one per value after `if`");
    }
    if (!running && !known)
    {
        if (m->n == 1 && m->full)
        {
            read_wrong(r, first.at,
                       "this arm never runs: the arms above already take every value. Remove it");
        }
        m->all = first.at;
        m->full = 1;
    }
    else if (!running && known == 1)
    {
        counts(m, which, &one, first.at);
        if (m->n == 1)
        {
            const int ty = subject_type(&m->value[0]);
            m->full =
                cover_full(&m->cover[0], number_least(ty), ty == TY_BOOL ? 1 : number_most(ty));
            if (!m->full)
            {
                test(m, 0, &one, no);
            }
        }
    }
    read_expect(r, ':');
    return no;
}

static void begin(Match *m, Reader *r, uint32_t at)
{
    memset(m, 0, offsetof(Match, value));
    m->r = r;
    m->at = at;
    m->gives = m->ends = 1;
    gate_keep_all(r->g);
    r->ways = 1;
}

Match *read_clauses(Reader *r, const Face *f, const GateVal *const *v)
{
    Match *m = TEAR_TEMP(r->at, Match, 1);
    begin(m, r, r->s.at);
    m->cover[VALUES_MOST] = (Cover){0};
    for (uint32_t i = 0; i < f->np; i++)
    {
        const Type *t = f->param[i].t;
        if (m->n == VALUES_MOST)
        {
            read_not_yet(r, "clauses with so many parameters");
        }
        m->cover[m->n] = (Cover){0};
        m->value[m->n++] = t->kind == TYPE_SCALAR || t->kind == TYPE_SLICE
                               ? read_of_parts(t, v[i], 0)
                               : (Expr){.kind = EXPR_NOTHING, .t = t};
    }
    return m;
}

static uint32_t line_of(const Match *m, uint32_t at)
{
    uint32_t line, column;
    program_place(m->r->p, at, &line, &column);
    return line;
}

static void clause_counts(Match *m, uint32_t which, const Takes *t, uint32_t at)
{
    Reader *r = m->r;
    char part[100];
    if (cover_take(r->at, &m->cover[which], t->lo, t->hi, part, sizeof part) != COVER_ALL)
    {
        const Clause *k = m->clause;
        while (k->which != which || k->hi < t->lo || k->lo > t->hi)
        {
            k++;
        }
        if (k->lo == t->lo && k->hi == t->hi)
        {
            uint64_t hash;
            read_wrong(r, at, "'%.*s' is already declared at line %u with the same patterns",
                       (int)scan_name(r->s.text + at, &hash), r->s.text + at, line_of(m, k->at));
        }
        read_wrong(
            r, at,
            "this clause takes values the clause at line %u takes too: clauses take disjoint "
            "values, so what each takes is what it says",
            line_of(m, k->at));
    }
    if (m->nclause == m->clause_cap)
    {
        m->clause_cap = m->clause_cap ? m->clause_cap * 2 : 16;
        Clause *more = TEAR_TEMP(r->at, Clause, m->clause_cap);
        if (m->nclause)
        {
            memcpy(more, m->clause, m->nclause * sizeof *more);
        }
        m->clause = more;
    }
    m->clause[m->nclause++] = (Clause){at, which, t->lo, t->hi};
}

uint32_t read_clause(Reader *r, Match *m, const Face *f, uint32_t at)
{
    const uint32_t no = gate_label(r->g);
    uint32_t n = 0, which = 0;
    uint64_t hash = 0;
    Takes one = {0};
    if (m->all)
    {
        read_wrong(
            r, at,
            "'%.*s' is already declared at line %u: that definition takes every value, so this "
            "clause would never run. Clauses are tried in order: put the ones with patterns "
            "first",
            (int)scan_name(r->s.text + at, &hash), r->s.text + at, line_of(m, m->all));
    }
    for (uint32_t i = 0; i < f->np; i++)
    {
        if (!f->param[i].pattern)
        {
            continue;
        }
        scan_from(&r->s, f->param[i].pattern);
        Takes t = pattern(m, i, no);
        if (t.kind == TAKES_KNOWN)
        {
            test(m, i, &t, no);
        }
        n++;
        which = i;
        one = t;
        hash = hash * 0x9e3779b97f4a7c15u + (uint64_t)t.lo * 31 + (uint64_t)t.hi + i;
        hash ^= hash >> 31;
    }
    if (!n)
    {
        m->all = at;
    }
    else if (n > 1)
    {
        one = (Takes){TAKES_KNOWN, hash, hash};
        clause_counts(m, VALUES_MOST, &one, at);
    }
    else if (n == 1 && one.kind == TAKES_KNOWN)
    {
        clause_counts(m, which, &one, at);
    }
    return no;
}

// ---- what an arm gives --------------------------------------------------------------------------

static uint32_t new_vars(Gate *g, const Type *t) // that every arm writes
{
    const uint32_t var = gate_var(g, type_part(t, 0), (GateVal){0});
    for (uint32_t i = 1; i < t->values; i++)
    {
        gate_var(g, type_part(t, i), (GateVal){0});
    }
    return var;
}

static void put(Match *m, Expr e, uint32_t at)
{
    Reader *r = m->r;
    Gate *g = r->g;
    const Type *t = read_expr_type(&e);
    if (m->last && !m->t && (e.kind == EXPR_NUMBER || type_same(t, r->face->gives)))
    {
        read_give_back(r, e, at);
        return;
    }
    if (e.kind == EXPR_NUMBER)
    {
        if (!m->t && m->want && m->want->kind == TYPE_SCALAR && m->want->ty != TY_BOOL)
        {
            m->t = m->want;
            m->from_want = 1;
            m->var = new_vars(g, m->t);
        }
        if (!m->t)
        {
            if (m->nlater == m->later_cap)
            {
                m->later_cap = m->later_cap ? m->later_cap * 2 : 8;
                Later *more = TEAR_TEMP(r->at, Later, m->later_cap);
                if (m->nlater)
                {
                    memcpy(more, m->later, m->nlater * sizeof *more);
                }
                m->later = more;
            }
            Later k = {gate_label(g), e.at, e.n};
            gate_jump(g, k.label);
            m->later[m->nlater++] = k;
            return;
        }
        if (m->t->kind != TYPE_SCALAR || m->t->ty == TY_BOOL)
        {
            read_wrong(r, at,
                       "this arm gives int, but the arms above give %s: every arm of a match used "
                       "as a value gives the same type",
                       read_type_says(r, m->t));
        }
        gate_set(g, m->var, number_as(r, e.n, m->t->ty, e.at));
        return;
    }
    if (e.kind != EXPR_VALUE && e.kind != EXPR_PARTS && e.kind != EXPR_TEXT)
    {
        read_not_yet(r, "an arm that gives this");
    }
    if (!m->t)
    {
        if (m->nlater && (t->kind != TYPE_SCALAR || t->ty == TY_BOOL))
        {
            read_wrong(r, at, "this arm gives %s, but the arms above give a number",
                       read_type_says(r, t));
        }
        m->t = t;
        m->var = new_vars(g, t);
    }
    if (!type_same(t, m->t))
    {
        if (m->from_want)
        {
            read_wrong(r, m->at, "cannot initialize %s with %s", read_type_says(r, m->t),
                       read_type_says(r, t));
        }
        read_wrong(r, at,
                   "this arm gives %s, but the arms above give %s: every arm of a match used as a "
                   "value gives the same type",
                   read_type_says(r, t), read_type_says(r, m->t));
    }
    m->sees = e.sees > m->sees ? e.sees : m->sees;
    read_kept(r, &e, UINT32_MAX);
    read_set_vars(r, m->var, t, read_parts(r, &e));
}

// After the `:` of an arm. In a stage, what goes on from its value (`.(0: a).(f)`) is of it too.
static void result(Match *m, uint32_t at, int alone)
{
    Reader *r = m->r;
    Expr e = {.kind = EXPR_NOTHING};
    uint32_t names = r->nname, block = r->block, promises = r->g->npromise;
    r->block = ++r->blocks;
    int back = m->on_params && r->face->gives->kind != TYPE_NOTHING;
    int ends =
        read_statement_value(r, &e, back ? r->face->gives : m->want, back || (m->last && !alone));
    if (alone && e.kind != EXPR_NOTHING)
    {
        read_stages_on(r, &e, m->want);
    }
    if (back && e.kind != EXPR_NOTHING)
    {
        read_give_back(r, e, at);
        ends = 1;
    }
    else if (e.kind == EXPR_NOTHING)
    {
        m->gives = 0;
    }
    else if (m->gives)
    {
        put(m, e, at);
    }
    m->ends &= ends;
    r->block = block;
    read_forget(r, names);
    r->g->npromise = promises;
}

static void arm(Match *m, int several)
{
    Reader *r = m->r;
    const uint32_t at = r->s.at, no = patterns(m);
    result(m, at, m->stage && !several);
    gate_jump(r->g, m->end);
    gate_place(r->g, no);
}

static void matched(Match *m, Expr e, uint64_t name)
{
    Reader *r = m->r;
    if (m->n == VALUES_MOST)
    {
        read_not_yet(r, "so many values in one match");
    }
    if (e.kind == EXPR_NUMBER)
    {
        e = expr_value(number_as(r, e.n, TY_I64, e.at), e.at);
    }
    read_made(r, &e);
    // (its name may change in an arm, but the others were tried before)
    m->value[m->n] = e;
    m->name[m->n] = name;
    m->cover[m->n++] = (Cover){0};
}

static void not_all(Match *m)
{
    Reader *r = m->r;
    const int ty = m->n == 1 ? subject_type(&m->value[0]) : TY_NIL;
    if (!ty)
    {
        read_wrong(r, m->at, "not every value is taken: end with `_: ...`, which takes the rest");
    }
    char gaps[160];
    cover_gaps(&m->cover[0], number_least(ty), ty == TY_BOOL ? 1 : number_most(ty), ty == TY_BOOL,
               gaps, sizeof gaps);
    read_wrong(
        r, m->at,
        "not every value is taken: no arm takes %s. Add arms for them, or end with `_: ...`, "
        "which takes the rest",
        gaps);
}

// After the arms: the value, if there is one.
static Expr ended(Match *m, int statement)
{
    Reader *r = m->r;
    Gate *g = r->g;
    const Expr nothing = {.kind = EXPR_NOTHING, .at = m->at};
    int value = m->gives && !statement && !m->on_params;
    if (!m->full)
    {
        if (value && m->stage) // what no arm takes goes on
        {
            const Type *is = read_expr_type(&m->value[0]);
            if (m->n != 1 || (m->t && !type_same(is, m->t)) ||
                (!m->t && (is->kind != TYPE_SCALAR || is->ty == TY_BOOL)))
            {
                read_wrong(
                    r, m->at,
                    "the values no arm takes go on as the stage's value, but they are %s and "
                    "the arms give %s: end with `_: ...`",
                    read_type_says(r, is), m->t ? read_type_says(r, m->t) : "int");
            }
            put(m, m->value[0], m->at);
            gate_jump(g, m->end);
        }
        else if (!statement && !m->stage && (!m->on_params || r->face->gives->kind != TYPE_NOTHING))
        {
            not_all(m);
        }
        else
        {
            m->ends = 0;
        }
    }
    if (value && !m->t && m->nlater)
    {
        int ty = TY_I32;
        for (uint32_t i = 0; i < m->nlater; i++)
        {
            ty = fits(m->later[i].n, TY_I32) ? ty : TY_I64;
        }
        m->t = type_plain(ty);
        m->var = gate_var(g, ty, (GateVal){0});
    }
    if (m->nlater && !g->dead)
    {
        gate_jump(g, m->end);
    }
    for (uint32_t i = 0; i < m->nlater; i++)
    {
        gate_place(g, m->later[i].label);
        if (value)
        {
            gate_set(g, m->var, number_as(r, m->later[i].n, m->t->ty, m->later[i].at));
        }
        if (i + 1 < m->nlater)
        {
            gate_jump(g, m->end);
        }
    }
    gate_place(g, m->end);
    if (value && m->last && !m->t)
    {
        m->ends = g->dead;
        const Type *t = r->face->gives;
        GateVal *v = TEAR_TEMP(r->at, GateVal, t->values);
        for (uint32_t i = 0; i < t->values; i++)
        {
            v[i] = gate_number(type_part(t, i), 0);
        }
        return read_of_parts(t, v, m->at);
    }
    if (!value || !m->t)
    {
        return nothing;
    }
    Expr all = read_of_parts(m->t, read_get_vars(r, m->var, m->t), m->at);
    all.sees = m->sees;
    return all;
}

// ---- the three forms ----------------------------------------------------------------------------

static void arms_block(Match *m) // from its `{` to after its `}`
{
    Reader *r = m->r;
    Scan *s = &r->s;
    const uint32_t paren = r->paren;
    m->end = gate_label(r->g);
    r->paren = 0;
    scan_next(s);
    for (;;)
    {
        while (read_accept(r, ';'))
        {
        }
        if (s->kind == '}')
        {
            break;
        }
        if (!read_arm_at(s))
        {
            read_wrong(r, s->at,
                       "this line is not an arm: an arm with several statements takes braces, `50: "
                       "{ a()  b() }`");
        }
        arm(m, 1);
        if (!read_accept(r, ',') && s->kind != '}' && s->kind != ';' && !s->line)
        {
            read_wrong(r, s->at, "expected a ',' or a newline between arms");
        }
    }
    r->paren = paren;
    read_block_end(r);
}

int read_arms_of_parameters(Reader *r) // at the `{`
{
    Match *m = TEAR_TEMP(r->at, Match, 1);
    begin(m, r, r->s.at);
    m->on_params = 1;
    for (uint32_t i = 0; i < r->face->np; i++)
    {
        const Param *p = &r->face->param[i];
        const Name *n = p->type ? NULL : read_name(r, p->hash);
        if (p->type)
        {
            matched(m, (Expr){.kind = EXPR_NOTHING, .at = p->at}, p->hash);
        }
        else if (n)
        {
            matched(m, read_loaded(r, read_name_value(r, n, p->at, p->len)), p->hash);
        }
    }
    if (!m->n)
    {
        read_wrong(r, r->s.at,
                   "arms without a value before them match a function's parameters: they are a "
                   "whole function body");
    }
    arms_block(m);
    ended(m, 0);
    return m->ends;
}

int read_if_is_match(const Reader *r) // after the `if`
{
    Scan s = r->s;
    uint32_t open = 0;
    // Almost every condition is one line with nothing strange in it: its `{` is found by its bytes.
    for (const char *c = s.text + s.at;; c++)
    {
        if (*c == '{' && !open)
        {
            scan_from(&s, (uint32_t)(c - s.text) + 1);
            return read_arm_at(&s);
        }
        const int if_ = *c == 'i' && c[1] == 'f' && !scan_is_name(c[2]) && !scan_is_name(c[-1]);
        if (!*c || *c == '\n' || *c == '"' || *c == '\'' || *c == '{' || if_ ||
            (*c == '-' && c[1] == '-'))
        {
            break;
        }
        open += *c == '(' || *c == '[';
        open -= *c == ')' || *c == ']';
    }
    open = 0;
    for (int first = 1, value = 0;; first = 0, scan_next(&s)) // value: the word before ends one
    {
        if (s.kind == '{' && !open)
        {
            scan_next(&s);
            return read_arm_at(&s);
        }
        if (s.kind == T_END || s.kind == '}' || s.kind == ';' || s.kind == '=' ||
            s.kind == T_DEFINE || s.kind == T_RETURN || s.kind == T_FOR ||
            (s.kind == T_IF && !open && value) || (!first && s.line && !open))
        {
            return 0;
        }
        open += s.kind == '(' || s.kind == '[' || s.kind == '{';
        open -= s.kind == ')' || s.kind == ']' || s.kind == '}';
        value = s.kind == T_NAME || s.kind == T_NUMBER || s.kind == T_TEXT || s.kind == ')' ||
                s.kind == ']';
    }
}

Expr read_match(Reader *r, const Type *want, int statement, int last, int *ends) // after the `if`
{
    Match *m = TEAR_TEMP(r->at, Match, 1);
    begin(m, r, r->s.at);
    m->want = want;
    m->last = last;
    const uint32_t head = r->head;
    r->head = r->paren + 1;
    do
    {
        Scan s = r->s;
        while (over(&s, '('))
        {
        }
        const Scan first = s;
        Expr e = read_expr(r, 0);
        s = first;
        scan_next(&s);
        while (over(&s, ')'))
        {
        }
        matched(m, e, first.kind == T_NAME && s.at == r->s.at ? first.hash : 0);
    } while (read_accept(r, ','));
    r->head = head;
    m->at = r->s.at;
    arms_block(m);
    Expr e = ended(m, statement);
    *ends = m->ends;
    return e;
}

static void over_round(Scan *s) // to after the `)` of the `(` in hand
{
    uint32_t open = 0;
    do
    {
        open += s->kind == '(';
        open -= s->kind == ')';
        scan_next(s);
    } while (open && s->kind != T_END);
}

int read_is_last(const Reader *r)
{
    Scan s = r->s;
    if (s.kind == T_IF)
    {
        for (scan_next(&s); s.kind != '{' && s.kind != T_END;)
        {
            if (s.kind == '(')
            {
                over_round(&s);
            }
            else
            {
                scan_next(&s);
            }
        }
        uint32_t end = s.kind == '{' ? scan_close(s.text, r->p->len, s.at + 1) : 0;
        if (!end || end == r->p->item[r->self].end)
        {
            return end != 0;
        }
        scan_from(&s, end + 1);
    }
    while (s.kind == '.' && s.p[0] == '(')
    {
        scan_next(&s);
        over_round(&s);
    }
    return s.kind == ')' || s.kind == ',' || s.kind == '}' || s.kind == ';' || s.kind == T_END ||
           (s.line && !r->paren);
}

static int is_stage(const Reader *r) // `.(`
{
    if (r->s.kind != '.')
    {
        return 0;
    }
    Scan s = r->s;
    scan_next(&s);
    return s.kind == '(';
}

// `v.(f)`, `v.(+ 2)`, `v.(g())`: a stage that is not arms, from its `.` to after its `)`.
static Expr goes_on(Reader *r, Expr e, const Type *want)
{
    scan_next(&r->s);
    scan_next(&r->s);
    Scan s = r->s;
    r->paren++;
    int name = s.kind == T_NAME, sign = s.kind != '-' && s.kind != '*';
    scan_next(&s);
    if (name && (s.kind == ')' || s.kind == ':'))
    {
        r->paren--;
        return read_stage_call(r, e, 0);
    }
    else if (sign && read_is_operator(r->s.kind))
    {
        read_operators(r, &e, 0);
    }
    else
    {
        e = read_expr_for(r, 0, want);
    }
    r->paren--;
    read_expect(r, ')');
    return e;
}

static int stage_of_arms(const Reader *r)
{
    Scan s = r->s;
    scan_next(&s);
    scan_next(&s);
    if (s.kind == T_NAME && !is_any(&s)) // `xs.(find: f)` is find(xs, f)
    {
        const Scan name = s;
        scan_next(&s);
        if (s.kind == ':' && read_is_called(r, name.hash))
        {
            return 0;
        }
        s = name;
    }
    return read_arm_at(&s);
}

void read_stages_on(Reader *r, Expr *e, const Type *want)
{
    // (the arm of a stage: its `)` closes the stage, and what comes after is of the arm if it is
    // not arms)
    if (r->s.kind != ')')
    {
        return;
    }
    Scan here = r->s;
    scan_next(&r->s);
    if (!is_stage(r) || stage_of_arms(r))
    {
        r->s = here;
        return;
    }
    r->paren--;
    while (is_stage(r) && !stage_of_arms(r))
    {
        *e = goes_on(r, *e, want);
    }
    r->paren++;
    r->closed = 1;
}

static int several_arms(const Reader *r) // before the `)` of this stage
{
    Scan s = r->s;
    for (uint32_t open = 0; s.kind != T_END && (open || s.kind != ')'); scan_next(&s))
    {
        open += s.kind == '(' || s.kind == '[' || s.kind == '{';
        open -= s.kind == ')' || s.kind == ']' || s.kind == '}';
        if (!open && s.kind == ',')
        {
            scan_next(&s);
            return s.kind != ')';
        }
    }
    return 0;
}

Expr read_stages(Reader *r, Expr e, uint64_t name, const Type *want, int statement, int last,
                 int *ends)
{
    *ends = 0;
    while (is_stage(r) && !stage_of_arms(r))
    {
        e = goes_on(r, e, want);
        name = 0;
    }
    if (!is_stage(r))
    {
        return e;
    }
    Match *m = TEAR_TEMP(r->at, Match, 1);
    begin(m, r, r->s.at + 1);
    m->stage = 1;
    m->last = last;
    m->want = want;
    m->end = gate_label(r->g);
    matched(m, e, name);
    do
    {
        scan_next(&r->s);
        scan_next(&r->s);
        r->paren++;
        const int several = several_arms(r);
        r->closed = 0;
        while (!r->closed && r->s.kind != ')')
        {
            if (!read_arm_at(&r->s))
            {
                read_wrong(r, r->s.at,
                           "expected a pattern: a number, a range (`0..9`), a string, true, false, "
                           "a name or _");
            }
            arm(m, several);
            if (!r->closed && !read_accept(r, ',') && r->s.kind != ')')
            {
                read_wrong(r, r->s.at, "expected a ',' between the arms of a stage, or ')'");
            }
        }
        r->paren--;
        if (!r->closed)
        {
            read_expect(r, ')');
        }
        r->closed = 0;
        if (is_stage(r) && !stage_of_arms(r))
        {
            read_wrong(r, r->s.at + 1,
                       "this stage would continue several arms: put it inside the arm it is for");
        }
    } while (is_stage(r));
    e = ended(m, statement);
    *ends = m->ends && m->full;
    return e;
}
