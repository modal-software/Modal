"""Isolated native cold-start experiment. Linux x86-64, run with Python 3.10+."""
import argparse
import math
import os
from pathlib import Path
import random
import shutil
from statistics import median
import subprocess
from tempfile import TemporaryDirectory
from time import perf_counter_ns

ROOT = Path(__file__).resolve().parents[4]
MODES = ("base", "late", "early")
MASK = (1 << 64) - 1
START = 'print := import("std").io.print\nu64 seed = 3\n'


def build(folder):
    for tree in ("src", "std"):
        shutil.copytree(ROOT / tree, folder / tree)
    shutil.copyfile(ROOT / "makefile", folder / "makefile")
    path = folder / "src/v2/compiler/mir/lower.c"
    text = path.read_text()
    anchor = "int mir_lower(Unit *u, SymId fn, MirFunc *out)\n"
    if text.count(anchor) != 1 or text.count("mir_optimize(out);") != 1:
        raise RuntimeError("review MIR hook before repeating this experiment")
    path.write_text(text.replace(anchor, '#include "v2/tools/experiments/affine.h"\n' + anchor)
                    .replace("mir_optimize(out);", "affine_trial(out);"))
    subprocess.run(["make", "modal"], cwd=folder, check=True)


def program(n, depth, reject=False, loop=0):
    lines = [START]
    total = 0
    for i in range(n):
        expr, value = f"x + {i+1}", 3 + i + 1
        for _ in range(depth):
            expr = f"(({expr}) * 3 + 7)"
            value = (value * 3 + 7) & MASK
        if reject:
            expr += " / 2"
            value //= 2
        lines.append(f"u64 f{i}(u64 x) {{ return {expr} }}\n")
        total += value
    if loop:
        lines.append("u64 go(u64 n, u64 x) {\n if n == 0 { return x }\n"
                     " return go(n - 1, f0(x))\n}\n")
        lines.append(f"main(): u8 {{\n print(go({loop}, seed))\n return 0\n}}\n")
        total = 3
        for _ in range(loop):
            total = (total * 243 + 1090) & MASK  # depth 5, offset 1
    else:
        lines.append("main(): u8 {\n u64 s = 0\n")
        lines.extend(f" s = s + f{i}(seed)\n" for i in range(n))
        lines.append(" print(s)\n return 0\n}\n")
    return "".join(lines), f"{total & MASK}\n".encode()


def execute(cmd, env, folder, expected):
    start = perf_counter_ns()
    out = subprocess.check_output(cmd, cwd=folder, env=env)
    elapsed = (perf_counter_ns() - start) / 1e6
    if out != expected:
        raise RuntimeError(f"{cmd}: got {out[:100]!r}, wanted {expected!r}")
    return elapsed


def bench(folder, env, case, inputs, rounds, seed):
    src, result = inputs
    (folder / "main.modal").write_text(src)
    native = ["./modal", "-b", "native"]
    commands = {}
    for mode in MODES:
        local = dict(env, AFFINE_TRIAL=mode)
        exe = folder / mode
        report = subprocess.run(native + ["-o", mode, "main.modal"], cwd=folder,
                                env=dict(local, AFFINE_TRACE="1"), capture_output=True, check=True)
        count = report.stderr.splitlines().count(b"affine")
        print(case, mode, "reductions", count, "ELF bytes", exe.stat().st_size)
        if bool(count) != (mode != "base" and case != "division"):
            raise RuntimeError(f"unexpected path for {case} {mode}")
        execute([str(exe)], local, folder, result)
        cmd = [str(exe)] if case == "loop-elf" else native + ["--run", "main.modal"]
        commands[mode] = (cmd, local)
    if (folder / "early").read_bytes() != (folder / "late").read_bytes():
        raise RuntimeError("early and late produce different executables")
    if case == "division" and (folder / "base").read_bytes() != (folder / "early").read_bytes():
        raise RuntimeError("fallback changed the executable")
    samples = {mode: [] for mode in MODES}
    rng = random.Random(seed)
    order = list(MODES)
    for i in range(rounds + 1):
        rng.shuffle(order)
        for mode in order:
            cmd, local = commands[mode]
            ms = execute(cmd, local, folder, result)
            if i:
                samples[mode].append(ms)
    for mode, times in samples.items():
        paired = median(t - b for t, b in zip(times, samples["base"]))
        print(case, mode, "p50 p95 delta-ms", f"{median(times):.3f}",
              f"{sorted(times)[math.ceil(rounds * .95) - 1]:.3f}", f"{paired:+.3f}", flush=True)


def coverage(folder, env):
    ok = hits = 0
    sources = sorted((ROOT / "examples/run").glob("*.modal"))
    for src in sources:
        proc = subprocess.run(["./modal", "-b", "native", "-o", "example", str(src)],
                              cwd=folder, capture_output=True,
                              env=dict(env, AFFINE_TRIAL="early", AFFINE_TRACE="1"))
        if not proc.returncode:
            ok += 1
            if b"affine" in proc.stderr.splitlines():
                print("covered", src.name)
                hits += 1
    print("examples: seen, compiled, with reductions", len(sources), ok, hits, flush=True)


def measure(folder, rounds, lots):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("MODAL_", "AFFINE_"))}
    env["TMPDIR"] = str(folder)
    coverage(folder, env)
    cases = {"single": program(1, 5), "many": program(256, 5),
             "long": program(256, 12), "division": program(256, 5, reject=True),
             "loop-elf": program(1, 5, loop=2000000)}
    for i in range(lots):
        for name, inputs in cases.items():
            bench(folder, env, name, inputs, rounds, 77 + i)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-n", type=int, default=51)
    parser.add_argument("--lots", type=int, default=3)
    args = parser.parse_args()
    if min(args.n, args.lots) < 1:
        parser.error("positive rounds and lots required")
    with TemporaryDirectory(prefix="modal-affine-") as tmp:
        root = Path(tmp)
        build(root)
        measure(root, args.n, args.lots)
