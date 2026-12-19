// Modal v2 driver: scan -> parse -> declare -> link -> check -> generate.
//
//   modal-v2 [options] file.modal
#include <stdint.h>
#ifndef _XOPEN_SOURCE // _GNU_SOURCE (the makefile, on glibc) already gives it
#define _XOPEN_SOURCE 700
#endif
#include "v2/compiler/backend/backend.h"
#include "v2/compiler/cx.h"
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int usage(const char *argv0)
{
    fprintf(stderr,
            "modal v2 %s%s\n"
            "usage: %s [options] file.modal\n"
            "  check only (default): report errors, or one line saying what was verified\n"
            "  -o FILE          generate code into FILE\n"
            "  --run            generate, build with the backend's toolchain, and run\n"
            "  --size           with --run: build for size (-Os), not speed (-O1); $CC wins\n"
            "  --backend NAME   backend to generate with (default: %s); also -b NAME\n"
            "  --backends       list the registered backends\n"
            "  --target NAME    machine and system to build for (native backend): arm64-macos,\n"
            "                   arm64-linux, x86_64-macos, x86_64-linux, and bare metal\n"
            "                   arm64-none, x86_64-none (default: this machine)\n"
            "  --ast            print the syntax tree of every loaded file\n"
            "  --syms           print the symbol table with visibility\n"
            "  --sig            print the derived contract of every domain\n"
            "  --audit          print what the program depends on, what main reaches, where it\n"
            "                   can stop at run time, its recursion and its writes\n"
            "  --stats          print token, node, symbol and memory counts\n"
            "  --time           print the time spent in each phase\n"
#if MODAL_NIGHTLY
            "  --spans          print, on stderr, where the whole process's time went, in nanoseconds\n"
            "                   (only in beta and nightly versions)\n"
#endif
            "  --eager          parse every body up front and keep the whole tree\n"
            "  --repeat N       compile N times in one process; --time shows the fastest run\n"
            "  --mir            print the MIR of every function generated (machine-code backends)\n"
            "  --cache          skip checking files that did not change (in .modal-cache, or\n"
            "                   $MODAL_CACHE); with -o or --run (native), keeps each function's\n"
            "                   machine code instead\n",
            MODAL_VERSION, MODAL_NIGHTLY ? "-nightly" : "", argv0, backend_default()->name);
    return 1;
}

extern char **environ;

// Starts a program directly (no /bin/sh) and waits for it. Returns its exit status, 1 if a
// signal stopped it, -1 if it could not be started.
static int spawn_wait(char *const argv[])
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid;
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0)
    {
        return -1;
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
    {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// The toolchain command as it would be split by the shell (words separated by blanks; `$CC`
// may carry flags), then `-o OUT IN`.
static int toolchain_build(const char *toolchain, const char *out, const char *in)
{
    char words[512];
    char *argv[40];
    int n = 0;
    snprintf(words, sizeof(words), "%s", toolchain);
    for (char *w = strtok(words, " \t"); w && n < 36; w = strtok(NULL, " \t"))
    {
        argv[n++] = w;
    }
    argv[n++] = "-o";
    argv[n++] = (char *)out;
    argv[n++] = (char *)in;
    argv[n] = NULL;
    Span was = span_enter(SPAN_CC);
    int status = spawn_wait(argv);
    span_leave(was);
    return status;
}

static char *file_read(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *p = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n)
    {
        free(p);
        p = NULL;
    }
    fclose(f);
    *len = p ? (size_t)n : 0;
    return p;
}

static int file_write(const char *path, const char *p, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f)
    {
        return 0;
    }
    int ok = fwrite(p, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

// --run with a backend that writes source for a toolchain: build the generated file and run
// the result. Built executables are kept by content ($TMPDIR/modal-run/<hash>, beside a copy of
// the source they were built from): an unchanged program is neither rebuilt nor a new file
// the system has to validate again (docs/p.md §2.2). A hit is exact: the kept source must be
// byte-identical to this one, so a hash collision only costs a rebuild.
// The C toolchain as the system has it: the first word of the command, found as a shell would
// (in $PATH when it has no '/'), by size, date and file. A cc updated in place under the same name
// builds the program again; cc's own helpers (cc1, as, ld) are not looked at.
static uint64_t toolchain_term(const char *toolchain, uint64_t h)
{
    char tool[PATH_MAX];
    size_t n = strcspn(toolchain, " \t");
    if (n == 0 || n >= sizeof(tool))
    {
        return h;
    }
    memcpy(tool, toolchain, n);
    tool[n] = 0;
    struct stat st;
    int found = strchr(tool, '/') && stat(tool, &st) == 0;
    const char *dirs = getenv("PATH");
    while (!found && dirs && *dirs)
    {
        size_t len = strcspn(dirs, ":");
        char path[2 * PATH_MAX + 2];
        snprintf(path, sizeof(path), "%.*s/%s", (int)len, len ? dirs : ".", tool);
        found = stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
        dirs += len + (dirs[len] == ':');
    }
    if (found)
    {
        uint64_t id[4] = {(uint64_t)st.st_size, (uint64_t)st.st_mtime, (uint64_t)st.st_ino, (uint64_t)st.st_dev};
        for (size_t i = 0; i < sizeof(id); i++)
        {
            h = (h ^ ((const uint8_t *)id)[i]) * 0x100000001b3ull;
        }
    }
    return h;
}

// Returns the exit status of the program, or 1 if it could not be built.
// `--run` builds with -O1 unless $CC says how: at -O0 a loop ran 5 to 6 times slower (183 against
// 32 ms in the study's loop) for 9 to 31 ms less of cc, which the run cache below pays only once
// per version of the program.
//
// `--size` builds with -Os instead (docs/size.md, finding 4): about half the code, but a loop ran
// 7 times slower with gcc (1407 against 202 ms), so speed stays the default.
static int build_and_run(const Backend *backend, const char *source, const char *tmp, int for_size)
{
    char run_cc[256];
    snprintf(run_cc, sizeof(run_cc), "%s %s", backend->toolchain, for_size ? "-Os" : "-O1");
    const char *toolchain = getenv("CC") ? getenv("CC") : run_cc;
    size_t len;
    char *text = file_read(source, &len);
    if (!text)
    {
        fprintf(stderr, "fatal: cannot read back '%s'\n", source);
        return 1;
    }
    uint64_t h = 0xcbf29ce484222325ull; // FNV-1a over the toolchain (its command and its file) and the source
    for (const char *p = toolchain; *p; p++)
    {
        h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
    }
    h = toolchain_term(toolchain, (h ^ 0) * 0x100000001b3ull);
    for (size_t i = 0; i < len; i++)
    {
        h = (h ^ (uint8_t)text[i]) * 0x100000001b3ull;
    }
    char dir[600], exe[700], kept[710], building[720];
    snprintf(dir, sizeof(dir), "%s/modal-run", tmp);
    mkdir(dir, 0700);
    snprintf(exe, sizeof(exe), "%s/%016llx", dir, (unsigned long long)h);
    snprintf(kept, sizeof(kept), "%s.c", exe);
    snprintf(building, sizeof(building), "%s.%ld", exe, (long)getpid());

    size_t kept_len;
    char *was = file_read(kept, &kept_len);
    int hit = was && kept_len == len && memcmp(was, text, len) == 0 && access(exe, X_OK) == 0;
    free(was);
    if (!hit)
    {
        // Built under a name of its own, then renamed: a concurrent run never sees half a file.
        int built = toolchain_build(toolchain, building, source);
        if (built != 0)
        {
            remove(building);
            free(text);
            fprintf(stderr, "fatal: '%s' failed; the generated file was kept at %s\n", toolchain,
                    source);
            return 1;
        }
        if (!file_write(kept, text, len) || rename(building, exe) != 0)
        {
            remove(building);
            remove(kept);
            free(text);
            fprintf(stderr, "fatal: cannot keep the built program in %s\n", dir);
            return 1;
        }
        cache_trim(dir, exe + strlen(dir) + 1, 1); // only a build adds to the folder
    }
    else
    {
        utimensat(AT_FDCWD, exe, NULL, 0); // used now: the last to go (cache_trim)
    }
    free(text);
    remove(source);

    char *argv[] = {exe, NULL};
    span_enter(SPAN_RUN);
    int status = spawn_wait(argv);
    span_leave(SPAN_DRIVER);
    if (status < 0)
    {
        fprintf(stderr, "fatal: cannot start '%s'\n", exe);
        return 1;
    }
    return status;
}

// std is Modal source (docs/std.md): $MODAL_STD, or the std folder next to this executable. It is
// only read when a program imports it.
static void find_std(const char *argv0)
{
    static char dir[PATH_MAX];
    const char *env = getenv("MODAL_STD");
    char probe[PATH_MAX + 16];
    if (env && *env)
    {
        snprintf(dir, sizeof(dir), "%s", env);
    }
    else
    {
        char exe[PATH_MAX];
        if (!realpath(argv0, exe))
        {
            return;
        }
        char *slash = strrchr(exe, '/');
        if (!slash)
        {
            return;
        }
        *slash = 0;
        snprintf(dir, sizeof(dir), "%s/std", exe);
    }
    snprintf(probe, sizeof(probe), "%s/mod.modal", dir);
    if (access(probe, R_OK) == 0)
    {
        opt.std_dir = dir;
    }
}

// Held output: what a compilation prints to stdout while it runs (a print run while compiling,
// --mir), kept in memory while the compilation may still be done again (`==` read a field the
// structs were laid out without, below), so that nothing is printed twice. Its reports are not
// held: they go to stderr when found (a second compilation happens only after none). Records of
// one stream's bytes, [stream][length][bytes] (the stream is stdout's, 1).
// (held and held_len are read by held_signal: a write is complete in them before held_len counts it)
static char *volatile held;
static volatile size_t held_len;
static size_t held_cap, held_last = SIZE_MAX; // the record the next write extends

static void held_add(char to, const char *buf, size_t n)
{
    size_t need = held_len + 1 + sizeof(size_t) + n;
    if (need > held_cap)
    {
        held_cap = need > 2 * held_cap ? need : 2 * held_cap;
        held = realloc(held, held_cap);
        if (!held)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(1);
        }
    }
    size_t len;
    if (held_last == SIZE_MAX || held[held_last] != to)
    {
        held_last = held_len;
        held[held_len] = to;
        len = 0;
        memcpy(held + held_len + 1, &len, sizeof(len));
        held_len += 1 + sizeof(size_t);
    }
    memcpy(held + held_len, buf, n);
    memcpy(&len, held + held_last + 1, sizeof(len));
    len += n;
    memcpy(held + held_last + 1, &len, sizeof(len));
    held_len += n;
}

// The compiler stopped by a signal (a fault, an assert) while its output is held: what it printed
// is written as it would have been without holding (stderr is unbuffered), with write(2) only, and
// the signal is raised again with its default action, so the exit status is the signal's. The
// handler runs on its own stack, so a stack overflow writes it too.
static const int held_signals[] = {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL, SIGINT, SIGTERM, SIGHUP};
#define HELD_SIGNALS (sizeof(held_signals) / sizeof(held_signals[0]))
static struct sigaction held_old[HELD_SIGNALS];
static stack_t held_old_stack;
static char held_stack[64 * 1024];

static volatile sig_atomic_t held_written; // (a later, different signal does not write it again)

static void held_signal(int sig)
{
    int first = !held_written;
    held_written = 1;
    const char *h = first ? held : NULL;
    size_t end = held_len;
    for (size_t i = 0; h && i + 1 + sizeof(size_t) <= end;)
    {
        size_t len = 0, at = i + 1 + sizeof(size_t);
        for (size_t k = 0; k < sizeof(size_t); k++) // (no memcpy: only what is safe in a handler)
        {
            ((char *)&len)[k] = h[i + 1 + k];
        }
        if (len > end - at)
        {
            len = end - at;
        }
        for (size_t off = 0; off < len;)
        {
            ssize_t w = write(h[i] == 1 ? 1 : 2, h + at + off, len - off);
            if (w <= 0)
            {
                break;
            }
            off += (size_t)w;
        }
        i = at + len;
    }
    const char *j = first ? ct_journal : NULL; // (a compile-time evaluation under way: what it printed so far)
    for (size_t off = 0, end_j = ct_journal_len; j && off < end_j;)
    {
        ssize_t w = write(1, j + off, end_j - off);
        if (w <= 0)
        {
            break;
        }
        off += (size_t)w;
    }
    raise(sig); // (SA_RESETHAND: the default action, when the handler returns and unblocks it)
}

static void held_signals_set(int on)
{
    if (on)
    {
        stack_t st = {.ss_sp = held_stack, .ss_size = sizeof(held_stack)};
        sigaltstack(&st, &held_old_stack);
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = held_signal;
        // No SA_NODEFER, and every held signal blocked while it runs: a second signal (`timeout`
        // sends SIGTERM to the process and to its group) waits instead of ending the writes.
        sa.sa_flags = SA_ONSTACK | SA_RESETHAND;
        sigemptyset(&sa.sa_mask);
        for (size_t i = 0; i < HELD_SIGNALS; i++)
        {
            sigaddset(&sa.sa_mask, held_signals[i]);
        }
        for (size_t i = 0; i < HELD_SIGNALS; i++)
        {
            sigaction(held_signals[i], &sa, &held_old[i]);
        }
        return;
    }
    for (size_t i = 0; i < HELD_SIGNALS; i++)
    {
        sigaction(held_signals[i], &held_old[i], NULL);
    }
    sigaltstack(&held_old_stack, NULL);
}

#if defined(__APPLE__)
static int held_write_out(void *c, const char *buf, int n)
{
    (void)c;
    held_add(1, buf, (size_t)n);
    return n;
}
static FILE *held_stream(void)
{
    return funopen(NULL, NULL, held_write_out, NULL, NULL);
}
#else
static ssize_t held_write_out(void *c, const char *buf, size_t n)
{
    (void)c;
    held_add(1, buf, n);
    return (ssize_t)n;
}
static FILE *held_stream(void)
{
    cookie_io_functions_t io = {.write = held_write_out};
    return fopencookie(NULL, "w", io);
}
#endif

static void release_output(int write);
static void release_at_exit(void) // a fatal error ends the compilation: what it reported is kept
{
    release_output(1);
}

static void hold_output(void)
{
    atexit(release_at_exit);
    compile_out = held_stream();
    compile_err = NULL; // errors are not held: they reach stderr when they are found
    if (!compile_out)
    {
        fprintf(stderr, "fatal: cannot hold the compiler's output\n");
        exit(1);
    }
    setvbuf(compile_out, NULL, _IONBF, 0); // each write a record now
    held_signals_set(1);
}

// write: what was held goes to stdout and stderr, in its order; otherwise it is dropped.
static void release_output(int write)
{
    if (!compile_out)
    {
        return;
    }
    held_signals_set(0);
    fclose(compile_out);
    compile_out = NULL;
    for (size_t i = 0; write && i < held_len;)
    {
        size_t len;
        memcpy(&len, held + i + 1, sizeof(len));
        fwrite(held + i + 1 + sizeof(len), 1, len, held[i] == 1 ? stdout : stderr);
        i += 1 + sizeof(len) + len;
    }
    free(held);
    held = NULL;
    held_len = held_cap = 0;
    held_last = SIZE_MAX;
}

static int compiler_main(int argc, char **argv)
{
    uint64_t entered = clock_ns(); // (--spans: the first thing done)
    const char *entry = NULL;
    uint8_t show_ast = 0, show_syms = 0, show_stats = 0, show_sig = 0;
    uint8_t run = 0, show_time = 0, eager = 0, repeat = 1, use_cache = 0, for_size = 0;
    char gen_path[512] = "", exe_path[512] = "";
    FILE *gen = NULL;
    const char *out_path = NULL;
    const Backend *backend = backend_default();
    int backend_given = 0;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--ast") == 0)
        {
            show_ast = 1;
        }
        else if (strcmp(argv[i], "--syms") == 0)
        {
            show_syms = 1;
        }
        else if (strcmp(argv[i], "--backends") == 0)
        {
            backend_list(stdout);
            return 0;
        }
        else if ((strcmp(argv[i], "--backend") == 0 || strcmp(argv[i], "-b") == 0) && i + 1 < argc)
        {
            backend = backend_find(argv[++i]);
            backend_given = 1;
            if (!backend)
            {
                fprintf(stderr, "%s: unknown backend '%s'. Registered backends:\n", argv[0],
                        argv[i]);
                backend_list(stderr);
                return 2;
            }
        }
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc)
        {
            const MachineTarget *t = target_find(argv[++i]);
            if (!t)
            {
                fprintf(stderr, "%s: unknown target '%s'. Known targets:", argv[0], argv[i]);
                for (int k = 0; targets[k]; k++)
                {
                    fprintf(stderr, " %s", targets[k]->name);
                }
                fprintf(stderr, "\n");
                return 2;
            }
            target_set(t);
            opt.target_given = 1;
        }
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
        {
            out_path = argv[++i];
        }
        else if (strcmp(argv[i], "--eager") == 0)
        {
            eager = 1;
        }
        else if (strcmp(argv[i], "--time") == 0)
        {
            show_time = 1;
        }
        else if (MODAL_NIGHTLY && strcmp(argv[i], "--spans") == 0)
        {
            opt.spans = 1;
            span_start(entered);
        }
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
        {
            repeat = atoi(argv[++i]);
            if (repeat < 1)
            {
                return usage(argv[0]);
            }
        }
        else if (strcmp(argv[i], "--mir") == 0)
        {
            opt.show_mir = 1;
        }
        else if (strcmp(argv[i], "--cache") == 0)
        {
            use_cache = 1;
        }
        else if (strcmp(argv[i], "--run") == 0)
        {
            run = 1;
        }
        else if (strcmp(argv[i], "--size") == 0)
        {
            for_size = 1;
        }
        else if (strcmp(argv[i], "--sig") == 0)
        {
            show_sig = 1;
            opt.kinds = 1;
        }
        else if (strcmp(argv[i], "--warn") == 0)
        {
            opt.warn = 1;
        }
        else if (strcmp(argv[i], "--audit") == 0)
        {
            opt.audit = 1;
        }
        else if (strcmp(argv[i], "--stats") == 0)
        {
            show_stats = 1;
            opt.stats = 1;
        }
        else if (argv[i][0] == '-' || entry)
        {
            return usage(argv[0]);
        }
        else
        {
            entry = argv[i];
        }
    }
    if (!entry)
    {
        fprintf(stderr, "%s: fatal: no input files\n", argv[0]);
        return usage(argv[0]);
    }
    find_std(argv[0]); // only a compilation needs it: not --help, --backends or a usage error
    cache_compiler(argv[0]);
    // A target is built by the native backend for its CPU; a native backend without a target
    // builds for this system.
    if (opt.target_given)
    {
        const char *cpu = opt.target->cpu == TCPU_X86_64 ? "x86_64" : "arm64";
        if (!backend_given || strcmp(backend->name, "native") == 0)
        {
            backend = backend_find(cpu);
        }
        else if (strcmp(backend->name, cpu) != 0)
        {
            fprintf(stderr, "%s: fatal: target '%s' is built by the native backend, not '%s'\n",
                    argv[0], opt.target->name, backend->name);
            return 2;
        }
    }
    else if (backend->executable)
    {
        target_set(strcmp(backend->name, "x86_64") == 0  ? target_host_for(TCPU_X86_64)
                   : strcmp(backend->name, "arm64") == 0 ? target_host_for(TCPU_ARM64)
                                                         : target_get());
    }
    if (run && target_get()->os != target_host()->os)
    {
        fprintf(stderr, "%s: fatal: a %s executable cannot run on this machine; write it with -o\n",
                argv[0], target_get()->name);
        return 2;
    }

    // The whole program (START-03): a build like the last one, whose executable is still as that
    // build wrote it, has nothing to do (cache.c). Only a build that prints nothing but its last
    // line: no listing, no timing, and not one that verifies the cache.
    int whole = use_cache && out_path && !run && backend->fragment_take && !opt.show_mir && !opt.audit &&
                !show_ast && !show_syms && !show_sig && !show_stats && !show_time && repeat == 1 &&
                !getenv("MODAL_CACHE_VERIFY");
    if (whole && cache_program_reuse(argc, argv, entry))
    {
        printf("ok: %s -> %s (backend %s)\n", entry, out_path, backend->name);
        if (MODAL_NIGHTLY && opt.spans)
        {
            span_print();
        }
        return 0;
    }

    // Diagnostics are buffered: unbuffered stderr makes every fprintf/fputc of a report its
    // own write(2), which cost more than parsing the file. Flushed before anything else is
    // printed, before a child process runs, and by exit().
    static char diag_buffer[1 << 16];
    setvbuf(stderr, diag_buffer, _IOFBF, sizeof(diag_buffer));

    context_init();
    symbol_new(&cx.units[0], SYM_NONE, 0, 0, 0, 0); // slot 0 = "no symbol"
    types_init();

    // Printing the tree needs all of it, so --ast implies --eager.
    opt.eager = (uint8_t)(eager || show_ast);
    opt.timing = (uint8_t)show_time;

    // Code generation is streamed while the program is checked, so the output is opened
    // before the first file is read. `--run` with a backend that can run the program in this
    // process writes no file at all.
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    int in_memory = run && !out_path && backend->can_run && backend->can_run();
    // A binary that leaves this machine carries no source: its guards say `trap N` (std.md §11).
    opt.trap_codes = (uint8_t)(out_path && backend->function_mir);
    if (opt.audit && !out_path && !run) // the code is made in memory, to be read, and not run
    {
        const Backend *native = backend_find("native");
        if (native && native->can_run && native->can_run())
        {
            codegen_start(native, NULL, NULL);
            in_memory = 2;
        }
    }
    if (in_memory == 1)
    {
        codegen_start(backend, NULL, NULL);
    }
    else if (out_path || run)
    {
        if (run && !out_path)
        {
            if (!backend->toolchain && !backend->executable)
            {
                fprintf(stderr, "fatal: backend '%s' has no toolchain to build with\n",
                        backend->name);
                return 1;
            }
            snprintf(exe_path, sizeof(exe_path), "%s/modal-run-%ld", tmp, (long)getpid());
            snprintf(gen_path, sizeof(gen_path), "%s%s", exe_path,
                     backend->executable ? "" : backend->extension);
        }
        else if (backend->object)
        {
            // An object file is an intermediate: it goes next to the executable and is linked
            // into it at the end.
            snprintf(gen_path, sizeof(gen_path), "%s%s", out_path, backend->extension);
        }
        else
        {
            snprintf(gen_path, sizeof(gen_path), "%s", out_path);
        }
        gen = fopen(gen_path, "wb");
        if (!gen)
        {
            fprintf(stderr, "fatal: cannot write '%s'\n", gen_path);
            return 1;
        }
        codegen_start(backend, gen, gen_path);
    }

    // --repeat: earlier runs only measure. Each starts from a clean context but keeps the
    // regions' address space, so it shows the compiler's steady-state speed, not page faults.
    if (repeat > 1 && (out_path || run))
    {
        fprintf(stderr, "%s: --repeat only measures checking; it cannot be used with -o or --run\n",
                argv[0]);
        return 1;
    }
    uint64_t best[PHASE__COUNT] = {0}, best_total = UINT64_MAX;
    for (int r = 1; r < repeat; r++)
    {
        if (unit_load(entry))
        {
            modules_link();
        }
        uint64_t total = 0;
        for (int i = 0; i < PHASE__COUNT; i++)
        {
            total += cx.phase_ns[i];
        }
        if (total < best_total)
        {
            best_total = total;
            memcpy(best, cx.phase_ns, sizeof(best));
        }
        context_reset();
        symbol_new(&cx.units[0], SYM_NONE, 0, 0, 0, 0);
        types_init();
        codegen_restart(); // (--audit makes the code in memory: made again by the next run)
    }

    // Generating code needs every body checked in this run: the cache skips checking only when
    // nothing is generated. When code is, it keeps each function's machine code instead (F2), on
    // a backend that can give it back (the native one); --mir and --audit read every function's
    // lowering, so they get it made.
    opt.cache = (uint8_t)(use_cache && !out_path && !run);
    opt.code_cache = (uint8_t)(use_cache && (out_path || run) && backend->fragment_take &&
                               !opt.show_mir && !opt.audit);
    // (--warn, --sig and the listings show what checking every body finds; MODAL_CACHE_VERIFY makes it all)
    opt.put_back = (uint8_t)(opt.code_cache && !opt.warn && !opt.kinds && !show_ast && !show_syms && !show_sig &&
                             !product_verifying());
    cache_open(entry);

    hold_output();
    if (!unit_load(entry))
    {
        release_output(1);
        fprintf(stderr, "%s: fatal: cannot read '%s'\n", argv[0], entry);
        if (gen)
        {
            fclose(gen);
            remove(gen_path);
        }
        return 1;
    }
    modules_link();
    while ((layout_recompile() && !cx.errors) || diag_redo)
    {
        // `==` read a field the structs were laid out without (nothing else reads it: layout.c).
        // What this compilation printed (held) and generated is dropped, and the program is
        // compiled again with the field kept from the start: what `==` reads is known only once
        // the bodies are checked, and code is generated while they are. Or an error came after a
        // body was put back (diag_redo): it was not printed, and every body is checked this time.
        release_output(0);
        if (gen)
        {
            rewind(gen);
            if (ftruncate(fileno(gen), 0) != 0)
            {
                fprintf(stderr, "fatal: cannot write '%s'\n", gen_path);
                return 1;
            }
        }
        context_reset(); // (the command line's options are kept: `opt`)
        cache_restart(); // (what the cache noted named the symbols just emptied)
        symbol_new(&cx.units[0], SYM_NONE, 0, 0, 0, 0);
        types_init();
        codegen_restart();
        // (a second time, whatever it is for: every body)
        opt.put_back &= (uint8_t)(!diag_redo || (diag_redo == DIAG_REDO_LITERALS && !opt.read_literals));
        opt.read_literals |= (uint8_t)(diag_redo == DIAG_REDO_LITERALS);
        diag_redo = 0;
        diag_quiet_warnings = 1; // the first compilation printed them
        if (unit_load(entry))
        {
            modules_link();
        }
        diag_quiet_warnings = 0;
    }
    opt.put_back = 0; // (an error from here on is printed: nothing is compiled again)
    int printed = held_len != 0; // (START-03: a build that printed leaves no manifest)
    release_output(1); // the last compilation: what it printed is written

    if (in_memory)
    {
        codegen_finish();
    }
    else if (gen)
    {
        codegen_finish();
        uint64_t t = clock_ns();
        fclose(gen);
        phase_end(PHASE_EMIT, t);
        if (cx.errors)
        {
            remove(gen_path); // never leave a half-translated file behind
        }
        else if (opt.trap_codes)
        {
            char map[PATH_MAX + 8];
            snprintf(map, sizeof(map), "%s.traps", out_path);
            if (trap_codes_write(map) < 0)
            {
                fprintf(stderr, "%s: cannot write '%s'\n", argv[0], map);
                printed = 1;
            }
        }
    }
    fflush(stderr); // the reports come before any listing or summary on stdout

    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        Unit *u = &cx.units[i];
        if (show_ast)
        {
            printf("== ast: %s\n", u->path);
            ast.print(u);
            putchar('\n');
        }
        if (show_syms)
        {
            printf("== symbols: %s\n", u->path);
            symbols_print(u);
            putchar('\n');
        }
    }

    if (show_sig)
    {
        contract_print();
    }
    if (opt.audit && !cx.errors)
    {
        audit_print();
    }

    if (show_stats)
    {
        size_t source = 0, tokens = 0, nodes = 0;
        for (uint32_t i = 0; i < cx.nunits; i++)
        {
            source += cx.units[i].len;
            tokens += cx.units[i].tokens.size;
            nodes += cx.units[i].nodes.size - 1;
        }
        printf("files %u  source %zu B  tokens %zu  nodes kept %zu  symbols %zu\n", cx.nunits,
               source, tokens, nodes, cx.syms.size - 1);
        if (opt.cache)
        {
            uint32_t cached = 0;
            for (uint32_t i = 0; i < cx.nunits; i++)
            {
                cached += cx.units[i].cached;
            }
            printf("cache: %u of %u files skipped (unchanged, and so is what they reach)\n", cached, cx.nunits);
        }
        if (opt.code_cache)
        {
            uint32_t reused, made, refused;
            codegen_product_counts(&reused, &made, &refused);
            printf("code cache: %u functions reused, %u generated and kept, %u generated (not kept)\n",
                   reused, made, refused);
            codegen_body_counts(&made, &reused);
            printf("check: %u function bodies checked, %u put back without being read\n", made, reused);
            codegen_value_counts(&reused, &made, &refused);
            printf("value cache: %u module values reused, %u computed and kept, %u computed (not kept)\n",
                   reused, made, refused);
        }
        printf("memory: %.1f KB in use, %.1f KB taken from the system at peak\n",
               (double)regions_used() / 1024.0, (double)regions_touched() / 1024.0);
        regions_print(stdout);
    }

    int status = cx.errors > 0;
    if (codegen_products_differ())
    {
        fprintf(stderr, "cache verify: %u kept functions differ from fresh ones\n", codegen_products_differ());
        status = status ? status : 3;
    }

    if (!status && in_memory == 1)
    {
        fflush(stdout);
        fflush(stderr);
        status = codegen_run(); // the program's output and status
        if (status < 0)
        {
            fprintf(stderr, "fatal: the program could not be loaded into memory to run; write it "
                            "with -o and start it\n");
            status = 1;
        }
    }
    else if (!status && run && !out_path)
    {
        if (backend->executable)
        {
            // The backend wrote the program itself: it only has to be started.
            chmod(gen_path, 0755);
            char *argv[] = {gen_path, NULL};
            span_enter(SPAN_RUN);
            status = spawn_wait(argv);
            span_leave(SPAN_DRIVER);
            remove(gen_path);
            if (status < 0)
            {
                fprintf(stderr, "fatal: cannot start '%s'\n", gen_path);
                status = 1;
            }
        }
        else
        {
            span_enter(SPAN_CACHE);
            status = build_and_run(backend, gen_path, tmp, for_size); // the program's output and status
        }
    }
    else if (!status && out_path && backend->object)
    {
        const char *toolchain = getenv("CC") ? getenv("CC") : backend->toolchain;
        status = toolchain_build(toolchain, out_path, gen_path) != 0;
        remove(gen_path);
        if (status)
        {
            fprintf(stderr, "fatal: '%s' could not link %s\n", toolchain, out_path);
        }
        else
        {
            printf("ok: %s -> %s (backend %s)\n", entry, out_path, backend->name);
        }
    }
    else if (!status && out_path)
    {
        size_t n = strlen(out_path);
        if (backend->executable && !(n > 2 && strcmp(out_path + n - 2, ".o") == 0))
        {
            chmod(out_path, 0755);
        }
        printf("ok: %s -> %s (backend %s)\n", entry, out_path, backend->name);
    }
    else if (!status)
    {
        // Say what was verified: silence looks the same as not having run at all. What the text has,
        // not what checking it made: a file the cache skipped makes no specialization, and no struct
        // of a type function, and the line is the same.
        uint32_t files = 0;
        size_t declared = cx.syms.size - 1 - cx.syms_made;
        for (uint32_t i = 0; i < cx.nunits; i++)
        {
            files += !cx.units[i].generated;
        }
        for (SymId s = 1; s < cx.syms.size && files < cx.nunits; s++)
        {
            declared -= cx.units[SYM(s)->unit].generated;
        }
        printf("ok: %s: %u file%s, %zu declarations, %u invocations and %u names resolved\n", entry,
               files, files == 1 ? "" : "s", declared, cx.calls_resolved, cx.names_resolved);
    }

    if (show_time && repeat > 1)
    {
        uint64_t total = 0;
        for (int i = 0; i < PHASE__COUNT; i++)
        {
            total += cx.phase_ns[i];
        }
        if (best_total < total)
        {
            memcpy(cx.phase_ns, best, sizeof(best));
        }
        printf("fastest of %d runs:\n", repeat);
    }
    if (show_time)
    {
        static const char *const names[PHASE__COUNT] = {"scan", "parse", "declare",
                                                        "link", "check", "emit"};
        uint64_t total = 0;
        size_t source = 0;
        for (uint32_t i = 0; i < cx.nunits; i++)
        {
            source += cx.units[i].len;
        }
        for (int i = 0; i < PHASE__COUNT; i++)
        {
            total += cx.phase_ns[i];
        }
        for (int i = 0; i < PHASE__COUNT; i++)
        {
            printf("%-8s %8.3f ms  %5.1f%%\n", names[i], (double)cx.phase_ns[i] / 1e6,
                   total ? 100.0 * (double)cx.phase_ns[i] / (double)total : 0.0);
        }
        printf("%-8s %8.3f ms  %.1f MB/s of source\n", "total", (double)total / 1e6,
               total ? (double)source / 1e6 / ((double)total / 1e9) : 0.0);
    }

    if (cx.errors > 0)
    {
        if (cx.errors > MAX_REPORTED)
        {
            fprintf(stderr, "\n%d errors (the first %d are shown)\n", cx.errors, MAX_REPORTED);
        }
        else
        {
            fprintf(stderr, "\n%d error%s\n", cx.errors, cx.errors == 1 ? "" : "s");
        }
    }
    if (whole && !status && !cx.errors && !cx.warnings && !printed)
    {
        char map[PATH_MAX + 8];
        snprintf(map, sizeof(map), "%s.traps", out_path);
        cache_program_made(out_path, map);
    }
    else if (whole)
    {
        cache_program_none();
    }
    cache_save();
    if (MODAL_NIGHTLY && opt.spans)
    {
        span_print();
    }
    // The regions are not unmapped one by one (arena_drop): the exit takes the whole address
    // space down at once, and the munmaps alone cost ~0.04 ms, a tenth of a small compile.
    return status;
}

// On Linux the compiler runs on a stack of its own, COMPILER_STACK bytes (or the system's limit
// for the main thread, if larger): checking, the lowering and the backends recurse once per level
// of a tree, and the parser's limits (PARSE_MAX_CHAIN, PARSE_MAX_DEPTH, PARSE_MAX_ELSE_IF) were set
// for the 8 MB a main thread gets. The stack is reserved, not taken: only the pages a compilation
// reaches become memory, in small pages (a huge page is 2 MB made zero for a few KB). Its lowest
// page is a guard: running past it is a SIGSEGV, which the held-output handler reports on its
// own stack. The switch is a few instructions on the main thread (call_on_stack): a second thread
// cost ~100 us of a ~300 us process (it becomes multithreaded), and ASan warns at every
// swapcontext. On another system or CPU, the main thread's stack, as before.
#define COMPILER_STACK ((size_t)128 << 20)

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define COMPILER_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(COMPILER_ASAN)
#define COMPILER_ASAN 1
#endif
#ifdef COMPILER_ASAN
#include <sanitizer/common_interface_defs.h>
#endif

static struct
{
    int argc;
    char **argv;
    int status;
#ifdef COMPILER_ASAN
    const void *main_bottom; // ASan: the main thread's stack, to go back to
    size_t main_size;
#endif
} compiler;

static void compiler_entry(void)
{
#ifdef COMPILER_ASAN
    __sanitizer_finish_switch_fiber(NULL, &compiler.main_bottom, &compiler.main_size);
#endif
    compiler.status = compiler_main(compiler.argc, compiler.argv);
#ifdef COMPILER_ASAN
    __sanitizer_start_switch_fiber(NULL, compiler.main_bottom, compiler.main_size); // (this stack ends)
#endif
}

// fn on the stack whose top is top (16-byte aligned), then back on this one. Every register a
// call may change is named, and the old stack pointer is kept in a register a call keeps.
__attribute__((noinline)) static void call_on_stack(void *top, void (*fn)(void))
{
#if defined(__x86_64__)
    __asm__ volatile("mov %%rsp, %%rbx\n\t"
                     "mov %0, %%rsp\n\t"
                     "call *%1\n\t"
                     "mov %%rbx, %%rsp"
                     :
                     : "r"(top), "r"(fn)
                     : "rbx", "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1",
                       "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11",
                       "xmm12", "xmm13", "xmm14", "xmm15", "memory", "cc");
#else
    __asm__ volatile("mov x19, sp\n\t"
                     "mov sp, %0\n\t"
                     "blr %1\n\t"
                     "mov sp, x19"
                     :
                     : "r"(top), "r"(fn)
                     : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                       "x13", "x14", "x15", "x16", "x17", "x19", "x30", "v0", "v1", "v2", "v3", "v4", "v5",
                       "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
                       "v26", "v27", "v28", "v29", "v30", "v31", "memory", "cc");
#endif
}

int main(int argc, char **argv)
{
    size_t size = COMPILER_STACK;
    struct rlimit rl;
    if (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur > size)
    {
        size = (size_t)rl.rlim_cur;
    }
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size = (size + page - 1) & ~(page - 1);
    void *stack = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (stack == MAP_FAILED)
    {
        return compiler_main(argc, argv); // (the main thread's stack, as before)
    }
#ifdef MADV_NOHUGEPAGE
    madvise(stack, size, MADV_NOHUGEPAGE);
#endif
    mprotect(stack, page, PROT_NONE); // the guard
    compiler.argc = argc;
    compiler.argv = argv;
#ifdef COMPILER_ASAN
    void *fake = NULL;
    __sanitizer_start_switch_fiber(&fake, (char *)stack + page, size - page);
#endif
    call_on_stack((char *)stack + size, compiler_entry);
#ifdef COMPILER_ASAN
    __sanitizer_finish_switch_fiber(fake, NULL, NULL);
#endif
    return compiler.status;
}
#else
int main(int argc, char **argv)
{
    return compiler_main(argc, argv);
}
#endif
