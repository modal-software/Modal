#!/bin/bash
# cut_run_diff.sh [FILE...]: a program run by the cut (--run: machine code made in memory) does what it
# does when a C compiler makes it (--run --backend c, the reference): the same output, the same error output, the
# same status. The cut is made with 1 worker, with 4, and with 4 in a drawn order (TEAR_JITTER).
# (from the root, after `make v3`; a program that the lowering does not cover is counted apart)
export V3=${V3:-./modal3} MODAL_STD=${MODAL_STD:-$PWD/std}
[ -x "$V3" ] || { echo "no compiler at $V3"; exit 2; }
one() {
    f=$1 t=$(mktemp -d)
    timeout 60 "$V3" --backend c --run "$f" >"$t/c.out" 2>"$t/c.err" </dev/null; c=$?
    if grep -a -q '^modal3: unsupported\|^error \[' "$t/c.err"; then
        echo "not run (refused by the compiler)"; rm -rf "$t"; return
    fi
    [ $c = 124 ] && { echo "too long for this check: $f"; rm -rf "$t"; return; }
    r=same
    for cfg in "1 -" "4 -" "4 1" "4 2"; do
        set -- $cfg
        ( [ "$2" = - ] || export TEAR_JITTER=$2; MODAL_JOBS=$1 timeout 60 "$V3" --run "$f" >"$t/n.out" 2>"$t/n.err" </dev/null ); n=$?
        [ $n = $c ] || { r="DIFF $f (workers $1, jitter $2): status $c, cut $n: $(head -c 200 "$t/n.err" | tr '\n' '|')"; break; }
        cmp -s "$t/c.out" "$t/n.out" || { r="DIFF $f (workers $1, jitter $2): output"; break; }
        cmp -s "$t/c.err" "$t/n.err" || { r="DIFF $f (workers $1, jitter $2): error output: $(diff "$t/c.err" "$t/n.err" | head -3 | tr '\n' '|')"; break; }
    done
    echo "$r"; rm -rf "$t"
}
export -f one
if [ $# -gt 0 ]; then files=("$@"); else
    mapfile -t files < <(find examples src/v3/tests/programs src/v3/tests/jobs src/v2/tests -name '*.modal' | sort)
fi
all=$(printf '%s\n' "${files[@]}" | xargs -P 4 -I{} bash -c 'one {}' | sort)
grep -v ^DIFF <<<"$all" | uniq -c
bad=$(grep -c ^DIFF <<<"$all")
echo "$bad different"
grep ^DIFF <<<"$all" | head -20
grep -q ^same <<<"$all" || { echo "nothing was compared"; exit 2; }
[ "$bad" = 0 ]
