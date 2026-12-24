#!/bin/bash
# one file: stats line set, then P/O/J programs run in the VM and compared with the unmodified v3
f=$1; o=$2/$(echo "$f" | tr / _); export MODAL_STD=$PWD/std
timeout 10 ./modal3-base --vm "$f" >$o.base 2>$o.ebase; s=$?
if grep -aq 'unsupported\|error \[' $o.ebase || [ $s -ge 124 ]; then echo "skip $f"; exit; fi
TEAR=1 timeout 20 ./modal3 --vm "$f" 2>$o.st >/dev/null
grep -a '^tear' $o.st | sed "s|^|$f |"
for L in P O J; do TEAR_APPLY=$L timeout 20 ./modal3 --vm "$f" >$o.$L 2>$o.e$L; r=$?
 if [ $r = $s ] && cmp -s $o.base $o.$L && cmp -s $o.ebase $o.e$L; then echo "ok $L $f"; else echo "BAD $L $f $s $r"; fi; done
