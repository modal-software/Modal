#!/bin/bash
# ast_diff.sh: the v3 parser against the v2 oracle on every examples/**/*.modal.
#
#   src/v3/tests/ast_diff.sh [-v] [files...]     (from the repository root, after `make v3`)
#
# v2's `--ast` prints the tree after its checker has rewritten it (it adds `site` nodes and the
# `out` of a print, fills in defaults, drops a `= {}`), so it is not a parse tree. The oracle is
# therefore a copy of v2 built in $ORACLE_DIR with one hook (the HOOK below): right after a file is
# parsed, it prints that tree and how many errors the parse had. The sources of src/v2 are not
# touched; the copy is rebuilt when src/v2 is newer than it.
#
# For each file F, v3's `--ast F` (status, first error line, tree) against the oracle's parse of F:
#   - the trees must be equal (after an error too: both recover the same way);
#   - v3 rejects F exactly when the parse had errors, with status 1, and its first error is on the
#     same line as the oracle's. (The message text may differ: v3's say what to write instead.)
# Prints the counts and the differences; exits 1 if there is any.
V3=${V3:-./modal3}
ORACLE_DIR=${ORACLE_DIR:+$ORACLE_DIR/ast} # (a folder of its own in the one given: another gate has another oracle)
ORACLE_DIR=${ORACLE_DIR:-/tmp/modal3-oracle}
ORACLE=$ORACLE_DIR/modal
verbose=0
[ "$1" = "-v" ] && { verbose=1; shift; }
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)

HOOK='    if (getenv("MODAL_AST_AFTER_PARSE"))
    {
        printf("== parsed: %s errors %d\n", u->path, u->errors);
        ast.print(u);
        printf("== end\n");
        fflush(stdout);
    }'

build_oracle() {
    local src=$ORACLE_DIR/tree
    rm -rf "$ORACLE_DIR"; mkdir -p "$src"
    cp -a src makefile "$src"/ # (-a: the stencil headers stay newer than their sources)
    printf '%s\n' "$HOOK" >"$ORACLE_DIR/hook.c"
    awk -v hook="$ORACLE_DIR/hook.c" '{ print } /u->root = parse_program\(&parser\);/ { while ((getline l < hook) > 0) print l }' \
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
same=0 reject=0 diffs=()

# the first error's line, for file $1 in stderr file $2
first_error_line() {
    grep -a -m1 -F "error [$1:" "$2" | sed -e 's/^[^[]*\[[^:]*:\([0-9]*\):.*$/\1/'
}

for f in "${files[@]}"; do
    MODAL_STD=$PWD/std MODAL_AST_AFTER_PARSE=1 timeout 10 "$ORACLE" --ast --eager "$f" \
        >"$tmp/o.out" 2>"$tmp/o.err"
    # the oracle's parse of F: the lines between `== parsed: F errors N` and the next `== end`
    n2=$(awk -v h="== parsed: $f errors " 'index($0, h) == 1 { print substr($0, length(h) + 1); exit }' "$tmp/o.out")
    awk -v h="== parsed: $f errors " 'index($0, h) == 1 { on = 1; next } /^== end$/ { if (on) exit } on' \
        "$tmp/o.out" >"$tmp/o.ast"
    timeout 60 "$V3" --ast "$f" >"$tmp/v3.out" 2>"$tmp/v3.err"; s3=$?
    sed -e '1d' -e '$d' "$tmp/v3.out" >"$tmp/v3.ast" # without the `== ast:` header and the closing blank line
    if [ -z "$n2" ]; then
        diffs+=("$f: the oracle did not parse it")
        continue
    fi
    why=
    if ! diff -q "$tmp/o.ast" "$tmp/v3.ast" >/dev/null; then
        why="the trees differ ($(diff "$tmp/o.ast" "$tmp/v3.ast" | grep -c '^[<>]') lines)"
    elif [ "$n2" -gt 0 ] && [ $s3 -ne 1 ]; then
        why="the parse has $n2 errors, v3 status $s3"
    elif [ "$n2" -eq 0 ] && [ $s3 -ne 0 ]; then
        why="v2 parses it, v3 status $s3"
    elif [ "$n2" -gt 0 ] && [ "$(first_error_line "$f" "$tmp/o.err")" != "$(first_error_line "$f" "$tmp/v3.err")" ]; then
        why="first error: v2 line $(first_error_line "$f" "$tmp/o.err"), v3 line $(first_error_line "$f" "$tmp/v3.err")"
    fi
    if [ -n "$why" ]; then
        diffs+=("$f: $why")
        [ $verbose -eq 1 ] && diff "$tmp/o.ast" "$tmp/v3.ast" | head -10
    elif [ "$n2" -gt 0 ]; then
        reject=$((reject + 1))
    else
        same=$((same + 1))
    fi
done

echo "ast_diff: ${#files[@]} files: $same same tree, $reject same rejection (and tree), ${#diffs[@]} different"
for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ ${#diffs[@]} -eq 0 ]
