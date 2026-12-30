// say.h: what is wrong with a program, for who wrote it: the message, the line, and where in it.
#ifndef V4_SAY_SAY_H
#define V4_SAY_SAY_H

#include "v4/program.h"

#include <stdio.h>

typedef struct
{
    FILE *to;
    const Program *p;
    uint32_t errors, unsupported;
} Say;

void say_fault(Say *s, const Fault *f); // (NULL, or with no text: nothing is said)
void say_end(Say *s);                   // how many

#endif
