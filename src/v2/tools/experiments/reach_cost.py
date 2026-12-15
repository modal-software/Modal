#!/usr/bin/env python3
"""reach_cost.py: generating only what the entry reaches, against generating every function.

docs/study-reach.md. The compiler holds each function's optimized MIR and generates machine code
only for the functions the entry reaches through the calls left in that MIR (the default), or
generates each function as soon as it is lowered and lets the backend's shake drop the rest
(MODAL_EMIT=eager, as before). Same binary, the variable is the only difference.

    make
    taskset -c 2 python3 -I src/v2/tools/experiments/reach_cost.py -n 31

Per program and mode: the functions the backend generated (--stats), the size of the file written,
then one discarded run per mode and n samples per mode in each of two batches, in a pseudo-random
order, each a new process (os.wait4 gives its CPU and peak RSS). Times are of the whole compile
with -o (the file is written, not run). The arm64 rows cross-compile from this machine.
"""
import argparse
import importlib.util
import os
import random
import re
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

FUNCS = re.compile(r"^functions (\d+) with registers, (\d+) folded")


def env_for(eager):
    env = dict(os.environ)
    for k in ("MODAL_CACHE", "MODAL_MERGE", "MODAL_EMIT"):
        env.pop(k, None)
    if eager:
        env["MODAL_EMIT"] = "eager"
    return env


def facts(path, out, target, eager):
    r = subprocess.run([BIN, "-b", "native", "--target", target, "-o", out, "--stats", path],
                       env=env_for(eager), cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit(f"{path}: the compiler failed\n{r.stderr}")
    gen = folded = None
    for line in r.stderr.splitlines() + r.stdout.splitlines():
        m = FUNCS.match(line)
        if m:
            gen, folded = int(m.group(1)), int(m.group(2))
    with open(out, "rb") as f:
        data = f.read()
    return gen, folded, len(data), data


def run_once(path, out, target, eager):
    t = time.perf_counter()
    p = subprocess.Popen([BIN, "-b", "native", "--target", target, "-o", out, path],
                         env=env_for(eager), cwd=ROOT, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    wall = (time.perf_counter() - t) * 1e3
    if status != 0:
        raise SystemExit(f"{path}: the compiler failed (status {status})")
    return wall, (ru.ru_utime + ru.ru_stime) * 1e3, ru.ru_maxrss


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-n", type=int, default=31, help="samples per mode in each batch")
    args = ap.parse_args()
    if not os.path.exists(BIN):
        raise SystemExit("run from the repository root after make")
    with tempfile.TemporaryDirectory() as w:
        out = os.path.join(w, "a.out")
        gen = {}
        for name, text in (("big", mc.gen_bench("big")), ("reached", mc.gen_bench("reached")),
                           ("specs", mc.gen_bench("specs")),
                           ("consts512", mc.gen_constants(512, False))):
            p = os.path.join(w, name + ".modal")
            with open(p, "w") as f:
                f.write(text)
            gen[name] = p
        progs = [("output.modal", "examples/run/output.modal", "x86_64-linux"),
                 ("arms.modal", "examples/run/arms.modal", "x86_64-linux"),
                 ("consts512", gen["consts512"], "x86_64-linux"),
                 ("big", gen["big"], "x86_64-linux"),
                 ("reached", gen["reached"], "x86_64-linux"),
                 ("specs", gen["specs"], "x86_64-linux"),
                 ("big", gen["big"], "arm64-linux"),
                 ("specs", gen["specs"], "arm64-linux")]
        print("| program | target | mode | functions generated (folded) | file B | same file | "
              "wall p50 / p95 ms, batches 1 and 2 | CPU p50 ms, batches 1 and 2 | "
              "peak RSS p50 KiB, batches 1 and 2 |")
        print("|---|---|---|---|---|---|---|---|---|")
        rng = random.Random(20261215)
        for label, path, target in progs:
            fx = {e: facts(path, out, target, e) for e in (1, 0)}
            same = "yes" if fx[0][3] == fx[1][3] else "no"
            res = {(e, b): [] for e in (0, 1) for b in (0, 1)}
            for b in (0, 1):
                for e in (1, 0):
                    run_once(path, out, target, e)  # discarded
                order = [0] * args.n + [1] * args.n
                rng.shuffle(order)
                for e in order:
                    res[(e, b)].append(run_once(path, out, target, e))
            for e in (1, 0):
                cells = []
                for field in (0, 1, 2):
                    parts = []
                    for b in (0, 1):
                        xs = [s[field] for s in res[(e, b)]]
                        if field == 0:
                            parts.append(f"{mc.pct(xs, .5):.3f} / {mc.pct(xs, .95):.3f}")
                        elif field == 1:
                            parts.append(f"{mc.pct(xs, .5):.3f}")
                        else:
                            parts.append(f"{mc.pct(xs, .5):.0f}")
                    cells.append(" · ".join(parts))
                g, fo, size, _ = fx[e]
                mode = "eager" if e else "reached"
                print(f"| {label} | {target} | {mode} | {g} ({fo}) | {size} | {same} | "
                      f"{cells[0]} | {cells[1]} | {cells[2]} |")
                sys.stdout.flush()


if __name__ == "__main__":
    main()
