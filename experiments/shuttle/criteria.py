#!/usr/bin/env python3
# criteria.py MODAL3 MODAL2 SHUTTLE GENERATED [ROUNDS]: the three things the architecture is judged by, side by side. GENERATED: the folder where gen.py wrote reached.modal and k32.modal.
# speed: the delivered program, least ms of processor of interleaved rounds; memory: the most a process held; size: bytes of the whole executable.
# "as written": no loops joined and no lanes. The C is the prototype's own tape (--c), and for chain the same loops by hand (claims/chain-three.c, claims/chain-one.c), because the tape has them joined already.
import os, subprocess, sys, tempfile
v3, v2, shuttle, made = map(os.path.abspath, sys.argv[1:5]); rounds = int(sys.argv[5]) if len(sys.argv) > 5 else 7
here = "."; os.chdir(os.path.dirname(os.path.abspath(__file__))); tmp = tempfile.mkdtemp()
rss = tmp + "/rss"; open(rss + ".c", "w").write(r'''#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
int main(int c, char **v) { (void)c; pid_t p = fork(); if (!p) { int o = open("/dev/null", O_WRONLY); dup2(o, 1); dup2(o, 2); execv(v[1], v + 1); _exit(127); }
    int s; struct rusage u; wait4(p, &s, 0, &u); printf("%d %ld %d\n", s, u.ru_maxrss, (int)((u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000000 + u.ru_utime.tv_usec + u.ru_stime.tv_usec)); }''')
subprocess.run(["gcc", "-O2", "-static", "-o", rss, rss + ".c"], check=True) # small and static: what a child holds before exec counts as its own, so the parent must hold nothing
def once(cmd):
    s, kb, us = map(int, subprocess.run([rss, *cmd], stdout=subprocess.PIPE, check=True).stdout.split()); return s, kb / 1024, us / 1000
def table(title, rows, cols, unit): # rows: name -> {column: command}
    best = {}; peak = {}
    for _ in range(rounds):
        for r, cs in rows.items():
            for c, cmd in cs.items():
                s, mb, ms = once(cmd); assert s == 0, (cmd, s); k = (r, c); best[k] = min(best.get(k, 1e9), ms); peak[k] = max(peak.get(k, 0), mb)
    for what, got, f in (("ms of processor", best, "{:14.2f}"), ("MB at most", peak, "{:14.1f}")):
        print(f"\n{title}, {what}\n{'':16}" + "".join(f"{c:>14}" for c in cols))
        for r, cs in rows.items(): print(f"{r:16}" + "".join(f.format(got[r, c]) if c in cs else " " * 14 for c in cols))
def gcc(flags, src, out): return out if subprocess.run(["gcc", *flags, "-fwrapv", "-w", "-o", out, src]).returncode == 0 else None
progs = [f"claims/{p}.modal" for p in ("chain", "plain", "known_argument")] + [f"programs/{p}.modal" for p in ("array", "calls", "coll", "fib", "lift", "nest", "tiny")]
rows, size = {}, {}
for p in progs:
    n = os.path.basename(p)[:-6]; x = f"{tmp}/{n}"; subprocess.run([shuttle, "--out", x, p], check=True); subprocess.run([shuttle, "--no-lanes", "--no-fuse", "--out", x + "-plain", p], check=True)
    c = f"{here}/claims/chain-three.c" if n == "chain" else x + ".c"
    if n != "chain": open(c, "wb").write(subprocess.run([shuttle, "--no-lanes", "--c", p], stdout=subprocess.PIPE, check=True).stdout)
    row = {"tear": [x], "as written": [x + "-plain"], "gcc -O2": [gcc(["-O2"], c, x + "-o2")], "gcc -O3": [gcc(["-O3"], c, x + "-o3")], "v3": [v3, "--run", p]}
    if subprocess.run([v2, "--backend", "native", "-o", x + "-v2", p], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0: row["v2"] = [x + "-v2"]
    rows[n] = row; gcc(["-Os", "-s", "-static"], c, x + "-os")
    size[n] = [os.path.getsize(f) if os.path.exists(f) else 0 for f in (x, x + "-v2", x + "-o2", x + "-os")]
rows["chain, by hand"] = {"gcc -O2": [gcc(["-O2"], f"{here}/claims/chain-one.c", tmp + "/one2")], "gcc -O3": [gcc(["-O3"], f"{here}/claims/chain-one.c", tmp + "/one3")]}
table("the program", rows, ["tear", "as written", "gcc -O2", "gcc -O3", "v2", "v3"], "")
print(f"\nthe executable, bytes\n{'':16}" + "".join(f"{c:>18}" for c in ("tear", "v2 native", "gcc -O2, dynamic", "gcc -Os, static")))
for n, s in size.items(): print(f"{n:16}" + "".join(f"{b:18}" for b in s))
G = {g: f"{made}/{g}.modal" for g in ("reached", "k32")}
table("compiling", {**{g: {"check": [shuttle, "--check", p], "check, run": [shuttle, p], "executable": [shuttle, "--out", tmp + "/g", p], "four workers": [shuttle, "--jobs=4", "--out", tmp + "/g", p], "v3 check": [v3, "--check", p], "v3 run": [v3, "--run", p]} for g, p in G.items()}}, ["check", "check, run", "executable", "four workers", "v3 check", "v3 run"], "")
