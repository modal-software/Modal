// cpu.c: what the processor did while a command ran, from its own counters (Linux, no root: only
// the command's own code is counted, not the kernel's).
//   cpu [-n RUNS] CMD...          the counters, per run: the median of RUNS (5)
//   cpu -e EVENT [-t TOP] CMD...  where in the code EVENT happens: cycles, misses, branches, tlb,
//   faults
// The functions' names come from `nm` on CMD, which must be linked at a fixed address (-static, no
// PIE).
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/perf_event.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CACHE(c, op, r)                                                                            \
    (PERF_COUNT_HW_CACHE_##c | PERF_COUNT_HW_CACHE_OP_##op << 8 |                                  \
     PERF_COUNT_HW_CACHE_RESULT_##r << 16)
static const struct
{
    const char *name;
    uint32_t type;
    uint64_t config, period;
} events[] = {
    {"cycles", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES, 200003},
    {"instructions", PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS, 200003},
    {"branches", PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES, 2003},
    {"misses", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES, 2003},
    {"tlb", PERF_TYPE_HW_CACHE, CACHE(DTLB, READ, MISS), 1009},
    {"faults", PERF_TYPE_SOFTWARE, PERF_COUNT_SW_PAGE_FAULTS, 11},
};
#define NEV (sizeof(events) / sizeof(*events))

static int event_open(struct perf_event_attr *a, pid_t pid, int cpu)
{
    return (int)syscall(SYS_perf_event_open, a, pid, cpu, -1, PERF_FLAG_FD_CLOEXEC);
}

static struct perf_event_attr attr_of(size_t e)
{
    struct perf_event_attr a = {
        .size = sizeof(a), .type = events[e].type, .config = events[e].config};
    a.disabled = 1;
    a.enable_on_exec = 1;
    a.inherit = 1;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    return a;
}

// The command waits on a pipe until its counters are open.
static pid_t start(char **cmd, int *go)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC))
    {
        exit(70);
    }
    pid_t pid = fork();
    if (!pid)
    {
        char c;
        int null = open("/dev/null", O_WRONLY);
        dup2(null, 1);
        if (read(p[0], &c, 1) == 1)
        {
            execvp(cmd[0], cmd);
        }
        _exit(127);
    }
    close(p[0]);
    *go = p[1];
    return pid;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static int count(char **cmd, int runs)
{
    double v[NEV + 1][64];
    runs = runs > 64 ? 64 : runs;
    for (int r = 0; r < runs; r++)
    {
        int go, fd[NEV];
        pid_t pid = start(cmd, &go);
        for (size_t e = 0; e < NEV; e++)
        {
            struct perf_event_attr a = attr_of(e);
            a.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
            a.exclude_kernel = events[e].type != PERF_TYPE_SOFTWARE;
            fd[e] = event_open(&a, pid, -1);
            if (fd[e] < 0) // (a kernel that does not let a fault be counted there)
            {
                a.exclude_kernel = 1;
                fd[e] = event_open(&a, pid, -1);
            }
        }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (write(go, "x", 1) != 1)
        {
            return 70;
        }
        close(go);
        int st;
        waitpid(pid, &st, 0);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        v[NEV][r] = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
        for (size_t e = 0; e < NEV; e++)
        {
            uint64_t x[3] = {0, 0, 0};
            if (fd[e] >= 0 && read(fd[e], x, sizeof(x)) == sizeof(x) && x[2])
            {
                v[e][r] =
                    (double)x[0] * (double)x[1] / (double)x[2]; // (scaled when events took turns)
            }
            else
            {
                v[e][r] = -1;
            }
            close(fd[e]);
        }
    }
    for (size_t e = 0; e <= NEV; e++)
    {
        qsort(v[e], (size_t)runs, sizeof(double), by_value);
    }
    printf("ms %.1f", v[NEV][runs / 2]);
    for (size_t e = 0; e < NEV; e++)
    {
        printf("  %s %.2fM", events[e].name, v[e][runs / 2] / 1e6);
    }
    printf("  ipc %.2f\n", v[1][runs / 2] / v[0][runs / 2]);
    return 0;
}

typedef struct
{
    uint64_t at, n;
    char name[80];
} Fn;
static Fn *fns;
static size_t nfns;

static int by_at(const void *a, const void *b)
{
    const Fn *x = a, *y = b;
    return (x->at > y->at) - (x->at < y->at);
}

static int by_n(const void *a, const void *b)
{
    const Fn *x = a, *y = b;
    return (x->n < y->n) - (x->n > y->n);
}

static void names_of(const char *exe)
{
    char cmd[4200], line[4096];
    snprintf(cmd, sizeof(cmd), "nm '%s' | grep -i ' t '", exe);
    FILE *f = popen(cmd, "r");
    size_t cap = 0;
    while (f && fgets(line, sizeof(line), f))
    {
        if (nfns == cap)
        {
            fns = realloc(fns, (cap = cap ? cap * 2 : 1024) * sizeof(Fn));
        }
        Fn *n = &fns[nfns];
        memset(n, 0, sizeof(*n));
        char kind;
        nfns += sscanf(line, "%lx %c %79s", &n->at, &kind, n->name) == 3;
    }
    if (f)
    {
        pclose(f);
    }
    qsort(fns, nfns, sizeof(Fn), by_at);
}

static uint64_t total, outside;

static void sample(uint64_t ip)
{
    total++;
    size_t lo = 0, hi = nfns;
    while (hi - lo > 1)
    {
        size_t mid = (lo + hi) / 2;
        fns[mid].at <= ip ? (lo = mid) : (hi = mid);
    }
    if (!nfns || ip < fns[0].at || ip > fns[nfns - 1].at + (1 << 20))
    {
        outside++;
        return;
    }
    fns[lo].n++;
}

#define PAGES 256
static void drain(struct perf_event_mmap_page *m)
{
    uint64_t head = __atomic_load_n(&m->data_head, __ATOMIC_ACQUIRE), size = PAGES * 4096u;
    const char *d = (const char *)m + 4096;
    while (m->data_tail < head)
    {
        struct perf_event_header h;
        for (size_t i = 0; i < sizeof(h); i++)
        {
            ((char *)&h)[i] = d[(m->data_tail + i) % size];
        }
        if (h.type == PERF_RECORD_SAMPLE)
        {
            uint64_t ip;
            for (size_t i = 0; i < 8; i++)
            {
                ((char *)&ip)[i] = d[(m->data_tail + sizeof(h) + i) % size];
            }
            sample(ip);
        }
        __atomic_store_n(&m->data_tail, m->data_tail + h.size, __ATOMIC_RELEASE);
    }
}

static int where(char **cmd, const char *event, int top)
{
    size_t e = 0;
    while (e < NEV && strcmp(events[e].name, event))
    {
        e++;
    }
    if (e == NEV)
    {
        fprintf(stderr, "cpu: no event %s\n", event);
        return 64;
    }
    names_of(cmd[0]);
    int go, ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
    pid_t pid = start(cmd, &go);
    struct perf_event_mmap_page *map[256];
    struct pollfd fd[256];
    for (int c = 0; c < ncpu; c++)
    {
        struct perf_event_attr a = attr_of(e);
        a.sample_period = events[e].period;
        a.sample_type = PERF_SAMPLE_IP;
        a.wakeup_events = 1024;
        fd[c] = (struct pollfd){event_open(&a, pid, c), POLLIN, 0};
        map[c] = fd[c].fd < 0 ? MAP_FAILED
                              : mmap(NULL, (PAGES + 1) * 4096u, PROT_READ | PROT_WRITE, MAP_SHARED,
                                     fd[c].fd, 0);
        if (map[c] == MAP_FAILED)
        {
            perror("cpu: the counter cannot be read");
            return 70;
        }
    }
    if (write(go, "x", 1) != 1)
    {
        return 70;
    }
    close(go);
    int st;
    for (int over = 0; !over;)
    {
        over = waitpid(pid, &st, WNOHANG) == pid;
        poll(fd, (nfds_t)ncpu, over ? 0 : 2);
        for (int c = 0; c < ncpu; c++)
        {
            drain(map[c]);
        }
    }
    qsort(fns, nfns, sizeof(Fn), by_n);
    printf("%s: %lu samples, %.1f%% outside the program\n", event, total,
           100.0 * (double)outside / (double)(total ? total : 1));
    for (int i = 0; i < top && (size_t)i < nfns && fns[i].n; i++)
    {
        printf("%6.1f%%  %s\n", 100.0 * (double)fns[i].n / (double)total, fns[i].name);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int runs = 5, top = 15, i = 1;
    const char *event = NULL;
    for (; i + 1 < argc && argv[i][0] == '-'; i += 2)
    {
        if (argv[i][1] == 'n')
        {
            runs = atoi(argv[i + 1]);
        }
        if (argv[i][1] == 't')
        {
            top = atoi(argv[i + 1]);
        }
        if (argv[i][1] == 'e')
        {
            event = argv[i + 1];
        }
    }
    if (i >= argc)
    {
        fprintf(stderr, "cpu [-n RUNS] CMD... | cpu -e EVENT [-t TOP] CMD...\n");
        return 64;
    }
    return event ? where(argv + i, event, top) : count(argv + i, runs < 1 ? 1 : runs);
}
