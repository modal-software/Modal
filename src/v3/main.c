// main.c (v3): the driver. Reads the file into the source region, then does what the flag says.
#include "v3/base/diag.h"
#include "v3/base/region.h"
#include "v3/syntax/token.h"

#include <stdio.h>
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

// --tokens: one line per token, for checking the scanner.
static void print_tokens(uint32_t file, const char *src, const TokenList *toks)
{
    for (uint32_t i = 0; i < toks->len; i++)
    {
        const Token *t = &toks->data[i];
        uint32_t line, col;
        diag_position(file, t->start, &line, &col);
        printf("%u:%u %s%s", line, col, token_info[t->kind].name, t->nl ? " (nl)" : "");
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
        AST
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
        print_tokens(file, src, &toks);
        return diag_status();
    }
    (void)mode;
    return diag_status();
}
