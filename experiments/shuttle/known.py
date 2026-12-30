#!/usr/bin/env python3
# known.py MODAL3 SHUTTLE [N] [SEED]: small functions that choose by an argument and may stop, called with numbers that are known, half known or not known at all,
# answered by v3 and by the prototype (as it is, with --no-inline, --select, delivered, and as C when CC=1). A stop must say the line of the function that was copied.
# V2=the old compiler: when v3 is alone against the prototype, v2 decides. (Until 28/12/2026 v3 was wrong in defects/copy.modal, a parameter that changes after it was read.)
import os, random, subprocess, sys, tempfile
v3, shuttle = map(os.path.abspath, sys.argv[1:3]); count = int(sys.argv[3]) if len(sys.argv) > 3 else 300; seed = int(sys.argv[4]) if len(sys.argv) > 4 else 1
tmp = tempfile.mkdtemp(); T = ["u8", "u16", "u32", "u64", "i16", "i32", "i64"]
def program(r):
    out = ['print := import("std").io.print', "u64 seen = 7", "i32 low = -3"]; fns = []
    def value(ty, here, d=0):
        same = [n for n, t in here.items() if t == ty]; k = r.random()
        if here and k > .8: return f"{ty}({r.choice(list(here))})" # the same number, with another type: it may be all that a function gives
        if here and k > .7 and d < 2: # a sum of a small type, made larger, and maybe cut again
            at = r.choice(list(here)); x = f"({at} {r.choice('+-*')} {r.choice([n for n, t in here.items() if t == here[at]] + ['3'])})"; return f"{ty}({x})" if r.random() < .5 else f"{ty}({r.choice(['u64', 'i64', 'u32'])}({x}))"
        if d > 2 or k < .4 or not same: return r.choice(same) if same and r.random() < .8 else str(r.choice([0, 1, 2, 3, 4, 7, 8, 10, 100]) if d else r.randrange(1, 9))
        a, b = r.choice(same), value(ty, here, d + 1)
        if k < .65: return f"({a} / {r.choice(same * 2 + ['3', '4', '1'])})"
        return f"({a} {r.choice('+-*')} {b})"
    for i in range(r.randrange(2, 6)):
        np = r.randrange(1, 4); ps = [(f"p{j}", r.choice(T), r.random() < .4) for j in range(np)]; ret = r.choice([t for _, t, _ in ps] + T); here = {n: t for n, t, _ in ps}; muts = [n for n, _, m in ps if m]; body = []
        if r.random() < .5: ty = r.choice(T); body.append(f"    {ty} t = {value(ty, here)}"); here["t"] = ty; muts.append("t")
        for _ in range(r.randrange(0, 4)):
            n = r.choice([n for n in here]); test = f"{n} {r.choice(['==', '==', '!=', '<', '>', '>='])} {r.randrange(0, 5)}"
            k = r.random()
            if k < .6: body.append(f"    if {test} {{ return {value(ret, here)} }}")
            elif k < .8 and muts: m = r.choice(muts); body.append(f"    if {test} {{ {m} = {value(here[m], here)} }}")
            elif muts: m = r.choice(muts); body.append(f"    {m} = {value(here[m], here)}")
            elif r.random() < .3: body.append("    seen = seen + 1")
        body.append(f"    return {value(ret, here)}")
        out.append(f"f{i}({', '.join((f'{t} {n}' if m else f'{n}: {t}') for n, t, m in ps)}): {ret} {{"); out += body + ["}"]; fns.append((f"f{i}", [t for _, t, _ in ps], ret))
    out.append("main(): u8 {"); k = 0
    out.append("    [2]u64 box")
    for ty in T: out.append(f"    {ty} m{ty} = {r.randrange(1, 9)}")
    def call(names): f, ps, ret = r.choice(fns); return f"{f}({', '.join(r.choice([str(r.choice([0, 0, 1, 1, 2, 3, 4, 8])), names[p], names[p]]) for p in ps)})", ret
    M = {t: "m" + t for t in T}
    for _ in range(r.randrange(3, 9)):
        if r.random() < .4:
            k += 1; out.append(f"    for i{k}: 1..{r.randrange(2, 6)} {{")
            for _ in range(r.randrange(1, 3)): c, ret = call({**M, "u64": r.choice([f"i{k}", "mu64"])}); out.append(f"        m{ret} = {c} + {r.choice(['m' + ret, '1'])}")
            out.append("    }")
        elif r.random() < .3: a, b = r.sample(T, 2); out.append(f"    box[{r.randrange(2)}] = u64(m{a} {r.choice('+-*')} {r.choice(['m' + a, '7'])}) {r.choice(['', '+ 1', f'- u64({b}(m{a} - 9))'])}")
        else: c, ret = call(M); out.append(f"    m{ret} = {c}" if r.random() < .5 else f"    print({r.choice([c, c, f'1 + {c}', f'{c} / {r.choice([1, 2, 3])}'])})")
    return "\n".join(out + [f"    print({', '.join(M.values())}, seen, box[0], box[1])", "    return 0", "}"]) + "\n"
def run(cmd): p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20); return p.returncode, p.stdout, p.stderr
same = refused = stops = alone = 0; v2 = os.environ.get("V2") and os.path.abspath(os.environ["V2"])
for i in range(count):
    path = f"{tmp}/k{i}.modal"; open(path, "w").write(program(random.Random(seed * 1000003 + i))); want = run([v3, "--run", path])
    if want[0] and b"\nerror [" in b"\n" + want[2] or want[2].startswith(b"error"): refused += 1; os.unlink(path); continue
    if v2 and run([shuttle, path])[:2] != want[:2] and run([v2, "--backend", "c", "-o", path + ".v.c", path])[0] == 0 and run(["gcc", "-O1", "-w", "-o", path + ".x", path + ".v.c", "-lm", "-pthread"])[0] == 0: # by C: its native code has defects/two_ways_out.modal
        old = run([path + ".x"])
        if old[:2] != want[:2]: want = old; alone += 1
    first = want[2].split(b"\n")[0]
    for o in ([], ["--no-inline"], ["--select"], ["--lazy"]):
        got = run([shuttle, *o, path])
        if (got[0], got[1], got[2].split(b"\n")[0]) != (want[0], want[1], first): print("DIFFERENT", *o, path, want, got); sys.exit(1)
    subprocess.run([shuttle, "--out", path + ".x", path], check=True); got = run([path + ".x"])
    if (got[0], got[1], got[2].split(b"\n")[0]) != (want[0], want[1], first): print("DIFFERENT delivered", path, want, got); sys.exit(1)
    if os.environ.get("CC"):
        open(path + ".c", "wb").write(run([shuttle, "--c", path])[1]); subprocess.run(["gcc", "-O1", "-fwrapv", "-w", "-o", path + ".x", path + ".c"], check=True); got = run([path + ".x"])
        if got[:2] != want[:2]: print("DIFFERENT as C", path, want, got); sys.exit(1)
    same += 1; stops += want[0] != 0
    for e in ("", ".x", ".c", ".v.c"):
        if os.path.exists(path + e): os.unlink(path + e)
print(f"{same} the same ({stops} that stop), {refused} v3 refuses, {alone} where v3 is alone and v2 decided")
