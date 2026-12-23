// checked.c (v3): what the check of a body asked of the rest of the program, and what it gave.
//
// A body reaches the rest by the names in it, and every name is looked up in one place (scope_find),
// which notes the question: this name, in this scope. The questions are kept, not the answers. A check
// that was kept may be used again when its own text is the same and the same questions have the same
// answers in the program as it is now: a name that was not there and now is, is another answer. What an
// answer is, is the face of what is found (reads.c), down to the last struct it speaks of.
//
// What a check gives: what is known of each node, what was said of it, and what it left for after the
// bodies (calls, writes, views that are kept).
//
// MODAL3_CHECKS=FILE writes both for every body, with the questions in words. MODAL3_ASK=FILE takes the
// file another compile wrote and answers its questions here: a body with the same text and the same
// answers has to be given what it was given there (tests/keys_diff.py --check is the judge). Nobody
// keeps a check yet: this is the proof that one could be.
#include "v3/sema/reads.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum
{
    ASK_NAME = 'n',   // a name, in a scope
    ASK_FOUND = 'f',  // what the check found of a function, or the ones of its name after it
    ASK_PLACE = 'p',  // the line a declaration is written in
    ASK_MEMBER = 'm', // a name nothing declares (by its token in the body): is it some struct's member?
    ASK_WILD = 'w',   // the same: may a `.*` import bring it?
    ASK_TYPE = 't',   // std's `type`: which files of std were read is not a name
    ASK_OWN = 'o',    // the line the body is written in
    ASK_SELF = 's',   // ASK_FOUND, of the specialization the body is of
    ASK_SPEC = 'S',   // ASK_FOUND, of another specialization
    ASK_GIVEN = 'g',  // ASK_FOUND, of a function that one was made for (a literal has no name)
    ASK_NEVER = '!',  // something with no name to ask it by again: this check is good for once
} AskKind;

struct Question
{
    AskKind kind;
    const Scope *in;
    const char *name;
    uint32_t len;
    uint32_t tok; // from where the body begins
    const Sym *s;
};

#define NOTES (&regions[REGION_EMIT]) // (a job makes them: what the check keeps is frozen then)

_Thread_local Checked *checking;

Checked *checked_start(Ck *c, const Mod *m, const Node *decl, uint32_t spec)
{
    Checked *k = REGION_ZNEW(NOTES, Checked, 1);
    Extent e = extent_of(decl, NULL);
    k->decl = decl, k->spec = spec, k->unit = m->id, k->from = e.from, k->to = e.to;
    // (before the check, which writes in the tree)
    k->text = mix(mix_source(1, m, decl, NULL), (uint64_t)c->implicit_self);
    k->out = checking; // (a function made for a type may be checked in the middle of the one that calls it)
    checking = k;
    return k;
}

void checked_end(void)
{
    checking = checking ? checking->out : NULL;
}

// ---- the questions -------------------------------------------------------------------------------

static void ask(Question q)
{
    Checked *k = checking;
    for (uint32_t i = 0; i < k->asked.len; i++)
    {
        const Question *o = &k->asked.data[i];
        if (o->kind == q.kind && o->in == q.in && o->s == q.s && o->tok == q.tok && o->len == q.len &&
            !memcmp(o->name, q.name, q.len))
        {
            return;
        }
    }
    VEC_PUSH(NOTES, &k->asked, q);
}

void scope_told(const Scope *in, const char *name, uint32_t len)
{
    ask((Question){.kind = ASK_NAME, .in = in, .name = name, .len = len});
}

void reads_found(const Sym *s)
{
    if (checking)
    {
        ask((Question){.kind = ASK_FOUND, .s = s, .name = ""});
    }
}

void reads_place_of(const Sym *s)
{
    if (checking)
    {
        ask((Question){.kind = ASK_PLACE, .s = s, .name = ""});
    }
}

void reads_std_type(void)
{
    if (checking)
    {
        ask((Question){.kind = ASK_TYPE, .name = ""});
    }
}

void reads_own_place(void)
{
    if (checking)
    {
        ask((Question){.kind = ASK_OWN, .name = ""});
    }
}

void reads_beyond(uint32_t tok, int member)
{
    if (checking)
    {
        ask((Question){.kind = member ? ASK_MEMBER : ASK_WILD, .tok = tok - checking->from, .name = ""});
    }
}

// ---- what it gave --------------------------------------------------------------------------------

void checked_said(const Ck *c, DiagCode code, uint32_t tok, const char *const *args)
{
    Checked *k = checking;
    if (!k)
    {
        return;
    }
    const Mod *home = mod_at(c->ms, k->unit);
    uint32_t from = c->m == home ? ck_tok(home, k->from)->start : 0;
    if (c->m != home) // (it is shown at the call that had it made)
    {
        ask((Question){.kind = ASK_NEVER, .name = ""});
    }
    k->said = mix(mix(k->said, code), ck_tok(c->m, tok)->start - from);
    for (uint32_t i = 0; i < 4; i++)
    {
        k->said = args[i] ? mix_text(k->said, args[i], strlen(args[i])) : mix(k->said, 0);
    }
}

void checked_fact(Ck *c, int what, const Sym *s, uint32_t tok, uint64_t v)
{
    Checked *k = checking;
    if (!k)
    {
        return;
    }
    const Mod *home = mod_at(c->ms, k->unit);
    uint64_t h = mix(mix(k->facts, (uint64_t)what), v);
    Faces f = {.own = k};
    faces_of(&f);
    h = s ? mix_name(c, h, s) : mix(h, 0);
    faces_of(NULL);
    int here = tok && tok != TOK_SYNTH_AMP && c->m == home;
    k->facts = mix(h, here ? ck_tok(home, tok)->start - ck_tok(home, k->from)->start : 0);
}

typedef struct
{
    Ck *c;
    const Checked *k;
    uint64_t h;
    uint32_t nth;
} Given;

static unsigned given_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Given *g = ctx;
    uint32_t turn;
    if (n != g->k->decl && unwritten_fn(g->c, n, &turn))
    {
        return ~0u; // (a body by itself)
    }
    g->nth++;
    g->h = mix(g->h, (uint64_t)n->kind << 32 | (uint64_t)n->flags << 16 | n->aux); // (the check may write there)
    const NodeInfo *i = ck_info(g->c, n, 0);
    if (!i)
    {
        return 0;
    }
    uint64_t h = mix(mix_type(g->c, mix(g->h, g->nth), i->type), (uint64_t)i->value);
    h = mix(mix(mix(h, i->known), (uint64_t)i->side), (uint64_t)i->open);
    h = i->ref ? mix_name(g->c, h, i->ref) : mix(h, 0);
    g->h = i->body ? mix_name(g->c, h, i->body) : mix(h, i->made != NULL);
    if (i->made && i->made != n)
    {
        ast_walk(i->made, given_visit, g);
    }
    return 0;
}

static uint64_t given(Ck *c, const Checked *k)
{
    Given g = {c, k, mix(k->said, k->facts), 0};
    Faces f = {.own = k};
    faces_of(&f);
    ast_walk(k->decl, given_visit, &g);
    faces_of(NULL);
    return g.h;
}

// ---- the answers ---------------------------------------------------------------------------------

// The i-th function the specialization the body is of was made for (NULL: that one is a type, a length).
static const Sym *given_function(Ck *c, const Checked *k, uint32_t i)
{
    TypeId t;
    uint32_t len;
    const Sym *fn = NULL;
    return k->spec && spec_given(spec_by_id(c, k->spec), i, &t, &len, &fn) ? fn : NULL;
}

static int is_here(const Checked *k, const Sym *s) // in the text of the body
{
    return s->unit == k->unit && s->tok >= k->from && s->tok <= k->to;
}

// The key of k's body with these questions, in the program as it is now.
static uint64_t answered(Ck *c, const Checked *k, const Question *q, uint32_t n)
{
    Mod *m = mod_at(c->ms, k->unit);
    Faces f = {.own = k, .grows = 1};
    faces_of(&f);
    uint64_t h = k->spec ? mix_fn(c, k->text, spec_sym(c, k->spec - 1)) : k->text;
    for (uint32_t i = 0; i < n; i++, q++)
    {
        const Sym *s = q->s;
        switch (q->kind)
        {
        case ASK_NAME:
            s = q->in ? scope_find(q->in, q->name, q->len) : NULL;
            h = mix(h, s ? face(c, (Sym *)s) : 0);
            break;
        case ASK_SELF:
            s = k->spec ? spec_sym(c, k->spec - 1) : NULL;
            h = mix(h, s ? face(c, (Sym *)s) : 0);
            break;
        case ASK_GIVEN:
            s = given_function(c, k, q->tok);
            h = mix(h, s ? face(c, (Sym *)s) : 0);
            break;
        case ASK_FOUND:
        case ASK_SPEC:
            h = mix(h, s ? face(c, (Sym *)s) : 0);
            break;
        case ASK_PLACE:
            h = s ? mix_place(h, mod_at(c->ms, s->unit), s->tok) : mix(h, 0);
            break;
        case ASK_MEMBER:
            s = member_named(c, k->from + q->tok);
            h = s ? mix_text(h, s->owner->name, s->owner->len) : mix(h, 0);
            break;
        case ASK_WILD:
            h = mix(h, (uint64_t)wildcard_provides(c, k->from + q->tok));
            break;
        case ASK_TYPE:
            s = module_std_type(c->ms);
            h = mix(h, s ? face(c, (Sym *)s) : 0);
            break;
        case ASK_OWN:
            h = mix_place(h, m, k->from);
            break;
        case ASK_NEVER:
            h = mix(h, 1);
            break;
        }
    }
    for (uint32_t i = 0; i < f.more.len; i++)
    {
        h = mix(h, face(c, (Sym *)f.more.data[i]));
    }
    faces_of(NULL);
    return h;
}

// ---- in words ------------------------------------------------------------------------------------

#define WORDS 512

// Words are put after the ones already in `out`; when they do not fit, or there are none that last from
// one compile to the next, `lost` is set and the question is not asked again.
typedef struct
{
    char out[WORDS];
    uint32_t n;
    int lost;
} Words;

static __attribute__((format(printf, 2, 3))) void put(Words *w, const char *form, ...)
{
    va_list args;
    va_start(args, form);
    int n = vsnprintf(w->out + w->n, WORDS - w->n, form, args);
    va_end(args);
    w->lost |= n < 0 || (uint32_t)n >= WORDS - w->n;
    w->n = w->lost ? 0 : w->n + (uint32_t)n;
}

static void type_words(Ck *c, Words *w, TypeId t);

// `path|outer.pair(u8)`: the file, and the struct by where it is and what it was made for.
static void struct_words(Ck *c, Words *w, const Sym *st)
{
    put(w, "%s|", mod_at(c->ms, st->unit)->unit.path);
    for (const Sym *o = st->owner; o; o = o->owner)
    {
        put(w, "%.*s.", (int)o->len, o->name);
    }
    put(w, "%.*s", (int)st->len, st->name);
    const TypeId *types;
    uint32_t n;
    if (st->made && typefn_of(c, type_sym(&c->ts, T_STRUCT, (Sym *)st), &types, &n))
    {
        for (uint32_t i = 0; i < n; i++)
        {
            put(w, i ? "," : "(");
            type_words(c, w, types[i]);
        }
        put(w, ")");
    }
}

static void type_words(Ck *c, Words *w, TypeId t)
{
    char text[WORDS];
    TypeKind k = type_kind(&c->ts, t);
    if (k == T_STRUCT)
    {
        struct_words(c, w, type_symbol(&c->ts, t));
    }
    else if (k == T_ARRAY || k == T_PTR || k == T_SLICE || k == T_DYN || k == T_DYN_MUT)
    {
        put(w, "%u:%u ", (unsigned)k, k == T_ARRAY ? type_len(&c->ts, t) : 0);
        type_words(c, w, type_ref(&c->ts, t));
    }
    else
    {
        put(w, "%s", type_str(&c->ts, t, text, sizeof(text)));
    }
}

static void scope_words(Ck *c, Words *w, const Scope *in)
{
    if (in && in->owner)
    {
        struct_words(c, w, in->owner);
        return;
    }
    for (uint32_t i = 0; in && i < c->ms->mods.len; i++)
    {
        const Mod *m = mod_at(c->ms, i);
        if (m->r.scope == in)
        {
            put(w, "%s|", m->unit.path);
            return;
        }
    }
    w->lost = 1;
}

static int is_scope(Ck *c, const Scope *in, const char *words)
{
    Words now = {.n = 0};
    scope_words(c, &now, in);
    return !now.lost && !strcmp(now.out, words);
}

static const Scope *scope_of_words(Ck *c, const char *words)
{
    for (uint32_t i = 0; i < c->ms->mods.len; i++)
    {
        const Mod *m = mod_at(c->ms, i);
        size_t path = strlen(m->unit.path);
        if (!m->r.scope || strncmp(words, m->unit.path, path) || words[path] != '|')
        {
            continue;
        }
        if (!words[path + 1])
        {
            return m->r.scope;
        }
        for (uint32_t k = 0; k < m->r.syms.len; k++)
        {
            const Sym *s = m->r.syms.data[k];
            if (s->kind == SYM_STRUCT && s->members && is_scope(c, s->members, words))
            {
                return s->members;
            }
        }
    }
    const Sym *made; // (the structs type functions gave: their members are in the file of the function)
    for (uint32_t i = 0; (made = typefn_made(c, i)); i++)
    {
        if (made->members && is_scope(c, made->members, words))
        {
            return made->members;
        }
    }
    return NULL;
}

// A declaration: its scope, its name, and which of the ones of that name it is.
static void sym_words(Ck *c, Words *w, const Sym *s)
{
    const Scope *in = s->owner ? s->owner->members : mod_at(c->ms, s->unit)->r.scope;
    uint32_t nth = 0;
    const Sym *o = in ? scope_find(in, s->name, s->len) : NULL;
    for (; o && o != s; o = o->next_overload)
    {
        nth++;
    }
    scope_words(c, w, in);
    put(w, "\t%.*s\t%u", (int)s->len, s->name, nth);
    w->lost |= !o;
}

static void spec_words(Ck *c, Words *w, const Checked *k, const Spec *sp)
{
    sym_words(c, w, spec_generic(sp));
    for (char *p = w->out; *p; p++)
    {
        *p = *p == '\t' ? ' ' : *p; // (it is one word)
    }
    uint32_t len;
    const Sym *fn;
    for (TypeId i = 0, t; spec_given(sp, i, &t, &len, &fn); i++)
    {
        put(w, " ");
        t ? type_words(c, w, t) : (void)0;
        put(w, ":%u:", len);
        if (fn && scope_find(mod_at(c->ms, fn->unit)->r.scope, fn->name, fn->len) == fn)
        {
            put(w, "%s|%.*s", mod_at(c->ms, fn->unit)->unit.path, (int)fn->len, fn->name);
        }
        else if (fn)
        {
            const Mod *m = mod_at(c->ms, k->unit);
            put(w, "%u", ck_tok(m, fn->tok)->start - ck_tok(m, k->from)->start);
            w->lost |= !is_here(k, fn);
        }
    }
}

static void question_write(Ck *c, FILE *out, const Checked *k, const Question *q)
{
    Words w = {.n = 0};
    int kind = q->kind;
    const Spec *sp = spec_of(c, q->s);
    if (kind == ASK_NAME)
    {
        scope_words(c, &w, q->in);
        put(&w, "\t%.*s", (int)q->len, q->name);
    }
    else if (kind == ASK_FOUND && sp)
    {
        kind = k->spec && spec_sym(c, k->spec - 1) == q->s ? ASK_SELF : ASK_SPEC;
        kind == ASK_SPEC ? spec_words(c, &w, k, sp) : (void)0;
    }
    else if (kind == ASK_FOUND || kind == ASK_PLACE)
    {
        sym_words(c, &w, q->s);
        if (w.lost && is_here(k, q->s))
        {
            return; // (a literal of this very body: the text says it)
        }
        for (uint32_t i = 0; w.lost && kind == ASK_FOUND && i < SPEC_GIVEN; i++)
        {
            if (given_function(c, k, i) == q->s)
            {
                kind = ASK_GIVEN;
                w = (Words){.n = 0};
                put(&w, "%u", i);
            }
        }
    }
    else if (kind == ASK_MEMBER || kind == ASK_WILD)
    {
        put(&w, "%u", q->tok);
    }
    fprintf(out, w.lost ? "\t%c" : w.n ? "\t%c\t%s" : "\t%c", w.lost ? ASK_NEVER : kind, w.out);
}

// The same words read back (*at: the next one, between tabs). A scope that is not here has no name in it.
static char *word(char **at)
{
    char *w = *at, *end = w ? strchr(w, '\t') : NULL;
    if (end)
    {
        *end = 0;
    }
    *at = end ? end + 1 : NULL;
    return w ? w : "";
}

static Question question_read(Ck *c, const Checked *k, char **at)
{
    Question q = {.kind = (AskKind)*word(at), .name = ""};
    if (q.kind == ASK_NAME || q.kind == ASK_FOUND || q.kind == ASK_PLACE)
    {
        q.in = scope_of_words(c, word(at));
        q.name = word(at);
        q.len = (uint32_t)strlen(q.name);
    }
    if (q.kind == ASK_FOUND || q.kind == ASK_PLACE)
    {
        q.s = q.in ? scope_find(q.in, q.name, q.len) : NULL;
        for (long nth = atol(word(at)); q.s && nth > 0; nth--)
        {
            q.s = q.s->next_overload;
        }
    }
    if (q.kind == ASK_MEMBER || q.kind == ASK_WILD || q.kind == ASK_GIVEN)
    {
        q.tok = (uint32_t)atol(word(at));
    }
    const char *spec = q.kind == ASK_SPEC ? word(at) : NULL;
    for (uint32_t i = 0; spec && !q.s && i < c->specs.len; i++)
    {
        Words now = {.n = 0};
        spec_words(c, &now, k, spec_by_id(c, i + 1));
        q.s = !now.lost && !strcmp(now.out, spec) ? spec_sym(c, i) : NULL;
    }
    return q;
}

// ---- the files -----------------------------------------------------------------------------------

typedef struct
{
    uint32_t spec;
    const Spec *binding;
} Place;

static Place enter(Ck *c, const Checked *k) // where k's body is read
{
    Place was = {c->spec_id, c->binding};
    begin_unit(c, mod_at(c->ms, k->unit));
    c->spec_id = k->spec;
    c->binding = k->spec ? spec_by_id(c, k->spec) : NULL;
    return was;
}

static void leave(Ck *c, Place was)
{
    c->spec_id = was.spec, c->binding = was.binding;
}

// Which body it is, in words: the file, the name, the text (and what it was made for).
static void body_words(Ck *c, const Checked *k, char *out)
{
    const Mod *m = mod_at(c->ms, k->unit);
    const Token *t = ck_tok(m, k->decl->tok);
    Faces f = {.own = k};
    faces_of(&f);
    uint64_t text = k->spec ? mix_fn(c, k->text, spec_sym(c, k->spec - 1)) : k->text;
    faces_of(NULL);
    snprintf(out, WORDS, "%s %.*s %016llx", m->unit.path, (int)t->len, m->unit.src + t->start,
             (unsigned long long)text);
}

static void asked_again(Ck *c, Checked *const *list, uint32_t n, FILE *out, const char *file)
{
    // the bodies of this program, found by their words
    char mine[WORDS];
    uint32_t cap = 16;
    while (cap < 2 * n)
    {
        cap *= 2;
    }
    const Checked **at_hash = REGION_ZNEW(NOTES, const Checked *, cap);
    uint64_t *hashes = REGION_ZNEW(NOTES, uint64_t, cap);
    for (uint32_t i = 0; i < n; i++)
    {
        Place was = enter(c, list[i]);
        body_words(c, list[i], mine);
        leave(c, was);
        uint64_t h = sym_hash(mine, strlen(mine), 0);
        uint32_t slot = (uint32_t)h & (cap - 1);
        for (; at_hash[slot]; slot = (slot + 1) & (cap - 1))
        {
        }
        at_hash[slot] = list[i], hashes[slot] = h;
    }
    FILE *in = fopen(file, "r");
    char *line = NULL;
    size_t room = 0;
    for (ssize_t len; in && (len = getline(&line, &room, in)) > 0;)
    {
        line[len - 1] = 0;
        char *at = line;
        const char *gave = word(&at), *key = word(&at), *body = word(&at);
        const Checked *k = NULL;
        uint64_t h = sym_hash(body, strlen(body), 0);
        for (uint32_t i = (uint32_t)h & (cap - 1); *gave != '?' && at_hash[i] && !k; i = (i + 1) & (cap - 1))
        {
            if (hashes[i] == h) // (two bodies may be written the same: each is taken once)
            {
                k = at_hash[i], hashes[i] = 0;
            }
        }
        if (!k)
        {
            continue;
        }
        VEC(Question) q = {0};
        int never = 0;
        while (at)
        {
            VEC_PUSH(NOTES, &q, question_read(c, k, &at));
            never |= q.data[q.len - 1].kind == ASK_NEVER;
        }
        Place was = enter(c, k);
        fprintf(out, "?\t%s\t%s\t%016llx\t%016llx\t%s\n", gave, never ? "never" : key,
                (unsigned long long)answered(c, k, q.data, q.len), (unsigned long long)given(c, k), body);
        leave(c, was);
    }
    free(line);
    if (in)
    {
        fclose(in);
    }
}

void checked_write(Ck *c, Checked *const *list, uint32_t n, const char *file)
{
    FILE *out = fopen(file, "w");
    if (!out)
    {
        return;
    }
    char body[WORDS];
    c->quiet++;
    for (uint32_t i = 0; i < n; i++)
    {
        const Checked *k = list[i];
        Place was = enter(c, k);
        body_words(c, k, body);
        fprintf(out, "%016llx\t%016llx\t%s", (unsigned long long)given(c, k),
                (unsigned long long)answered(c, k, k->asked.data, k->asked.len), body);
        for (uint32_t q = 0; q < k->asked.len; q++)
        {
            question_write(c, out, k, &k->asked.data[q]);
        }
        fputc('\n', out);
        leave(c, was);
    }
    const char *of = getenv("MODAL3_ASK");
    if (of)
    {
        asked_again(c, list, n, out, of);
    }
    c->quiet--;
    fclose(out);
}
