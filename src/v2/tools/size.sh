#!/bin/bash
# size.sh: code size of one program on every path. TSV line per file (see header).
#   src/v2/tools/size.sh file.modal...      (from the repo root, after `make modal v3`)
# n_regs/n_sten: v2 native ELF bytes (register path / MODAL_REGS=0), a single R E segment.
# c_*: v2 --backend c, gcc -c object: .text+.rodata+.data (alloc sections) at -O1/-O2/-Os.
# v3_*: modal3 --emit-c bytes and its object at the same levels. "-" = the path refused the file.
V2=${V2:-./modal}; V3=${V3:-./modal3}; CC=${CC:-gcc}
export MODAL_STD=${MODAL_STD:-$PWD/std}
W=${SIZE_W:-/tmp/size-w}; mkdir -p "$W"
objsize() { # alloc sections of an object: prints "text rodata data" (eh_frame left out)
    LC_ALL=C readelf -SW "$1" | sed 's/\[ */[/' | awk '
      /^ *\[[0-9]+\]/ { n=$2; sz=strtonum("0x"$6); fl=($8 ~ /^[WAXMSILGTExOop]+$/) ? $8 : ""
        if (index(fl,"A")==0) next
        if (n ~ /^\.text/ || n == "m_fn") t+=sz; else if (n ~ /^\.rodata/) r+=sz; else if (n ~ /^\.(data|bss)/) d+=sz }
      END { print t+0, r+0, d+0 }'
}
echo -e "file\tn_regs\tn_sten\tc_bytes\tc_O1\tc_O2\tc_Os\tv3_bytes\tv3_O1\tv3_O2\tv3_Os"
for f in "$@"; do
    b=$(echo "${f%.modal}" | tr / _); row="$f"
    for r in 1 0; do
        if MODAL_REGS=$r $V2 -b native --target x86_64-linux -o "$W/$b.elf$r" "$f" >/dev/null 2>&1; then
            row+="\t$(stat -c %s "$W/$b.elf$r")"; else row+="\t-"; fi
    done
    if $V2 -b c -o "$W/$b.c" "$f" >/dev/null 2>&1; then
        row+="\t$(stat -c %s "$W/$b.c")"
        for o in O1 O2 Os; do
            if $CC -$o -w -c "$W/$b.c" -o "$W/$b.c.$o.o" 2>/dev/null; then
                set -- $(objsize "$W/$b.c.$o.o"); row+="\t$1/$2/$3"; else row+="\t-"; fi
        done
    else row+="\t-\t-\t-\t-"; fi
    if $V3 --emit-c "$f" > "$W/$b.v3.c" 2>/dev/null && [ -s "$W/$b.v3.c" ]; then
        row+="\t$(stat -c %s "$W/$b.v3.c")"
        for o in O1 O2 Os; do
            if $CC -$o -w -c "$W/$b.v3.c" -o "$W/$b.v3.$o.o" 2>/dev/null; then
                set -- $(objsize "$W/$b.v3.$o.o"); row+="\t$1/$2/$3"; else row+="\t-"; fi
        done
    else row+="\t-\t-\t-\t-"; fi
    echo -e "$row"
done
