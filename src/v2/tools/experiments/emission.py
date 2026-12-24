"""Compare existing native emitters on identical inputs. Run with python3 -I."""
import argparse
import math
import os
from pathlib import Path
import random
import re
from runpy import run_path
from statistics import median
import subprocess
import tempfile
from time import perf_counter_ns

here = Path(__file__).resolve()
program = run_path(str(here.with_name("families.py")))["program"]
binary = here.parents[4] / "modal"


def invoke(cmd, env, expected=None):
    start = perf_counter_ns()
    out = subprocess.check_output(cmd, timeout=20, env=env)
    ms = (perf_counter_ns() - start) / 1e6
    if expected is not None and out != expected:
        raise RuntimeError((cmd, expected, out[:200]))
    return out, ms


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-n", type=int, default=31)
    parser.add_argument("--leaf", action="store_true", help="compare three paths on immediate arithmetic")
    args = parser.parse_args()
    if args.n < 1:
        parser.error("expected a positive sample count")
    rng = random.Random(42)
    base = {k: v for k, v in os.environ.items() if not k.startswith("MODAL_")}
    print("variants regs ELF_B code_B budget_RAM_B compiler_peak run_ms_p50/p95 elf_ms_p50/p95")
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder) / "main.modal"
        for n in (32, 512):
            short, answer = program(n, "separate", 1, leaf=args.leaf)
            long, total = program(n, "separate", 2000000 // n, leaf=args.leaf)
            modes = ["0", "1", "leaf"] if args.leaf else ["0", "1"]
            stats, samples = {}, {}
            src.write_text(long)
            for mode in modes:
                env = dict(base, MODAL_REGS=mode)
                exe = Path(folder) / mode
                out, _ = invoke([binary, "-b", "native", "--stats", "-o", exe, src], env)
                if mode == "leaf" and f"leaf emitted {n}".encode() not in out.splitlines():
                    raise RuntimeError(out)
                code, ram = re.search(rb"memory +code (\d+) B, ram (\d+) B", out).groups()
                peak = re.search(rb"in use, +([\d.]+ \w+) taken from the system at peak", out)[1]
                stats[mode] = exe.stat().st_size, int(code), int(ram), peak.decode()
                samples[mode] = [[], []]
            src.write_text(short)
            for trial in range(args.n + 1):
                rng.shuffle(modes)
                for mode in modes:
                    env = dict(base, MODAL_REGS=mode)
                    for i, (cmd, expected) in enumerate((
                        ([binary, "-b", "native", "--run", src], answer),
                        ([Path(folder) / mode], total),
                    )):
                        _, ms = invoke(cmd, env, expected)
                        if trial:
                            samples[mode][i].append(ms)
            for mode in sorted(modes):
                print(n, mode, *stats[mode], *(f"{median(t):.3f}/{sorted(t)[math.ceil(.95*args.n)-1]:.3f}"
                                               for t in samples[mode]), flush=True)


if __name__ == "__main__":
    main()
