"""What a profile could give (study EXP-01), before writing one. Run after make, from anywhere.

Each choice a profile would make is made by hand in the source, knowing the answer: the order of the
functions (they are emitted in the order of the source), which side of a test comes first, and a hot
call written out in its caller. The programs print the same, so the difference is the most that the
choice can give. If that is little, collecting a profile cannot pay for itself.

Pin it to a processor: taskset -c 2 python3 src/v2/tools/experiments/layout.py"""
import argparse
import math
import os
from pathlib import Path
import random
import statistics
import subprocess
from tempfile import TemporaryDirectory
from time import perf_counter_ns

ROOT = Path(__file__).resolve().parents[4]
MODAL = str(ROOT / "modal")
PRINT = 'print := import("std").io.print\nu64 seed = 3\n'


def body(name, k, steps):
    """Too large to be inlined; every one is different, so none is folded into another."""
    lines = [f"    u64 a0 = x + {k}"] + [f"    u64 a{i} = (a{i - 1} * {2 * ((k + i) % 50) + 3} + {k + i}) / 2" for i in range(1, steps)]
    return f"u64 {name}(u64 x) {{\n" + "\n".join(lines) + f"\n    return a{steps - 1}\n}}\n"


def wide(name, k, steps):
    """The same size, but its operations do not wait for each other: the processor waits for code."""
    lines = [f"    u64 a{i} = x + {k + i * 7}" for i in range(steps)]
    ends = [f"    u64 b{i} = a{2 * i} + a{2 * i + 1} * 2" for i in range(steps // 2)]
    return (f"u64 {name}(u64 x) {{\n" + "\n".join(lines + ends) + "\n    return "
            + " + ".join(f"b{i}" for i in range(steps // 2)) + "\n}\n")


def order(hot, cold, rounds, how, body):
    """hot functions called each round and cold ones called once: where each is, by `how`."""
    names = [(f"h{i}", i) for i in range(hot)]
    rest = [(f"c{i}", hot + i) for i in range(cold)]
    if how == "hot together":
        fns = names + rest
    else: # spread evenly
        step = cold // hot
        fns = [f for i in range(hot) for f in [names[i], *rest[i * step:(i + 1) * step]]] + rest[hot * step:]
    if how == "hot spread, shuffled":
        random.Random(5).shuffle(fns)
    text = PRINT + "".join(body(n, k, 14) for n, k in fns)
    def group(name, of):
        return f"u64 {name}(u64 x) {{\n    u64 s = x\n" + "".join(f"    s = s + {n}(s)\n" for n, _ in of) + "    return s\n}\n"
    calls = []
    for i in range(0, cold, 64):
        text += group(f"once{i}", rest[i:i + 64])
        calls.append(f"    t = t + once{i}(t)\n")
    text += group("each", names)
    return (text + "main(): u8 {\n    u64 t = seed\n" + "".join(calls)
            + f"    for i: 0..{rounds} {{ t = t + each(t + i) }}\n    print(t)\n    return 0\n}}\n")


def branch(rounds, how):
    """A test true once in 1024: the usual side written first, or last."""
    usual, rare = "{ s = s * 3 + i }", "{ s = s / 7 + i * 5 }"
    test = f"if i / 1024 * 1024 != i {usual} else {rare}" if how == "usual first" else f"if i / 1024 * 1024 == i {rare} else {usual}"
    return (PRINT + f"main(): u8 {{\n    u64 s = seed\n    for i: 0..{rounds} {{\n        {test}\n    }}\n"
            "    print(s)\n    return 0\n}\n")


def inline(rounds, how):
    """A hot call too large for the inliner, as it is or written out where it is called."""
    steps = 14
    if how == "called":
        work, top = "        s = s + f(s + i)\n", body("f", 7, steps)
    else:
        lines = body("f", 7, steps).splitlines()[1:-2]
        work = "        u64 x = s + i\n" + "".join("    " + l + "\n" for l in lines) + f"        s = s + a{steps - 1}\n"
        top = ""
    return PRINT + top + f"main(): u8 {{\n    u64 s = seed\n    for i: 0..{rounds} {{\n{work}    }}\n    print(s)\n    return 0\n}}\n"


def p50(v):
    return statistics.median(v)


def compare(name, variants, n):
    rng = random.Random(9)
    with TemporaryDirectory(prefix="modal-layout-") as tmp:
        exes, want, sizes = {}, None, {}
        for i, (how, text) in enumerate(variants.items()):
            src, exe = Path(tmp) / f"p{i}.modal", Path(tmp) / f"p{i}"
            src.write_text(text)
            subprocess.run([MODAL, "-b", "native", "-o", str(exe), str(src)], check=True, stdout=subprocess.DEVNULL)
            out = subprocess.run([str(exe)], check=True, capture_output=True).stdout
            assert want in (None, out), f"{name}: {how} prints another result"
            want, exes[how], sizes[how] = out, str(exe), exe.stat().st_size
        times = {how: [] for how in exes}
        for _ in range(n):
            for how in rng.sample(list(exes), len(exes)):
                began = perf_counter_ns()
                subprocess.run([exes[how]], stdout=subprocess.DEVNULL, check=True)
                times[how].append((perf_counter_ns() - began) / 1e6)
        first = next(iter(times))
        for how, v in times.items():
            d = [y / x - 1 for x, y in zip(times[first], v)]
            again = sorted(p50(rng.choices(d, k=len(d))) for _ in range(1000))
            change = "" if how == first else f"{p50(d):+.1%} ({again[25]:+.1%} to {again[974]:+.1%})"
            print(f"| {name} | {how} | {sizes[how]} | {p50(v):.2f} | {sorted(v)[math.ceil(.95 * n) - 1]:.2f} | {change} |")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-n", type=int, default=31)
    args = parser.parse_args()
    print("| choice | variant | ELF B | ms p50 | p95 | against the first (95%) |\n|---|---|---:|---:|---:|---:|")
    for kind, make in (("chained", body), ("independent", wide)):
        for hot in (16, 64, 256, 512):
            compare(f"{hot} hot of 4096, {kind}", {how: order(hot, 4096 - hot, 4_000_000 // hot, how, make)
                    for how in ("hot spread", "hot spread, shuffled", "hot together")}, args.n)
    compare("side of a test", {how: branch(20_000_000, how) for how in ("rare first", "usual first")}, args.n)
    compare("a hot call", {how: inline(2_000_000, how) for how in ("called", "written out")}, args.n)


if __name__ == "__main__":
    main()
