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

typedef struct
{
    uint64_t rounds, jobs, splits; // rounds that woke the others, jobs run, ranges taken from another
} TearStats;
TearStats tear_stats(const Tear *t);

#endif
