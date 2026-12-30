#!/bin/sh
# deliver.sh SHUTTLE FILE...: every program delivered as an executable (--out) says and answers what it does when run from memory. Prints the bytes of each.
x=$1; shift; t=$(mktemp -d); bad=0; n=0
for f; do
    "$x" --out "$t/x" "$f" 2>/dev/null || { echo "      - $f: not compiled"; continue; }
    "$x" "$f" >"$t/o1" 2>"$t/e1"; a=$?; "$t/x" >"$t/o2" 2>"$t/e2"; b=$?; n=$((n + 1))
    if [ $a = $b ] && cmp -s "$t/o1" "$t/o2" && cmp -s "$t/e1" "$t/e2"; then echo "$(stat -c %s "$t/x") $f"; else echo "DIFFERENT $f: $a $b"; bad=1; fi
done
echo "$n delivered"; rm -r "$t"; exit $bad
