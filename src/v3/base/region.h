// region.h (v3): one reserved range of address space per phase, filled from the start.
// Reserving costs only address space (MAP_NORESERVE); a page is supplied when first written, so
// nothing is copied when a region grows and nothing is freed until the phase drops it whole.
#ifndef MODAL_V3_REGION_H
#define MODAL_V3_REGION_H

#include <stddef.h>
#include <stdint.h>

typedef struct
{
    char *base;      // NULL until first used
    size_t used;     // bytes handed out, from base
    size_t reserved; // size of the reservation
    size_t peak;     // the most ever handed out
    size_t frozen;   // region_freeze: the bytes it covers
} Region;

typedef struct
{
    size_t used;
} RegionMark;

// 4 GB of address space per region: a ceiling, not a cost.
#define REGION_RESERVE ((size_t)4 << 30)

// Phases own their regions: a phase's region is dropped (region_reset) when the phase ends.
typedef enum
{
    REGION_SOURCE, // file contents, interned names: live for the whole compilation
    REGION_PARSE,  // tokens and nodes
    REGION_CHECK,  // symbols, types, scopes
    REGION_LOWER,  // MIR of the function being built: reset per function
    REGION_EMIT,   // machine code and object bytes
    REGION_INFO,   // what the check knows of each node, in the order they are checked
    REGION_NODEAT, // by a node's place in REGION_PARSE: which of those it has
    REGION__COUNT,
} RegionId;

// Each thread has its own set: what a worker makes is in its memory, with no lock, and stays there
// when the round ends (what another thread reads of it is by address).
extern _Thread_local Region regions[REGION__COUNT];

void *region_alloc(Region *r, size_t size, size_t align);
void *region_zalloc(Region *r, size_t size, size_t align);
char *region_base(Region *r);  // where it starts (reserving it if it was not yet)
void region_whole(Region *r);  // all of it is in use, as one table that starts zero
// The region, still empty, becomes a table that every thread adds to, each in a part of its own (the
// caller's is part 0) that starts at a whole number of elements of `elem` bytes; region_slice makes r,
// another thread's, the part n of the table that starts at `table`.
void region_slices(Region *r, size_t elem);
void region_slice(Region *r, char *table, uint32_t n);
#define REGION_SLICES 64
// The upper half of what the region (the caller's, in use or not) has reserved is shared among
// `others` threads: region_part makes r, one of theirs, part n (from 0) of it. Every address is
// still in the region's REGION_RESERVE bytes. Returns the bytes of a part; 0: the lower half is not
// enough for what is in the region already.
size_t region_share(Region *r, uint32_t others);
void region_part(Region *r, char *base, size_t part, uint32_t n);
// A check: what is in it cannot be written (a write faults) until it is let go (on = 0). What is
// added while it is frozen can: on = 2 freezes what is there now, on = 1 what was the last time.
void region_freeze(Region *r, int on);
void region_open(void *at); // ... but the page of `at`, where who asks has the right to write
RegionMark region_mark(const Region *r);
void region_release(Region *r, RegionMark m); // back to a mark; the pages stay mapped
void region_reset(Region *r);                 // back to empty; the pages are returned

// Allocate n values of type T in region r.
#define REGION_NEW(r, T, n) ((T *)region_alloc((r), sizeof(T) * (size_t)(n), _Alignof(T)))
#define REGION_ZNEW(r, T, n) ((T *)region_zalloc((r), sizeof(T) * (size_t)(n), _Alignof(T)))

#endif
