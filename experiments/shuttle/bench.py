# bench.py MODAL3 SHUTTLE [ROUNDS]: the time of the program, of the compiler, and of the ways the prototype can be told to work.
# Every row is the least of ROUNDS runs, taken in turns so that a slow moment of the machine falls on everybody. Times are of the processor (user), so
# another program running takes little from them; the wall clock is used only where it is what matters (several workers, the first answer).
import os, re, resource, subprocess, sys, tempfile, time

modal3, shuttle = sys.argv[1:3]; rounds = int(sys.argv[3]) if len(sys.argv) > 3 else 5
tmp = tempfile.mkdtemp(prefix="bench"); here = os.path.dirname(os.path.abspath(__file__)); src = tmp
for p in os.listdir(here + "/programs"): open(f"{tmp}/{p}", "w").write(open(f"{here}/programs/{p}").read())
subprocess.run([sys.executable, "-I", here + "/gen.py", tmp], check=True)
def cpu(cmd, env=None):
    a = resource.getrusage(resource.RUSAGE_CHILDREN); t = time.perf_counter()
    p = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=dict(os.environ, **(env or {})))
    b = resource.getrusage(resource.RUSAGE_CHILDREN); w = time.perf_counter() - t
    return (b.ru_utime + b.ru_stime - a.ru_utime - a.ru_stime) * 1e3, w * 1e3
def table(title, rows, cols, wall=False): # rows: name -> col -> (command, environment)
    best = {}
    for _ in range(rounds):
        for r in rows:
            for c in cols:
                if c in rows[r]: v = cpu(*rows[r][c])[wall]; best[r, c] = min(best.get((r, c), 1e9), v)
    print(f"\n{title}\n  {'':10}" + "".join(f"{c:>12}" for c in cols))
    for r in rows: print(f"  {r:10}" + "".join(f"{best[r, c]:12.2f}" if (r, c) in best else f"{'':>12}" for c in cols))

one = {"MODAL_JOBS": "1"}; rows = {}
def says(cmd): p = subprocess.run(cmd, capture_output=True); return p.returncode, p.stdout
for p in ("fib", "nest", "calls", "tiny", "coll", "array", "tail", "lift"):
    f = f"{src}/{p}.modal"; c = f"{tmp}/{p}.c"; open(c, "wb").write(subprocess.run([shuttle, "--c", f], stdout=subprocess.PIPE).stdout)
    for o in ("O1", "O2"): subprocess.run(["gcc", "-w", "-" + o, c, "-o", f"{tmp}/{p}-{o}"], check=True)
    rows[p] = {"v3": ([modal3, "--run", f], one), "shuttle": ([shuttle, f], None), "no inlining": ([shuttle, "--no-inline", f], None), "patched": ([shuttle, "--patch", f], None),
               "no pinning": ([shuttle, "--no-pin", f], None), "no lifting": ([shuttle, "--no-lift", f], None), "gcc -O1": ([f"{tmp}/{p}-O1"], None), "gcc -O2": ([f"{tmp}/{p}-O2"], None)}
    want = says([modal3, "--run", f]) # a program that dies early is not a fast one
    for c in list(rows[p]):
        got = says(rows[p][c][0])
        if got != want: print(f"{p}, {c}: not measured, it ends with status {got[0]} and v3 with {want[0]}"); del rows[p][c]
table("the program, whole process, ms of processor", rows, ["v3", "shuttle", "no inlining", "patched", "no pinning", "no lifting", "gcc -O1", "gcc -O2"])

big = ["reached", "k32"]; rows = {}; wall = {}
for p in ["hello"] + big:
    f = f"{src}/{p}.modal"; k = f"{tmp}/{p}.kept"; subprocess.run([shuttle, "--keep", k, f], check=True)
    rows[p] = {"v3 check": ([modal3, "--check", f], one), "v3 run": ([modal3, "--run", f], one), "check": ([shuttle, "--check", f], None), "run": ([shuttle, f], None), "lazy": ([shuttle, "--lazy", f], None), "kept": ([shuttle, "--kept", k], None)}
    wall[p] = {"v3, 4": ([modal3, "--run", f], {"MODAL_JOBS": "4"}), "run, 4": ([shuttle, "--jobs=4", f], None), "v3, 1": ([modal3, "--run", f], one), "run, 1": ([shuttle, f], None), "lazy": ([shuttle, "--lazy", f], None), "kept": ([shuttle, "--kept", k], None)}
table("compile and run, one worker, ms of processor", rows, ["v3 check", "v3 run", "check", "run", "lazy", "kept"])
table("compile and run, ms on the wall", wall, ["v3, 4", "v3, 1", "run, 4", "run, 1", "lazy", "kept"], True)

print("\nwhere the time goes, one worker, ms on the wall")
for p in big:
    best = None
    for _ in range(rounds):
        e = subprocess.run([shuttle, "--stats", f"{src}/{p}.modal"], capture_output=True, text=True).stderr; k = [float(x) for x in re.findall(r"(?:read|faces|constants|bodies|holes|all) ([0-9.]+)", e)[:6]]
        c = float(re.search(r"bodies ([0-9.]+)", subprocess.run([shuttle, "--check", "--stats", f"{src}/{p}.modal"], capture_output=True, text=True).stderr).group(1))
        k = k[:3] + [c, k[3]] + k[4:]; best = k if best is None else [min(a, b) for a, b in zip(best, k)]
    best[4] -= best[3] # the bodies with the code, less the bodies without it
    print(f"  {p:10} read {best[0]:.2f}  faces {best[1]:.2f}  constants {best[2]:.2f}  forward {best[3]:.2f}  backward {best[4]:.2f}  holes {best[5]:.2f}  all {best[6]:.2f}")

print("\nan edit of one function of `reached`, ms on the wall")
f = f"{src}/reached.modal"; g = f"{src}/after.modal"; t = open(f).read(); open(g, "w").write(t.replace("return f27000(b, a + 2) + 1", "return f27000(b, a + 5) + 1")); best = None
for _ in range(rounds * 4):
    e = subprocess.run([shuttle, "--stats", "--edit", g, f], capture_output=True, text=True).stderr; k = [float(x) for x in re.findall(r"(?:edit: read|found|made|answered|all) ([0-9.]+)", e[e.index("edit:"):])]; best = k if best is None else [min(a, b) for a, b in zip(best, k)]
print("  read {:.3f}  found {:.3f}  made {:.3f}  calls answered {:.3f}  all {:.3f}".format(*best))
print("\nreading the words alone"); [print(f"  {p:10}", subprocess.run([shuttle, "--scan", f"{src}/{p}.modal"], capture_output=True, text=True).stdout.strip()) for p in big]
