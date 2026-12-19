#!/usr/bin/env python3
"""EXP-15 on a program with thousands of functions of mixed sizes (the examples have a median of 14,
too few for a band to hold more than one). Generates N functions whose bodies have 1..40 statements
(log-uniform), each calling two earlier ones, then applies edits to random functions and measures
the same four things as sim.py. Run:  python3 -I src/v2/tools/layout/large.py [N] [EDITS]"""
import math, random, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent))
import sim

N = int(sys.argv[1]) if len(sys.argv) > 1 else 3000
E = int(sys.argv[2]) if len(sys.argv) > 2 else 60


def program(k, extra=None, bump=None, newfn=False):
    out = ['print := import("std").io.print', 'u64 seed = 1']
    for i in range(N):
        rnd = random.Random(7 * 100003 + i)
        n = int(math.exp(rnd.uniform(0, math.log(40))))
        if extra == i:
            n += 1
        out.append(f'f{i}(a: u64, b: u64): u64 {{')
        out.append(f'    u64 x = a * {i % 13 + 2} + b' + (' + 100003' if bump == i else ''))
        for j in range(n):
            out.append(f'    x = (x * {j % 7 + 3} + {rnd.randrange(1000)}) / {j % 5 + 2} + b')
        if i >= 2:
            out.append(f'    x = x + f{rnd.randrange(i)}(x, a) + f{rnd.randrange(i)}(b, x)')
        out.append('    return x\n}')
    if newfn:
        out.append('zz(a: u64, b: u64): u64 {\n    return a * 977 + b\n}')
    out.append('main(): u8 {\n    u64 t = 0')
    for i in range(N):
        out.append(f'    t = t + f{i}(seed, 2)')
    if newfn:
        out.append('    t = t + zz(seed, 3)')
    out.append('    print("all", t)\n    return 0\n}')
    return '\n'.join(out)


def elf(text):
    with tempfile.TemporaryDirectory(prefix='large-') as d:
        p = Path(d, 'p.modal'); p.write_text(text)
        assert sim.build_one(str(p), str(sim.ROOT / 'std'), str(Path(d, 'o')))
        return sim.parse_elf(Path(d, 'o'))


rnd = random.Random(3)
base = elf(program(0))
print(f'{N} functions requested, {len(base["fns"])} found, text {len(base["data"])} B')
configs = {'a (today)': None, 'pow2/load1': (1, 1.0), 'quarter/load1': (4, 1.0), 'quarter/geo': (4, 'geo'),
           'pow2/geo': (1, 'geo'), 'quarter/geo4': (4, 'geo4')}
kinds = {'number': lambda i: program(0, bump=i), 'grow': lambda i: program(0, extra=i), 'newfn': lambda i: program(0, newfn=True)}
res = {}
for kind, mk in kinds.items():
    es = [elf(mk(rnd.randrange(N))) for _ in range(E if kind != 'newfn' else 1)]
    for name, cfg in configs.items():
        if cfg is None:
            lay = sim.real_layout
        else:
            lay = (lambda c: lambda b: sim.band_layout(b, *c)[:2])(cfg)
        ms = [sim.compare(base, e, lay) for e in es]
        keep = [m['same'] / m['matched'] for m in ms]
        pat = [m['patches'] / m['calls'] for m in ms]
        diff = [m['diff'] for m in ms]
        wr = [m['written'] for m in ms]
        empty = ''
        if cfg:
            _, _, bands, used = sim.band_layout(es[0], *cfg)
            empty = f' empty {1 - used / bands:6.3f} bands/text {bands / (len(es[0]["data"]) - len(es[0]["prefix"])):5.3f}'
        mean = lambda v: sum(v) / len(v)
        print(f'{kind:7s} {name:14s} kept mean {mean(keep):6.3f} min {min(keep):6.3f} | patch mean {mean(pat):6.3f} max {max(pat):6.3f}'
              f' | diff mean {mean(diff):8.0f} | written mean {mean(wr):6.0f}{empty}')
