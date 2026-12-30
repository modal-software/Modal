// steps.c: the way back, one line of the tape at a time: what is written, and who has each register once it is.
//   gcc -O2 -std=gnu2x -pthread -w steps.c -o steps && ./steps FILE.modal FUNCTION        (needs objdump)
#define main shuttle_main
#include "shuttle.c"
#undef main
static const char *const reg_name[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
static void who(char *s, const Tape *T, u32 r) { if (r & VAR) sprintf(s, "v%u", r ^ VAR); else sprintf(s, "%u", r); }
int main(int argc, char **argv)
{
    if (argc < 3) return 1; Worker *w = workers[0] = calloc(1, sizeof *w);
    for (int c = 0; c < 256; c++) cls[c] = (u8)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ? 1 : c >= '0' && c <= '9' ? 2 : 0);
    static const char *const words[] = {"if", "else", "for", "return", "and", "or", "true", "false"}; for (int i = 0; i < 8; i++) kw[i] = hash_of(words[i]);
    for (int i = T_BOOL; i < T_LIT; i++) type_hash[i] = hash_of(t_name[i]); type_hash[10] = hash_of("int");
    text = read_text(argv[1], &text_len); file_name = argv[1]; stack_up(); map_code(); host_calls(); skim(); constants(w); if (setjmp(w->bail)) die("%s", w->msg);
    u32 f = lookup(hash_of(argv[2])) - 1; ahead(w, f); Tape *T = &w->T; w->e = w->lim = 0; room(w, 65536); u8 *end = w->e; back(w, T, f); // once whole, so the frame is known
    u32 mask = w->used & SAVED, frame = w->frame, wrap = T->wrap; u8 *from[4096]; char state[4096][160]; w->e = end; if (T->n > 4000) die("too long");
    memset(w->nl_, 0xff, T->n * sizeof *w->nl_); memset(w->full, 0, T->n); memset(w->vl_, 0xff, T->nv * sizeof *w->vl_); w->freeregs = ANY; w->used = 0; w->frame = T->arrays; w->cp = T->ncalls; w->ld = 0; w->ncold = w->nsays = 0; w->tail = ~0u;
    for (u32 i = T->n; i--;) {
        back_range(w, T, i + 1, i, 0, mask, frame); if (wrap && i == wrap) mask = frame = 0; from[i] = w->e; char *s = state[i]; *s = 0;
        for (int r = 0; r < 16; r++) if (r != RSP && r != RAX && !(w->freeregs >> r & 1)) { char b[16]; for (u32 x = 0; x < T->n; x++) if (w->nl_[x] == r) who(b, T, x), s += sprintf(s, "%s=%s ", reg_name[r], b); for (u32 x = 0; x < T->nv; x++) if (w->vl_[x] == r) who(b, T, x | VAR), s += sprintf(s, "%s=%s ", reg_name[r], b); }
    }
    show(T); printf("\nread from the last line to the first; what is written goes above what is already there\n");
    char name[] = "/tmp/stepsXXXXXX"; int o = mkstemp(name); if (write(o, w->e, (size_t)(end - w->e)) < 0) return 1; close(o);
    for (u32 i = T->n; i--;) {
        u8 *a = from[i], *b = i + 1 < T->n ? from[i + 1] : end; printf("%4u  %-6s %-34s", i, op_name[T->t[i].op], state[i]); if (a == b) { putchar('\n'); continue; }
        char cmd[256]; sprintf(cmd, "objdump -D -b binary -mi386:x86-64 -Mintel --no-show-raw-insn --start-address=%ld --stop-address=%ld %s | sed -n 's/^ *[0-9a-f]*:\t//p' | tr -s ' ' | paste -sd';'", (long)(a - w->e), (long)(b - w->e), name); fflush(stdout); FILE *p = popen(cmd, "r"); char l[1024]; if (fgets(l, sizeof l, p)) fputs(l, stdout); pclose(p);
    }
    unlink(name); return 0;
}
