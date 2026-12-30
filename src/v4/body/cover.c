// cover.c: see cover.h.
#include "v4/body/cover.h"

#include <stdio.h>
#include <string.h>

static int number(char *to, size_t size, __int128 n)
{
    return n < 0 ? snprintf(to, size, "%lld", (long long)n)
                 : snprintf(to, size, "%llu", (unsigned long long)n);
}

static int range(char *to, size_t size, __int128 lo, __int128 hi, int is_bool)
{
    if (is_bool)
    {
        return snprintf(to, size, "%s", lo ? "true" : "false");
    }
    int n = number(to, size, lo);
    if (lo != hi)
    {
        n += snprintf(to + n, size - (size_t)n, "..");
        n += number(to + n, size - (size_t)n, hi);
    }
    return n;
}

static uint32_t first_after(const Cover *c, __int128 lo) // the first range that ends at lo or after
{
    uint32_t from = 0, to = c->n;
    while (from < to)
    {
        uint32_t mid = (from + to) / 2;
        if (c->range[mid].hi < lo)
        {
            from = mid + 1;
        }
        else
        {
            to = mid;
        }
    }
    return from;
}

CoverTakes cover_take(TearAt *a, Cover *c, __int128 lo, __int128 hi, char *part, size_t size)
{
    uint32_t at = first_after(c, lo);
    if (at < c->n && c->range[at].lo <= hi)
    {
        CoverRange k = c->range[at];
        if (k.lo <= lo && hi <= k.hi)
        {
            return COVER_NOTHING;
        }
        range(part, size, k.lo > lo ? k.lo : lo, k.hi < hi ? k.hi : hi, 0);
        return COVER_PART;
    }
    int left = at && c->range[at - 1].hi + 1 == lo, right = at < c->n && hi + 1 == c->range[at].lo;
    if (left && right)
    {
        c->range[at - 1].hi = c->range[at].hi;
        memmove(&c->range[at], &c->range[at + 1], (--c->n - at) * sizeof *c->range);
        return COVER_ALL;
    }
    if (left)
    {
        c->range[at - 1].hi = hi;
        return COVER_ALL;
    }
    if (right)
    {
        c->range[at].lo = lo;
        return COVER_ALL;
    }
    if (c->n == c->cap)
    {
        c->cap = c->cap ? c->cap * 2 : 8;
        CoverRange *more = TEAR_TEMP(a, CoverRange, c->cap);
        if (c->n)
        {
            memcpy(more, c->range, c->n * sizeof *more);
        }
        c->range = more;
    }
    memmove(&c->range[at + 1], &c->range[at], (c->n++ - at) * sizeof *c->range);
    c->range[at] = (CoverRange){lo, hi};
    return COVER_ALL;
}

int cover_full(const Cover *c, __int128 least, __int128 most)
{
    return c->n == 1 && c->range[0].lo <= least && c->range[0].hi >= most;
}

void cover_gaps(const Cover *c, __int128 least, __int128 most, int is_bool, char *to, size_t size)
{
    int n = 0, shown = 0;
    __int128 at = least;
    for (uint32_t i = 0; i <= c->n && at <= most; i++)
    {
        __int128 stop = i < c->n ? c->range[i].lo - 1 : most;
        if (stop >= at)
        {
            if (shown++ == 3)
            {
                snprintf(to + n, size - (size_t)n, ", ...");
                return;
            }
            n += snprintf(to + n, size - (size_t)n, "%s", shown > 1 ? ", " : "");
            n += range(to + n, size - (size_t)n, at, stop, is_bool);
        }
        at = i < c->n ? c->range[i].hi + 1 : at;
    }
}
