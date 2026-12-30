#!/usr/bin/env bash
# snap_check.sh MODAL3 FILE...: --run, the --run that keeps the program, and the kept program give the
# same output, messages and status. What asks for its place in the machine (time, addresses) may differ.
m=$1; shift; w=$(mktemp -d); trap 'rm -rf "$w"' EXIT; export MODAL_STD=${MODAL_STD:-std}
one() {
    m=$1 w=$2 f=$3 n=$(echo "$3" | tr / _)
    timeout 20 $m --check "$f" >/dev/null 2>&1 || { echo skip; exit; }
    MODAL3_SNAP=$w/$n.snap timeout 20 $m --run "$f" </dev/null 2>$w/$n.e1 | head -c 1000000 >$w/$n.o1; s1=${PIPESTATUS[0]}
    [ -f $w/$n.snap ] || { echo nosnap; exit; }
    timeout 20 $m --snap $w/$n.snap </dev/null 2>$w/$n.e2 | head -c 1000000 >$w/$n.o2; s2=${PIPESTATUS[0]}
    if [ $s1 = $s2 ] && cmp -s $w/$n.o1 $w/$n.o2 && cmp -s $w/$n.e1 $w/$n.e2; then echo same; else echo "differs $f ($s1 $s2)"; fi
}
export -f one
printf '%s\n' "$@" | xargs -P3 -I{} bash -c 'one "$@"' _ "$m" "$w" {} | sort | uniq -c | sort -rn | head -40
