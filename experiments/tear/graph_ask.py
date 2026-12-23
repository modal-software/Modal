#!/usr/bin/env python3
"""Programs for the questions a body asks of the call graph (docs/tear-study.md, 4).

    graph_ask.py many N         N functions that handle the error of another: the time is to grow with N
    graph_ask.py ring N         the same, each calling the next one, in a ring
    graph_ask.py random DIR K   K programs of random calls, with recursions, errors and divisions
"""
import random
import sys


def many(n):
    o = ['print := import("std").io.print']
    for i in range(n):
        o.append(f"u64 g{i}(u64 a): 100 / a")
        o.append(f"u64 f{i}(u64 a) {{\n    x, e := g{i}(a)\n    if e != nil {{ return 1 }}\n    return x\n}}")
    o.append("main(): u8 {\n    print(f0(5))\n    return 0\n}")
    return o


def ring(n):
    o = ['print := import("std").io.print']
    for i in range(n):
        o.append(f"u64 f{i}(u64 a) {{\n    if a == 0 {{ return 1 }}\n    x, e := f{(i + 1) % n}(a - 1)\n"
                 "    if e != nil { return 1 }\n    return x + 100 / a\n}")
    o.append("main(): u8 {\n    print(f0(5))\n    return 0\n}")
    return o


def drawn(seed):
    r = random.Random(seed)
    n, back = r.randint(4, 40), r.choice([0, .1, .3])
    head = ['print := import("std").io.print', 'e1: error', 'e2: error', 'e3: error', 'P: struct {\n    u64 x\n    u64 y\n}']
    fails, fns = [r.random() < .4 for _ in range(n)], []
    for i in range(n):
        b = []
        if r.random() < .2:
            b.append("    p := P{ x: a, y: a }\n    t = t + p.x")
        if r.random() < .25:
            b.append(f"    t = t + 100 / (a + {r.randint(0, 1)})")
        for k in range(r.randint(0, 3)):
            j = r.randrange(n) if r.random() < back else (r.randrange(i) if i else None)
            if j is None:
                continue
            q = r.random()
            if fails[j] and fails[i] and q < .4:
                b.append(f"    x{k} := f{j}(a / 2)\n    t = t + x{k}")
            elif fails[j]:
                b.append(f"    x{k}, y{k} := f{j}(a / 2)\n    if y{k} != nil {{ t = t + 1 }}\n    t = t + x{k}")
            elif q < .5:
                b.append(f"    t = t + f{j}(a / 2)")
            else:
                b.append(f"    x{k}, y{k} := f{j}(a / 2)\n    if y{k} {{\n        nil: t = t + x{k}\n        _: t = t + 3\n    }}")
        if fails[i]:
            b.append(f"    if a == {r.randint(0, 9)} {{ return e{r.randint(1, 3)} }}")
        fns.append(f"f{i}(a: u64): u64{', error' if fails[i] else ''} {{\n    u64 t = a\n    if a == 0 {{ return 1 }}\n"
                   + "\n".join(b) + "\n    return t\n}")
    r.shuffle(fns)
    calls = "".join(f"    m{i}, n{i} := f{i}(3)\n    if n{i} {{\n        nil: print(m{i})\n        _: print(\"e\")\n    }}\n"
                    for i in range(0, n, 3))
    return head + fns + ["main(): u8 {\n" + calls + "    return 0\n}"]


if len(sys.argv) == 3 and sys.argv[1] in ("many", "ring"):
    print("\n".join({"many": many, "ring": ring}[sys.argv[1]](int(sys.argv[2]))))
elif len(sys.argv) == 4 and sys.argv[1] == "random":
    for seed in range(int(sys.argv[3])):
        with open(f"{sys.argv[2]}/{seed}.modal", "w") as f:
            f.write("\n".join(drawn(seed)) + "\n")
else:
    sys.exit(__doc__)
