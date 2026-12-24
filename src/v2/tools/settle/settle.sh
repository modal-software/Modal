#!/bin/sh
# EXP-13: builds the settle.modal.in variants (native backend) and measures them.
#   settle.sh [RUNS]     RUNS runs of every variant (default 5); writes the per-n minimum
# Output in $OUT (default ./out): v<mode>_<class>.bin and run files; summary on stdout.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../../.." && pwd)
MODAL=${MODAL:-$ROOT/modal}
RUNS=${1:-5}
REPS=${REPS:-1}
VARS=${VARS:-"1_0 2_0 0_0 0_1 0_2"}
OUT=${OUT:-$HERE/out}
mkdir -p "$OUT"
for v in $VARS; do
    m=${v%_*}; c=${v#*_}
    sed "s/MODE_/$m/;s/CLASS_/$c/;s/REPS_/$REPS/" "$HERE/settle.modal.in" > "$OUT/v$v.modal"
    "$MODAL" --backend native -o "$OUT/v$v.bin" "$OUT/v$v.modal" > /dev/null
    chmod +x "$OUT/v$v.bin"
    : > "$OUT/v$v.runs"
done
# round robin: a drift of the machine reaches every variant alike
r=0
while [ $r -lt $RUNS ]; do
    for v in $VARS; do
        "$OUT/v$v.bin" | awk -v r=$r '{print r, $0}' >> "$OUT/v$v.runs"
    done
    r=$((r+1))
done
