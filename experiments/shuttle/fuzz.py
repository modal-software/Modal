# fuzz.py MODAL3 SHUTTLE N [SEED]: N random programs of the part of Modal the prototype knows, run by both.
# Output and status must be the same in every mode: inlining, lazily, patched, kept in a file and delivered as an executable (the same bytes with one worker and with three), after an edit and (CC=1) as C.
import os, random, re, resource, subprocess, sys, tempfile, threading
from concurrent.futures import ThreadPoolExecutor
CC = "CC" in os.environ; ALIAS = "ALIAS" in os.environ # 1 keeps `c: u64 = x` as it is
T = ["u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64"]
BITS = dict(u8=8, u16=16, u32=32, u64=64, i8=8, i16=16, i32=32, i64=64)

class Gen:
    def __init__(s, seed):
        s.r = random.Random(seed); s.out = []; s.fns = []; s.n = 0; s.tys = [] # tys: the types this function is given
    def name(s, p): s.n += 1; return f"{p}{s.n}"
    def lit(s, t):
        if t in 'AB': return str(s.r.choice([0, 1, 2, 3, 5, 7, 8, 9, 10, 16, 100]))
        top = (1 << (BITS[t] - (t[0] == "i"))) - 1
        return str(s.r.choice([0, 1, 2, 3, 5, 7, 8, 9, 10, 16, 100, 127, top, top - 1, top // 2, s.r.randint(0, top)]) if s.r.random() < .8 else s.r.randint(0, min(top, 50)))
    def expr(s, t, env, d):
        same = [n for n, (ty, _) in env.items() if ty == t]
        k = s.r.random()
        if d <= 0 or k < .25: return s.r.choice(same) if same and s.r.random() < .8 else s.lit(t)
        if k < .75 and same: a, b = s.r.choice(same), s.expr(t, env, d - 1); a, b = (a, b) if s.r.random() < .5 else (b, a); return f"({a} {s.r.choice('+-*+-')} {b})"
        if k < .83 and same: return f"({s.r.choice(same)} / {s.r.choice(['2', '3', '4', '7', '8', '16', '10'])})"
        if k < .86 and same: return f"(({s.r.choice(same)} {s.r.choice('+-*')} {s.expr(t, env, d - 1)}) / {s.r.choice(['2', '4', '8', '16', '3'])})" # a sum cut to its type before it is divided
        if k < .87 and same: return f"({s.expr(t, env, d - 1)} / ({s.r.choice(same)} * 2 + 1))"
        if t == "u64" and s.tys and k < .89: return s.r.choice(s.tys) + ".size"
        f = [f for f in s.fns if f[2] == t or f[2] in f[3]]
        if f and k < .95 and s.calls < 12: s.calls += 1; return s.call(s.r.choice(f), t, lambda p: s.expr(p, env, d - 2))
        a = [a for a in s.arrs if a[1] == t]
        if a: a = s.r.choice(a); return f"{a[0]}[{s.index(env, a[2])}]"
        return s.expr(t, env, d - 1)
    def call(s, f, t, arg): # what a type of the function called is here
        is_ = {a: t if a == f[2] else s.r.choice(T + s.tys) for a in f[3]}
        return f"{f[0]}({', '.join([is_[a] for a in f[3]] + [arg(is_.get(p, p)) for p in f[1]])})"
    def index(s, env, n):
        u = [x for x, (ty, _) in env.items() if ty == "u64"]
        if not u or s.r.random() < .3: return str(s.r.randrange(n))
        x = s.r.choice(u); return f"{x} - {x} / {n} * {n}"
    def cond(s, env, d=1):
        t = s.r.choice([v[0] for v in env.values()] + ["u64"])
        names = [n for n, (ty, _) in env.items() if ty == t]
        if not names: return "zero < 1"
        c = f"{s.r.choice(names)} {s.r.choice(['<', '>', '<=', '>=', '==', '!='])} {s.expr(t, env, d)} + 0"  # the grammar of v2 and v3 takes `(...) {` for a function
        k = s.r.random()
        if k < .15: return f"{c} and {s.cond(env, 0)}"
        if k < .3: return f"{c} or {s.cond(env, 0)}"
        return c
    def plain(s, x, env): return f"({x} * 1)" if x in env and not ALIAS else x # v3 at 53c9f4f makes `a: T = b` the same thing as b, also when b changes later
    def block(s, env, ind, d, ret):
        env = dict(env); pad = "    " * ind
        for _ in range(s.r.randint(1, 5 if d else 2)):
            k = s.r.random(); mut = [n for n, (_, m) in env.items() if m]
            if s.bools and s.r.random() < .15:
                n = s.name("b"); s.out.append(f"{pad}{s.r.choice([n + ': bool', 'bool ' + n])} = {s.truth(env)}"); s.out.append(f"{pad}if {n} {{"); s.block(env, ind + 1, 0, ret); s.out.append(f"{pad}}}")
                if s.r.random() < .3 and s.prints < 6: s.out.append(f'{pad}print("{n}", {n})'); s.prints += 1
            if d and s.loops < 3 and s.r.random() < .05:
                s.loops += 1; i = s.name("i"); lo = -s.r.randint(1, 5); s.out.append(f"{pad}for {i}: {lo}..{s.r.randint(lo - 1, 4)} {{"); s.block({**env, i: ("i64", 0)}, ind + 1, d - 1, ret); s.out.append(f"{pad}}}"); s.loops -= 1
            if k < .2: n, t = s.name("m"), s.r.choice(T + s.tys * 4); s.out.append(f"{pad}{t} {n} = {s.plain(s.expr(t, env, 2), env)}"); env[n] = (t, 1)
            elif k < .4:
                n, t = s.name("c"), s.r.choice(T + s.tys * 4); s.out.append(f"{pad}{n}: {t} = {s.plain(s.expr(t, env, 3), env)}"); env[n] = (t, 0)
            elif k < .65 and mut: n = s.r.choice(mut); s.out.append(f"{pad}{n} = {s.plain(s.expr(env[n][0], env, 3), env)}")
            elif k < .72 and s.arrs: a = s.r.choice(s.arrs); s.out.append(f"{pad}{a[0]}[{s.index(env, a[2])}] = {s.expr(a[1], env, 2)}")
            elif k < .85 and d:
                s.out.append(f"{pad}if {s.cond(env)} {{"); s.block(env, ind + 1, d - 1, ret)
                if s.r.random() < .5: s.out.append(f"{pad}}} else {{"); s.block(env, ind + 1, d - 1, ret)
                s.out.append(f"{pad}}}")
            elif k < .95 and d and s.loops < 3:
                s.loops += 1; i, t = s.name("i"), s.r.choice(["u64", "u8", "i32", "u32"])
                same = [n for n, (ty, _) in env.items() if ty == t] or ["zero"]; same = same if t != "u64" else same + ["zero"]
                lo = s.r.choice(same + ["1"]) if s.r.random() < .5 else "0"; hi = f"{s.r.choice(same)} / {8 if t == 'u8' else 4096 if t[1:] == '32' else 1 << 60}" if s.r.random() < .3 else str(s.r.randint(0, 9))
                if lo.isdigit() and hi.isdigit() or same == ["zero"]: t = "u64"; lo = "zero + " + lo; hi = str(s.r.randint(0, 9))
                e = dict(env); e[i] = (t, 0)
                s.out.append(f"{pad}for {i}: {lo}..{hi} {{"); s.block(e, ind + 1, d - 1, ret); s.out.append(f"{pad}}}"); s.loops -= 1
            elif k < .97 and ret and d < 2: s.out.append(f"{pad}return {s.expr(ret, env, 2)}"); return
            else: n = s.r.choice(list(env) or ["1"]); s.out.append(f'{pad}print("{n}", {n})') if env and s.prints < 6 else None; s.prints += 1
    def tree(s, t, env, d): # many values alive at once
        if d == 0: return s.r.choice([n for n, (ty, _) in env.items() if ty == t] or [s.lit(t)])
        return f"({s.tree(t, env, d - 1)} {s.r.choice('+-*')} {s.tree(t, env, d - 1)})"
    def truth(s, env): # a call that gives true or false, in a name of its own
        f, ps = s.r.choice(s.bools); s.calls += 1; return f"{f}({', '.join(s.expr(p, env, 1) for p in ps)})"
    def program(s):
        s.bools = []; s.arrs = []; s.out = ['print := import("std").io.print', 'type := import("std").type', "zero: u64 = 0"]
        for t in s.r.sample(T, 4): s.out.append(f"{t} g{t} = {s.lit(t)}")
        many = s.r.choice(T)
        s.out += [f"{many} g{i}x = {s.lit(many)}" for i in range(6)]
        glob = {l.split()[1]: (l.split()[0], 1) for l in s.out if l.split()[1][0] == "g"}
        for _ in range(s.r.randint(0, 3)): # short enough to be copied, and what it gives is made of more than one question
            s.tys = []; s.calls = 12; ps = [s.r.choice(T) for _ in range(s.r.randint(0, 3))]; f = s.name("q"); names = [s.name("p") for _ in ps]; env = {**(glob if s.r.random() < .4 or not ps else {}), **{n: (t, 0) for n, t in zip(names, ps)}}
            s.out += [f"{f}({', '.join(f'{n}: {t}' for n, t in zip(names, ps))}): bool {{", f"    return {s.cond(env, 0)} {s.r.choice(['and', 'or'])} {s.cond(env, 0)}", "}"]; s.bools.append((f, ps))
        for _ in range(s.r.randint(2, 6)):
            s.loops = s.calls = s.prints = 0; s.tys = s.r.choice([[], [], ["A"], ["A", "B"]]); ps = [s.r.choice(T + s.tys * 6) for _ in range(s.r.randint(0, 6))]; ps = s.tys + ps[len(s.tys):]; s.r.shuffle(ps); ret = s.r.choice(T + s.tys * 6); f = s.name("f")
            env = dict(glob); sig = [a + ": type" for a in s.tys]
            for t in ps: n, m = s.name("p"), s.r.random() < .4; sig.append(f"{t} {n}" if m else f"{n}: {t}"); env[n] = (t, m)
            s.out.append(f"{f}({', '.join(sig)}): {ret} {{"); s.arrs = []
            for _ in range(s.r.choice([0, 0, 1, 2])): a = (s.name("a"), s.r.choice(T), s.r.randint(2, 20)); s.arrs.append(a); s.out.append(f"    [{a[2]}]{a[1]} {a[0]}")
            s.block(env, 1, 2 + (s.r.random() < .3), ret); s.out.append(f"    return {s.expr(ret, env, 2)}"); s.out.append("}"); s.fns.append((f, ps, ret, s.tys))
        turns = []
        for _ in range(2): # who calls itself last: with --again, the body begins again
            s.loops = s.calls = s.prints = 0; s.tys = []; kinds = s.r.sample(T, 2) if s.r.random() < .5 else T; ps = [s.r.choice(kinds) for _ in range(s.r.randint(0, 5))]; ret = many if s.r.random() < .4 else s.r.choice(kinds); f = s.name("f"); n = s.name("p"); env = dict(glob); env[n] = ("u64", 0); sig = [f"{n}: u64"]
            for t in ps: q, m = s.name("p"), s.r.random() < .4; sig.append(f"{t} {q}" if m else f"{q}: {t}"); env[q] = (t, m)
            def me(): # often the same parameters in other places, all to be changed at once
                a = [s.r.choice([x for x, (ty, _) in env.items() if ty == t and x[0] == "p"]) if s.r.random() < .5 else s.expr(t, env, s.r.randint(0, 2)) for t in ps]; return f"return {f}({', '.join([n + ' - 1'] + a)})"
            s.arrs = []; s.out.append(f"{f}({', '.join(sig)}): {ret} {{"); s.out.append(f"    if {n} == 0 {{ return {s.tree(ret, env, s.r.randint(1, 4)) if s.r.random() < .6 and any(ty == ret for ty, _ in env.values()) else s.expr(ret, env, 1)} }}")
            if s.r.random() < .5: s.block(env, 1, 1, ret)
            if s.r.random() < .8: t, x, y = s.r.choice(T), s.name("x"), s.name("y"); s.out += [f"    {x}: {t} = {s.expr(t, env, 1)}", f"    {y}: {t} = {s.expr(t, env, 1)}", f"    if {x} {s.r.choice(['<', '==', '>='])} {y} {{ {me()} }}"]
            s.out.append("    " + me()); s.out.append("}"); turns.append((f, ps))
        s.arrs = []; s.tys = []; s.out.append("main(): u8 {"); s.loops = s.calls = s.prints = 0
        for f in s.fns:
            for _ in range(2): s.out.append(f'    print("{f[0]}", {s.call(f, s.r.choice(T), s.lit)})')
        for f, ps in turns: s.out.append(f'    print("{f}", {f}({", ".join([str(s.r.randint(0, 30))] + [s.lit(t) for t in ps])}))')
        for g in glob: s.out.append(f"    print({g})")
        a, b = s.r.choice([1, 5, 2**32 - 1, 2**63, 2**64 - 1]), s.r.choice([1, 3, 2**31, 2**32 - 1]); s.out += [f"    print({a} {o} {b})" for o in "+-*/" if -2**63 <= dict(zip("+-*/", (a + b, a - b, a * b, a // b)))[o] < 2**64]
        s.out += ["    return 0", "}"]
        return "\n".join(s.out) + "\n"

MORE = "MORE" in os.environ; EXTRA = ["--again", "--select"] if MORE else [] # MORE=1: the two options, and forty edits in an open program
MOST = 1 << 24 # a random program may print for as long as it runs: past this it is stopped, or its output would fill the memory of this script (it did, and took the machine down)
def roof(): resource.setrlimit(resource.RLIMIT_AS, (5 << 30, 5 << 30)) # what the prototype reserves is under 4 GB, and v3 reserves 28
def run(cmd, limit=10):
    with tempfile.TemporaryFile() as e, subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=e, preexec_fn=roof if cmd[0] == shuttle else None) as p:
        late = []; clock = threading.Timer(limit, lambda: (late.append(1), p.kill())); clock.start()
        out = p.stdout.read(MOST)
        if len(out) == MOST: late.append(1); p.kill()
        p.wait(); clock.cancel(); e.seek(0)
        return ("time", b"", b"") if late else (p.returncode, out, e.read(MOST))
def one(seed):
    g = Gen(seed); src = g.program(); path = os.path.join(tmp, f"{seed}.modal"); open(path, "w").write(src)
    want = run([modal3, "--run", path])
    if want[0] == "time" or (want[0] and not want[1]): return seed, "refused", want
    for flags in [*([], ["--no-inline"], ["--lazy"], ["--jobs=3"], ["--no-pin"], ["--no-lift"], ["--patch"], ["--patch", "--pad=11"], ["--patch", "--lazy", "--pad=3"]), *([["--no-inline", "--again"], ["--select", "--jobs=3"]] if MORE else [])]:
        flags = EXTRA + flags; got = run([shuttle, *flags, path])
        if got[0] == "time": got = run([shuttle, *flags, path], 90) # slow is not wrong
        if got != want: return seed, "DIFFERENT " + " ".join(flags), (want, got)
    if CC: # the same tape as C: a second opinion, slower, so only when asked (CC=1)
        text = subprocess.run([shuttle, *EXTRA, "--c", path], capture_output=True).stdout; open(path + ".c", "wb").write(text)
        if subprocess.run(["gcc", "-w", "-O1", "-o", path + ".bin", path + ".c"], capture_output=True).returncode: return seed, "DIFFERENT the C does not compile", None
        got = run([path + ".bin"])
        if got != want: return seed, "DIFFERENT as C", (want, got)
    run([shuttle, *EXTRA, "--keep", path + ".kept", path]); got = run([shuttle, "--kept", path + ".kept"])
    if got != want: return seed, "DIFFERENT kept", (want, got)
    run([shuttle, *EXTRA, "--jobs=3", "--keep", path + ".kept3", path])
    if open(path + ".kept", "rb").read() != open(path + ".kept3", "rb").read(): return seed, "DIFFERENT bytes with three workers", None
    run([shuttle, *EXTRA, "--out", path + ".exe", path]); got = run([path + ".exe"]) # delivered: a program with no compiler in it
    if got != want: return seed, "DIFFERENT delivered", (want, got)
    run([shuttle, *EXTRA, "--jobs=3", "--out", path + ".exe3", path])
    if open(path + ".exe", "rb").read() != open(path + ".exe3", "rb").read(): return seed, "DIFFERENT executable with three workers", None
    lines = src.split("\n"); r = random.Random(seed); inside = [i for i, l in enumerate(lines) if l.startswith("    ") and re.search(r"(?<![\w.])[1-9]\b(?!\.)", l)]
    for i in r.sample(inside, min(3, len(inside))): # the program before an edit: one number of one body is another
        was = lines[:]; was[i] = re.sub(r"(?<![\w.])[1-9]\b(?!\.)", lambda m: str(int(m[0]) % 9 + 1), was[i], count=1); open(path + ".was", "w").write("\n".join(was))
        if run([shuttle, "--check", path + ".was"])[0]: continue
        for how in ([], ["--no-inline", "--patch"]): # who copied the body is made again, or the body is written over the calls
            got = run([shuttle, *EXTRA, *how, "--edit", path, path + ".was"]); count["edits"] = count.get("edits", 0) + 1
            if got != want and b"the prototype does not run it again" not in got[2]: return seed, "DIFFERENT after an edit " + " ".join(how), (want, got)
    if MORE: # many edits in a program that stays open, against the text they leave, from nothing
        got = run([shuttle, *EXTRA, "--edits=40", "--write", path + ".now", path])
        if b"ran this function" not in got[2] and got[0] != "time" and os.path.exists(path + ".now"): # an edit may leave a program that is refused, and then there is no text
            want = run([modal3, "--run", path + ".now"]); kind = "left refused" if b"\nerror [" in want[2] else "left"; count[kind] = count.get(kind, 0) + (want[0] != "time") # v3 refuses a sum of numbers that does not fit, and the prototype does not
            tail = lambda x: (x[0], x[1], x[2].split(b": ")[-1]) # the place of a stop is a place of another text
            if want[0] != "time" and kind == "left" and tail(got) != tail(want): return seed, "DIFFERENT after 40 edits", (want, got)
    for end in ("", ".now", ".kept", ".kept3", ".exe", ".exe3", ".c", ".bin", ".was"):
        if os.path.exists(path + end): os.remove(path + end)
    return seed, "same", None
modal3, shuttle, n = sys.argv[1], sys.argv[2], int(sys.argv[3]); first = int(sys.argv[4]) if len(sys.argv) > 4 else 1
tmp = tempfile.mkdtemp(prefix="fuzz", dir=os.environ.get("TMPDIR")); count = {}
with ThreadPoolExecutor(3) as ex:
    for seed, what, more in ex.map(one, range(first, first + n)):
        k = what.split()[0]; count[k] = count.get(k, 0) + 1
        if k == "DIFFERENT" and count[k] <= 5 or k == "refused" and count[k] <= 2: print(seed, what, os.path.join(tmp, f"{seed}.modal"), str(more)[:300])
print(count); sys.exit("DIFFERENT" in count)
