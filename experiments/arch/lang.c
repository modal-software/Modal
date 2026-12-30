// lang.c: another language on the same library, to find out whether the part of modal3 that makes
// and runs machine code can serve a language that is not Modal. This file includes only the
// library's headers (the MIR, the engine), and is linked with nothing of the parser, the check or
// the lowering of Modal (lang.sh gives the list). The language: numbers, parameters, `if`, calls.
//
//   (def fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))
//   (def main () (print (fib 35)))
#include "tear/tear.h"
#include "v3/mir/mir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *at;                     // the text not read yet
typedef struct { char s[32]; } Name;
static Name fns[1000], params[8];
static MirFunc funcs[1000];
static uint32_t nfns, nparams;

static int peek(void) { while (*at == ' ' || *at == '\n') at++; return *at; }
static void take(char c) {
    if (peek() != c) { fprintf(stderr, "expected '%c' at: %.20s\n", c, at); exit(1); }
    at++;
}
static Name word(void) {
    Name n = {{0}};
    peek();
    for (int i = 0; *at && !strchr(" \n()", *at) && i < 31; i++) n.s[i] = *at++;
    return n;
}
static uint32_t fn_of(Name n) {
    uint32_t i = 0;
    while (i < nfns && strcmp(fns[i].s, n.s)) i++;
    if (i == nfns) fns[nfns++] = n;
    return i;
}

static uint32_t emit(MirFunc *f, MirOp op, int32_t d, int32_t a, int32_t b, int64_t k) {
    if (f->len % 64 == 0) f->code = realloc(f->code, (f->len + 64) * sizeof(MirInst));
    f->code[f->len] = (MirInst){.op = op, .d = d, .a = a, .b = b, .k = k};
    return f->len++;
}

static int32_t expr(MirFunc *f) {          // the register its value is in
    if (peek() != '(') {
        Name n = word();
        for (uint32_t i = 0; i < nparams; i++)
            if (!strcmp(params[i].s, n.s)) return (int32_t)i + 1;
        int32_t d = (int32_t)f->nregs++;
        emit(f, MIR_const, d, 0, 0, strtoll(n.s, 0, 10));
        return d;
    }
    take('(');
    Name n = word();
    int32_t d;
    if (!strcmp(n.s, "if")) {
        int32_t c = expr(f);
        d = (int32_t)f->nregs++;
        uint32_t no = emit(f, MIR_br_ifz, 0, c, 0, 0);
        emit(f, MIR_move, d, expr(f), 0, 0);
        uint32_t end = emit(f, MIR_jump, 0, 0, 0, 0);
        f->code[no].k = f->len;
        emit(f, MIR_move, d, expr(f), 0, 0);
        f->code[end].k = f->len;
    } else if (!strcmp(n.s, "print")) {
        d = expr(f);
        emit(f, MIR_wr_uint, 0, d, 0, 0);
        emit(f, MIR_wr_ch, 0, 0, 0, '\n');
    } else {
        static const struct { const char *s; MirOp op; } two[] = {{"+", MIR_add}, {"-", MIR_sub}, {"*", MIR_mul}, {"<", MIR_ltu}};
        for (size_t i = 0; i < sizeof two / sizeof *two; i++)
            if (!strcmp(two[i].s, n.s)) {
                int32_t a = expr(f), b = expr(f);
                d = (int32_t)f->nregs++;
                emit(f, two[i].op, d, a, b, 0);
                take(')');
                return d;
            }
        int32_t arg[8];
        uint32_t m = 0;
        while (peek() != ')') arg[m++] = expr(f);
        for (uint32_t i = 0; i < m; i++) emit(f, MIR_arg, 0, arg[i], 0, i);
        d = (int32_t)f->nregs++;
        emit(f, MIR_call, d, 0, 1, fn_of(n));
    }
    take(')');
    return d;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    at = argv[1];
    while (peek()) {
        take('('), word();                 // def
        uint32_t fn = fn_of(word());
        MirFunc *f = &funcs[fn];
        nparams = 0;
        take('(');
        while (peek() != ')') params[nparams++] = word();
        take(')');
        f->nargs = nparams, f->nregs = nparams + 1;
        emit(f, MIR_move, 0, expr(f), 0, 0);
        take(')');
    }
    uint32_t entry = fn_of((Name){"main"});
    emit(&funcs[entry], MIR_const, 0, 0, 0, 0); // the exit status
    for (uint32_t i = 0; i < nfns; i++) { mir_fold(&funcs[i]); mir_dce(&funcs[i]); }
    MirProgram p = {.funcs = funcs, .nfuncs = nfns, .init = UINT32_MAX, .entry = entry};
    int status = 70;
    Tear *t = tear_open(0);
    if (argc > 2) { mir_emit_c_program(stdout, &p, t); return 0; }
    return mir_cut_run(&p, t, &status, NULL) ? 70 : status;
}
