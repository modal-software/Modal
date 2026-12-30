#!/usr/bin/env python3
# cut_bench.py REF [ROUNDS] [GENERATED...]: the machine code that v3 makes against that of the binary REF (a modal3 built
# before a change), one after the other in every round: the programs that measure (experiments/shuttle), ms of
# processor; and of each GENERATED program (experiments/shuttle/gen.py) the time to make its code with 1 worker, the
# whole run with 4, the bytes of code and the most memory. The least of all rounds.
# (from the root, after `make v3`)
import os, re, resource, subprocess, sys, tempfile, time
v3 = os.path.abspath(os.environ.get("V3", "./modal3")); ref = os.path.abspath(sys.argv[1]); rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 7
here = "experiments/shuttle/"
progs = [here + f"claims/{p}.modal" for p in ("chain", "plain", "known_argument")] + \
        [here + f"programs/{p}.modal" for p in ("array", "calls", "coll", "fib", "lift", "nest", "tiny")]


def run(file, old, **more):
    env = dict(os.environ, MODAL_STD=os.path.abspath("std"), **more)
    r, w = os.pipe()
    t = time.perf_counter()
    p = subprocess.Popen([ref if old else v3, "--run", file], env=env, stdout=subprocess.DEVNULL, stderr=w)
    os.close(w)
    with os.fdopen(r) as f:
        said = f.read()
    _, status, use = os.wait4(p.pid, 0)
    assert status == 0, (file, said[-300:])
    return (use.ru_utime + use.ru_stime) * 1e3, (time.perf_counter() - t) * 1e3, use.ru_maxrss / 1024, said


print("%-16s %10s %10s" % ("ms", "REF", "now"))
for p in progs:
    best = [9e9, 9e9]
    for _ in range(rounds):
        for new in (0, 1):
            best[new] = min(best[new], run(p, not new, MODAL_JOBS="1")[0])
    print("%-16s %10.1f %10.1f   %+.0f%%" % (os.path.basename(p)[:-6], *best, 100 * best[1] / best[0] - 100), flush=True)
for g in sys.argv[3:]:
    rows = {}
    for _ in range(3 * rounds):
        for new in (0, 1):
            _, _, mb, said = run(g, not new, MODAL_JOBS="1", MODAL3_PTIME="1")
            code = float(re.search(r"ptime cut: code\s+([\d.]+) us", said)[1]) / 1e3
            got = {"code, 1 worker, ms": code, "memory, 1 worker, MB": mb, "all, 4 workers, ms": run(g, not new, MODAL_JOBS="4")[1]}
            for k, v in got.items():
                rows.setdefault(k, [9e9, 9e9])[new] = min(rows.get(k, [9e9, 9e9])[new], v)
    for new in (0, 1):
        with tempfile.NamedTemporaryFile() as f:
            run(g, not new, MODAL3_CUT_DUMP=f.name)
            rows.setdefault("code, bytes", [0, 0])[new] = os.path.getsize(f.name)
    print(g)
    for k, v in rows.items():
        print("  %-22s %10.1f %10.1f   %+.1f%%" % (k, *v, 100 * v[1] / v[0] - 100))
