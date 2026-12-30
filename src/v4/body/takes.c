// takes.c: which values does an arm take? Each is tried in order. What the arms take is counted
// (cover.c): one that never runs, two that take the same, and a value that no arm takes are errors
// of who wrote them.
#include "v4/body/arms.h"

#include <stddef.h>
#include <string.h>

int match_type(const Expr *e) // NIL: not a number or a bool
{
    return e->kind != EXPR_VALUE || e->t ? TY_NIL : e->v.kind == GATE_COMPARE ? TY_BOOL : e->v.ty;
}

// A value that is written, or that the module has as a constant: the compiler counts with it.
static int is_known(const Reader *r, const Scan *first, const Expr *e)
{
    Scan s = *first;
    arm_over(&s, '-');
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

int match_fits(__int128 n, int ty)
{
    return n >= number_least(ty) && n <= number_most(ty);
}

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
    if (!match_fits(known_value(&e), ty))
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
    if (arm_is_bool(&first))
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

static Takes pattern(Match *m, uint32_t i, uint32_t no);
static void test(Match *m, uint32_t i, const Takes *t, uint32_t no);
const Type *match_sides(const Match *m, uint32_t i);

// `u64: ...`, `nil: ...`. Of a value or nil, that has no name, the value may be matched at once.
static Takes side_pattern(Match *m, uint32_t i, uint32_t no)
{
    Reader *r = m->r;
    const Scan first = r->s;
    const Type *t = match_sides(m, i);
    const int nil = read_word_is(&first, "nil");
    const Type *is = nil ? &type_nothing : read_type_word(r);
    if (!is && (t->item != NO_ITEM || t->narg != 2))
    {
        read_wrong(r, first.at,
                   "an arm on '%s' names a side, %s: test the side's value inside its arm",
                   read_type_says(r, t), read_sides_say(r, t));
    }
    int which = -1;
    for (uint32_t k = 0; k < t->narg; k++)
    {
        which = is ? (type_same(t->arg[k], is) ? (int)k : which)
                   : (t->arg[k]->kind != TYPE_NOTHING ? (int)k : which);
    }
    if (which < 0)
    {
        read_wrong(r, first.at, "'%.*s' is not a side of '%s', which is %s", (int)first.len,
                   first.text + first.at, read_type_says(r, t), read_sides_say(r, t));
    }
    const uint32_t tag = (uint32_t)which;
    const Takes takes = {TAKES_KNOWN, tag, tag};
    if (is)
    {
        scan_next(&r->s);
        m->side[i] = which;
        return takes;
    }
    test(m, i, &takes, no);
    const Expr whole = m->value[i];
    m->value[i] = read_loaded(r, read_side(r, &whole, (uint32_t)which));
    const Takes of_it = pattern(m, i, no);
    if (of_it.kind == TAKES_KNOWN)
    {
        test(m, i, &of_it, no);
    }
    m->value[i] = whole;
    return (Takes){.kind = TAKES_RUNNING};
}

static Takes error_pattern(Match *m) // `nil: ...`, `empty: ...`
{
    Reader *r = m->r;
    const Scan first = r->s;
    const uint32_t item = first.kind == T_NAME && !read_name(r, first.hash)
                              ? program_find(r->p, first.hash)
                              : UINT32_MAX;
    int64_t number = 0;
    if (!read_word_is(&first, "nil"))
    {
        if (first.kind == T_NAME && item == UINT32_MAX && !read_name(r, first.hash))
        {
            read_wrong(r, first.at, "'%.*s' is not declared", (int)first.len,
                       first.text + first.at);
        }
        if (item == UINT32_MAX || r->p->item[item].kind != ITEM_ERROR)
        {
            read_not_yet(r, "this pattern of an error");
        }
        number = ERROR_OF(item);
    }
    scan_next(&r->s);
    return (Takes){TAKES_KNOWN, number, number};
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
    const int ty = match_type(v);
    Takes t = {.kind = TAKES_RUNNING};
    if (arm_over_condition(&after))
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
    if (arm_is_any(s) || s->kind == T_ELSE)
    {
        scan_next(s);
        t.kind = TAKES_ANY;
        return t;
    }
    if (read_is_slice(v))
    {
        return text_pattern(m, i, no);
    }
    if (match_sides(m, i) && m->on_params)
    {
        read_wrong(r, m->at, "a union is opened by name: `if v { ... }`");
    }
    if (match_sides(m, i))
    {
        return side_pattern(m, i, no);
    }
    if (read_is_error(v))
    {
        return error_pattern(m);
    }
    const Type *of = read_expr_type(v);
    if (of && of->kind == TYPE_REF && of->of->kind == TYPE_UNION)
    {
        read_wrong(r, v->at,
                   "this is a reference to a union: open what it refers to, `if *v { ... }`");
    }
    if (!ty)
    {
        read_not_yet(r, "arms on this value");
    }
    after = first;
    arm_over(&after, '-');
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
        if (arm_over_end(&after))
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
    int te = e.kind == EXPR_NUMBER ? TY_I64 : match_type(&e);
    if (!te || (te == TY_BOOL) != (ty == TY_BOOL))
    {
        if (e.kind == EXPR_NUMBER)
        {
            read_wrong(r, first.at, "a number pattern needs an integer value to match, not %s",
                       read_expr_says(r, v));
        }
        if (arm_is_bool(&first))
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
        if (ty != TY_BOOL && !match_fits(t.lo, ty))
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

const Type *match_sides(const Match *m, uint32_t i) // NULL: it is not a union
{
    const Type *t = read_expr_type(&m->value[i]);
    return t && t->kind == TYPE_UNION ? t : NULL;
}

// What of the value i is a number to be matched, and the most it can be.
static int number_of(const Match *m, uint32_t i, GateVal *v, __int128 *most)
{
    const Type *u = match_sides(m, i);
    const int which = u || read_is_error(&m->value[i]);
    const int ty = u ? TY_U8 : which ? TY_U64 : match_type(&m->value[i]);
    *v = which ? m->tag[i] : m->value[i].v;
    *most = u ? u->narg - 1 : ty == TY_BOOL ? 1 : number_most(ty);
    return ty;
}

// The value i is in lo..hi, or it goes to `no`.
static void test(Match *m, uint32_t i, const Takes *t, uint32_t no)
{
    Gate *g = m->r->g;
    GateVal v;
    __int128 most;
    const int ty = number_of(m, i, &v, &most);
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
    if (t->hi < most)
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

// Of a call that can fail: `u64: ...` is its value, `error: ...` any error, `empty: ...` that one,
// and all else is matched with the value. An arm that never runs is no error here, as in v2.
static void of_failing(Match *m, uint32_t no)
{
    Reader *r = m->r;
    Gate *g = r->g;
    const Scan first = r->s;
    const Type *t = read_expr_type(&m->value[0]);
    const GateVal none = gate_number(TY_U64, 0);
    const uint32_t item = first.kind == T_NAME && !read_name(r, first.hash)
                              ? program_find(r->p, first.hash)
                              : UINT32_MAX;
    m->side[0] = SIDE_WHOLE;
    if (item != UINT32_MAX && r->p->item[item].kind == ITEM_ERROR)
    {
        const GateVal one = gate_number(TY_U64, ERROR_OF(item));
        gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, m->error, one), no);
        scan_next(&r->s);
        return;
    }
    if (read_word_is(&first, "error"))
    {
        if (!m->valued)
        {
            gate_jump_false(g, gate_op(g, OP_NE, TY_U64, m->error, none), no);
        }
        m->errored = 1;
        scan_next(&r->s);
        return;
    }
    if (arm_is_any(&first) || first.kind == T_ELSE)
    {
        m->valued = m->errored = 1;
        scan_next(&r->s);
        return;
    }
    if (!m->errored)
    {
        gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, m->error, none), no);
    }
    const int nil = read_word_is(&first, "nil");
    const Type *is = nil ? t : read_type_word(r);
    if (is && type_same(is, t))
    {
        m->valued = 1;
        scan_next(&r->s);
        return;
    }
    if (is)
    {
        read_wrong(r, first.at, "'%.*s' is not the value's type, %s", (int)first.len,
                   first.text + first.at, read_type_says(r, t));
    }
    Scan after = first;
    if (arm_over_condition(&after))
    {
        read_wrong(r, first.at,
                   "a condition is not a pattern of a call that can fail yet: take the value (`%s: "
                   "...`) and test it inside the arm",
                   read_type_says(r, t));
    }
    const Takes takes = pattern(m, 0, no);
    if (takes.kind == TAKES_KNOWN)
    {
        GateVal v;
        __int128 most;
        char part[100];
        const int ty = number_of(m, 0, &v, &most);
        if (!m->valued)
        {
            cover_take(r->at, &m->cover[0], takes.lo, takes.hi, part, sizeof part);
            m->valued = cover_full(&m->cover[0], number_least(ty), most);
        }
        if (!m->valued)
        {
            test(m, 0, &takes, no);
        }
    }
}

// From the start of an arm to after its `:`. Goes to the label it gives if the arm is not it.
uint32_t match_patterns(Match *m)
{
    Reader *r = m->r;
    Scan *s = &r->s;
    const Scan first = *s;
    const uint32_t no = gate_label(r->g);
    if (m->fails)
    {
        of_failing(m, no);
        m->full = m->valued && m->errored;
        read_expect(r, ':');
        return no;
    }
    Scan after = first;
    int group = !(arm_over_condition(&after) && after.kind == ':') && read_accept(r, '(');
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
            if (!arm_over_condition(&t2) && !arm_over_pattern(&t2))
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
            GateVal v;
            __int128 most;
            const int ty = number_of(m, 0, &v, &most);
            m->full = cover_full(&m->cover[0], number_least(ty), most);
            if (!m->full)
            {
                test(m, 0, &one, no);
            }
        }
    }
    read_expect(r, ':');
    return no;
}

void match_begin(Match *m, Reader *r, uint32_t at)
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
    match_begin(m, r, r->s.at);
    m->cover[VALUES_MOST] = (Cover){0};
    for (uint32_t i = 0; i < f->np; i++)
    {
        const Type *t = f->param[i].t;
        if (m->n == VALUES_MOST)
        {
            read_not_yet(r, "clauses with so many parameters");
        }
        m->cover[m->n] = (Cover){0};
        m->side[m->n] = -1;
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
