// serve.h (v3): --open: the program is compiled, answered for, and kept; then each line of the standard input
// asks again, of the file as it is then. What an edit did not touch is not made again (sema/again.h), and what
// is answered is what a compile from nothing answers.
//
// An answer is what the mode says (--check: the messages; --run: they, or what the program does), and then a
// line of its own on the standard output, that begins with SERVE_MARK:
//     STATUS made=edited|none|whole bodies=N closed=N lowered=N patched=N us=N why=TEXT
#ifndef MODAL_V3_SERVE_H
#define MODAL_V3_SERVE_H

#include "v3/sema/module.h"
#include "tear/tear.h"

#define SERVE_MARK "\x01== "

typedef struct
{
    const char *path;
    char **argv; // of this process: it begins again by them
    int run;     // --run (0: --check)
    int fold;
} Serve;
int serve(const Serve *s, ModuleSet *ms, Tear *tear);

#endif
