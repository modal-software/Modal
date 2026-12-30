// body.c: a function from its text to its machine code: the text is read once, and what is read
// goes to the tape as it is read; then the backward reads the tape. A short function keeps its tape
// for who calls it. No tape of a long one is kept.
#include "v4/body/number.h"
#include "v4/say/doors.h"

#include "tear/tape/walk.h"

#include <string.h>

TearStrand *read_strand(const Reader *r, uint64_t who)
{
    return who < r->p->nitem + DOORS ? tear_numbered(r->at, (uint32_t)who)
                                     : (TearStrand *)(uintptr_t)who;
}

static GateVal parameter(Reader *r, int ty)
{
    return r->how == READ_FACE ? gate_number(ty, 0) : gate_param(r->g, ty);
}

static const GateVal *parameters(Reader *r, const Type *t) // the values of one that is a function
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < t->nreads; i++)
    {
        const Type *k = t->reads[i].t;
        if (k->kind == TYPE_FUNCTION)
        {
            memcpy(v + n, parameters(r, k), k->values * sizeof *v);
            n += k->values;
        }
        for (uint32_t j = 0; k->kind != TYPE_FUNCTION && j < k->values; j++)
        {
            v[n++] = parameter(r, type_part(k, j));
        }
    }
    return v;
}

// A name that comes in as a parameter, with its values; `v`: they are there already.
static void name_of(Reader *r, uint64_t hash, uint32_t at, const Type *t, int kind,
                    const GateVal *v)
{
    if (t->kind == TYPE_TYPE)
    {
        read_bind(r, hash, at, at ? IS_FAR : IS_TYPE)->t = t->of;
        return;
    }
    Name *n = read_bind(r, hash, at, t->kind == TYPE_FUNCTION ? IS_FUNCTION : kind);
    if (t->kind == TYPE_FUNCTION)
    {
        n->f = (Expr){.kind = EXPR_FUNCTION, .at = at, .t = t, .part = v};
    }
    else if (t->kind == TYPE_ARRAY && kind == IS_VARIABLE && r->how != READ_FACE) // a copy
    {
        const Expr from = {.kind = EXPR_PLACE, .t = t, .place = {.at = *v}};
        const Expr to = read_area(r, t, NULL);
        read_copy_array(r, &to, &from);
        n->kind = IS_ARRAY;
        n->t = t->of->kind == TYPE_SCALAR ? NULL : t;
        n->held = n->t != NULL;
        n->where = to.place.at;
        n->a = (GateArray){to.place.at.a, 0, t->count, t->of->ty};
    }
    else if (t->kind == TYPE_ARRAY && t->of->kind != TYPE_SCALAR)
    {
        n->t = t;
        n->held = n->far = 1;
        n->where = r->how == READ_FACE ? gate_ref(TY_U64, REF_FRAME) : *v;
    }
    else if (t->kind == TYPE_ARRAY)
    {
        n->kind = IS_FIXED;
        n->far = 1;
        n->a = (GateArray){v->a, 0, t->count, t->of->ty};
    }
    else if (read_hold(r, n, t, v))
    {
    }
    else if (t->kind != TYPE_SCALAR)
    {
        n->t = t;
        n->part = v;
        n->var = kind == IS_VARIABLE ? read_new_vars(r, t, v) : 0;
    }
    else if (kind == IS_VARIABLE)
    {
        n->var = gate_var(r->g, t->ty, *v);
    }
    else
    {
        n->v = *v;
    }
}

// The names of the parameters, in a block of their own.
static void bind(Reader *r, const Type *is, const Face *f, const GateVal *const *v)
{
    if (r->how != READ_FACE)
    {
        read_look(r, f->body,
                  f->line || !is->at ? r->p->item[is->item].end
                                     : scan_close(r->s.text, r->p->len, f->body));
    }
    for (uint32_t i = 0; i < f->ntype && r->how != READ_FACE; i++)
    {
        r->block = ++r->blocks;
        read_bind(r, f->type[i].hash, 0, IS_TYPE)->t = f->type[i].t;
    }
    r->block = ++r->blocks;
    for (uint32_t i = 0; i < f->np; i++)
    {
        const Param *q = &f->param[i];
        if (q->place)
        {
            Name *n = read_bind(r, q->hash, q->at, IS_VARIABLE);
            n->t = q->t;
            n->held = n->far = 1;
            n->where = r->how == READ_FACE ? gate_ref(TY_U64, REF_FRAME) : v[i][0];
        }
        else if (!q->type && !q->pattern)
        {
            name_of(r, q->hash, q->at, q->t, q->written ? IS_VARIABLE : IS_PARAM, v[i]);
        }
    }
}

const GateVal *const *read_names(Reader *r, const Type *is, const Face *f)
{
    const GateVal **v = TEAR_TEMP(r->at, const GateVal *, f->np + 1);
    for (uint32_t i = 0; i < f->np; i++)
    {
        const Type *t = f->param[i].place ? type_plain(TY_U64) : f->param[i].t;
        GateVal *one = t->kind == TYPE_FUNCTION ? NULL : TEAR_TEMP(r->at, GateVal, t->values + 1);
        for (uint32_t j = 0; one && j < t->values; j++)
        {
            one[j] = parameter(r, type_part(t, j));
        }
        v[i] = one ? one : parameters(r, t);
    }
    r->block = 0;
    const GateVal *of = parameters(r, is);
    for (uint32_t i = 0; i < is->nreads; i++)
    {
        const TypeReads *k = &is->reads[i];
        if (r->how != READ_FACE || k->at || k->t->kind != TYPE_TYPE) // (there it has them)
        {
            name_of(r, k->hash, k->at, k->t, IS_READ, of);
        }
        of += k->t->values;
    }
    if (f->gives && f->gives->values > !f->fails && r->how != READ_FACE)
    {
        r->result = parameter(r, TY_U64);
    }
    if (!f->patterns && (is->at || !r->p->item[is->item].clause))
    {
        bind(r, is, f, v);
    }
    return v;
}

static int is_assigned(const Reader *r) // `x = ...`
{
    Scan s = r->s;
    scan_next(&s);
    return r->s.kind == T_NAME && s.kind == '=';
}

const Type *read_line_type(Reader *r, uint32_t body)
{
    scan_from(&r->s, body);
    r->paren++;
    if (is_assigned(r))
    {
        read_statement(r);
        return &type_nothing;
    }
    Expr e = read_expr(r, 0);
    const Type *t = e.kind == EXPR_NUMBER ? type_plain(TY_I32) : read_expr_type(&e);
    if (!t || t->kind == TYPE_FUNCTION || t->kind == TYPE_TYPE)
    {
        read_not_yet(r, "a function that gives this");
    }
    return t;
}

// The body of a function, or of one of its clauses. Its names are there.
static void clause(Reader *r, const Type *is, const Face *f)
{
    const Program *p = r->p;
    int ends = 1, some = f->gives->kind != TYPE_NOTHING || f->fails;
    r->face = f;
    if (f->line)
    {
        scan_from(&r->s, f->body);
        uint32_t at = r->s.at;
        r->paren += is->at != 0;
        if (!some && is_assigned(r))
        {
            read_statement(r);
        }
        else
        {
            r->last = some;
            Expr e = read_expr_for(r, 0, some ? read_wants(f) : &type_nothing);
            r->last = 0;
            if (some)
            {
                read_give_back(r, e, at);
            }
            else if (e.kind != EXPR_NOTHING)
            {
                read_wrong(r, at, "this function declares no return type, but returns %s",
                           read_expr_says(r, &e));
            }
        }
        if (!is->at && r->s.at < p->item[is->item].end)
        {
            read_not_yet(r, "what is written here");
        }
    }
    else
    {
        scan_from(&r->s, f->body - 1);
        r->whole = 1;
        ends = read_block(r);
    }
    if (!ends && some)
    {
        uint32_t len;
        const char *name = strand_name(p, is, &len);
        read_wrong(r, (uint32_t)(name - p->text),
                   "'%.*s' returns %s, but its body can reach its end without `return`", (int)len,
                   name, read_type_says(r, f->gives));
    }
}

// Those that take the same types are one function: each asks if the values are its own, and goes on
// to the next if they are not.
static void clauses(Reader *r, const Type *is, const Face *f, const GateVal *const *v)
{
    const Program *p = r->p;
    const uint32_t names = r->nname;
    Match *m = read_clauses(r, f, v);
    Type one = *is;
    for (;;)
    {
        const Item *it = &p->item[one.item];
        uint32_t no = read_clause(r, m, f, is->at ? is->at : it->name);
        bind(r, &one, f, v);
        r->self = one.item;
        clause(r, &one, f);
        gate_return(r->g, (GateVal){0});
        gate_place(r->g, no);
        read_forget(r, names);
        uint32_t next = is->at ? 0 : it->clause;
        if (!next)
        {
            if (f->patterns && f->gives->kind != TYPE_NOTHING)
            {
                uint32_t len;
                const char *name = strand_name(p, &one, &len);
                read_wrong(
                    r, (uint32_t)(name - p->text),
                    "'%.*s' with %u argument%s has clauses with patterns but none after them "
                    "that takes every value: add one last, e.g. `T %.*s(T n): ...`",
                    (int)len, name, f->np, f->np == 1 ? "" : "s", (int)len, name);
            }
            return;
        }
        one = is->narg ? *type_function(r->at, next, 0, NULL, 0, is->arg, is->narg)
                       : (Type){.kind = TYPE_FUNCTION, .item = next};
        f = read_face_of(r, &one);
    }
}

// The whole function, to the tape of r->g. A fault jumps to r->out.
static void read_whole(Reader *r, const Program *p, const TearStrand *s, const Type *is,
                       const Face *f)
{
    r->self = is->item;
    r->who = s->number != TEAR_CHILD ? s->number : (uint64_t)(uintptr_t)s;
    r->face = f;
    if (is->item == p->main && !is->at && f->fails)
    {
        r->s.at = f->body;
        read_not_yet(r, "a main that can fail");
    }
    if (f->gives->kind == TYPE_ARRAY)
    {
        r->s.at = f->body;
        read_not_yet(r, "a function that gives an array");
    }
    const GateVal *const *v = read_names(r, is, f);
    if (f->patterns || (!is->at && p->item[is->item].clause))
    {
        clauses(r, is, f, v);
    }
    else
    {
        clause(r, is, f);
    }
    if (!r->g->dead)
    {
        gate_return(r->g, (GateVal){0});
    }
    gate_close(r->g);
}

// 0: it is not all there (r->fault says why).
static int read_function(Reader *r, const Program *p, const TearStrand *s, const Type *is,
                         const Face *f, uint32_t without)
{
    if (setjmp(r->out))
    {
        return 0;
    }
    gate_open(r->g, r->at, without, r);
    read_whole(r, p, s, is, f);
    return 1;
}

static const GateStats *told(TearAt *a, const Program *p, const Gate *g)
{
    if (!p->tells)
    {
        return NULL;
    }
    GateStats *s = TEAR_KEEP(a, GateStats, 1);
    *s = g->stats;
    return s;
}

// Does it call somebody? Then it is not short, and this says so without reading it: a name just
// before a `(`, that is not of a type.
static int calls(const Program *p, uint32_t body, uint32_t to)
{
    const char *from = p->text + body, *end = p->text + to;
    for (const char *c = from; (c = memchr(c, '(', (size_t)(end - c))); c++)
    {
        const char *n = c;
        while (n > from && scan_is_name(n[-1]))
        {
            n--;
        }
        if (n == c)
        {
            continue;
        }
        Scan s = {.text = p->text};
        scan_from(&s, (uint32_t)(n - p->text));
        if (s.kind == T_NAME && !s.type)
        {
            return 1;
        }
    }
    return 0;
}

const Short *short_step(TearAt *a, const Program *p, TearStrand *s, int plain)
{
    static const Short no;
    const uint32_t without = plain ? GATE_PLAIN : p->without;
    if (s->number != TEAR_CHILD && s->number >= p->nitem)
    {
        return &no;
    }
    uint32_t item, at;
    const int tape = strand_made_of(s, &item, &at);
    const Item *it = &p->item[item];
    if ((it->kind != ITEM_FUNCTION && !at) || it->head != item)
    {
        return &no;
    }
    if (!tape && without & GATE_NO_COPY)
    {
        return &no;
    }
    for (uint32_t bytes = 0; !tape && !at; it = &p->item[it->clause])
    {
        bytes += it->end - it->body;
        if (bytes > SHORT_TEXT || calls(p, it->body, it->end))
        {
            return &no;
        }
        if (!it->clause)
        {
            break;
        }
    }
    const Type *is = strand_type(a, p, s);
    const Face *f = tear_ask(a, tape ? type_strand(a, is) : s, STEP_FACE);
    if (f->fault || f->open)
    {
        return &no;
    }
    if (!tape && at && !f->line)
    {
        uint32_t end = scan_close(p->text, p->len, f->body);
        if (end - f->body > SHORT_TEXT || calls(p, f->body, end))
        {
            return &no;
        }
    }
    Reader r;
    Gate g;
    reader_begin(&r, a, p, &g, tape ? READ_BODY : READ_SHORT);
    // (If it calls somebody, or is wrong, its body will say so.)
    if (read_function(&r, p, s, is, f, without) && (tape || tear_tape_short(&g.t, 0)))
    {
        Short *k = TEAR_KEEP(a, Short, 1);
        *k = (Short){tear_tape_keep(a, &g.t), told(a, p, &g)};
        return k;
    }
    return &no;
}

static void to_code(TearAt *a, const Program *p, Body *b, const TearTape *t, int plain)
{
    b->piece = p->checks ? NULL : tear_backward(a, t, p->back | (plain ? BACK_PLAIN : 0));
    b->tape = p->tells ? tear_tape_keep(a, t) : NULL;
}

const Body *body_step(TearAt *a, const Program *p, TearStrand *s, int plain)
{
    Body *b = TEAR_KEEP(a, Body, 1);
    *b = (Body){0};
    const uint32_t without = plain ? GATE_PLAIN : p->without;
    Gate g;
    if (s->number != TEAR_CHILD && s->number >= p->nitem)
    {
        gate_open(&g, a, without, NULL);
        if (door_read(&g, a, p, s->number - p->nitem))
        {
            gate_close(&g);
            to_code(a, p, b, &g.t, plain);
        }
        return b;
    }
    uint32_t item, at;
    if (strand_made_of(s, &item, &at) || (p->item[item].kind != ITEM_FUNCTION && !at) ||
        p->item[item].head != item) // (a clause is read with the first of them)
    {
        return b;
    }
    const Face *f = tear_ask(a, s, STEP_FACE);
    if (f->fault || f->open)
    {
        return b;
    }
    const Type *is = strand_type(a, p, s);
    const Short *k = plain ? NULL : tear_ask(a, s, STEP_SHORT);
    if (k && k->tape)
    {
        b->stats = k->stats;
        to_code(a, p, b, k->tape, plain);
        return b;
    }
    Reader r;
    const TearTape *open = NULL;
    for (;;)
    {
        reader_begin(&r, a, p, &g, READ_BODY);
        r.same = open;
        if (!read_function(&r, p, s, is, f, without))
        {
            b->fault = r.fault;
            return b;
        }
        // A short function that calls itself is read once more, and has itself in it once.
        if (open || !r.calls_itself || without & GATE_NO_OPEN || !tear_tape_short(&g.t, 1))
        {
            break;
        }
        open = tear_tape_keep(a, &g.t);
    }
    b->stats = told(a, p, &g);
    b->ncaught = r.ncatches;
    b->caught = r.ncatches ? memcpy(TEAR_KEEP(a, Caught, r.ncatches), r.catches,
                                    r.ncatches * sizeof *r.catches)
                           : NULL;
    to_code(a, p, b, &g.t, plain);
    return b;
}

// ---- what is computed now -----------------------------------------------------------------------

#define LINES_MOST 100000000 // of one constant
#define CALLS_MOST 2000

static const TearTape *tape_of(void *ctx, uint64_t who)
{
    Reader *r = ctx;
    if (who >= r->p->nitem && who < r->p->nitem + DOORS)
    {
        return NULL; // what is printed is printed when the program runs
    }
    const Type *is = strand_type(r->at, r->p, read_strand(r, who));
    is = is->code ? is : type_function(r->at, is->item, 0, NULL, 0, NULL, 0);
    uint8_t *name = TEAR_TEMP(r->at, uint8_t, is->len + 1);
    *name = STRAND_TAPE;
    memcpy(name + 1, is->code, is->len);
    const Short *k = tear_ask(r->at, tear_child(r->at, name, is->len + 1), STEP_SHORT);
    if (!k->tape) // it is wrong, and says so itself
    {
        read_leave(r);
    }
    return k->tape;
}

static void *data_of(void *ctx, uint32_t which, int writes)
{
    (void)ctx, (void)which, (void)writes;
    return NULL;
}

static _Noreturn void cannot(Reader *r, const Item *it, uint64_t in, const char *why)
{
    const char *t = r->p->text;
    if (in == WALK_FIRST)
    {
        read_wrong(r, it->name, "'%.*s' cannot be computed by the compiler: %s", (int)it->len,
                   t + it->name, why);
    }
    uint32_t len;
    const char *f = strand_name(r->p, strand_type(r->at, r->p, read_strand(r, in)), &len);
    read_wrong(r, it->name, "'%.*s' cannot be computed by the compiler: '%.*s' %s", (int)it->len,
               t + it->name, (int)len, f, why);
}

static int64_t computed(Reader *r, const Item *it, GateVal v)
{
    static const char mutable[] =
        "uses a mutable module variable (in the compiler it has only its first value)";
    if (r->reads)
    {
        cannot(r, it, WALK_FIRST, mutable);
    }
    if (v.kind == GATE_NUMBER)
    {
        return v.n;
    }
    gate_return(r->g, v);
    gate_close(r->g);
    TearWalk w = {
        .ctx = r, .tape = tape_of, .data = data_of, .lines = LINES_MOST, .calls = CALLS_MOST};
    switch (tear_walk(r->at, &w, &r->g->t, NULL))
    {
    case WALK_DONE:
        return w.value;
    case WALK_STOPPED:
        if (w.in != WALK_FIRST && w.line->a == STOP_DIVISION)
        {
            cannot(r, it, w.in, "divides by zero");
        }
        break;
    case WALK_CANNOT:
        if (w.line->op == OP_LOAD || w.line->op == OP_LOADX || w.line->op == OP_STORE ||
            w.line->op == OP_STOREX)
        {
            cannot(r, it, w.in, mutable);
        }
        break;
    default:
        break;
    }
    r->s.at = it->name;
    read_not_yet(r, "a value that cannot be computed now");
}

static const TearLine *text_line(const Reader *r, GateVal v) // NULL: it is not where a text is
{
    const int is = v.kind == GATE_REF && !ref_is_var(v.a) && !ref_is_place(v.a) &&
                   r->g->t.line[v.a].op == OP_TEXT;
    return is ? &r->g->t.line[v.a] : NULL;
}

static void inside(Reader *r, Face *f, uint32_t where, uint32_t which) // (0: none)
{
    if (which)
    {
        uint32_t (*more)[2] = tear_keep_bytes(r->at, (f->ninside + 1) * sizeof *more, 4);
        if (f->ninside)
        {
            memcpy(more, f->inside, f->ninside * sizeof *more);
        }
        more[f->ninside][0] = where;
        more[f->ninside++][1] = which;
        f->inside = more;
    }
}

void read_module_value(Reader *r, const Item *it, Face *f)
{
    gate_open(r->g, r->at, GATE_NO_COPY, r);
    Expr e = read_expr_for(r, 0, f->gives);
    read_made(r, &e);
    if (r->s.kind != ';' && r->s.kind != T_END && !r->s.line)
    {
        read_not_yet(r, "what is written here");
    }
    f->known = 1;
    if (e.kind == EXPR_NUMBER && !f->gives)
    {
        f->literal = 1;
        f->value = e.n;
        f->gives = type_plain(TY_I32); // (nobody asks)
        return;
    }
    if (e.kind == EXPR_TEXT && (!f->gives || f->gives == &type_text) && it->kind == ITEM_CONSTANT)
    {
        f->gives = &type_text;
        f->value = e.n;
        return;
    }
    if (e.kind == EXPR_TEXT && f->gives == &type_text)
    {
        uint32_t n;
        const char *b = read_text(r, (uint32_t)e.n, &n);
        uint64_t part[2] = {0, n};
        uint8_t *all = TEAR_KEEP(r->at, uint8_t, sizeof part + n);
        memcpy(all, part, sizeof part);
        memcpy(all + sizeof part, b, n);
        f->first = all;
        f->nfirst = (uint32_t)sizeof part + n;
        inside(r, f, 0, n ? sizeof part : 0);
        return;
    }
    if ((f->gives && f->gives->kind == TYPE_UNION) ||
        (e.kind == EXPR_PARTS && (e.t->kind == TYPE_STRUCT || e.t->kind == TYPE_UNION)))
    {
        const GateVal *v = f->gives ? read_parts_as(r, e, f->gives, GOES_FIRST, e.at) : e.part;
        const Type *t = f->gives = f->gives ? f->gives : e.t;
        uint32_t size = t->size, texts = size;
        for (uint32_t i = 0; i < t->values; i++)
        {
            const TearLine *k = text_line(r, v[i]);
            size += k ? (uint32_t)k->b : 0;
        }
        f->nfirst = size;
        uint8_t *all = memset(TEAR_KEEP(r->at, uint8_t, size), 0, size);
        for (uint32_t i = 0; i < t->values; i++)
        {
            const TearLine *k = text_line(r, v[i]);
            if (k)
            {
                memcpy(all + texts, r->g->t.text + k->a, (size_t)k->b);
                inside(r, f, (uint32_t)type_up(t, i), texts);
                texts += (uint32_t)k->b;
                continue;
            }
            if (v[i].kind != GATE_NUMBER || r->reads)
            {
                read_not_yet(r, "a value that cannot be computed now");
            }
            memcpy(all + type_up(t, i), &v[i].n, tear_bits[type_part(t, i)] / 8);
        }
        f->first = all;
        return;
    }
    if ((e.kind != EXPR_NUMBER && e.kind != EXPR_VALUE) ||
        (f->gives && f->gives->kind != TYPE_SCALAR))
    {
        read_not_yet(r, "this value");
    }
    GateVal v = f->gives ? read_as(r, e, f->gives, GOES_FIRST, e.at) : e.v;
    f->gives = type_plain(v.ty);
    f->value = computed(r, it, v);
    if (!tear_signed[f->gives->ty])
    {
        f->value = (__int128)(uint64_t)f->value;
    }
}
