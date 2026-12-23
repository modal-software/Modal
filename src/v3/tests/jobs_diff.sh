#!/bin/bash
# jobs_diff.sh REF: the C and the contract (--sig) that v3 writes are the same with 1 worker, with 4
# and with 4 whose order is drawn (TEAR_JITTER, which also has every file scanned and parsed in small
# pieces), and the same as what the binary REF writes, for every program of the tree.
# (from the root, after `make v3`; REF: a modal3 built before the change that is being checked)
ref=${1:?a modal3 to compare with}
export V3=${V3:-./modal3}
export MODAL_STD=$PWD/std ref
one() {
    f=$1
    want=$(timeout 5 "$ref" --emit-c "$f" 2>&1; echo "status $?")
    sig=$(timeout 5 "$ref" --sig "$f" 2>&1; echo "status $?")
    case $want in *"status 124") echo "too long for this check: $f"; return ;; esac
    for cfg in "1 -" "4 -" "4 1" "4 2"; do
        set -- $cfg
        got=$( [ "$2" = - ] || export TEAR_JITTER=$2; MODAL_JOBS=$1 timeout 20 "$V3" --emit-c "$f" 2>&1; echo "status $?")
        gsig=$( [ "$2" = - ] || export TEAR_JITTER=$2; MODAL_JOBS=$1 timeout 20 "$V3" --sig "$f" 2>&1; echo "status $?")
        [ "$gsig" = "$sig" ] || { echo "DIFF $f (--sig, workers $1, jitter $2)"; return; }
        [ "$got" = "$want" ] || { echo "DIFF $f (workers $1, jitter $2)"; return; }
    done
    echo "same"
}
export -f one
all=$(find examples src/v3/tests/programs src/v3/tests/jobs src/v2/tests -name '*.modal' | xargs -P 3 -I{} bash -c 'one {}' | sort)
grep -v ^DIFF <<<"$all" | uniq -c
bad=$(grep -c ^DIFF <<<"$all")
echo "$bad different"
grep ^DIFF <<<"$all" | head -20 # (the first ones: the count above is of all)
[ "$bad" = 0 ]
