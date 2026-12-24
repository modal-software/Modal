// diag.h (v3): diagnostics as values, from defs/diag.def.
#ifndef MODAL_V3_DIAG_H
#define MODAL_V3_DIAG_H

#include "v3/base/region.h"
#include "v3/base/vec.h"

#include <stddef.h>
#include <stdint.h>

typedef enum
{
#define DIAG(name, status, text) DIAG_##name,
#include "v3/defs/diag.def"
#undef DIAG
    DIAG__COUNT,
} DiagCode;

// Where: a file and a byte range in it (line and column are computed when printed). A Span with
// end 0 is "nowhere in particular" (a usage error, an unreadable file).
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

// A file whose text diagnostics point into: the id goes in Span.file. The name and the text must
// outlive the compilation (the text is in REGION_SOURCE).
uint32_t diag_add_file(const char *name, const char *src, size_t len);

// The text of a file is now these parts of its `src`, one after the other. An offset goes on being one
// in `src`; the lines and the columns are of the text as it reads.
typedef struct
{
    uint32_t from, to;
} TextSpan;
void diag_edited(uint32_t file, const TextSpan *spans, uint32_t n);
uint32_t diag_place(uint32_t file, uint32_t offset); // where that is in the text as it reads now

// Print the diagnostic and remember its status for diag_status. With a span, the header is
// `error [file:line:column]: text` followed by the source line and a caret under the start: the
// line and column are computed here, from the span, and nowhere else.
void diag_report(const Diag *d);

// Line and column (1-based) of a byte offset in a registered file.
void diag_position(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col);
// The same, and the file's name.
const char *diag_where(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col);
extern int diag_warnings; // print the diagnostics whose status is 0 (warnings); they never fail
int diag_is_warning(DiagCode code); // its status is 0
// On: this thread's diagnostics are counted, not said. Returns how many there were since the last
// call; off, they are said again.
int diag_hush(int on);
// While k is given, what this thread reports is put in it, with a copy of its texts, and not said: it is
// said, by giving it to diag_report again, when and where who keeps it wants. NULL: no more.
typedef struct
{
    Region *region;
    VEC(Diag) said;
    int lines; // the place of something was asked: a text may have a line's number
} DiagKept;
void diag_keep(DiagKept *k);
int diag_keeping(void);
void diag_reset(void); // nothing was reported: what is said from here on is another answer
int diag_status(void);              // 0 when nothing was reported
int diag_count(void);

#endif
