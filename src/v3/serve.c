// serve.c (v3): see serve.h.
#include "v3/serve.h"

#include "v3/base/diag.h"
#include "v3/sema/again.h"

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

static void answered(const char *made, const Again *a, int status, uint64_t from, const char *why)
{
    printf(SERVE_MARK "%d made=%s bodies=%u closed=%u us=%llu why=%s\n", status, made, a->bodies, a->closed,
           (unsigned long long)(now_us() - from), why ? why : "");
    fflush(stdout);
}

// Everything goes at once, and is made again by a process that knows nothing of this one.
static void begin_again(const Serve *s, const char *why)
{
    fflush(stdout);
    setenv(WHY, why, 1);
    execv("/proc/self/exe", s->argv);
    perror("modal3: cannot begin again");
    exit(70);
}

int serve(const Serve *s, ModuleSet *ms, Tear *tear)
{
    uint64_t from = now_us();
    const char *why = "a file with an error that is not of the check", *before = getenv(WHY);
    Open *o = NULL;
    if (!ms->errors)
    {
        Ck *checked = NULL;
        const char *read = diag_count() ? why : NULL; // (said as the files were read: it is not kept)
        ms->open = o = open_new();
        check_set(ms, NULL, 0, tear, &checked);
        why = open_ready(o, ms);
        why = read ? read : why;
        open_say(o);
    }
    answered("whole", &(Again){0}, diag_status(), from, before);
    unsetenv(WHY);
    while (asked())
    {
        from = now_us();
        int file = why ? -1 : open(s->path, O_RDONLY | O_CLOEXEC);
        struct stat was, is;
        if (file < 0 || fstat(file, &was))
        {
            begin_again(s, why ? why : "the file cannot be read");
        }
        Again a = check_again(o, file, (size_t)was.st_size);
        if (fstat(file, &is) || is.st_size != was.st_size || memcmp(&is.st_mtim, &was.st_mtim, sizeof is.st_mtim))
        {
            begin_again(s, "the file was written as it was read");
        }
        close(file);
        if (a.kind == EDIT_REST)
        {
            begin_again(s, a.why);
        }
        diag_reset();
        open_say(o);
        answered(a.kind == EDIT_NONE ? "none" : "edited", &a, diag_status(), from, NULL);
    }
    return 0;
}
