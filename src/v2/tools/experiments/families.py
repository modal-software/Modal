"""Source-level upper-bound experiment for sharing code across constant variants."""
import argparse
import math
import os
from pathlib import Path
import random
from statistics import median
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[4]


def program(n, mode, rounds, *, leaf=False):
    expr = "x + k"
    for _ in range(8):
        expr = f"(({expr}) * 3 + 7) - 2" if leaf else f"(({expr}) * 3 + 7) / 2"
    lines = ['print := import("std").io.print', 'u64 seed = 1', f'u64 rounds = {rounds}']
    if mode != 'separate':
        lines.append(f'u64 shared(u64 x, u64 k) {{ return {expr} }}')
    calls = []
    total = 0
    for i in range(1, n + 1):
        value = 1 + i
        for _ in range(8):
            value = value * 3 + 5 if leaf else (value * 3 + 7) // 2
        total += value
        call = f'shared(seed, {i})'
        if mode != 'direct':
            body = expr.replace('k', str(i)) if mode == 'separate' else f'shared(x, {i})'
            lines.append(f'u64 f{i}(u64 x) {{ return {body} }}')
            call = f'f{i}(seed)'
        calls.append(f'    s = s + {call}')
    lines += ['u64 batch() {', '    u64 s = 0', *calls, '    return s', '}',
              'u64 repeat(u64 0, u64 acc): acc',
              'u64 repeat(u64 n, u64 acc): repeat(n - 1, acc + batch())',
              'main(): u8 {', '    print(repeat(rounds, 0))', '    return 0', '}']
    return '\n'.join(lines) + '\n', f'{total * rounds}\n'.encode()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('-n', type=int, default=31)
    args = parser.parse_args()
    rng = random.Random(42)
    modes = ['separate', 'wrapper', 'direct']
    binary = ROOT / 'modal'
    env = {k: v for k, v in os.environ.items() if not k.startswith('MODAL_')}
    print('variants rounds mode source_B ELF_B p50_ms p95_ms')
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'main.modal'
        for n in (32, 512):
            for rounds in (1, 2000000 // n):
                samples = {m: [] for m in modes}
                programs = {m: program(n, m, rounds) for m in modes}
                for mode, (source, expected) in programs.items():
                    src.write_text(source)
                    exe = Path(tmp) / mode
                    subprocess.check_output([binary, '-b', 'native', '-o', exe, src], env=env)
                    if subprocess.check_output([exe], env=env, timeout=10) != expected:
                        raise RuntimeError(mode)
                for trial in range(args.n + 1):
                    rng.shuffle(modes)
                    for mode in modes:
                        source, expected = programs[mode]
                        src.write_text(source)
                        cmd = [binary, '-b', 'native', '--run', src] if rounds == 1 else [Path(tmp) / mode]
                        start = time.perf_counter_ns()
                        out = subprocess.check_output(cmd, env=env, timeout=10)
                        ms = (time.perf_counter_ns() - start) / 1e6
                        if out != expected:
                            raise RuntimeError((mode, expected, out))
                        if trial:
                            samples[mode].append(ms)
                for mode, times in samples.items():
                    print(n, rounds, mode, len(programs[mode][0]), (Path(tmp) / mode).stat().st_size,
                          '%.3f' % median(times), '%.3f' % sorted(times)[math.ceil(.95 * args.n) - 1],
                          flush=True)


if __name__ == '__main__':
    main()
