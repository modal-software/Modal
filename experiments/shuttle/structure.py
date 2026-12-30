# structure.py SHUTTLE STAGES PHASES BIG_DIR [ROUNDS]: the two ways of cutting the same compiler, one beside the other.
# SHUTTLE is shuttle.c, STAGES is stages.c, PHASES is stages.c with -DPHASES, BIG_DIR is where gen.py wrote `reached` and `k32`.
# The runs are taken in turns, and what is said is the least of all rounds: the same machine, the same minute.
import glob, os, re, resource, subprocess, sys
shuttle, stages, phases, big = sys.argv[1:5]; rounds = int(sys.argv[5]) if len(sys.argv) > 5 else 9
here = os.path.dirname(os.path.abspath(__file__)); both = {"shuttle": shuttle, "stages": stages}
def one(cmd):
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True); out, err = p.communicate(); return p.returncode, out, err
def peak(cmd): # MB
    pid = os.fork()
    if not pid:
        null = os.open(os.devnull, os.O_WRONLY); os.dup2(null, 1); os.dup2(null, 2); os.execv(cmd[0], cmd)
    return os.wait4(pid, 0)[2].ru_maxrss / 1024
def least(cmds, pick): # {name: command} to {name: the least of each number that pick takes from what it says}
    best = {}
    for _ in range(rounds):
        for name, cmd in cmds.items():
            code, out, err = one(cmd); v = pick(err)
            if v is None: sys.exit(f"{cmd}: {code} {err[:200]}")
            best[name] = [min(a, b) for a, b in zip(best.get(name, v), v)]
    return best
def numbers(pattern): return lambda err: (lambda m: [float(x) for x in m.groups()] if m else None)(re.search(pattern, err, re.S))

print(f"compiling, ms on the wall, the least of {rounds}")
print(f"  {'':22}{'shuttle':>10}{'stages':>10}{'stages/shuttle':>16}")
for name in ("reached", "k32"):
    f = f"{big}/{name}.modal"
    for jobs in (1, 4):
        b = least({k: [v, "--stats", f"--jobs={jobs}", f] for k, v in both.items()}, numbers(r"bodies ([\d.]+)  holes [\d.]+  all ([\d.]+) ms"))
        for i, what in enumerate(("bodies only", "everything")): print(f"  {name + ', ' + str(jobs) + ': ' + what:32}{b['shuttle'][i]:8.1f}{b['stages'][i]:10.1f}{b['stages'][i] / b['shuttle'][i]:12.2f}")
    size = {k: int(re.search(r"(\d+) bytes of code", one([v, "--stats", f])[2])[1]) for k, v in both.items()}; print(f"  {name + ': bytes of code':30}{size['shuttle']:10}{size['stages']:10}{size['stages'] / size['shuttle']:12.2f}")
    m = {k: min(peak([v, f]) for _ in range(3)) for k, v in both.items()}; print(f"  {name + ': memory, MB':32}{m['shuttle']:8.1f}{m['stages']:10.1f}{m['stages'] / m['shuttle']:12.2f}")

print("\nthe program, ms on the wall"); product = 1; n = 0
for f in sorted(glob.glob(here + "/programs/*.modal")):
    name = os.path.basename(f)[:-6]
    if name == "hello": continue
    b = least({k: [v, "--stats", f] for k, v in both.items()}, numbers(r"the program ([\d.]+) ms")); r = b["stages"][0] / b["shuttle"][0]; product *= r; n += 1
    print(f"  {name:32}{b['shuttle'][0]:8.1f}{b['stages'][0]:10.1f}{r:12.2f}")
print(f"  {'geometric mean':50}{product ** (1 / n):12.2f}")

print("\nwhere the time of the stages goes (with the clock on, so it is slower than above)")
for name in ("reached", "k32"): print(name); print(one([phases, "--stats", f"{big}/{name}.modal"])[2].split("\nread")[0])
