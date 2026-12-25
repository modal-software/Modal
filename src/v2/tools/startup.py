"""Measure fresh processes, keeping both Modal caches private. Run after make."""
import argparse
import math
import os
from pathlib import Path
import random
import statistics
import subprocess
from tempfile import TemporaryDirectory
from time import perf_counter_ns

ROOT = Path(__file__).resolve().parents[3]


def run(cmd, env, expected=None):
    start = perf_counter_ns()
    with subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE) as p:
        first = p.stdout.read(1)
        observed = perf_counter_ns()
        output = first + p.stdout.read()
        status = p.wait()
        end = perf_counter_ns()
    if status or (expected is not None and output != expected):
        raise RuntimeError(f"{cmd}: status {status}, stdout {output[:200]!r}")
    return (observed - start) / 1e6, (end - start) / 1e6


def project(folder):
    # All functions reachable. The mutable global keeps the input out of comptime.
    n = 256
    path = folder / "main.modal"
    path.write_text('print := import("std").io.print\nu64 seed = 1\n'
                    + ''.join(f'u64 f{i}(u64 x) {{ return x + {i} }}\n' for i in range(n))
                    + 'main(): u8 {\n    u64 s = 0\n'
                    + ''.join(f'    s = s + f{i}(seed)\n' for i in range(n))
                    + '    print(s)\n    return 0\n}\n')
    return str(path), f"{n * (n + 1) // 2}\n".encode()


def measure(name, src, expected, root, rounds):
    exe = str(root / "program")
    native = ["./modal", "-b", "native"]
    build = native + ["-o", exe, src]
    c = ["./modal", "-b", "c", "--run", src]
    cached = native + ["--cache", "--run", src]
    # None denotes a compiler-only invocation. Its first output is not a program byte.
    cases = {
        "C empty": (c, expected), "C hit": (c, expected),
        "native": (native + ["--run", src], expected),
        "F2 empty": (cached, expected), "F2 warm": (cached, expected),
        "build": (build, None), "AOT": ([exe], expected),
    }
    env = {k: v for k, v in os.environ.items() if not k.startswith("MODAL_") and k != "CC"}
    data = {key: [] for key in cases}
    sizes = {}
    rng = random.Random(77)
    run(build, env)
    for i in range(rounds + 1):
        order = list(cases)
        rng.shuffle(order)
        for key in order:
            cmd, wanted = cases[key]
            folder = root / (key.replace(" ", "-") + (str(i) if key.endswith("empty") else ""))
            folder.mkdir(exist_ok=True)
            local = dict(env, TMPDIR=str(folder), MODAL_CACHE=str(folder / "cache"))
            times = run(cmd, local, wanted)
            if i:  # the first round populates the reusable caches
                data[key].append(times)
            if i == rounds:
                sizes[key] = sum(p.stat().st_size for p in folder.rglob("*") if p.is_file())
                if key in ("build", "AOT"):
                    sizes[key] = Path(exe).stat().st_size
    # The compiler's own counters, outside the timed runs. Not process RSS.
    for key, cmd in (("native", native + ["--run", src]), ("F2 warm", cached)):
        folder = root / key.replace(" ", "-")
        stats = subprocess.check_output(cmd + ["--stats"], cwd=ROOT, text=True,
                                        env=dict(env, TMPDIR=str(folder), MODAL_CACHE=str(folder / "cache")))
        for line in stats.splitlines():
            if line.startswith(("memory ", "memory:", "code cache:", "value cache:")):
                print("#", name, key, line)
    for key, samples in data.items():
        first, total = zip(*samples)
        def summary(values):
            return f"{statistics.median(values):.3f} {sorted(values)[math.ceil(.95 * rounds)-1]:.3f}"
        print(name, key, summary(first) if cases[key][1] is not None else "- -",
              summary(total), sizes[key], sep=" | ")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-n", type=int, default=51)
    args = parser.parse_args()
    if args.n < 1:
        parser.error("positive sample count required")
    print("program | mode | first byte p50 p95 (ms) | exit p50 p95 (ms) | retained bytes")
    for name in ("hello", "type_vars", "fanout256"):
        with TemporaryDirectory(prefix="modal-start-") as tmp:
            root = Path(tmp)
            if name == "fanout256":
                src, expected = project(root)
            else:
                src = f"examples/run/{name}.modal"
                expected = (ROOT / src).with_suffix(".expected").read_bytes()
            measure(name, src, expected, root, args.n)


if __name__ == "__main__":
    main()
