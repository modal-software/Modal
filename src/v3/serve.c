// serve.c (v3): see serve.h.
#include "v3/serve.h"

#include "v3/base/diag.h"
#include "v3/mir/lower.h"
#include "v3/sema/again.h"
#include "v3/sema/check.h"
#include "v3/sema/typed.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define WHY "MODAL3_OPEN_WHY" // in the environment: why the process before this one began again

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

// The next line of the standard input, which says nothing but that an answer is wanted. One byte at a time:
// what comes after it may be for the process that takes the place of this one.
static int asked(void)
{
    char c = 0;
    while (c != '\n')
    {
        if (read(0, &c, 1) != 1)
        {
            return 0;
        }
    }
    return 1;
}

// What an answer took, and what was made again for it.
typedef struct
{
    const char *made, *why;
    uint32_t bodies, closed, lowered, asked, patched;
    int status;
    uint64_t from, to;
} Answer;

static void answered(const Answer *a)
{
    printf(SERVE_MARK
           "%d made=%s bodies=%u closed=%u lowered=%u asked=%u patched=%u us=%llu why=%s\n",
           a->status, a->made, a->bodies, a->closed, a->lowered, a->asked, a->patched,
           (unsigned long long)(a->to - a->from), a->why ? a->why : "");
    fflush(stdout);
}

// Everything goes at once, and is made again by a process that knows nothing of this one.
static _Noreturn void begin_again(const Serve *s, const char *why)
{
    fflush(stdout);
    setenv(WHY, why, 1);
    execv("/proc/self/exe", s->argv);
    perror("modal3: cannot begin again");
    exit(70);
}

// The program, as it is to run: what an answer changes is made when the next one is asked that has
// no error.
typedef struct
{
    const Serve *s;
    Tear *tear;
    Typed *typed;
    Lowered *code;
    MirCut *cut;
    int lines_moved; // since it was lowered
} Kept;

// The program runs. What was said of it is said already, so what does not go well from here on is
// what a compile from nothing would say too. Returns why it is not kept (NULL: it is).
static const char *run(Kept *k, Open *o, Ck *checked, Answer *a)
{
    const char *why = NULL;
    const OpenChanged x = o ? open_changed(o) : (OpenChanged){0};
    fflush(stdout);
    if (!k->code)
    {
        k->typed = typed_open(checked);
        k->code = k->typed ? lower_open(k->typed, k->s->fold, k->tear, &why) : NULL;
        if (!k->code)
        {
            why = why ? why : "a program the check did not keep";
            fprintf(stderr, "modal3: unsupported: %s\n", why);
            a->status = 78, a->to = now_us();
            return why;
        }
        a->lowered = lowered(k->code)->nfuncs;
        k->cut = mir_cut_open(lowered(k->code), k->tear);
        if (!k->cut)
        {
            a->to = now_us();
            a->status = k->s->other(checked, k->s->fold);
            return "a program that is not covered by the machine code";
        }
    }
    else if (x.nedited || x.ntold || x.nfaces || k->lines_moved)
    {
        LowerAgain l = lower_again(
            k->code, k->tear,
            &(LowerEdit){x.edited, x.told, x.faces, x.nedited, x.ntold, x.nfaces, k->lines_moved});
        if (l.why || mir_cut_again(k->cut, l.fns, l.n, &a->patched))
        {
            begin_again(k->s, l.why ? l.why : "there is no room for the code of what changed");
        }
        a->lowered = l.n, a->asked = l.asked;
    }
    k->lines_moved = 0;
    if (getenv("MODAL3_FACTS")) // (a check: tests/edit_diff.py)
    {
        lowered_facts(k->code);
        uint32_t wrong = mir_cut_check(k->cut);
        if (wrong != UINT32_MAX)
        {
            fprintf(stderr, "modal3: the code of function %u is not what is made of it\n", wrong);
        }
    }
    a->to = now_us();
    a->status = mir_cut_go(k->cut);
    return NULL;
}

// `--check` says too that a program was checked only in part (only then: `--run` says nothing of it).
// Such a program is not kept: what a body left out is not known apart, so an edit could not take it back.
static const char *left(const Serve *s, const Ck *checked, const char *why)
{
    const int some = !s->run && classify_left(check_out(checked));
    return why || !some ? why : "a program that is checked only in part";
}

int serve(const Serve *s, ModuleSet *ms, Tear *tear)
{
    Answer a = {.made = "whole", .why = getenv(WHY), .from = now_us()};
    const char *why = "a file with an error that is not of the check";
    Kept kept = {.s = s, .tear = tear};
    Open *o = NULL;
    Ck *checked = NULL;
    if (!ms->errors)
    {
        const char *read = diag_count() ? why : NULL; // (said as the files were read: it is not kept)
        ms->open = o = open_new();
        check_set(ms, NULL, 0, tear, &checked);
        why = open_ready(o, ms);
        why = read ? read : why;
        open_say(o);
        why = left(s, checked, why);
    }
    a.status = diag_status(), a.to = now_us();
    if (s->run && !a.status)
    {
        const char *not = run(&kept, why ? NULL : o, checked, &a);
        why = why ? why : not;
    }
    answered(&a);
    unsetenv(WHY);
    while (asked())
    {
        a = (Answer){.from = now_us()};
        why = why || !modules_moved(ms) ? why : "another file of the program is not as it was";
        int file = why ? -1 : open(s->path, O_RDONLY | O_CLOEXEC);
        struct stat was, is;
        if (file < 0 || fstat(file, &was))
        {
            begin_again(s, why ? why : "the file cannot be read");
        }
        Again e = check_again(o, file, (size_t)was.st_size);
        if (fstat(file, &is) || is.st_size != was.st_size || memcmp(&is.st_mtim, &was.st_mtim, sizeof is.st_mtim))
        {
            begin_again(s, "the file was written as it was read");
        }
        close(file);
        if (e.kind == EDIT_REST)
        {
            begin_again(s, e.why);
        }
        diag_reset();
        open_say(o);
        why = left(s, checked, why);
        a.made = e.kind == EDIT_NONE ? "none" : "edited", a.bodies = e.bodies, a.closed = e.closed;
        a.status = diag_status(), a.to = now_us();
        kept.lines_moved |= e.lines_moved;
        if (s->run && !a.status)
        {
            why = run(&kept, o, checked, &a);
        }
        answered(&a);
    }
    return 0;
}
