#!/bin/bash
# ast_diff.sh: the v3 parser against the v2 oracle on every examples/**/*.modal.
#
#   src/v3/tests/ast_diff.sh [-v] [files...]     (from the repository root, after `make && make v3`)
#
# For each file F:
#   - v3 accepts F: its `--ast` output must equal v2's section for F (the lines from `== ast: F` to
#     the next header). v3 does not resolve imports, so v2's `  -> path` after an import is cut.
#   - v3 rejects F: v2 must reject F too (status 1, as v3), and its first error in F must be on the
#     same line as v3's first. (The message text may differ: v3's are written to say what to write.)
# Files v3 accepts but v2 reports an error in (a check error, not a parse one) are listed apart.
# Prints the counts and the list of differences; exits 1 if there is any.
V2=${V2:-./modal}
V3=${V3:-./modal3}
verbose=0
[ "$1" = "-v" ] && { verbose=1; shift; }
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
same=0 reject=0 note=0 diffs=()
notes=()

# v2's section for file $1 out of its output $2, with the import links cut
section() {
    awk -v h="== ast: $1" '
        $0 == h { on = 1; next }
        /^== ast: / { on = 0 }
        /^== (symbols|sig)/ { on = 0 }
        on { print }' "$2" | sed -e '/^ *import /s/  -> .*$//'
}

# the line number of the first `error [F:L:C]` in file $2 for file $1
first_error_line() {
    grep -m1 -F "error [$1:" "$2" | sed -e 's/^[^[]*\[[^:]*:\([0-9]*\):.*$/\1/'
}

for f in "${files[@]}"; do
    timeout 30 "$V2" --ast "$f" >"$tmp/v2.out" 2>"$tmp/v2.err"; s2=$?
    timeout 30 "$V3" --ast "$f" >"$tmp/v3.out" 2>"$tmp/v3.err"; s3=$?
    section "$f" "$tmp/v2.out" >"$tmp/v2.ast"
    { cat "$tmp/v3.out" | sed -e '1d'; } >"$tmp/v3.ast"
    if [ $s3 -ne 0 ]; then
        l2=$(first_error_line "$f" "$tmp/v2.err")
        l3=$(first_error_line "$f" "$tmp/v3.err")
        if [ $s2 -eq $s3 ] && [ -n "$l3" ] && [ "$l2" = "$l3" ]; then
            reject=$((reject + 1))
        else
            diffs+=("$f: v3 rejects (status $s3, line ${l3:-?}), v2 status $s2, first error line ${l2:-none}")
        fi
    elif ! diff -q "$tmp/v2.ast" "$tmp/v3.ast" >/dev/null; then
        diffs+=("$f: the trees differ ($(diff "$tmp/v2.ast" "$tmp/v3.ast" | grep -c '^[<>]') lines)")
        [ $verbose -eq 1 ] && diff "$tmp/v2.ast" "$tmp/v3.ast" | head -10
    else
        same=$((same + 1))
        if [ -n "$(first_error_line "$f" "$tmp/v2.err")" ]; then
            note=$((note + 1)); notes+=("$f: same tree; v2 reports an error in it that is not a parse error")
        fi
    fi
done

total=${#files[@]}
echo "ast_diff: $total files: $same same tree, $reject same rejection, ${#diffs[@]} different"
echo "          ($note of the same-tree files have a check error in v2, which v3 does not look for)"
for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ $verbose -eq 1 ] && for d in "${notes[@]}"; do echo "  note $d"; done
[ ${#diffs[@]} -eq 0 ]
