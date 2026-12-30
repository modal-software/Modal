// main.c (v3): the driver. Reads the file into the source region, then does what the flag says.
#include "v3/ast/ast.h"
#include "v3/base/diag.h"
#include "v3/base/ptime.h"
#include "v3/base/region.h"
#include "v3/keep.h"
#include "v3/mir/deliver.h"
#include "v3/mir/lower.h"
#include "v3/sema/audit.h"
#include "v3/sema/check.h"
#include "v3/sema/front.h"
#include "v3/sema/module.h"
#include "v3/sema/typed.h"
#include "v3/serve.h"
#include "v3/syntax/parser.h"
#include "v3/syntax/token.h"

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *read_file(const char *path, size_t *len)
{
    return source_read(path, len, NULL);
}

// std's folder, as v2 finds it: $MODAL_STD, or `std` next to the executable; it must hold a
// mod.modal. NULL: there is none, and only what the compiler itself provides is there.
static const char *std_folder(const char *argv0)
{
    static char dir[PATH_MAX + 8];
    const char *env = getenv("MODAL_STD");
    if (env && *env)
    {
        snprintf(dir, sizeof(dir), "%s", env);
    }
    else
    {
        char exe[PATH_MAX]; // (what realpath asks for: with _FORTIFY_SOURCE less stops the program)
        if (!realpath(argv0, exe))
        {
            return NULL;
        }
        char *slash = strrchr(exe, '/');
        if (!slash)
        {
            return NULL;
        }
        *slash = 0;
        snprintf(dir, sizeof(dir), "%s/std", exe);
    }
    char probe[PATH_MAX + 32];
    snprintf(probe, sizeof(probe), "%s/mod.modal", dir);
    return access(probe, R_OK) == 0 ? dir : NULL;
}

// The module's name: from the one place that makes a unit's canonical path.
static void unit_name(const char *path, Unit *u)
{
    ModuleSet ms = {0};
    char canon[PATH_MAX];
    static char kept[PATH_MAX];
    size_t n = path_normalize(&ms, path, canon, sizeof(canon));
    memcpy(kept, canon, n + 1);
    unit_name_of(n ? kept : path, &u->name, &u->name_len);
}

// --emit-c and --run: the program lowered to MIR and written as C. A construct the lowering does
// not cover yet is said on the error output, as `modal3: unsupported: <it>`, with status 78.
static void vm_write(void *ctx, const uint8_t *bytes, size_t n)
{
    (void)ctx;
    fwrite(bytes, 1, n, stdout);
}

// --vm: the program run by the interpreter that has its program (the compiler's comptime), as the
// C backend's would: its output, then its status (a stop: its message, status 1).
static int run_in_vm(const MirProgram *prog)
{
    MirVm vm;
    mir_vm_init(&vm, prog, UINT64_MAX, 100000000, (size_t)512 << 20);
    vm.out = vm_write;
    int64_t r = 0;
    int stopped = 0;
    if (prog->init != UINT32_MAX)
    {
        stopped = mir_vm_run(&vm, prog->init, NULL, 0, &r);
    }
    if (!stopped)
    {
        stopped = mir_vm_run(&vm, prog->entry, NULL, 0, &r);
    }
    fflush(stdout);
    if (stopped)
    {
        if (vm.stop == MVM_TRAP)
        {
            fputs(vm.trap_dyn ? vm.trap_text : mir_msg_text(prog, vm.trap_msg), stderr); // (the process ends)
        }
        else
        {
            fprintf(stderr, "the interpreter stopped: %d in function %u\n", (int)vm.stop, vm.at_fn);
        }
        return 1;
    }
    return (int)(r & 255);
}

// How many workers the engine runs: MODAL_JOBS, or one for each core.
static Tear *tear_start(void)
{
    static Tear *tear;
    const char *jobs = getenv("MODAL_JOBS");
    tear = tear ? tear : tear_open(jobs ? (uint32_t)strtoul(jobs, NULL, 10) : 0);
    ptime_workers(tear);
    return tear;
}

// --audit: the program lowered (and optimized), then what it depends on and where it can stop.
static int audit_run(Ck *checked, int fold)
{
    MirProgram prog;
    LowerStats ls = {0};
    const char *why = NULL;
    Tear *tear = tear_start();
    Typed *typed = typed_open(checked);
    if (!typed || lower_program(typed, fold, tear, &prog, &ls, &why))
    {
        fprintf(stderr, "modal3: unsupported: %s\n", why ? why : "a program the check did not keep");
        return 78;
    }
    audit_print(checked, &prog, ls.syms);
    return 0;
}

// What is done with a program that was checked.
typedef enum
{
    MAKE_C,     // --emit-c: its C, to the standard output
    MAKE_MIR,   // --mir: its functions as they go to the machine code
    RUN_NATIVE, // --run: machine code in memory (cut.c), or the C compiler where that is not covered
    RUN_C,      // --run --backend c: by the C compiler, for a program that runs for long
    RUN_VM,     // --vm: by the interpreter
} Make;

static int emit_and_run(Ck *checked, Make how, int fold, int stats)
{
    MirProgram prog;
    LowerStats ls = {0};
    const char *why = NULL;
    Tear *tear = tear_start();
    Typed *typed = typed_open(checked);
    if (!typed || lower_program(typed, fold, tear, &prog, &ls, &why))
    {
        fprintf(stderr, "modal3: unsupported: %s\n",
                why ? why : "a program the check did not keep");
        return 78;
    }
    ptime_mark("lower");
    if (stats)
    {
        fprintf(stderr, "mir: %u functions reached, %u lowered, %u instructions\n", ls.reached,
                ls.funcs, ls.insts);
    }
    if (how == RUN_VM)
    {
        return run_in_vm(&prog);
    }
    for (uint32_t i = 0; how == MAKE_MIR && i < prog.nfuncs; i++)
    {
        mir_print(stdout, &prog.funcs[i], i);
    }
    if (how == MAKE_MIR)
    {
        return 0;
    }
    MirCutStats cs = {0};
    int result = 0;
    if (how == RUN_NATIVE && !mir_cut_run(&prog, tear, &result, &cs))
    {
        if (stats)
        {
            fprintf(stderr, "cut: %u functions, %zu bytes\n", cs.funcs, cs.bytes);
        }
        return result & 255;
    }
    if (how == MAKE_C)
    {
        mir_emit_c_program(stdout, &prog, tear);
        ptime_mark("emit_c");
        return 0;
    }
    char dir[] = "/tmp/modal3-XXXXXX";
    if (!mkdtemp(dir))
    {
        perror("modal3: mkdtemp");
        return 70;
    }
    char src[PATH_MAX], exe[PATH_MAX], cmd[3 * PATH_MAX];
    snprintf(src, sizeof(src), "%s/prog.c", dir);
    snprintf(exe, sizeof(exe), "%s/prog", dir);
    FILE *out = fopen(src, "w");
    if (!out)
    {
        perror("modal3: cannot write the C file");
        return 70;
    }
    mir_emit_c_program(out, &prog, tear);
    fclose(out);
    snprintf(cmd, sizeof(cmd), "${CC:-cc} -O1 -w -o '%s' '%s'", exe, src);
    int status = system(cmd);
    int code;
    if (status != 0)
    {
        fprintf(stderr, "modal3: the C compiler rejected the program (kept in %s)\n", dir);
        return 70;
    }
    fflush(stdout);
    status = system(exe);
    code = WIFEXITED(status) ? WEXITSTATUS(status) : 1; // (killed by a signal: 1, as v2)
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd) != 0)
    {
        return 70;
    }
    return code;
}

// --out and --keep: the program as a file (mir/deliver.h). keep NULL: it goes to `path`, as small
// as it can be; or it is made as fast as it can be, and run.
static int deliver(Ck *checked, const ModuleSet *ms, int fold, int stats, const char *path,
                   const Keep *keep)
{
    struct stat to;
    const FileId is = path && !stat(path, &to) ? file_id(&to) : (FileId){0};
    for (uint32_t i = 0; path && is.ino && i < ms->seen.len; i++)
    {
        if (ms->seen.data[i].id.dev == is.dev && ms->seen.data[i].id.ino == is.ino)
        {
            fprintf(stderr, "modal3: '%s' is a file of the program: it is not written over\n",
                    path);
            return 70;
        }
    }
    MirProgram prog;
    const char *why = NULL;
    Tear *tear = tear_start();
    Typed *typed = typed_open(checked);
    if (!typed || lower_program(typed, fold, tear, &prog, NULL, &why))
    {
        fprintf(stderr, "modal3: unsupported: %s\n",
                why ? why : "a program the check did not keep");
        return 78;
    }
    ptime_mark("lower");
    const DeliverHow how = {keep ? 0 : typed_comptime_steps(typed),
                            (uint32_t)typed_comptime_depth(typed), !keep};
    DeliverStats s;
    size_t len, nsaid;
    uint8_t *file = deliver_make(&prog, &how, tear, &len, &s, &why);
    if (!file)
    {
        fprintf(stderr, "modal3: unsupported: %s\n", why);
        return 78;
    }
    const uint8_t *said = typed_said(typed, &nsaid);
    const int good = keep ? keep_write(keep, ms, file, len, said, nsaid, &why)
                          : deliver_write(path, file, len, &why);
    free(file);
    if (!good)
    {
        fprintf(stderr, "modal3: cannot write '%s': %s\n", keep ? keep->file : path, why);
        return 70;
    }
    ptime_mark("deliver: the file");
    if (stats)
    {
        fprintf(stderr,
                "%u bytes: %u of headers, %u of data, %u of house, %u of code in %u functions of "
                "%u, %u of tables for %u messages%s\n",
                s.bytes, s.headers, s.data, s.house, s.code, s.funcs, s.of, s.tables, s.msgs,
                s.ran ? "; it ran already" : "");
    }
    if (keep)
    {
        fflush(stdout);
        keep_run(keep, 0);
        perror("modal3: cannot run the program");
        return 70;
    }
    return 0;
}

// A program kept open that the machine code does not cover (serve.c).
static int run_by_c(Ck *checked, int fold)
{
    return emit_and_run(checked, RUN_C, fold, 0);
}

// --tokens: one line per token, for checking the scanner. Lines are counted as the tokens go by.
static void print_tokens(const char *src, const TokenList *toks)
{
    uint32_t line = 1, line_start = 0, at = 0;
    for (uint32_t i = 0; i < toks->len; i++)
    {
        const Token *t = &toks->data[i];
        for (; at < t->start; at++)
        {
            if (src[at] == '\n')
            {
                line++;
                line_start = at + 1;
            }
        }
        printf("%u:%u %s%s", line, t->start - line_start + 1, token_info[t->kind].name,
               t->nl ? " (nl)" : "");
        if (t->kind != TOK_EOF)
        {
            printf(" \"%.*s\"", (int)t->len, tok_text(src, t));
        }
        putchar('\n');
    }
}

int main(int argc, char **argv)
{
    ptime_init();
    enum
    {
        CHECK,
        TOKENS,
        AST,
        RESOLVE,
        CHECKBODIES,
        SIG,
        AUDIT,
        EMITC,
        RUN,
        VMRUN,
        OUT
    } mode = CHECK;
    int classify = 0, fold = LOWER_ALL, stats = 0, mir = 0, by_c = 0, kept_open = 0;
    const char *path = NULL, *out_to = NULL, *keep_to = NULL;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--tokens") == 0)
        {
            mode = TOKENS;
        }
        else if (strcmp(argv[i], "--ast") == 0)
        {
            mode = AST;
        }
        else if (strcmp(argv[i], "--resolve") == 0)
        {
            mode = RESOLVE;
        }
        else if (strcmp(argv[i], "--check") == 0)
        {
            mode = CHECKBODIES;
        }
        else if (strcmp(argv[i], "--sig") == 0)
        {
            mode = SIG;
        }
        else if (strcmp(argv[i], "--audit") == 0)
        {
            mode = AUDIT;
        }
        else if (strcmp(argv[i], "--mir") == 0)
        {
            mode = EMITC;
            mir = 1;
        }
        else if (strcmp(argv[i], "--emit-c") == 0)
        {
            mode = EMITC;
        }
        else if (strcmp(argv[i], "--run") == 0)
        {
            mode = RUN;
        }
        else if (strcmp(argv[i], "--vm") == 0)
        {
            mode = VMRUN;
        }
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc &&
                 (strcmp(argv[i + 1], "c") == 0 || strcmp(argv[i + 1], "native") == 0)) // (of --run)
        {
            by_c = argv[++i][0] == 'c';
        }
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc)
        {
            mode = OUT;
            out_to = argv[++i];
        }
        else if (strcmp(argv[i], "--keep") == 0 && i + 1 < argc) // (of --run)
        {
            keep_to = argv[++i];
        }
        else if (strcmp(argv[i], "--open") == 0) // (with --check or --run)
        {
            kept_open = 1;
        }
        else if (strcmp(argv[i], "--no-fold") == 0)
        {
            fold = 0;
        }
        else if (strcmp(argv[i], "--no-copy") == 0)
        {
            fold = LOWER_ALL & ~LOWER_COPY; // no function is read in the place of a call of it
        }
        else if (strcmp(argv[i], "--stats") == 0)
        {
            stats = 1;
        }
        else if (strcmp(argv[i], "--classify") == 0)
        {
            classify = 1;
        }
        else if (strcmp(argv[i], "--warn") == 0)
        {
            diag_warnings = 1;
        }
        else if (argv[i][0] == '-' || path)
        {
            diag_report(&(Diag){.code = DIAG_USAGE});
            return diag_status();
        }
        else
        {
            path = argv[i];
        }
    }
    if (!path || (keep_to && (mode != RUN || by_c || kept_open)))
    {
        diag_report(&(Diag){.code = DIAG_USAGE});
        return diag_status();
    }
    if (mode == RESOLVE || mode == CHECKBODIES || mode == SIG || mode == AUDIT || mode == EMITC ||
        mode == RUN || mode == VMRUN || mode == OUT)
    { // (also after a parse error, as v2 does: the tree is what parsed)
        ModuleSet ms;
        ptime_mark("start");
        const char *sf = std_folder(argv[0]);
        ptime_mark("std_folder");
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        const Keep keep = {keep_to, path, sf, fold,
                           (uint64_t)now.tv_sec * 1000000000 + (uint64_t)now.tv_nsec};
        if (keep_to)
        {
            const KeepState is = keep_state(&keep);
            if (is == KEEP_OTHER)
            {
                fprintf(stderr,
                        "modal3: '%s' is not a program that --keep wrote: it is not written over\n",
                        keep_to);
                return 70;
            }
            ptime_mark("keep: does it serve");
            if (is == KEEP_SERVES && !diag_warnings)
            {
                keep_run(&keep, 1); // (when it cannot, it is made again)
            }
        }
        modules_init(&ms, sf);
        ms.kept = kept_open || keep_to || out_to;
        ptime_mark("init");
        ms.audit = mode == AUDIT;
        if (!modules_read(&ms, path, tear_start()))
        {
            diag_report(&(Diag){.code = DIAG_NO_INPUT, .args = {path}});
            return diag_status();
        }
        if (kept_open)
        {
            return serve(&(Serve){path, argv, mode == RUN, fold, run_by_c}, &ms, tear_start());
        }
        uint32_t out = 0;
        Ck *checked = NULL;
        if (mode != RESOLVE && !ms.errors)
        {
            check_set(&ms, &out, mode == SIG && !diag_count() ? 1 : mode == AUDIT ? 2 : 0, tear_start(), &checked);
        }
        ptime_mark("check_set");
        if (classify)
        {
            classify_print(classify_set(&ms) | out);
        }
        else if (mode == CHECK || mode == CHECKBODIES)
        {
            classify_left(out);
        }
        if (mode == AUDIT && !diag_status())
        {
            return audit_run(checked, LOWER_GATE); // (each function by itself, as it is written)
        }
        if ((mode == OUT || keep_to) && !diag_status())
        {
            return deliver(checked, &ms, fold, stats, out_to, keep_to ? &keep : NULL);
        }
        if ((mode == EMITC || mode == RUN || mode == VMRUN) && !diag_status())
        {
            Make how = mode == EMITC   ? (mir ? MAKE_MIR : MAKE_C)
                       : mode == VMRUN ? RUN_VM
                       : by_c          ? RUN_C
                                       : RUN_NATIVE;
            return emit_and_run(checked, how, fold, stats);
        }
        return diag_status();
    }
    size_t len = 0;
    const char *src = read_file(path, &len);
    if (!src)
    {
        diag_report(&(Diag){.code = DIAG_NO_INPUT, .args = {path}});
        return diag_status();
    }
    uint32_t file = diag_add_file(path, src, len);

    TokenList toks;
    scan(file, src, len, &toks);
    if (mode == TOKENS)
    {
        print_tokens(src, &toks);
        return diag_status();
    }
    Node *root = parse(file, src, &toks);
    if (mode == AST)
    {
        Unit u = {.path = path, .src = src, .toks = toks.data, .ntoks = toks.len, .root = root};
        unit_name(path, &u);
        ast_print_unit(&u);
    }
    return diag_status();
}
