// house.h (v3): what a delivered program carries beside its own code: how it starts and ends, how
// it writes, how it stops. Pieces of machine code that need no library, each one in the file only
// when the program uses it (deliver.c).
//
// A piece is reached, and reaches the others, by holes, as the functions of the program do. In the
// memory of the program there is HouseState, at a fixed address, when some piece writes.
#ifndef MODAL_V3_HOUSE_H
#define MODAL_V3_HOUSE_H

#include <stddef.h>
#include <stdint.h>

// The pieces, in the order they are in the file. 1: it goes on in the first after it that is there.
#define HOUSE_PIECES(P)                                                                            \
    P(TOP, 1)          /* the start: the hardware's stack is memory of the program's own */        \
    P(FRAMES, 1)       /* where the frames are */                                                  \
    P(INIT, 1)         /* what runs before main */                                                 \
    P(MAIN, 1)         /* main, and then one of the next two */                                    \
    P(LAST_WRITTEN, 1) /* what was not written yet is, and the status is main's */                 \
    P(LAST, 1)         /* the status is main's */                                                  \
    P(EXIT, 0)         /* the process ends: edi */                                                 \
    P(FLUSH, 0)        /* what is in the buffer is written */                                      \
    P(OUT, 0)          /* rdx bytes at rsi, to the file edi */                                     \
    P(TEXT_KEPT, 1)    /* TEXT, when a record may be where it goes */                              \
    P(TEXT, 0)         /* rdx bytes at rsi */                                                      \
    P(BYTE, 1)         /* the byte in sil */                                                       \
    P(CH, 0)           /* the byte in cl */                                                        \
    P(UINT_TOO, 1)     /* UINT, of who has INT */                                                  \
    P(INT, 0)                                                                                      \
    P(UINT, 0)                                                                                     \
    P(BOOL, 0)                                                                                     \
    P(PLACE, 1)        /* a message with its place: the entry of the table at rbx */               \
    P(SAY, 1)          /* ... without it */                                                        \
    P(ZSTR, 0)         /* the text at rsi, that ends in a zero */                                  \
    P(TELL, 0)         /* a message in parts, with what only the run knows between them */         \
    P(HOLD, 1)         /* a stop with no such parts is kept in the record at rsi */                \
    P(KEEP, 0)         /* ... with them */                                                         \
    P(TRAP, 0)         /* a stop, message rcx: the plainest */                                     \
    P(TRAP_WRITTEN, 0) /* ... of a program that writes */                                          \
    P(TRAP_BACK, 0)    /* ... that has boundaries, where a stop comes back to */                   \
    P(PTRAP, 0)        /* the same three, of a program that has a message in parts */              \
    P(PTRAP_WRITTEN, 0)                                                                            \
    P(PTRAP_BACK, 0)                                                                               \
    P(PTRAP_KEPT, 0)  /* ... and records */                                                        \
    P(WHOLE, 0)       /* there, a stop whose message has no parts */                               \
    P(RAISE, 0)       /* the stop that the record at rsi keeps */                                  \
    P(SYS_WRITTEN, 1) /* SYS, of a program that writes */                                          \
    P(SYS, 0)         /* a call of the system */                                                   \
    P(COPY, 0)                                                                                     \
    P(ZERO, 0)                                                                                     \
    P(ERR_NAME, 0) /* where the name of error rsi is */                                            \
    P(SK_CH, 0)    /* to the program's own `out`, at rsi: its function is at rcx */                \
    P(SK_UINT, 1)                                                                                  \
    P(SK_INT, 0)                                                                                   \
    P(SK_BOOL, 1)                                                                                  \
    P(SINK, 0)   /* r8 bytes at rdx */                                                             \
    P(SK_STR, 0) /* the slice whose two words are at rdx */

typedef enum
{
#define HOUSE_ID(name, falls) HOUSE_##name,
    HOUSE_PIECES(HOUSE_ID)
#undef HOUSE_ID
    HOUSE__COUNT,
} HousePiece;

// A hole: 4 bytes, `at` bytes from the start of its piece. Of a piece (what < HOUSE__COUNT) and of
// the functions, a distance; of the others an address, and `add`.
enum
{
    HOUSE_TO_INIT = HOUSE__COUNT,
    HOUSE_TO_MAIN,
    HOUSE_AT_STATE,
    HOUSE_AT_FRAMES,
    HOUSE_AT_TOP,
    HOUSE_AT_MSGS,
    HOUSE_AT_ERRORS,
};
typedef struct
{
    uint32_t at;
    uint16_t what, add;
} HouseHole;

typedef struct
{
    uint64_t boundary, keep; // as Run's (cut.c)
    uint64_t record;         // where what is written goes, when it is not to a file
    uint32_t len, fd;        // of the buffer; the file it goes to, less one
    uint8_t buf[4096];
} HouseState;

// An entry of the table of messages, and one of that of errors: texts are addresses.
typedef struct
{
    uint32_t what, path; // (path 0: no place)
    uint32_t line, col : 24, kind : 8;
} HouseMsg;
typedef struct
{
    uint64_t number, name, len;
} HouseError;

#define HOUSE_STACK 512 // bytes of the hardware's stack that no piece takes more than

// NULL: there are none for this machine.
const uint8_t *house_piece(HousePiece p, size_t *len);
int house_falls(HousePiece p);
const HouseHole *house_holes(HousePiece p, uint32_t *n);

#endif
