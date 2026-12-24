#!/bin/bash
# resolve_diff.sh: v3's declaration pass against the v2 oracle on every examples/**/*.modal.
#
#   src/v3/tests/resolve_diff.sh [-v] [files...]     (from the repository root, after `make v3`)
#
# The oracle is a copy of v2 built in $ORACLE_DIR with one hook (the HOOK below): in link_modules,
# once every unit is loaded and declared and the imports and manifests are linked, just before any
# body is checked, it checks the module paths of the top level and exits with 1 if any unit had
# errors, 0 otherwise. src/v2 is not touched; the copy is rebuilt when src/v2 is newer than it.
#
# For each file F: `modal3 --resolve --warn F` against the oracle's `--warn` run. They agree when
#   - both accept (status 0), with the same first warning place (file:line, any unit); or
#   - both reject, with status 1 and the first error at the same place.
# With ALL=1 every report (kind and place, sorted) must be the same, instead of the first.
# Prints "N files: A same accept, R same rejection, D different" and the differences; exits 1 if
# D is not 0.
V3=${V3:-./modal3}
ORACLE_DIR=${ORACLE_DIR:+$ORACLE_DIR/resolve} # (a folder of its own in the one given: another gate has another oracle)
ORACLE_DIR=${ORACLE_DIR:-/tmp/modal3-resolve-oracle}
ORACLE=$ORACLE_DIR/modal
verbose=0
[ "$1" = "-v" ] && { verbose=1; shift; }
files=("$@")
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(find examples -name '*.modal' | sort)

HOOK='    if (getenv("MODAL_STOP_AFTER_DECLARE"))
    {
        /* every unit loaded and declared, imports and manifests linked: the point just before
           the bodies are checked. The module paths of the top level (not of function, method or
           struct bodies) are checked here, as link_modules would do it a moment later: the nodes
           of those bodies are marked, and the runs of the others go to module_check_paths. */
        for (uint32_t hi = 0; hi < cx.nunits; hi++)
        {
            Unit *hu = &cx.units[hi];
            if (hu->broken || !hu->root)
            {
                continue;
            }
            size_t hn = hu->nodes.size;
            uint8_t *skip = calloc(hn + 1, 1);
            NodeId *st = malloc(sizeof(NodeId) * (hn + 1));
            for (NodeId d = NODE(hu, hu->root)->a; d; d = NEXT(hu, d))
            {
                const AstNode *dn = NODE(hu, d);
                if (!(dn->kind == AST_METHOD_DECL || dn->kind == AST_STRUCT_DECL ||
                      dn->kind == AST_TYPEFN_DECL ||
                      (dn->kind == AST_DEFINE && NODE(hu, dn->a)->kind == AST_FN_LIT)))
                {
                    continue;
                }
                size_t sp = 0;
                st[sp++] = d;
                while (sp)
                {
                    NodeId x = st[--sp];
                    const AstNode *xn = NODE(hu, x);
                    skip[x] = 1;
                    NodeId kids[2] = {xn->a, xn->b};
                    for (int k = 0; k < 2; k++)
                    {
                        for (NodeId c = (ast_child_mask[xn->kind] >> k & 1) ? kids[k] : 0; c && c < x;
                             c = NEXT(hu, c))
                        {
                            st[sp++] = c;
                        }
                    }
                }
            }
            for (NodeId i = 1; i < hn;)
            {
                NodeId j = i;
                while (j < hn && !skip[j])
                {
                    j++;
                }
                if (j > i)
                {
                    module_check_paths(hu, i, j);
                }
                i = j + 1;
            }
            free(skip);
            free(st);
        }
        fflush(stdout);
        exit(cx.errors > 0 ? 1 : 0);
    }'

build_oracle() {
    local src=$ORACLE_DIR/tree
    rm -rf "$ORACLE_DIR"; mkdir -p "$src"
    cp -a src makefile "$src"/ # (-a: the stencil headers stay newer than their sources)
    printf '%s\n' "$HOOK" >"$ORACLE_DIR/hook.c"
    awk -v hook="$ORACLE_DIR/hook.c" '/^    build_load\(\);$/ { seen = 1 } { print } seen && /^    link_new_units\(\);$/ { seen = 0; while ((getline l < hook) > 0) print l }' \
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
accept=0 reject=0 diffs=()

# the place (file:line) of the first `error`/`warning` ($1) in stderr file $2: any unit's
first_line() {
    grep -a -m1 "^$1 \[" "$2" | sed -e 's/^[^[]*\[\(.*\):\([0-9]*\):[0-9]*\].*$/\1:\2/'
}

# every report in stderr file $1: kind and place, sorted (v3 reads the clause groups of a name in
# the order they are written, v2 in the order of their types' hash)
all_lines() {
    grep -a "^\(error\|warning\) \[" "$1" | sed -e 's/^\([a-z]*\) \[\(.*\):\([0-9]*\):[0-9]*\].*$/\1 \2:\3/' | sort
}

for f in "${files[@]}"; do
    MODAL_STD=$PWD/std MODAL_STOP_AFTER_DECLARE=1 timeout 10 "$ORACLE" --warn --ast --eager "$f" \
        >"$tmp/o.out" 2>"$tmp/o.err"; s2=$?
    timeout 60 "$V3" --resolve --warn "$f" >"$tmp/v3.out" 2>"$tmp/v3.err"; s3=$?
    why=
    if [ $s2 -ne $s3 ]; then
        why="v2 status $s2, v3 status $s3"
    elif [ $s2 -ne 0 ] && [ -z "$ALL" ] && [ "$(first_line error "$tmp/o.err")" != "$(first_line error "$tmp/v3.err")" ]; then
        why="first error: v2 $(first_line error "$tmp/o.err"), v3 $(first_line error "$tmp/v3.err")"
    elif [ -n "$ALL" ] && [ "$(all_lines "$tmp/o.err")" != "$(all_lines "$tmp/v3.err")" ]; then
        why="the reports differ: v2 $(all_lines "$tmp/o.err" | tr '\n' ' ') / v3 $(all_lines "$tmp/v3.err" | tr '\n' ' ')"
    elif [ -z "$ALL" ] && [ "$(first_line warning "$tmp/o.err")" != "$(first_line warning "$tmp/v3.err")" ]; then
        why="first warning: v2 $(first_line warning "$tmp/o.err"), v3 $(first_line warning "$tmp/v3.err")"
    fi
    if [ -n "$why" ]; then
        diffs+=("$f: $why")
    elif [ $s2 -ne 0 ]; then
        reject=$((reject + 1))
    else
        accept=$((accept + 1))
    fi
done

echo "resolve_diff: ${#files[@]} files: $accept same accept, $reject same rejection, ${#diffs[@]} different"
for d in "${diffs[@]}"; do echo "  DIFF $d"; done
[ ${#diffs[@]} -eq 0 ]
