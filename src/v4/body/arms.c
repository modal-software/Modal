// arms.c: `if v { 0: a, 1..9: b, _: c }`, the stages `v.(0: a).(_: b)`, and a body that is arms on
// its parameters. Each arm is written as it is read (takes.c says which values are its own).
//
// As a value, all arms give one type. A number has none: until some arm says which, those that are
// only a number are written after the others.
#include "v4/body/arms.h"

#include <stdio.h>
#include <string.h>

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
    if (m->last && !m->t && read_gives_back(r, &e))
    {
        const int is = read_is_error(&e) ? 2 : 1;
        if (r->face->fails && m->returns && m->returns != is)
        {
            read_wrong(r, at,
                       "this arm gives %s, but the arms above give %s: every arm of a match used "
                       "as a value gives the same type",
                       read_expr_says(r, &e),
                       is == 1 ? "error" : read_type_says(r, r->face->gives));
        }
        m->returns = is;
        read_give_back(r, e, at);
        return;
    }
    if (!m->t && !m->nlater && m->want &&
        (m->want->kind == TYPE_UNION || m->want->kind == TYPE_ERROR) && read_goes(&e, m->want))
    {
        m->t = m->want;
        m->var = new_vars(g, m->t);
    }
    if (m->t && (m->t->kind == TYPE_UNION || m->t->kind == TYPE_ERROR) && read_goes(&e, m->t))
    {
        m->sees = e.sees > m->sees ? e.sees : m->sees;
        read_kept(r, &e, UINT32_MAX);
        read_set_vars(r, m->var, m->t, read_parts_as(r, e, m->t, GOES_FIRST, at));
        return;
    }
    if (t && t->kind == TYPE_NOTHING)
    {
        read_not_yet(r, "an arm that gives nil");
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

static int is_function_alone(const Reader *r) // `double`, and then the arm ends
{
    Scan s = r->s;
    if (s.kind != T_NAME || !read_is_called(r, s.hash))
    {
        return 0;
    }
    scan_next(&s);
    return s.kind == ')' || s.kind == ',' || s.kind == '}' || s.line;
}

// After the `:` of an arm. In a stage, what goes on from its value (`.(0: a).(f)`) is of it too.
static void result(Match *m, uint32_t at, int alone)
{
    Reader *r = m->r;
    Expr e = {.kind = EXPR_NOTHING};
    uint32_t names = r->nname, block = r->block, promises = r->g->npromise;
    r->block = ++r->blocks;
    const Type *wants = read_wants(r->face);
    int back = m->on_params && wants->kind != TYPE_NOTHING, ends = 0;
    const Scan first = r->s;
    Expr side = {.kind = EXPR_NOTHING};
    for (uint32_t i = 0; i < m->n; i++)
    {
        if (m->side[i] >= 0 && m->name[i])
        {
            read_named_side(r, m->name[i], &m->value[i], (uint32_t)m->side[i], m->far[i]);
        }
    }
    if (m->stage && m->side[0] != -1 && is_function_alone(r))
    {
        side = m->side[0] == SIDE_WHOLE ? m->value[0]
                                        : read_side(r, &m->value[0], (uint32_t)m->side[0]);
        side = read_loaded(r, side);
        e = read_stage_call(r, side, 1);
    }
    else
    {
        ends = read_statement_value(r, &e, back ? wants : m->want, back || (m->last && !alone));
    }
    if (m->statement && read_is_error(&e) && !e.len)
    {
        read_goes_up(r, e.part[0], first.at, 0);
        e = (Expr){.kind = EXPR_NOTHING, .at = first.at};
    }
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
    const uint32_t at = r->s.at, no = match_patterns(m);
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
    const Type *t = read_expr_type(&e);
    if (t && t->kind == TYPE_NOTHING && e.kind == EXPR_PARTS)
    {
        read_not_yet(r, "a match of nil");
    }
    m->tag[m->n] = t && t->kind == TYPE_UNION ? read_tag(r, &e)
                   : read_is_error(&e)        ? e.part[0]
                                              : (GateVal){0};
    m->side[m->n] = -1;
    m->far[m->n] = 0;
    // (its name may change in an arm, but the others were tried before)
    m->value[m->n] = e;
    m->name[m->n] = name;
    m->cover[m->n++] = (Cover){0};
}

// Of a union: the side that no arm took, if it is the only one, and is not nil.
static int side_left(Match *m)
{
    Reader *r = m->r;
    const Type *t = match_sides(m, 0);
    int left = -1, n = 0, nil = 0;
    char says[200] = "";
    for (uint32_t i = 0; i < t->narg; i++)
    {
        const uint32_t tag = i;
        int taken = 0;
        for (uint32_t k = 0; k < m->cover[0].n; k++)
        {
            taken |= m->cover[0].range[k].lo <= tag && m->cover[0].range[k].hi >= tag;
        }
        if (!taken)
        {
            left = (int)i;
            nil |= t->arg[i]->kind == TYPE_NOTHING;
            const char *name =
                t->arg[i]->kind == TYPE_NOTHING ? "nil" : read_type_says(r, t->arg[i]);
            const size_t was = strlen(says);
            snprintf(says + was, sizeof says - was, "%s%s", n++ ? ", " : "", name);
        }
    }
    if (n != 1 || nil || !m->stage)
    {
        read_wrong(r, m->at,
                   "not every side of '%s' is taken: no arm takes %s. Add it, or end with `_: "
                   "...`, which takes the rest",
                   read_type_says(r, t), says);
    }
    return left;
}

static void not_all(Match *m)
{
    Reader *r = m->r;
    const int ty = m->n == 1 ? match_type(&m->value[0]) : TY_NIL;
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

// Of a call that can fail, what no arm took: the value goes on, the error up, or to its name.
static void goes_past(Match *m, int value)
{
    Reader *r = m->r;
    Gate *g = r->g;
    const GateVal none = gate_number(TY_U64, 0);
    if (!m->valued)
    {
        const uint32_t no = gate_label(g);
        if (!m->errored)
        {
            gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, m->error, none), no);
        }
        if (value)
        {
            const Expr all = read_loaded(r, m->value[0]);
            const Type *t = read_expr_type(&all);
            if (m->t ? !read_goes(&all, m->t)
                     : m->nlater && (t->kind != TYPE_SCALAR || t->ty == TY_BOOL))
            {
                read_wrong(r, m->at,
                           "a value no arm takes goes on, but it is %s and the arms give %s: add "
                           "`%s: ...` or `_: ...`",
                           read_type_says(r, t), m->t ? read_type_says(r, m->t) : "int",
                           read_type_says(r, t));
            }
            put(m, all, m->at);
        }
        gate_jump(g, m->end);
        gate_place(g, no);
        m->ends &= g->dead;
    }
    if (m->errored)
    {
        return;
    }
    if (!m->bound)
    {
        read_goes_up(r, m->error, m->called, 1);
        return;
    }
    if (value && m->t) // (the value of what failed is all zero)
    {
        GateVal *v = TEAR_TEMP(r->at, GateVal, m->t->values + 1);
        for (uint32_t i = 0; i < m->t->values; i++)
        {
            v[i] = gate_number(type_part(m->t, i), 0);
        }
        read_set_vars(r, m->var, m->t, v);
    }
    else if (value)
    {
        put(m, (Expr){.kind = EXPR_NUMBER, .at = m->at}, m->at);
    }
    if (!g->dead)
    {
        gate_jump(g, m->end);
    }
    m->ends = 0;
}

// After the arms: the value, if there is one.
static Expr ended(Match *m, int statement)
{
    Reader *r = m->r;
    Gate *g = r->g;
    const Expr nothing = {.kind = EXPR_NOTHING, .at = m->at};
    int value = m->gives && !statement && !m->on_params;
    if (!m->full && m->fails)
    {
        goes_past(m, value);
    }
    else if (!m->full && m->n == 1 && match_sides(m, 0))
    {
        const Expr left = read_side(r, &m->value[0], (uint32_t)side_left(m));
        if (value)
        {
            put(m, read_loaded(r, left), m->at);
            gate_jump(g, m->end);
        }
        m->ends = 0;
    }
    else if (!m->full)
    {
        if (value && m->n == 1 && !m->stage && read_is_error(&m->value[0]))
        {
            read_not_yet(r, "which errors may come here");
        }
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
        else if (!statement && !m->stage &&
                 (!m->on_params || read_wants(r->face)->kind != TYPE_NOTHING))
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
            ty = match_fits(m->later[i].n, TY_I32) ? ty : TY_I64;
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
    match_begin(m, r, r->s.at);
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

static int is_path(const Scan *at) // `x`, `*x`, `x.a`, and nothing more
{
    Scan s = *at;
    arm_over(&s, '*');
    while (s.kind == T_NAME)
    {
        scan_next(&s);
        if (!arm_over(&s, '.'))
        {
            return s.kind == '{' || s.kind == ',';
        }
    }
    return 0;
}

Expr read_match(Reader *r, const Type *want, int statement, int last, int *ends) // after the `if`
{
    Match *m = TEAR_TEMP(r->at, Match, 1);
    match_begin(m, r, r->s.at);
    m->want = want;
    m->last = last;
    m->statement = statement;
    const uint32_t head = r->head;
    r->head = r->paren + 1;
    do
    {
        Scan s = r->s;
        while (arm_over(&s, '(') || arm_over(&s, '*'))
        {
        }
        const Scan first = s;
        const int far = r->s.kind == '*';
        r->target = is_path(&r->s) ? 2 : 0; // (an arm may write in the side it opens)
        Expr e = read_expr(r, 0);
        r->target = 0;
        e = e.kind == EXPR_PLACE && e.t->kind == TYPE_UNION ? e : read_loaded(r, e);
        s = first;
        scan_next(&s);
        while (arm_over(&s, ')'))
        {
        }
        matched(m, e, first.kind == T_NAME && s.at == r->s.at ? first.hash : 0);
        m->far[m->n - 1] = (uint8_t)far;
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
    if (s.kind == T_NAME && !arm_is_any(&s)) // `xs.(find: f)` is find(xs, f)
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

int read_takes_arms(const Reader *r)
{
    return is_stage(r) && stage_of_arms(r);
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
    match_begin(m, r, r->s.at + 1);
    m->stage = 1;
    m->statement = statement;
    m->last = last;
    m->want = want;
    m->end = gate_label(r->g);
    if (r->failed && r->failed_at == r->s.at) // (the call left its error to these arms)
    {
        const Type *is = read_expr_type(&e);
        if (is->kind == TYPE_UNION)
        {
            read_wrong(r, m->at + 1,
                       "this call gives %s, or an error: take the error first, `v, e := f(...)`, "
                       "and open v",
                       read_type_says(r, is));
        }
        m->fails = 1;
        m->error = r->failed->part[0];
        m->called = r->failed->at;
        m->bound = r->failed_to != NULL;
        if (m->bound)
        {
            *r->failed_to = *r->failed;
        }
    }
    r->failed = NULL;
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
    r->caught_at = m->bound ? r->s.at : r->caught_at;
    *ends = m->ends && (m->full || (m->fails && m->valued));
    return e;
}
