// ptime.h: a per-phase timer, for finding where the compiler's own time goes. Off unless the
// environment holds MODAL3_PTIME; then each ptime_mark("name") prints to stderr the microseconds
// since the previous mark. Off, a mark is one load and a branch.
// With an engine (ptime_workers), a mark also says how the cores were used since the last one:
//   cores  how many worked, on average (the time of all of them in jobs, and of the caller alone)
//   alone  microseconds the caller worked with nobody else: the part more cores do not make shorter
//   jobs   run in the stretch; moved: times a worker took a part of another's; tasks, waits, blocks:
//          of the green ones
#pragma once

#include "tear/tear.h"

extern int ptime_on;

void ptime_init(void);
void ptime_workers(Tear *t);
void ptime_report(const char *name);

#define ptime_mark(name)        \
    do                          \
    {                           \
        if (ptime_on)           \
        {                       \
            ptime_report(name); \
        }                       \
    } while (0)
