// constants.c FILE...: of the operations written in these sources, how many have only numbers under
// them. That is all a reader could reduce before it knows any name or type.
#include "v3/ast/ast.h"
#include "v3/base/diag.h"
#include "v3/syntax/parser.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned ops, both, nodes;
static int only_numbers(const Node *n) {
    if (!n) return 0;
    if (n->kind == AST_NumberLit) return 1;
    if (n->kind == AST_ParenGroup) return only_numbers(n->kid[0]);
    if (n->kind == AST_BinOp) return only_numbers(n->kid[0]) && only_numbers(n->kid[1]);
    return 0;
}
static unsigned seen(const Node *n, unsigned depth, void *ctx) {
    (void)ctx, (void)depth;
    nodes++;
    if (n->kind == AST_BinOp) { ops++; both += (unsigned)only_numbers(n); }
    return 0;
}
int main(int argc, char **argv) {
    unsigned files = 0;
    for (int a = 1; a < argc; a++) {
        FILE *f = fopen(argv[a], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        size_t n = (size_t)ftell(f);
        rewind(f);
        char *s = calloc(n + 64, 1);
        if (fread(s, 1, n, f) != n) return 2;
        fclose(f);
        TokenList t;
        uint32_t id = diag_add_file(argv[a], s, n);
        if (scan(id, s, n, &t)) continue;
        ast_walk(parse(id, s, &t), seen, 0);
        files++;
    }
    printf("%u files, %u nodes, %u operations of two values, %u with only numbers under them (%.1f%%)\n", files, nodes, ops, both, 100.0 * both / ops);
}
