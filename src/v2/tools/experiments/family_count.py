#!/usr/bin/env python3
"""family_count.py: how much Modal code admits one shared body for a family of functions.

Step 1 of the next experiment in docs/study.md ("Compilar uma família de funções uma vez"):
count families in observation mode (MODAL_FAMILIES=1, src/v2/compiler/mir/family.c) over the
examples, the std they import, generated programs and a synthetic program built to have them,
and measure what recognizing them costs, including when there are none.

    make
    python3 -I src/v2/tools/experiments/family_count.py            # counts only
    taskset -c 2 python3 -I src/v2/tools/experiments/family_count.py --cost -n 31

Counts are exact and deterministic. --cost runs each program with MODAL_FAMILIES unset and set,
one discarded run per mode, then n samples per mode in each of two batches, in a pseudo-random
order, each a new process (os.wait4 gives its CPU and peak RSS). Times are of the whole compile
with -o (the ELF is written, not run).
"""
import argparse
import os
import random
import re
import subprocess
import sys
import tempfile
import time

ROOT = os.getcwd()
BIN = os.environ.get("BIN", "./modal")

LINE = re.compile(r"^families: (\d+) functions \((\d+) specializations, (\d+) made by the compiler, "
                  r"(\d+) leaves\), (\d+) instructions$")
EXACT = re.compile(r"^families: exact +(\d+) groups of (\d+) functions \((\d+) bodies")
GROUP = re.compile(r"^families: (strict|loose) +(\d+) families of (\d+) functions, (\d+) bodies and "
                   r"(\d+) instructions not generated; parameters ([\d.]+) mean, (\d+) max; by origin "
                   r"(\d+) generic, (\d+) hand-written, (\d+) mixed, (\d+) compiler-made; leaves (\d+) "
                   r"families, (\d+) bodies$")
COST = re.compile(r"^families: cost ([\d.]+) ms observing, ([\d.]+) ms grouping, (\d+) B kept$")


def gen_families(n, leaf):
    """The study's synthetic form: each function adds its own constant and applies (3x + 7) / 2
    eight times. With leaf=False it also adds to a mutable module variable (the study's script);
    with leaf=True it only computes (the step-2 subset: no global, no call)."""
    out = ['print := import("std").io.print', "u64 acc = 0"]
    for i in range(n):
        out.append(f"u64 f{i}(x: u64) {{")
        out.append(f"    u64 v = x + {i * 37 + 11}")
        for _ in range(8):
            out.append("    v = (v * 3 + 7) / 2")
        if not leaf:
            out.append("    acc = acc + v")
        out.append("    return v")
        out.append("}")
    out.append("main(): u8 {")
    out.append("    u64 s = acc")
    for i in range(n):
        out.append(f"    s = s + f{i}(s)")
    out.append('    print("families", s, acc)')
    out.append("    return 0")
    out.append("}")
    return "\n".join(out) + "\n"


def gen_bench(kind):
    """bench.sh's generated programs, written the same way (deterministic)."""
    out = ['print := import("std").io.print']
    if kind in ("big", "reached"):
        if kind == "reached":
            out.append("u64 seed = 1")
        for i in range(54000):
            out.append(f"f{i}(a: u64, b: u64): u64 {{")
            if i % 100 == 0:
                out.append("    return (a + b) * 3 - a")
            else:
                out.append(f"    return f{i - 1}(b, a + {i % 7}) + 1")
            out.append("}")
        out.append("main(): u8 {")
        if kind == "big":
            out.append('    print("big", f99(1, 2), f26999(3, 4), f53999(5, 6))')
        else:
            out.append("    u64 t = 0")
            for c in range(99, 54000, 100):
                out.append(f"    t = t + f{c}(seed, 2)")
            out.append('    print("all", t)')
        out.append("    return 0")
        out.append("}")
    elif kind == "specs":
        out.append('type := import("std").type')
        for i in range(100):
            out.append(f"s{i}: struct {{ u64 a, u64 b }}")
        for g in range(40):
            out.append(f"first{g}(T: type, a: *T, b: *T): u64 {{ return a.a + b.b }}")
        for j in range(20000):
            out.append(f"g{j}(n: u64): u64 {{\n    x := s{j % 100}{{ a: n, b: 2 }}")
            out.append(f"    return first{(j // 100) % 40}(s{j % 100}, &x, &x)\n}}")
        out.append("main(): u8 {")
        out.append('    print("specs", g0(1), g19999(2))')
        out.append("    return 0")
        out.append("}")
    return "\n".join(out) + "\n"


def compile_counts(path, out):
    env = dict(os.environ, MODAL_FAMILIES="1")
    env.pop("MODAL_CACHE", None)
    p = subprocess.run([BIN, "-b", "native", "-o", out, path], env=env, cwd=ROOT,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if p.returncode != 0:
        return None
    r = {}
    for line in p.stderr.splitlines():
        m = LINE.match(line)
        if m:
            r.update(zip(("fns", "spec", "helper", "leaves", "insts"), map(int, m.groups())))
        m = EXACT.match(line)
        if m:
            r.update(zip(("ex_groups", "ex_members", "ex_bodies"), map(int, m.groups())))
        m = GROUP.match(line)
        if m:
            g = m.group(1)
            vals = m.groups()[1:]
            keys = ("families", "members", "bodies", "insts", "pmean", "pmax", "generic", "hand",
                    "mixed", "helper", "leaf_families", "leaf_bodies")
            for k, v in zip(keys, vals):
                r[f"{g}_{k}"] = float(v) if k == "pmean" else int(v)
        m = COST.match(line)
        if m:
            r["obs_ms"], r["group_ms"], r["kept"] = float(m.group(1)), float(m.group(2)), int(m.group(3))
    return r if "fns" in r else None


SUM_KEYS = ("fns", "spec", "helper", "leaves", "insts", "ex_groups", "ex_members", "ex_bodies",
            "strict_families", "strict_members", "strict_bodies", "strict_insts", "strict_generic",
            "strict_hand", "strict_mixed", "strict_helper", "strict_leaf_families",
            "strict_leaf_bodies", "loose_families", "loose_members", "loose_bodies", "loose_insts",
            "loose_leaf_families", "loose_leaf_bodies", "obs_ms", "group_ms", "kept")


def corpus_examples():
    files = []
    for d in ("examples", "examples/run", "src/v2/tests/study"):
        files += sorted(os.path.join(d, f) for f in os.listdir(d) if f.endswith(".modal"))
    for d in sorted(os.listdir("examples")):
        p = os.path.join("examples", d, "mod.modal")
        if os.path.isfile(p):
            files.append(p)
    return files


def pct(xs, q):
    xs = sorted(xs)
    k = (len(xs) - 1) * q
    lo = int(k)
    hi = min(lo + 1, len(xs) - 1)
    return xs[lo] + (xs[hi] - xs[lo]) * (k - lo)


def run_once(path, out, on):
    env = dict(os.environ)
    env.pop("MODAL_CACHE", None)
    if on:
        env["MODAL_FAMILIES"] = "1"
    else:
        env.pop("MODAL_FAMILIES", None)
    t = time.perf_counter()
    p = subprocess.Popen([BIN, "-b", "native", "-o", out, path], env=env, cwd=ROOT,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    wall = (time.perf_counter() - t) * 1e3
    if status != 0:
        raise SystemExit(f"{path}: the compiler failed (status {status})")
    return wall, (ru.ru_utime + ru.ru_stime) * 1e3, ru.ru_maxrss


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cost", action="store_true", help="also time MODAL_FAMILIES unset against set")
    ap.add_argument("-n", type=int, default=31, help="samples per mode in each batch")
    args = ap.parse_args()
    if not os.path.exists(BIN):
        raise SystemExit("run from the repository root after make")

    with tempfile.TemporaryDirectory() as w:
        out = os.path.join(w, "a.out")
        gen = {}
        for name, text in (("families32", gen_families(32, False)),
                           ("families512", gen_families(512, False)),
                           ("leaves512", gen_families(512, True)),
                           ("big", gen_bench("big")), ("reached", gen_bench("reached")),
                           ("specs", gen_bench("specs"))):
            p = os.path.join(w, name + ".modal")
            with open(p, "w") as f:
                f.write(text)
            gen[name] = p

        print("| corpus | programs | functions | spec. | compiler-made | leaves | exact: bodies "
              "folding can drop | strict: families / functions / bodies / instructions not generated "
              "| strict by origin g/h/m/c | strict leaves: families / bodies | loose: families / bodies "
              "/ instructions | observing + grouping ms | B kept |")
        print("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
        groups = [("examples, study, std", corpus_examples())]
        for name in ("big", "reached", "specs", "families32", "families512", "leaves512"):
            groups.append((name, [gen[name]]))
        for label, files in groups:
            tot = dict.fromkeys(SUM_KEYS, 0)
            ok = 0
            for path in files:
                r = compile_counts(path, out)
                if r is None:
                    continue
                ok += 1
                for k in SUM_KEYS:
                    tot[k] += r.get(k, 0)
            print(f"| {label} | {ok}/{len(files)} | {tot['fns']} | {tot['spec']} | {tot['helper']} | "
                  f"{tot['leaves']} | {tot['ex_bodies']} | {tot['strict_families']} / "
                  f"{tot['strict_members']} / {tot['strict_bodies']} / {tot['strict_insts']} | "
                  f"{tot['strict_generic']}/{tot['strict_hand']}/{tot['strict_mixed']}/"
                  f"{tot['strict_helper']} | {tot['strict_leaf_families']} / "
                  f"{tot['strict_leaf_bodies']} | {tot['loose_families']} / {tot['loose_bodies']} / "
                  f"{tot['loose_insts']} | {tot['obs_ms']:.3f} + {tot['group_ms']:.3f} | "
                  f"{tot['kept']} |")
            sys.stdout.flush()

        if not args.cost:
            return
        progs = [("output.modal", "examples/run/output.modal"), ("reached", gen["reached"]),
                 ("specs", gen["specs"]), ("families512", gen["families512"])]
        print()
        print("| program | MODAL_FAMILIES | wall p50 / p95 ms, batches 1 and 2 | CPU p50 ms, "
              "batches 1 and 2 | peak RSS p50 KiB, batches 1 and 2 |")
        print("|---|---|---|---|---|")
        rng = random.Random(20261215)
        for label, path in progs:
            res = {(on, b): [] for on in (0, 1) for b in (0, 1)}
            for b in (0, 1):
                for on in (0, 1):
                    run_once(path, out, on)  # discarded
                order = [0] * args.n + [1] * args.n
                rng.shuffle(order)
                for on in order:
                    res[(on, b)].append(run_once(path, out, on))
            for on in (0, 1):
                cells = []
                for field in (0, 1, 2):
                    parts = []
                    for b in (0, 1):
                        xs = [s[field] for s in res[(on, b)]]
                        if field == 0:
                            parts.append(f"{pct(xs, .5):.3f} / {pct(xs, .95):.3f}")
                        elif field == 1:
                            parts.append(f"{pct(xs, .5):.3f}")
                        else:
                            parts.append(f"{pct(xs, .5):.0f}")
                    cells.append(" · ".join(parts))
                print(f"| {label} | {'1' if on else 'unset'} | {cells[0]} | {cells[1]} | {cells[2]} |")
                sys.stdout.flush()


if __name__ == "__main__":
    main()
