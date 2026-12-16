#!/usr/bin/env python3
"""pgo_cost.py: the functions ordered by the program's own profile, against the estimates.

docs/study-pgo.md. Four builds of each program with the same compiler: in the order lowered
(MODAL_ORDER=lowered), in call-graph order with the counts estimated from the code (the default),
in call-graph order with the counts the program measured itself (MODAL_PROFILE_GEN builds an
instrumented binary, which writes the profile when main returns; MODAL_PROFILE_USE reads it) with
the profile only ordering (`order`, MODAL_PROFILE_INLINE=0), and with it also inlining (`profile`).

    make
    taskset -c 2 python3 -I src/v2/tools/experiments/pgo_cost.py -n 31

Two tables. The program built: the protocol over running each binary (one discarded run per mode,
n samples per mode in each of two batches, in a pseudo-random order, a new process each; os.wait4
gives the CPU and the minor page faults), with a check that all print the same and end with the
same status. The compile: the same protocol over compiling with and without the profile, and the
instrumented build, so the profile's own cost shows.

Programs (generated here):
  data    N functions of the same size; every STEP-th is hot. One loop of K turns calls `pick`,
          which calls the hot ones on most turns and the others (through chunks) one turn in
          1000. Which are hot depends on the data: every call is at the same depth, so the
          estimate gives them all the same count.
  layout  order_cost.py's: the hot ones in a loop, the others once from main. The estimate is
          right here (the loop shows in the code); the profile should change nothing.
  inline  HOT functions of 65 MIR instructions (16 products), all called on every turn of a loop
          of K turns, and COLD more of the same size called once from main. 65 is past what the
          lowering incorporates without a profile (16, or 32 into a loop); with it, a function
          entered 1024 times or more is kept up to 128 instructions and goes into a caller whose
          own count is that high, up to 128 instructions a caller (so one of the HOT here).
  one     the same with one hot function and a loop of 8 million turns: the case it is for.
  reached merge_count.py's small program.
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


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


mc = load("merge_count")
oc = load("order_cost")


def gen_data(n=20000, step=20, k=30000, terms=12, chunk=1000):
    out = ['print := import("std").io.print', 'u64 seed = 7']
    for i in range(n):
        t = [f"(a + {i * 16 + j}) * (b + {j + 1})" for j in range(terms)]
        out.append(f"f{i}(a: u64, b: u64): u64 {{\n    return {' + '.join(t)}\n}}")
    cold = [i for i in range(n) if i % step]
    chunks = [cold[c:c + chunk] for c in range(0, len(cold), chunk)]
    for c, fs in enumerate(chunks):
        out.append(f"chunk{c}(acc: u64): u64 {{\n    return acc + "
                   f"{' + '.join(f'f{i}(acc, 1)' for i in fs)}\n}}")
    out.append("cold(acc: u64): u64 {\n    u64 t = acc\n" +
               "\n".join(f"    t = chunk{c}(t)" for c in range(len(chunks))) + "\n    return t\n}")
    hot = " + ".join(f"f{i}(acc, i)" for i in range(0, n, step))
    out.append(f"hot(i: u64, acc: u64): u64 {{\n    return acc + {hot}\n}}")
    out.append("pick(i: u64, acc: u64): u64 {\n    if i - i / 1000 * 1000 { 0: return cold(acc), "
               "_: return hot(i, acc) }\n}")
    out.append("run(i: u64, acc: u64): u64 {\n    if i { 0: return acc, _: return run(i - 1, "
               "pick(i, acc)) }\n}")
    out.append(f'main(): u8 {{\n    print("all", run({k}, seed))\n    return 0\n}}')
    return "\n".join(out) + "\n"


def gen_inline(hot=8, cold=200, k=1000000, terms=16):
    out = ['print := import("std").io.print', 'u64 seed = 7']
    for i in range(hot + cold):
        t = [f"(a + {i * 16 + j}) * (b + {j + 1})" for j in range(terms)]
        out.append(f"m{i}(a: u64, b: u64): u64 {{\n    return {' + '.join(t)}\n}}")
    calls = " + ".join(f"m{i}(acc, i)" for i in range(hot))
    out.append(f"run(i: u64, acc: u64): u64 {{\n    if i {{ 0: return acc, _: return run(i - 1, "
               f"acc + {calls}) }}\n}}")
    once = " + ".join(f"m{i}(acc, 1)" for i in range(hot, hot + cold))
    out.append(f"cold(acc: u64): u64 {{\n    return acc + {once}\n}}")
    out.append(f'main(): u8 {{\n    print("all", run({k}, cold(seed)))\n    return 0\n}}')
    return "\n".join(out) + "\n"


def env_for(mode, prof):
    env = dict(os.environ)
    for k in ("MODAL_CACHE", "MODAL_MERGE", "MODAL_EMIT", "MODAL_ORDER", "MODAL_PROFILE_GEN",
              "MODAL_PROFILE_USE", "MODAL_PROFILE_PRINT", "MODAL_PROFILE_INLINE", "MODAL_PROFILE_BLOCKS",
              "MODAL_LAYOUT", "MODAL_ALIGN"):
        env.pop(k, None)
    if mode == "lowered":
        env["MODAL_ORDER"] = "lowered"
    elif mode == "profile":
        env["MODAL_PROFILE_USE"] = prof
    elif mode == "order":
        env["MODAL_PROFILE_USE"] = prof
        env["MODAL_PROFILE_INLINE"] = "0"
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


def protocol(n, rng, modes, once):
    res = {(m, b): [] for m in modes for b in (0, 1)}
    for b in (0, 1):
        for m in modes:
            once(m)  # discarded
        order = [m for m in modes for _ in range(n)]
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
    target = "x86_64-linux"
    modes = ("lowered", "estimate", "order", "profile")
    with tempfile.TemporaryDirectory() as w:
        gen, prof, exes = {}, {}, {}
        programs = (("data", gen_data()), ("layout", oc.gen_layout()), ("inline", gen_inline()),
                    ("one", gen_inline(hot=1, k=8000000)), ("reached", mc.gen_bench("reached")))
        for name, text in programs:
            p = os.path.join(w, name + ".modal")
            with open(p, "w") as f:
                f.write(text)
            gen[name] = p
            prof[name] = os.path.join(w, name + ".prof")
            inst = os.path.join(w, name + ".instrumented")
            env = env_for("estimate", None)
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
        for name in ("data", "layout", "inline", "one", "reached"):
            out = exes[name]
            got = {m: subprocess.run([out[m]], capture_output=True) for m in modes}
            same = "yes" if len({(g.stdout, g.returncode) for g in got.values()}) == 1 else "NO"
            res = protocol(args.n, rng, modes, lambda m: oc.run_once(out[m]))
            for m in modes:
                c = cells(res, m, 2)
                print(f"| {name} | {m} | {same} | {c[0]} | {c[1]} | {c[2]} |")
                sys.stdout.flush()
        print()
        print("| program | mode | wall p50 / p95 ms, batches 1 and 2 | CPU p50 ms | "
              "peak RSS p50 KiB |")
        print("|---|---|---|---|---|")
        cmodes = ("estimate", "order", "profile", "instrumented")
        for name in ("layout", "inline", "reached"):
            tmp = os.path.join(w, "scratch")
            res = protocol(args.n, rng, cmodes,
                           lambda m: compile_once(gen[name], tmp, target, m, prof[name]))
            for m in cmodes:
                c = cells(res, m, 3)
                print(f"| {name} | {m} | {c[0]} | {c[1]} | {c[2]} |")
                sys.stdout.flush()


if __name__ == "__main__":
    main()
