// tear.h: the engine that runs work on the cores of the machine. It knows nothing of any language:
// it does not include a header of the compiler it runs, and `make tear` builds it and its test alone.
//
// The work is a range of jobs [0, n), each a function of (context, number). Three rules make the
// result the same with 1 or 64 workers:
//   1. a job writes only what is its own: its slot, by its number, or its worker's memory;
//   2. what jobs share was frozen before the round, and they only read it;
//   3. what depends on order (a number, an offset) is given after the round, walking the jobs in order.
//
// A range has one owner (as a linear value has): the owner takes jobs from its low end, and a worker
// with nothing left takes the upper half of another's, [a, b) -> [a, k) and [k, b). No job is ever in
// two ranges, so none needs a lock, and neighbours stay together: jobs side by side read memory
// that is side by side.
//
// TEAR_JITTER=N in the environment is a test: every job is a range of its own and workers wait for a
// time drawn from N, so the order things end in is another. The result must not be.
#ifndef TEAR_H
#define TEAR_H

#include <stddef.h>
#include <stdint.h>

#define TEAR_MAX_WORKERS 64
#define TEAR_LINE 64 // bytes of a cache line: what two workers write is never on the same one

typedef struct Tear Tear;
typedef void TearJob(void *ctx, uint32_t job, uint32_t worker);

// `workers`: how many run, the caller counted; 0: one for each core the process may use. No thread
// is made here: the first round that needs them makes them, so a small program never pays for one.
Tear *tear_open(uint32_t workers);
void tear_close(Tear *t);
uint32_t tear_workers(const Tear *t);

// Runs jobs 0..n-1 and comes back when all are done. `grain` is how many jobs are worth a trip to
// shared memory; n <= grain runs here, in order, with nobody woken. Not to be called from a job.
void tear_run(Tear *t, uint32_t n, uint32_t grain, TearJob *job, void *ctx);
// The same in two halves, for who has work of its own to do meanwhile: tear_call wakes the others
// and comes back at once (0: there is nobody to wake, or it is not worth it: no job was run);
// tear_join helps them and waits.
int tear_call(Tear *t, uint32_t n, uint32_t grain, TearJob *job, void *ctx);
void tear_join(Tear *t);

typedef struct
{
    uint64_t rounds, jobs, splits; // rounds that woke the others, jobs run, ranges taken from another
} TearStats;
TearStats tear_stats(const Tear *t);

// Who worked, and for how long: for finding what still runs on one core. Off (as it starts) nothing
// is timed. The numbers only go up: what a stretch of the host's work did is the difference of two
// readings, taken by the thread that calls the engine and between two calls.
typedef struct
{
    uint64_t busy[TEAR_MAX_WORKERS]; // ns each worker was in jobs and tasks, not waiting for one
    uint64_t inside;                 // ns the caller was in the engine: the rest it worked alone
    uint64_t jobs, moved;            // jobs run; times a worker took a part of another's
    uint64_t tasks, waits, blocks;   // green: tasks that ran, times one slept, calls that could block
} TearWatch;
void tear_watch(Tear *t);
TearWatch tear_watched(const Tear *t);

// ---- jobs that find jobs (grow.c) ---------------------------------------------------------------
//
// These never wait either, and rules 1 and 2 hold for them. But how many they are is not known at
// first: one leads to others (a function names those it calls), and each may lead to more.
//
//   1. two jobs may find the same one: it is added by who claims it first, in a table of the
//      caller's (an exchange), so it runs once;
//   2. the order they are found and run in is anybody's, so none has a number while they run. The
//      numbers are given after, walking from the first through what each one found.

typedef struct TearGrow TearGrow;
#define TEAR_MAX_GRAIN 64
// It is given n of the worker's jobs together: it may take each step for all before the next one.
typedef void TearGrowJob(TearGrow *g, void *ctx, void *const *jobs, uint32_t n, uint32_t worker);

typedef struct
{
    uint64_t jobs, thefts; // jobs run, times a worker took half of another's list
    uint32_t workers;      // how many ran any
} TearGrowStats;

// Runs `first` and all it leads to, up to `grain` at a time, and comes back when all are done. The
// other workers are called once more than `worth` jobs are found and not run. Not to be called from
// a job.
void tear_grow(Tear *t, void *first, uint32_t grain, uint32_t worth, TearGrowJob *run, void *ctx,
               TearGrowStats *stats);
// From a job: these are to be run too (the array is not kept).
void tear_found(TearGrow *g, uint32_t worker, void *const *jobs, uint32_t n);
// From a job that goes on after what it found: the others are called for it, or woken, be it a
// single one. The engine would leave that one to this worker, as it does not know how long this job
// is.
void tear_help(TearGrow *g, uint32_t worker);
// From a job: one more job is to come back, by a tear_let from any thread, so it is not over before it.
void tear_hold(TearGrow *g);
void tear_let(TearGrow *g, void *job);

// ---- green tasks (green.c): work that waits -----------------------------------------------------
//
// A job of a round never waits: what it needs was there before. A task may: it has a stack of its
// own, and when it needs what is not there yet it sleeps and its worker runs another. It is for a
// graph whose edges are found on the way (a file names the files it needs), with reads of the disk.
//
//   1. what a task gives others is a cell: written once, then only read;
//   2. a task that has begun goes on where it began: what it has of its worker (its memory, its
//      thread-local values) is the same before and after a wait. Other tasks of that worker ran in
//      between: nothing taken as from a stack (a mark to go back to) is held over a wait;
//   3. the order tasks end in is anybody's. Who needs an order is a task that waits for each cell
//      in that order: the first task does it, and it runs on the thread that called.
//
// The queue has a lock: a task is worth a file, not a function. TEAR_JITTER draws the next task.

typedef struct TearGreen TearGreen;
typedef void TearTask(TearGreen *g, void *ctx);

typedef struct
{
    _Atomic uint32_t full;
    struct Task *waiting;
} TearCell; // all zero: empty

typedef struct
{
    uint64_t tasks;   // that ran
    uint64_t waits;   // times one slept for a cell
    uint64_t blocks;  // calls that could block
    uint32_t workers; // how many ran them
} TearGreenStats;

// Runs `first` and all it leads to, and comes back when none can go on. Returns how many are asleep
// for a cell nobody is left to fill (0: all ended). The other workers are called only once the
// tasks not begun cost more than `worth`, in the unit of tear_spawn's `cost`. Not to be called from
// a job.
uint32_t tear_green(Tear *t, TearTask *first, void *ctx, size_t worth, TearGreenStats *stats);

// The rest is called from a task.
//
// tear_spawn: a task that somebody waits for, or will. tear_ahead: one that goes ahead, to make
// what may be asked for later: it begins after all those that were asked for, or never (tear_drop).
// So nobody is to wait for what it makes unless it was seen to begin.
void tear_spawn(TearGreen *g, TearTask *task, void *ctx, size_t cost);
void tear_ahead(TearGreen *g, TearTask *task, void *ctx, size_t cost);
// Comes back when the cell is full.
void tear_wait(TearGreen *g, TearCell *c);
// Once: what was written before it is seen by who waited.
void tear_fill(TearGreen *g, TearCell *c);
// A call that may block is made by a thread of its own; the worker runs other tasks meanwhile.
void tear_block(TearGreen *g, void (*call)(void *), void *arg);
// Who runs this task: always the same.
uint32_t tear_worker(const TearGreen *g);
// What was to be made ahead is of no use any more: the tasks of tear_ahead not begun never are.
void tear_drop(TearGreen *g);

#endif
