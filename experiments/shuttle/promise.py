#!/usr/bin/env python3
# promise.py MODAL3 SHUTTLE [N] [SEED]: programs full of `map` and `fold`, made at random, answered by v3 and by the prototype
# (as it is, with --no-fuse, --no-lanes, --no-inline, four workers, delivered as an executable, and by the C it writes when CC=1). What a promise reads is written after it on purpose.
# TOO=1 also asks who has two arrays in the frame, of 4 KB, to see that a promise takes no memory.
import os, random, subprocess, sys, tempfile
modal3, shuttle = map(os.path.abspath, sys.argv[1:3])
count, seed = int(sys.argv[3]) if len(sys.argv) > 3 else 500, int(sys.argv[4]) if len(sys.argv) > 4 else 1
tmp = tempfile.mkdtemp()
types = ["u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64"]
HEAD = """print := import("std").io.print
map := import("std").map
fold := import("std").fold
u64 seen = 3
u32 bump = 5
[SIZE]u32 table
"""
class Gen:
    def __init__(self, r): self.r, self.n = r, 0; self.size = r.choice([8, 8, 9, 10, 11, 12, 15, 16, 17, 21])
    def name(self, p): self.n += 1; return f"{p}{self.n}"
    def value(self, ty, here, depth=0):  # an expression of type ty; here: name -> type
        r = self.r; k = r.random(); same = [n for n, t in here.items() if t == ty]
        if depth > 2 or k < .3: return r.choice(same) if same and r.random() < .75 else str(r.randrange(1, 90))
        if k < .7:
            a, b = self.value(ty, here, depth + 1), self.value(ty, here, depth + 1)
            return b if a.isdigit() else f"({a} {r.choice('+-*+-')} {b})"
        if k < .76: a = self.value(ty, here, depth + 1); return a if a.isdigit() else f"({a} / {r.choice(['3', '4', '7', '1'])})"
        if k < .79 and same: return f"({self.value(ty, here, depth + 1)} / {r.choice(same)})"
        if k < .9 and here:
            n, t = r.choice(list(here.items()))
            if t != "bool": return f"{ty}({n})"
        if ty == "u32" and k < .94: return f"table[{r.randrange(8)}]"
        if ty == "u32" and k < .97: return "bump"
        if ty == "u64": return r.choice(["seen", "touch(2)", "twice(seen)"])
        return str(r.randrange(1, 90))
    def plain(self, ty, names, depth=0):  # only what four at a time can do: + - * of u32 or i32
        r = self.r; k = r.random(); same = [n for n, t in names.items() if t == ty]
        if depth > 2 or k < .35: return r.choice(same) if r.random() < .8 else str(r.choice([1, 2, 3, 5, 7, 8, 9, 31, 77, 1000, 65537, 2000000011]))
        a, b = self.plain(ty, names, depth + 1), self.plain(ty, names, depth + 1)
        if a.isdigit(): a = r.choice(same)
        return f"({a} {r.choice('++-**')} {b})"
    def by_hand(self, src, here, muts, pad):  # a loop that sums, or that writes element by element
        r = self.r; i = self.name("i"); lo = r.choice([0, 0, 0, 1, 2]); hi = r.randrange(lo, self.size); s_ = r.choice(["m1", "m2"]); ety = src[1]; e = f"{src[0]}[{i}]"; small = r.choice(["", "", "u32"]) # what counts may be a u32, and a number like the others
        if ety not in ("u32", "i32"): return None
        x = self.plain(ety, {e: ety, **({i: 'u32'} if small and ety == 'u32' else {}), **{n: t for n, t in here.items() if n not in muts and t == ety}})
        if r.random() < .3 and ety == "u32": return [f"{pad}for {i}: {f'u32({lo})' if small else lo}..{hi} {{ raw[{i}] = {x} }}"]
        ty = muts[s_]; more = r.choice(["", "", " + 5", " - 3"])
        return [f"{pad}for {i}: {f'u32({lo})' if small else lo}..{hi} {{ {s_} = {s_} {r.choice('++-')} {ty}({x}){more} }}"]
    def test(self, here):
        r = self.r; n, t = r.choice(list(here.items())); a = f"{n} {r.choice(['<', '>', '==', '!=', '<=', '>='])} {r.randrange(1, 60)}"
        return a if r.random() < .6 else f"{a} {r.choice(['and', 'or'])} {n} != {r.randrange(9)}"
    def mapped(self, src, here):  # text, its type
        r = self.r; ety = src[1]; k = r.random()
        if ety == "u32" and k < .1: return f"map({src[0]}, thrice)", "u32"
        if ety == "u64" and k < .25: return f"map({src[0]}, {r.choice(['touch', 'twice', 'clipped', 'far'])})", "u64"
        x = r.choice(["x", "y", self.name("p")]); inner = {k: t for k, t in here.items() if r.random() < .6}; inner[x] = ety
        if k > .93 and ety != "bool": return f"map({src[0]}, {x}: {self.test({x: ety})})", "bool"
        if ety in ("u32", "i32") and r.random() < .6: ty = r.choice(["u32", "i32"]); return f"map({src[0]}, {x}: {ty}({self.plain(ety, inner)}))", ty
        ty = r.choice(types) if ety != 'bool' else 'u32'; return f"map({src[0]}, {x}: {ty}({x}) + {self.value(ty, inner)})" if ety != "bool" else f"map({src[0]}, {x}: table[{r.randrange(8)}] + 2)", ty
    def folded(self, src, here):
        r = self.r; ty = r.choice(types); ety = src[1]
        if ety == "bool": return f"fold({src[0]}, {ty}(1), (s, z): s * 3 + 1)", ty
        if ety in ("u32", "i32") and r.random() < .6: ty = r.choice(["u32", "i32", "u64", "i64"]); first = f"{ty}({r.randrange(9)})" if r.random() < .8 else f"{ty}(touch({r.randrange(9)}))"; return f"fold({src[0]}, {first}, (s, z): s {r.choice('++-')} {ty}({self.plain(ety, {'z': ety, **{n: t for n, t in here.items() if n not in 'sz'}})}))", ty
        inner = {"s": ty, "z": ety}; inner.update({k: t for k, t in here.items() if r.random() < .3})
        if ty == "u64" and ety == "u64" and r.random() < .3: return f"fold({src[0]}, u64(2), {r.choice(['sum2', 'loud'])})", ty
        return f"fold({src[0]}, {ty}({r.randrange(9)}), (s, z): s {r.choice('+-*')} {ty}(z) + {self.value(ty, inner)})", ty
    def body(self, out, pad, arrays, vars_, muts, left, depth):
        r = self.r; arrays, vars_ = dict(arrays), dict(vars_)
        for _ in range(left):
            k = r.random(); here = {**vars_, **muts}
            src = r.choice(list(arrays.items()))
            if k < .36:
                t, ty = self.mapped(src, here)
                if r.random() < .25: t, ty = self.mapped((t, ty), here)
                n = self.name("ys"); out.append(f"{pad}{n} := {t}"); arrays[n] = ty
            elif k < .6:
                if r.random() < .3: src = self.mapped(src, here)
                t, ty = self.folded(src, here)
                if r.random() < .5: out.append(f"{pad}print({t})")
                else: n = self.name("a"); out.append(f"{pad}{n} := {t}"); vars_[n] = ty
            elif k < .68: n = r.choice(list(muts)); out.append(f"{pad}{n} = {self.value(muts[n], here)}")
            elif k < .72 and (made := self.by_hand(src, here, muts, pad)): out += made
            elif k < .72: out.append(f"{pad}bump = {self.value('u32', here)}")
            elif k < .75: out.append(f"{pad}seen = seen + 1")
            elif k < .78: out.append(f"{pad}raw[{r.randrange(8)}] = {self.value('u32', here)}")
            elif k < .84 and src[1] != "bool": out.append(f"{pad}print({src[0]}[{r.randrange(8)}])")
            elif k < .88: ty = r.choice(types); n = r.choice(["x", "y"]) if r.random() < .3 else self.name("b"); n = n if n not in vars_ and not depth else self.name("b"); out.append(f"{pad}{n}: {ty} = {self.value(ty, here)}"); vars_[n] = ty
            elif depth < 2 and here:
                i = self.name("k"); out.append(f"{pad}for {i}: 1..{r.randrange(1, 4)} {{" if r.random() < .5 else f"{pad}if {self.test(here)} {{")
                self.body(out, pad + "    ", arrays, vars_, muts, r.randrange(1, 4), depth + 1); out.append(pad + "}")
    def program(self):
        out = []; self.body(out, "    ", {"raw": "u32", "table": "u32"}, {}, {"m1": "u32", "m2": "u64", "m3": "i16"}, self.r.randrange(4, 14), 0)
        return (HEAD + """thrice(x: u32): u32 { return x * 3 }
twice(x: u64): u64 { return x + x }
clipped(x: u64): u64 {
    if x > 40 { return 40 }
    return x
}
touch(x: u64): u64 {
    seen = seen + x
    return seen
}
loud(s: u64, z: u64): u64 {
    print("at", s, z)
    bump = bump + 1
    return s + z
}
sum2(s: u64, z: u64): u64 { return s + z * 2 }
far(x: u64): u64 {
    u64 t = 0
    for i: 0..3 { t = t + x * i + seen }
    return t
}
work(): u64 {
    [SIZE]u32 raw
    for i: 0..LAST {
        raw[i] = u32(i) * 1234567891 + 7
    }
    u32 m1 = 4
    u64 m2 = 9
    i16 m3 = 2
""" + "\n".join(out) + "\n    return m2 + u64(m1) + u64(m3)\n}\nmain(): u8 {\n    print(work())\n    print(seen, bump, table[3])\n    return 0\n}\n").replace("SIZE", str(self.size)).replace("LAST", str(self.size - 1))
def run(cmd):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
    err = p.stderr.decode(errors="replace").splitlines(); where = err[0].split(" ")[0] if err and p.returncode == 1 else ""
    return p.returncode, p.stdout, where
same = refused = fused = laned = stops = size = 0; why = {}
for i in range(count):
    path = f"{tmp}/p{i}.modal"; open(path, "w").write(Gen(random.Random(seed * 1000003 + i)).program())
    want = subprocess.run([modal3, "--run", path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
    if want.returncode < 0: print("v3 fell:", path, want.returncode); continue
    first = [l for l in want.stderr.decode(errors="replace").splitlines() if l][:1]
    if want.returncode and first and first[0].startswith("error"):
        refused += 1; m = first[0].split("]: ")[-1][:60]; why[m] = why.get(m, 0) + 1
        if why[m] == 1 and os.environ.get("WHY"): print(*want.stderr.decode(errors="replace").splitlines()[:4], sep="\n")
        continue
    for o in ([], ["--no-fuse"], ["--no-lanes"], ["--no-inline"], ["--jobs=4"]):
        got = subprocess.run([shuttle, *o, path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        if (got.returncode, got.stdout, got.stderr[:60]) != (want.returncode, want.stdout, want.stderr[:60]):
            print("DIFFERENT", " ".join(o), path, want.returncode, got.returncode, want.stderr[:100], got.stderr[:100]); sys.exit(1)
    exe = path + ".out"; subprocess.run([shuttle, "--out", exe, path], check=True, stderr=subprocess.DEVNULL); got = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)  # the same program, delivered
    if (got.returncode, got.stdout, got.stderr[:60]) != (want.returncode, want.stdout, want.stderr[:60]): print("DIFFERENT delivered", path, want.returncode, got.returncode, want.stderr[:100], got.stderr[:100]); sys.exit(1)
    size += os.path.getsize(exe); os.unlink(exe)
    if os.environ.get("CC"):
        open(path + ".c", "wb").write(subprocess.run([shuttle, "--c", path], stdout=subprocess.PIPE, check=True).stdout)
        subprocess.run(["gcc", "-O1", "-fwrapv", "-w", path + ".c", "-o", path + ".x"], check=True); got = subprocess.run([path + ".x"], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if (got.returncode, got.stdout) != (want.returncode, want.stdout): print("DIFFERENT by C", path); sys.exit(1)
        os.unlink(path + ".x"); os.unlink(path + ".c")
    laned += b"LANES" in subprocess.run([shuttle, "--tape", path], stdout=subprocess.PIPE).stdout
    a, b = (subprocess.run([shuttle, *o, "--tape", path], stdout=subprocess.PIPE).stdout.count(b"\n") for o in ([], ["--no-fuse"]))
    same += 1; fused += a != b; stops += want.returncode != 0; os.unlink(path)
print(f"{same} the same ({fused} with a promise that changed the code, {laned} with lanes, {stops} that stop, {size // max(same, 1)} bytes each when delivered), {refused} v3 refuses")
if os.environ.get("WHY"): print(*sorted(why.items(), key=lambda x: -x[1])[:12], sep="\n")
