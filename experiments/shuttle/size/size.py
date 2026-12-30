#!/usr/bin/env python3
# size.py MODAL2 SHUTTLE FILE...: how many bytes the same functions take. The prototype's own code (for each option of OPTS: all of it, and what main reaches), the C it writes by
# gcc -Os and -O2 (only the program's functions, by nm), and the whole executables, the prototype's (--out) and v2's. A file that the prototype does not know is left out, and counted.
import os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
v2, shuttle = map(os.path.abspath, sys.argv[1:3])
OPTS = [o.split() for o in os.environ.get("OPTS", ",--no-inline").split(",")]
tmp = tempfile.mkdtemp()
def reached(out, at, end, main):  # of all the functions, the bytes of those that main reaches
    at = sorted(set(at)); goes = {a: set() for a in at}; here = None
    for l in subprocess.run(["objdump", "-D", "-b", "binary", "-mi386:x86-64", f"--start-address={at[0]}", out], stdout=subprocess.PIPE).stdout.decode().splitlines():
        m = re.match(r" *([0-9a-f]+):\t", l)
        if m and int(m[1], 16) in goes: here = int(m[1], 16)
        t = re.search(r"\t(?:call|jmp) +0x([0-9a-f]+)", l)
        if t and int(t[1], 16) in goes: goes[here].add(int(t[1], 16))
    seen, work = set(), [main]
    while work:
        f = work.pop()
        if f not in seen: seen.add(f); work += goes[f]
    return sum(b - a for a, b in zip(at, at[1:] + [end]) if a in seen)
def code(path, opts, i):
    out = f"{tmp}/{i}-{'_'.join(opts)}.bin"
    p = subprocess.run([shuttle, *opts, "--code", out, path], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=20)
    if p.returncode: return None
    at = {l.split()[1]: int(l.split()[0], 16) for l in p.stdout.decode().splitlines() if re.match(r"[0-9a-f]{6,} ", l)}
    if not at: return None
    end = os.path.getsize(out) - 64; r = [end - min(at.values()), reached(out, at.values(), end, at["main"])]; os.unlink(out)
    return r  # the last 64 bytes are the doors to the host
def one(job):
    i, path = job
    row = [code(path, o, i) for o in OPTS]
    if None in row: return None
    row = sum(row, [])
    c = f"{tmp}/{i}.c"; open(c, "wb").write(subprocess.run([shuttle, "--c", path], stdout=subprocess.PIPE).stdout)
    for o in ("-Os", "-O2"):
        if subprocess.run(["gcc", o, "-fwrapv", "-w", "-ffunction-sections", "-c", c, "-o", c + ".o"], stderr=subprocess.DEVNULL).returncode: return None
        row.append(sum(int(l.split()[1], 16) for l in subprocess.run(["nm", "-S", c + ".o"], stdout=subprocess.PIPE).stdout.decode().splitlines() if re.search(r" [tT] (f\d+|main)(\.|$)", l) and len(l.split()) == 4))
    e = f"{tmp}/{i}.elf"
    if subprocess.run([v2, "--backend", "native", "-o", e, path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode or not os.path.exists(e): return None
    row.append(os.path.getsize(e)); return path, row
def delivered(row, i):  # the same program as an executable of the prototype (--out), before v2's
    path, r = row; e = f"{tmp}/{i}.exe"
    if subprocess.run([shuttle, "--out", e, path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode: return None
    a, b = (subprocess.run([x], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60) for x in (e, f"{tmp}/{i}.elf"))
    if (a.returncode, a.stdout) != (b.returncode, b.stdout): print("the two executables do not say the same:", path, a.returncode, b.returncode)
    return path, r[:-1] + [os.path.getsize(e), r[-1]]
files = sys.argv[3:]
with ThreadPoolExecutor(3) as pool: rows = [r for r in pool.map(one, enumerate(files)) if r]
rows = [r for r in (delivered(r, files.index(r[0])) for r in rows) if r]
names = [n + x for o in OPTS for n in [" ".join(o) or "as it is"] for x in ("", ", what main reaches")] + ["gcc -Os", "gcc -O2", "executable of the prototype (--out)", "executable of v2 (native)"]
print(f"{len(rows)} of {len(files)} files")
if os.environ.get("EACH"):
    for p, r in rows: print(f"{os.path.basename(p):28}", *(f"{x:8}" for x in r))
for k, n in enumerate(names): print(f"{n:36} {sum(r[k] for _, r in rows):9}")
