// watch.h: what tear.c, grow.c and green.c share to say who worked (tear_watch). Not for the host.
#ifndef TEAR_WATCH_H
#define TEAR_WATCH_H

#include "tear/tear.h"

// NULL: nobody watches. busy[id] is written by worker id alone, the rest by the caller.
TearWatch *tear_watch_of(Tear *t);
uint64_t tear_now(void); // ns
// The caller goes into the engine, and comes out. (A round inside tear_grow or tear_green is part of
// it: its jobs are their loops, which wait, so they time themselves.)
void tear_watch_in(Tear *t);
void tear_watch_out(Tear *t);

#endif
