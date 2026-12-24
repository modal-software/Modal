// again.c (v3): see again.h.
#include "v3/sema/again.h"
#include "v3/sema/bodies.h"
#include "v3/sema/reads.h"
#include "v3/syntax/token.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// What one body left, and the memory it is in: it goes away when another takes its place.
typedef struct
{
    Region mem; // (of a body checked with the whole program: none, it is in the check's)
    Block infos;
} Product;

struct Open
{
    Ck *c;
    UnitEdits *edits;
    Mod *const *mods; // the files, in the order their bodies are said
    uint32_t nmods;
    Body *body; // in the order they were joined, which is that of what they left in each list
    Product *product;
    uint32_t nbody;
    VEC(uint32_t) said; // the bodies that have messages, in no order
    uint32_t *of_decl;         // by the order of the file: 1 + the body of a declaration
    uint32_t *start[AT_LISTS]; // where what each body left begins in each list (NOWHERE: it left nothing)
    Blocks infos;
    DiagKept outside, end; // what was said of no body; and once every one was checked
    uint32_t outside_first; // how many of `outside` were said before the bodies
    Region closing;        // what fx_finish makes
    int closed;            // the graph of calls was closed before it
    VEC(uint8_t) returns;  // by function: it always came back, when it was last asked (fx_returns)
    int returns_known;     // ... of a graph that was closed
    int given_up;          // a body was joined after all that were not given up (jobs.c: finished_first)
    Tear *one;             // for what is little: the caller alone
    VEC(Sym *) edited, told, faces; // (OpenChanged)
    const char *why;       // it cannot be edited
};
#define NOWHERE UINT32_MAX

Open *open_new(void)
{
    Open *o = REGION_ZNEW(CHECK, Open, 1);
    o->outside.region = CHECK;
    diag_keep(&o->outside);
    return o;
}

// ---- as the program is checked ------------------------------------------------------------------

static DiagKept *kept_new(Region *r)
{
    DiagKept *k = REGION_ZNEW(r, DiagKept, 1);
    k->region = r;
    return k;
}

int open_loud(Bodies *j, Body *b)
{
    Ck *c = j->c;
    DiagKept *k = kept_new(CHECK);
    body_numbers(c, b);
    bodies_forget_forks(j);
    diag_keep(k);
    j->loud = 1;
    int done = body_try(j, b, 0);
    j->loud = 0;
    diag_keep(&c->open->outside);
    b->said = done && k->said.len ? k : NULL;
    return done;
}

void open_alone(Ck *c, Body *b, int on)
{
    if (c->open && !b->spec) // (what is said of a specialization is of no body of the program)
    {
        DiagKept *k = on ? kept_new(CHECK) : (DiagKept *)b->said;
        diag_keep(on ? k : &c->open->outside);
        b->said = on || k->said.len ? k : NULL;
        b->alone = 1;
    }
}

void open_bodies(Ck *c, Body *body, uint32_t n, Mod *const *mods, uint32_t nmods)
{
    Open *o = c->open;
    o->c = c;
    o->body = body, o->nbody = n;
    o->mods = mods, o->nmods = nmods;
    o->outside_first = o->outside.said.len;
}

static void lists_of(Ck *c, Lists *l)
{
    fx_lists(c, l), pw_lists(c, l), vw_lists(c, l);
}

// fx_finish reads what every body left and lets it go: here it stays, for the next time.
static void finish(Ck *c, int closed)
{
    Open *o = c->open;
    Region mine = *CHECK, again = o->closing.base ? o->closing : region_own();
    again.used =
        0; // (what was made the last time goes away here: this takes its place, in the same memory)
    *CHECK = again;
    o->end = (DiagKept){.region = CHECK};
    diag_keep(&o->end);
    int errors = c->errors, relays = c->relays_pending;
    Lists l;
    lists_of(c, &l);
    uint32_t len[AT_LISTS], late = *l.late;
    void *was[AT_LISTS];
    for (int k = 0; k < AT_LISTS; k++)
    {
        len[k] = *l.at[k].len;
        was[k] = *l.at[k].data;
    }
    // (the ones reported are moved to the front of this one)
    size_t bytes = len[AT_RELAYS] * l.at[AT_RELAYS].elem;
    void *relays_were = bytes ? memcpy(region_alloc(CHECK, bytes, 8), was[AT_RELAYS], bytes) : NULL;
    fx_open_again(c, closed);
    vw_open_again(c);
    fx_finish(c);
    for (int k = 0; k < AT_LISTS; k++)
    {
        o->why = was[k] != *l.at[k].data ? "the end of the check adds to what the bodies left" : o->why;
        *l.at[k].len = len[k];
    }
    *l.late = late;
    if (bytes)
    {
        memcpy(was[AT_RELAYS], relays_were, bytes);
    }
    c->relays_pending = relays;
    c->errors = errors;
    const char *wrong =
        getenv("MODAL3_FACTS") ? fx_graph_wrong(c) : NULL; // (a check: tests/edit_diff.py)
    if (wrong)
    {
        fprintf(stderr, "modal3: the graph of calls is not what the lists say: %s\n", wrong);
    }
    o->closing = *CHECK;
    *CHECK = mine;
    diag_keep(NULL);
}

void open_finish(Ck *c)
{
    c->open->closed = fx_is_closed(c);
    finish(c, c->open->closed);
    diag_keep(&c->open->outside);
}

// The declaration of the edited file that a token is in, by the order of the file.
static uint32_t order_of(const UnitEdits *e, uint32_t tok)
{
    for (uint32_t i = 0; i < e->bodies.len; i++)
    {
        const EditedBody *b = &e->bodies.data[i];
        if (tok >= b->toks.from && tok < b->toks.to)
        {
            tok = b->decl->tok;
        }
    }
    uint32_t at = e->u->toks[tok].start, lo = 0, hi = e->ndecls;
    while (hi - lo > 1)
    {
        uint32_t mid = lo + (hi - lo) / 2;
        *(e->names[mid] <= at ? &lo : &hi) = mid;
    }
    return lo;
}

static uint32_t count_of(const Body *b, int k)
{
    uint32_t n[AT_LISTS] = {0};
    fx_counts(b->log->fx, n), pw_counts(b->log->pw, n), vw_counts(b->log->vw, n);
    return n[k];
}

// Which functions always come back, now. (say: the ones for which that is another are asked for.)
static void returns_again(Open *o, int say)
{
    const Ck *c = o->c;
    const int known = fx_is_closed(o->c);
    const uint32_t *which = NULL;
    uint32_t n = known ? fx_made(c, &which) : 0;
    if (known != o->returns_known || !say)
    {
        n = fx_count(o->c), which = NULL;
    }
    o->returns_known = known;
    while (o->returns.len < fx_count(o->c))
    {
        VEC_PUSH(CHECK, &o->returns, 0);
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t f = which ? which[i] : i;
        const uint8_t is = (uint8_t)fx_returns_at(c, f);
        if (say && is != o->returns.data[f])
        {
            VEC_PUSH(CHECK, &o->faces, fx_sym(o->c, f));
        }
        o->returns.data[f] = is;
    }
}

const char *open_ready(Open *o, ModuleSet *ms)
{
    Ck *c = o->c;
    diag_keep(NULL);
    if (c)
    {
        returns_again(o, 0);
    }
    for (uint32_t i = 0; i < o->nbody; i++)
    {
        if (o->body[i].said)
        {
            VEC_PUSH(CHECK, &o->said, i);
        }
    }
    if (o->outside.said.len || !c || ms->errors || mod_at(ms, 0)->broken)
    {
        return o->why = "a message that is not of a body";
    }
    if (ct_unsure(c) || ct_numbers_types(c))
    {
        return o->why = ct_unsure(c) ? "something the compiler could not run"
                                     : "the compiler ran something that has the number of a type";
    }
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        if (mod_at(ms, i)->is_build)
        {
            return o->why = "a build.modal";
        }
    }
    Mod *m = mod_at(ms, 0);
    const char *text = region_base(&regions[REGION_SOURCE]), *tree = region_base(&regions[REGION_PARSE]);
    if (m->unit.src < text || m->unit.src >= text + REGION_RESERVE || (const char *)m->unit.toks < tree ||
        (const char *)m->unit.toks >= tree + REGION_RESERVE)
    {
        return o->why = "a file that another worker read";
    }
    o->edits = unit_edits(&m->unit, m->file);
    o->infos = (Blocks){.region = &regions[REGION_INFO], .origin = (char *)c->infos, .unit = sizeof(NodeInfo)};
    o->product = REGION_ZNEW(CHECK, Product, o->nbody + 1);
    o->of_decl = REGION_ZNEW(CHECK, uint32_t, o->edits->ndecls + 1);
    for (int k = 0; k < AT_LISTS; k++)
    {
        o->start[k] = REGION_NEW(CHECK, uint32_t, o->nbody + 1);
    }
    for (uint32_t i = 0; i < o->nbody; i++)
    {
        Body *b = &o->body[i];
        if (b->m == m && !b->in)
        {
            o->of_decl[order_of(o->edits, b->decl->tok)] = i + 1;
        }
        uint32_t nth = 0;
        for (int k = 0; k < AT_LISTS; k++)
        {
            o->start[k][i] = b->log && b->log->lists >> k & 1 ? b->log->at[nth++] : NOWHERE;
        }
        o->given_up |= b->alone || b->said;
        if (b->log)
        {
            o->product[i].infos = (Block){b->log->info_at, b->log->info_end - b->log->info_at};
        }
    }
    for (uint32_t i = 0; i < o->nbody; i++) // (a method that is a body by itself: its struct is not one body)
    {
        const Body *b = &o->body[i];
        uint32_t of = b->m == m && b->in ? o->of_decl[order_of(o->edits, b->decl->tok)] : 0;
        if (of)
        {
            o->body[of - 1].alone = 1;
        }
    }
    return o->why;
}

// ---- one body, again ----------------------------------------------------------------------------

typedef struct
{
    Ck *c;
    Block of; // the infos it had
} Forget;

static unsigned forget_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Forget *f = ctx;
    uint32_t *at = ck_info_place(f->c, n);
    if (at && *at >= f->of.from && *at < f->of.from + f->of.n)
    {
        *at = 0;
    }
    return 0;
}

static Again rest(Open *o, const char *why)
{
    o->why = why;
    return (Again){.kind = EDIT_REST, .why = why};
}

// Do the tokens have `import`, whose file would have to be read?
static int imports(const Unit *u, TokenSpan t)
{
    for (uint32_t i = t.from; i < t.to; i++)
    {
        const Token *k = &u->toks[i];
        if (k->len == 6 && !memcmp(u->src + k->start, "import", 6))
        {
            return 1;
        }
    }
    return 0;
}

// Room for `now` things where there were `was`, in one list: what comes after moves.
static void list_shift(Open *o, int k, const AnyList *l, uint32_t at, uint32_t was, uint32_t now)
{
    if (now == was)
    {
        return;
    }
    uint32_t len = *l->len;
    if (now > was)
    {
        vec_room_(CHECK, l->data, l->cap, len + (now - was), l->elem, 8);
    }
    char *p = *l->data;
    memmove(p + (size_t)(at + now) * l->elem, p + (size_t)(at + was) * l->elem, (size_t)(len - at - was) * l->elem);
    *l->len = len + now - was;
    uint32_t *start = o->start[k];
    for (uint32_t i = 0; i < o->nbody; i++)
    {
        start[i] += start[i] != NOWHERE && start[i] >= at + was ? now - was : 0;
    }
}

// Where the things of body i go in a list it has nothing in: after those of the bodies before it.
static uint32_t list_place(const Open *o, int k, uint32_t i)
{
    while (i-- > 0)
    {
        if (o->start[k][i] != NOWHERE)
        {
            return o->start[k][i] + count_of(&o->body[i], k);
        }
    }
    return 0;
}

static int in_region(const Region *r, const void *p)
{
    return (const char *)p >= r->base && (const char *)p < r->base + r->reserved;
}

// Is s written in the declaration (it, or a member of it)?
static int is_of(const Sym *s, const Node *decl)
{
    for (; s; s = s->owner)
    {
        if (s->decl == decl)
        {
            return 1;
        }
    }
    return 0;
}

typedef struct
{
    Sym *fn;
    FxOwn own;
    uint32_t writes; // of the reference parameters, by place: does it write them? (fn_writes_param)
} OwnFn;
typedef VEC(OwnFn) OwnFns;

static uint32_t writes_of(Ck *c, const Sym *fn)
{
    uint32_t bits = 0, at = 0;
    for (const Node *p = fn_params(c, (Sym *)fn); p; p = p->next, at++)
    {
        bits ^= (uint32_t)fn_writes_param(c, fn, p->tok) << (at & 31);
    }
    return bits;
}

// The functions of the declaration, among those a body spoke of, and what the program has of each.
static void own_functions(Ck *c, const Body *b, OwnFns *out)
{
    uint32_t n = fx_functions(b->log->fx);
    for (uint32_t i = 0; i < n; i++)
    {
        Sym *fn = fx_sym(c, b->log->num[i]);
        if (is_of(fn, b->decl))
        {
            VEC_PUSH(CHECK, out, ((OwnFn){fn, fx_own(c, fn), writes_of(c, fn)}));
        }
    }
}

// finish(), and what it says otherwise than the last time, of which others are made: the callers of
// a function that comes back now, or does not; the ones with an arena that goes back now, or does
// not.
static void finish_again(Open *o)
{
    Ck *c = o->c;
    Region scratch = region_own();
    uint32_t narenas;
    const uint8_t *was = fx_rolls(c, &scratch, &narenas);
    finish(c, o->closed);
    const uint8_t *is = fx_rolls(c, &scratch, &narenas);
    returns_again(o, 1);
    for (uint32_t k = 0; k < narenas; k++)
    {
        if (is[k] == was[k])
        {
            continue;
        }
        uint32_t of = NOWHERE;
        for (uint32_t i = 0; i < o->nbody; i++)
        {
            uint32_t from = o->start[AT_ARENAS][i];
            of = from != NOWHERE && k >= from && k - from < count_of(&o->body[i], AT_ARENAS) ? i
                                                                                             : of;
        }
        if (of == NOWHERE)
        {
            o->why = "an arena of a function made for a type";
            continue;
        }
        const Body *b = &o->body[of];
        for (uint32_t i = 0; i < fx_functions(b->log->fx); i++)
        {
            Sym *fn = fx_sym(c, b->log->num[i]);
            if (is_of(fn, b->decl))
            {
                VEC_PUSH(CHECK, &o->told, fn);
            }
        }
    }
    region_end(&scratch);
}

// What is written of the program's lists in one body's places.
static void lists_put(Open *o, uint32_t i, Body *made)
{
    Ck *c = o->c;
    uint32_t had[AT_LISTS] = {0}, has[AT_LISTS] = {0}, at[AT_LISTS] = {0};
    const BodyLog *was = o->body[i].log, *l = made->log;
    fx_counts(was->fx, had), pw_counts(was->pw, had), vw_counts(was->vw, had);
    fx_counts(l->fx, has), pw_counts(l->pw, has), vw_counts(l->vw, has);
    Lists lists;
    lists_of(c, &lists);
    for (int k = 0; k < AT_LISTS; k++)
    {
        const AnyList *list = &lists.at[k];
        if (!had[k] && !has[k])
        {
            continue;
        }
        at[k] = had[k] ? o->start[k][i] : list_place(o, k, i);
        if (k != AT_LINKS)
        {
            list_shift(o, k, list, at[k], had[k], has[k]);
        }
        else if (has[k] > had[k]) // (a link is named by its number: nobody moves, and this one goes to the end)
        {
            at[k] = *list->len;
            vec_room_(CHECK, list->data, list->cap, at[k] + has[k], list->elem, 8);
            *list->len = at[k] + has[k];
        }
        o->start[k][i] = has[k] ? at[k] : NOWHERE;
    }
    body_put(c->bodies, made, at);
}

// Another body gave an answer in the text of its messages that has the number of a line.
static int lines_said(const Open *o, uint32_t but)
{
    for (uint32_t k = 0; k < o->said.len; k++)
    {
        if (o->said.data[k] != but && o->body[o->said.data[k]].said->lines)
        {
            return 1;
        }
    }
    return 0;
}

// What is said at the end follows the order the bodies were joined in, which is not the one they have here
// when one is given up in a compile from nothing and was not in this one, or the other way round.
static int out_of_order(const Open *o)
{
    return o->end.said.len && (o->given_up || o->said.len);
}

// The body is checked in memory of its own. 0: it was given up.
static int body_again(Open *o, Product *p, uint32_t infos, Body *made, DiagKept **said)
{
    Ck *c = o->c;
    Bodies *j = c->bodies;
    *p = (Product){.mem = region_own(), .infos = block_take(&o->infos, infos)};
    Region mine = *CHECK, table = regions[REGION_INFO];
    size_t bytes = (size_t)p->infos.n * sizeof(NodeInfo);
    *CHECK = p->mem;
    regions[REGION_INFO] = (Region){.base = block_at(&o->infos, p->infos), .reserved = bytes, .peak = bytes};
    *said = kept_new(CHECK);
    body_numbers(c, made);
    bodies_forget_forks(j);
    diag_keep(*said);
    j->loud = 1;
    int done = body_try(j, made, 0);
    j->loud = 0;
    diag_keep(NULL);
    bodies_forget_forks(j);
    p->mem = *CHECK;
    *CHECK = mine;
    regions[REGION_INFO] = table;
    (*said)->region = &p->mem;
    return done;
}

Again check_again(Open *o, int file, size_t len)
{
    Ck *c = o->c;
    BodyEdit e;
    if (o->why)
    {
        return rest(o, o->why);
    }
    EditKind kind = unit_edit(o->edits, c->tear, file, len, &e);
    if (kind != EDIT_BODY)
    {
        return kind == EDIT_NONE ? (Again){.kind = EDIT_NONE} : rest(o, "what changed is not one body");
    }
    uint32_t i = o->of_decl[order_of(o->edits, e.decl->tok)] - 1;
    if (i == UINT32_MAX || o->body[i].alone || !o->body[i].log || o->body[i].turn || o->body[i].decl != e.decl)
    {
        return rest(o, "a body that was checked alone");
    }
    Body *b = &o->body[i];
    if (imports(&b->m->unit, e.body) || std_newly_reached(c, b->m, e.body))
    {
        return rest(o, "the body names a function that was not read");
    }
    if (e.lines_moved && (lines_said(o, i) || ct_placed(c)))
    {
        return rest(o, "a message has the number of a line");
    }
    Region mine = *CHECK; // (what is only looked at here)
    Region scratch = *CHECK = region_own();
    OwnFns before = {0};
    // (the parameters it writes: of the body before, which is not in the tree any more)
    Node *fresh = e.fn->kid[1]->Sig.body;
    e.fn->kid[1]->Sig.body = (Node *)e.was;
    own_functions(c, b, &before);
    e.fn->kid[1]->Sig.body = fresh;
    scratch = *CHECK, *CHECK = mine;
    Product *p = &o->product[i], old = *p;
    const char *why = "a body that is not checked as it is written"; // (once for each type: generic.c)
    for (uint32_t k = 0; k < before.len; k++)
    {
        why = fn_node(before.data[k].fn) == e.fn ? NULL : why;
    }
    for (uint32_t k = 0; !why && k < before.len; k++)
    {
        Sym *fn = before.data[k].fn;
        why = ct_ran_same(c, fn)                         ? "a function the compiler ran"
              : fn->generic == 2 || fn_is_generic(c, fn) ? "a function made once for each type"
                                                         : why;
    }
    if (why)
    {
        return rest(o, why);
    }
    // What is known of its nodes is forgotten: those of the body before, and those of the members of its
    // struct, which are checked with it.
    Forget f = {c, old.infos};
    ast_walk(e.decl, forget_visit, &f);
    Body made = {.m = b->m, .decl = b->decl, .implicit_self = b->implicit_self, .own = &p->mem};
    DiagKept *said;
    if (!body_again(o, p, old.infos.n + 4 * (e.body.to - e.body.from) + 256, &made, &said))
    {
        return rest(o, "the body needs what only a whole check does");
    }
    BodyLog *l = made.log;
    int apart = !l->nspecs && !l->ngenerics && !l->nbeside && !l->result;
    for (uint32_t k = 0; k < l->types.nsyms; k++)
    {
        apart &= !in_region(&p->mem, l->types.syms[k]);
    }
    if (!apart)
    {
        return rest(o, "the body makes a type, or a function for one");
    }
    // It takes the place of the one before, in the program.
    made.said = said->said.len ? said : NULL;
    fx_edit(c);
    for (uint32_t k = 0; k < before.len; k++)
    {
        fx_own_clear(c, before.data[k].fn);
    }
    body_join(c->bodies, &made);
    const BodyLog *was = b->log;
    int same = fx_log_same(was->fx, was->num, l->fx, l->num) && pw_log_same(was->pw, was->num, l->pw, l->num) &&
               vw_log_same(was->vw, was->num, l->vw, l->num);
    lists_put(o, i, &made);
    p->infos = block_trim(&o->infos, p->infos, l->info_end - p->infos.from);
    for (uint32_t k = 0; k < before.len; k++)
    {
        OwnFn *w = &before.data[k];
        FxOwn x = fx_own(c, w->fn);
        same &= x.flags == w->own.flags && x.panics == w->own.panics && x.own == w->own.own;
        if (fn_node(w->fn) == e.fn)
        {
            VEC_PUSH(CHECK, &o->edited, w->fn);
        }
        if (writes_of(c, w->fn) != w->writes)
        {
            VEC_PUSH(CHECK, &o->faces, w->fn);
        }
    }
    fx_edited(c, same ? NULL : was->fx, was->num, l->fx, l->num);
    if (b->said && !made.said)
    {
        for (uint32_t k = 0; k < o->said.len; k++)
        {
            o->said.data[k] = o->said.data[k] == i ? o->said.data[o->said.len - 1] : o->said.data[k];
        }
        o->said.len--;
    }
    else if (!b->said && made.said)
    {
        VEC_PUSH(CHECK, &o->said, i);
    }
    *b = made;
    region_end(&scratch);
    // Nobody speaks of the one before from here on.
    ck_info_forget(c, block_at(&o->edits->nodes, e.nodes), (size_t)e.nodes.n * o->edits->nodes.unit);
    block_give(&o->infos, old.infos);
    region_end(&old.mem);
    unit_edit_end(o->edits, &e);
    Again r = {.kind = EDIT_BODY, .bodies = 1, .lines_moved = e.lines_moved};
    if (!same || (o->end.said.len && (e.lines_moved || o->end.lines)))
    {
        finish_again(o);
        const uint32_t *which;
        r.closed = fx_is_closed(c) ? fx_made(c, &which) : 0;
    }
    o->why = o->why || !out_of_order(o) ? o->why : "a message of the end, with one of a body";
    return o->why ? rest(o, o->why) : r;
}

// ---- what is said -------------------------------------------------------------------------------

// The messages from `from` to `to`, told after `errors` of them. (ck_error: past some, they are counted.)
static uint32_t say(const DiagKept *all, uint32_t from, uint32_t to, uint32_t errors)
{
    for (uint32_t k = from; k < to; k++)
    {
        const Diag *d = &all->said.data[k];
        if (diag_is_warning(d->code) || errors++ < CK_MAX_REPORTED)
        {
            diag_report(d);
        }
    }
    return errors;
}

void open_say(Open *o)
{
    Ck *c = o->c;
    diag_keep(NULL);
    uint32_t n = o->said.len, errors = say(&o->outside, 0, o->outside_first, 0);
    if (n)
    {
        Region mine = *CHECK;
        *CHECK = region_own();
        Body *list = REGION_NEW(CHECK, Body, n);
        for (uint32_t i = 0; i < n; i++)
        {
            list[i] = o->body[o->said.data[i]];
        }
        if (n > 1)
        {
            Tear *all = c->tear;
            c->tear = o->one = o->one ? o->one : tear_open(1); // (what the others would make stays with them)
            bodies_in_turn(c, o->mods, o->nmods, list, n);
            c->tear = all;
        }
        for (uint32_t i = 0; i < n; i++)
        {
            errors = say(list[i].said, 0, list[i].said->said.len, errors);
        }
        region_end(CHECK);
        *CHECK = mine;
    }
    errors = say(&o->outside, o->outside_first, o->outside.said.len, errors);
    say(&o->end, 0, o->end.said.len, errors);
    ct_release(c);
}

OpenChanged open_changed(Open *o)
{
    OpenChanged x = {o->edited.data, o->told.data, o->faces.data,
                     o->edited.len,  o->told.len,  o->faces.len};
    o->edited.len = o->told.len = o->faces.len = 0;
    return x;
}
