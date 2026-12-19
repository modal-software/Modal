#!/bin/bash
# sig_diff.sh: v3's `--sig` and `--audit` against v2's, whole (effects, errors and kinds included).
#
#   src/v3/tests/sig_diff.sh [-v] [--audit] [files...]     (from the repository root, after `make v3`)
#
# Same classification as check_diff.sh (`modal3 --check --classify`: "-" is covered). For a covered file
# that v2 accepts (`./modal --sig FILE` status 0), the whole stdout of `modal3 --sig FILE` must be the
# same as v2's, lines up to the "ok:" summary. With --audit the same for `--audit` (the "== audit" part).
# ORACLE_DIR (default /tmp/modal3-sig-oracle) holds a copy of the v2 binary, rebuilt when src/v2 is newer.
# Prints "sig_diff: N files: C covered (S same, D different), O out"; exits 1 if D is not 0.
V3=${V3:-./modal3}
ORACLE_DIR=${ORACLE_DIR:-/tmp/modal3-sig-oracle}
ORACLE=$ORACLE_DIR/modal
verbose=0 mode=--sig
while [ $# -gt 0 ]; do
    case "$1" in -v) verbose=1; shift;; --audit) mode=--audit; shift;; *) break;; esac
done
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)
if [ ! -x "$ORACLE" ] || [ -n "$(find src/v2 -newer "$ORACLE" -name '*.[ch]' | head -1)" ]; then
    mkdir -p "$ORACLE_DIR" && cp ./modal "$ORACLE" || exit 2
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
# (what the program prints while it is compiled comes before the first "== " line: not the contract)
body() { sed -n -e '/^== /,$p' "$1" | grep -a -v '^ok: ' | sed -e "s|$PWD|PWD|g"; }
covered=0 same=0 out=0 diffs=()
for f in "${files[@]}"; do
    cat=$(timeout 60 "$V3" --check --classify "$f" 2>/dev/null | tail -1)
    [ "$cat" != "-" ] && [ -n "$cat" ] && { out=$((out + 1)); continue; }
    MODAL_STD=$PWD/std timeout 30 "$ORACLE" $mode "$f" >"$tmp/o.out" 2>/dev/null; s2=$?
    [ $s2 -ne 0 ] && continue # a rejected program has no contract
    covered=$((covered + 1))
    timeout 60 "$V3" $mode "$f" >"$tmp/v3.out" 2>/dev/null
    if [ "$(body "$tmp/o.out")" == "$(body "$tmp/v3.out")" ]; then
        same=$((same + 1))
    else
        diffs+=("$f: $(diff <(body "$tmp/o.out") <(body "$tmp/v3.out") | grep -a -m1 '^[<>]')")
    fi
done
echo "sig_diff $mode: ${#files[@]} files: $covered covered ($same same, ${#diffs[@]} different), $out out"
[ $verbose -eq 1 ] && for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ ${#diffs[@]} -eq 0 ]
