#!/usr/bin/env python3
# control.py: how much of a compile the engine has in its hands, stage by stage.
#   python3 src/v3/tools/control.py [--runs N] [--flag --emit-c] [--bin ./modal3] FILE...
# Each stage is shown with the numbers of the run in which it took least: its time, how many cores
# worked, and what one worked alone (what more cores do not make shorter). Stages under 1% of the
# total go together in the last line. MODAL_JOBS says how many workers, as always.
import argparse, collections, os, re, subprocess
a = argparse.ArgumentParser()
a.add_argument('--runs', type=int, default=15)
a.add_argument('--flag', default='--emit-c')
a.add_argument('--bin', default='./modal3')
a.add_argument('--csv', action='store_true')
a.add_argument('files', nargs='+')
a = a.parse_args()
LINE = re.compile(r'^ptime (.+?)\s+([\d.]+) us(?:\s+cores\s+([\d.]+)\s+alone\s+([\d.]+) us)?')
for f in a.files:
    best, order = {}, []
    for _ in range(a.runs):
        r = subprocess.run([a.bin, a.flag, f], env={**os.environ, 'MODAL3_PTIME': '1'},
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        seen = collections.OrderedDict()
        for l in r.stderr.splitlines():
            m = LINE.match(l)
            if m:
                us, alone = float(m[2]), float(m[4]) if m[4] else float(m[2])
                o = seen.setdefault(m[1], [0, 0, 0])  # (a stage that comes twice is one)
                o[0] += us; o[1] += alone; o[2] += us * (float(m[3]) if m[3] else 1)
        for k, v in seen.items():
            if k not in best:
                order.append(k)
            if k not in best or v[0] < best[k][0]:
                best[k] = v
    total = sum(v[0] for v in best.values())
    if a.csv:
        for k in order:
            v = best[k]
            print(f'{os.path.basename(f)},{k},{v[0]/1e3:.3f},{v[2]/max(v[0],.001):.2f},{v[1]/1e3:.3f}')
        continue
    print(f'{f}: {total/1e3:.1f} ms in {a.runs} runs, best of each stage')
    print(f'  {"stage":24}{"ms":>8}{"cores":>7}{"alone ms":>10}')
    rest = [0, 0, 0]
    for k in order:
        v = best[k]
        if v[0] < total / 100:
            rest = [x + y for x, y in zip(rest, v)]
        else:
            print(f'  {k:24}{v[0]/1e3:8.2f}{v[2]/v[0]:7.2f}{v[1]/1e3:10.2f}')
    if rest[0]:
        print(f'  {"(the rest)":24}{rest[0]/1e3:8.2f}{rest[2]/rest[0]:7.2f}{rest[1]/1e3:10.2f}')
    alone = sum(v[1] for v in best.values())
    busy = sum(v[2] for v in best.values())
    print(f'  {"all":24}{total/1e3:8.2f}{busy/total:7.2f}{alone/1e3:10.2f}   ({100*alone/total:.0f}% on one core)')
