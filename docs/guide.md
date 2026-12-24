# Working with Modal

A short guide to the language as it is today (compiler v2), then what is missing. The full
design record is `docs/context.md`; plans are `docs/p.md`, `docs/comptime.md`, `docs/guards.md`.

## 1. Build and run

```
make                                   # builds ./modal
./modal file.modal                     # check only: errors, or one line saying what was verified
./modal --run file.modal               # build with cc (C backend, the reference) and run
./modal --backend native --run f.modal # machine code, run in memory (~1.7 ms end to end)
MODAL_REGS=0 ./modal ...               # the same without register allocation (to compare)
./modal --backend native -o prog f.modal            # a signed macOS executable, no toolchain
./modal --target arm64-linux -o prog f.modal        # also x86_64-linux, x86_64-macos
./modal --target arm64-none -o image f.modal        # bare metal, from mod.modal's memory map
make test                              # the suite;  make bench   the performance table
# working on the compiler itself: docs/development.md
```

Useful flags:
- `--stats`: code, RAM and memory.
- `--time`: phases.
- `--mir`: the lowered code.
- `--sig`: each domain's contract, with each function's kind: `both` (it can run in the compiler
  too), or `run time` and why (it prints, touches a device, or uses a mutable module variable).
- `--syms`, `--ast`.

## 2. The one rule: where you write it decides

The position of a type decides whether a name can change:

```
limit: u8 = 7        -- type last: immutable
u8 hits              -- type first: mutable (starts at zero)
u64 total = 1000     -- type first, with a value
n := 5               -- bound to a value: immutable, its type taken from the value
origin: point = {}   -- `{}`: the type's zero value (0, every field 0, every element 0)
```

The same rule applies to fields, parameters (`a: u8` cannot be assigned, `u8 a` can), locals
(`name: T = v`, `T name [= v]`) and methods (`f(..): T` is defined once; `T f(..)` may be
overloaded). Names group the same way in both positions: `a, b: u32` are two immutable u32,
`u32 a, b` two mutable ones (a local group starts at zero; a name between two types, as `b` in
`(u32 a, b, c: u8)`, is an error). A parameter may have a default, a literal: `u64 i = 4`,
`sep: []u8 = ", "`; a call that leaves it out gets it, and the parameters after it need one too
(for now only calls in the definition's own file use them).

**Each name answers for itself.** An immutable name is never given another value, and a field
follows its own declaration, whatever holds it (study R82):

```
holder: struct { u32 k, fix: u32 }
w := holder{ k: 1, fix: 2 }
w.k = 9                              -- k is mutable: fine
w = holder{ k: 3, fix: 4 }           -- error: w is immutable
w.fix = 5                            -- error: fix is immutable

get := (h: *holder) { h.k = 9 }      -- h is not changed, k is: `get(&w)` is fine
ask := (*holder h) { h.k = 9 }       -- asks for a reference that writes: `ask(&w)` is an error
own := (holder h) { h.k = 9 }        -- its own copy: `own(w)` is fine, and w stays as it was
```

An element is its array's: with `a: [3]u32`, `a[0] = 1` is an error, and so is giving `&a` to a
function that writes it. `xs: vec(u8)` does not receive `push`. A module-level `g := ...` is a
constant: its fields are not written either. The position also decides *when* code runs (`docs/comptime.md`): module level
is the compiler. A module-level `print` writes to the build log once per compilation, even
with a warm `--cache`. Running the resulting executable by itself does not repeat that output.

## 3. Declarations

```
-- a line comment          -{ a block comment }-
print := import("std").io.print

point: struct {
    i32 x,                 -- fields are always private to the struct
    i32 y,
    helper(self): i32 { return self.x }    -- inside the braces: private
}

new(self: point, x: i32): self {           -- below the struct, `self: T`: its public face
    self.x = x
    return &self                           -- `self` as a return type means *point
}
i32 x(self: point): self.x                 -- an accessor, one-line body

u64 fact(u64 0): 1                         -- pattern clauses, tried in order;
u64 fact(u64 n): n * fact(n - 1)           -- the last one must take every value

[]u8 size(u8 n) {                          -- arms (std.md §8): `pattern: result`; a value,
    0: "none"                              -- a range `1..9` / `10..`, a string, true / false,
    1..9: "small"                          -- or `_`; arms take disjoint values, and every
    _: "big"                               -- value must be taken: the compiler checks
}
u64 sum(u64 n, u64 acc) {                  -- several values: (0, _); `_` alone takes all
    (0, _): acc
    _: sum(n - 1, acc + n)
}
word := if c { 48..57: "digit", _: "other" }   -- a match as a value; `limit:` a name: equal to it
nil show(u8 n) { print(n) }                -- nil: no result. Overloads are chosen by the
nil show([]u8 s) { print(s) }              -- argument types (a literal: the first it fits)

main(): u8 {
    p := point.new(3)                      -- T.m() runs m on a fresh zero value
    double := (v: u8) u8 { return v * 2 }  -- a function literal: (params) T { ... }
    print("x is", p.x(), "and", fact(5))   -- print: spaces between, a newline at the end
    return 0                               -- main's result is the exit status
}
```

- **Types:** `u8 u16 u32 u64 i8 i16 i32 i64`, `int` (32-bit signed), `bool`, `[]u8` (strings),
  `*T`, and struct names. There is **no implicit widening**: a `u8` is not a `u16`. A literal
  takes the type it meets and must fit it. Comparisons are the exception: two integers of any
  widths and signs compare by value, exactly (`i32 -1 < u32 0` is true; `xs.len` is a u64 and
  compares with a u32 index), and so does a name pattern (`if i { xs.len: ... }`).
- **A name for a type:** `text: []u8` at module level, with no value, names the type (a constant is
  always given one: `limit: u64 = 5`). It is the type, not a new one, and it can be imported.
- **References:** `*p` reads what `p` refers to and `*p = v` writes all of it.
- **Arithmetic:** `+ - *` wrap in their type, by design. `/` traps on zero
  (`docs/guards.md`). `== != < <= > >=` compare (ordering is for numbers only), `and or !`
  combine bools.
- **Statements:** a statement ends at a newline, `;` or `}`. The forms are `return`, blocks
  `{ }`, declarations, assignment `=`, calls, matches (`if c { 48..57: ...,  _: ... }`, also as a value: `word := if c { ... }`) and
  `if cond branch else branch` (a branch is a block or one statement).

## 4. Imports and domains

```
std := import("std")              m := import("./util")        m.f()  m.limit
io := import("std").io.*          import("std").io.(print, file as f)
val (file as f, print as p): import(std).io
```

- **A folder is a domain:** its `mod.modal` is its public face and its configuration.
- **Visibility:** what a file declares is visible to its domain. What `mod.modal` binds is
  visible outside it.
- **`mod.modal` keys** (the domain's):
  - `implicit_self`
  - `version`, `profile`, `nil_return` (these are accepted but not used yet)
- **`build.modal`**, beside the entry file, is the build's, in Modal: its values are computed
  while compiling and nothing of it is in the program. A value named as a setting sets it
  (`stack := 64 * 1024`); a value of `build.domain(...)` limits what a domain's functions may do:
  - `stack` (native: what a recursion may use; past it the program stops with `panic.stack`),
    `output_buffer`
  - `max_code`, `max_ram`
  - `fork_message`: how much of a failed branch's message a fork keeps (§5d)
  - `flash_origin`, `flash_size`, `ram_origin`, `ram_size`
  - `comptime_steps`, `comptime_depth`
  - `net := build.domain("net").allow("prints")`, with `build := import("std").build`
  - `data := build.read("data")`: a folder (or a file) the compiler may read while compiling. At
    module level, `config := embed("data/config.json")` (`embed := import("std").embed`) is that
    file's bytes, a string; nothing else is read, no environment, no clock. With `--cache`, the
    bytes read are part of the file's key; a build.modal without limits keeps the cache on.
  Written in a mod.modal, a setting of the build is an error that says where it goes.

## 5. Context parameters: `out`, `arena`

A parameter named exactly like its struct type (`arena: arena`, always type-last) is filled
in by the caller from its own value of that name. Output uses this: every byte `print` and
`write` produce goes to the `out` in scope (a struct with `put(self: out, b: u8)`), or to the
target's system output if there is none. On a board, an `out` forwards bytes to a UART:

```
uart: struct { u8 dr @ 0x00, u32 status @ 0x04 }   -- a register block (offsets)
uart0: uart @ 0x0900_0000                          -- a device at an address
```

The compiler fills one context itself: a parameter `site: site` receives the place of each call,
`file:line:col: <the call as written>`. A function that has its own `site` passes it on.

## 5a. A call bound to a name

`a := f(x)` is f's result, unless the body later calls `a()`: then `a` holds the call itself, and
each `a()` runs it. Use decides; nothing is written for it. The arguments are computed at the
binding (copied), a method's receiver is a reference. `print(a)` shows the function.

```
a := loop(u64, 1)
print(a())          -- runs loop(u64, 1)
print(a)            -- function loop(type, u64): u64
f := double         -- a function named alone: f(21)
```

## 5b. Primitives and std

The language has a few predeclared names. They are not keywords, so a declaration of your own
with the same name wins. Everything else comes from std, which is written in Modal
(`docs/std.md`).

```
sizeof(header)      -- bytes in the target's layout, an unsized constant (no import)
u8(300)             -- 44: a conversion between integer types wraps, as a C cast does
trap("why: ", msg)  -- its strings to the error output, then status 1
assert := import("std").assert    -- std: assert(n < 4) prints `f.modal:9:5: assert(n < 4) is false`
print := import("std").io.print   -- still the compiler's (variadic), by this path
file := import("std").io.file     -- std/file.modal: n, e := file.read("notes.txt", &buf)
call := import("std").sys.call    -- a Linux system call: call(n, a, b, ...) gives an i64
```

`file.read(path, &buf)` puts the file's first bytes in `buf` (an array of bytes) and gives how
many, or an error: `file.missing`, `file.denied`, `file.too_long`, `file.failed`. It is written
in Modal over `sys.call`, so it is Linux only, and today the C backend's (native has no system
calls yet). `sys.call` takes the call's number and up to six integer or pointer arguments; a
function that makes one has the effect `system` on its card (`--sig`), and a target other than
Linux is a compile error.

At module level, `assert(...)` or any call is a statement the compiler runs, and a false assert is
a compile error there.

Compile-time values are read at module level only (a body that reads one is an error):

```
target := import("target")      -- the machine compiled for
words := target.ptr_size * 8    -- also word_size, arch ("arm64"), os ("macos", "linux", "none"),
                                -- has_output, big_endian
release := version              -- the domain's mod.modal values, by name
build := import("./build")       -- build.modal is a file like any other
budget := build.max_ram / 2
assert(target.ptr_size == 8)
```

A struct can be made from another's fields by a rule over each field's type (std.md §11):

```
type := import("std").type
names := type.each(point, F: []u8)  -- point's fields, same names, each a []u8
```

## 5c. A result of two sides: `, error` and `, nil`

`f(...): T, error` can fail (`docs/guards.md` §5). `f(...): T, nil` gives a value or nothing:
`return nil` is its nil side. Where it is called, a stage takes the sides; the nil must be taken,
by `nil:` or `_:`, or the call does not compile. A value no arm takes goes on.

```
find(u64 k): u64, nil {
    if k {
        0: return nil
        _: return k * 2
    }
}
again(u64 k): u64, nil { return find(k) }    -- passes both sides on
n := find(3).(u64: double, nil: 0)            -- a function named in an arm is given the value
m := find(5).(nil: 1)                         -- 10 goes on
```

- `n := find(3)` alone, `n, e := find(3)` and `error:` on it are errors: nil is not an error,
  nothing about it goes up.
- A value of `T, nil` lives only where it is called. To keep one, name the union (below).

**Unions.** Any other list of sides is a union. It has a name when a field, a parameter or a local
holds it, and none in a result, where the same sides are the same type wherever they are written:

```
text: []u8                             -- a side is named by its type, so `[]u8` gets a name
value: u64, text, nil                  -- a union; its zero value is its first side, 0
setting: struct { value now, u64 changes }

u64 weight(value v): if v {            -- opened: inside an arm, v is that side
    u64: v + 1
    text: v.len
    nil: 0
}
read(u64 k): u64, text, nil {          -- no name: `return "one"` picks the side by the type
    if k { 0: return nil, 1: return "one", _: return k }
}
n := read(3).(u64: double, text: size, nil: 0)

clear(*value v) { *v = nil }
touch(*value v) { if *v { u64: *v = 9, _: { } } }   -- opened by reference: v is a reference to the side
```

- Every side must be taken, by its arm or by `_:`, in a statement too.
- Two sides of one type are an error, and so is a number that fits two of them (`u64(5)` says which).
- A side exists only inside its arm: `v.u64` and `value{ ... }` are errors.
- An owner inside moves with the union: giving the open side away takes the whole of it.
- `f(...): u64, text, error` can fail too. Take the error first, `v, e := f(...)`, then open v.
- A union is as large as its sides together plus one word. `==` and `print` of one wait.

## 5d. A fork: several stages of one value, into a struct

`v.T{ a: f, b: expr }` computes each field from the value `v`: a name alone is a function given
`v` (or a method of `v`'s struct), any other expression is computed as written. The result is a
`T`. Written `v.{ ... }`, it makes the struct of the place it goes: a local's declared type, the
result's, an assignment's target, a literal's field. It runs in series, in the order written; a parallel executor may change only the time
(study.md §1.6). So the branches only read what they share: one that writes through `v` (a field
of `self`, memory behind a pointer), writes a module variable or touches a device register is an
error, with the place of the write.

```
summary: struct { u64 size, u64 lines }
s := text.summary{ size, lines: count_lines }   -- size(text), count_lines(text)
summary t = text.{ size, lines: count_lines }   -- the same: summary is t's type
r := q.pair{ a: fill, b: first }   -- error when fill writes through q: `p[0] = 9`, util.modal:2
```

When a branch fails, the others still run, and then the first failure in the text goes on, with its
message. The fork keeps that message meanwhile, as `fork_message` in build.modal says:

| `fork_message :=` | What is kept | What it costs |
|---|---|---|
| `1024` (the default), or any number up to 65536 | that many bytes of the text | as many bytes of the function's frame |
| `0` | the kind of failure and the text written in the program: the first part and the last. What was made while it ran is gone | 40 bytes of the frame |
| `"all"` | the whole text | 32 bytes of the frame, and memory from the system only when a branch fails. An error on bare metal, and in native code for macOS |

What `n, e := f()` receives is the same with each.

## 6. Known gaps (what to expect)

- **Control flow:** pattern clauses, arms (`if value { ... }`, a body of arms), `if` / `else`,
  `for`, recursion and `and`/`or`. `for x: xs { }`, `for i, x: xs { }` (an array, a `[]T` or a
  `[]u8`, read by name) and `for i: lo..hi { }` (both ends included, as in an arm; nothing when
  lo > hi). The index is the loop's own; the body writes the locals around it. No `break` yet:
  a search is `xs.(find(...))`, a cursor `xs.(walk(...))` (std.md §9: the language's arrays have
  no methods; std's functions take them through a stage). A match works at module level
  too (`family: []u8 = if target.arch { "arm64": "arm", _: "other" }`: the compiler picks).
  A recursion is a loop too: a clause that calls its function again as its last act (`u64 sum(u64 n, u64 acc):
  sum(n - 1, acc + n)`): that call is a jump, so it runs in constant stack on every backend, and
  in registers on native.
  A struct, a union or an array of the function's own does not change that, unless a reference to it goes with the call. A call that is not the last act (`n + sum(n - 1)`) takes a frame per turn.
- **Arrays:** fixed width `[N]T` only (std.md §9). **No** slice operations, casts, floats, `%`, bitwise operators or shifts, if we want support array we wan to have 
several modalities to working with it. fixed-width arrays, 0 to k with T[..], grow-only, shrink-only, grow-n-shrink. in those modalities im accepting design suggestions to design. because our core philosophy its developer have control,safety but without taking hand-off perfomance.   
- **Overloads** are chosen by argument count and types: the first definition, in the order
  written, that every argument fits (a literal also by its value: `show(300)` skips `u8`).
- **Module-level values are computed by the compiler:** `limit: u64 = fact(10)` runs `fact`
  while compiling. That covers numbers, bools, strings and structs of these.
  - A function that prints, touches a device or uses a mutable module variable cannot run there;
    the error says which one.
  - `n := 5` stays unsized, like the literal, until it meets a type.
  - Functions declared in `mod.modal` run only there, for the files of their domain.
  - A module-level `assert(...)` is checked by the compiler.
  - Calls whose arguments are all constant are computed while optimizing (native backends).
- **Not supported in code generation yet,** though the checker accepts them, so the error
  comes late: function values passed or returned (`f := double`, `f(1)` and `a := f(x)`, `a()`
  work: std.md §13), closures that leave the function that made them, and, on native and in v3, `==` on
  references (`==` on strings and structs works on every backend).
- **`T_EXTERN`:** an indexing expression, a dotted type path (`pkg.T`) and unknown `std`
  members are typed as "anything", so mistakes there are found only by the backend.
- **Diagnostics:** a syntax error in a deferred body can repeat as "expected '{'" at another
  place. An unsized literal prints as `int`.
- **Tooling:** no warnings, test runner (`test` is reserved), formatter, LSP,
  debugger info, or REPL.

## 7. HPC and HPD: where Modal stands

- **High-performance development:**
  - checking takes microseconds (0.013 ms for a small program, about 18 ms for 3 MB of source);
  - `--run` takes about 1.7 ms end to end, under 1 ms over the process start;
  - errors name the fix;
  - next: an LSP reusing the checker, which is fast enough to run on every keystroke, then
    warnings and a test runner.
- **High-performance computing:**
  - values live in machine registers (linear scan over the MIR), and the instructions on them
    are encoded directly: an `add` is one instruction, and a compare and its branch are two;
  - copy-and-patch stencils remain for what calls out (output, traps). The MIR optimizer
    folds constants, forwards stores and removes dead code first;
  - next: keeping struct fields in registers when they are narrower than a slot, frames sized
    without the slots that live in registers, and the Cortex-M backend.
