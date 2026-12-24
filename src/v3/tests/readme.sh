#!/bin/bash
# readme.sh: the programs of README.md are what it says they are. Each ```modal block is run by v2 (C and
# native) and by v3, and what it prints must be the ```saida block after it; a ```contrato block is what
# `--sig` says of the program's functions, in both.
# (from the root, after `make modal v3`; exits 1 if one is different)
export MODAL_STD=${MODAL_STD:-$PWD/std}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
awk -v dir="$tmp" '
    /^```(modal|saida|contrato)$/ { kind = substr($0, 4); n += kind == "modal"; file = dir "/" n "." kind; printf "" > file; next }
    /^```/ { file = ""; next }
    file { print > file }' README.md
bad=0 ran=0
for p in "$tmp"/*.modal; do
    e=${p%.modal}
    [ -f "$e.saida" ] || { echo "README.md: program $(basename "$e") says no output"; bad=1; continue; }
    for how in "./modal --run" "./modal --backend native --run" "./modal3 --run" "./modal3 --backend c --run"; do
        ran=$((ran + 1))
        $how "$p" > "$e.out" 2>&1 || { echo "README.md: program $(basename "$e") failed ($how)"; bad=1; }
        cmp -s "$e.out" "$e.saida" || { echo "README.md: program $(basename "$e") prints something else ($how)"; diff "$e.saida" "$e.out"; bad=1; }
    done
    [ -f "$e.contrato" ] || continue
    for bin in ./modal ./modal3; do
        ran=$((ran + 1))
        $bin --sig "$p" | sed -n "\|^== functions: $p|,/^\$/p" | sed -e 1d -e '/^$/d' -e "s|$(basename "$p")|programa.modal|" > "$e.sig"
        cmp -s "$e.sig" "$e.contrato" || { echo "README.md: the contract of program $(basename "$e") is another ($bin)"; diff "$e.contrato" "$e.sig"; bad=1; }
    done
done
echo "readme: $(ls "$tmp"/*.modal | wc -l) programs, $ran checks, $([ $bad = 0 ] && echo all as written || echo NOT as written)"
exit $bad
