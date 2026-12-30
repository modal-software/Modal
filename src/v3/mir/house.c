// house.c (v3): see house.h.
//
// Written by hand, for size. What the program's code calls finds its values as x64.h says
// (X64_HELP), and leaves rdi, rbx, rbp, rsp and r12 to r15 as they were: the rest is for the piece.
#include "v3/mir/house.h"

#if defined(__x86_64__) && defined(__linux__)

// The offsets in HouseState, in what follows.
_Static_assert(offsetof(HouseState, keep) == 8 && offsetof(HouseState, record) == 16 &&
                   offsetof(HouseState, len) == 24 && offsetof(HouseState, fd) == 28 &&
                   offsetof(HouseState, buf) == 32,
               "the pieces name these");
_Static_assert(sizeof(HouseMsg) == 16 && sizeof(HouseError) == 24, "and these");

// clang-format off
__asm__(
    ".pushsection .rodata\n.intel_syntax noprefix\n"
    // The numbers of the pieces and of what else a hole can be of.
    ".set house_n, 0\n"
    ".macro NUMBER name\n.set H_\\name, house_n\n.set house_n, house_n + 1\n.endm\n"
#define HOUSE_NUMBER(name, falls) "NUMBER " #name "\n"
    HOUSE_PIECES(HOUSE_NUMBER)
    "NUMBER TO_INIT\nNUMBER TO_MAIN\nNUMBER STATE\nNUMBER AT_FRAMES\nNUMBER AT_TOP\nNUMBER MSGS\nNUMBER ERRORS\n"
    // Four bytes to be filled.
    ".macro HOLE what add=0\n"
    ".pushsection .rodata.house_holes, \"a\"\n.long 77f - house_code\n.short H_\\what, \\add\n.popsection\n"
    "77: .long 0\n.endm\n"
    ".macro ASK what\n.byte 0xe8\nHOLE \\what\n.endm\n"
    ".macro JUMP what\n.byte 0xe9\nHOLE \\what\n.endm\n"
    ".macro PIECE name\nhouse_at_\\name:\n.endm\n"
    ".pushsection .rodata.house_holes, \"a\"\n.balign 4\n.globl house_hole\nhouse_hole:\n.popsection\n"
    ".globl house_code\nhouse_code:\n"

    // ---- the start and the end
    "PIECE TOP\n.byte 0xbc\nHOLE AT_TOP\n"       // mov esp, ...
    "PIECE FRAMES\n.byte 0xbf\nHOLE AT_FRAMES\n" // mov edi, ...
    "PIECE INIT\nASK TO_INIT\n"
    "PIECE MAIN\nASK TO_MAIN\n"
    "PIECE LAST_WRITTEN\nxchg ebx, eax\nASK FLUSH\nmov edi, ebx\n"
    "PIECE LAST\nxchg edi, eax\n"
    "PIECE EXIT\nxor eax, eax\nmov al, 231\nsyscall\n"

    // ---- writing
    "PIECE FLUSH\n"
    "push rdi\n.byte 0xbe\nHOLE STATE 32\n" // mov esi, the buffer
    "xor edx, edx\nxchg edx, [rsi - 8]\nmov edi, [rsi - 4]\ninc edi\nASK OUT\npop rdi\nret\n"
    "PIECE OUT\n"
    "jmp 2f\n1: push 1\npop rax\nsyscall\ntest rax, rax\njle 3f\nadd rsi, rax\nsub rdx, rax\n"
    "2: test rdx, rdx\njnz 1b\n3: ret\n"
    "PIECE TEXT_KEPT\n"
    ".byte 0xb8\nHOLE STATE 0\nmov rax, [rax + 16]\ntest rax, rax\njz house_at_TEXT\n"
    "push rdi\nmov rcx, [rax + 8]\nsub rcx, [rax + 16]\ncmp rcx, rdx\ncmova rcx, rdx\n"
    "lea rdi, [rax + 24]\nadd rdi, [rax + 16]\nadd [rax + 16], rcx\nrep movsb\npop rdi\nret\n"
    "PIECE TEXT\n"
    "push rdi\n.byte 0xbf\nHOLE STATE 32\n" // mov edi, the buffer
    "mov eax, 4096\nsub eax, [rdi - 8]\ncmp rdx, rax\njbe 1f\n"
    "push rsi\npush rdx\nASK FLUSH\npop rdx\npop rsi\ncmp rdx, 4096\nja 2f\n"
    "1: mov ecx, [rdi - 8]\nadd [rdi - 8], edx\nadd rdi, rcx\nmov ecx, edx\nrep movsb\npop rdi\nret\n"
    "2: mov edi, [rdi - 4]\ninc edi\nASK OUT\npop rdi\nret\n"
    "PIECE BYTE\nmov ecx, esi\n"
    "PIECE CH\npush rcx\nmov rsi, rsp\npush 1\npop rdx\nASK TEXT\npop rcx\nret\n"
    "PIECE UINT_TOO\nxor r9d, r9d\nmov rax, rsi\njmp house_digits\n"
    "PIECE INT\nmov r9, rsi\nmov rax, rsi\nneg rax\ncmovs rax, rsi\n"
    ".macro DIGITS\n1: xor edx, edx\ndiv rcx\nadd dl, 48\ndec r8\nmov [r8], dl\ntest rax, rax\njnz 1b\n.endm\n"
    "house_digits: mov r8, rsp\nsub rsp, 24\npush 10\npop rcx\nDIGITS\n"
    "test r9, r9\njns 2f\ndec r8\nmov byte ptr [r8], 45\n"
    "2: mov rsi, r8\nlea rdx, [rsp + 24]\nsub rdx, r8\nASK TEXT\nadd rsp, 24\nret\n"
    "PIECE UINT\nmov rax, rsi\nmov r8, rsp\nsub rsp, 24\npush 10\npop rcx\nDIGITS\n"
    "mov rsi, r8\nlea rdx, [rsp + 24]\nsub rdx, r8\nASK TEXT\nadd rsp, 24\nret\n"
    "PIECE BOOL\n"
    "push 4\npop rdx\ntest rsi, rsi\nlea rsi, [rip + 2f]\njnz 1f\nadd rsi, rdx\ninc edx\n1: JUMP TEXT\n"
    "2: .ascii \"truefalse\"\n"

    // ---- stopping. A message is told as anything is written: to the error output (fd 1: 2 less one),
    // or to a record.
    "PIECE PLACE\n"
    "mov esi, [rbx + 4]\ntest esi, esi\njz house_at_SAY\nASK ZSTR\ncall 5f\n"
    "mov esi, [rbx + 8]\nASK UINT\ncall 5f\nmov esi, [rbx + 12]\nand esi, 0xffffff\nASK UINT\ncall 5f\n"
    "jmp house_at_SAY\n5: push 58\npop rcx\nJUMP CH\n"
    "PIECE SAY\nmov esi, [rbx]\n"
    "PIECE ZSTR\nor edx, -1\n1: inc edx\ncmp byte ptr [rsi + rdx], 0\njne 1b\nJUMP TEXT\n"
    "PIECE TELL\n" // rbx: the entry; ebp: how many pairs; r12: they are from its second word on
    "1: ASK SAY\ndec ebp\njs 2f\nmov rsi, [r12 + 8]\nmov rdx, [r12 + 16]\nadd r12, 16\nASK TEXT\n"
    "add ebx, 16\njmp 1b\n2: ret\n"
    ".macro ENTRY\nshl ecx, 4\n.byte 0x8d, 0x99\nHOLE MSGS 0\n.endm\n" // lea ebx, [rcx + the table]
    "PIECE HOLD\nxor edx, edx\n"
    "PIECE KEEP\n"
    "test rsi, rsi\njz 1f\ncmp qword ptr [rsi], 0\njne 1f\n"
    "push rcx\npush rbx\npush rbp\npush r12\nmov ebp, edx\nmov r12, rdi\nENTRY\n"
    "movzx eax, byte ptr [rbx + 15]\nmov [rsi], rax\n.byte 0xb8\nHOLE STATE 16\npush rax\nmov [rax], rsi\n"
    "ASK TELL\npop rax\nand qword ptr [rax], 0\npop r12\npop rbp\npop rbx\npop rcx\n1: ret\n"
    ".macro STOP written back parts kept\n"
    ".if \\back\n"
    ".byte 0x41, 0xbe\nHOLE STATE 0\ncmp qword ptr [r14], 0\nje 1f\n" // mov r14d, the state
    ".if \\kept\nmov rsi, [r14 + 8]\nASK KEEP\n.endif\n"
    "shl ecx, 4\n.byte 0x0f, 0xb6, 0x91\nHOLE MSGS 15\nmov rsp, [r14]\nret\n1:\n" // movzx edx, the kind
    ".endif\n"
    "ENTRY\n"
    ".if \\parts\nmov ebp, edx\nmov r12, rdi\n.endif\n"
    ".if \\written\nASK FLUSH\n.endif\n"
    ".byte 0xc6, 0x04, 0x25\nHOLE STATE 28\n.byte 1\n" // mov byte ptr [the file], 1
    ".if \\parts\nASK TELL\n.else\nASK SAY\n.endif\n"
    "ASK FLUSH\npush 1\npop rdi\nJUMP EXIT\n"
    ".endm\n"
    "PIECE TRAP\nSTOP 0, 0, 0, 0\nPIECE TRAP_WRITTEN\nSTOP 1, 0, 0, 0\nPIECE TRAP_BACK\nSTOP 1, 1, 0, 0\n"
    "PIECE PTRAP\nSTOP 0, 0, 1, 0\nPIECE PTRAP_WRITTEN\nSTOP 1, 0, 1, 0\nPIECE PTRAP_BACK\nSTOP 1, 1, 1, 0\n"
    "PIECE PTRAP_KEPT\nSTOP 1, 1, 1, 1\n"
    "PIECE WHOLE\nxor edx, edx\nJUMP PTRAP\n"
    "PIECE RAISE\n"
    ".byte 0x41, 0xbe\nHOLE STATE 0\nmov rbx, rsi\ncmp qword ptr [r14], 0\nje 1f\n"
    "mov rax, [r14 + 8]\ntest rax, rax\njz 2f\ncmp qword ptr [rax], 0\njne 2f\n"
    "mov rcx, [rbx]\nmov [rax], rcx\nmov [r14 + 16], rax\nlea rsi, [rbx + 24]\nmov rdx, [rbx + 16]\nASK TEXT\n"
    "and qword ptr [r14 + 16], 0\n2: mov rdx, [rbx]\nmov rsp, [r14]\nret\n"
    "1: ASK FLUSH\nmov byte ptr [r14 + 28], 1\nlea rsi, [rbx + 24]\nmov rdx, [rbx + 16]\nASK TEXT\n"
    "ASK FLUSH\npush 1\npop rdi\nJUMP EXIT\n"

    // ---- what is left
    "PIECE SYS_WRITTEN\nASK FLUSH\n"
    "PIECE SYS\n"
    "push rdi\nmov rax, [rdi + 8]\nmov rsi, [rdi + 24]\nmov rdx, [rdi + 32]\nmov r10, [rdi + 40]\n"
    "mov r8, [rdi + 48]\nmov r9, [rdi + 56]\nmov rdi, [rdi + 16]\nsyscall\npop rdi\nret\n"
    "PIECE COPY\npush rdi\nmov rdi, rsi\nmov rsi, rdx\nrep movsb\npop rdi\nret\n"
    "PIECE ZERO\npush rdi\nmov rdi, rsi\nxor eax, eax\nrep stosb\npop rdi\nret\n"
    "PIECE ERR_NAME\n"
    ".byte 0xb8\nHOLE ERRORS 0\n1: cmp [rax], rsi\nje 2f\ncmp qword ptr [rax], -1\nje 2f\nadd rax, 24\n"
    "jmp 1b\n2: add rax, 8\nret\n"
    "PIECE SK_CH\npush rdx\nmov rdx, rsp\npush 1\npop r8\nASK SINK\npop rdx\nret\n"
    "PIECE SK_UINT\nxor r9d, r9d\nmov rax, rdx\njmp house_sink_digits\n"
    "PIECE SK_INT\nmov r9, rdx\nmov rax, rdx\nneg rax\ncmovs rax, rdx\n"
    "house_sink_digits: mov r11, rcx\nmov r8, rsp\nsub rsp, 24\npush 10\npop rcx\nDIGITS\n"
    "test r9, r9\njns 2f\ndec r8\nmov byte ptr [r8], 45\n"
    "2: mov rdx, r8\nlea r8, [rsp + 24]\nsub r8, rdx\nmov rcx, r11\nASK SINK\nadd rsp, 24\nret\n"
    "PIECE SK_BOOL\n"
    "push 4\npop r8\ntest rdx, rdx\nlea rdx, [rip + 2f]\njnz 1f\nadd rdx, r8\ninc r8d\n1: jmp house_at_SINK\n"
    "2: .ascii \"truefalse\"\n"
    "PIECE SINK\n"
    "push rbx\npush rbp\npush r12\npush r13\nmov rbx, rdx\nmov rbp, r8\nmov r12, rsi\nmov r13, rcx\njmp 2f\n"
    "1: movzx r8d, byte ptr [rbx]\ninc rbx\ndec rbp\nmov rsi, r12\ncall r13\n2: test rbp, rbp\njnz 1b\n"
    "pop r13\npop r12\npop rbp\npop rbx\nret\n"
    "PIECE SK_STR\nmov r8, [rdx + 8]\nmov rdx, [rdx]\nJUMP SINK\n"
    "house_end:\n"

    ".balign 4\n.globl house_place\nhouse_place:\n"
#define HOUSE_PLACE(name, falls) ".long house_at_" #name " - house_code\n"
    HOUSE_PIECES(HOUSE_PLACE)
    ".long house_end - house_code\n"
    ".pushsection .rodata.house_holes, \"a\"\n.globl house_hole_end\nhouse_hole_end:\n.popsection\n"
    ".att_syntax\n.popsection\n");
// clang-format on

extern const uint8_t house_code[];
extern const uint32_t house_place[HOUSE__COUNT + 1];
extern const HouseHole house_hole[], house_hole_end[];

const uint8_t *house_piece(HousePiece p, size_t *len)
{
    *len = house_place[p + 1] - house_place[p];
    return house_code + house_place[p];
}

const HouseHole *house_holes(HousePiece p, uint32_t *n)
{
    const HouseHole *h = house_hole;
    while (h < house_hole_end && h->at < house_place[p])
    {
        h++;
    }
    const HouseHole *end = h;
    while (end < house_hole_end && end->at < house_place[p + 1])
    {
        end++;
    }
    *n = (uint32_t)(end - h);
    return h;
}

#else

const uint8_t *house_piece(HousePiece p, size_t *len)
{
    (void)p;
    *len = 0;
    return NULL;
}

const HouseHole *house_holes(HousePiece p, uint32_t *n)
{
    (void)p;
    *n = 0;
    return NULL;
}

#endif

int house_falls(HousePiece p)
{
    static const uint8_t falls[] = {
#define HOUSE_FALLS(name, falls) falls,
        HOUSE_PIECES(HOUSE_FALLS)};
    return falls[p];
}
