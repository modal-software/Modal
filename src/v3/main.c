// main.c (v3): the driver. Reads the file into the source region, then does what the flag says.
#include "v3/ast/ast.h"
#include "v3/base/diag.h"
#include "v3/base/region.h"
#include "v3/sema/resolve.h"
#include "v3/syntax/parser.h"
#include "v3/syntax/token.h"

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0)
    {
        fclose(f);
        return NULL;
    }
    // One byte past the end is a 0: the scanner stops on it without a length check.
    char *buf = REGION_NEW(&regions[REGION_SOURCE], char, (size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    *len = got;
    return buf;
}

// The module's name: the file's name without its extension, or its folder's for a mod.modal.
static void unit_name(const char *path, Unit *u)
{
    static char canon[PATH_MAX];
    const char *full = realpath(path, canon) ? canon : path;
    const char *base = strrchr(full, '/');
    base = base ? base + 1 : full;
    if (strcmp(base, "mod.modal") == 0 && base > full + 1)
    {
        const char *dir_end = base - 1; // the '/' before it
        const char *dir = dir_end;
        while (dir > full && dir[-1] != '/')
        {
            dir--;
        }
        u->name = dir;
        u->name_len = (uint32_t)(dir_end - dir);
        return;
    }
    const char *dot = strrchr(base, '.');
    u->name = base;
    u->name_len = (uint32_t)(dot ? dot - base : (ptrdiff_t)strlen(base));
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
        RESOLVE
    } mode = CHECK;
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
    else if (mode == RESOLVE) // (also after a parse error, as v2 does: the tree is what parsed)
    {
        Unit u = {.path = path, .src = src, .toks = toks.data, .root = root};
        unit_name(path, &u);
        Resolver r;
        resolve_unit(&r, &u, file);
    }
    return diag_status();
}
