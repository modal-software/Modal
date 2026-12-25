"""Compare complete native runs across two edits. Run after make on Linux."""
import argparse
import math
import os
from pathlib import Path
import random
import re
import resource
from statistics import median
import subprocess
from tempfile import TemporaryDirectory
from time import perf_counter_ns

ROOT = Path(__file__).resolve().parents[3]
STEPS = ("cold", "repeat", "one", "shared")


def revisions(n, deep):
    calls = "".join(f"    s = s + f{i}(seed)\n" for i in range(n))
    for shift, delta in ((1, 0), (1, 0), (1, 1), (2, 1)):
        functions = []
        total = 0
        for i in range(n):
            offset = delta if i == 0 else i
            expr = f"shift(x) + {offset}"
            value = 1 + shift + offset
            if deep:
                for _ in range(8):
                    expr = f"(({expr}) * 3 + 7) / 2"
                    value = (value * 3 + 7) // 2
            functions.append(f"u64 f{i}(u64 x) {{ return {expr} }}\n")
            total += value
        source = ('print := import("std").io.print\nu64 seed = 1\n'
                  f'u64 shift(u64 x) {{ return x + {shift} }}\n'
                  + "".join(functions) + 'main(): u8 {\n    u64 s = 0\n'
                  + calls + '    print(s)\n    return 0\n}\n')
        yield source, f"{total}\n".encode()


def invoke(cmd, env, expected):
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = perf_counter_ns()
    out = subprocess.check_output(cmd, env=env, cwd=ROOT)
    elapsed = (perf_counter_ns() - start) / 1e6
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = (after.ru_utime - before.ru_utime + after.ru_stime - before.ru_stime) * 1000
    if expected is not None and out != expected:
        raise RuntimeError(f"{cmd}: expected {expected!r}, got {out[:200]!r}")
    return elapsed, cpu, out


def inspect_cache(cmd, env, expected, cache, previous):
    _, _, out = invoke(cmd + ["--stats"], env, None)
    counts = re.search(rb"^code cache: (\d+) functions reused, (\d+) generated", out, re.M)
    if not counts or not out.endswith(expected):
        raise RuntimeError(out[:500])
    path, = cache.glob("*.cache")
    current = path.stat().st_ino, path.read_bytes()
    print("  reused/new", *map(int, counts.groups()), "bytes", len(current[1]),
          "replaced", bool(previous and previous[0] != current[0]),
          "identical", bool(previous and previous[1] == current[1]))
    return current


def sequence(programs, mode, binary):
    with TemporaryDirectory(prefix="modal-edits-") as tmp:
        root = Path(tmp)
        src, exe, cache = root / "main.modal", root / "app", root / "cache"
        env = {k: v for k, v in os.environ.items()
               if not k.startswith("MODAL_") and k not in ("CC", "RESEARCH_SKIP_SAVE")}
        env.update(TMPDIR=tmp, MODAL_CACHE=str(cache))
        native = [binary, "-b", "native"]
        cmd = native + (["--cache"] if mode != "direct" else []) + ["--run", str(src)]
        samples = []
        previous = None
        for step, (source, expected) in zip(STEPS, programs, strict=True):
            if step != "repeat":
                src.write_text(source)
            if mode == "inspect":
                previous = inspect_cache(cmd, env, expected, cache, previous)
                continue
            build_ms = build_cpu = 0
            if mode in ("elf", "elf+f2"):
                # The caller knows exactly when the source changed.
                if step != "repeat":
                    build = native + (["--cache"] if mode == "elf+f2" else [])
                    build_ms, build_cpu, _ = invoke(build + ["-o", str(exe), str(src)], env, None)
                cmd = [str(exe)]
            local = env
            if mode == "probe" and step == "repeat":
                local = dict(env, RESEARCH_SKIP_SAVE="1")
                old_inode = next(cache.glob("*.cache")).stat().st_ino
            ms, cpu, _ = invoke(cmd, local, expected)
            if local is not env and next(cache.glob("*.cache")).stat().st_ino != old_inode:
                raise RuntimeError("probe requires the experimental cache_save guard in main.c")
            samples.append((ms + build_ms, cpu + build_cpu))
        return samples


def measure(n, rounds, probe, deep):
    programs = list(revisions(n, deep))
    print(f"n={n}, source bytes={len(programs[0][0])}")
    binary = str(probe.resolve()) if probe else "./modal"
    sequence(programs, "inspect", binary)
    modes = ["f2", "probe"] if probe else ["direct", "f2", "elf", "elf+f2"]
    data = {mode: [] for mode in modes}
    rng = random.Random(77)
    for i in range(rounds + 1):
        rng.shuffle(modes)
        for mode in modes:
            samples = sequence(programs, mode, binary)
            if i:
                samples.append(tuple(map(sum, zip(*samples))))
                data[mode].append(samples)
    print("mode | step | wall p50 p95 | CPU p50 | paired wall delta p50 (ms)")
    base = data["f2" if probe else "direct"]
    for mode, rows in data.items():
        for j, step in enumerate((*STEPS, "sum")):
            wall, cpu = zip(*(row[j] for row in rows))
            delta = median(t - b[j][0] for t, b in zip(wall, base))
            p95 = sorted(wall)[math.ceil(.95 * rounds) - 1]
            print(f"{mode} | {step} | {median(wall):.3f} {p95:.3f} | {median(cpu):.3f} | {delta:+.3f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-n", type=int, default=51)
    parser.add_argument("--sizes", type=int, nargs="+", default=[256, 2048])
    parser.add_argument("--deep", action="store_true", help="add eight arithmetic steps per function")
    parser.add_argument("--probe", type=Path, help="experimental compiler with RESEARCH_SKIP_SAVE")
    args = parser.parse_args()
    if min(args.n, *args.sizes) < 1:
        parser.error("positive rounds and sizes required")
    for size in args.sizes:
        measure(size, args.n, args.probe, args.deep)
