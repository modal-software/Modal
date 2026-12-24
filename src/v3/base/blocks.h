// blocks.h (v3): memory of a program kept open, taken in blocks and given back by who took them.
//
// The memory of a compile goes away whole, when its phase ends (region.h). What an edit makes takes the
// place of what the one before it made, and that is given back there, on the line that replaces it:
// nothing here looks for what is out of use, counts who uses it, or gives anything back by itself.
#ifndef MODAL_V3_BLOCKS_H
#define MODAL_V3_BLOCKS_H

#include "v3/base/region.h"
#include "v3/base/vec.h"

typedef struct
{
    uint32_t from, n; // in units, from the origin
} Block;

// Places in one table that others name by number: the text of a file, its tokens, the infos.
typedef struct
{
    Region *region; // where a block that no free one can be is made (NULL: the table has `end` units)
    char *origin;   // unit 0
    size_t unit;    // the bytes of one
    uint32_t end;
    VEC(Block) free; // given back, by place; two that touch are one
} Blocks;

// n units, or more (it says how many). n is 0 in what it returns when there is no room.
Block block_take(Blocks *b, uint32_t n);
void block_give(Blocks *b, Block x);
// What is past the first n units of x is given back.
Block block_trim(Blocks *b, Block x, uint32_t n);

static inline void *block_at(const Blocks *b, Block x)
{
    return b->origin + (size_t)x.from * b->unit;
}

// A region of its own, for what one thing owns: made empty, and given back whole.
Region region_own(void);
void region_end(Region *r);

#endif
