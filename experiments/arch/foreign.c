// foreign.c: is a function compiled by C, C++, Rust or Zig a piece like the others? This reads .o
// files (ELF, x86-64), takes the function asked for as code and holes, one hole for each relocation,
// and what those holes ask for, gives them places in memory and fills the holes. No linker runs. A
// relocation it does not know is refused by its number, and a name nobody answers by its name.
// HOLE=PIECE says who answers a name: that is how a kernel for AVX2 is chosen on the machine that
// runs the program, with no test in the code. foreign.sh builds and runs it.
//
//   ./foreign mean sum=sum_avx2 kernels.o
#define _GNU_SOURCE
#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

typedef enum { HOLE_CALL, HOLE_NEAR, HOLE_FAR } HoleKind; // a call, data by distance, data by address
typedef struct { uint32_t at, kind, piece; int64_t past; const char *name; } Hole; // name: of what is in no file read yet
typedef struct {
    const char *name;
    const uint8_t *bytes;
    size_t size, align;
    Hole *holes;
    uint32_t nholes;
    int code, taken;
    uint8_t *place;
} Piece;

static Piece pieces[4096];            // one for each section: with -ffunction-sections, one function
static uint32_t npieces;
typedef struct { const char *name; uint32_t piece; uint64_t past; } Name;
static Name names[4096];
static uint32_t nnames;

static void die(const char *what, const char *who) { fprintf(stderr, "foreign: %s %s\n", what, who); exit(1); }

static const uint8_t *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open", path);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) die("cannot read", path);
    fclose(f);
    return b;
}

static void read_pieces(const uint8_t *o)
{
    const Elf64_Ehdr *e = (const void *)o;
    if (memcmp(e->e_ident, ELFMAG, SELFMAG) || e->e_machine != EM_X86_64 || e->e_type != ET_REL) die("not a .o of x86-64", "");
    const Elf64_Shdr *sec = (const void *)(o + e->e_shoff);
    const char *secname = (const char *)o + sec[e->e_shstrndx].sh_offset;
    const uint32_t first = npieces;
    npieces += e->e_shnum;
    if (npieces > 4096) die("too many sections", "");
    for (uint32_t i = 0; i < e->e_shnum; i++)
        pieces[first + i] = (Piece){.name = secname + sec[i].sh_name, .bytes = o + sec[i].sh_offset, .size = sec[i].sh_size,
                            .align = sec[i].sh_addralign, .code = !!(sec[i].sh_flags & SHF_EXECINSTR)};
    for (uint32_t i = 0; i < e->e_shnum; i++) {
        if (sec[i].sh_type == SHT_SYMTAB)
            for (uint32_t k = 0; k < sec[i].sh_size / sizeof(Elf64_Sym); k++) {
                const Elf64_Sym *s = (const Elf64_Sym *)(const void *)(o + sec[i].sh_offset) + k;
                if (s->st_shndx == SHN_UNDEF || s->st_shndx >= e->e_shnum || ELF64_ST_BIND(s->st_info) == STB_LOCAL) continue;
                if (nnames == 4096) die("too many names", "");
                names[nnames++] = (Name){(const char *)o + sec[sec[i].sh_link].sh_offset + s->st_name, first + s->st_shndx, s->st_value};
            }
        if (sec[i].sh_type != SHT_RELA) continue;
        const Elf64_Shdr *symtab = &sec[sec[i].sh_link];
        const Elf64_Sym *sym = (const void *)(o + symtab->sh_offset);
        const char *str = (const char *)o + sec[symtab->sh_link].sh_offset;
        const Elf64_Rela *r = (const void *)(o + sec[i].sh_offset);
        Piece *p = &pieces[first + sec[i].sh_info];
        p->nholes = (uint32_t)(sec[i].sh_size / sizeof *r);
        p->holes = calloc(p->nholes, sizeof(Hole));
        for (uint32_t k = 0; k < p->nholes; k++) {
            const Elf64_Sym *s = &sym[ELF64_R_SYM(r[k].r_info)];
            char what[64];
            snprintf(what, sizeof what, "relocation %u, of", (unsigned)ELF64_R_TYPE(r[k].r_info));
            uint32_t kind = 0;
            switch (ELF64_R_TYPE(r[k].r_info)) {
            case R_X86_64_PLT32: kind = HOLE_CALL; break;
            case R_X86_64_PC32: kind = HOLE_NEAR; break;
            case R_X86_64_64: kind = HOLE_FAR; break;
            default: if (p->code) die(what, p->name); else continue; // (unwind tables: not taken)
            }
            const int out = s->st_shndx == SHN_UNDEF;
            p->holes[k] = (Hole){(uint32_t)r[k].r_offset, kind, out ? 0 : first + s->st_shndx,
                                 r[k].r_addend + (int64_t)s->st_value, out ? str + s->st_name : NULL};
        }
    }
}

static Name answer[16];                // (name, piece): said by who calls
static uint32_t nanswers;

static const Name *named(const char *who)
{
    for (uint32_t i = 0; i < nnames; i++)
        if (!strcmp(names[i].name, who)) return &names[i];
    die("nobody answers", who);
    return NULL;
}

static void take(uint32_t i) // the piece, and what it asks for
{
    if (pieces[i].taken) return;
    pieces[i].taken = 1;
    for (uint32_t k = 0; k < pieces[i].nholes; k++) {
        Hole *h = &pieces[i].holes[k];
        if (h->name) {
            const Name *n = NULL;
            for (uint32_t a = 0; a < nanswers; a++)
                if (!strcmp(answer[a].name, h->name)) n = &names[answer[a].piece];
            n = n ? n : named(h->name);
            h->piece = n->piece, h->past += (int64_t)n->past;
        }
        take(h->piece);
    }
}

static size_t finish(uint8_t *base) // places, then holes
{
    size_t at = 0;
    for (uint32_t i = 0; i < npieces; i++) {
        if (!pieces[i].taken) continue;
        size_t a = pieces[i].align > 16 ? pieces[i].align : 16;
        at = (at + a - 1) / a * a;
        pieces[i].place = base + at;
        memcpy(base + at, pieces[i].bytes, pieces[i].size);
        at += pieces[i].size;
    }
    for (uint32_t i = 0; i < npieces; i++)
        for (uint32_t k = 0; pieces[i].taken && k < pieces[i].nholes; k++) {
            const Hole *h = &pieces[i].holes[k];
            uint8_t *field = pieces[i].place + h->at;
            int64_t to = (int64_t)(uintptr_t)pieces[h->piece].place + h->past, far = to - (int64_t)(uintptr_t)field;
            if (h->kind == HOLE_FAR) memcpy(field, &to, 8);
            else { int32_t f = (int32_t)far; memcpy(field, &f, 4); }
        }
    return at;
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "foreign FUNCTION [HOLE=PIECE...] FILE.o...\n"); return 2; }
    double t0 = now();
    for (int i = 2; i < argc; i++)
        if (!strchr(argv[i], '=')) read_pieces(slurp(argv[i]));
    for (int i = 2; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq || nanswers == 16) continue;
        *eq = 0;
        if (strstr(eq + 1, "avx2") && !__builtin_cpu_supports("avx2")) die("this processor cannot run", eq + 1);
        answer[nanswers++] = (Name){argv[i], (uint32_t)(named(eq + 1) - names), 0};
    }
    const uint32_t fn = named(argv[1])->piece;
    take(fn);
    uint8_t *m = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    size_t n = finish(m);
    if (m == MAP_FAILED || mprotect(m, 1 << 20, PROT_READ | PROT_EXEC)) die("no memory", "");
    printf("read, placed and filled in %.3f ms: %zu bytes, pieces:", now() - t0, n);
    uint32_t holes = 0;
    for (uint32_t i = 0; i < npieces; i++)
        if (pieces[i].taken) printf(" %s", pieces[i].name), holes += pieces[i].nholes;
    printf(", %u holes\n", holes);

    enum { N = 1 << 16 };
    static uint32_t v[N];
    for (uint32_t i = 0; i < N; i++) v[i] = i * 2654435761u >> 12;
    uint64_t (*call)(const uint32_t *, uint64_t);
    memcpy(&call, &pieces[fn].place, sizeof call);
    uint64_t r = 0;
    double best = 1e9;
    for (int k = 0; k < 200; k++) {
        t0 = now();
        r = call(v, N - 1);
        double t = now() - t0;
        best = t < best ? t : best;
    }
    uint64_t s = 0;
    for (uint32_t i = 0; i < N - 1; i++) s += (uint64_t)v[i] * v[i];
    printf("%s = %llu, %s, %.1f us\n", argv[1], (unsigned long long)r, r == s / (N - 1) * 19 ? "right" : "WRONG", best * 1e3);
    return r != s / (N - 1) * 19;
}
