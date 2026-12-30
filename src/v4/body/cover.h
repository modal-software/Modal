// cover.h: which values the arms above take: ranges in order, that do not touch. It says if an arm
// can still run, and what is left.
#ifndef V4_BODY_COVER_H
#define V4_BODY_COVER_H

#include "tear/work/strand.h"

typedef struct
{
    __int128 lo, hi;
} CoverRange;

typedef struct
{
    CoverRange *range;
    uint32_t n, cap;
} Cover;

typedef enum
{
    COVER_NOTHING, // all of it is taken already
    COVER_PART,    // some of it is, and `part` says which
    COVER_ALL
} CoverTakes;

CoverTakes cover_take(TearAt *a, Cover *c, __int128 lo, __int128 hi, char *part, size_t size);
int cover_full(const Cover *c, __int128 least, __int128 most);
// "10..255, 300": the first of those that nobody takes.
void cover_gaps(const Cover *c, __int128 least, __int128 most, int is_bool, char *to, size_t size);

#endif
