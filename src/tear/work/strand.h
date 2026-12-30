// strand.h: strands, signals and the keeper. A strand is a piece of work with a life of its own: it
// goes through a few steps, and what each step makes is published once, whole, for all to read.
//
// What makes the result the same with any number of workers, in any order:
//   1. a step is a function of its strand and of what it asks: it reads nothing else that changes,
//   and it
//      writes only in memory it asked for here (tear_keep_bytes, tear_temp_bytes);
//   2. who asks, answers: a strand that needs what another did not make yet makes it, there and
//   then. If two
//      make the same, they make it equal, and the first stays. So no strand waits for another;
//   3. only the disk is waited for (tear_need): the strand gives its worker back, and that step
//   begins again,
//      from nothing, when the disk has answered.
//
// The signal is one word for each strand: which steps were made, which were redone, which will
// never be. The keeper is what is done with a step that fails (tear_fail): what it had is thrown
// away, and it runs again by the plain route. A step that fails there too is dead: who asks for it
// fails as well, and so has a plain route of its own to try. Nothing is redone in silence:
// tear_reports has them all, in order.
//
// TEAR_JITTER=N (a test) draws the order, fills with junk what is given back, and makes some
// answers twice to see if they are equal. TEAR_FAULT=N (a test) makes one step in N fail by the
// first route.
#ifndef TEAR_STRAND_H
#define TEAR_STRAND_H

#include "tear/tear.h"

#define TEAR_STEPS 6 // the most steps a strand has

typedef struct TearAt TearAt; // where a step runs: given to it, and by it to what is below
typedef struct TearStrands TearStrands; // a run, and all the memory of what it made

typedef struct TearStrand
{
    _Alignas(TEAR_LINE) _Atomic uint32_t signal; // TEAR_MADE and the others
    uint32_t number; // its place in the order; TEAR_CHILD: it has a name instead
    _Atomic(const void *) made[TEAR_STEPS]; // (read by tear_made)
    struct TearStrand *next;                // (waiting for the same load)
} TearStrand;

#define TEAR_CHILD UINT32_MAX
#define TEAR_MADE(step) (1u << (step))          // there is an answer: a value, or why there is none
#define TEAR_REDONE(step) (1u << (8 + (step)))  // by the plain route
#define TEAR_BROKEN(step) (1u << (16 + (step))) // there is no value, and there will not be
#define TEAR_ENDED (1u << 31) // all its steps were made (given only when `tell` is there)

typedef struct
{
    TearStrand *strand;
    uint32_t step;
} TearNode;

// Why there is no value. It is the same in any order the strands run in.
typedef struct
{
    enum
    {
        TEAR_CIRCLE, // to make it, it itself is needed: `circle` are those that ask each other
        TEAR_DEAD    // it failed, by the plain route too
    } kind;
    const char *what; // TEAR_DEAD: what failed
    const TearNode
        *circle; // each asks the next, the last the first, which is the first in the order
    uint32_t n;
} TearWhy;

typedef struct
{
    uint32_t steps;
    // Makes one step (0, 1...; those before it are made). What it returns is not NULL, is at an
    // even address, and lives until tear_strands_free. `plain`: the first route failed, this is the
    // simple one: slower code is fine, and what the first one trusted is not trusted.
    const void *(*step)(TearAt *a, TearStrand *s, uint32_t step, int plain);
    void *ctx;
    // Told once for each strand with a number, in that order, as soon as it and all before it
    // ended. From any worker, one at a time. NULL: nothing. `again`: it was told before the process
    // began again (tear_keeper), so it is to be counted and not said.
    void (*tell)(void *ctx, TearStrand *s, int again);
    uint64_t limit;        // of tear_tick in a step: over it, the step failed. 0: none
    int strict;            // nothing is redone: what fails is dead
    uint32_t grain, worth; // as in tear_grow. 0: some
    // A test: are two answers to the same question equal? NULL: it is not asked.
    int (*same)(void *ctx, uint32_t step, const void *a, const void *b);
} TearPlan;

// Runs n strands, and those they bear, through all steps, and comes back when all are made. (`plan`
// is copied.) What was made is read until tear_strands_free gives back all the memory.
TearStrands *tear_strands(Tear *t, uint32_t n, const TearPlan *plan);
void tear_strands_free(TearStrands *r);

TearStrand *tear_strand(const TearStrands *r, uint32_t number);
// After the run, or in `tell`: what a step made. NULL: `why` (when not NULL) says why.
const void *tear_made(const TearStrand *s, uint32_t step, const TearWhy **why);
// After the run: all the strands with a name, in the order of the names (the shorter first).
// `TearStrand **` of malloc: who asks gives it back.
TearStrand **tear_children(const TearStrands *r, uint32_t *n);
// A child's name. The bytes are its own.
const void *tear_name(const TearStrand *s, uint32_t *len);

typedef struct
{
    TearStrand *strand;
    uint32_t step;
    int dead;         // 0: the plain route made it
    const char *what; // that failed first
} TearReport;
// All that failed, in order: by number, then the children by name; then by step.
const TearReport *tear_reports(const TearStrands *r, uint32_t *n);

typedef struct
{
    uint64_t steps;    // that ran to an end
    uint64_t asked;    // those among them that were made by who asked
    uint64_t twice;    // made by two, and one was thrown away
    uint64_t parked;   // times a strand waited for the disk
    uint64_t deep;     // times a line of questions was too long for the stack, and began at its end
    uint64_t children; // strands born in the run
    uint64_t different; // (a test) two answers that were not equal
} TearStrandsStats;
TearStrandsStats tear_strands_stats(const TearStrands *r);

// ---- from a step --------------------------------------------------------------------------------
//
// tear_ask, tear_need, tear_tick and tear_fail may not come back: the step ends there. So nothing
// is held over them that somebody has to give back (a lock, memory of malloc, an open file).

void *tear_ctx(const TearAt *a);
uint32_t tear_at_worker(const TearAt *a);
TearStrand *tear_numbered(const TearAt *a, uint32_t number);
// What a step of another made. If there is no value, this step ends: in a circle it has none
// either; if that one is dead, this one fails.
const void *tear_ask(TearAt *a, TearStrand *s, uint32_t step);
// The strand with this name: there is one for each name, and it runs too. A name is all that its
// steps know of it. No address goes in it: it must be the same in every run.
TearStrand *tear_child(TearAt *a, const void *name, uint32_t len);
// Memory that lives as long as the run, if this step is published; and memory until the step ends.
void *tear_keep_bytes(TearAt *a, size_t size, size_t align);
void *tear_temp_bytes(TearAt *a, size_t size, size_t align);
#define TEAR_KEEP(a, T, n) ((T *)tear_keep_bytes((a), sizeof(T) * (size_t)(n), _Alignof(T)))
#define TEAR_TEMP(a, T, n) ((T *)tear_temp_bytes((a), sizeof(T) * (size_t)(n), _Alignof(T)))
// An internal check did not hold. `what` is a constant.
_Noreturn void tear_fail(TearAt *a, const char *what);
// So much more was done, in lines and turns and never in time: the limit is the same on every
// machine. What is made to answer a question of this step does not count here: it may have been
// there.
void tear_tick(TearAt *a, uint64_t n);

// A call that waits for the disk, made once by a thread of its own; `arg` is where it leaves what
// it read.
typedef struct TearLoad
{
    void (*call)(void *arg);
    void *arg;
    // all zero:
    _Atomic uint32_t done;
    uint32_t begun;
    TearStrand *waiting;
    struct TearLoad *next;
} TearLoad;
void tear_load(TearAt *a, TearLoad *l); // begins it, for who will need it
void tear_need(TearAt *a, TearLoad *l); // it is done after this

// ---- a fault ------------------------------------------------------------------------------------
//
// A forbidden access to memory may have spoiled any of it, so no step is redone in this process: it
// begins again (execve, with the same arguments), and that step goes by the plain route from the
// start. After TEAR_RESTARTS times, or if the plain route was the one, the process dies of the
// fault, and says where. Linux only: elsewhere it dies at the first.
#define TEAR_RESTARTS 8

// At the start of main, before any thread, by who can begin again: no output was made but what
// `tell` said, and stdin was not read. `argv` is main's.
void tear_keeper(char **argv);

#endif
