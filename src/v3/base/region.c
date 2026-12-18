// region.c (v3): see region.h.
#include "v3/base/region.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

// 4 GB of address space per region: a ceiling, not a cost.
#define REGION_RESERVE ((size_t)4 << 30)

Region regions[REGION__COUNT];

static void region_reserve(Region *r)
{
    void *p = mmap(NULL, REGION_RESERVE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
    {
        fprintf(stderr, "modal: cannot reserve %zu bytes of address space\n", REGION_RESERVE);
        exit(70);
    }
    r->base = p;
    r->reserved = REGION_RESERVE;
    r->used = 0;
}

void *region_alloc(Region *r, size_t size, size_t align)
{
    if (!r->base)
    {
        region_reserve(r);
    }
    size_t at = (r->used + (align - 1)) & ~(align - 1);
    if (at + size > r->reserved || at + size < at)
    {
        fprintf(stderr, "modal: a region passed its %zu bytes\n", r->reserved);
        exit(70);
    }
    r->used = at + size;
    if (r->used > r->peak)
    {
        r->peak = r->used;
    }
    return r->base + at;
}

void *region_zalloc(Region *r, size_t size, size_t align)
{
    // Pages never written are already zero; only bytes reused after a release need clearing.
    size_t before = r->used;
    size_t peak = r->peak;
    char *p = region_alloc(r, size, align);
    size_t fresh_from = peak > before ? peak : before;
    size_t start = (size_t)(p - r->base);
    if (fresh_from > start)
    {
        size_t dirty = fresh_from - start;
        memset(p, 0, dirty < size ? dirty : size);
    }
    return p;
}

RegionMark region_mark(const Region *r)
{
    return (RegionMark){r->used};
}

void region_release(Region *r, RegionMark m)
{
    r->used = m.used;
}

void region_reset(Region *r)
{
    if (r->base && r->peak)
    {
        // The pages go back to the system and read as zero when touched again.
        madvise(r->base, r->peak, MADV_DONTNEED);
    }
    r->used = 0;
    r->peak = 0;
}
