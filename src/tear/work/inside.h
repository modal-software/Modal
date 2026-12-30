// inside.h: what strand.c, load.c and keeper.c share. Not for who uses the library.
#ifndef TEAR_INSIDE_H
#define TEAR_INSIDE_H

#include "tear/work/arena.h"
#include "tear/work/strand.h"

#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>

// A frame is left by longjmp to a _setjmp: no signal mask is kept, so it costs a few loads.
#define DEEP 48   // questions inside questions on one stack
#define HELPERS 8 // threads that wait for the disk
#define SHARDS 64

// A step that is being made. What it asked for is above its marks, in the two arenas of its own
// depth: what was made to answer it is in those of the next, and stays when this one is thrown
// away.
typedef struct
{
    jmp_buf out;
    TearNode node;
    ArenaMark keep, temp;
    uint64_t ticks;
    int plain;
    const char *what;   // why it ended early: what failed
    const TearWhy *why; // or why what it asked for is not
    uint32_t from;      // or where in the line of questions the circle starts
} Frame;

typedef struct
{
    TearReport *at;
    uint32_t n, cap;
} Reports;

struct TearAt
{
    _Alignas(TEAR_LINE) TearStrands *run;
    TearGrow *grow;
    TearStrand *job; // the strand this worker was given
    jmp_buf base;    // out of all the steps
    uint32_t worker, depth;
    // The line of questions left behind when it was too long for the stack: each is made again once
    // the one it asked for is there. `first` goes before them.
    TearNode *line, first;
    uint32_t line_n, line_cap, seen_cap; // (seen: where each is in the line, by a hash)
    uint32_t *seen;
    uint64_t rng;
    Reports reports;
    TearStrandsStats stats;
    Arena keep[DEEP], temp[DEEP];
    Frame frame[DEEP];
};

typedef struct Child
{
    TearStrand strand; // (first: a strand with no number is one of these)
    struct Child *next;
    uint64_t hash;
    uint32_t len;
    char name[];
} Child;

typedef struct
{
    _Alignas(TEAR_LINE) pthread_mutex_t lock;
    Child **bucket;
    uint32_t n, cap;
} Shard;

struct TearStrands
{
    TearPlan plan;
    TearStrand *strand;
    uint32_t n, id;   // (id: which run of the process this is)
    int jitter, kept; // (kept: some steps of this run go by the plain route from the start)
    uint32_t fault;   // one step in so many fails (a test)
    uint32_t again;   // strands told before the process began again
    TearAt *at[TEAR_MAX_WORKERS];
    Reports reports;
    TearStrandsStats stats;
    _Alignas(TEAR_LINE) _Atomic uint32_t told;
    _Atomic uint32_t telling;
    Shard shard[SHARDS];
    // load.c
    _Alignas(TEAR_LINE) pthread_mutex_t loads;
    pthread_cond_t more;
    TearLoad *load, *last; // not begun by a helper yet
    TearGrow *grow;        // who the strands that waited go back to
    uint32_t helpers, idle, queued;
    int closing;
    pthread_t helper[HELPERS];
};

// strand.c: the job is given back, for who will bring it back; it is not touched after that by this
// worker.
enum
{
    OUT_PARKED = 1, // the values of the jumps to `base`
    OUT_DEEP
};
uint64_t tear_id(const TearStrand *s);

// load.c
void loads_open(TearStrands *r);
void loads_close(TearStrands *r); // (all that were begun are done)

// keeper.c
void keeper_run(TearStrands *r); // a run begins: what is known of it from before
void keeper_worker(TearAt *a);   // this thread runs steps of `a` (NULL: no more)
int keeper_kept(const TearStrands *r, TearNode node); // it goes by the plain route from the start
int keeper_goes_on(void); // 0: the process is ending: nothing more is said

#endif
