// region.c (v3): see region.h.
#include "v3/base/region.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

_Thread_local Region regions[REGION__COUNT];

// A thread's regions are reserved at once, by one mmap, the first time it needs any.
// The first HEAD bytes of each region use small pages only: with transparent huge pages "always",
// the first write would zero a whole 2 MB page (about 0.1 ms) for a file that needs a few KB.
// Past HEAD the kernel's default stays, so a big file still gets huge pages (fewer page faults).
#define REGION_HEAD ((size_t)2 << 20)

static void regions_reserve(void)
{
    size_t total = REGION_RESERVE * REGION__COUNT;
    char *p = mmap(NULL, total + REGION_HEAD, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
    {
        fprintf(stderr, "modal: cannot reserve %zu bytes of address space\n", total);
        exit(70);
    }
    p = (char *)(((uintptr_t)p + REGION_HEAD - 1) & ~(uintptr_t)(REGION_HEAD - 1));
    for (int i = 0; i < REGION__COUNT; i++)
    {
        regions[i].base = p + (size_t)i * REGION_RESERVE;
        regions[i].reserved = REGION_RESERVE;
        regions[i].used = 0;
#ifdef MADV_NOHUGEPAGE
        madvise(regions[i].base, REGION_HEAD, MADV_NOHUGEPAGE);
#endif
    }
}

static void region_reserve(Region *r)
{
    (void)r;
    regions_reserve();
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

char *region_base(Region *r)
{
    if (!r->base)
    {
        region_reserve(r);
    }
    return r->base;
}

static size_t slice_size; // (written once, before any thread asks for its part)

void region_slices(Region *r, size_t elem)
{
    slice_size = REGION_RESERVE / 2 / (elem * 4096) * (elem * 4096);
    char *p = mmap(NULL, slice_size * REGION_SLICES, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
    {
        fprintf(stderr, "modal: cannot reserve %zu bytes of address space\n", slice_size * REGION_SLICES);
        exit(70);
    }
    region_base(r); // (its set is reserved)
    region_slice(r, p, 0);
}

void region_slice(Region *r, char *table, uint32_t n)
{
    region_part(r, table, slice_size, n);
}

size_t region_share(Region *r, uint32_t others)
{
    region_base(r);
    if (!others || r->used > REGION_RESERVE / 2)
    {
        return 0;
    }
    r->reserved = REGION_RESERVE / 2;
    return REGION_RESERVE / 2 / others / 4096 * 4096;
}

void region_part(Region *r, char *base, size_t part, uint32_t n)
{
    region_base(r); // (its set is reserved)
    *r = (Region){.base = base + n * part, .reserved = part};
#ifdef MADV_NOHUGEPAGE
    madvise(r->base, REGION_HEAD, MADV_NOHUGEPAGE);
#endif
}

void region_whole(Region *r)
{
    r->used = r->reserved; // (peak stays: the pages that were touched are not known here)
}

void region_freeze(Region *r, int on)
{
    if (r->used && on == 2)
    {
        region_alloc(r, 0, 4096);
        r->frozen = r->used;
    }
    if (r->frozen)
    {
        mprotect(r->base, r->frozen, on ? PROT_READ : PROT_READ | PROT_WRITE);
    }
}

void region_open(void *at)
{
    mprotect((void *)((uintptr_t)at & ~(uintptr_t)4095), 8192, PROT_READ | PROT_WRITE);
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
