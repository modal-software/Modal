#!/bin/bash
# the messages of the bodies checked in 1 process against those of 4 processes with a quarter each
f=$1; export MODAL_STD=$PWD/std
one=$(TEAR_SPLIT=0/1 timeout 10 ./modal3 --check "$f" 2>&1 | grep -a '^error' | sort -u)
four=$(for k in 0 1 2 3; do TEAR_SPLIT=$k/4 timeout 10 ./modal3 --check "$f" 2>&1 | grep -a '^error'; done | sort -u)
n=$(printf '%s' "$one" | grep -c .)
[ "$one" = "$four" ] && echo "same $n $f" || { echo "DIFF $n $f"; diff <(echo "$one") <(echo "$four") | head -4 | sed 's/^/    /'; }
