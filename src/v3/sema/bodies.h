// bodies.h (v3): what the check of one body leaves, apart from every other's, until the union puts it in the
// program (jobs.c); and, in a program kept open, how it is replaced there (again.c).
#ifndef MODAL_V3_BODIES_H
#define MODAL_V3_BODIES_H

#include "v3/base/diag.h"
#include "v3/sema/flow.h"

#include <setjmp.h>

typedef struct
{
    const Node *node;
    uint32_t spec, at;
} Beside; // a node that is not of the parse region (made by a worker), or read in a specialization, and what is known of it

typedef struct
{
    void *at;
    uint64_t was;
    size_t size;
} Written; // in the tree of the body, which is the job's: as it was

struct BodyWork
{
    jmp_buf give_up;
    int loud; // what is wrong is kept with the body (DiagKept), and is no reason to give it up
    const Ck *program;
    Ck fresh;             // the fork before a body
    VEC(uint32_t) placed; // the nodes of the body, by place, that something is known of
    VEC(Beside) beside;
    VEC(Written) written;
    Sym *result; // `(k: u64): k * limit`: its result's type is known once it is checked
    TypeId result_type;
};

typedef struct
{
    TypesLog types;
    const FxLog *fx;
    const PwLog *pw;
    const VwLog *vw;
    const Beside *beside;
    const DomainUse *uses;
    Sym *const *done;
    Sym *result;
    TypeId result_type;
    Spec *const *specs; // the specializations it is the first to ask for, that it knows of
    const OwnGeneric *generics;
    const OwnFact *facts;
    uint32_t nbeside, nuses, ndone, nspecs, ngenerics, nfacts;
    uint32_t out;
    uint32_t info_at, info_end; // what it knows of its nodes: c->infos[info_at .. info_end)
    uint32_t *at;        // how many it has for each of `lists`; joined: where in the list they go
    const uint32_t *num; // joined: its functions' numbers in the program
    uint16_t lists;      // the lists of the program (1 << AtList) it has something for: one or two, most
    uint8_t relays;
} BodyLog;

typedef struct
{
    Mod *m;
    Node *decl;
    BodyLog *log;       // NULL: given up
    const TypeId *map;  // its types' numbers in the program (NULL: the ones it gave them)
    uint32_t spec;      // it is the body of this specialization (0: of its declaration)
    Sym *in;            // the struct it is a member of, when it is a body by itself (NULL: a declaration of the file)
    uint32_t turn;      // among the functions whose result nobody wrote (0: it is not one)
    uint8_t implicit_self;
    uint8_t alone;      // (of a program kept open) what it left is not apart: it cannot be replaced
    uint32_t types0, syms0; // how many the program had when it was checked: from there on they are its own
    Checked *checked;   // what it read and gave (NULL: nobody asks)
    Region *own; // (of an edit) the memory of what it left: it goes away with it (NULL: the check's)
    const DiagKept *said; // (of a program kept open) its messages (NULL: none)
} Body;

typedef struct Bodies
{
    Ck *c;
    Body *body;
    NodeInfo *infos;
    uint32_t first;
    uint32_t at[AT_LISTS]; // how many the bodies joined since `first` have for each list; then where those begin
    Sym **fns; // of the program: what is found of each before the bodies ask
    Ck *own[TEAR_MAX_WORKERS];
    uint8_t sliced[TEAR_MAX_WORKERS]; // it has its part of the table of the infos
    uint32_t all, alone;
    int loud; // (BodyWork)
} Bodies;

// One body, checked by a fork of the check: 1, and what it left is b->log; or 0, it was given up, and it is as
// if it had not been checked.
int body_try(Bodies *j, Body *b, uint32_t worker);
void bodies_forget_forks(Bodies *j); // (a fork is of the program as it was when it was made)
void body_numbers(const Ck *c, Body *b); // where the program is as its check begins
// What it left goes in the program: what hangs on the order of the bodies, and then the rest, in the places
// that `at` says for each list.
void body_join(Bodies *j, Body *b);
void body_put(const Bodies *j, const Body *b, const uint32_t at[AT_LISTS]);
// Some of the bodies, put in the order in which one that is checked alone is (whose messages are said then).
void bodies_in_turn(Ck *c, Mod *const *mods, uint32_t nmods, Body *list, uint32_t n);

// ---- a program kept open (again.c)
// The bodies, in the order they were joined; and the files, in the order their bodies are said.
void open_bodies(Ck *c, Body *body, uint32_t n, Mod *const *mods, uint32_t nmods);
void open_finish(Ck *c);                         // fx_finish, in memory of its own: it can be made again
int open_loud(Bodies *j, Body *b);               // body_try, with what is wrong kept: 0 if it was given up
void open_alone(Ck *c, Body *b, int on);         // around the check of one that was

#endif
