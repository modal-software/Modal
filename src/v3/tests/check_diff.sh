#!/bin/bash
# check_diff.sh: v3's check of bodies against the v2 oracle on every examples/**/*.modal.
#
#   src/v3/tests/check_diff.sh [-v] [--settle] [files...]     (from the repository root, after `make v3`)
#
# The oracle is a copy of v2 built in $ORACLE_DIR with one hook (the HOOK below): in link_modules,
# once every body of every unit is checked and before the facts over the call graph (effects,
# error sets, writes, views) are settled, it prints the contract (`--sig`) and exits with 1 if any
# unit had errors, 0 otherwise. src/v2 is not touched; the copy is rebuilt when src/v2 is newer.
# (Without --settle v3 runs with MODAL3_STOP_BEFORE_SETTLE=1: it skips those passes too.)
# With --settle the hook is a second one, after the passes over the whole program (sema_errors_finish,
# sema_forks_finish, sema_views_finish, build_limits): the oracle's reports are then everything
# v2's check says (it runs without the cache, so the cards of sema_cards_* are not in play).
#
# Every example is classified from the v3 tree (`modal3 --check --classify`): "covered" when it
# holds nothing that stage 3a leaves out (docs/v3.md §7), "out" otherwise, by the first category
# of check.h's list. For a covered one, with F the file:
#   `modal3 --check --warn F` against the oracle's `--warn` run: both accept (status 0), or both
#   reject (status 1) with the first error at the same place (ALL=1: every report, kind and place,
#   sorted, the same);
#   if both accept, the signature lines of `modal3 --sig F` against the oracle's `--sig`, without
#   the `effects:` and `errors:` lines and without what follows a signature after two spaces (its
#   kind: stage 3e).
# An out example is still run: where v2 accepts and v3 rejects, that is a warning, not a failure.
# Prints "N files: C covered (A same accept, R same rejection, D different), O out (by category)";
# exits 1 if D is not 0.
V3=${V3:-./modal3}
ORACLE_DIR=${ORACLE_DIR:+$ORACLE_DIR/check} # (a folder of its own in the one given: another gate has another oracle)
ORACLE_DIR=${ORACLE_DIR:-/tmp/modal3-check-oracle}
ORACLE=$ORACLE_DIR/modal
verbose=0 settle=0
[ "$1" = "-v" ] && { verbose=1; shift; }
[ "$1" = "--settle" ] && { settle=1; shift; }
[ "$1" = "-v" ] && { verbose=1; shift; }
[ $settle -eq 1 ] && ORACLE=$ORACLE_DIR/modal-settle # one binary for each stop, side by side
# without --settle v3 stops where the oracle does: before the passes over the whole program
[ $settle -eq 0 ] && export MODAL3_STOP_BEFORE_SETTLE=1
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)

HOOK='    if (getenv("MODAL_STOP_AFTER_CHECK"))
    {
        /* the stop of the oracle: see the header of check_diff.sh */
        fflush(stderr);
        if (getenv("MODAL_SIG"))
        {
            contract_print();
        }
        printf("== end sig\n");
        fflush(stdout);
        exit(cx.errors > 0 ? 1 : 0);
    }'

build_oracle() {
    local src=$ORACLE_DIR/tree-$$
    rm -f "$ORACLE"; mkdir -p "$src"
    cp -a src makefile "$src"/ # (-a: the stencil headers stay newer than their sources)
    printf '%s\n' "$HOOK" >"$src/hook.c"
    local anchor='^    cache_note_begin[(]NULL, CACHE_BODIES[)];$' after=0
    [ $settle -eq 1 ] && { anchor='^    build_limits[(][)]; '; after=1; }
    awk -v hook="$src/hook.c" -v anchor="$anchor" -v after=$after '$0 ~ anchor && !done { if (after) print; while ((getline l < hook) > 0) print l; done = 1; if (after) next } { print }' \
        src/v2/compiler/sema/module.c >"$src/src/v2/compiler/sema/module.c"
    sed -i '1i #include <stdlib.h>\n#include <stdio.h>' "$src/src/v2/compiler/sema/module.c"
    (cd "$src" && make modal CFLAGS='-O1 -std=c17 -I src -D_GNU_SOURCE -w' LDFLAGS= >/dev/null 2>&1) \
        && mv "$src/modal" "$ORACLE" || { echo "cannot build the oracle in $ORACLE_DIR" >&2; exit 2; }
    rm -rf "$src"
}
if [ ! -x "$ORACLE" ] || [ -n "$(find src/v2 -newer "$ORACLE" -name '*.[ch]' | head -1)" ]; then
    build_oracle
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
accept=0 reject=0 diffs=() warns=() outs=()

first_line() {
    grep -a -m1 "^$1 \[" "$2" | sed -e 's/^[^[]*\[\(.*\):\([0-9]*\):[0-9]*\].*$/\1:\2/'
}
all_lines() {
    grep -a "^\(error\|warning\) \[" "$1" | sed -e 's/^\([a-z]*\) \[\(.*\):\([0-9]*\):[0-9]*\].*$/\1 \2:\3/' | sort
}
# the contract's lines up to the marker, effects and errors lines out, kinds cut off (and the lines
# that say why a kind is what it is, indented deeper than a signature)
sig_lines() {
    sed -n -e '/^== /,$p' "$1" | sed -e '/^== end sig$/,$d' | grep -a -v '^ *\(effects\|errors\):' | grep -a -v '^    ' |
        sed -e 's/\([^ ]\)  .*$/\1/'
}

covered=0 out=0
for f in "${files[@]}"; do
    cat=$(timeout 60 "$V3" --check --classify "$f" 2>"$tmp/c.err" | tail -1)
    isout=0; [ "$cat" != "-" ] && [ -n "$cat" ] && isout=1
    MODAL_STD=$PWD/std MODAL_STOP_AFTER_CHECK=1 timeout 20 "$ORACLE" --warn --eager "$f" \
        >"$tmp/o.out" 2>"$tmp/o.err"; s2=$?
    timeout 60 "$V3" --check --warn "$f" >"$tmp/v3.out" 2>"$tmp/v3.err"; s3=$?
    why=
    if [ $s2 -ne $s3 ]; then
        why="v2 status $s2, v3 status $s3"
    elif [ $s2 -ne 0 ] && [ -z "$ALL" ] && [ "$(first_line error "$tmp/o.err")" != "$(first_line error "$tmp/v3.err")" ]; then
        why="first error: v2 $(first_line error "$tmp/o.err"), v3 $(first_line error "$tmp/v3.err")"
    elif [ -n "$ALL" ] && [ "$(all_lines "$tmp/o.err")" != "$(all_lines "$tmp/v3.err")" ]; then
        why="the reports differ: v2 $(all_lines "$tmp/o.err" | tr '\n' ' ') / v3 $(all_lines "$tmp/v3.err" | tr '\n' ' ')"
    elif [ $s2 -eq 0 ]; then
        MODAL_STD=$PWD/std MODAL_STOP_AFTER_CHECK=1 MODAL_SIG=1 timeout 20 "$ORACLE" --warn --eager "$f" \
            >"$tmp/o.sig" 2>/dev/null
        MODAL3_SIG_MARK=1 timeout 60 "$V3" --sig "$f" >"$tmp/v3.sig" 2>/dev/null
        if [ "$(sig_lines "$tmp/o.sig")" != "$(sig_lines "$tmp/v3.sig")" ]; then
            why="signatures: $(diff <(sig_lines "$tmp/o.sig") <(sig_lines "$tmp/v3.sig") | grep -a -m1 '^[<>]')"
        fi
    fi
    if [ $isout -eq 1 ]; then
        out=$((out + 1))
        first=${cat%% *}; outs+=("$first")
        [ -n "$why" ] && [ $s2 -eq 0 ] && [ $s3 -ne 0 ] && warns+=("$f [$cat]: $why")
        [ $verbose -eq 1 ] && [ -n "$why" ] && echo "  out $f [$cat]: $why"
        continue
    fi
    covered=$((covered + 1))
    if [ -n "$why" ]; then
        diffs+=("$f: $why")
    elif [ $s2 -ne 0 ]; then
        reject=$((reject + 1))
    else
        accept=$((accept + 1))
    fi
done

bycat=$(printf '%s\n' "${outs[@]}" | sort | uniq -c | awk 'NF { printf "%s%s %d", sep, $2, $1; sep = ", " }')
echo "check_diff: ${#files[@]} files: $covered covered ($accept same accept, $reject same rejection, ${#diffs[@]} different), $out out (${bycat:-none})"
for d in "${diffs[@]}"; do echo "  DIFF $d"; done
for w in "${warns[@]}"; do echo "  WARN $w"; done
[ ${#diffs[@]} -eq 0 ]
