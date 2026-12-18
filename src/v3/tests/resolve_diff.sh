#!/bin/bash
# resolve_diff.sh: v3's declaration pass against the v2 oracle on every examples/**/*.modal.
#
#   src/v3/tests/resolve_diff.sh [-v] [files...]     (from the repository root, after `make v3`)
#
# The oracle is a copy of v2 built in $ORACLE_DIR with one hook (the HOOK below): right after
# sema_declare of the file named on the command line, it exits with 1 if the file had errors (the
# parse's too) and 0 otherwise. The sources of src/v2 are not touched; the copy is rebuilt when
# src/v2 is newer than it.
#
# For each file F: `modal3 --resolve --warn F` against the oracle's `--warn` run. They agree when
#   - both accept (status 0), with the same first warning line (if any); or
#   - both reject, with status 1 and the first error on the same line.
# With ALL=1 every report (kind and line, sorted) must be the same, instead of the first error's line.
# A file the two disagree on, and that imports something, is counted apart ("needs module"): its
# declarations may depend on another file, which this pass does not read.
# Prints "N files: A same accept, R same rejection, M needs module, D different" and the
# differences; exits 1 if D is not 0. With -v, also the time of both.
V3=${V3:-./modal3}
ORACLE_DIR=${ORACLE_DIR:-/tmp/modal3-resolve-oracle}
ORACLE=$ORACLE_DIR/modal
verbose=0
[ "$1" = "-v" ] && { verbose=1; shift; }
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)

HOOK='    if (getenv("MODAL_STOP_AFTER_DECLARE") && u->id == 0)
    {
        fflush(stdout);
        exit(u->errors > 0 ? 1 : 0);
    }'

build_oracle() {
    local src=$ORACLE_DIR/tree
    rm -rf "$ORACLE_DIR"; mkdir -p "$src"
    cp -a src makefile "$src"/ # (-a: the stencil headers stay newer than their sources)
    printf '%s\n' "$HOOK" >"$ORACLE_DIR/hook.c"
    awk -v hook="$ORACLE_DIR/hook.c" '{ print } /^    sema_declare\(u\);$/ { while ((getline l < hook) > 0) print l }' \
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
accept=0 reject=0 module=0 diffs=()

# the line of the first `error`/`warning` ($1) of file $2 in stderr file $3
first_line() {
    grep -a -m1 "^$1 \[" "$3" | grep -a -F "[$2:" | head -1 | sed -e 's/^[^[]*\[[^:]*:\([0-9]*\):.*$/\1/'
}

# every report of file $1 in stderr file $2: its kind and line (sorted: v3 reads the clause groups
# of a name in the order they are written, v2 in the order of their types' hash)
all_lines() {
    grep -a "^\(error\|warning\) \[" "$2" | grep -a -F "[$1:" | sed -e 's/^\([a-z]*\) \[[^:]*:\([0-9]*\):.*$/\1 \2/' | sort
}

for f in "${files[@]}"; do
    MODAL_STD=$PWD/std MODAL_STOP_AFTER_DECLARE=1 timeout 10 "$ORACLE" --warn --ast --eager "$f" \
        >"$tmp/o.out" 2>"$tmp/o.err"; s2=$?
    timeout 60 "$V3" --resolve --warn "$f" >"$tmp/v3.out" 2>"$tmp/v3.err"; s3=$?
    why=
    if [ $s2 -ne $s3 ]; then
        why="v2 status $s2, v3 status $s3"
    elif [ $s2 -ne 0 ] && [ -z "$ALL" ] && [ "$(first_line error "$f" "$tmp/o.err")" != "$(first_line error "$f" "$tmp/v3.err")" ]; then
        why="first error: v2 line $(first_line error "$f" "$tmp/o.err"), v3 line $(first_line error "$f" "$tmp/v3.err")"
    elif [ -n "$ALL" ] && [ "$(all_lines "$f" "$tmp/o.err")" != "$(all_lines "$f" "$tmp/v3.err")" ]; then
        why="the reports differ: v2 $(all_lines "$f" "$tmp/o.err" | tr '\n' ' ') / v3 $(all_lines "$f" "$tmp/v3.err" | tr '\n' ' ')"
    elif [ -z "$ALL" ] && [ "$(first_line warning "$f" "$tmp/o.err")" != "$(first_line warning "$f" "$tmp/v3.err")" ]; then
        why="first warning: v2 line $(first_line warning "$f" "$tmp/o.err"), v3 line $(first_line warning "$f" "$tmp/v3.err")"
    fi
    if [ -n "$why" ]; then
        if grep -q 'import' "$f"; then
            module=$((module + 1))
            [ $verbose -eq 1 ] && echo "  NEEDS MODULE $f: $why"
        else
            diffs+=("$f: $why")
        fi
    elif [ $s2 -ne 0 ]; then
        reject=$((reject + 1))
    else
        accept=$((accept + 1))
    fi
done

echo "resolve_diff: ${#files[@]} files: $accept same accept, $reject same rejection, $module needs module, ${#diffs[@]} different"
for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ ${#diffs[@]} -eq 0 ]
