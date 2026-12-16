#!/bin/sh
# Front-end checks for v2. Run from the repository root: `make test_v2`.
BIN=${BIN:-./modal}
EX=./examples
fail=0

check() { # description, command...
    desc=$1
    shift
    if "$@" >/dev/null 2>&1; then
        echo "ok    $desc"
    else
        echo "FAIL  $desc"
        fail=1
    fi
}

expect_output() { # description, pattern, file, flags...
    desc=$1
    pattern=$2
    file=$3
    shift 3
    if $BIN "$@" "$file" 2>&1 | grep -q -- "$pattern"; then
        echo "ok    $desc"
    else
        echo "FAIL  $desc (no match for: $pattern)"
        fail=1
    fi
}

expect_no_output() { # description, pattern, file, flags...: the pattern must not appear
    desc=$1
    pattern=$2
    file=$3
    shift 3
    if $BIN "$@" "$file" 2>&1 | grep -q -- "$pattern"; then
        echo "FAIL  $desc (found: $pattern)"
        fail=1
    else
        echo "ok    $desc"
    fi
}

expect_fail() { # description, file
    if $BIN "$2" >/dev/null 2>&1; then
        echo "FAIL  $1 (expected errors)"
        fail=1
    else
        echo "ok    $1"
    fi
}

check "example program compiles cleanly" $BIN $EX/main.modal
check "valid invocations compile cleanly" $BIN $EX/calls.modal
check "v1 example still parses" $BIN ./examples/add.modal

S="--syms"
expect_output "type-first field is mutable" "field   john_nested_class.my_name .* mut" $EX/main.modal $S
expect_output "a field no other domain uses stays in the domain" "field   john_nested_class.n2 *domain" $EX/main.modal $S
expect_output "a method no other domain uses stays in the domain" "method  john_nested_class.check *domain" $EX/main.modal $S
expect_output "a type another domain uses is public" "struct  john_nested_class *public" $EX/main.modal $S
expect_output "accessor may share the field name" "method  john_nested_class.n1 " $EX/main.modal $S
expect_output "free binding stays in the domain" "method  print_file_name *domain" $EX/main.modal $S
expect_output "config binding" "const   implicit_self *config" $EX/main.modal $S
expect_output "overloads share one name" "john_nested_class.add_oneline .* mut" $EX/main.modal $S
expect_output "one-line method body" "add_oneline.*\[oneline\]" $EX/main.modal --ast
expect_output "function literal binding" "fn () int" $EX/main.modal --ast
expect_output "import alias" "item new as make_john" $EX/main.modal --ast

G="--sig"
expect_output "contract lists opaque types" "^  type john_nested_class" $EX/main.modal $G
expect_output "contract lists config" "^config version = \"0.1.0\"" $EX/main.modal $G
if $BIN --sig $EX/main.modal 2>&1 | grep -q "check\|my_name\|print_file_name"; then
    echo "FAIL  contract leaks private names"
    fail=1
else
    echo "ok    contract holds no private names"
fi

expect_fail "invisible names are rejected" $EX/errors/private.modal
if $BIN $EX/errors/private.modal 2>&1 | grep -q "private.modal:[2-5]:"; then
    echo "FAIL  fields, helpers, bindings and unbound modules of another domain are reachable"
    fail=1
else
    echo "ok    fields, helpers, bindings and unbound modules of another domain are reachable"
fi
expect_output "config is not part of the face" "'implicit_self' is configuration" $EX/errors/private.modal
expect_output "missing member" "has no member 'does_not_exist'" $EX/errors/private.modal
if $BIN $EX/errors/private.modal 2>&1 | grep -q "add_oneline"; then
    echo "FAIL  a face method was rejected"
    fail=1
else
    echo "ok    face method is accepted across domains"
fi
L=$EX/errors/leak.modal
expect_output "member access on a binding: missing module" "leak.modal:5:.*'example' has no member 'secret'" $L
if $BIN $L 2>&1 | grep -q "leak.modal:\(6\|7\|11\|15\|16\):"; then
    echo "FAIL  bindings, aliases and imports in bodies reach any member"
    fail=1
else
    echo "ok    bindings, aliases and imports in bodies reach any member"
fi
expect_output "unresolved path without ./" "leak.modal:21:.*cannot find module" $L
expect_output "bare name is found in a folder above" "leak.modal:24:.*'example' has no member 'secret'" $L
expect_output "unresolved symbol name" "leak.modal:25:.*cannot find module nowhere" $L
if $BIN $L 2>&1 | grep -q "leak.modal:26"; then
    echo "FAIL  std was rejected"
    fail=1
else
    echo "ok    std is the one external root"
fi
expect_output "subfolder is internal to its parent" "domain 'inner' is internal to 'example'" $EX/errors/far/reach.modal
expect_output "unknown config name" "'implict_self' is not a known configuration" $EX/errors/config/mod.modal
expect_output "config value kind" "'nil_return' expects true or false" $EX/errors/config/mod.modal

K=$EX/errors/calls.modal
expect_fail "bad invocations are rejected" $K
expect_output "undeclared function" "calls.modal:28:.*call to undeclared function 'missing_function'" $K
expect_output "wrong argument count" "calls.modal:29:.*'double' takes 1 argument, but 2 are given" $K
expect_output "no overload fits" "calls.modal:30:.*'scale' takes 1 or 2 arguments, but 3 are given" $K
expect_output "undeclared name" "calls.modal:31:.*'unknown_name' is not declared" $K
expect_output "method called as a free function" "calls.modal:32:.*'read' is a member of 'counter', not a free name" $K
expect_output "local used before its declaration" "calls.modal:33:.*undeclared function 'later_local'" $K
expect_output "self method argument count" "calls.modal:40:.*'bump' takes 1 argument, but 0 are given" $K
expect_output "self member missing" "calls.modal:41:.*'counter' has no member 'nothing'" $K
expect_output "bare member without implicit_self" "calls.modal:42:.*write .self.total." $K
expect_output "self outside a method" "calls.modal:47:.*does not declare it" $K
if $BIN $K 2>&1 | grep -q "calls.modal:2[3-6]:\|calls.modal:39:"; then
    echo "FAIL  a valid invocation was rejected"
    fail=1
else
    echo "ok    valid invocations and overloads are accepted"
fi
expect_output "memory is reported" "KB taken from the system at peak" $EX/main.modal --stats

T=$EX/errors/types.modal
expect_fail "type errors are rejected" $T
expect_output "assignment to an immutable field" "types.modal:18:.*'y' is immutable" $T
expect_output "return type mismatch" "types.modal:27:.*.5. should be \[\]u8, as the function declares, but it is int" $T
expect_output "operator on mismatched types" "types.modal:33:.*cannot be applied to u8 and \[\]u8" $T
expect_output "argument type mismatch" "types.modal:34:.*.q. should be u16, but it is u8 (argument 1 of 'wide', parameter 'n')" $T
expect_output "member access on a non-struct" "types.modal:35:.*a value of type u8 has no member 'x'" $T
expect_output "calling a type" "types.modal:37:.*'point' is a type, not a function" $T
expect_output "local declared twice" "types.modal:39:.*'q' is already declared in this block" $T

# code generation: the C backend
expect_output "backend registry lists c" "^  c  " $EX/run/hello.modal --backends
if $BIN --backend nope $EX/run/hello.modal 2>&1 | grep -q "unknown backend 'nope'"; then
    echo "ok    unknown backend is rejected"
else
    echo "FAIL  unknown backend is rejected"
    fail=1
fi
for prog in hello counter context patterns globals literals structs output locals divide same comptime guards primitives loops quotients matching arms arm_edges arm_search arm_consts clauses_nil arrays fields reflect field_use nested module_structs any types generic fields_each bound pipes errors error_stages panics error_sets arena_errors closures functions struct_arrays generic_loop print_errors struct_errors captures len lengths map_fold array_moves array_big array_frames array_results fields_grouped type_vars conditions error_struct stage_values optional type_each compare_widths result_length grouped_mutable arm_return literal_blocks array_methods for_loops array_stages param_defaults byte_stages dyn_arrays stage_calls length_exprs zero_values slices slices_write body_field type_functions generic_pair type_function_uses slice_words vec vec_calls zero_places zero_places_nostd runtime_arrays deep_tail vec_moves bytes_slices type_first_apply error_stage_return nested_structs clause_slices bytes_equal zero_typed struct_equal view_calls equal_unread equal_reprint slice_unread word_arrays; do
    if $BIN --run $EX/run/$prog.modal 2>&1 | cmp -s - $EX/run/$prog.expected; then
        echo "ok    $prog.modal compiles to C and prints the expected output"
    else
        echo "FAIL  $prog.modal compiles to C and prints the expected output"
        fail=1
    fi
done
# A function of another file fills the parameters a call leaves out with its own literals (I6).
for b in c native x86_64; do
    [ $b = x86_64 ] && [ "$(uname -m)" != x86_64 ] && continue
    if $BIN --backend $b --run $EX/run/defaults_import/main.modal 2>&1 | cmp -s - $EX/run/defaults_import/main.expected; then
        echo "ok    defaults of another file's function ($b)"
    else
        echo "FAIL  defaults of another file's function ($b)"
        fail=1
    fi
done

# --repeat: every compilation of the process checks the program as the first did (nothing of the
# last one, its type functions' structs or std's units, is read again). What a compilation prints
# (its errors, a print the compiler runs) comes once a run; the last line, once.
repeat_bad=
for f in $EX/run/*.modal; do
    one=$($BIN "$f" 2>&1)
    many=$( (printf '%s\n' "$one" | sed '$d'; printf '%s\n' "$one" | sed '$d'; printf '%s\n' "$one") | sort)
    if [ "$many" != "$($BIN --repeat 3 "$f" 2>&1 | sort)" ]; then
        repeat_bad="$repeat_bad $(basename "$f")"
    fi
done
if [ -z "$repeat_bad" ]; then
    echo "ok    --repeat 3 checks every run/ program as one compilation does"
else
    echo "FAIL  --repeat 3 checks every run/ program as one compilation does:$repeat_bad"
    fail=1
fi

# ... and with the command line's options in every run: the reset between compilations used to
# drop --sig, --audit, --warn and --target (a contract without effects, no audit at all)
repeat_bad=
for args in "--sig $EX/kinds.modal" "--audit $EX/run/field_use.modal" "--audit $EX/run/limits/main.modal" \
            "--warn --target arm64-linux $EX/run/target/main.modal"; do
    if [ "$($BIN $args 2>&1)" != "$($BIN --repeat 2 $args 2>&1)" ]; then
        repeat_bad="$repeat_bad [$args]"
    fi
done
if [ -z "$repeat_bad" ]; then
    echo "ok    --repeat keeps the command line's options in every run"
else
    echo "FAIL  --repeat keeps the command line's options in every run:$repeat_bad"
    fail=1
fi

# A program compiled twice (`==` reads a field the structs were first laid out without) prints
# what its compilation printed once: its 100 lines at compile time are more than stdout's buffer
# holds through a pipe, and --mir prints each function once.
R=$EX/run/equal_reprint.modal
reprint_bad=
for args in "--run $R" "--backend x86_64 --mir --run $R" "--backend c --mir --run $R"; do
    lines=$($BIN $args 2>&1 | grep -c '^compile-time hello')
    mains=$($BIN $args 2>&1 | grep -c '^fn main')
    if [ "$lines" != 100 ] || [ "$mains" -gt 1 ]; then
        reprint_bad="$reprint_bad [$args: $lines lines, $mains mains]"
    fi
done
if [ -z "$reprint_bad" ]; then
    echo "ok    a program compiled again prints nothing twice"
else
    echo "FAIL  a program compiled again prints nothing twice:$reprint_bad"
    fail=1
fi

# A warning of a program compiled again is reported once (by the first compilation).
W=$EX/errors/warn_reprint.modal
warns=$($BIN --warn --run $W 2>&1 | grep -c "^warning")
if [ "$warns" = 1 ]; then
    echo "ok    a warning of a program compiled again is reported once"
else
    echo "FAIL  a warning of a program compiled again is reported once ($warns times)"
    fail=1
fi

# While its output is held, a compiler stopped by a signal still writes what it reported first:
# a sum of 300000 terms overflows the checker's stack (SIGSEGV) after the error on line 1. The
# status stays the signal's.
CRASH=${TMPDIR:-/tmp}/modal-test-crash-$$.modal
{ echo 'x: u8 = true'; printf 'main(): u8 { v := 1'; i=0; while [ $i -lt 3000 ]; do printf '%s' \
  ' + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1'; \
  i=$((i + 1)); done; echo '; return 0 }'; } > "$CRASH"
crash_out=$( (ulimit -s 8192; $BIN "$CRASH") 2>&1); crash_status=$?
rm -f "$CRASH"
if printf '%s\n' "$crash_out" | grep -q "1:9\]: cannot initialize u8 with bool" &&
   { [ $crash_status = 1 ] || [ $crash_status -gt 128 ]; }; then
    echo "ok    a compiler stopped by a signal writes what it reported first (status $crash_status)"
else
    echo "FAIL  a compiler stopped by a signal writes what it reported first (status $crash_status)"
    fail=1
fi

C=$EX/errors/context.modal
expect_output "a context must be a struct" "context.modal:2:.*a context must be a struct" $C
expect_output "a context cannot be reassigned" "context.modal:8:.*context parameter: it cannot be reassigned" $C
expect_output "a missing context is reported" "context.modal:11:.*'needs' needs a context 'arena'" $C

P=$EX/errors/patterns.modal
expect_output "a clause after a catch-all never runs" "patterns.modal:5:.*this clause would never run" $P
expect_output "two clauses with the same patterns" "patterns.modal:8:.*with the same patterns" $P
expect_output "clauses need a final catch-all" "patterns.modal:2:.*none after them that takes every value" $P
F=$EX/errors/patterns_fit.modal
expect_output "a pattern must fit its type" "patterns_fit.modal:1:.*the pattern 300 does not fit u8" $F
expect_output "a negative pattern on an unsigned type" "patterns_fit.modal:4:.*the pattern -1 does not fit u8" $F
expect_output "a bool pattern on an integer" "patterns_fit.modal:7:.*is a bool, but the value matched is not" $F

N=$EX/errors/bounds.modal
expect_output "a constant must fit its field" "bounds.modal:1:.*300 does not fit u8 (0 to 255, 8 bits)" $N
expect_output "a constant must fit the other operand" "bounds.modal:6:.*200 does not fit i8" $N
expect_output "an argument must fit its parameter" "bounds.modal:9:.*256 does not fit u8" $N
expect_output "a negative argument must fit" "bounds.modal:10:.*-129 does not fit i8 (-128 to 127" $N
expect_output "a returned constant must fit" "bounds.modal:11:.*1000 does not fit u8" $N

O=$EX/errors/output.modal
expect_output "printing with no out where the file has one" "output.modal:16:.*there is none here. Take the context parameter \`out: out\`" $O
expect_output "std.sys.put takes a byte that fits" "output.modal:20:.*300 does not fit u8" $O
expect_output "std.sys.put takes a u8" "output.modal:21:.*std.sys.put takes a u8, not \[\]u8" $O
expect_output "std.sys.put takes one argument" "output.modal:22:.*takes one byte" $O

D=$EX/errors/devices.modal
expect_output "a register block gives every field an offset" "devices.modal:4:.*give 'b' one too" $D
expect_output "a register's offset is aligned" "devices.modal:7:.*offset 2 is not a multiple of 4" $D
expect_output "registers do not overlap" "devices.modal:11:.*overlaps the register before it, which ends at 8" $D
expect_output "a register is a number or a bool" "devices.modal:14:.*is a register: a sized number or bool, not \[\]u8" $D
expect_output "only a register block is placed at an address" "devices.modal:26:.*give each field of plain its offset" $D
expect_output "a device is type-last" "devices.modal:27:.*a device stays at its address" $D
expect_output "a device's address is aligned" "devices.modal:28:.*address 0x2002 is not a multiple of 4" $D
expect_output "a read-only register cannot be assigned" "devices.modal:24:.*'status' is immutable" $D
DC=${TMPDIR:-/tmp}/modal-test-device-$$.c
if $BIN -o "$DC" $EX/run/device.modal >/dev/null 2>&1 && grep -q "volatile uint16_t ibrd" "$DC" &&
    ${CC:-cc} -std=c99 -Wall -Wextra -Werror -c -o "$DC.o" "$DC" 2>/dev/null; then
    echo "ok    a register block is volatile in C, and C agrees with its layout"
else
    echo "FAIL  a register block is volatile in C, and C agrees with its layout"
    fail=1
fi
rm -f "$DC" "$DC.o"

expect_output "an immutable module binding cannot be assigned" "globals.modal:17:.*'limit' is immutable" $EX/errors/globals.modal
L=$EX/errors/locals.modal
expect_output "an immutable local cannot be assigned" "locals.modal:4:.*local 'a' is immutable" $L
expect_output "a local's value is checked against its type" "locals.modal:5:.*300 does not fit u8" $L
K=$EX/errors/checks.modal
expect_output "a body that can end without return" "checks.modal:2:.*'f' returns u8, but its body can reach its end" $K
expect_output "a := binding is immutable" "checks.modal:8:.*'n' is immutable (bound with" $K
expect_output "a := literal is range-checked" "checks.modal:9:.*3000000000 does not fit int" $K
expect_output "bools have no order" "checks.modal:10:.*'<' cannot be applied to bool and bool" $K
L=$EX/errors/locals_syntax.modal
expect_output "an immutable local needs its value" "locals_syntax.modal:3:.*immutable local needs its value" $L
expect_output "a local declares one name" "locals_syntax.modal:4:.*a local declares one name" $L
expect_output "a struct is not declared in a function" "locals_syntax.modal:5:.*declared at module level" $L

if [ "$($BIN --run $EX/errors/closure.modal >/dev/null 2>&1; echo $?)" = 3 ]; then
    echo "ok    a literal reading a local of its function runs (f(2) = 3)"
else
    echo "FAIL  a literal reading a local of its function runs (f(2) = 3)"
    fail=1
fi

# the native backend (copy-and-patch): same output and exit status as the C backend
if [ "$(uname -m)" = arm64 ] || [ "$(uname -m)" = aarch64 ]; then
    for prog in hello counter context patterns globals literals structs output locals divide same comptime guards primitives loops quotients matching arms arm_edges arm_search arm_consts clauses_nil arrays fields reflect field_use nested module_structs any types generic fields_each bound pipes errors error_stages panics error_sets arena_errors closures functions struct_arrays generic_loop print_errors struct_errors captures len lengths map_fold array_moves array_big array_frames array_results fields_grouped type_vars conditions error_struct stage_values optional type_each compare_widths result_length grouped_mutable arm_return literal_blocks array_methods for_loops array_stages param_defaults byte_stages dyn_arrays stage_calls length_exprs zero_values slices slices_write body_field type_functions generic_pair type_function_uses zero_places_nostd deep_tail bytes_slices error_stage_return nested_structs clause_slices bytes_equal zero_typed struct_equal view_calls equal_unread equal_reprint slice_unread word_arrays; do
        if $BIN --backend native --run $EX/run/$prog.modal 2>&1 | cmp -s - $EX/run/$prog.expected; then
            echo "ok    $prog.modal compiles to arm64 by copy-and-patch and prints the expected output"
        else
            echo "FAIL  $prog.modal compiles to arm64 by copy-and-patch and prints the expected output"
            fail=1
        fi
    done
    $BIN --backend native --run $EX/run/counter.modal >/dev/null 2>&1
    native=$?
    $BIN --run $EX/run/counter.modal >/dev/null 2>&1
    if [ $native = $? ]; then
        echo "ok    native and C programs exit with the same status"
    else
        echo "FAIL  native and C programs exit with the same status"
        fail=1
    fi
    if $BIN --backend native --run $EX/run/multi/main.modal 2>&1 | cmp -s - $EX/run/multi/main.expected; then
        echo "ok    a program in several files compiles natively"
    else
        echo "FAIL  a program in several files compiles natively"
        fail=1
    fi
    LZ=${TMPDIR:-/tmp}/modal-test-lazy-$$
    expect_output "what cannot be generated is reported only when called" \
        "util.modal:18:.*this struct value is not supported yet (in 'lambda_user', which the program calls)" $EX/errors/lazy/main.modal --backend native -o $LZ
    rm -f "$LZ"
fi
# x86-64: on an x86-64 host, or on Apple Silicon through Rosetta
if [ "$(uname -m)" = x86_64 ] || arch -x86_64 /usr/bin/true 2>/dev/null; then
    for prog in hello counter context patterns globals literals structs output locals divide same comptime guards primitives loops quotients matching arms arm_edges arm_search arm_consts clauses_nil arrays fields reflect field_use nested module_structs any types generic fields_each bound pipes errors error_stages panics error_sets arena_errors closures functions struct_arrays generic_loop print_errors struct_errors captures len lengths map_fold array_moves array_big array_frames array_results fields_grouped type_vars conditions error_struct stage_values optional type_each compare_widths result_length grouped_mutable arm_return literal_blocks array_methods for_loops array_stages param_defaults byte_stages dyn_arrays stage_calls length_exprs zero_values slices slices_write body_field type_functions generic_pair type_function_uses zero_places_nostd deep_tail bytes_slices error_stage_return nested_structs clause_slices bytes_equal zero_typed struct_equal view_calls equal_unread equal_reprint slice_unread word_arrays; do
        if $BIN --backend x86_64 --run $EX/run/$prog.modal 2>&1 | cmp -s - $EX/run/$prog.expected; then
            echo "ok    $prog.modal compiles to x86-64 by copy-and-patch and prints the expected output"
        else
            echo "FAIL  $prog.modal compiles to x86-64 by copy-and-patch and prints the expected output"
            fail=1
        fi
    done
fi
# Linux: static ELF executables, run on macOS through tools/elfrun.c (only the two system
# calls are replaced), or directly on Linux.
ELF=${TMPDIR:-/tmp}/modal-test-elf-$$
# A binary written with -o says `trap N` where a guard's place would be; <binary>.traps gives
# the place back, so its output compares with the same .expected as --run's.
untrap() {
    [ -f "$1" ] || { cat; return; }
    awk -F'\t' 'NR == FNR { if ($1 ~ /^trap [0-9]+$/) m[$1] = $2; next }
        match($0, /trap [0-9]+/) && (substr($0, RSTART, RLENGTH) in m) {
            $0 = substr($0, 1, RSTART - 1) m[substr($0, RSTART, RLENGTH)] substr($0, RSTART + RLENGTH) }
        { print }' "$1" -
}
for cpu in arm64 x86_64; do
    if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = "$cpu" -o "$(uname -m)-$cpu" = aarch64-arm64 ]; then
        runner=""
    elif [ "$(uname -s)" = Darwin ] && { [ $cpu = arm64 ] && [ "$(uname -m)" = arm64 ] || { [ $cpu = x86_64 ] && arch -x86_64 /usr/bin/true 2>/dev/null; }; }; then
        ${CC:-cc} -arch $cpu -O2 -std=c17 ./src/v2/tools/elfrun.c -o "$ELF.run" 2>/dev/null || continue
        runner="$ELF.run"
        [ $cpu = x86_64 ] && runner="arch -x86_64 $ELF.run"
    else
        continue
    fi
    for prog in hello counter context patterns globals literals structs output locals divide same comptime guards primitives loops quotients matching arms arm_edges arm_search arm_consts clauses_nil arrays fields reflect field_use nested module_structs any types generic fields_each bound pipes errors error_stages panics error_sets arena_errors closures functions struct_arrays generic_loop print_errors struct_errors captures len lengths map_fold array_moves array_big array_frames array_results fields_grouped type_vars conditions error_struct stage_values optional type_each compare_widths result_length grouped_mutable arm_return literal_blocks array_methods for_loops array_stages param_defaults byte_stages dyn_arrays stage_calls length_exprs zero_values slices slices_write body_field type_functions generic_pair type_function_uses slice_words vec vec_calls zero_places zero_places_nostd runtime_arrays deep_tail vec_moves bytes_slices type_first_apply error_stage_return nested_structs clause_slices bytes_equal zero_typed struct_equal view_calls equal_unread word_arrays; do
        if $BIN --target $cpu-linux -o "$ELF" $EX/run/$prog.modal >/dev/null 2>&1 &&
            $runner "$ELF" 2>&1 | untrap "$ELF.traps" | cmp -s - $EX/run/$prog.expected; then
            echo "ok    $prog.modal as a Linux $cpu ELF prints the expected output"
        else
            echo "FAIL  $prog.modal as a Linux $cpu ELF prints the expected output"
            fail=1
        fi
    done
    if $BIN --target $cpu-linux -o "$ELF" $EX/run/device.modal >/dev/null 2>&1 &&
        $runner --device 0x10000000000 48 "$ELF" 2>&1 | cmp -s - $EX/run/device.expected; then
        echo "ok    device.modal on $cpu: registers stored at their offsets and widths"
    else
        echo "FAIL  device.modal on $cpu: registers stored at their offsets and widths"
        fail=1
    fi
    # bare metal: the image at the memory map's flash, the stack at the top of its RAM, print
    # through `out` to a UART; the halt after main ends the run with main's result
    $BIN --target $cpu-none -o "$ELF" $EX/board/blink.modal >/dev/null 2>&1 &&
        $runner --ram 0x10000020000 4096 --device 0x10000000000 8 "$ELF" > "$ELF.out" 2>&1
    bare_status=$?
    if [ $bare_status = 42 ] && cmp -s "$ELF.out" $EX/board/blink.expected; then
        echo "ok    a bare-metal $cpu image runs from its memory map and prints to its UART"
    else
        echo "FAIL  a bare-metal $cpu image runs from its memory map and prints to its UART"
        fail=1
    fi
    rm -f "$ELF.out"
    $BIN --target $cpu-linux -o "$ELF" $EX/run/counter.modal >/dev/null 2>&1 && $runner "$ELF" >/dev/null 2>&1
    elf_status=$?
    $BIN --run $EX/run/counter.modal >/dev/null 2>&1
    if [ $elf_status = $? ]; then
        echo "ok    a Linux $cpu ELF exits with the C program's status"
    else
        echo "FAIL  a Linux $cpu ELF exits with the C program's status"
        fail=1
    fi
    rm -f "$ELF" "$ELF.run"
done
# memory budgets: the value stack sized from the call graph; mod.modal's max_code / max_ram
BG=${TMPDIR:-/tmp}/modal-test-budget-$$
CV_OUT=$(mktemp)
if [ "$($BIN $EX/run/compile_print.modal -o "$CV_OUT" 2>/dev/null | head -1)" = 11 ] &&
    ! grep -q "loop\|m_desc_\|assert\|g_a" "$CV_OUT"; then
    echo "ok    c: a function only the compiler ran prints in the build and is not in the program"
else
    echo "FAIL  c: a function only the compiler ran prints in the build and is not in the program"
    fail=1
fi
if [ "$($BIN --backend arm64 --run $EX/run/compile_print.modal 2>/dev/null)" = 11 ]; then
    echo "ok    native: the compiler's print comes before the program, which prints nothing"
else
    echo "FAIL  native: the compiler's print comes before the program, which prints nothing"
    fail=1
fi
rm -f "$CV_OUT"
expect_output "sig: a generic is listed once, its specializations under it" "loop(T: type, n: T) *generic: made once per type" $EX/run/compile_print.modal --sig
expect_output "sig: a specialization with its own types" "^    loop(type, u64) *run time" $EX/run/compile_print.modal --sig
expect_output "sig: a function that ran for a module-level value says so" "ran while compiling, for a value the program uses" $EX/run/compile_print.modal --sig
expect_output "a function that needs nothing runs at both times" "twice(n: u8): u8 *both$" $EX/kinds.modal --sig
expect_output "a function that prints is run time, where" "log(n: u8) *run time  (prints, kinds.modal:10)" $EX/kinds.modal --sig
expect_output "the kind follows the calls" "step(n: u8): u8 *run time  (prints, through 'log', kinds.modal:10)" $EX/kinds.modal --sig
expect_output "a mutable module variable is run time" "count(): u8 *run time  (a mutable module variable, kinds.modal:19)" $EX/kinds.modal --sig
expect_output "a cycle of calls has one kind" "u8 down(u8 0) *run time  (prints, through 'down'" $EX/kinds.modal --sig
expect_output "a device register is run time" "send(self: pl011, b: u8) *run time  (a device register, device.modal:19)" $EX/run/device.modal --sig
# A panic comes up through the next clause: `within` calls `check`, whose second clause traps.
if $BIN --sig $EX/run/primitives.modal 2>&1 | grep -A2 "^  within(" | grep -q "errors: panic.raised"; then
    echo "ok    a panic comes up through the next clause"
else
    echo "FAIL  a panic comes up through the next clause"
    fail=1
fi
expect_output "the effect card: what main and its calls do" "effects: prints, global, stops, allocates" $EX/run/arena_errors.modal --sig
expect_output "the effect card: a panic comes up through the next clause" "effects: prints, stops" $EX/run/primitives.modal --sig
CT=$EX/errors/comptime.modal
expect_output "compile time prints in the build (a module-level value)" "^n 3$" $CT
expect_output "compile time sees only the first value of a mutable variable" "comptime.modal:15:.*'count' uses a mutable module variable" $CT
expect_output "compile time has a depth budget" "comptime.modal:16:.*nest deeper than comptime_depth = 1000" $CT
expect_output "a division by zero at compile time is an error" "comptime.modal:17:.*'half' divides by zero" $CT
AS=$EX/errors/asserts.modal
expect_output "a failed assert at module level is a compile error, with both sides" "asserts.modal:12:.*assert(sizeof(header) == 12) is false (8 == 12)" $AS
expect_output "a failed assert shows signed values" "asserts.modal:13:.*assert(neg(5) >= 0) is false (-5 >= 0)" $AS
expect_output "an assert inside a function called at module level fails at compile time" "asserts.modal:14:.*'checks' fails at .*asserts.modal:9:5: assert(neg(3) > 0) is false" $AS
expect_output "assert (std, in Modal) needs a bool" "asserts_types.modal:2:.*argument 1 of 'assert' should be bool, but it is int (parameter 'ok')" $EX/errors/asserts_types.modal
expect_output "sizeof takes one argument" "asserts_types.modal:3:.*sizeof takes one type or value" $EX/errors/asserts_types.modal
expect_output "an unsized constant is range-checked where it meets a type" "unsized.modal:5:.*300 does not fit u8" $EX/errors/unsized.modal
expect_output "an unsized constant must fit some integer type" "unsized.modal:2:.*'big' is too large for any integer type" $EX/errors/unsized.modal
expect_output "a range pattern must take some value" "literals.modal:2:.*this range takes no value" $EX/errors/literals.modal
expect_output "a string pattern needs a []u8 parameter" "literals.modal:4:.*a string pattern needs a \\[\\]u8 value to match" $EX/errors/literals.modal
expect_output "a range's end must fit the parameter" "literals.modal:8:.*the pattern 300 does not fit u8" $EX/errors/literals.modal
expect_output "overloads are chosen by the argument types" "literals.modal:16:.*no definition of 'show' takes .u16.: it takes .u8., .bool." $EX/errors/literals.modal
expect_output "arms: a value no arm takes is named" "arms.modal:2:.*no arm takes 10..255" $EX/errors/arms.modal
expect_output "arms: an arm covered by the ones above never runs" "arms.modal:8:.*this arm never runs" $EX/errors/arms.modal
expect_output "arms: strings end with _" "arms.modal:11:.*end with .*_: ...., which takes the rest" $EX/errors/arms.modal
expect_output "arms: a catch-all after full coverage never runs" "arms.modal:16:.*this arm never runs: the arms above already take every value" $EX/errors/arms.modal
expect_output "arms take disjoint values" "arms.modal:20:.*this arm overlaps an arm above on 5..9" $EX/errors/arms.modal
expect_output "arms: several values take parentheses" "arms.modal:24:.*write one pattern for each, in parentheses" $EX/errors/arms.modal
expect_output "arms: a value match gives one type" "arms.modal:31:.*this arm gives .*u8, but the arms above give a number" $EX/errors/arms.modal
expect_output "arms: signed coverage names the gap" "arms.modal:34:.*no arm takes 0" $EX/errors/arms.modal
expect_output "if: the condition is a bool" "arms.modal:38:.*an if's condition is a bool, not i8" $EX/errors/arms.modal
expect_output "arms: a pattern naming the value matched takes every value" "arm_names.modal:3:.*'n' is the value being matched, so this pattern takes every value" $EX/errors/arm_names.modal
expect_output "arms: the old 'value: {' form names the new one" "arm_forms.modal:3:.*a match is written .if value { arms }." $EX/errors/arm_forms.modal
expect_output "arms take no else" "arm_forms.modal:7:.*arms take no 'else'" $EX/errors/arm_forms.modal
expect_output "an if as a value takes arms" "arm_forms.modal:41:.*an 'if' used as a value takes arms" $EX/errors/arm_forms.modal
expect_output "arms: several statements under an arm take braces" "arm_forms.modal:19:.*an arm with several statements takes braces" $EX/errors/arm_forms.modal
expect_output "arms: a constant name counts like its value" "arm_forms.modal:28:.*this arm never runs" $EX/errors/arm_forms.modal
expect_output "arms: a constant name must fit the value matched" "arm_forms.modal:32:.*the pattern 'big' does not fit u8" $EX/errors/arm_forms.modal
expect_output "arms: a name pattern must exist" "arm_forms.modal:33:.*'nope' is not declared" $EX/errors/arm_forms.modal
expect_output "arms: a match used as a value takes every value" "arm_forms.modal:37:.*not every value is taken" $EX/errors/arm_forms.modal
expect_output "arms: several values take one pattern each" "arm_forms.modal:45:.*this match has 2 values" $EX/errors/arm_forms.modal
expect_output "arms: a range's ends are known while compiling" "arm_forms.modal:50:.*'moving' is not known while compiling" $EX/errors/arm_forms.modal
SL=$EX/errors/struct_literals.modal
expect_output "literals: a literal gives every field" "struct_literals.modal:10:.*'y' is not given" $SL
expect_output "literals: a field is given once" "struct_literals.modal:11:.*'x' is given twice" $SL
expect_output "literals: a type-last field is not written" "struct_literals.modal:12:.*'y' is immutable" $SL
if $BIN $SL 2>&1 | grep -q "struct_literals.modal:13:"; then
    echo "FAIL  literals: a local may hold a reference to a literal (p: *T = &T{ ... })"
    fail=1
else
    echo "ok    literals: a local may hold a reference to a literal (p: *T = &T{ ... })"
fi
RE=$EX/errors/references.modal
expect_output "a literal's reference is not returned" "references.modal:22:.*points to a literal of this function, which ends when it returns" $RE
expect_output "a reference to a literal is a local's value or a constructor's result" "references.modal:25:.*a reference to a literal is a local's value" $RE
expect_output "literals: a literal's values fit their fields" "struct_literals.modal:14:.*'x' is i32, but this value is bool" $SL
expect_output "literals: a literal names fields of its struct" "struct_literals.modal:15:.*'point' has no field 'z'" $SL
expect_output "a method is called, not read" "struct_literals.modal:16:.*'norm' is a method of 'point': call it" $SL
expect_output "visibility: a face line is not needed" "face_line.modal:5:.*needs no face line" $EX/errors/face_line.modal
DM=$EX/run/domains/main.modal
for b in c native; do
    if $BIN --backend $b --run $DM 2>&1 | cmp -s - $EX/run/domains/main.expected; then
        echo "ok    a struct of another domain: literal, fields and methods ($b)"
    else
        echo "FAIL  a struct of another domain: literal, fields and methods ($b)"
        fail=1
    fi
done
LM=$EX/run/limits/main.modal
for b in c native; do
    if $BIN --backend $b --run $LM 2>&1 | cmp -s - $EX/run/limits/main.expected; then
        echo "ok    a domain under build.modal's limit runs ($b)"
    else
        echo "FAIL  a domain under build.modal's limit runs ($b)"
        fail=1
    fi
done
expect_output "audit: what a domain brings in, and its limit" "net: prints, stops  (limit: prints, stops)" $LM --audit
expect_output "a limit refuses an effect, at the limit" "limit/build.modal:4:1.*the limit of 'net' does not allow stops: 'half', called by 'main'" $EX/errors/limit/main.modal
expect_output "visibility: what another domain uses is public" "^    lo: i32" $DM --sig
expect_output "visibility: a writable public field says so" "^    x: i32  (writable)" $DM --sig
expect_output "visibility: a used method is public" "method  span.width *public" $DM --syms
expect_output "visibility: a member only its domain uses stays there" "field   span.reads *domain" $DM --syms
RF=$EX/errors/reflect.modal
expect_output "reflect: offsetof names a field" "reflect.modal:6:.*offsetof takes a field of a struct" $RF
expect_output "reflect: offsetof of a missing field" "reflect.modal:7:.*offsetof takes a field of a struct" $RF
expect_output "reflect: typeof gives std's type" "reflect.modal:8:.*typeof gives std's type: bind it first" $RF
expect_output "reflect: an unsized constant has no type" "any.modal:18:.*typeof: an unsized constant has no type yet" $EX/errors/any.modal
expect_output "reflect: a query takes one argument" "reflect.modal:9:.*sizeof takes one type or value" $RF
RB=${TMPDIR:-/tmp}/modal-reflect-$$
if $BIN --backend native -o "$RB" $EX/run/reflect.modal >/dev/null 2>&1 && ! strings "$RB" | grep -q "header\|point\|kind\|flags"; then
    echo "ok    reflect: no type or field name reaches the binary"
else
    echo "FAIL  reflect: no type or field name reaches the binary"
    fail=1
fi
if $BIN --backend native -o "$RB" $EX/run/guards.modal >/dev/null 2>&1 && ! strings "$RB" | grep -q "guards.modal\|assert(" &&
    "$RB" 2>&1 | grep -q "^trap [0-9]* is false" && grep -q "guards.modal:27:5: assert(n < 4)" "$RB.traps"; then
    echo "ok    a binary written with -o carries no source: trap N, and the place in its .traps"
else
    echo "FAIL  a binary written with -o carries no source: trap N, and the place in its .traps"
    fail=1
fi
rm -f "$RB" "$RB.traps"
RE=$EX/errors/references.modal
expect_output "a value is not passed as a reference" "references.modal:14:.*.a. should be \*item, but it is item: pass a reference to it, .&a." $RE
expect_output "a reference is not returned as a value" "references.modal:10:.*.it. should be item, as the function declares, but it is \*item: it is a reference, and .\*it. is the value" $RE
AN=$EX/errors/any.modal
expect_output "any: a made *any is not returned" "any.modal:7:.*an \*any made here is a pair in this function's frame" $AN
expect_output "any: a local *any is not returned" "any.modal:12:.*is an \*any made in this function" $AN
expect_output "any: T(a) takes an *any" "any.modal:16:.*takes an \*any and gives its \*point back" $AN
expect_output "any: a value is given by reference" "any.modal:17:.*cannot initialize \*any with point: pass a reference to it" $AN
TP=$EX/errors/type_params.modal
expect_output "types: a value is not a type" "type_params.modal:11:.*.p. should be type, but it is point" $TP
GE=$EX/errors/generic.modal
expect_output "generic: an argument of the bound type" "generic.modal:15:.*.c. should be point, but it is rgb" $GE
expect_output "generic: the type argument names a type" "generic.modal:16:.*takes this argument as a type" $GE
expect_output "generic: a constant fits the bound type" "generic.modal:17:.*300 does not fit u8" $GE
expect_output "order: a function written below its caller is checked first" "order.modal:4:.*'f' is always nil: 'add' can neither fail nor panic" $EX/errors/order.modal --warn
expect_output "arena: an error gives back what the call allocated" "arena_errors.modal:48:.*'build': on an error the arena goes back" $EX/run/arena_errors.modal --audit
expect_output "arena: kept when a module variable could hold what it allocated" "arena_errors.modal:54:.*'count': the arena keeps what it allocated on an error: it, or a function it calls, uses a mutable module variable" $EX/run/arena_errors.modal --audit
CL=$EX/errors/closures.modal
expect_output "closures: a literal reads a local, never assigns it" "closures.modal:5:.*'count' is a local of the function around this literal" $CL
expect_output "closures: a capture is one slot" "closures.modal:7:.*a literal reads 'p' of the function around it, a \\[4\\]u8" $CL
expect_output "closures: a pattern parameter's type is its first call's" "closures.modal:10:.*argument 1 of 'small' is u64, but it takes int" $CL
FN=$EX/errors/functions.modal
expect_output "functions: the one given has the signature's types" "functions.modal:8:.*the function given to 'apply' takes u8, but its signature gives it u64" $FN
expect_output "functions: a function is given, not a value" "functions.modal:10:.*'apply' takes a function here" $FN
NE_OUT=${TMPDIR:-/tmp}/modal-test-noerrnames-$$
if $BIN --backend native -o "$NE_OUT" $EX/run/error_sets.modal >/dev/null 2>&1 && ! grep -q "bad_input\|too_big\|panic\." "$NE_OUT"; then
    echo "ok    errors: a program that prints no error carries no error names"
else
    echo "FAIL  errors: a program that prints no error carries no error names"
    fail=1
fi
rm -f "$NE_OUT" "$NE_OUT.traps"
expect_output "errors: a module-level value's call that gives an error stops the compiler" "module_errors.modal:10:.*'b' cannot be computed by the compiler: gets an error from a call" $EX/errors/module_errors.modal
CO=$EX/errors/conditions.modal
TV=$EX/errors/type_vars.modal
expect_output "type variables: the arguments agree on T" "type_vars.modal:12:.*'max': T is u64 here, but u8 from an argument before" $TV
expect_output "type variables: an untyped number gives none" "type_vars.modal:13:.*'fold': no argument gives A, which 's' takes" $TV
expect_output "conditions: a value match still needs _ (a condition takes nothing for sure)" "conditions.modal:11:.*not every value is taken" $CO
expect_output "conditions: not on a call that can fail yet" "conditions.modal:15:.*a condition is not a pattern of a call that can fail yet" $CO
# A big array costs no code per element (§64): copied in one block, passed on in a loop as its
# address. Before, a loop over [30000]u64 moved every element back into its parameters each turn.
AB_OUT=${TMPDIR:-/tmp}/modal-array-big.$$
if $BIN --backend native -o "$AB_OUT" $EX/run/array_big.modal >/dev/null 2>&1 &&
    [ "$(wc -c < "$AB_OUT")" -lt 65536 ]; then
    echo "ok    native: a [30000]u64 through map and fold makes a small program"
else
    echo "FAIL  native: a [30000]u64 through map and fold makes a small program ($(wc -c < "$AB_OUT" 2>/dev/null) bytes)"
    fail=1
fi
rm -f "$AB_OUT" "$AB_OUT.traps"
# A mutable array parameter's own copy is one instruction (MIR_LOADN), not a load per element:
# array_frames' [5000]u64 took 8000 loads and 118 ms of compiling; now under 100 MIR lines.
AF_N=$($BIN --backend native --mir -o "${TMPDIR:-/tmp}/modal-array-frames.$$" $EX/run/array_frames.modal 2>&1 | wc -l)
rm -f "${TMPDIR:-/tmp}/modal-array-frames.$$" "${TMPDIR:-/tmp}/modal-array-frames.$$.traps"
if [ "$AF_N" -lt 100 ]; then
    echo "ok    native: a mutable array parameter is copied in one instruction"
else
    echo "FAIL  native: a mutable array parameter is copied in one instruction ($AF_N MIR lines)"
    fail=1
fi
# An array result is written in the caller's place (§64): C passes it as m_ret, the local
# returned lives there, and nothing is copied back (no `return *(m_arr_N *)`).
AR_C=${TMPDIR:-/tmp}/modal-array-results.$$.c
if $BIN -o "$AR_C" $EX/run/array_results.modal >/dev/null 2>&1 &&
    grep -q "v_out = m_ret->a" "$AR_C" && grep -q "M_TAIL m_build__1(m_ret" "$AR_C" &&
    ! grep -q "return \*(m_arr" "$AR_C"; then
    echo "ok    C: an array result is written in the caller's place"
else
    echo "FAIL  C: an array result is written in the caller's place"
    fail=1
fi
rm -f "$AR_C"
expect_output "order: a function of an imported file is checked before its callers" "main.modal:8:.*'f' is always nil: 'add' can neither fail nor panic" $EX/errors/order_files/main.modal --warn
SE=$EX/errors/error_sets.modal
expect_output "error sets: a match on a call's error takes its whole set" "error_sets.modal:18:.*'serve' can also give too_big, panic.division" $SE
expect_output "error sets: an error that is always nil is said" "error_sets.modal:26:.*'f' is always nil: 'add' can neither fail nor panic" $SE --warn
expect_output "error sets: --sig lists what each function can give" "errors: bad_input, too_big, panic.division" $EX/run/error_sets.modal --sig
ES=$EX/errors/error_stages.modal
expect_output "error stages: an error no arm takes goes up" "error_stages.modal:5:.*'parse' can fail, and its error is not handled here" $ES
expect_output "error stages: a type pattern is the value's type" "error_stages.modal:6:.*'u8' is not the value's type, u64" $ES
expect_output "error stages: a value no arm takes must fit the arms" "error_stages.modal:7:.*a value no arm takes goes on, but it is u64 and the arms give \[\]u8" $ES
ER=$EX/errors/errors.modal
expect_output "errors: an error not handled needs a function that can fail" "errors.modal:12:.*'parse' can fail, and its error is not handled here" $ER
expect_output "errors: the second name is the error of a call" "errors.modal:13:.*'b' would be the error of a call" $ER
expect_output "errors: a call that gives only an error binds one name" "errors.modal:14:.*this call gives only an error: bind it alone" $ER
expect_output "errors: a call alone sends its error up" "errors.modal:15:.*'check' can fail, and its error is not handled here" $ER
PI=$EX/errors/pipes.modal
expect_output "pipes: what no arm takes goes on, so it must fit the arms" "pipes.modal:5:.*the values no arm takes go on as the stage's value, but they are u8 and the arms give \[\]u8" $PI
expect_output "pipes: a stage continues one arm" "pipes_open.modal:4:.*would continue several arms" $EX/errors/pipes_open.modal
RL=$EX/errors/result_length.modal
expect_output "[.]: only a function's result" "result_length.modal:14:.*\[.\] is a function's result only" $RL
expect_output "[.]: no return gives a length" "result_length.modal:2:.*the length comes from what the body returns" $RL
expect_output "[.]: every return has the length found" "result_length.modal:8:.*should be \[4\]u32.*but it is \[5\]u32" $RL
expect_output "[.]: the element type is the body's" "result_length.modal:10:.*the result is \[.\]u8, but the body returns \[4\]u32" $RL
GM=$EX/errors/grouped_mutable.modal
expect_output "u32 a, b: a name between two types is an error" "grouped_mutable.modal:2:.*'b' could take the type before it or the one after" $GM
expect_output "u32 a, b: a local group takes no value" "grouped_mutable.modal:4:.*declares locals that start at zero" $GM
FL=$EX/errors/for_loops.modal
expect_output "for: a range's ends have one type" "for_loops.modal:9:.*a range's ends have one type, not u32 and u64" $FL
expect_output "for: a range gives one name" "for_loops.modal:11:.*a range gives one name" $FL
expect_output "for: what it walks is read by name" "for_loops.modal:13:.*bind it first" $FL
expect_output "for: an array, a []u8 or a range" "for_loops.modal:15:.*for walks an array, a \[\]u8 or a range" $FL
expect_output "for: its names are the loop's" "for_loops.modal:19:.*'x' is a for's name" $FL
WV=$EX/errors/word_array_views.modal
expect_output "an array of []u8 copied does not take a local's view out" "word_array_views.modal:8:.*'r2' views 'buf', an array local to this function" $WV
expect_output "an element of an array of []u8 does not take a local's view out" "word_array_views.modal:15:.*'x' views 'buf', an array local to this function" $WV
expect_output "an array of []u8 does not take a local's view out" "word_array_views.modal:21:.*'r' views 'buf', an array local to this function" $WV
PD=$EX/errors/param_defaults.modal
expect_output "defaults: the ones after need one" "param_defaults.modal:3:.*'b' comes after a parameter with a default" $PD
expect_output "defaults: a literal" "param_defaults.modal:4:.*a parameter's default is a literal" $PD
expect_output "file.read: a buffer of bytes, at compile time" "file_buffer.modal:6:.*'read' asserts \`sizeof(B) == 1\`, which is false for this call: B is u32" $EX/errors/file_buffer.modal
expect_output "a raw array has no methods" "raw_array_method.modal:5:.*\[3\]u32 is one of the language's arrays, which have no methods" $EX/errors/raw_array_method.modal
expect_output "a []u8 has no methods" "raw_array_method.modal:7:.*\[\]u8 is one of the language's arrays" $EX/errors/raw_array_method.modal
DA=$EX/errors/dyn_arrays.modal
expect_output "[..]T is read only" "dyn_arrays.modal:3:.*a slice (\[..\]T) is read only" $DA
expect_output "[..]T: not a result yet" "dyn_arrays.modal:5:.*a slice (\[..\]T) is, for now" $DA
expect_output "[..]T: not a mutable local yet" "dyn_arrays.modal:7:.*a slice (\[..\]T) is, for now" $DA
expect_output "[..]T: not a mutable parameter" "dyn_arrays.modal:9:.*a slice (\[..\]T) is, for now" $DA
expect_output "{} is not an array's value" "zero_assign.modal:5:9.*is the zero value of a number, a bool, a struct or a slice; here it would be .3.u8" $EX/errors/zero_assign.modal
expect_output "{} needs a type from its place" "zero_assign.modal:6:10.*no type is known here" $EX/errors/zero_assign.modal
RA=$EX/errors/runtime_arrays.modal
expect_output "[n]T takes no value" "runtime_arrays.modal:3:16.*'a' starts zero" $RA
expect_output "[n]T is type-first" "runtime_arrays.modal:3:5.*declared type-first, .\[n\]T a." $RA
expect_output "[n]T with a value" "runtime_arrays.modal:7:15.*'b' starts zero" $RA
expect_output "[n]T: a length that is a number" "runtime_arrays.modal:11:6.*an array's length is a number, not bool" $RA
expect_output "[n]T is never assigned" "runtime_arrays.modal:16:7.*its elements are written" $RA
MV=$EX/errors/moves.modal
expect_output "moves: read after a move" "moves.modal:14:12.*'xs' was moved to 'ys' (line 13): it has one owner. Copy it with xs.copy(), or pass a reference (&xs)" $MV
expect_output "moves: a stage after a move" "moves.modal:19:5.*'xs' was moved to 'ys' (line 18)" $MV
expect_output "moves: passed by value" "moves.modal:25:16.*'xs' was moved to a parameter of 'take' (line 24)" $MV
expect_output "moves: into a literal's field, then &" "moves.modal:30:11.*'xs' was moved into the field 'items' (line 29)" $MV
expect_output "moves: by assignment" "moves.modal:37:12.*'xs' was moved to 'ys' (line 36)" $MV
expect_output "moves: not out of a field" "moves.modal:40:13.*'b.items' lives on (a field, an element or a module's variable)" $MV
expect_output "moves: not out of an element" "moves.modal:45:12.*'vs\[i\]' lives on" $MV
expect_output "moves: not out of a for's name" "moves.modal:51:14.*'v' is a for's name, an element of what it walks" $MV
expect_output "moves: moved in an arm, moved after" "moves.modal:61:12.*'xs' was moved to a parameter of 'take' (line 58)" $MV
expect_output "moves: not in a for's body" "moves.modal:66:19.*'xs' would move in a for's body" $MV
expect_output "moves: not from a literal" "moves.modal:73:15.*'xs' is a local of the function around this literal" $MV
expect_output "[n]T is not kept in a field" "moves.modal:80:23.*'buf' views an array whose length is known when it runs" $MV
expect_output "[n]T: nor a view of it" "moves.modal:86:11.*'v' views an array whose length is known when it runs" $MV
VE=$EX/errors/view_escapes.modal
expect_output "a view of a local array is not returned" "view_escapes.modal:10:12.*'v' views 'a', an array local to this function: its memory ends when the function returns, so it is not kept in the result" $VE
expect_output "nor a slice of it" "view_escapes.modal:14:13.*this slice views 'a', an array local to this function" $VE
expect_output "nor kept in a field through a reference" "view_escapes.modal:18:12.*this slice views 'a'.*not kept in a field" $VE
expect_output "nor in a module's variable" "view_escapes.modal:23:12.*'a' is an array local to this function: .*a view of it is not kept in a module's variable" $VE
expect_output "nor a writable slice in a returned literal" "view_escapes.modal:28:31.*this writable slice views 'a'" $VE
expect_output "nor a view of a type-first parameter" "view_escapes.modal:30:31.*this slice views 'a', a type-first parameter, the function's own copy of the caller's array" $VE
expect_output "nor a local struct that holds one" "view_escapes.modal:34:12.*'h' views 'a', an array local to this function" $VE
expect_output "nor a local rebound to one" "view_escapes.modal:40:12.*'t' views 'a'" $VE
expect_output "nor a reference to a local array" "view_escapes.modal:44:12.*this reference views 'a'" $VE
expect_output "a view does not outlive its block" "view_escapes.modal:50:18.*this slice views 'inner'.*its memory ends with its block, before 't' does, so it is not kept in 't'" $VE
expect_output "nor a slice of a local struct's array" "view_escapes.modal:58:17.*this slice views 's', a struct of this function's.*not kept in the result" $VE
expect_output "nor of a struct parameter's array" "view_escapes.modal:60:41.*this slice views 'b', a struct of this function's" $VE
expect_output "nor a local bound to a struct's array" "view_escapes.modal:65:12.*'v' views 's', a struct of this function's" $VE
expect_no_output "a struct behind a reference outlives the call" "view_escapes.modal:67:" $VE
expect_no_output "a struct holding an array is returned whole" "view_escapes.modal:7[0-2]:" $VE
VC=$EX/errors/view_calls.modal
expect_output "a view a call gives back is held to what it views" "view_calls.modal:13:12.*the result of 'first' views 'a', an array local to this function ('first' returns a view of its parameter 'xs').*not kept in the result" $VC
expect_output "nor a local bound to one" "view_calls.modal:18:12.*'v' views 'a'.*'first' returns a view" $VC
expect_output "nor through nested calls" "view_calls.modal:22:12.*'middle' returns a view of its parameter 'xs', and 'first' of its parameter 'xs'" $VC
expect_output "nor through a stage" "view_calls.modal:26:15.*the result of 'first' views 'a'" $VC
expect_output "nor a method's view of a local struct" "view_calls.modal:30:14.*the result of 'again' views 's', a struct of this function's.*'again' returns a view of 'self'" $VC
expect_output "nor in a field through a reference" "view_calls.modal:34:11.*not kept in a field" $VC
expect_output "nor in a local struct returned" "view_calls.modal:40:12.*'h' views 'a'.*'middle' returns a view" $VC
expect_output "nor in a module's variable" "view_calls.modal:44:12.*not kept in a module's variable" $VC
expect_output "nor through a recursion" "view_calls.modal:49:12.*the result of 'rest' views 'a'" $VC
expect_output "nor through a mutual recursion" "view_calls.modal:53:12.*the result of 'ping' views 'a'" $VC
expect_output "nor past the block of what it views" "view_calls.modal:59:13.*views 'inner'.*not kept in 't'" $VC
expect_output "nor of a type-first parameter" "view_calls.modal:63:27.*a type-first parameter.*give 'first' the caller's array" $VC
expect_no_output "what a result does not view, or lives on, is kept" "view_calls.modal:\(6[4-9]\|[7-9][0-9]\|10[0-1]\):" $VC
expect_output "a call that does not view hides none that does, in either order" "view_calls.modal:105:12.*'first' returns a view of its parameter 'xs', and 'second' of its parameter 'q'" $VC
expect_output "nor does the same array given twice" "view_calls.modal:109:12.*the result of 'second' views 'a'" $VC
expect_output "a call nested in itself 7 deep counts once" "view_calls.modal:115:12.*the result of 'first' views 'a'" $VC
expect_output "and 40 deep" "view_calls.modal:119:12.*the result of 'first' views 'a'" $VC
expect_output "7 calls deep: the 7th is taken as giving back a view" "view_calls.modal:130:12.*the result of 'v7' views 'a'.*'v1' returns a view" $VC
expect_output "more than 32 sources: merged, not let go" "view_calls.modal:167:12.*the result of 'last_of' views 'a1'.*the calls here may give back a view of it" $VC
VA=$EX/errors/view_arms.modal
expect_output "a view through a match arm: a slice of a local" "view_arms.modal:5:31.*this slice views 'a', an array local to this function.*not kept in the result" $VA
expect_output "nor a call's view in an arm" "view_arms.modal:9:30.*the result of 'first' views 'a'.*'first' returns a view of its parameter 'xs'" $VA
expect_output "nor a local bound to a match" "view_arms.modal:14:12.*'v' views 'a'.*'first' returns a view" $VA
expect_output "nor in the arms of a body" "view_arms.modal:18:13.*the result of 'first' views 'a'" $VA
expect_no_output "arms that give a parameter's view or a module's string are kept" "view_arms.modal:\(2[0-9]\|3[0-9]\):" $VA
VK=$EX/errors/view_keeps.modal
expect_output "a view given to a call that keeps it in a parameter's reference" "view_keeps.modal:21:14.*views 'a', an array local to this function: its memory ends when the function returns, but 'keep' keeps its parameter 's' in what its parameter 'v' refers to" $VK
expect_output "nor in a module's variable" "view_keeps.modal:26:11.*'a' is an array local.*'stash' keeps its parameter 's' in a module's variable" $VK
expect_output "nor through a call that passes it on" "view_keeps.modal:31:15.*'relay' keeps its parameter 's' in what its parameter 'h' refers to" $VK
expect_output "nor in a local struct that is then returned" "view_keeps.modal:38:12.*'h' views 'a'.*'keep' keeps its parameter 's' in what its parameter 'v' refers to" $VK
expect_output "nor in the struct behind a method's self" "view_keeps.modal:42:12.*'set' keeps its parameter 's' in 'self'" $VK
expect_output "nor a method's local struct read back" "view_keeps.modal:49:14.*'set' keeps its parameter 's' in 'self'.*not kept in the result" $VK
expect_output "nor pushed into a vec the caller owns" "view_keeps.modal:53:16.*'push' keeps its parameter 'v' in what its parameter 'xs' refers to" $VK
expect_output "nor kept in a holder declared before the array's block" "view_keeps.modal:60:23.*views 'inner'.*'keep' keeps its parameter 's'" $VK
expect_no_output "what outlives, or is kept where it ends with it, is legal" "view_keeps.modal:\(6[4-9]\|[7-9][0-9]\|1[0-9][0-9]\):" $VK
VKM=$EX/errors/view_keeps_many.modal
expect_output "a call with 42 arguments: the last is checked too" "view_keeps_many.modal:8:135.*views .a., an array local.*.stash. keeps its parameter .p29. in a module.s variable" $VKM
VKD=$EX/errors/view_keeps_deep.modal
expect_output "a view kept where a reference held in a local points" "view_keeps_deep.modal:20:19.*.keep. keeps its parameter .s. in" $VKD
expect_output "nor where what a parameter holds points" "view_keeps_deep.modal:26:20.*.keep_deep. keeps its parameter .s. in" $VKD
expect_output "nor in a writable view of structs" "view_keeps_deep.modal:31:19.*.keep_dyn. keeps its parameter .s. in" $VKD
expect_output "nor a method keeping it where its field points" "view_keeps_deep.modal:37:12.*.set. keeps its parameter .s. in" $VKD
expect_no_output "a holder of its own is legal" "view_keeps_deep.modal:\(4[0-9]\|5[0-9]\):" $VKD
VKL=$EX/errors/view_keeps_lent.modal
expect_output "a view kept in a buffer a struct borrows, through a call" "view_keeps_lent.modal:12:15.*'keep' keeps its parameter 's' in" $VKL
expect_output "nor stored directly in it" "view_keeps_lent.modal:18:21.*views 'a', an array local" $VKL
expect_no_output "a vec of its own is legal" "view_keeps_lent.modal:\(2[0-9]\|3[0-9]\):" $VKL
VKF=$EX/errors/view_keeps_literal.modal
expect_output "a function literal that keeps a view is named as one" "view_keeps_literal.modal:6:8.*but the function literal keeps its parameter 's' in a module's variable" $VKF
IF=$EX/errors/immutable_fields.modal
expect_output "a field of a bound local is immutable" "immutable_fields.modal:7:.*'v' is immutable (bound with \`v := ...\`)" $IF
expect_output "nor a field of a field" "immutable_fields.modal:9:.*'w' is immutable (bound with \`w := ...\`)" $IF
expect_output "nor a field of an element of a bound array" "immutable_fields.modal:12:.*'c' is immutable (bound with \`c := ...\`)" $IF
expect_output "nor a field of a name-first parameter" "immutable_fields.modal:16:.*'h' is immutable (a parameter declared \`h: T\`)" $IF
expect_output "nor a field of an element of a parameter" "immutable_fields.modal:20:.*'hs' is immutable (a parameter declared \`hs: T\`)" $IF
expect_output "nor a field of a field of a parameter" "immutable_fields.modal:24:.*'w' is immutable (a parameter declared \`w: T\`)" $IF
expect_output "nor a field of a bound module variable" "immutable_fields.modal:29:.*'g' is immutable (a module variable bound" $IF
expect_output "nor at the end of a 70-field chain" "immutable_fields.modal:105:.*'d' is immutable (a parameter declared \`d: T\`)" $IF
expect_no_output "type-first variables, and a write through a reference, are legal" "immutable_fields.modal:\(10[89]\|1[1-2][0-9]\):" $IF
IT=$EX/errors/immutable_through.modal
expect_output "a method that writes self is not called on a bound local" "immutable_through.modal:10:.*'v' is immutable (bound with .*'set' writes through the reference (its parameter 'self'" $IT
expect_output "nor on a name-first parameter" "immutable_through.modal:17:.*parameter 'h' is immutable.*'set' writes through" $IT
expect_output "a reference to an immutable is not kept in a local" "immutable_through.modal:12:.*'w' is immutable (bound with .:=.): a reference to it kept in a variable" $IT
expect_output "nor kept in a struct literal" "immutable_through.modal:44:.*'w' is immutable (bound with .:=.): a reference to it kept" $IT
expect_output "nor returned" "immutable_through.modal:49:.*'w' is immutable (bound with .:=.): a reference to it kept" $IT
expect_output "a typed self is a reference too" "immutable_through.modal:38:.*'v' is immutable (bound with .*'mut' writes through the reference (its parameter 'self'" $IT
expect_no_output "reading methods, references given to a reader, and type-first variables are legal" "immutable_through.modal:\(2[0-9]\|30\):" $IT
VL=$EX/errors/view_literal.modal
expect_output "a one-line literal gives back a view of its parameter" "view_literal.modal:7:12.*the result of .g. views .a., an array local.*.g. returns a view of its parameter .x." $VL
expect_no_output "a literal given a module string, or used in place, is legal" "view_literal.modal:\(1[0-9]\|2[0-9]\):" $VL
SE=$EX/errors/struct_equal.modal
expect_output "== of structs: a view is not compared" "struct_equal.modal:13:13.*'==' compares two named field by field.*'name' is \[\]u8" $SE
expect_output "== of structs: an owner is not compared" "struct_equal.modal:15:13.*'items' is own, an owner of its memory" $SE
expect_output "== of structs: a reference is not compared" "struct_equal.modal:17:13.*'r' is \*pt" $SE
SL=$EX/errors/slices.modal
expect_output "a slice's start past the end" "slices.modal:4:12.*the slice's start 6 is past the end of \[5\]u32" $SL
expect_output "a slice's end past the array" "slices.modal:5:14.*the slice's end 7 is past the end" $SL
expect_output "a []u8 slice is read only" "slices.modal:8:10.*a \[\]u8 is read only" $SL
expect_output "== of views: numbers and bools" "slices.modal:13:49.*'==' cannot be applied to \[..\]pair and \[..\]pair: two views are equal when their bytes are" $SL
SW=$EX/errors/slices_write.modal
expect_output "a slice that reads is not written" "slices_write.modal:3:11.*is read only: .&x\[1..\]. makes one that writes" $SW
expect_output "a slice that writes needs a mutable array" "slices_write.modal:11:11.*'a' is immutable: a slice that writes" $SW
expect_output "& does not make a read slice write" "slices_write.modal:13:11.*a slice that reads cannot be made one that writes" $SW
expect_output "a *[..]T parameter takes &x[1..]" "slices_write.modal:14:10.*should be \*\[..\]u32, but it is \[..\]u32" $SW
BF=$EX/errors/body_field.modal
expect_output "one nameless field per struct" "body_field.modal:4:5.*a struct has one nameless field" $BF
expect_output "the nameless field is an array or a slice" "body_field.modal:7:5.*nameless field is its body, an array or a slice" $BF
expect_output "a value without a name needs a nameless field" "body_field.modal:11:17.*a value without a name is a struct's nameless field" $BF
TF=$EX/errors/type_functions.modal
expect_output "a type function is given its types" "type_functions.modal:9:8.*'pair' is a type function: give it its types" $TF
expect_output "a type function takes as many types as it has" "type_functions.modal:10:8.*'pair' takes 1 type, and 2 are given" $TF
expect_output "only a type function is applied" "type_functions.modal:11:8.*'point' is not a type function" $TF
SW=$EX/errors/slice_words.modal
expect_output "only a held slice has its .len assigned" "slice_words.modal:5:12.*only a slice a field holds has its" $SW
expect_output "a held slice's .len: the field is mutable" "slice_words.modal:9:14.*'xs' is immutable" $SW
expect_output "a held slice's .len is a u64" "slice_words.modal:13:12.*cannot assign bool to a slice's len" $SW
IR=$EX/errors/immutable_refs.modal
expect_output "an immutable array is not given to a writer" "immutable_refs.modal:17:11.*local 'a' is immutable.*'fill' writes through the reference" $IR
expect_output "a bound struct is not given to a writer" "immutable_refs.modal:19:11.*'q' is immutable (bound with.*'setx' writes" $IR
expect_output "a stage does not give an immutable vec to push" "immutable_refs.modal:22:5.*local 'xs' is immutable.*'push' writes through the reference the call takes of it" $IR
expect_no_output "a reader may take a reference to an immutable" "immutable_refs.modal:20:" $IR
expect_output "a bound module variable is not given to a writer" "immutable_refs.modal:23:11.*module variable 'g' is immutable (bound with.*'setx' writes" $IR
expect_output "a type-last module array's element is not given to a writer" "immutable_refs.modal:24:11.*module variable 'h' is immutable (declared .h: T.)" $IR
expect_no_output "a reader may take a reference to an immutable module variable" "immutable_refs.modal:25:" $IR
expect_no_output "a type-first module variable is given to a writer" "immutable_refs.modal:26:" $IR
BC=$EX/errors/bound.modal
expect_output "bound: a bound call takes no arguments" "bound.modal:7:.*holds a call with its arguments already given" $BC
expect_output "bound: a bound call is not its result" "bound.modal:8:.*cannot be applied to function inc and int" $BC
expect_output "bound: no array is bound by its address" "bound.modal:10:.*an array is passed by its address" $BC
FI=$EX/errors/field_index.modal
expect_output "field: the number is one of the fields" "field_index.modal:12:.*cannot compute for this call: .*assert(u64(i) < self.fields) is false" $FI
expect_output "field: a number its caller knows only when it runs" "field_index.modal:14:.*'at' takes this argument while compiling" $FI
expect_output "field: of the struct its type says" "field_index.modal:15:.*argument 2 of 'field' should be \*u8, but it is \*rec" $FI
if $BIN $FI 2>&1 | grep -q "^error \[[^]]*type.modal:"; then
    echo "FAIL  field: a specialization whose types cannot be computed is not checked further"
    fail=1
else
    echo "ok    field: a specialization whose types cannot be computed is not checked further"
fi
FU=$EX/run/field_use.modal
expect_output "fields: one nothing reads has no bytes" "field_use.modal:10  item.tag  never read" $FU --audit
expect_output "fields: one always the same constant is that constant" "field_use.modal:12  item.bias  always -4" $FU --audit
expect_output "fields: std's assert makes no struct at zero" "field_use.modal:8  item.id  always 1" $FU --audit
if $BIN --audit $FU 2>&1 | grep -q "made\.\|item.hits"; then
    echo "FAIL  fields: a field read and written with values, or of a struct sizeof looks at, keeps its bytes"
    fail=1
else
    echo "ok    fields: a field read and written with values, or of a struct sizeof looks at, keeps its bytes"
fi
expect_output "audit: dependencies between domains" "domains -> geo: point point.x point.y span span.lo span.hi span.new span.width" $DM --audit
expect_output "audit: an index the compiler cannot prove is listed" "arrays.modal:12:33: index out of range (0 to 3)  (in sum)" $EX/run/arrays.modal --audit
expect_output "audit: recursion that grows the stack" "^  .*arrays.modal:20  fill" $EX/run/arrays.modal --audit
expect_output "audit: a divisor the compiler cannot prove" "divide.modal:5:14: division by zero  (in d)" $EX/run/divide.modal --audit
expect_output "audit: functions run only while compiling" "guards.modal:12  fact" $EX/run/guards.modal --audit
expect_output "audit: an assert left for run time" "guards.modal:27:5: assert(n < 4) is false" $EX/run/guards.modal --audit
expect_output "audit: the writes to the system" "main  9 writes" $EX/run/guards.modal --audit
if $BIN --sig $DM 2>&1 | grep -q "reads"; then
    echo "FAIL  visibility: the contract holds only what is used"
    fail=1
else
    echo "ok    visibility: the contract holds only what is used"
fi
expect_output "an index out of range stops the program with its place (C)" "arrays.modal:51:12: index out of range (0 to 3)" $EX/run/arrays.modal --run
expect_output "an index out of range stops the program with its place (native)" "arrays.modal:51:12: index out of range (0 to 3)" $EX/run/arrays.modal --backend native --run
expect_output "clauses take disjoint values" "clauses_disjoint.modal:2:.*this clause takes values the clause at line 1 takes too" $EX/errors/clauses_disjoint.modal
expect_output "a nil clause set may leave values (a warning)" "clauses_disjoint.modal:5:.*no clause takes the other values" $EX/errors/clauses_disjoint.modal --warn
expect_no_output "an error before the bodies gives no stray '{' reports" "expected '\{' to start a block" $EX/errors/clauses_disjoint.modal
expect_output "arms: a range with names at its ends takes values" "arm_forms.modal:51:.*this range takes no value" $EX/errors/arm_forms.modal
expect_output "comptime_depth is configuration of the domain" "budget_ct/main.modal:3:.*nest deeper than comptime_depth = 5" $EX/errors/budget_ct/main.modal
expect_output "configuration is a compile-time value" "ctvalues/main.modal:3:.*'version' is configuration of the domain, a compile-time value" $EX/errors/ctvalues/main.modal
expect_output "a target fact is a compile-time value" "ctvalues/main.modal:6:.*'ptr_size' is a fact of the target" $EX/errors/ctvalues/main.modal
for backend in c native x86_64; do
    [ $backend = native ] && ! { [ "$(uname -m)" = arm64 ] || [ "$(uname -m)" = aarch64 ]; } && continue
    [ $backend = x86_64 ] && ! { [ "$(uname -m)" = x86_64 ] || arch -x86_64 /usr/bin/true 2>/dev/null; } && continue
    if $BIN --backend $backend --run $EX/run/target/main.modal 2>&1 | cmp -s - $EX/run/target/main.expected; then
        echo "ok    target and config values at compile time ($backend)"
    else
        echo "FAIL  target and config values at compile time ($backend)"
        fail=1
    fi
done
# With no --target, the target is this machine: its CPU and its system.
host_os=macos
[ "$(uname -s)" = Linux ] && host_os=linux
if [ "$(uname -m)" = arm64 ]; then
    expect_output "target.arch is the machine compiled for (arm64)" "^arm64 $host_os arm$" $EX/run/target/arch.modal --backend native --run
fi
if arch -x86_64 /usr/bin/true 2>/dev/null || [ "$(uname -m)" = x86_64 ]; then
    expect_output "target.arch is the machine compiled for (x86-64)" "^x86_64 $host_os intel$" $EX/run/target/arch.modal --backend x86_64 --run
fi
expect_output "a mod.modal function is compile time only" "compiled/main.modal:3:.*'square' is declared in mod.modal, so it runs only in the compiler" $EX/errors/compiled/main.modal
expect_output "a mod.modal function is internal to its domain" "outside.modal:2:.*'twice' is a function of inner's mod.modal" $EX/errors/compiled/outside.modal
for backend in c native x86_64; do
    [ $backend = native ] && ! { [ "$(uname -m)" = arm64 ] || [ "$(uname -m)" = aarch64 ]; } && continue
    [ $backend = x86_64 ] && ! { [ "$(uname -m)" = x86_64 ] || arch -x86_64 /usr/bin/true 2>/dev/null; } && continue
    if $BIN --backend $backend --run $EX/run/compiled/main.modal 2>&1 | cmp -s - $EX/run/compiled/main.expected; then
        echo "ok    mod.modal functions run in the compiler ($backend)"
    else
        echo "FAIL  mod.modal functions run in the compiler ($backend)"
        fail=1
    fi
done
expect_output "identical functions are folded into one" "^functions .* 1 folded into an identical one" $EX/run/same.modal --backend native -o "$BG" --stats
expect_output "the value stack is sized exactly from the call graph" "^memory .*value stack 16 B (2 slots, exact)" $EX/run/counter.modal --backend native -o "$BG" --stats
expect_output "a recursive program says which function has no known depth" "'fact' calls itself" $EX/run/patterns.modal --backend native -o "$BG" --stats
expect_output "a program within its budgets compiles" "^ok: .*small.modal" $EX/budget/small.modal --backend native -o "$BG"
expect_output "code over max_code is an error" "deep.modal:21:.*code is [0-9]* bytes, over max_code = 1200" $EX/budget/deep.modal --backend native -o "$BG"
expect_output "memory over max_ram is an error, with what it is made of" "deep.modal:21:.*over max_ram = 512 (build.modal): value stack 24, output buffer 64, 2 nested calls" $EX/budget/deep.modal --backend native -o "$BG"
rm -f "$BG"
BM=${TMPDIR:-/tmp}/modal-test-bare-$$
expect_output "a nil no arm takes is an error" "nil_untaken.modal:12:.*'find' can give nil, and no arm takes it: add \`nil: ...\`" $EX/errors/nil_untaken.modal
expect_output "a call that can give nil, unconsumed, is an error" "nil_untaken.modal:13:.*'find' gives a value or nil, and nothing here takes its nil" $EX/errors/nil_untaken.modal
expect_output "a nil result has no error side" "nil_untaken.modal:14:.*'find' gives a value or nil, never an error" $EX/errors/nil_untaken.modal
expect_output "a nil result is not a boundary" "nil_untaken.modal:15:.*'find' gives a value or nil, not an error" $EX/errors/nil_untaken.modal
expect_output "a nil passed on keeps its value type" "nil_untaken.modal:9:.*this call gives u64 or nil, and this function u32 or nil" $EX/errors/nil_untaken.modal
expect_output "a setting of the build is refused in mod.modal" "build_key/mod.modal:2:.*'max_ram' is the build's, not the domain's: write it in build.modal" $EX/errors/build_key/main.modal
expect_output "bare metal needs a memory map" "bare.modal:2:.*runs without a system: its build.modal gives the memory map" $EX/errors/bare.modal --target arm64-none -o "$BM"
expect_output "bare metal has no system output: print needs an out" "hello.modal:5:.*arm64-none has no system output" $EX/run/hello.modal --target arm64-none -o "$BM"
expect_output "the memory map is the budget" "^memory .*ram 1376 B" $EX/board/blink.modal --target arm64-none -o "$BM" --stats
rm -f "$BM"
expect_output "an unknown target is rejected with the known ones" "unknown target 'mips'. Known targets: arm64-macos" $EX/run/hello.modal --target mips
OUT=${TMPDIR:-/tmp}/modal-test-$$.c
if $BIN -o "$OUT" $EX/run/counter.modal >/dev/null 2>&1 && ${CC:-cc} -std=c99 -Wall -Wextra -Werror -o "$OUT.bin" "$OUT" 2>/dev/null; then
    echo "ok    generated C builds with -Wall -Wextra -Werror"
else
    echo "FAIL  generated C builds with -Wall -Wextra -Werror"
    fail=1
fi
rm -f "$OUT" "$OUT.bin"
msg=$($BIN -o "$OUT" $EX/main.modal 2>&1)
if echo "$msg" | grep -q "backend c: .* is not supported yet" && [ ! -e "$OUT" ]; then
    echo "ok    unsupported construct is reported and no file is left behind"
else
    echo "FAIL  unsupported construct is reported and no file is left behind"
    fail=1
fi

check "a bare import name is found in the folders above" $BIN $EX/example/inner/up.modal

# the deferred pipeline (default) and the eager one must produce the same program
A=${TMPDIR:-/tmp}/modal-test-a-$$.c
B=${TMPDIR:-/tmp}/modal-test-b-$$.c
if $BIN -o "$A" $EX/run/counter.modal >/dev/null 2>&1 && $BIN --eager -o "$B" $EX/run/counter.modal >/dev/null 2>&1 && cmp -s "$A" "$B"; then
    echo "ok    deferred and eager pipelines generate identical C"
else
    echo "FAIL  deferred and eager pipelines generate identical C"
    fail=1
fi
rm -f "$A" "$B"

# --cache: a cold run, a warm run and no cache at all must say exactly the same thing
MC=${TMPDIR:-/tmp}/modal-test-cache-$$
for f in main.modal calls.modal errors/calls.modal; do
    plain=$($BIN $EX/$f 2>&1)
    cold=$(MODAL_CACHE=$MC $BIN --cache $EX/$f 2>&1)
    warm=$(MODAL_CACHE=$MC $BIN --cache $EX/$f 2>&1)
    if [ "$plain" = "$cold" ] && [ "$plain" = "$warm" ]; then
        echo "ok    --cache gives the same result for $f"
    else
        echo "FAIL  --cache gives the same result for $f"
        fail=1
    fi
done
rm -rf "$MC"
expect_output "bodies are not kept in memory" "nodes kept [78][0-9] " $EX/run/counter.modal --stats
expect_output "eager mode keeps the whole tree" "nodes kept 1[0-9][0-9] " $EX/run/counter.modal --stats --eager
expect_output "phase timing" "^total .* MB/s of source" $EX/run/counter.modal --time

expect_fail "syntax errors are reported" $EX/errors/syntax.modal
expect_output "malformed alias" "expected an alias name after 'as'" $EX/errors/syntax.modal
expect_output "recovery inside the import list" "expected a name in the import list" $EX/errors/syntax.modal
expect_output "no visibility sections" "there are no .pub:. / .mut:. sections" $EX/errors/syntax.modal
expect_output "statements need a separator" "expected a newline or ';' between statements" $EX/errors/syntax.modal
expect_output "immutable method defined twice" "'area' is already declared at line 15" $EX/errors/syntax.modal
expect_output "overload with the same signature" "'twice' is already declared at line 24 with the same" $EX/errors/syntax.modal
expect_output "self of a foreign type" "the type of .self. must be this module" $EX/errors/syntax.modal
expect_output "untyped parameter" "parameter 'a' needs a type" $EX/errors/syntax.modal

# Scale (context.md §70): limits that were fixed, and what a large program must not pay for.
# Each program is generated here; every one runs on C and native and must give the same output.
SC=${TMPDIR:-/tmp}/modal-scale-$$
mkdir -p "$SC"
scale_same() { # description, file, expected output
    c_out=$($BIN -b c --run "$2" 2>&1)
    n_out=$($BIN --backend native --run "$2" 2>&1)
    if [ "$c_out" = "$3" ] && [ "$n_out" = "$3" ]; then
        echo "ok    $1"
    else
        echo "FAIL  $1 (c: $(echo "$c_out" | head -1 | cut -c1-100); native: $(echo "$n_out" | head -1 | cut -c1-100))"
        fail=1
    fi
}
awk 'BEGIN { print "print := import(\"std\").io.print\nu64 seed = 1\nf(a: u64): u64 {"
    for (i = 0; i < 600; i++) printf "    u64 x%d = a + %d\n", i, i
    print "    return x0 + x599\n}\nmain(): u8 {\n    print(f(seed))\n    return 0\n}" }' > "$SC/locals.modal"
scale_same "600 locals in one function (the limit was 256 in the check, 512 in the lowering)" "$SC/locals.modal" "601"
awk 'BEGIN { print "print := import(\"std\").io.print\nu64 seed = 7\nu64 f(u64 k) {\n    return if k {"
    for (i = 0; i < 6000; i++) printf "        %d: %d,\n", i * 3, i
    print "        _: 0,\n    }\n}\nmain(): u8 {\n    print(f(seed * 3), f(seed))\n    return 0\n}" }' > "$SC/arms.modal"
scale_same "6,000 arms: flat in C (clang crashed on the else-if chain), past 4,096 labels on native" "$SC/arms.modal" "7 0"
awk 'BEGIN { print "print := import(\"std\").io.print\nu64 seed = 0"
    for (i = 0; i < 40; i++) printf "bad%d: error\n", i
    for (i = 0; i < 40; i++) printf "f%d(u64 a): u64, error {\n    if a { 0: return bad%d, _: return a }\n}\n", i, i
    print "main(): u8 {"
    for (i = 0; i < 40; i++) printf "    n%d, e%d := f%d(seed)\n    print(e%d)\n", i, i, i, i
    print "    return 0\n}" }' > "$SC/errors.modal"
scale_same "print(e) with 40 error names: one routine, not a chain per print" "$SC/errors.modal" "$(awk 'BEGIN { for (i = 0; i < 40; i++) printf "bad%d\n", i }')"
expect_output "the names of print(e) are a routine made once" "^fn out.error " "$SC/errors.modal" --backend native -o "$SC/errors" --mir
awk 'BEGIN { print "print := import(\"std\").io.print\ntype := import(\"std\").type"
    for (i = 0; i < 300; i++) printf "s%d: struct { u64 a, u64 b }\n", i
    print "first(T: type, a: *T): u64 { return a.a + a.b }"
    for (i = 0; i < 300; i++) printf "g%d(n: u64): u64 {\n    x := s%d{ a: n, b: %d }\n    return first(s%d, &x)\n}\n", i, i, i, i
    print "u64 seed = 1\nmain(): u8 {\n    print(g0(seed), g299(seed))\n    return 0\n}" }' > "$SC/specs.modal"
scale_same "one generic made for 300 types (the limit was 256 per generic)" "$SC/specs.modal" "1 300"
awk 'BEGIN { print "print := import(\"std\").io.print"
    for (i = 0; i < 3000; i++) printf "u64 f(u64 %d): %d\n", i * 2, i
    print "u64 f(u64 k): 7\nu64 seed = 9\nmain(): u8 {\n    print(f(seed * 222), f(seed))\n    return 0\n}" }' > "$SC/clauses.modal"
scale_same "3,000 clauses of one function: declared, ordered, checked and named in linear time" "$SC/clauses.modal" "999 7"
printf 'u8 k(u8 0..10): 1\nu8 k(u8 10..): 2\nu8 k(u8 20..30): 3\nu8 k(u8 3): 4\nu8 k(u8 n): 5\nu8 main(): k(1)\n' > "$SC/overlap.modal"
expect_output "clauses that overlap are found by sorting, not by pairs" "overlap.modal:3:.*takes values the clause at line 2 takes too" "$SC/overlap.modal"
expect_output "a clause inside an earlier range is found too" "overlap.modal:4:.*takes values the clause at line 1 takes too" "$SC/overlap.modal"
printf 'used(a: u64): u64 { return helper(a) * 3 }\nhelper(a: u64): u64 { return a + 1 }\nunused(a: u64): u64 { return a * 5 }\nalso_unused(a: u64): u64 { return unused(a) }\n' > "$SC/lib.modal"
printf 'print := import("std").io.print\nused := import("./lib").used\nu64 seed = 2\nmain(): u8 {\n    print(used(seed))\n    return 0\n}\n' > "$SC/unreached.modal"
printf 'print := import("std").io.print\nlib := import("./lib")\nu64 seed = 2\nmain(): u8 {\n    print(lib.used(seed))\n    return 0\n}\n' > "$SC/whole.modal"
scale_same "a file's function bound by name runs (and what it calls)" "$SC/unreached.modal" "9"
expect_no_output "a function of another file main cannot reach is not lowered" "^fn unused " "$SC/unreached.modal" --backend native -o "$SC/unreached" --mir
expect_output "a file imported as a module is lowered whole" "^fn also_unused " "$SC/whole.modal" --backend native -o "$SC/whole" --mir
expect_output "only what main reaches after inlining is generated (used and helper are in main)" "^functions 1 " "$SC/unreached.modal" --backend native -o "$SC/unreached" --stats
expect_output "a whole module's functions main does not reach are not generated" "^functions 1 " "$SC/whole.modal" --backend native -o "$SC/whole" --stats
export MODAL_EMIT=eager
expect_output "MODAL_EMIT=eager generates every function lowered, as before" "^functions 5 " "$SC/whole.modal" --backend native -o "$SC/whole" --stats
unset MODAL_EMIT
awk 'BEGIN { print "print := import(\"std\").io.print\nu64 seed = 3"
    split("cold hot", names, " ")
    for (k = 1; k <= 2; k++) { printf "%s(a: u64, b: u64): u64 {\n    return 0", names[k]
        for (j = 0; j < 12; j++) printf " + (a + %d) * (b + %d)", j + k, j + 1
        print "\n}" }
    print "run(i: u64, acc: u64): u64 {\n    if i { 0: return acc, _: return run(i - 1, acc + hot(acc, i)) }\n}"
    print "main(): u8 {\n    print(run(5, cold(seed, seed)))\n    return 0\n}" }' > "$SC/order.modal"
got=$(MODAL_ORDER=print $BIN --backend native -o "$SC/order" "$SC/order.modal" 2>&1 | grep '^order' | tr '\n' ' ')
if [ "$got" = "order main order run order hot order cold " ]; then
    echo "ok    the functions main reaches are generated callers first, the loop and what it calls before the rest"
else
    echo "FAIL  the functions main reaches are generated callers first, the loop and what it calls before the rest (got: $got)"
    fail=1
fi
got=$(MODAL_ORDER=lowered,print $BIN --backend native -o "$SC/order" "$SC/order.modal" 2>&1 | grep '^order' | tr '\n' ' ')
if [ "$got" = "order cold order hot order run order main " ]; then
    echo "ok    MODAL_ORDER=lowered generates them in the order lowered, as before"
else
    echo "FAIL  MODAL_ORDER=lowered generates them in the order lowered, as before (got: $got)"
    fail=1
fi
if [ "$(uname -s)" = Linux ]; then # (the counters are written with Linux's system calls)
    rm -f "$SC/order.prof" "$SC/order.prof.keys"
    MODAL_PROFILE_GEN="$SC/order.prof" $BIN --backend native -o "$SC/order.gen" "$SC/order.modal" >/dev/null 2>&1
    out=$("$SC/order.gen" 2>&1)
    got="$(sed 's/.*://' "$SC/order.prof.keys" 2>/dev/null | tr '\n' ' ')$(od -An -tu8 -w16 "$SC/order.prof" 2>/dev/null | tr -s ' \n' ' ')"
    # (then the blocks of each function with more than one: run's loop test entered 6 times, its
    # body 5, its exit once, its trailing return never; the test fell into the body 5 times)
    if [ "$out" = "23490868360140" ] && [ "$got" = "cold#0 hot#0 run#0 main#0 run#0  1 0 5 0 1 5 1 0 6 5 1 0 5 " ]; then
        echo "ok    MODAL_PROFILE_GEN: the program counts each function's entries, loop turns and blocks, and writes them when main returns"
    else
        echo "FAIL  MODAL_PROFILE_GEN: the program counts each function's entries, loop turns and blocks, and writes them when main returns (got: $out / $got)"
        fail=1
    fi
    got=$(MODAL_PROFILE_PRINT=1 MODAL_PROFILE_USE="$SC/order.prof" MODAL_ORDER=print $BIN --backend native -o "$SC/order" "$SC/order.modal" 2>&1 | grep '^order\|^profile' | tr '\n' ' ')
    if [ "$got" = "profile 4 of 4 functions measured order main order run order hot order cold " ]; then
        echo "ok    MODAL_PROFILE_USE: the next compilation finds every function in the profile"
    else
        echo "FAIL  MODAL_PROFILE_USE: the next compilation finds every function in the profile (got: $got)"
        fail=1
    fi
    # mid has 65 instructions, past what the lowering incorporates without a profile; the profile
    # shows run calling it 2,000 times, so it goes into run
    awk 'BEGIN { printf "print := import(\"std\").io.print\nu64 seed = 3\nmid(a: u64, b: u64): u64 {\n    return 0"
        for (j = 0; j < 16; j++) printf " + (a + %d) * (b + %d)", j, j + 1
        print "\n}\nrun(i: u64, acc: u64): u64 {\n    if i { 0: return acc, _: return run(i - 1, acc + mid(acc, i)) }\n}"
        print "main(): u8 {\n    print(run(2000, seed))\n    return 0\n}" }' > "$SC/hot.modal"
    rm -f "$SC/hot.prof" "$SC/hot.prof.keys"
    MODAL_PROFILE_GEN="$SC/hot.prof" $BIN --backend native -o "$SC/hot.gen" "$SC/hot.modal" >/dev/null 2>&1
    "$SC/hot.gen" >/dev/null 2>&1
    plain=$($BIN --backend native -o "$SC/hot" "$SC/hot.modal" --stats 2>&1 | grep -o '^functions [0-9]*')
    used=$(MODAL_PROFILE_USE="$SC/hot.prof" $BIN --backend native -o "$SC/hot2" "$SC/hot.modal" --stats 2>&1 | grep -o '^functions [0-9]*')
    out=$("$SC/hot2" 2>&1)
    if [ "$plain" = "functions 3" ] && [ "$used" = "functions 2" ] && [ "$out" = "2852779844379889859" ]; then
        echo "ok    MODAL_PROFILE_USE: a larger function called from a hot loop is incorporated into it"
    else
        echo "FAIL  MODAL_PROFILE_USE: a larger function called from a hot loop is incorporated into it (got: $plain / $used / $out)"
        fail=1
    fi
    # step's last arm is taken 4,092 turns in 4,096 and is tested last: with the profile its blocks
    # come first, so every test before it falls through (the first branch goes to arm 0, now a jz)
    printf 'print := import("std").io.print\nstep(i: u64, acc: u64): u64 {\n    if i - i / 1024 * 1024 { 0: return acc * 3 + 1, 1: return acc / 2 + 9, 2: return acc * 5 + i, 3: return acc + i * i, _: return acc + i }\n}\nrun(i: u64, acc: u64): u64 {\n    if i { 0: return acc, _: return run(i - 1, step(i, acc)) }\n}\nmain(): u8 {\n    print(run(4096, 7))\n    return 0\n}\n' > "$SC/arms.modal"
    rm -f "$SC/arms.prof" "$SC/arms.prof.keys"
    MODAL_PROFILE_GEN="$SC/arms.prof" $BIN --backend native -o "$SC/arms.gen" "$SC/arms.modal" >/dev/null 2>&1
    "$SC/arms.gen" >/dev/null 2>&1
    first=$(MODAL_PROFILE_PRINT=1 MODAL_PROFILE_INLINE=0 MODAL_PROFILE_USE="$SC/arms.prof" $BIN --backend native -o "$SC/arms2" "$SC/arms.modal" 2>&1 | sed -n '/^blocks by the profile/,$p' | grep -m1 -o '^    j[a-z]*')
    plain=$($BIN --backend native -o "$SC/arms" "$SC/arms.modal" >/dev/null 2>&1 && "$SC/arms" 2>&1)
    out=$("$SC/arms2" 2>&1)
    if [ "$first" = "    jz" ] && [ "$out" = "$plain" ] && [ -n "$out" ]; then
        echo "ok    MODAL_PROFILE_USE: the blocks a run took fall through, in the order measured"
    else
        echo "FAIL  MODAL_PROFILE_USE: the blocks a run took fall through, in the order measured (got: $first / $plain / $out)"
        fail=1
    fi
fi
awk 'BEGIN { n = 100000
    for (i = 0; i < n; i++) printf "[]u8 f%d(xs: []u8): f%d(xs)\n", i, i + 1
    printf "[]u8 f%d(xs: []u8): xs[..1]\nmain(): u8 { [3]u8 a = {}\n v := f0(a)\n return u8(v.len) }\n", n }' > "$SC/chain.modal"
if (ulimit -s 8192; $BIN "$SC/chain.modal" 2>&1) | grep -q "^ok: .*100002 declarations"; then
    echo "ok    a chain of 100,000 functions calling the next is ordered without the C stack (8 MB)"
else
    echo "FAIL  a chain of 100,000 functions calling the next is ordered without the C stack (8 MB)"
    fail=1
fi
awk 'BEGIN { printf "main(): u8 {\n    v := 1"; for (i = 0; i < 300000; i++) printf " + 1"; print "\n    return 0\n}" }' > "$SC/plus.modal"
if (ulimit -s 8192; $BIN "$SC/plus.modal" 2>&1) | grep -q "expression nested too deeply (limit is 2000 levels)"; then
    echo "ok    a chain of 300,000 terms is refused with an error, not a crash (8 MB)"
else
    echo "FAIL  a chain of 300,000 terms is refused with an error, not a crash (8 MB)"
    fail=1
fi
awk 'BEGIN { printf "main(): u8 {\n    v := 1"; for (i = 0; i < 1500; i++) printf " + 1"; print "\n    return u8(v - 1501)\n}" }' > "$SC/plus1500.modal"
if (ulimit -s 65536; $BIN "$SC/plus1500.modal" 2>&1) | grep -q "^ok: "; then
    echo "ok    a chain of 1,500 terms compiles"
else
    echo "FAIL  a chain of 1,500 terms compiles"
    fail=1
fi
awk 'BEGIN { print "f(x: u8): u8 { return x }\nmain(): u8 {\n    v := 1"; for (i = 0; i < 300000; i++) printf ".(f)"; print "\n    return 0\n}" }' > "$SC/stage.modal"
if (ulimit -s 8192; $BIN "$SC/stage.modal" 2>&1) | grep -q "expression nested too deeply (limit is 2000 levels)"; then
    echo "ok    a chain of 300,000 stages is refused with an error, not a crash (8 MB)"
else
    echo "FAIL  a chain of 300,000 stages is refused with an error, not a crash (8 MB)"
    fail=1
fi
awk 'BEGIN { print "f(x: u8): u8 { return x }\nmain(): u8 {\n    v := 1"; for (i = 0; i < 1500; i++) printf ".(f)"; print "\n    return 0\n}" }' > "$SC/stage1500.modal"
if (ulimit -s 65536; $BIN "$SC/stage1500.modal" 2>&1) | grep -q "^ok: "; then
    echo "ok    a chain of 1,500 stages compiles"
else
    echo "FAIL  a chain of 1,500 stages compiles"
    fail=1
fi
awk 'BEGIN { print "main(): u8 {\n    u8 v = 1"; printf "    if v == 0 { v = 1 }"; for (i = 0; i < 20000; i++) printf " else if v == 2 { v = 1 }"; print "\n    return 0\n}" }' > "$SC/elseif.modal"
if (ulimit -s 8192; $BIN "$SC/elseif.modal" 2>&1) | grep -q "too many else-if branches (limit is 500)"; then
    echo "ok    a chain of 20,000 else-if is refused with an error, not a crash (8 MB)"
else
    echo "FAIL  a chain of 20,000 else-if is refused with an error, not a crash (8 MB)"
    fail=1
fi
awk 'BEGIN { print "main(): u8 {\n    u8 v = 1"; printf "    if v == 0 { v = 1 }"; for (i = 0; i < 375; i++) printf " else if v == 2 { v = 1 }"; print "\n    return 0\n}" }' > "$SC/elseif375.modal"
if (ulimit -s 8192; $BIN --backend native --target x86_64-linux -o "$SC/elseif375.elf" "$SC/elseif375.modal" 2>&1) | grep -q "^ok: "; then
    echo "ok    a chain of 375 else-if compiles"
else
    echo "FAIL  a chain of 375 else-if compiles"
    fail=1
fi
$BIN "$EX/errors/slow_ct/main.modal" > "$SC/slow.out" 2>&1 &
slow=$!
sleep 1
kill -TERM $slow 2>/dev/null
wait $slow 2>/dev/null
if grep -q "^compile-time hello before the loop$" "$SC/slow.out"; then
    echo "ok    a compilation stopped by SIGTERM in a long compile-time loop writes what it printed"
else
    echo "FAIL  a compilation stopped by SIGTERM in a long compile-time loop writes what it printed"
    fail=1
fi
rm -rf "$SC"

if [ $fail -eq 0 ]; then
    echo "all v2 checks passed"
fi
exit $fail
