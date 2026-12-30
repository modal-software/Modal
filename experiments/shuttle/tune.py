# tune.py SHUTTLE [ROUNDS]: every set of the options that change the code, on every program, measured by running it; compiling is so cheap that choosing by trying is possible.
# Says, for each program, the code as it comes, the best single set for all of them, and the best set for each one. In ms, the least of ROUNDS, without the compiler.
import glob, itertools, math, os, re, subprocess, sys
shuttle = sys.argv[1]; rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 3; here = os.path.dirname(os.path.abspath(__file__))
flags = ["--again", "--select", "--no-lift", "--no-inline"]; sets = [c for n in range(len(flags) + 1) for c in itertools.combinations(flags, n)]
files = [f for f in sorted(glob.glob(here + "/programs/*.modal")) if not f.endswith("hello.modal")]; ms = {}; made = {}; says = {}
for _ in range(rounds):
    for f in files:
        for c in sets:
            p = subprocess.run([shuttle, "--stats", *c, f], capture_output=True, text=True); assert says.setdefault(f, p.stdout) == p.stdout, (f, c)
            t = float(re.search(r"the program ([\d.]+)", p.stderr)[1]); m = float(re.search(r"all ([\d.]+) ms", p.stderr)[1])
            ms[f, c] = min(ms.get((f, c), 1e9), t); made[f, c] = min(made.get((f, c), 1e9), m)
mean = lambda c: math.exp(sum(math.log(ms[f, c]) for f in files) / len(files)); one = min(sets, key=mean); name = lambda c: " ".join(c) or "as it comes"
print(f"{'':8}{'as it comes':>12}{'one for all':>12}{'one for each':>13}   which")
for f in files: b = min(sets, key=lambda c: ms[f, c]); print(f"{os.path.basename(f)[:-6]:8}{ms[f, ()]:12.1f}{ms[f, one]:12.1f}{ms[f, b]:13.1f}   {name(b)}")
each = math.exp(sum(math.log(min(ms[f, c] for c in sets)) for f in files) / len(files))
print(f"one for all: {name(one)}; mean against as it comes: {mean(one) / mean(()):.2f}; one for each: {each / mean(()):.2f}")
print(f"making one variant of a program: {sum(made.values()) / len(made):.2f} ms, starting the compiler and reading the text included")
