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
#
# --audit compares the report one section at a time (they are 9, in v2's order), and sorts a file by
# the sections that differ:
#   same        every section is the same;
#   different   dependencies, effects each domain brings in, or boundaries differ, or the text around
#               the sections: these v3 makes from what the check knows, and they must be the same;
#   optimizer   only sections made of the final MIR differ (not reached, run only, can stop, writes,
#               recursion): v2 inlines, folds calls with known arguments and unrolls loops before they
#               are counted, and v3's lowering does not yet (docs/v3.md, `--audit`);
#   field-use   only "fields with no bytes" differs: v2 leaves out a field nothing reads, from the
#               tokens of the program (sema/layout.c layout_field_use), and v3 keeps every field.
# optimizer and field-use files are listed with -v; only "different" fails the gate.
V3=${V3:-./modal3}
ORACLE_DIR=${ORACLE_DIR:+$ORACLE_DIR/sig} # (a folder of its own in the one given: another gate has another oracle)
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
# v2 prints the name of a function literal in a "through '...'" reason from a token that is gone with
# the literal's body (check.c sema_effect_reason lacks the "a function literal" case pw_source has):
# what it prints is not defined, so these files are counted apart, not compared.
# captures.modal: v2 names a literal given to a generic by a stray token («function )», «function u64»).
# fold_kinds.modal: the same («function 0»), and the literal of digits is listed twice, checked again
# for the value the compiler computes.
KNOWN_V2_BUG=" examples/run/closures.modal examples/run/captures.modal examples/run/fold_kinds.modal "
# the audit report as "section number|line", the "ok:" line and what comes before "== audit" dropped
audit_secs() { awk '/^== audit/ {on = 1; next} on && /^ok: / {next} on && /^[^ ]/ {n++} on {print n "|" $0}' "$1" | sed -e "s|$PWD|PWD|g"; }
covered=0 same=0 out=0 known=0 diffs=() opt=() fld=() uns=()
for f in "${files[@]}"; do
    cat=$(timeout 60 "$V3" --check --classify "$f" 2>/dev/null | tail -1)
    [ "$cat" != "-" ] && [ -n "$cat" ] && { out=$((out + 1)); continue; }
    MODAL_STD=$PWD/std timeout 30 "$ORACLE" $mode "$f" >"$tmp/o.out" 2>/dev/null; s2=$?
    [ $s2 -ne 0 ] && continue # a rejected program has no contract
    case "$KNOWN_V2_BUG" in *" $f "*) known=$((known + 1)); continue;; esac
    covered=$((covered + 1))
    timeout 60 "$V3" $mode "$f" >"$tmp/v3.out" 2>"$tmp/v3.err"; s3=$?
    if [ "$mode" == "--audit" ]; then
        # the audit reads the final MIR: a program the lowering does not take yet (run_diff's
        # "unsupported", status 78) has none, and is counted apart
        if [ $s3 -eq 78 ] && grep -q '^modal3: unsupported: ' "$tmp/v3.err"; then uns+=("$f"); continue; fi
        audit_secs "$tmp/o.out" >"$tmp/o.sec"; audit_secs "$tmp/v3.out" >"$tmp/v3.sec"
        if cmp -s "$tmp/o.sec" "$tmp/v3.sec"; then same=$((same + 1)); continue; fi
        bad=""
        for n in 1 2 3 4 5 6 7 8 9; do
            cmp -s <(grep -a "^$n|" "$tmp/o.sec") <(grep -a "^$n|" "$tmp/v3.sec") || bad="$bad $n"
        done
        if [ -z "$bad" ]; then bad=" 0"; fi # (the text outside the sections)
        case "$bad" in
        *" 0"* | *" 1"* | *" 2"* | *" 6"*) diffs+=("$f: sections$bad: $(diff <(cat "$tmp/o.sec") <(cat "$tmp/v3.sec") | grep -a -m1 '^[<>]')");;
        *" 3"* | *" 4"* | *" 5"* | *" 7"* | *" 9"*) opt+=("$f: sections$bad");;
        *) fld+=("$f");;
        esac
        continue
    fi
    if [ "$(body "$tmp/o.out")" == "$(body "$tmp/v3.out")" ]; then
        same=$((same + 1))
    else
        diffs+=("$f: $(diff <(body "$tmp/o.out") <(body "$tmp/v3.out") | grep -a -m1 '^[<>]')")
    fi
done
echo "sig_diff $mode: ${#files[@]} files: $covered covered ($same same, ${#diffs[@]} different), $out out, $known known v2 bug"
if [ "$mode" == "--audit" ]; then
    echo "  of the $((covered - same - ${#diffs[@]})) that are not the same: ${#opt[@]} optimizer (v3 does not inline or fold calls yet), ${#fld[@]} field-use (v3 has no field-use facts), ${#uns[@]} unsupported by the lowering"
    [ $verbose -eq 1 ] && { for d in "${opt[@]}"; do echo "  OPTIMIZER $d"; done; for d in "${fld[@]}"; do echo "  FIELD-USE $d"; done; for d in "${uns[@]}"; do echo "  UNSUPPORTED $d"; done; }
fi
[ $verbose -eq 1 ] && for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ ${#diffs[@]} -eq 0 ]
