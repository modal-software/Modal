// main.c (v3): the driver. Reads the file into the source region, then does what the flag says.
#include "v3/ast/ast.h"
#include "v3/base/diag.h"
#include "v3/base/region.h"
#include "v3/sema/check.h"
#include "v3/sema/module.h"
#include "v3/syntax/parser.h"
#include "v3/syntax/token.h"

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *read_file(const char *path, size_t *len)
{
    return source_read(path, len, NULL, NULL);
}

// std's folder, as v2 finds it: $MODAL_STD, or `std` next to the executable; it must hold a
// mod.modal. NULL: there is none, and only what the compiler itself provides is there.
static const char *std_folder(const char *argv0)
{
    static char dir[PATH_MAX];
    const char *env = getenv("MODAL_STD");
    if (env && *env)
    {
        snprintf(dir, sizeof(dir), "%s", env);
    }
    else
    {
        char exe[PATH_MAX - 8];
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
    char probe[PATH_MAX + 16];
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
    enum
    {
        CHECK,
        TOKENS,
        AST,
        RESOLVE,
        CHECKBODIES,
        SIG
    } mode = CHECK;
    int classify = 0;
    const char *path = NULL;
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
    if (!path)
    {
        diag_report(&(Diag){.code = DIAG_USAGE});
        return diag_status();
    }
    if (mode == RESOLVE || mode == CHECKBODIES || mode == SIG)
    { // (also after a parse error, as v2 does: the tree is what parsed)
        ModuleSet ms;
        modules_init(&ms, std_folder(argv[0]));
        if (!module_load(&ms, path))
        {
            diag_report(&(Diag){.code = DIAG_NO_INPUT, .args = {path}});
            return diag_status();
        }
        modules_link(&ms);
        uint32_t out = 0;
        if (mode != RESOLVE && !ms.errors)
        {
            check_set(&ms, &out, mode == SIG && !diag_count());
        }
        if (classify)
        {
            classify_print(classify_set(&ms) | out);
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
        Unit u = {.path = path, .src = src, .toks = toks.data, .root = root};
        unit_name(path, &u);
        ast_print_unit(&u);
    }
    return diag_status();
}
