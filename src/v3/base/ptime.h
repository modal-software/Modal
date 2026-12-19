// ptime.h: a per-phase timer, for finding where the compiler's own time goes. Off unless the
// environment holds MODAL3_PTIME; then each ptime_mark("name") prints to stderr the microseconds
// since the previous mark. Off, a mark is one load and a branch.
#pragma once

extern int ptime_on;

void ptime_init(void);
void ptime_report(const char *name);

#define ptime_mark(name)        \
    do                          \
    {                           \
        if (ptime_on)           \
        {                       \
            ptime_report(name); \
        }                       \
    } while (0)
