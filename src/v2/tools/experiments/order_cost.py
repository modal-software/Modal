#!/usr/bin/env python3
"""order_cost.py: the reached functions generated in call-graph order, against the order lowered.

docs/study-order.md. The compiler orders the functions the entry reaches by the call graph before
generating them (C3 with call counts estimated from the code: the default), or generates them in
the order they were lowered (MODAL_ORDER=lowered). Same binary, the variable is the only difference.

    make
    taskset -c 2 python3 -I src/v2/tools/experiments/order_cost.py -n 31

Two tables. The compile: per program and mode, the size of the file written, then one discarded
run per mode and n samples per mode in each of two batches, in a pseudo-random order, each a new
process (os.wait4 gives its CPU and peak RSS). The program built: the same protocol over running
the binary each mode wrote, with its minor page faults (the pages of code and data it touched) and
a check that both print the same and end with the same status.

layout.modal (generated here): N functions in source order; every STEP-th is hot (called in a loop
of K turns), the others are called once. A hot body is large enough not to be inlined.
"""
import argparse
import importlib.util
import os
import random
import subprocess
import sys
import tempfile
import time

ROOT = os.getcwd()
BIN = os.environ.get("BIN", "./modal")
HERE = os.path.dirname(os.path.abspath(__file__))

spec = importlib.util.spec_from_file_location("merge_count", os.path.join(HERE, "merge_count.py"))
mc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mc)


def gen_layout(n=20000, step=20, k=30000, hot_terms=10, cold_terms=14):
    out = ['print := import("std").io.print', 'u64 seed = 7']
    for i in range(n):
        terms = [f"(a + {i * 16 + j}) * (b + {j + 1})"
                 for j in range(hot_terms if i % step == 0 else cold_terms)]
        out.append(f"f{i}(a: u64, b: u64): u64 {{\n    return {' + '.join(terms)}\n}}")
    calls = " + ".join(f"f{i}(acc, i)" for i in range(0, n, step))
    out.append(f"run(i: u64, acc: u64): u64 {{\n    if i {{ 0: return acc, _: return run(i - 1, "
               f"acc + {calls}) }}\n}}")
    out.append(f"main(): u8 {{\n    u64 t = run({k}, seed)")
    out += [f"    t = t + f{i}(seed, t)" for i in range(n) if i % step]
    out.append('    print("all", t)\n    return 0\n}')
    return "\n".join(out) + "\n"


def env_for(lowered):
    env = dict(os.environ)
    for k in ("MODAL_CACHE", "MODAL_MERGE", "MODAL_EMIT", "MODAL_ORDER"):
        env.pop(k, None)
    if lowered:
        env["MODAL_ORDER"] = "lowered"
    return env


def compile_once(path, out, target, lowered):
    t = time.perf_counter()
    p = subprocess.Popen([BIN, "-b", "native", "--target", target, "-o", out, path],
                         env=env_for(lowered), cwd=ROOT, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    wall = (time.perf_counter() - t) * 1e3
    if status != 0:
        raise SystemExit(f"{path}: the compiler failed (status {status})")
    return wall, (ru.ru_utime + ru.ru_stime) * 1e3, ru.ru_maxrss


def run_once(exe):
    t = time.perf_counter()
    p = subprocess.Popen([exe], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    wall = (time.perf_counter() - t) * 1e3
    return wall, (ru.ru_utime + ru.ru_stime) * 1e3, ru.ru_minflt


def protocol(n, rng, once):
    res = {(m, b): [] for m in (0, 1) for b in (0, 1)}
    for b in (0, 1):
        for m in (1, 0):
            once(m)  # discarded
        order = [0] * n + [1] * n
        rng.shuffle(order)
        for m in order:
            res[(m, b)].append(once(m))
    return res


def cells(res, m, digits):
    out = []
    for field in (0, 1, 2):
        parts = []
        for b in (0, 1):
            xs = [s[field] for s in res[(m, b)]]
            if field == 0:
                parts.append(f"{mc.pct(xs, .5):.{digits}f} / {mc.pct(xs, .95):.{digits}f}")
            elif field == 1:
                parts.append(f"{mc.pct(xs, .5):.{digits}f}")
            else:
                parts.append(f"{mc.pct(xs, .5):.0f}")
        out.append(" · ".join(parts))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-n", type=int, default=31, help="samples per mode in each batch")
    args = ap.parse_args()
    if not os.path.exists(BIN):
        raise SystemExit("run from the repository root after make")
    rng = random.Random(20261215)
    with tempfile.TemporaryDirectory() as w:
        gen = {}
        for name, text in (("big", mc.gen_bench("big")), ("reached", mc.gen_bench("reached")),
                           ("specs", mc.gen_bench("specs")), ("layout", gen_layout())):
            p = os.path.join(w, name + ".modal")
            with open(p, "w") as f:
                f.write(text)
            gen[name] = p
        mode = {1: "lowered", 0: "calls"}
        print("| program | target | mode | file B | wall p50 / p95 ms, batches 1 and 2 | "
              "CPU p50 ms | peak RSS p50 KiB |")
        print("|---|---|---|---|---|---|---|")
        exes = {}
        for label, target in (("big", "x86_64-linux"), ("reached", "x86_64-linux"),
                              ("specs", "x86_64-linux"), ("layout", "x86_64-linux"),
                              ("reached", "arm64-linux")):
            out = {m: os.path.join(w, f"{label}.{target}.{mode[m]}") for m in (0, 1)}
            for m in (0, 1):
                compile_once(gen[label], out[m], target, m)
            size = {m: os.path.getsize(out[m]) for m in (0, 1)}
            if target == "x86_64-linux":
                exes[label] = dict(out)
            tmp = os.path.join(w, "scratch")
            res = protocol(args.n, rng, lambda m: compile_once(gen[label], tmp, target, m))
            for m in (1, 0):
                c = cells(res, m, 3)
                print(f"| {label} | {target} | {mode[m]} | {size[m]} | {c[0]} | {c[1]} | {c[2]} |")
                sys.stdout.flush()
        print()
        print("| program built | mode | same output and status | wall p50 / p95 ms, batches 1 "
              "and 2 | CPU p50 ms | minor page faults p50 |")
        print("|---|---|---|---|---|---|")
        for label in ("reached", "layout"):
            out = exes[label]
            got = {m: subprocess.run([out[m]], capture_output=True) for m in (0, 1)}
            same = "yes" if (got[0].stdout, got[0].returncode) == (got[1].stdout,
                                                                    got[1].returncode) else "NO"
            res = protocol(args.n, rng, lambda m: run_once(out[m]))
            for m in (1, 0):
                c = cells(res, m, 2)
                print(f"| {label} | {mode[m]} | {same} | {c[0]} | {c[1]} | {c[2]} |")
                sys.stdout.flush()


if __name__ == "__main__":
    main()
