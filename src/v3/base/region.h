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
    size_t frozen;   // region_freeze: the bytes that were there the first time
} Region;

typedef struct
{
    size_t used;
} RegionMark;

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
// A check: what is in it now cannot be written (a write faults) until it is let go (on = 0).
void region_freeze(Region *r, int on);
RegionMark region_mark(const Region *r);
void region_release(Region *r, RegionMark m); // back to a mark; the pages stay mapped
void region_reset(Region *r);                 // back to empty; the pages are returned

// Allocate n values of type T in region r.
#define REGION_NEW(r, T, n) ((T *)region_alloc((r), sizeof(T) * (size_t)(n), _Alignof(T)))
#define REGION_ZNEW(r, T, n) ((T *)region_zalloc((r), sizeof(T) * (size_t)(n), _Alignof(T)))

#endif
