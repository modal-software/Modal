# options.py SHUTTLE [ROUNDS]: the programs as they come, with --again --select, with the better of the two, and in C by gcc -O2 and clang -O2.
import math, os, subprocess, sys, tempfile, time
shuttle = sys.argv[1]; rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 9; here = os.path.dirname(os.path.abspath(__file__)); ps = "hello fib nest calls tiny coll array".split(); m = {}; said = {}
with tempfile.TemporaryDirectory() as t:
    for p in ps:
        for c in ("gcc", "clang"): subprocess.run([c, "-O2", "-w", f"{here}/rivals/{p}.c", "-o", f"{t}/{p}-{c}"], check=True)
    who = {"as it comes": lambda p: [shuttle, f"{here}/programs/{p}.modal"], "both options": lambda p: [shuttle, "--again", "--select", f"{here}/programs/{p}.modal"], "gcc -O2": lambda p: [f"{t}/{p}-gcc"], "clang -O2": lambda p: [f"{t}/{p}-clang"]}
    for _ in range(rounds):
        for p in ps:
            for w, c in who.items():
                a = time.perf_counter(); r = subprocess.run(c(p), capture_output=True); a = (time.perf_counter() - a) * 1e3
                m[w, p] = min(m.get((w, p), 1e9), a); assert said.setdefault(p, r.stdout.strip()) == r.stdout.strip(), (p, w)
for p in ps: m["best of each", p] = min(m["as it comes", p], m["both options", p])
print("the whole process, ms on the wall, the least of %d; mean: of six, less `hello`, as it comes = 1" % rounds); print(f"{'':14}" + "".join(f"{p:>9}" for p in ps) + "     mean")
for w in ["as it comes", "both options", "best of each", "gcc -O2", "clang -O2"]:
    g = math.exp(sum(math.log((m[w, p] - m[w, "hello"]) / (m["as it comes", p] - m["as it comes", "hello"])) for p in ps[1:]) / 6); print(f"{w:14}" + "".join(f"{m[w, p]:9.1f}" for p in ps) + f"{g:9.2f}")
