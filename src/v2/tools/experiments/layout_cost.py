#!/usr/bin/env python3
"""layout_cost.py: the blocks of each function reordered (mir/layout.c), against the order lowered.

docs/study-layout.md. Builds of each program with the same compiler: with the blocks as the
lowering leaves them (`off`, MODAL_LAYOUT=0), chained from the loops the code shows (`static`, the
default), and chained from the branch counts the program measured itself (`profile`,
MODAL_PROFILE_USE with MODAL_PROFILE_INLINE=0, so only the order changes).

    make
    taskset -c 2 python3 -I src/v2/tools/experiments/layout_cost.py -n 31

The protocol is pgo_cost.py's: one discarded run per mode, n samples per mode in each of two
batches, in a pseudo-random order, a new process each; a check that all print the same and end
with the same status. Then the compile, so the pass's own cost shows.

Programs (generated here):
  checks  a loop of K turns over an array, two indexed loads a turn: each index is checked, and
          the lowering puts the trap right after the check, so the load jumps over it.
  arms    a loop of K turns calling `step`, a five-arm match whose last arm (the one taken 1020
          turns in 1024) is tested last: three taken branches a call in the lowered order. The
          code does not say which arm is hot, so only the profile can move it.
  data    pgo_cost.py's: a large program whose blocks are mostly straight lines.
  reached merge_count.py's small program, for the compile.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile
import time
import importlib.util

ROOT = os.getcwd()
BIN = os.environ.get("BIN", "./modal")
HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


mc = load("merge_count")
oc = load("order_cost")
pc = load("pgo_cost")


def gen_checks(k=50000000):
    return ('print := import("std").io.print\nu64 seed = 7\n'
            "walk(xs: [64]u64, i: u64, acc: u64): u64 {\n"
            "    if i { 0: return acc, _: return walk(xs, i - 1, acc + xs[i - i / 64 * 64] * seed"
            " + xs[(i + 7) - (i + 7) / 64 * 64]) }\n}\n"
            "main(): u8 {\n    [64]u64 a\n    a[3] = 5\n    a[40] = 11\n    a[63] = 2\n"
            f'    print("all", walk(a, {k}, seed))\n    return 0\n}}\n')


def gen_arms(k=50000000):
    return ('print := import("std").io.print\nu64 seed = 7\n'
            "step(i: u64, acc: u64): u64 {\n    if i - i / 1024 * 1024 { 0: return acc * 3 + 1, "
            "1: return acc / 2 + 9, 2: return acc * 5 + i, 3: return acc + i * i, "
            "_: return acc + i }\n}\n"
            "run(i: u64, acc: u64): u64 {\n"
            "    if i { 0: return acc, _: return run(i - 1, step(i, acc)) }\n}\n"
            f'main(): u8 {{\n    print("all", run({k}, seed))\n    return 0\n}}\n')


def env_for(mode, prof):
    env = pc.env_for("estimate", None)
    env.pop("MODAL_LAYOUT", None)
    env.pop("MODAL_ALIGN", None)
    env.pop("MODAL_PROFILE_BLOCKS", None)
    if "+" in mode:
        mode, align = mode.split("+")
        env["MODAL_ALIGN"] = align
    if mode == "off":
        env["MODAL_LAYOUT"] = "0"
    elif mode in ("profile", "order"):
        env["MODAL_PROFILE_USE"] = prof
        env["MODAL_PROFILE_INLINE"] = "0"
        if mode == "order":
            env["MODAL_PROFILE_BLOCKS"] = "0"
    elif mode == "instrumented":
        env["MODAL_PROFILE_GEN"] = prof + ".scratch"
    return env


def compile_once(path, out, target, mode, prof):
    t = time.perf_counter()
    p = subprocess.Popen([BIN, "-b", "native", "--target", target, "-o", out, path],
                         env=env_for(mode, prof), cwd=ROOT, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    wall = (time.perf_counter() - t) * 1e3
    if status != 0:
        raise SystemExit(f"{path}: the compiler failed (status {status}, {mode})")
    return wall, (ru.ru_utime + ru.ru_stime) * 1e3, ru.ru_maxrss


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-n", type=int, default=31, help="samples per mode in each batch")
    ap.add_argument("--modes", default="off,static,profile")
    ap.add_argument("--no-compile", action="store_true")
    args = ap.parse_args()
    if not os.path.exists(BIN):
        raise SystemExit("run from the repository root after make")
    rng = random.Random(20261215)
    target = "x86_64-linux"
    modes = tuple(args.modes.split(","))
    with tempfile.TemporaryDirectory() as w:
        gen, prof, exes = {}, {}, {}
        programs = (("checks", gen_checks()), ("arms", gen_arms()), ("data", pc.gen_data()),
                    ("layout", oc.gen_layout()), ("inline", pc.gen_inline()),
                    ("reached", mc.gen_bench("reached")))
        for name, text in programs:
            p = os.path.join(w, name + ".modal")
            with open(p, "w") as f:
                f.write(text)
            gen[name] = p
            prof[name] = os.path.join(w, name + ".prof")
            inst = os.path.join(w, name + ".instrumented")
            env = env_for("static", None)
            env["MODAL_PROFILE_GEN"] = prof[name]
            subprocess.run([BIN, "-b", "native", "--target", target, "-o", inst, p], env=env,
                           cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
            subprocess.run([inst], check=True, stdout=subprocess.DEVNULL)
            exes[name] = {m: os.path.join(w, f"{name}.{m}") for m in modes}
            for m in modes:
                compile_once(p, exes[name][m], target, m, prof[name])
        print("| program built | mode | same output and status | wall p50 / p95 ms, batches 1 "
              "and 2 | CPU p50 ms | minor page faults p50 |")
        print("|---|---|---|---|---|---|")
        for name in ("checks", "arms", "data", "layout", "inline", "reached"):
            out = exes[name]
            got = {m: subprocess.run([out[m]], capture_output=True) for m in modes}
            same = "yes" if len({(g.stdout, g.returncode) for g in got.values()}) == 1 else "NO"
            res = pc.protocol(args.n, rng, modes, lambda m: oc.run_once(out[m]))
            for m in modes:
                c = pc.cells(res, m, 2)
                print(f"| {name} | {m} | {same} | {c[0]} | {c[1]} | {c[2]} |")
                sys.stdout.flush()
        if args.no_compile:
            return
        print()
        print("| program | mode | wall p50 / p95 ms, batches 1 and 2 | CPU p50 ms | "
              "peak RSS p50 KiB |")
        print("|---|---|---|---|---|")
        for name in ("data", "reached"):
            tmp = os.path.join(w, "scratch")
            res = pc.protocol(args.n, rng, modes,
                              lambda m: compile_once(gen[name], tmp, target, m, prof[name]))
            for m in modes:
                c = pc.cells(res, m, 3)
                print(f"| {name} | {m} | {c[0]} | {c[1]} | {c[2]} |")
                sys.stdout.flush()


if __name__ == "__main__":
    main()
