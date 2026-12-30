# rivals.py MODAL2 MODAL3 SHUTTLE PART [ROUNDS] [ONLY]: the prototype beside compilers and engines that people use.
# PART: speed (the program already compiled), total (from the text to the answer, by how much work there is), big (54,000 functions), memory, edit, first (the first calls), guess (what only a running program knows).
# ONLY, for `big`, `speed` and `edit`: names, or parts of names, with commas between. What is not installed is left out. Every number is the least of ROUNDS, in turns. An answer that differs from the one of gcc is a refusal to report.
import os, re, resource, shutil, statistics, subprocess, sys, tempfile, time
modal2, modal3, shuttle, part = [os.path.abspath(x) for x in sys.argv[1:4]] + [sys.argv[4]]; rounds = int(sys.argv[5]) if len(sys.argv) > 5 else 5
here = os.path.dirname(os.path.abspath(__file__)); tmp = tempfile.mkdtemp(prefix="rivals"); os.chdir(tmp)
env = dict(os.environ, MODAL_JOBS="1", GOCACHE=os.environ.get("GOCACHE", tmp + "/go"), ZIG_LOCAL_CACHE_DIR=tmp + "/zl", ZIG_GLOBAL_CACHE_DIR=os.environ.get("ZIG_GLOBAL_CACHE_DIR", tmp + "/zg"), GOFLAGS="-mod=mod")
have = lambda x: shutil.which(x) is not None
only = sys.argv[6].split(",") if len(sys.argv) > 6 else []; on = lambda n: not only or any(o in n for o in only)
open(tmp + "/mem.c", "w").write("""#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int c, char **v) { pid_t p = vfork(); if (!p) { execvp(v[2], v + 2); _exit(127); } int s; struct rusage u; wait4(p, &s, 0, &u); FILE *f = fopen(v[1], "w"); fprintf(f, "%ld", u.ru_maxrss); return s ? 1 : 0; }""")
subprocess.run(["gcc", "-Os", tmp + "/mem.c", "-o", tmp + "/mem"], check=True)
def most(cmd): # the most memory it had, in MB; the launcher is small, and python is not
    subprocess.run([tmp + "/mem", tmp + "/mem.txt", *cmd], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); return int(open(tmp + "/mem.txt").read()) / 1024
def go(cmd, wait=600): # status, output, ms of processor, ms on the wall
    r, w = os.pipe(); t = time.perf_counter(); pid = os.fork()
    if not pid:
        try:
            os.dup2(w, 1); n = os.open(tmp + "/err", os.O_CREAT | os.O_WRONLY | os.O_TRUNC); os.dup2(n, 2); resource.setrlimit(resource.RLIMIT_CPU, (wait, wait)); os.execvpe(cmd[0], cmd, env)
        finally: os._exit(127)
    os.close(w); out = b""
    while b := os.read(r, 65536): out += b
    _, st, u = os.wait4(pid, 0); os.close(r); wall = (time.perf_counter() - t) * 1e3
    return os.waitstatus_to_exitcode(st), (out or open(tmp + "/err", "rb").read()).decode(errors="replace").strip(), (u.ru_utime + u.ru_stime) * 1e3, wall
def must(cmd):
    s = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if s.returncode: print("  cannot:", " ".join(cmd)[:160], "->", s.stderr[-200:].replace("\n", " ")); return False
    return True
def table(title, best, rows, cols, f="{:.1f}"):
    print(f"\n{title}\n\n|  | " + " | ".join(map(str, cols)) + " |\n|" + "---|" * (len(cols) + 1))
    for r in rows: print(f"| {r} | " + " | ".join(f.format(best[r, c]) if (r, c) in best else "" for c in cols) + " |")
def read(p): return open(f"{here}/{p}").read()
def put(p, t): open(f"{tmp}/{p}", "w").write(t); return f"{tmp}/{p}"
def wasm(p, text, flags=("-O2",)):
    t = text.replace("#include <stdio.h>\n", ""); i = t.index("int main(void)")
    m = re.sub(r'printf\("%(?:llu|u)\\n", (.*)\);', r"return \1;", t[i:].replace("int main(void)", '__attribute__((export_name("run"))) uint64_t run(void)')).replace("(unsigned long long)", "")
    return must(["clang", *flags, "--target=wasm32", "-nostdlib", "-Wl,--no-entry", "-Wl,-z,stack-size=1048576", put(p + ".w.c", t[:i] + m), "-o", f"{tmp}/{p}.wasm"])
def plain(p): # from the text that wasm() left
    ll, bc, o = (f"{tmp}/{p}.{e}" for e in ("p.ll", "p.bc", "p.o"))
    return must(["clang", "-O1", "-w", "-Xclang", "-disable-llvm-passes", "--target=wasm32", "-emit-llvm", "-S", f"{tmp}/{p}.w.c", "-o", ll]) and must(["opt", "-passes=mem2reg", ll, "-o", bc]) and must(["llc", "-O1", "-filetype=obj", bc, "-o", o]) and must(["wasm-ld", "--no-entry", "-z", "stack-size=1048576", o, "-o", f"{tmp}/{p}.p.wasm"])
progs = ["fib", "nest", "calls", "tiny", "coll", "array", "tail", "lift"]
modal = lambda p: open(f"{here}/../programs/{p}.modal").read()

if part == "speed":
    best, cpu = {}, {}
    def build(p):
        c = {}; m = put(p + ".modal", modal(p)); f = put(p + ".c", read(p + ".c"))
        c["v3"] = [modal3, "--run", m]; k = f"{tmp}/{p}.kept"; must([shuttle, "--keep", k, m]); c["vaivém"] = [shuttle, "--kept", k]
        for o in ("O0", "O1", "O2", "O3"):
            if must(["gcc", "-w", "-" + o, f, "-o", f"{p}-g{o}"]): c["gcc -" + o] = [f"{tmp}/{p}-g{o}"]
        if have("clang") and must(["clang", "-w", "-O2", f, "-o", f"{p}-c"]): c["clang -O2"] = [f"{tmp}/{p}-c"]
        if have("go") and on("Go") and must(["go", "build", "-o", f"{p}-go", put(p + ".go", read(p + ".go"))]): c["Go"] = [f"{tmp}/{p}-go"]
        if have("rustc") and on("Rust -O") and must(["rustc", "-O", "-A", "warnings", put(p + ".rs", read(p + ".rs")), "-o", f"{p}-rs"]): c["Rust -O"] = [f"{tmp}/{p}-rs"]
        if have("zig") and on("Zig"):
            z = put(p + ".zig", read(p + ".zig"))
            if must(["zig", "build-exe", "-OReleaseFast", z, f"-femit-bin={p}-zig"]): c["Zig fast"] = [f"{tmp}/{p}-zig"]
            if must(["zig", "build-exe", "-ODebug", z, f"-femit-bin={p}-zigd"]): c["Zig debug"] = [f"{tmp}/{p}-zigd"]
        if have("luajit"): c["LuaJIT"] = ["luajit", f"{here}/{p}.lua"]
        if have("node") and p in ("fib", "coll", "array", "tail", "lift", "hello"): c["V8, JS"] = ["node", f"{here}/{p}.js"]
        if have("bun") and p in ("fib", "coll", "array", "tail", "lift", "hello"): c["JSC, JS"] = ["bun", f"{here}/{p}.js"]
        if p not in ("hello", "tail") and wasm(p, read(p + ".c")):
            w = f"{tmp}/{p}.wasm"; js = f"{here}/wasm.js"
            if have("node"): c["V8, wasm"] = ["node", js, w]; c["V8, best tier"] = ["node", "--no-liftoff", js, w]; c["V8, first tier"] = ["node", "--liftoff-only", js, w]
            if have("bun"): c["JSC, wasm"] = ["bun", js, w]
            if plain(p):
                if have("node"): c["V8, plain wasm"] = ["node", js, f"{tmp}/{p}.p.wasm"]; c["V8, plain wasm, best tier"] = ["node", "--no-liftoff", js, f"{tmp}/{p}.p.wasm"]
                if have("bun"): c["JSC, plain wasm"] = ["bun", js, f"{tmp}/{p}.p.wasm"]
        return p, c
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(3) as x: cmds = dict(x.map(build, progs + ["hello"]))
    want = {p: go(cmds[p]["gcc -O2"])[1] for p in cmds}; cmds = {p: {n: c for n, c in cmds[p].items() if on(n) or p == "hello"} for p in cmds}
    for _ in range(rounds):
        for p in cmds:
            for n, c in list(cmds[p].items()):
                s = go(c)
                if s[0] or s[1] != want[p]: print(f"  {p}, {n}: not measured, status {s[0]}, says {s[1][:60]!r} and gcc {want[p][:60]!r}"); del cmds[p][n]; continue
                best[n, p] = min(best.get((n, p), 1e9), s[3]); cpu[n, p] = min(cpu.get((n, p), 1e9), s[2])
    names = ["vaivém", "v3", "gcc -O0", "gcc -O1", "gcc -O2", "gcc -O3", "clang -O2", "Rust -O", "Zig fast", "Zig debug", "Go", "LuaJIT", "V8, JS", "JSC, JS", "V8, wasm", "V8, first tier", "V8, best tier", "JSC, wasm", "V8, plain wasm", "V8, plain wasm, best tier", "JSC, plain wasm"]; names = [n for n in names if on(n)]
    table("the program, whole process, ms on the wall", best, names, ["hello"] + progs)
    table("the same, ms of processor", cpu, names, ["hello"] + progs)
    base = lambda n, p: best[n, p] - best[n, "hello"] if (n, "hello") in best else best[n, p] - best[("V8, JS" if n[0] == "V" else "JSC, JS"), "hello"]
    rel = {}
    for n in names:
        ps = [p for p in progs if (n, p) in best]
        if ps:
            for p in ps: rel[n, p] = max(base(n, p), .1) / max(base("vaivém", p), .1)
            both = [p for p in ps if p not in ("tail", "lift")]; rel[n, "geometric mean"] = statistics.geometric_mean([rel[n, p] for p in both]); rel[n, "how many"] = len(both)
    table("less the time of `hello`: how many times the time of the shuttle (mean without `tail` and `lift`, which some solve with a formula)", rel, names, progs + ["geometric mean", "how many"], "{:.2f}")

if part == "total":
    def ways(p, n): # each: the commands from the text to the answer
        seed = {"nest": "30000000", "coll": "300000"}[p]; t = lambda e: read(f"{p}.{e}").replace(seed, str(n)); w = {}
        m = put(f"{p}{n}.modal", modal(p).replace(seed, str(n))); w["vaivém"] = [[shuttle, m]]; w["v3"] = [[modal3, "--run", m]]
        c = put(f"{p}{n}.c", t("c")); exe = f"{tmp}/{p}{n}"
        for o in ("O0", "O1", "O2"): w["gcc -" + o] = [["gcc", "-w", "-" + o, c, "-o", exe + o], [exe + o]]
        w["clang -O2"] = [["clang", "-w", "-O2", c, "-o", exe + "c"], [exe + "c"]]
        if have("go"): w["Go"] = [["go", "build", "-o", exe + "go", put(f"{p}{n}.go", t("go"))], [exe + "go"]]
        if have("rustc"): w["Rust -O"] = [["rustc", "-O", "-A", "warnings", put(f"{p}{n}.rs", t("rs")), "-o", exe + "rs"], [exe + "rs"]]
        if have("zig"): w["Zig debug"] = [["zig", "build-exe", "-ODebug", put(f"{p}{n}.zig", t("zig")), f"-femit-bin={exe}zd"], [exe + "zd"]]
        if have("luajit"): w["LuaJIT"] = [["luajit", put(f"{p}{n}.lua", t("lua"))]]
        if p == "coll":
            js = put(f"{p}{n}.js", t("js"))
            if have("node"): w["V8, JS"] = [["node", js]]
            if have("bun"): w["JSC, JS"] = [["bun", js]]
        return w
    for p, sizes in (("nest", [1, 10**5, 10**6, 10**7, 10**8, 10**9]), ("coll", [1, 10**3, 10**4, 10**5, 10**6, 5 * 10**6])):
        best = {}; names = []
        for turn in range(rounds):
            for n in sizes:
                if n >= 10**9 and turn > 1: continue
                want = None
                for name, steps in ways(p, n).items():
                    if name not in names: names.append(name)
                    if turn and "go build" in " ".join(steps[0]): open(steps[0][-1], "a").write(f"// {turn}\n") # its cache would answer
                    if turn and steps[0][0] == "zig": open(steps[0][3], "a").write(f"// {turn}\n")
                    all_ = 0
                    for s in steps: r = go(s); all_ += r[3]
                    if r[0]: print("  failed", name, r[1][:200]); continue
                    want = want or r[1]
                    if r[1] != want: print(f"  {p} {n} {name}: another answer {r[1][:40]}"); continue
                    best[name, n] = min(best.get((name, n), 1e12), all_)
        table(f"`{p}`: from the text to the answer, ms on the wall, by how many turns", best, names, sizes)

if part in ("big", "edit"):
    N = 54000; body = lambda i: f"f{i - 1}(b, a + {i % 7}) + 1" if i % 100 else "(a + b) * 3 - a"; tops = range(99, N, 100)
    subprocess.run([sys.executable, "-I", here + "/../gen.py", tmp], check=True); m = tmp + "/reached.modal"
    cfun = lambda i, st="static ": f"{st}u64 f{i}(u64 a, u64 b) {{ return {body(i)}; }}\n"
    ctext = "typedef unsigned long long u64; int printf(const char *, ...); u64 seed = 1;\n" + "".join(cfun(i) for i in range(N)) + "int main(void) { u64 t = 0;\n" + "".join(f"t = t + f{i}(seed, 2);\n" for i in tops) + 'printf("all %llu\\n", t); return 0; }\n'
    lua = "local seed = 1\nlocal t = 0\n" + "".join(f"t = t + (function()\n" + "".join(f"local function f{i}(a, b) return {body(i)} end\n" for i in range(k, k + 100)) + f"return f{k + 99}(seed, 2) end)()\n" for k in range(0, N, 100)) + 'print("all " .. string.format("%d", t))\n'
    js = "let seed = 1;\n" + "".join(f"function f{i}(a, b) {{ return {body(i)}; }}\n" for i in range(N)) + "let t = 0;\n" + "".join(f"t = t + f{i}(seed, 2);\n" for i in tops) + 'console.log("all " + t);\n'
    gotext = "package main\nvar seed uint64 = 1\n" + "".join(f"func f{i}(a, b uint64) uint64 {{ return {body(i)} }}\n" for i in range(N)) + "func main() { t := uint64(0)\n" + "".join(f"t = t + f{i}(seed, 2)\n" for i in tops) + 'println("all", t) }\n'
    zig = "var seed: u64 = 1;\n" + "".join(re.sub(r"\bf(\d+)\(", r"g\1(", x) for x in (f"fn f{i}(a: u64, b: u64) u64 {{ return {body(i).replace('+', '+%').replace('*', '*%').replace('- a', '-% a')}; }}\n" for i in range(N))) + "pub fn main() void { var t: u64 = 0;\n" + "".join(f"t = t +% g{i}(seed, 2);\n" for i in tops) + '@import("std").debug.print("all {d}\\n", .{t}); }\n'
if part == "big":
    c, g, l, j, z = put("r.c", ctext), put("r.go", gotext), put("r.lua", lua), put("r.js", js), put("r.zig", zig); e = tmp + "/r"
    w = {"vaivém": [[shuttle, m]], "vaivém, 4 workers": [[shuttle, "--jobs=4", m]], "v3": [[modal3, "--run", m]]}
    for cc in ("gcc", "clang"):
        for o in ("O0", "O1", "O2"): w[f"{cc} -{o}"] = [[cc, "-w", "-" + o, "-c", c, "-o", f"{e}.o"], ["gcc", f"{e}.o", "-o", e], [e]]
    w["Go"] = [["go", "build", "-o", e + "g", g], [e + "g"]]; w["Zig debug"] = [["zig", "build-exe", "-ODebug", z, f"-femit-bin={e}z"], [e + "z"]]; w["LuaJIT"] = [["luajit", l]]; w["V8, JS"] = [["node", j]]; w["JSC, JS"] = [["bun", j]]
    if wasm("big", ctext.replace('printf("all %llu\\n", t); return 0;', "return t;").replace("typedef unsigned long long u64; int printf(const char *, ...);", "#include <stdint.h>\ntypedef uint64_t u64;").replace("static u64", "__attribute__((noinline)) static u64"), ("-O1", "-Wno-everything")):
        w["V8, wasm"] = [["node", here + "/wasm.js", tmp + "/big.wasm"]]; w["V8, wasm, all in the best tier"] = [["node", "--no-liftoff", "--no-wasm-lazy-compilation", here + "/wasm.js", tmp + "/big.wasm"]]; w["V8, wasm, all in the first tier"] = [["node", "--liftoff-only", "--no-wasm-lazy-compilation", here + "/wasm.js", tmp + "/big.wasm"]]; w["JSC, wasm"] = [["bun", here + "/wasm.js", tmp + "/big.wasm"]]
    best = {}; want = None; w = {n: s for n, s in w.items() if on(n)}
    for turn in range(rounds):
        for n, steps in w.items():
            if turn and n == "Go": open(g, "a").write(f"// {turn}\n")
            if turn and n == "Zig debug": open(z, "a").write(f"// {turn}\n")
            rs = [go(s) for s in steps]; bad = [r for r in rs if r[0]]
            if bad: print("  failed", n, bad[0][1][:200]) if not turn else None; continue
            last = rs[-1][1].split()[-1]; want = want or last
            if last != want: print(f"  {n}: another answer {last}") if not turn else None; continue
            for k, v in (("wall, ms", sum(r[3] for r in rs)), ("processor, ms", sum(r[2] for r in rs)), ("us a function", sum(r[2] for r in rs) * 1e3 / N)): best[n, k] = min(best.get((n, k), 1e12), v)
    for n in w:
        if n in ("Go", "Zig debug"): open(g if n == "Go" else z, "a").write("// again\n")
        if (n, "wall, ms") in best: best[n, "most memory, MB"] = max(most(s) for s in w[n])
    table("54,000 functions, from the text to the answer", best, list(w), ["wall, ms", "processor, ms", "us a function", "most memory, MB"])
if part == "each": # what one function costs, in a file of 1,000, less the file without them; and the same with functions of 32 names
    best = {}; w = {}; n1, n2 = 1000, 1000; line = lambda k: (f"x{k - 1}" if k else "a")
    def make(lang, many, names):
        o = {"c": "typedef unsigned long long u64; u64 seed = 1;\n", "go": "package main\nvar seed uint64 = 1\n", "zig": "var seed: u64 = 1;\n", "modal": 'print := import("std").io.print\nu64 seed = 1\n'}[lang]
        for i in range(many):
            last = f"x{names - 1}" if names else "a"; end = (f"g{i - 1}(b, {last} + {i % 7}) + 1" if i % 100 else last if names else "(a + b) * 3 - a"); fix = (lambda s: s.replace("+", "+%").replace("*", "*%").replace("- a", "-% a")) if lang == "zig" else (lambda s: s)
            o += {"c": f"static __attribute__((noinline)) u64 g{i}(u64 a, u64 b) {{\n", "go": f"//go:noinline\nfunc g{i}(a, b uint64) uint64 {{\n", "zig": f"noinline fn g{i}(a: u64, b: u64) u64 {{\n", "modal": f"g{i}(a: u64, b: u64): u64 {{\n"}[lang]
            for k in range(names): e = fix(f"({line(k)} + b) * 3 - a"); o += {"c": f"    u64 x{k} = {e};\n", "go": f"    x{k} := {e}\n", "zig": f"    const x{k} = {e};\n", "modal": f"    x{k} := {e}\n"}[lang]
            o += f"    return {fix(end)}" + ("" if lang in ("go", "modal") else ";") + "\n}\n"
        top = range(99, many, 100)
        return o + {"c": "int main(void) { u64 t = 0;\n", "go": "func main() { t := uint64(0)\n", "zig": "pub fn main() void { var t: u64 = 0; _ = &t;\n", "modal": "main(): u8 {\n    u64 t = 0\n"}[lang] + "".join(f"    t = t {'+%' if lang == 'zig' else '+'} g{i}(seed, 2)" + ("" if lang in ("go", "modal") else ";") + "\n" for i in top) + {"c": "return (int)(t & 1); }\n", "go": "println(t) }\n", "zig": "@import(\"std\").debug.print(\"{d}\\n\", .{t}); }\n", "modal": "    print(t)\n    return 0\n}\n"}[lang]
    kinds = (("empty", 0, 0), ("1 line", n1, 0), ("34 lines", n2, 32))
    f = {(l, k): put(f"e{j}.{l}", make(l, m, q)) for l in ("c", "go", "zig", "modal") for j, (k, m, q) in enumerate(kinds)}
    cmd = {"vaivém": lambda k: [shuttle, f["modal", k]], "v3": lambda k: [modal3, "--run", f["modal", k]]}
    for cc in ("gcc", "clang"):
        for o in ("O0", "O1", "O2"): cmd[f"{cc} -{o}"] = lambda k, cc=cc, o=o: [cc, "-w", "-" + o, "-c", f["c", k], "-o", "e.o"]
    if have("go"): cmd["Go"] = lambda k: ["go", "build", "-o", "ego", f["go", k]]
    if have("zig"): cmd["Zig debug"] = lambda k: ["zig", "build-exe", "-ODebug", f["zig", k], "-femit-bin=ez"]
    for turn in range(rounds):
        for n, c in cmd.items():
            for k, _, _ in kinds:
                if n in ("Go", "Zig debug"): open(f["go" if n == "Go" else "zig", k], "a").write(f"// {turn}\n")
                s = go(c(k)); print("  failed", n, k, s[1][:200]) if s[0] and not turn else None; best[n, k] = min(best.get((n, k), 1e12), s[2])
    out = {}
    for n in cmd: out[n, "1 line, us"] = (best[n, "1 line"] - best[n, "empty"]) * 1e3 / n1; out[n, "34 lines, us"] = (best[n, "34 lines"] - best[n, "empty"]) * 1e3 / n2
    table("a function in a file of 1,000 of them, us of processor, less the time of the file without them", out, list(cmd), ["1 line, us", "34 lines, us"], "{:.1f}")
if part == "edit": # one function of 54,000 changes
    best = {}; note = lambda n, v: best.__setitem__((n, "ms"), min(best.get((n, "ms"), 1e12), v)); after = open(m).read().replace("return f27000(b, a + 2) + 1", "return f27000(b, a + 5) + 1"); m2 = put("after.modal", after)
    os.mkdir("many"); K = 540 # the project as people keep it: 540 files of 100 functions
    for k in range(K): put(f"many/p{k}.c", "typedef unsigned long long u64;\n" + "".join(cfun(i, "" if i % 100 == 99 else "static ") for i in range(k * 100, k * 100 + 100)))
    put("many/main.c", "typedef unsigned long long u64; int printf(const char *, ...); u64 seed = 1;\n" + "".join(f"u64 f{i}(u64, u64);\n" for i in tops) + "int main(void) { u64 t = 0;\n" + "".join(f"t = t + f{i}(seed, 2);\n" for i in tops) + 'printf("all %llu\\n", t); return 0; }\n')
    files = [f"many/p{k}" for k in range(K)] + ["many/main"]
    if any(on(f"gcc -{o}, one file of 540") for o in ("O0", "O2")):
        for o in ("O0", "O2"):
            for f in files: must(["gcc", "-w", "-" + o, "-c", f + ".c", "-o", f"{f}.{o}"])
    c, g, l, j = put("r.c", ctext), put("r.go", gotext), put("r.lua", lua), put("r.js", js); wall = lambda *steps: sum(go(x)[3] for x in steps)
    if on("Go"): go(["go", "build", "-o", "rg", g])
    for turn in range(rounds):
        open(g, "a").write(f"// {turn}\n"); open("many/p270.c", "a").write(f"// {turn}\n")
        if on("vaivém, edit"): # the prototype compiles the old text first and only then starts its clock; no process waits for the edit
            go([shuttle, "--stats", "--edit", m2, m]); e = open(tmp + "/err").read(); x = float(re.search(r"all ([0-9.]+)", e[e.index("edit:"):]).group(1)); y = float(re.search(r"the program ([0-9.]+)", e).group(1)); note("vaivém, edit: until it can run", x); note("vaivém, edit: until the program ends", x + y)
        for n, f in (("vaivém, from nothing", lambda: wall([shuttle, m2])), ("v3, from nothing", lambda: wall([modal3, "--run", m2])),
                     *((f"gcc -{o}, one file of 540 and the linker ({ld})", lambda o=o, ld=ld: wall(["gcc", "-w", "-" + o, "-c", "many/p270.c", "-o", f"many/p270.{o}"], ["gcc", "-fuse-ld=" + ld, *[f"{f}.{o}" for f in files], "-w", "-o", "rm"], ["./rm"])) for o in ("O0", "O2") for ld in ("bfd", "lld")),
                     ("gcc -O0, one file only", lambda: wall(["gcc", "-w", "-O0", c, "-o", "r1"], ["./r1"])), ("Go, one package", lambda: wall(["go", "build", "-o", "rg", g], ["./rg"])), ("LuaJIT, run again", lambda: wall(["luajit", l])), ("V8, JS, run again", lambda: wall(["node", j])), ("JSC, JS, run again", lambda: wall(["bun", j]))):
            if on(n): note(n, f())
    names = [n for n, _ in best]; table("one function of 54,000 changes: until the new program answers", best, names, ["ms"])

if part == "memory":
    best = {}; w = {}
    for p in ("hello", "nest", "coll"):
        k = f"{tmp}/{p}.kept"; mm = put(p + ".modal", modal(p)); must([shuttle, "--keep", k, mm]); must(["gcc", "-O2", f"{here}/{p}.c", "-o", p + "-g"]); must(["go", "build", "-o", p + "-go", put(p + ".go", read(p + ".go"))]); must(["rustc", "-O", "-A", "warnings", f"{here}/{p}.rs", "-o", p + "-rs"]); must(["zig", "build-exe", "-OReleaseFast", f"{here}/{p}.zig", f"-femit-bin={p}-zig"])
        w[p] = {"vaivém, from the text": [shuttle, mm], "vaivém, kept": [shuttle, "--kept", k], "v3": [modal3, "--run", mm], "gcc -O2": [f"./{p}-g"], "Rust -O": [f"./{p}-rs"], "Zig fast": [f"./{p}-zig"], "Go": [f"./{p}-go"], "LuaJIT": ["luajit", f"{here}/{p}.lua"], "V8, JS": ["node", f"{here}/{p}.js"], "JSC, JS": ["bun", f"{here}/{p}.js"]}
        for n, c in w[p].items():
            if p == "nest" and "JS" in n: continue
            for _ in range(rounds): best[n, p] = min(best.get((n, p), 1e12), most(c))
        for n, f in (("vaivém, kept", k), ("gcc -O2", p + "-g"), ("Rust -O", p + "-rs"), ("Zig fast", p + "-zig"), ("Go", p + "-go")): best[n, p + ", file KB"] = os.path.getsize(f) / 1024
    table("most memory of the process, MB; and the file, KB", best, list(w["hello"]), ["hello", "nest", "coll", "hello, file KB", "nest, file KB"])

if part == "first": # the same small piece of work, call after call, inside one process
    if have("clang"):
        t = read("nest.c").replace("#include <stdio.h>\n", ""); t = t[:t.index("int main(void)")].replace("static u64 row", '__attribute__((export_name("row"))) u64 row'); f = put("first.c", t); must(["clang", "-O2", "--target=wasm32", "-nostdlib", "-Wl,--no-entry", f, "-o", tmp + "/first.wasm"])
    out = []
    for n, c in (("V8, wasm", ["node", here + "/first.js", tmp + "/first.wasm"]), ("JSC, wasm", ["bun", here + "/first.js", tmp + "/first.wasm"]), ("LuaJIT", ["luajit", here + "/first.lua"]), ("V8, JS", ["node", here + "/first.js"]), ("JSC, JS", ["bun", here + "/first.js"])):
        runs = []
        for _ in range(rounds): s = go(c); runs.append([float(x) for x in s[1].split()]) if not s[0] else print("  failed", n, s[1][:200])
        if not runs: continue
        k = min(map(len, runs)); med = [statistics.median(r[i] for r in runs) for i in range(k)]; steady = statistics.median(med[-200:]); settled = next(i for i in range(k) if all(x < steady * 1.1 for x in med[i:i + 20]))
        out.append((n, med[0], steady, med[0] / steady, settled, sum(med[:settled]) / 1e3, max(med[settled:])))
    print("\n1000 turns of `row`, call after call, microseconds\n\n|  | first call | when settled | first / settled | settles at call | after, ms | worst later |\n|---|---|---|---|---|---|---|")
    for r in out: print("| {} | {:.1f} | {:.2f} | {:.0f} | {} | {:.2f} | {:.1f} |".format(*r))
if part == "guess": # a call through a table whose answer is always the same, but only the running program knows which
    g = here + "/guess"; must(["gcc", "-O2", g + ".c", "-o", "g2"]); must(["clang", "-O2", g + ".c", "-o", "gc"]); 
    put("p.c", read("guess.c")); must(["gcc", "-O2", "-fprofile-generate", "-c", "p.c", "-o", "p.o"]); must(["gcc", "-fprofile-generate", "p.o", "-o", "gp"]); go(["./gp", "1000000"]); must(["gcc", "-O2", "-fprofile-use", "-c", "p.c", "-o", "p.o"]); must(["gcc", "p.o", "-o", "gu"]) # the same object file name in both, or the profile is not found
    best = {}; w = {"gcc -O2": ["./g2"], "clang -O2": ["./gc"], "gcc -O2, told by a run before": ["./gu"], "LuaJIT": ["luajit", g + ".lua"], "V8, JS": ["node", g + ".js"], "JSC, JS": ["bun", g + ".js"]}; want = go(["./g2"])[1]
    for _ in range(rounds):
        for n, c in w.items():
            s = go(c); print("  another answer", n, s[1][:60]) if s[1] != want else best.__setitem__((n, "ms"), min(best.get((n, "ms"), 1e12), s[3]))
    table("300 million calls through a table that always gives the same function, ms on the wall", best, list(w), ["ms"])
shutil.rmtree(tmp, ignore_errors=True)
