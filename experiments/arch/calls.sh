#!/usr/bin/env bash
# calls.sh MODAL3: the same three programs under four conventions, and under modal3 --run.
# "pins": the six registers C preserves keep values across a call; "none": no register does.
set -eu
here=$(cd "$(dirname "$0")" && pwd); modal3=${1:-$here/../../modal3}; w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
none="-ffixed-rbp -fcall-used-rbx -fcall-used-r12 -fcall-used-r13 -fcall-used-r14 -fcall-used-r15"
O="-O1 -fno-optimize-sibling-calls -fno-ipa-ra -fno-ipa-cp -fno-ipa-sra"
gcc $O $none -DARGS_MEMORY "$here/calls.c" -o "$w/mem_none" &
gcc $O       -DARGS_MEMORY "$here/calls.c" -o "$w/mem_pins" &
gcc $O $none               "$here/calls.c" -o "$w/reg_none" &
gcc $O                     "$here/calls.c" -o "$w/reg_pins" &
gcc $O $none -fipa-ra      "$here/calls.c" -o "$w/reg_mask" &
wait
for t in "calls 100000000" "nest 30000000" "fib 38"; do
    set -- $t
    echo "== $1 $2"
    for v in mem_none mem_pins reg_none reg_pins reg_mask; do echo "$v $("$w/$v" $1 $2)"; done | awk '{print $2}' | sort | uniq -c
    python3 -I "$here/best.py" 5 "modal3=$modal3 --run $here/$1.modal" \
        "mem_none=$w/mem_none $1 $2" "mem_pins=$w/mem_pins $1 $2" \
        "reg_none=$w/reg_none $1 $2" "reg_pins=$w/reg_pins $1 $2" "reg_mask=$w/reg_mask $1 $2"
done
