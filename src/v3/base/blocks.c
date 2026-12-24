// blocks.c (v3): see blocks.h.
#include "v3/base/blocks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define OWN_RESERVE ((size_t)1 << 30) // address space, not memory

static void free_insert(Blocks *b, uint32_t at, Block x)
{
    if (b->free.len == b->free.cap)
    {
        b->free.cap = b->free.cap ? 2 * b->free.cap : 16;
        b->free.data = realloc(b->free.data, b->free.cap * sizeof(Block));
        if (!b->free.data)
        {
            fputs("modal: no memory for the free blocks\n", stderr);
            exit(70);
        }
    }
    memmove(&b->free.data[at + 1], &b->free.data[at], (b->free.len - at) * sizeof(Block));
    b->free.data[at] = x;
    b->free.len++;
}

static void free_remove(Blocks *b, uint32_t at)
{
    b->free.len--;
    memmove(&b->free.data[at], &b->free.data[at + 1], (b->free.len - at) * sizeof(Block));
}

Block block_take(Blocks *b, uint32_t n)
{
    for (uint32_t i = 0; i < b->free.len; i++)
    {
        Block *f = &b->free.data[i];
        if (f->n < n)
        {
            continue;
        }
        Block x = {f->from, n};
        f->from += n, f->n -= n;
        if (!f->n)
        {
            free_remove(b, i);
        }
        return x;
    }
    if (!b->region)
    {
        return (Block){0, 0};
    }
    size_t at = (size_t)((region_base(b->region) + b->region->used) - b->origin);
    size_t from = (at + b->unit - 1) / b->unit;
    if (region_base(b->region) + b->region->used < b->origin || from + n > UINT32_MAX - 1)
    {
        return (Block){0, 0};
    }
    region_alloc(b->region, (from + n) * b->unit - at, 1);
    return (Block){(uint32_t)from, n};
}

void block_give(Blocks *b, Block x)
{
    if (!x.n)
    {
        return;
    }
    uint32_t i = 0;
    while (i < b->free.len && b->free.data[i].from < x.from)
    {
        i++;
    }
    int before = i && b->free.data[i - 1].from + b->free.data[i - 1].n == x.from;
    int after = i < b->free.len && x.from + x.n == b->free.data[i].from;
    if (before)
    {
        b->free.data[i - 1].n += x.n + (after ? b->free.data[i].n : 0);
        if (after)
        {
            free_remove(b, i);
        }
    }
    else if (after)
    {
        b->free.data[i].from = x.from, b->free.data[i].n += x.n;
    }
    else
    {
        free_insert(b, i, x);
    }
}

Block block_trim(Blocks *b, Block x, uint32_t n)
{
    if (n < x.n)
    {
        block_give(b, (Block){x.from + n, x.n - n});
        x.n = n;
    }
    return x;
}

Region region_own(void)
{
    char *p = mmap(NULL, OWN_RESERVE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
    {
        fputs("modal: cannot reserve address space for an edit\n", stderr);
        exit(70);
    }
#ifdef MADV_NOHUGEPAGE
    madvise(p, OWN_RESERVE, MADV_NOHUGEPAGE); // (an edit uses little)
#endif
    return (Region){.base = p, .reserved = OWN_RESERVE};
}

void region_end(Region *r)
{
    if (r->base)
    {
        munmap(r->base, r->reserved);
    }
    *r = (Region){0};
}
