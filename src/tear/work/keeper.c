// keeper.c: a fault of the process. It answers: which step was it, and how does the work go on?
//
// A forbidden access may have written anywhere before it was seen, so nothing in this memory is
// trusted: the process begins again in the same place (execve), and is told, in the environment,
// which steps go by the plain route from the start. One is added each time: when many steps fault,
// it does not matter which was first, for all are in the list at the end.
//
// What the handler calls is allowed in one. State of the process, and not of a run: handlers are
// too.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/work/inside.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NAME "TEAR_AGAIN"
#define ENV_MOST 4096

typedef struct
{
    uint64_t id;
    uint32_t run, child, step;
} Kept;

static struct
{
    char **argv; // NULL: nobody asked for a keeper
    Kept kept[TEAR_RESTARTS];
    uint32_t n, run, told; // (told: strands said in that run before the process began again)
    int before;            // the process began again
    TearStrands *now;
    _Atomic uint32_t ending;
} keeper;

static _Thread_local TearAt *here; // whose steps this thread runs
static _Thread_local _Alignas(
    16) char alt[16 << 10]; // the stack of the handler: the other may be what is full
static _Thread_local int alt_set;

int keeper_goes_on(void)
{
    return !atomic_load(&keeper.ending);
}

int keeper_kept(const TearStrands *r, TearNode x)
{
    for (uint32_t i = 0; i < keeper.n; i++)
    {
        const Kept *k = &keeper.kept[i];
        if (k->run == r->id && k->id == tear_id(x.strand) && k->step == x.step &&
            k->child == (x.strand->number == TEAR_CHILD))
        {
            return 1;
        }
    }
    return 0;
}

void keeper_run(TearStrands *r)
{
    keeper.now = r;
    for (uint32_t i = 0; i < keeper.n; i++)
    {
        r->kept |= keeper.kept[i].run == r->id;
    }
    r->again = !keeper.before || r->id > keeper.run ? 0 : r->id < keeper.run ? r->n : keeper.told;
}

void keeper_worker(TearAt *a)
{
    here = a;
    if (keeper.argv && a && !alt_set)
    {
        alt_set = 1;
        sigaltstack(&(stack_t){.ss_sp = alt, .ss_size = sizeof alt}, NULL);
    }
}

// ---- in the handler -----------------------------------------------------------------------------

static char *put(char *to, const char *text)
{
    while (*text)
    {
        *to++ = *text++;
    }
    return to;
}

static char *put_number(char *to, uint64_t n)
{
    char digit[20];
    int k = 0;
    do
    {
        digit[k++] = (char)('0' + n % 10);
    } while (n /= 10);
    while (k)
    {
        *to++ = digit[--k];
    }
    return to;
}

static char *put_kept(char *to, const Kept *k)
{
    to = put_number(put(to, " "), k->run);
    to = put_number(put(to, k->child ? "c" : "n"), k->id);
    return put_number(put(to, "."), k->step);
}

#ifdef __linux__
extern char **environ;

static void begin_again(void)
{
    static char text[64 + TEAR_RESTARTS * 64], *env[ENV_MOST];
    // (This time it may have gone less far than the time before: what was said then is still said.)
    const uint32_t run = keeper.now->id, told = atomic_load(&keeper.now->told);
    if (!keeper.before || run > keeper.run || (run == keeper.run && told > keeper.told))
    {
        keeper.run = run;
        keeper.told = told;
    }
    char *to = put_number(put(text, NAME "="), keeper.run);
    to = put_number(put(to, ":"), keeper.told);
    for (uint32_t i = 0; i < keeper.n; i++)
    {
        to = put_kept(to, &keeper.kept[i]);
    }
    *to = 0;
    uint32_t n = 0;
    env[n++] = text;
    for (char **e = environ; *e && n < ENV_MOST - 1; e++)
    {
        env[n++] = *e;
    }
    env[n] = NULL;
    sigset_t none; // (a signal is held while its handler runs, and execve keeps it so)
    sigemptyset(&none);
    pthread_sigmask(SIG_SETMASK, &none, NULL);
    execve("/proc/self/exe", keeper.argv, env);
}
#else
static void begin_again(void)
{
}
#endif

static void on_fault(int sig)
{
    if (atomic_exchange(&keeper.ending, 1))
    {
        for (;;) // (another thread is ending the process)
        {
            pause();
        }
    }
    TearAt *a = here;
    const Frame *f = a && a->depth ? &a->frame[a->depth - 1] : NULL;
    char text[256], *to = put(text, "tear: a fault (signal ");
    to = put(put_number(to, (uint64_t)sig), ")");
    if (f)
    {
        Kept k = {tear_id(f->node.strand), a->run->id, f->node.strand->number == TEAR_CHILD,
                  f->node.step};
        to = put_kept(put(to, " in step"), &k);
        if (!f->plain && !a->run->plan.strict && keeper.n < TEAR_RESTARTS)
        {
            // What is being said is let to its end, so it is not said twice.
            for (uint32_t i = 0; i < 100 && atomic_load(&a->run->telling); i++)
            {
                usleep(1000);
            }
            keeper.kept[keeper.n++] = k;
            begin_again();
        }
        to = put(to, f->plain ? ", by the plain route too" : ", and it is not begun again");
    }
    to = put(to, f ? "\n" : " outside of any step\n");
    if (write(2, text, (size_t)(to - text)) < 0)
    {
        // (there is nobody to tell)
    }
    signal(sig, SIG_DFL); // (it happens again when this comes back, and ends the process)
    if (sig == SIGABRT)
    {
        raise(sig);
    }
}

// -------------------------------------------------------------------------------------------------

static void read_kept(const char *text)
{
    char *at;
    keeper.before = 1;
    keeper.run = (uint32_t)strtoul(text, &at, 10);
    keeper.told = *at == ':' ? (uint32_t)strtoul(at + 1, &at, 10) : 0;
    while (*at == ' ' && keeper.n < TEAR_RESTARTS)
    {
        Kept k = {.run = (uint32_t)strtoul(at + 1, &at, 10)};
        k.child = *at == 'c';
        k.id = *at ? strtoull(at + 1, &at, 10) : 0;
        k.step = *at ? (uint32_t)strtoul(at + 1, &at, 10) : 0;
        keeper.kept[keeper.n++] = k;
    }
}

void tear_keeper(char **argv)
{
    static const int faults[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    const char *before = getenv(NAME);
    if (before)
    {
        read_kept(before);
        unsetenv(NAME); // (it is not for the processes this one runs)
    }
    keeper.argv = argv;
    for (uint32_t i = 0; i < sizeof faults / sizeof *faults; i++)
    {
        sigaction(faults[i], &(struct sigaction){.sa_handler = on_fault, .sa_flags = SA_ONSTACK},
                  NULL);
    }
}
