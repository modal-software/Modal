#!/bin/bash
# run_diff.sh: what v3 runs against what v2 runs, on every examples/**/*.modal the check covers.
#
#   src/v3/tests/run_diff.sh [-v] [files...]     (from the repository root, after `make v3 modal`)
#
# A file is "covered" when `modal3 --check --classify` says nothing it holds is left out
# (docs/v3.md §7) and the check accepts it. It is "runnable" when v2 accepts it and runs it
# (`./modal --backend c --run`: no `error [` on its error output). For each covered runnable file
# the standard output and the exit status of `modal3 --run` are compared with v2's. A program that
# stops (a division by zero, an index out of range) has the status v2 gives it, and the output
# written before it.
#
# "unsupported" is a construct the lowering does not cover yet: `modal3 --run` says so with a
# line `modal3: unsupported: <construct>` on its error output and writes nothing; it counts
# apart, by construct, and is never a difference.
#
# Prints "N covered runnable: S same, D different, U unsupported (by construct)"; exits 1 if D is
# not 0.
V3=${V3:-./modal3}
V2=${V2:-./modal}
export MODAL_STD=${MODAL_STD:-$PWD/std}
verbose=0
[ "$1" = "-v" ] && { verbose=1; shift; }
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
same=0 diffs=() unsup=() n=0

for f in "${files[@]}"; do
    cat=$(timeout 60 "$V3" --check --classify "$f" 2>/dev/null | tail -1)
    [ "$cat" != "-" ] && continue
    timeout 60 "$V3" --check "$f" >/dev/null 2>&1 || continue
    timeout 60 "$V2" --backend c --run "$f" >"$tmp/o2.out" 2>"$tmp/o2.err"; s2=$?
    grep -a -q '^error \[' "$tmp/o2.err" && continue
    n=$((n + 1))
    timeout 60 "$V3" --run "$f" >"$tmp/o3.out" 2>"$tmp/o3.err"; s3=$?
    why=$(grep -a -m1 '^modal3: unsupported: ' "$tmp/o3.err")
    if [ -n "$why" ]; then
        unsup+=("${why#modal3: unsupported: }")
        [ $verbose -eq 1 ] && echo "  unsupported $f: ${why#modal3: unsupported: }"
    elif [ $s2 -ne $s3 ]; then
        diffs+=("$f: status v2 $s2, v3 $s3")
    elif ! cmp -s "$tmp/o2.out" "$tmp/o3.out"; then
        diffs+=("$f: output differs: $(diff "$tmp/o2.out" "$tmp/o3.out" | head -3 | tr '\n' '|')")
    else
        same=$((same + 1))
        [ $verbose -eq 1 ] && echo "  same $f (status $s2)"
    fi
done

by=$([ ${#unsup[@]} -gt 0 ] && printf '%s\n' "${unsup[@]}" | sort | uniq -c | awk 'NF { c = $1; $1 = ""; sub(/^ /, ""); printf "%s%s %d", sep, $0, c; sep = ", " }')
echo "run_diff: $n covered runnable: $same same, ${#diffs[@]} different, ${#unsup[@]} unsupported${by:+ ($by)}"
for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ ${#diffs[@]} -eq 0 ]
