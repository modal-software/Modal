#!/usr/bin/env python3
"""Is one loop always better than two? map then fold, with and without the array between them; and many folds
in one loop, cut in loops of G. usage: fuse.py SHUTTLE [V3] [TURNS]"""
import os, re, subprocess, sys, tempfile

shuttle, v3 = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else ""
best = int(sys.argv[3]) if len(sys.argv) > 3 else 5
box = tempfile.mkdtemp()
HEAD = 'print := import("std").io.print\nu64 seed = %d\n\n'


def cpu(cmd):
    low, out = 1e9, None
    for _ in range(best):
        with open(os.path.join(box, "out"), "w+b") as f:
            child = subprocess.Popen(cmd, stdout=f, stderr=subprocess.STDOUT)
            _, status, used = os.wait4(child.pid, 0)
            child.returncode = status
            f.seek(0)
            now = (status, f.read(4096))
        if status or out not in (None, now):
            sys.exit(f"{cmd}: {now}")
        out = now
        low = min(low, (used.ru_utime + used.ru_stime) * 1000)
    return low, out


def run(name, text):
    path = os.path.join(box, name + ".modal")
    open(path, "w").write(text)
    row = {"vaivem": cpu([shuttle, path])}
    c = subprocess.run([shuttle, "--c", path], capture_output=True, text=True).stdout
    open(path + ".c", "w").write(c)
    for level in ("-O2", "-O3"):
        exe = path + level
        if subprocess.run(["gcc", level, "-march=native", "-w", path + ".c", "-o", exe]).returncode == 0:
            row["gcc " + level] = cpu([exe])
    if v3:
        row["v3"] = cpu([v3, "--run", path])
    answers = {k: v[1] for k, v in row.items()}
    if len(set(answers.values())) != 1:
        print("  DIFFERENT", name, answers)
    return {k: v[0] for k, v in row.items()}


def show(title, rows):
    print("\n" + title)
    names = list(next(iter(rows.values())))
    print(f"  {'':34}" + "".join(f"{n:>10}" for n in names))
    for label, r in rows.items():
        print(f"  {label:34}" + "".join(f"{r.get(n, float('nan')):10.1f}" for n in names))


def body(n, lines, turns):
    return (HEAD % turns + f"work(n: u64): u64 {{\n    [{n}]u32 xs\n    [{n}]u32 ys\n    [{n}]u32 zs\n"
            f"    for i: 0..{n - 1} {{ xs[i] = 7 }}\n    u64 t = 0\n    for r: 1..n {{\n" + lines +
            f"        xs[r / 1000000] = 9\n    }}\n    return t\n}}\n\nmain(): u8 {{\n    print(work(seed))\n    return 0\n}}\n")


TOTAL = 200_000_000
for n in (1000, 30_000, 300_000):
    each = f"        for i: 0..{n - 1} "
    turns = TOTAL // n
    rows = {
        "map, map, fold: three loops": each + "{ ys[i] = xs[i] * 3 + 1 }\n" + each + "{ zs[i] = ys[i] - 5 }\n" + each + "{ if zs[i] > 3 { t = t + 1 } }\n",
        "one loop, no array between": each + "{ if xs[i] * 3 + 1 - 5 > 3 { t = t + 1 } }\n",
    }
    show(f"{n} elements of u32 ({n * 4 // 1000} KB each array), {turns} times; ms",
         {k: run(f"map{n}{i}", body(n, v, turns)) for i, (k, v) in enumerate(rows.items())})


def folds(n, k, g, turns):
    """k sums over xs, each with its own multiplier (a value of outside), g of them in each loop"""
    params = ", ".join(f"m{j}: u64" for j in range(1))
    text = HEAD % turns + f"work(n: u64, m: u64): u64 {{\n    [{n}]u64 xs\n    for i: 0..{n - 1} {{ xs[i] = i }}\n    u64 all = 0\n    for r: 1..n {{\n"
    for j in range(k):
        text += f"        u64 t{j} = r\n"
    for at in range(0, k, g):
        text += f"        for i: 0..{n - 1} {{\n"
        for j in range(at, min(at + g, k)):
            text += f"            t{j} = (t{j} + xs[i]) * {2 * j + 3}\n"
        text += "        }\n"
    text += "        all = all + " + " + ".join(f"t{j}" for j in range(k)) + "\n    }\n    return all\n}\n\n"
    return text + "main(): u8 {\n    print(work(seed, 3))\n    return 0\n}\n"


n, turns = 1000, 20_000
for k in (8, 12, 16, 24):
    show(f"{k} folds over the same {n} u64, {turns} times; ms",
         {f"{g} in each loop": run(f"fold{k}_{g}", folds(n, k, g, turns)) for g in (1, 2, 4, 8, 12, 16, 24) if g <= k and k % g == 0})
