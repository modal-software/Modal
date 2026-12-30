# extra.py MODAL3 SHUTTLE: the measures of the study that bench.py does not make. Each is the least of nine runs.
import collections, glob, os, random, re, subprocess, sys, tempfile

modal3, shuttle = map(os.path.abspath, sys.argv[1:3]); here = os.path.dirname(os.path.abspath(__file__)); root = os.path.dirname(os.path.dirname(here))
os.chdir(tempfile.mkdtemp(prefix="extra")); IO = 'print := import("std").io.print\n'; TYPE = 'type := import("std").type\n'
def write(name, text): open(name, "w").write(text); return name
def stats(what, *args): # the least of a number that --stats prints
    return min(float(re.search(what + r" ([0-9.]+)", subprocess.run([shuttle, "--stats", *args], capture_output=True, text=True).stderr).group(1)) for _ in range(9))
def both(*args): return [subprocess.run([*c, *args], capture_output=True, text=True, timeout=60) for c in ([modal3, "--run"], [shuttle])]

print("a short function that 20,000 others use, edited: ms to make again what changed and to answer the calls")
def popular(k, n=20000):
    return IO + f"inc(x: u64): u64 {{ return x + {k} }}\n" + "".join(f"g{i}(x: u64): u64 {{ return inc(x) * {i % 50 + 3} }}\n" for i in range(n)) + "main(): u8 {\n    u64 t = 0\n" + "".join(f"    t = t + g{i}(t)\n" for i in range(0, n, 40)) + "    print(t)\n    return 0\n}\n"
was, now = write("was.modal", popular(3)), write("now.modal", popular(5)); want = both(now)[0].stdout
for name, how in (("copied on the tape", []), ("over the call", ["--no-inline", "--patch"])):
    assert subprocess.run([shuttle, *how, "--edit", now, was], capture_output=True, text=True).stdout == want
    print(f"  {name:20} made {stats('edit:.*made', *how, '--edit', now, was):.3f}  answered {stats('edit:.*answered', *how, '--edit', now, was):.3f}")

print("20,000 functions that use a template with 64 signatures, and with the 64 written by hand: ms, everything")
r = random.Random(1); kinds = "u8 u16 u32 u64 i8 i16 i32 i64".split(); uses = [(r.choice(kinds), r.choice(kinds)) for _ in range(20000)]; body = "{\n    if b > 3 { return a * 3 }\n    return a + 1\n}\n"
end = "main(): u8 {\n    print(f1(1, 2))\n    return 0\n}\n"
tpl = write("template.modal", IO + TYPE + "mix(A: type, B: type, a: A, b: B): A " + body + "".join(f"f{i}(x: {a}, y: {b}): {a} {{\n    return mix({a}, {b}, x, y)\n}}\n" for i, (a, b) in enumerate(uses)) + end)
hand = write("hand.modal", IO + "".join(f"mix_{a}_{b}(a: {a}, b: {b}): {a} " + body for a in kinds for b in kinds) + "".join(f"f{i}(x: {a}, y: {b}): {a} {{\n    return mix_{a}_{b}(x, y)\n}}\n" for i, (a, b) in enumerate(uses)) + end)
for how in (["--no-inline"], []): print(f"  {' '.join(how) or 'copying':12} template {stats('all', *how, tpl):.1f}  by hand {stats('all', *how, hand):.1f}")

print("a number worked out while compiling")
for n in (24, 32):
    f = write("constant.modal", IO + f"fib(n: u64): u64 {{\n    if n < 2 {{ return n }}\n    return fib(n - 1) + fib(n - 2)\n}}\nk: u64 = fib({n})\nmain(): u8 {{\n    print(k)\n    return 0\n}}\n")
    v3, sh = both(f); print(f"  fib({n}): {stats('constants', f):.2f} ms, gives {sh.stdout.strip()}; v3: {v3.stdout.strip() or 'refused, it takes more steps than comptime_steps' if 'comptime_steps' in v3.stderr else 'refused'}")

print("names read sixteen bytes at a time, and one: ms for the .modal files of examples/ and std/, forty times over")
text = "".join(open(f, errors="replace").read() for d in ("examples", "std") for f in sorted(glob.glob(f"{root}/{d}/**/*.modal", recursive=True))); write("real.modal", text * 40)
subprocess.run(["gcc", "-O2", "-w", "-std=gnu2x", "-pthread", "-DONE_BYTE", here + "/shuttle.c", "-o", "one"], check=True)
for name, c in (("sixteen", shuttle), ("one", "./one")):
    print(f"  {name:8}", min((subprocess.run([c, "--scan", "real.modal"], capture_output=True, text=True).stdout.strip() for _ in range(9)), key=lambda l: float(re.search(r"([0-9.]+) ms", l).group(1))))

print("functions made only when called, one worker: ms, everything, when all of the 54,000 are called and when none is")
subprocess.run([sys.executable, "-I", here + "/gen.py", "."], check=True); all_of_it = open("reached.modal").read()
write("none.modal", all_of_it.replace("    u64 t = 0\n", "    u64 t = 0\n    if seed > 1 {\n").replace('    print("all", t)', '    }\n    print("all", t)'))
def ms(*args): return min(sum(float(x) for x in re.findall(r"(?:all|the program) ([0-9.]+) ms", subprocess.run([shuttle, "--stats", *args], capture_output=True, text=True).stderr)) for _ in range(9))
for f in ("reached.modal", "none.modal"): print(f"  {f:14} all before {ms('--jobs=1', f):.1f}  when called {ms('--lazy', '--jobs=1', f):.1f}")

print("how much of examples/run fits in the place of the call: leaf functions, code of gcc -O1 without the ret")
funcs = calls = files = 0; fit = collections.Counter(); sizes = (5, 8, 16, 32, 64)
for f in sorted(glob.glob(root + "/examples/run/*.modal")):
    p = subprocess.run([modal3, "--emit-c", f], capture_output=True)
    if p.returncode or not p.stdout: continue
    open("a.c", "wb").write(re.sub(rb"(?m)^(\w[\w ]*[ *]f\d+\([^;{]*\));", rb"\1 __attribute__((noinline,noclone,noipa));", p.stdout))
    if subprocess.run(["gcc", "-w", "-O1", "-fcf-protection=none", "-c", "a.c", "-o", "a.o"], capture_output=True).returncode: continue
    files += 1; size = {q[3]: int(q[1], 16) for q in map(str.split, subprocess.run(["nm", "-S", "a.o"], capture_output=True, text=True).stdout.splitlines()) if len(q) == 4 and re.fullmatch(r"f\d+", q[3])}
    leaf, to, cur = {}, collections.Counter(), None
    for l in subprocess.run(["objdump", "-dr", "--no-show-raw-insn", "a.o"], capture_output=True, text=True).stdout.splitlines():
        if m := re.match(r"^[0-9a-f]+ <([^>]+)>:", l): cur = m[1]; leaf[cur] = 1
        elif m := re.search(r"\b(call|jmp)\s+[0-9a-f]+ <([^>+]+)>", l):
            if m[2] != cur: leaf[cur] = 0; to[m[2]] += m[1] == "call" and m[2] in size
        elif re.search(r"\bcall\b", l): leaf[cur] = 0
    funcs += len(size); calls += sum(to[n] for n in size)
    for n, s in size.items():
        for k in sizes:
            if s - 1 <= k and leaf.get(n): fit[k] += 1; fit["c", k] += to[n]
print(f"  {files} programs, {funcs} functions, {calls} calls")
for k in sizes: print(f"  {k:3} bytes: {100 * fit[k] / funcs:5.1f}% of the functions, {100 * fit['c', k] / calls:5.1f}% of the calls")
