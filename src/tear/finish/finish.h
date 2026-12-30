// finish.h: the finish: from pieces to a program. It answers where each piece goes: it takes only
// what is reached from the entry, puts it in an order that is always the same, and fills the
// holes. Before this no address exists.
//
// Its memory is of malloc: tear_reach_free and tear_image_free give it back.
#ifndef TEAR_FINISH_H
#define TEAR_FINISH_H

#include "tear/back/back.h"
#include "tear/tear.h"

// A piece of data: what a REF_DATA names.
typedef struct
{
    enum
    {
        DATA_FIXED,    // bytes that nobody writes
        DATA_BYTES,    // bytes the program writes
        DATA_ZERO,     // all zero, and not in the file
        DATA_STOPS,    // made here: a TearPlace for each place where the program may stop
        DATA_FUNCTIONS // made here: one for each function, by address, and a last one after all
    } kind;
    uint32_t align; // a power of 2, up to 4096
    uint64_t size;
    const void *bytes;
    uint32_t ninside; // addresses of its own bytes that it has: where each is, and of which
    const uint32_t (*inside)[2];
} TearData;

typedef struct
{
    uint32_t at;     // the address
    uint32_t say[4]; // what the guest wants said of it
} TearPlace;

// What the program is made of. A function is named by a number of the guest's.
typedef struct
{
    void *ctx;
    const TearPiece *(*piece)(void *ctx, uint64_t who); // (NULL: there is none)
    // Those below `numbered` go in this order. The others go after them, by `before`.
    uint32_t numbered;
    int (*before)(void *ctx, uint64_t a, uint64_t b);
    // For the tables. stop NULL: of the function itself.
    void (*say)(void *ctx, uint64_t who, const TearStop *stop, uint32_t say[4]);
    const TearData *data;
    uint32_t ndata;
} TearParts;

typedef struct
{
    uint64_t who;
    const TearPiece *piece;
    uint64_t deepest; // the bytes of stack it and whom it calls may take
    uint32_t next;    // (while looking: which hole; UINT32_MAX: done)
} TearReached;

typedef struct
{
    TearReached *fn;
    uint32_t n, cap;
    uint32_t *of;          // 1 + where in fn each of the numbered is
    uint32_t *named, mask; // the others, by a hash
    uint32_t nnamed;
    uint8_t *data; // of each piece of data: is it reached?
    uint64_t stops;
    uint64_t missing; // whom `piece` did not have
} TearReach;

#define TEAR_BOTTOMLESS UINT64_MAX
// Adds to r (all zero: empty) what is reached from `who`, and gives the most stack that a call of
// it may take (BOTTOMLESS: some function may call itself). 0: `missing` has no piece.
uint64_t tear_reach(TearReach *r, const TearParts *p, uint64_t who);
void tear_reach_free(TearReach *r);

typedef struct
{
    uint8_t *file; // the program, as it is in a file
    size_t size;
    uint64_t base, entry;        // addresses
    uint64_t text, data, memory; // bytes: up to where the text goes; where the data begins, and
                                 // how far it goes in memory, both from the base
    uint64_t code;               // bytes of code in it
} TearImage;

// NULL: it is larger than what the instructions reach (2 GB).
TearImage *tear_image(Tear *t, const TearParts *p, TearReach *r, uint64_t entry);
void tear_image_free(TearImage *i);

// To a file that is there whole or is not there. 0: it was done; or errno.
int tear_image_write(const TearImage *i, const char *path);
// This process becomes the program. It comes back only if it could not: errno.
int tear_image_run(const TearImage *i, char **argv, char **envp);
// In the memory of this process, for who tests: its address there, or NULL.
void *tear_image_map(const TearImage *i);
void tear_image_unmap(const TearImage *i);

#endif
