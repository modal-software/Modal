#!/usr/bin/env python3
# fuzz.py (v2 tool): differential testing of the backends on random programs.
#
#   python3 -I src/v2/tools/fuzz.py [N] [SEED]        BIN=./modal by default
#
# Each program is run four ways, which must agree on everything they print (output and error
# output) and on the exit status (a signal counts as 1):
#   the C backend (the reference)   native --run (in memory)   native -o + exec   x86-64 -o + exec
# The programs use every integer type, every local form (`r: T = e`, `T r = e`, `T r` then
# assigned), recursion through pattern clauses, `print`, and divisions whose divisor may be zero
# at run time (a trap); 35% are struct programs (fields stored several times, read back, copied
# and passed by value), for the optimizer's memory passes; 20% are union programs (unions, names
# for types, `*p = v`); 15% are register-pressure programs (more values live at once than
# registers, across calls), for the register allocator; 10% are loop programs (loops over arrays of
# every type and length, most of them sums, some past the end), for the index checks taken out and
# the loops that take several elements at a time. FUZZ_KIND makes programs of one kind only.
# Mixed programs also bind calls at module level (the compiler runs them, docs/comptime.md) and
# print whether each equals the same call made at run time: `ct false` is a difference.
# Programs the checker rejects (a constant that does not fit) are skipped.
# MODAL_REGS=2 in the environment generates every function with registers, MODAL_REGS=0 none.
# A program that differs is kept in the work folder and printed; the others are removed.
import os, random, re, subprocess, sys, tempfile

BIN = os.environ.get("BIN", "./modal")
N = int(sys.argv[1]) if len(sys.argv) > 1 else 100
SEED = int(sys.argv[2]) if len(sys.argv) > 2 else 1
random.seed(SEED)
WORK = tempfile.mkdtemp(prefix="modal-fuzz-")
KIND = os.environ.get("FUZZ_KIND", "mix")  # mix, struct, scalar, pressure, union, loop
TYPES = ["u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64"]


def expr(vs, depth, div):
    if depth <= 0 or random.random() < 0.3:
        if vs and random.random() < 0.6:
            return random.choice(vs)
        return str(random.randint(0, 200))
    op = random.choice(["+", "-", "*"] + (["/"] if div else []))
    right = expr(vs, depth - 1, div)
    if op == "/" and not any(v in right for v in vs):
        right = random.choice(vs) if vs else "1"  # a divisor that can be zero only at run time
    return "(%s %s %s)" % (expr(vs, depth - 1, div), op, right)


def body(t, e):
    form = random.randint(0, 3)
    if form == 0:
        return ["    return %s" % e]
    if form == 1:
        return ["    r: %s = %s" % (t, e), "    return r"]
    if form == 2:
        return ["    %s r = %s" % (t, e), "    r = r + %d" % random.randint(0, 9), "    return r"]
    return ["    %s r" % t, "    r = %s" % e, "    return r"]


def call_args(n, rec, t):
    if rec == "tail":  # deep: thousands of turns, in the stack of one call
        top = {"u8": 255, "i8": 127}.get(t, 3000)
        return [str(random.randint(0, top)), str(random.randint(0, 120))]
    if rec:
        return [str(random.randint(0, 30))]
    return [str(random.randint(0, 120)) for _ in range(n)]


def program():
    out = ['print := import("std").io.print', ""]
    fns = []
    div = random.random() < 0.5
    types_of = {}
    for i in range(random.randint(1, 5)):
        t, name = random.choice(TYPES), "f%d" % i
        types_of[name] = t
        types_of[name + "_copy"] = t
        roll = random.random()
        if roll < 0.15:  # a loop: the recursion is a tail call (a jump), with an accumulator
            step = "%s(n - 1, %s)" % (name, expr(["n", "acc"], 2, False))
            if random.random() < 0.5:  # as clauses
                out.append("%s %s(%s 0, %s acc): acc" % (t, name, t, t))
                out.append("%s %s(%s n, %s acc): %s" % (t, name, t, t, step))
            else:  # as arms on the parameters, sometimes with a range first
                lo = random.randint(1, 9)
                out += ["%s %s(%s n, %s acc) {" % (t, name, t, t), "    (0, _): acc"]
                if random.random() < 0.5:
                    out.append("    (1..%d, _): acc + %d" % (lo, lo))
                out += ["    _: %s" % step, "}"]
            fns.append((name, 2, "tail"))
        elif roll < 0.19:  # an array: written at constant and checked indexes, read back
            k = random.randint(2, 9)
            lines = ["%s(n: %s): %s {" % (name, t, t), "    [%d]%s a" % (k, t)]
            for j in range(random.randint(1, 4)):
                lines.append("    a[%d] = %s" % (random.randint(0, k - 1), expr(["n"], 2, div)))
            lines.append("    u64 i = u64(n)")
            lines.append("    if i { 0..%d: a[i] = %s, _: {} }" % (k - 1, expr(["n"], 1, div)))  # proven: no check
            lines.append("    u64 j = %d" % random.randint(0, k - 1))
            lines.append("    a[j] = a[j] + %s" % expr(["n"], 1, div))                        # checked
            lines.append("    return a[%d] + a[j]" % random.randint(0, k - 1))
            out += lines + ["}"]
            fns.append((name, 1, False))
        elif roll < 0.21:  # many disjoint arms, written in any order: dispatched by a search
            signed = t.startswith("i")
            cuts = sorted(random.sample(range(-60 if signed else 0, 120), random.randint(4, 9)))
            arms = []
            for a, b in zip(cuts, cuts[1:]):
                hi = b - 1
                if random.random() < 0.4 or a == hi:
                    arms.append("%d: %s" % (a, expr(["n"], 1, div)))
                else:
                    arms.append("%d..%d: %s" % (a, hi, expr(["n"], 1, div)))
            random.shuffle(arms)
            if random.random() < 0.3:
                arms.append("%d..: %s" % (cuts[-1], expr(["n"], 1, div)))
                if not signed and cuts[0] == 0:
                    arms.append("_: 0") if False else None
            arms.append("_: %s" % expr(["n"], 2, div))
            out += ["%s(n: %s): %s {" % (name, t, t), "    v := if n { %s }" % ", ".join(arms),
                    "    return v", "}"]
            fns.append((name, 1, False))
        elif roll < 0.25:  # a match as a value, `if n { ... }`, its arms separated by commas
            lo = random.randint(1, 9)
            out += ["%s(n: %s): %s {" % (name, t, t),
                    "    v := if n { 0: %d, 1..%d: %s, _: %s }" % (random.randint(0, 9), lo,
                                                                  expr(["n"], 2, div), expr(["n"], 2, div)),
                    "    return v", "}"]
            fns.append((name, 1, False))
        elif roll < 0.4:
            out.append("%s %s(%s 0): %s" % (t, name, t, random.randint(0, 9)))
            out.append("%s %s(%s n): %s + %s(n - 1)" % (t, name, t, expr(["n"], 2, False), name))
            fns.append((name, 1, True))
        else:
            ps = ["p%d" % j for j in range(random.randint(1, 3))]
            text = body(t, expr(ps, 3, div))
            out.append("%s(%s): %s {" % (name, ", ".join("%s: %s" % (p, t) for p in ps), t))
            out += text + ["}"]
            fns.append((name, len(ps), False))
            if random.random() < 0.3:  # the same function under another name: identical-code folding
                out += ["", "%s_copy(%s): %s {" % (name, ", ".join("%s: %s" % (p, t) for p in ps), t)] + text + ["}"]
                fns.append((name + "_copy", len(ps), False))
        out.append("")
    out += ["r(x: u8): u8 {", "    return %s" % expr(["x"], 2, False), "}", ""]
    # Compile time: the same call bound at module level (the compiler runs it) and made in the
    # body (the program runs it) must be equal: `ct false` in the output is a difference.
    cts = []
    for k in range(random.randint(0, 3)):
        name, n, rec = random.choice(fns)
        t = types_of[name]
        args = call_args(n, rec, t)
        call = "%s(%s)" % (name, ", ".join(args))
        out.append("ct%d: %s = %s" % (k, t, call))
        cts.append(("ct%d" % k, call))
    out += ["", "main(): u8 {"]
    for name, call in cts:
        out.append('    print("ct", %s == %s, %s)' % (name, call, name))
    for _ in range(random.randint(1, 6)):
        parts = ['"v"']
        for _ in range(random.randint(1, 4)):
            name, k, rec = random.choice(fns)
            args = call_args(k, rec, types_of[name])
            parts.append("%s(%s)" % (name, ", ".join(args)))
        out.append("    print(%s)" % ", ".join(parts))
    out += ["    return r(%d)" % random.randint(0, 255), "}"]
    return "\n".join(out) + "\n"


def struct_program():
    # A struct whose fields are of two types; methods store fields (several times), read them
    # back, and return the struct by value; main copies, passes and prints them.
    ta, tb = random.choice(TYPES), random.choice(TYPES)
    nf = random.randint(2, 4)
    ftype = [random.choice([ta, tb]) for _ in range(nf)]
    out = ['print := import("std").io.print', "", "st: struct {"]
    out += ["    %s f%d," % (ftype[i], i) for i in range(nf)]
    out += ["}", ""]

    def fexpr(t, extra, depth=2):
        vs = ["self.f%d" % i for i in range(nf) if ftype[i] == t] + extra
        return expr(vs, depth, random.random() < 0.3)

    out.append("init(self: st, x: %s): st {" % ta)
    for i in range(nf):
        out.append("    self.f%d = %s" % (i, fexpr(ftype[i], ["x"] if ftype[i] == ta else [], 1)))
    out += ["    return self", "}", ""]
    nm = random.randint(1, 3)
    mtype = []
    for j in range(nm):
        t = random.choice([ta, tb])
        mtype.append(t)
        out.append("mut%d(self: st, v: %s): st {" % (j, t))
        for _ in range(random.randint(1, 3)):
            i = random.choice([k for k in range(nf) if ftype[k] == t] or [None])
            if i is None:
                continue
            out.append("    self.f%d = %s" % (i, fexpr(t, ["v"])))
        out += ["    return self", "}", ""]
    for i in range(nf):
        out += ["g%d(self: st): %s {" % (i, ftype[i]), "    return self.f%d" % i, "}", ""]
    # A literal: built in place by a constructor (`return &st{ ... }`), and in main (every member
    # is seen in its domain): read field by field (its fields are locals of their own) or passed whole.
    def lit(extra):
        return "st{ %s }" % ", ".join("f%d: %s" % (i, expr(extra, 1, False) if ftype[i] == ta and extra
                                                   else str(random.randint(0, 50))) for i in range(nf))
    out += ["mk(self: st, x: %s): *st {" % ta, "    return &%s" % lit(["x"]), "}", ""]
    locals_ = random.random() < 0.6
    out += ["r(x: u8): u8 {", "    return x + 1", "}", "", "main(): u8 {"]
    out.append("    st a = st.init(%d)" % random.randint(0, 100))
    out.append("    m := st.mk(%d)" % random.randint(0, 100))
    out.append('    print("m", %s)' % ", ".join("m.g%d()" % i for i in range(nf)))
    if locals_:
        for k in range(random.randint(1, 3)):
            name = "l%d" % k
            if random.random() < 0.4:
                out.append("    st %s = %s" % (name, lit([])))
                i = random.randrange(nf)
                out.append("    %s.f%d = %s" % (name, i, str(random.randint(0, 50))))
            else:
                out.append("    %s := %s" % (name, lit([])))
            reads = ["%s.f%d" % (name, random.randrange(nf)) for _ in range(random.randint(1, 3))]
            if random.random() < 0.4:  # passed whole: a block in memory
                reads.append("%s.g%d()" % (name, random.randrange(nf)))
            out.append('    print("l", %s)' % ", ".join(reads))
    names = ["a"]
    for k in range(random.randint(1, 4)):
        j = random.randrange(nm)
        src = random.choice(names)
        name = "s%d" % k
        if random.random() < 0.4:
            out.append("    st %s = %s" % (name, src))
            out.append("    %s = %s.mut%d(%d)" % (name, name, j, random.randint(0, 50)))
        else:
            out.append("    st %s = %s.mut%d(%d)" % (name, src, j, random.randint(0, 50)))
        names.append(name)
        gets = ["%s.g%d()" % (random.choice(names), random.randrange(nf)) for _ in range(random.randint(1, 4))]
        out.append('    print("v", %s)' % ", ".join(gets))
    out += ["    return r(%d)" % random.randint(0, 200), "}"]
    return "\n".join(out) + "\n"


def pressure_program():
    # More values live at once than there are registers, many of them across calls: the
    # register allocator's spills, its two classes of registers and its call sequence.
    t = random.choice(TYPES)
    np_ = random.randint(2, 6)
    ps = ["p%d" % j for j in range(np_)]
    out = ['print := import("std").io.print', "",
           "h(%s): %s {" % (", ".join("%s: %s" % (p, t) for p in ps), t),
           "    return %s" % expr(ps, 2, False), "}", "",
           "g(%s): %s {" % (", ".join("%s: %s" % (p, t) for p in ps), t)]
    names = list(ps)
    for k in range(random.randint(8, 24)):
        name = "v%d" % k
        if random.random() < 0.3:
            e = "h(%s)" % ", ".join(random.choice(names) for _ in ps)
        else:
            e = expr(random.sample(names, min(len(names), 4)), 2, random.random() < 0.2)
        out.append("    %s: %s = %s" % (name, t, e))
        names.append(name)
    total = names[0]
    for n in names[1:]:
        total = "(%s %s %s)" % (total, random.choice(["+", "-"]), n)
    out += ["    return %s" % total, "}", "", "main(): u8 {"]
    for _ in range(random.randint(1, 4)):
        out.append('    print("v", g(%s))' % ", ".join(str(random.randint(0, 99)) for _ in ps))
    out += ["    return 0", "}"]
    return "\n".join(out) + "\n"


def union_program():
    # Unions, names for types and `*p = v`: a union of up to five sides (numbers, a text, a
    # struct, an array, nil), given from every kind of place (a literal, a result with no name, a
    # field, an element, an assignment), opened by value and by reference, written by its side and
    # whole, in arms, in stages and in a recursion that is a tail call.
    num, other = random.choice(TYPES), random.choice(TYPES)
    out = ['print := import("std").io.print', "", "text: []u8", "num: %s" % num, "oth: %s" % other,
           "pt: struct { num a, oth b }", "arr: [3]num", "again: num", ""]
    # sides: (name in the union, an expression of it from a number of type num, what it weighs)
    sides = {
        "num": ("num(%s)", "i64(v)"),
        "text": ('word(%s)', "i64(v.len)"),
        "pt": ("pt{ a: %s, b: oth(7) }", "i64(v.a) - i64(v.b)"),
        "arr": ("three(%s)", "i64(v[0]) + i64(v[2])"),
        "bool": ("(%s < 50)", "yes(v)"),
        "nil": ("nil", "i64(0 - %d)" % random.randint(0, 9)),
    }
    pick = random.sample(list(sides), random.randint(2, 5))
    if "num" not in pick and random.random() < 0.7:
        pick[0] = "num"
    if len(pick) == 2 and "nil" in pick and "arr" in pick:
        pick.append("bool")  # `[N]T, nil` as a result is not supported by the C backend yet (ABI-01)
    top = 100

    def value(side, e):
        v = sides[side][0]
        return v % e if "%s" in v else v

    def small():
        return str(random.randint(0, top))

    def arms(say):  # each side by its arm, in any order, sometimes the last ones by `_:`
        order = random.sample(pick, len(pick))
        cut = len(order) if random.random() < 0.6 else random.randint(1, len(order) - 1)
        lines = ["        %s: %s" % (s, say(s)) for s in order[:cut]]
        return lines + (["        _: i64(%d)" % random.randint(0, 99)] if cut < len(order) else [])

    out += ["un: %s" % ", ".join(pick), "box: struct { num k, un u, oth z }", "",
            'word(x: num): text { if x { 0: return "", 1..9: return "one", _: return "longer" } }',
            "three(x: num): arr {", "    arr t = {}", "    t[0] = x", "    t[2] = 3", "    return t", "}", ""]
    weigh = lambda s: sides[s][1]
    through = lambda s: sides[s][1].replace("(v)", "(*v)")  # v is a reference to the side
    out += ["yes(b: bool): i64 { if b { true: return 5, _: return 6 } }", "",
            "weigh(v: un): i64 {", "    r := if v {"] + arms(weigh) + ["    }", "    return r", "}", ""]
    out += ["look(v: *un): i64 {", "    r := if *v {"] + arms(through) + ["    }", "    return r", "}", ""]
    # a result: with the union's name, or with no name (a type of its own, opened where it is called)
    out += ["named(n: num): un {", "    if n {", "        %d: return %s" % (random.randint(0, 9), value(random.choice(pick), "n")),
            "        _: return %s" % value(random.choice(pick), "n"), "    }", "}", "",
            "make(n: num): %s {" % ", ".join(pick), "    if n {"]
    for j in range(random.randint(1, 4)):
        out.append("        %d: return %s" % (j, value(random.choice(pick), "n")))
    out += ["        _: return %s" % value(random.choice(pick), "n"), "    }", "}", ""]
    # written through a reference: the side in place, or another side
    out += ["put(*un v, w: un) { *v = w }", "touch(*un v, n: num) {", "    if *v {"]
    for s in pick:
        if s == "num":
            act = random.choice(["*v = *v + 1", "*v = n"])
        elif s == "pt":
            act = random.choice(["v.a = n", "v.a = v.a + 1", "*v = %s" % value(s, "n")])
        elif s == "arr":
            act = "v[%d] = n" % random.randint(0, 2)
        else:
            act = "{ }"
        out.append("        %s: { %s }" % (s, act if act != "{ }" else ""))
    out += ["    }", "}", "",
            "set(*num p, v: again) { *p = v }", "bump(*num p) { *p = *p + 1 }",
            "swap(*pt a, *pt b) {", "    t := *a", "    *a = *b", "    *b = t", "}", ""]
    out += ["turns(n: u64, v: un, acc: i64): i64 {",
            "    if n { 0: return acc + weigh(v), _: return turns(n - 1, %s, acc + weigh(v)) }"
            % value(random.choice(pick), "num(n)"), "}", ""]
    opened = not (len(pick) == 2 and "nil" in pick)  # (`T, nil` is taken where it is called)
    if opened:
        out += ["open(n: num): i64 {", "    v := make(n)", "    r := if v {"] + arms(weigh) + ["    }", "    return r", "}", ""]
    if "num" in pick and "nil" in pick:
        out += ["add(n: num): i64 { return i64(n) + 1 }",
                "down(n: num): i64 { return make(n).(num: add, _: i64(3)) }", ""]
    if random.random() < 0.6:  # (a struct literal is not read inside a module-level call)
        out.append("ct := weigh(%s)" % value(random.choice([s for s in pick if s != "pt"]), small()))
        ct = out[-1][len("ct := "):]
    else:
        ct = None
    out += ["main(): u8 {"]
    if ct:
        out.append('    print("ct", ct == %s, ct)' % ct)
    out += ["    un u = %s" % value(random.choice(pick), small()),
            "    un z = {}",
            "    box b = box{ k: %s, u: %s, z: 4 }" % (small(), value(random.choice(pick), small())),
            "    [3]un us = {}",
            "    num x = %s" % small(),
            "    pt p = pt{ a: %s, b: 2 }" % small(), "    pt q = pt{ a: %s, b: 9 }" % small()]
    places = ["u", "z", "b.u", "us[0]", "us[2]"]
    for _ in range(random.randint(4, 12)):
        w, roll = random.choice(places), random.randint(0, 9)
        if roll < 3:
            out.append("    %s = %s" % (w, value(random.choice(pick), random.choice(["x", small()]))))
        elif roll < 4:
            out.append("    %s = %s" % (w, random.choice(places)))
        elif roll < 5:
            out.append("    %s = named(%s)" % (w, random.choice(["x", small()])))
        elif roll < 6 and not w.startswith("us"):
            out.append("    touch(&%s, %s)" % (w, small()))
        elif roll < 7 and not w.startswith("us"):
            out.append("    put(&%s, %s)" % (w, random.choice(places)))
        elif roll < 8:
            out.append("    " + random.choice(["set(&x, %s)" % small(), "bump(&x)", "swap(&p, &q)", "bump(&p.a)"]))
        else:
            out.append('    print("w", weigh(%s), x, p.a, q.b)' % w)
    out += ['    print("e", %s)' % ", ".join("weigh(%s)" % w for w in places),
            '    print("r", look(&u), look(&b.u), b.k, b.z, weigh(named(x))%s)' % (", open(x), open(%s)" % small() if opened else ""),
            '    for y: us { print("f", weigh(y)) }',
            '    print("t", turns(%d, u, 0))' % random.choice([0, 3, 2000])]
    if "num" in pick and "nil" in pick:
        out.append('    print("s", down(%s), down(x))' % small())
    out += ["    return 0", "}"]
    return "\n".join(out) + "\n"


def loop_program():
    # Loops over arrays: each element in a sum of its type or a wider one, alone or with another
    # array's, a value the loop does not change, the index or the element before it; every length
    # near a multiple of what a vector holds; and an array big enough to fill a frame.
    size = {t: int(t[1:]) for t in TYPES}
    n = random.choice([1, 5, 33, 40, 67, 100, 131, 200, 5000])

    def to(t, e, have):
        return e if t == have else "%s(%s)" % (t, e)

    out, calls = ['print := import("std").io.print', "u64 seed = %d" % random.randint(1, 1000)], []
    for k in range(random.randint(4, 10)):
        e = random.choice(TYPES)
        v = random.choice([t for t in TYPES if size[t] >= size[e]] + [e, "u64"])
        x = to(v, "x", e)
        forms = [
            ["for x: xs { s = s + %s }" % x],
            ["for x: xs { s = s - %s }" % x],
            ["for x: xs { s = s + %s }" % x, "for x: ys { s = s + %s }" % x],
            ["for x: xs { s = s + %s }" % to(v, "(x + k)", e)],
            ["for i, x: xs { s = s + %s }" % to(v, "(x - ys[i] + k - x - x)", e)],
            ["for i, x: xs { s = s + %s + %s }" % (x, to(v, "ys[i]", e))],
            ["%s r = s" % v, "for x: xs {", "    s = s + %s" % x, "    r = r - %s" % x, "}", "s = s + r + r"],
            ["u64 n = 3", "for x: xs {", "    s = s + %s" % x, "    n = n + 2", "}", "if n == 7 { s = s + s }"],
            ["for i, x: xs { s = s + %s * %s }" % (x, to(v, "i", "u64"))],
            ["%s was = k" % e, "for x: xs {", "    s = s + %s" % to(v, "(x - was)", e), "    was = x", "}"],
            ["for x: xs { if x > k { s = s + %s } }" % x],
            ["for x: xs {", "    for y: ys { s = s + %s }" % to(v, "y", e), "    s = s + s + %s" % x, "}"],
            ["for i: 0..%d { s = s + %s }" % (random.choice([3, 20, 40]), to(v, "xs[i]", e))],  # (it may stop)
            ["if xs.len > 0 {", "    last := xs.len - 1", "    for i: 0..last { s = s + %s }" % to(v, "xs[i]", e), "}"],
        ]
        form = random.choice(forms[:-3] + forms[-2:] if n > 200 else forms)
        out += ["f%d(xs: [..]%s, ys: [..]%s, k: %s): %s {" % (k, e, e, e, v), "    %s s = %d" % (v, random.randint(0, 99))]
        out += ["    " + line for line in form] + ["    return s", "}"]
        calls.append((k, e))
        if random.random() < 0.5:  # the same over an array whose length is known
            out += ["g%d(xs: [%d]%s, k: %s): %s {" % (k, n, e, e, v), "    %s s = 1" % v,
                    "    for i: 0..%d { s = s + %s }" % (n - 1, to(v, "(xs[i] + k)", e)), "    return s", "}"]
            calls.append((-k - 1, e))
    out += ["main(): u8 {"]
    for t in sorted({e for _, e in calls}):
        out += ["    [%d]%s a%s = {}" % (n, t, t), "    for i: 0..%d { a%s[i] = %s(i * %d + seed * %d) }" % (
            n - 1, t, t, random.choice([1, 3, 37, 1000003, 0x9E3779B97F4A7C15 >> 2]), random.choice([1, 7, 0x1234567]))]
    for k, e in calls:
        if k < 0:
            out.append('    print("g", %d, g%d(a%s, %s(seed)))' % (-k - 1, -k - 1, e, e))
            continue
        for take in sorted({min(n, t) for t in [0, 1, 2, 3, 4, 5, 8, 9, 15, 16, 17, 31, 32, 33, 64, 65, random.randint(0, n), n]}):
            out.append('    print("f", %d, %d, f%d(a%s[%d..], a%s[%d..], %s(seed)))' % (k, take, k, e, n - take, e, n - take, e))
    return "\n".join(out + ["    return 0", "}"]) + "\n"


def run(cmd):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    s = p.returncode
    return p.stdout, 1 if s < 0 or s > 128 else s


def untrap(result, binary):
    # A binary written with -o says `trap N` where a guard's place goes; <binary>.traps has it.
    out, status = result
    try:
        with open(binary + ".traps", "rb") as f:
            for line in f:
                if line.startswith(b"trap ") and b"\t" in line:
                    code, text = line.rstrip(b"\n").split(b"\t", 1)
                    out = re.sub(re.escape(code) + rb"(?![0-9])", text.replace(b"\\", b"\\\\"), out)
    except OSError:
        pass
    return out, status


# Linux x86-64: the ELF backend (the native in-memory run and Mach-O are macOS only).
LINUX = sys.platform.startswith("linux") and os.uname().machine == "x86_64"
tested = differ = traps = 0
for i in range(N):
    path = os.path.join(WORK, "f%d.modal" % i)
    with open(path, "w") as f:
        roll = random.random()
        f.write(pressure_program() if KIND == "pressure" or (KIND == "mix" and roll < 0.15)
                else struct_program() if KIND == "struct" or (KIND == "mix" and roll < 0.5)
                else union_program() if KIND == "union" or (KIND == "mix" and roll < 0.7)
                else loop_program() if KIND == "loop" or (KIND == "mix" and roll < 0.8)
                else program())
    if subprocess.run([BIN, path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        os.remove(path)
        continue
    arm, x86 = path + ".arm", path + ".x86"
    if LINUX:  # no in-memory run here: the x86-64 ELF, by registers and by stencils
        subprocess.run([BIN, "--target", "x86_64-linux", "-o", arm, path], stdout=subprocess.DEVNULL)
        subprocess.run([BIN, "--target", "x86_64-linux", "-o", x86, path], stdout=subprocess.DEVNULL,
                       env=dict(os.environ, MODAL_REGS="0"))
        results = [run([BIN, "--run", path]), untrap(run([arm]), arm), untrap(run([x86]), x86)]
        names = ["C", "elf", "stencils"]
    else:
        subprocess.run([BIN, "--backend", "native", "-o", arm, path], stdout=subprocess.DEVNULL)
        subprocess.run([BIN, "--target", "x86_64-macos", "-o", x86, path], stdout=subprocess.DEVNULL)
        results = [run([BIN, "--run", path]), run([BIN, "--backend", "native", "--run", path]),
                   untrap(run([arm]), arm), untrap(run([x86]), x86)]
        names = ["C", "in memory", "exec", "x86-64"]
    tested += 1
    traps += b"division by zero" in results[0][0] or b"index out of range" in results[0][0]
    if b"ct false" in results[0][0]:  # the compiler and the program computed different values
        differ += 1
        print("COMPTIME", path)
        print("  ", results[0])
    elif any(r != results[0] for r in results):
        differ += 1
        print("DIFF", path)
        for name, r in zip(names, results):
            print("  %-9s" % name, r)
    else:
        for f in (path, arm, x86, arm + ".traps", x86 + ".traps"):
            if os.path.exists(f):
                os.remove(f)
print("tested %d programs (of %d generated, %d of them trap), %d differ" % (tested, N, traps, differ))
if not differ:
    os.rmdir(WORK)
sys.exit(1 if differ else 0)
