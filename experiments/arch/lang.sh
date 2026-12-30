#!/usr/bin/env bash
# lang.sh [TREE]: links lang.c with the engine, the MIR and the memory regions of modal3 and nothing
# else, and runs fib(35) of a language that is not Modal; the same program goes through the C backend too.
set -eu
here=$(cd "$(dirname "$0")" && pwd); tree=${1:-$here/../..}; w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
cd "$tree"
lib="src/tear/tear.c src/v3/base/region.c src/v3/base/blocks.c src/v3/base/out.c src/v3/base/ptime.c
     src/v3/mir/mir.c src/v3/mir/fold.c src/v3/mir/ssa.c src/v3/mir/regs.c src/v3/mir/x64.c src/v3/mir/cut.c
     src/v3/mir/stencil.c src/v3/mir/vm.c src/v3/mir/interp.c src/v3/mir/emit_c.c"
for f in $lib; do gcc -O2 -std=c17 -I src -D_GNU_SOURCE -c "$f" -o "$w/$(basename "$f").o" & done; wait
gcc -O2 -Wall -I src -D_GNU_SOURCE "$here/lang.c" "$w"/*.o -static -o "$w/lang"
echo "library: $(cat $lib $(echo $lib | tr ' ' '\n' | sed 's/c$/h/' | xargs ls 2>/dev/null) src/v3/defs/mir.def | wc -l) lines, client: $(wc -l < "$here/lang.c") lines"
size "$w/lang" | awk 'NR==2 {print "text of the whole static program:", $1, "bytes"}'
p='(def fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))
(def fact (n) (if (< n 2) 1 (* n (fact (- n 1)))))
(def main () (+ (print (fib 35)) (print (fact 20))))'
time "$w/lang" "$p"
"$w/lang" "$p" c > "$w/p.c" && gcc -w -O1 "$w/p.c" -o "$w/p" && "$w/p"
