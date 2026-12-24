#!/bin/bash
# run_diff.sh: what v3 runs against what v2 runs, on every examples/**/*.modal the check covers.
#
#   src/v3/tests/run_diff.sh [-v] [files...]     (from the repository root, after `make v3 modal`)
#
# A file is "covered" when `modal3 --check --classify` says nothing it holds is left out
# (docs/v3.md §7) and the check accepts it. It is "runnable" when v2 accepts it and runs it
# (`./modal --backend c --run`: no `error [` on its error output). For each covered runnable file
# the standard output and the exit status of `modal3 --backend c --run` are compared with v2's. A program
# that stops (a division by zero, an index out of range) has the status v2 gives it, the output
# written before it, and (this is also compared) the message with its place.
#
# "unsupported" is a construct the lowering does not cover yet: `modal3` says so with a
# line `modal3: unsupported: <construct>` on its error output and writes nothing; it counts
# apart, by construct, and is never a difference.
#
# A program of src/v3/tests/programs with a `.expected` beside it is one v2 cannot be asked about (its
# first lines say why): it must be covered, run, exit 0 and print that.
#
# Prints "N covered runnable: S same, D different, U unsupported (by construct)" for the examples,
# and the same for src/v3/tests/programs (written for this gate: the constructs the examples that
# are covered do not reach); exits 1 if either D is not 0.
V3=${V3:-./modal3}
V2=${V2:-./modal}
V3FLAGS=${V3FLAGS:-} # e.g. --no-fold
export MODAL_STD=${MODAL_STD:-$PWD/std}
verbose=0
[ "$1" = "-v" ] && { verbose=1; shift; }
files=("$@")
extra=()
if [ ${#files[@]} -eq 0 ]; then
    mapfile -t files < <(find examples -name '*.modal' | sort)
    mapfile -t extra < <(find src/v3/tests/programs -name '*.modal' | sort)
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failed=0

# A file both backends of v2 treat differently would go here (counted apart, never a difference). None now:
# PERF-13's naming rule is the same in every backend, and v3 follows it.
KNOWN_SPLIT=" "

# run_set LABEL FILE...: compares each covered runnable file, prints one line and the differences
run_set() {
    local label=$1 f own cat s2 s3 why same=0 n=0 diffs=() unsup=() by known=0
    shift
    for f in "$@"; do
        case "$f" in
        *src/v3/tests/programs/*) own=${f%.modal}.expected ;;
        *) own= ;;
        esac
        if [ -z "$own" ] || [ ! -f "$own" ]; then
            cat=$(timeout 60 "$V3" --check --classify "$f" 2>/dev/null | tail -1)
            [ "$cat" != "-" ] && continue
            timeout 60 "$V3" --check "$f" >/dev/null 2>&1 || continue
        fi
        if [ -n "$own" ] && [ -f "$own" ]; then
            cp "$own" "$tmp/o2.out"; : >"$tmp/o2.err"; s2=0
            [ -f "${own%.expected}.stops" ] && cp "${own%.expected}.stops" "$tmp/o2.err" && s2=1
        else
            timeout 60 "$V2" --backend c --run "$f" >"$tmp/o2.out" 2>"$tmp/o2.err"; s2=$?
        fi
        grep -a -q '^error \[' "$tmp/o2.err" && continue
        case "$KNOWN_SPLIT" in *" $f "*) known=$((known + 1)); continue;; esac
        n=$((n + 1))
        timeout 60 "$V3" --backend c --run $V3FLAGS "$f" >"$tmp/o3.out" 2>"$tmp/o3.err"; s3=$?
        why=$(grep -a -m1 '^modal3: unsupported: ' "$tmp/o3.err")
        if [ -n "$why" ]; then
            unsup+=("${why#modal3: unsupported: }")
            [ $verbose -eq 1 ] && echo "  unsupported $f: ${why#modal3: unsupported: }"
        elif [ $s2 -ne $s3 ]; then
            diffs+=("$f: status v2 $s2, v3 $s3")
        elif ! cmp -s "$tmp/o2.out" "$tmp/o3.out"; then
            diffs+=("$f: output differs: $(diff "$tmp/o2.out" "$tmp/o3.out" | head -3 | tr '\n' '|')")
        elif [ $s2 -ne 0 ] && ! cmp -s "$tmp/o2.err" "$tmp/o3.err"; then # (v2's C compiler warns)
            diffs+=("$f: error output differs: $(diff "$tmp/o2.err" "$tmp/o3.err" | head -3 | tr '\n' '|')")
        else
            same=$((same + 1))
            [ $verbose -eq 1 ] && echo "  same $f (status $s2)"
        fi
    done
    by=
    if [ ${#unsup[@]} -gt 0 ]; then
        by=$(printf '%s\n' "${unsup[@]}" | sort | uniq -c |
            awk 'NF { c = $1; $1 = ""; sub(/^ /, ""); printf "%s%s %d", sep, $0, c; sep = ", " }')
    fi
    echo "$label: $n covered runnable: $same same, ${#diffs[@]} different, ${#unsup[@]} unsupported${by:+ ($by)}${known:+$( [ $known -gt 0 ] && echo ", $known known split")}"
    for f in "${diffs[@]}"; do echo "  DIFF $f"; done
    [ ${#diffs[@]} -eq 0 ] || failed=1
}

run_set "run_diff" "${files[@]}"
[ ${#extra[@]} -gt 0 ] && run_set "run_diff (tests/programs)" "${extra[@]}"
exit $failed
