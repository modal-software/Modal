// wx.c: what it costs to have machine code that nobody can both write and run, by the ways there are.
//   one map, twice protected: anonymous memory, written, then mprotect to read and execute (what cut.c does)
//   two maps: a memfd seen twice, once to write and once to run
//   no protection: written and run in one map (the floor; not W^X)
// First for a whole program (n bytes, written once), then for an edit (one function of a program of n
// bytes is written again, and runs), then for the program in a process of its own: a child of a
// compiler that holds much memory, or of a small one that was made before that memory was there.
//   gcc -O2 -o wx wx.c && ./wx
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PAGE 4096ul
#define CHECK(x) do { if (!(x)) { perror(#x); exit(1); } } while (0)
typedef int (*Fn)(void);
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}
static void function(uint8_t *p, int32_t v) // mov eax, v; ret
{
    p[0] = 0xb8, memcpy(p + 1, &v, 4), p[5] = 0xc3;
}
static void write_all(uint8_t *w, size_t n, const uint8_t *from)
{
    for (size_t at = 0; at < n; at += 1 << 16) memcpy(w + at, from + at, n - at < 1 << 16 ? n - at : 1 << 16);
}
static int run_all(const uint8_t *x, size_t n) // one function in each page
{
    int s = 0;
    for (size_t at = 0; at < n; at += PAGE) s += ((Fn)(uintptr_t)(x + at))();
    return s;
}
enum { ONE, TWO, TWO_FULL, OPEN, WAYS };
static const char *const names[] = {"mprotect", "memfd, two maps", "the same, pages given at once", "write and run in one (not W^X)"};
typedef struct { uint8_t *w, *x; int fd; } Text;
static Text text(int way, size_t n)
{
    Text t = {.fd = -1};
    if (way == TWO || way == TWO_FULL)
    {
        CHECK((t.fd = memfd_create("text", MFD_CLOEXEC)) >= 0);
        CHECK(ftruncate(t.fd, (off_t)n) == 0);
        int now_ = way == TWO_FULL ? MAP_POPULATE : 0;
        CHECK((t.w = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED | now_, t.fd, 0)) != MAP_FAILED);
        CHECK((t.x = mmap(NULL, n, PROT_READ | PROT_EXEC, MAP_SHARED | now_, t.fd, 0)) != MAP_FAILED);
        return t;
    }
    int prot = PROT_READ | PROT_WRITE | (way == OPEN ? PROT_EXEC : 0);
    CHECK((t.w = mmap(NULL, n, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) != MAP_FAILED);
    madvise(t.w, n, MADV_NOHUGEPAGE);
    t.x = t.w;
    return t;
}
static void end(Text t, size_t n)
{
    munmap(t.w, n);
    if (t.x != t.w) munmap(t.x, n);
    if (t.fd >= 0) close(t.fd);
}
static double least(double a, double b) { return a < b ? a : b; }

// one that waits for a word, and then has a child of it run a function of the text
static void serve(int s, const uint8_t *x)
{
    char c;
    while (read(s, &c, 1) == 1)
    {
        pid_t p = fork();
        if (p == 0) _exit(((Fn)(uintptr_t)x)() & 255);
        int how;
        waitpid(p, &how, 0);
        c = (char)WEXITSTATUS(how);
        CHECK(write(s, &c, 1) == 1);
    }
    _exit(0);
}

int main(void)
{
    static const size_t sizes[] = {PAGE, 64 * 1024, 5200 * 1024 / PAGE * PAGE};
    size_t most = sizes[2];
    uint8_t *from = malloc(most);
    memset(from, 0xcc, most);
    for (size_t at = 0; at < most; at += PAGE) function(from + at, 1);
    printf("a whole program, us: map, write, make it run, run a function of each page, give back\n");
    for (int k = 0; k < 3; k++)
        for (int way = 0; way < WAYS; way++)
        {
            size_t n = sizes[k];
            double best = 1e9, first = 1e9;
            for (int r = 0; r < (k == 2 ? 60 : 2000); r++)
            {
                double a = now();
                Text t = text(way, n);
                write_all(t.w, n, from);
                if (way == ONE) CHECK(mprotect(t.w, n, PROT_READ | PROT_EXEC) == 0);
                double b = now();
                CHECK(run_all(t.x, n) == (int)(n / PAGE));
                double c = now();
                end(t, n);
                best = least(best, now() - a), first = least(first, c - b);
            }
            printf("  %8zu B  %-34s %9.1f   (running it: %.1f)\n", n, names[way], best, first);
        }
    printf("an edit, us: 96 bytes of a program of %zu B are written again, and run\n", most);
    for (int way = 0; way < WAYS; way++)
    {
        if (way == TWO_FULL) continue;
        Text t = text(way, most);
        write_all(t.w, most, from);
        if (way == ONE) CHECK(mprotect(t.w, most, PROT_READ | PROT_EXEC) == 0);
        run_all(t.x, most);
        for (int whole = way == ONE; whole >= 0; whole--)
        {
            double best = 1e9, sum = 0;
            for (int r = 0; r < 4000; r++)
            {
                uint8_t *w = t.w + (size_t)(r * 7919 % (int)(most / PAGE)) * PAGE, *at = whole ? t.w : w;
                size_t n = whole ? most : PAGE;
                if (whole && r > 200) break;
                double a = now();
                if (way == ONE) CHECK(mprotect(at, n, PROT_READ | PROT_WRITE) == 0);
                function(w, r);
                memset(w + 6, 0xcc, 90);
                if (way == ONE) CHECK(mprotect(at, n, PROT_READ | PROT_EXEC) == 0);
                CHECK(((Fn)(uintptr_t)(t.x + (w - t.w)))() == r);
                double d = now() - a;
                best = least(best, d), sum += d;
            }
            printf("  %-34s %9.2f   (mean %.2f)\n", way == ONE ? whole ? "mprotect of all of it" : "mprotect of its page" : names[way], best, sum / (whole ? 200 : 4000));
        }
        end(t, most);
    }
    printf("the program in a process of its own, us: from the edit written until its status is known\n");
    Text t = text(TWO, most);
    write_all(t.w, most, from);
    int s[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
    pid_t small = fork(); // (before the compiler has its memory)
    if (small == 0) { close(s[0]); munmap(t.w, most); serve(s[1], t.x); }
    close(s[1]);
    for (size_t mb = 0; mb <= 190; mb += 95)
    {
        uint8_t *memory = mb ? mmap(NULL, mb << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) : NULL;
        if (mb) { madvise(memory, mb << 20, MADV_NOHUGEPAGE); memset(memory, 1, mb << 20); }
        Text one = text(ONE, most);
        write_all(one.w, most, from);
        double a_child = 1e9, by_small = 1e9;
        for (int r = 0; r < 300; r++)
        {
            double a = now();
            function(one.w, r & 127);
            pid_t p = fork();
            if (p == 0) { CHECK(mprotect(one.w, most, PROT_READ | PROT_EXEC) == 0); _exit(((Fn)(uintptr_t)one.w)()); }
            int how;
            waitpid(p, &how, 0);
            CHECK(WEXITSTATUS(how) == (r & 127));
            a_child = least(a_child, now() - a);
            char c = 1;
            a = now();
            function(t.w, r & 127);
            CHECK(write(s[0], &c, 1) == 1 && read(s[0], &c, 1) == 1);
            CHECK(c == (r & 127));
            by_small = least(by_small, now() - a);
        }
        printf("  a compiler of %3zu MB: its own child %8.1f, a child of the small one %8.1f\n", mb, a_child, by_small);
        end(one, most);
        if (mb) munmap(memory, mb << 20);
    }
    close(s[0]);
    waitpid(small, NULL, 0);
    return 0;
}
