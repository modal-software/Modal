// serve.h (v3): --open: the program is compiled, answered for, and kept; then each line of the
// standard input asks again, of the file as it is then. What an edit did not touch is not made
// again (sema/again.h), and what is answered is what a compile from nothing answers.
// Only the program's own file is edited in place: when another one it is made of has another text, or
// is not there, or is where there was none, everything is made again.
//
// An answer is what the mode says (--check: the messages; --run: they, or what the program does),
// and then a line of its own on the standard output, that begins with SERVE_MARK:
//     STATUS made=edited|none|whole bodies=N closed=N lowered=N asked=N patched=N us=N why=TEXT
// bodies: checked; closed: the functions of the graph of calls, when it was closed again; lowered:
// functions whose code was made, `asked` of them for something their text does not say (whom they
// call, a line); patched: calls filled in again. us: microseconds, until the answer is known, or
// the program can run. The program's input is empty: that of this process is what asks.
#ifndef MODAL_V3_SERVE_H
#define MODAL_V3_SERVE_H

#include "tear/tear.h"
#include "v3/sema/check.h"
#include "v3/sema/module.h"

#define SERVE_MARK "\x01== "

typedef struct
{
    const char *path;
    char **argv; // of this process: it begins again by them
    int run;     // --run (0: --check)
    int fold;
    int (*other)(
        Ck *checked,
        int fold); // a program the machine code does not cover: runs it, and gives its status
} Serve;
int serve(const Serve *s, ModuleSet *ms, Tear *tear);

#endif
