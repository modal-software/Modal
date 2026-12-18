// diag.h (v3): diagnostics as values, from defs/diag.def.
#ifndef MODAL_V3_DIAG_H
#define MODAL_V3_DIAG_H

#include <stdint.h>

typedef enum
{
#define DIAG(name, status, text) DIAG_##name,
#include "v3/defs/diag.def"
#undef DIAG
    DIAG__COUNT,
} DiagCode;

// Where: a file and a byte range in it (line and column are computed when printed).
typedef struct
{
    uint32_t file;
    uint32_t start, end;
} Span;

#define DIAG_MAX_ARGS 4

typedef struct
{
    DiagCode code;
    Span at;
    const char *args[DIAG_MAX_ARGS];
} Diag;

// Print the diagnostic and remember its status for diag_status.
void diag_report(const Diag *d);
int diag_status(void); // 0 when nothing was reported
int diag_count(void);

#endif
