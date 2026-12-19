#!/usr/bin/env python3
# EXP-13: per-n minimum over the runs of each variant, the oracle (best fixed order per n), totals.
import sys, collections
out = sys.argv[1] if len(sys.argv) > 1 else "out"
def load(name):
    # the calls at one n of one run add up; the best run of each n is kept
    acc = collections.defaultdict(float); ver = {}
    for l in open(f"{out}/{name}.runs"):
        r, n, v, dt, s = l.split(); n = int(n); acc[(r, n)] += int(dt) / 1e6; ver.setdefault(n, []).append(int(v))
    d = collections.defaultdict(lambda: 1e30)
    for (r, n), t in acc.items(): d[n] = min(d[n], t)
    return d, ver
ijk, _ = load("v1_0"); ikj, _ = load("v2_0")
ns = sorted(ijk)
import os
ks = [k for k in (0, 1, 2) if os.path.exists(f"{out}/v0_{k}.runs")]
sel = {k: load(f"v0_{k}") for k in ks}
orc = {n: min(ijk[n], ikj[n]) for n in ns}
print(f"{'n':>5} {'ijk':>8} {'ikj':>8} {'oracle':>8}", *[f"{k:>10}" for k in [("sel:pow2", "sel:n/64", "sel:n")[j] for j in ks]])
for n in ns:
    row = " ".join(f"{sel[k][0][n]:7.0f}{'ab'[min(sel[k][1][n])]}" for k in ks)
    print(f"{n:5d} {ijk[n]:8.0f} {ikj[n]:8.0f} {orc[n]:8.0f}  {row}")
T = lambda d: sum(d[n] for n in ns)
print(f"total ijk {T(ijk):.0f}  ikj {T(ikj):.0f}  oracle {T(orc):.0f}")
for k, nm in [(j, ("pow2", "n/64", "n")[j]) for j in ks]:
    t = T(sel[k][0]); print(f"selector {nm}: {t:.0f} ms = {100*(t/T(orc)-1):+.1f}% over the oracle, {100*(t/min(T(ijk),T(ikj))-1):+.1f}% over the best fixed order")
