// flow.h (v3): what the passes over the call graph share with the bodies that feed them: which
// parameters a function writes through (forks.c, study G1) and which a result views or a call keeps
// (vterms.c while the bodies are checked, views_finish.c once they are). Both read the one graph of
// calls, effects.c's: a function is a number there, and the facts here are kept by that number.
#ifndef MODAL_V3_FLOW_H
#define MODAL_V3_FLOW_H

#include "v3/sema/check_int.h"

// A parameter is a bit (`self` and the module's variables apart); the 30th and those after share
// one.
#define PW_GLOBAL (1u << 30) // the module's variables
#define PW_SELF (1u << 31)
static inline uint32_t pw_bit(int i)
{
    return 1u << (i < 29 ? i : 29);
}

// ---- the graph's functions (effects.c)
uint32_t fx_num(Ck *c, Sym *fn);   // its number, made when first asked
Sym *fx_sym(Ck *c, uint32_t n);    // the function a number stands for
uint32_t fx_count(Ck *c);          // how many functions the graph knows
int fx_checked(Ck *c, uint32_t n); // its body was checked here

// ---- the parameters of a callee, as a call reads them
int fn_has_self(Ck *c, Sym *fn);                         // the first parameter is `self`
const char *pw_param_name(Ck *c, Sym *fn, uint32_t bit); // `xs`, `self`, `?`
uint32_t pw_call_tok(const Node *call); // where a call is shown: its function's name
const Node *pw_param_node(Ck *c, Sym *fn, uint32_t bit); // the parameter as written, NULL for self
int is_self_node(Ck *c, const Node *n);                  // the name `self`
int view_type(Ck *c, TypeId t);                          // a view, or a reference to an array

// ---- what a result views, what a call keeps (R69, R71): the terms of the bodies
#define VW_MAXC 255 // calls in a chain; past it the call takes the place of the one before
#define VW_MAXT 256 // terms in a list; past it two of a kind are merged
enum
{
    DIES_PLACE = 5, // a local of this function: a reference to it ends with its block
};

// fn's result views what its parameter `param` is given (or, with `to`, fn keeps what `param` is
// given in what its parameter `to` refers to); `own`: the address itself, not what is read there.
typedef struct
{
    uint32_t fn, param, to, own;
} VwCond;
// A chain of calls: its last one, and the chain before it (0: none; else an index plus one). Each
// chain of a body is there once, so two of them are the same when their numbers are.
typedef struct
{
    VwCond k;
    uint32_t before, n; // (n: how many, with this one)
} VwLink;
typedef struct
{
    uint8_t kind;   // 0: a parameter of the function being checked (bit); DIES_*: memory of its own
    uint8_t own;    // the address itself; 0: it, or what is read through it
    uint32_t bit;   // kind 0: the parameters' pw_bits (one, unless merged)
    uint32_t arr;   // kind != 0: the token of the array it views (merged: the first one's)
    uint32_t base;  // kind != 0: where the locals of that array's block start
    uint32_t call;  // the token of the outermost call it goes through
    uint32_t of;    // the function whose memory, or whose parameters, these are (fx number + 1)
    uint32_t calls; // the chain of calls
} VwTerm;
// fn's result views what its parameter bit is given when every call of the chain does
typedef struct
{
    uint32_t fn, bit, calls;
    uint32_t to;  // not 0: a store: fn keeps what `bit` is given in what `to` refers to
    uint32_t own; // of the address itself
} VwFact;
// A term kept where it outlives its memory: an error when its calls all view what they are given.
typedef struct
{
    Mod *m;
    uint32_t at, arr, name, place; // tokens
    uint8_t kind, named, has_place, own, called, store;
    uint32_t sfn, sparam, sto; // (store) sfn keeps its parameter sparam in what sto refers to
    char text[48];             // (store) the argument, as written
    const char *where;
    uint32_t calls;
} VwEsc;
// The stores of a function, closed with the masks: its parameters kept in what others refer to.
typedef struct
{
    uint32_t from, to, own, next; // (next: the function's next store, plus one)
} VwStore;

// What a literal's result views of the function around it (`p := &h; g := (n: u64): p`): whoever
// calls the literal gets it, as a term of that function.
typedef struct
{
    uint32_t lit; // its fx number
    VwTerm t;
} VwCapture;

typedef struct Vw
{
    VEC(VwCapture) caps;
    Sym *owner;    // the function (not a literal) whose body is being checked
    VEC(VwTerm) t; // the terms of the bodies being checked: Local.vt, and an expression's on top
    VEC(VwLink) links;
    uint32_t link_from; // the ones before it are of the bodies jobs checked: not in the table
    uint32_t *link_index; // by the link's hash: its number, or 0
    uint32_t link_cap;
    VEC(VwFact) facts;
    VEC(VwEsc) esc;
    // closed: per function, the parameters its result may view (and those whose address itself)
    uint32_t *mask, *own, *st_head;
    uint8_t *unknown; // not checked here: it may do anything with what it is given
    VEC(VwStore) st;
    uint32_t nfn;
} Vw;
Vw *vw_of(Ck *c);

// the body being checked (vterms.c)
typedef struct
{
    uint32_t mark;
    Sym *owner;
} VwBody;
void vw_body_begin(Ck *c, VwBody *b, Sym *sym);
void vw_param(Ck *c, Local *l, TypeId pt, int param_at);
void vw_body_end(Ck *c, const VwBody *b, uint32_t saved_locals);
void vw_bind(Ck *c, Local *l, TypeId want, const Node *e, int assigned);
void vw_kept(Ck *c, const Node *e, TypeId want, const char *where);
void vw_result(Ck *c, const Node *value);
void vw_stores(Ck *c, const Node *call, Sym *fn);
void vw_store(Ck *c, const Node *target, const Node *value, TypeId want);
void vw_next_clause(Ck *c, Sym *fn, Sym *next);
Local *vw_referred(Ck *c, const Local *p);

int vw_chain_calls(const Vw *w, uint32_t chain,
                   VwCond *out); // the calls of a chain, innermost first

// the bodies' facts of what is written through parameters (forks.c, G1)
int pw_may_carry(Ck *c, TypeId t);
uint32_t pw_new_key(Ck *c);
void *pw_body_begin(Ck *c, int literal);
void pw_body_end(Ck *c, void *body, Sym *fn);
void pw_param(Ck *c, const Local *l, int param_at);
void pw_bind(Ck *c, uint32_t tok, const Node *value);
void pw_assign(Ck *c, const Node *target, const Node *value, uint32_t tok);
void pw_call(Ck *c, const Node *call, Sym *fn);
void pw_pass_expr(Ck *c, const Node *expr, Sym *fn, uint32_t param, uint32_t call_tok);
void pw_sys_args(Ck *c, const Node *args, uint32_t at);
void relay_note(Ck *c, const Node *expr, Sym *outer, uint32_t outerp);
uint32_t pw_relay_mark(Ck *c);
void pw_relay_field(Ck *c, uint32_t first, const Node *target);
const FxEdge *fx_edges(Ck *c, uint32_t *n); // every call noted, in order

// a job's facts (jobs.c), as fx_take and fx_join (effects.c)
// The functions whose result has no type written (inferred.c): which are in a circle is known before the
// bodies, and is said after them.
void inferred_start(Ck *c, Mod *const *mods, uint32_t nmods);
void inferred_say(Ck *c);
Sym *inferred_fn(const Ck *c, const Node *decl, uint32_t *turn); // (NULL: it is not one) its turn is after those it names
typedef struct PwLog PwLog;
// What the check of a body asked and gave, when that is noted (checked.c).
typedef struct Question Question;
typedef struct Checked
{
    const Node *decl;
    uint32_t spec;     // it is the body of this specialization (0: of its declaration)
    uint32_t unit;
    uint32_t from, to; // its tokens
    uint64_t text;     // as it is written
    uint64_t said;     // the messages, with their places from where it begins
    uint64_t facts;    // what it left for after the bodies: calls, writes, views that are kept
    VEC(Question) asked;
    struct Checked *out; // the one this began in the middle of (NULL)
} Checked;
Checked *checked_start(Ck *c, const Mod *m, const Node *decl, uint32_t spec);
void checked_end(void);
void checked_said(const Ck *c, DiagCode code, uint32_t tok, const char *const *args);
void checked_fact(Ck *c, int what, const Sym *s, uint32_t tok, uint64_t v); // it left a fact for after the bodies
void checked_write(Ck *c, Checked *const *list, uint32_t n, const char *file);
void checks_say(Ck *c); // (jobs.c) all of them, when every body is checked
const PwLog *pw_take(Ck *c, uint32_t *n); // (as effects.c: fx_take, fx_room, fx_put)
void pw_drop(Ck *c);
void pw_room(Ck *c, uint32_t *n);
void pw_put(const Ck *c, const PwLog *l, const uint32_t *num, const uint32_t *at);
void pw_counts(const PwLog *l, uint32_t *n); // (as effects.c: fx_counts, fx_lists, fx_log_same)
void pw_lists(Ck *c, Lists *l);
int pw_log_same(const PwLog *a, const uint32_t *anum, const PwLog *b, const uint32_t *bnum);
typedef struct VwLog VwLog;
const VwLog *vw_take(Ck *c, uint32_t *n);
void vw_drop(Ck *c);
void vw_room(Ck *c, uint32_t *n);
void vw_put(const Ck *c, const VwLog *l, const uint32_t *num, const uint32_t *at);
void vw_counts(const VwLog *l, uint32_t *n);
void vw_lists(Ck *c, Lists *l);
void vw_open_again(Ck *c);
int vw_log_same(const VwLog *a, const uint32_t *anum, const VwLog *b, const uint32_t *bnum);

// the end (views_finish.c, forks.c)
void views_finish(Ck *c);
void forks_finish(Ck *c);
void relays_finish(Ck *c); // the references to immutables a result may be

#endif
