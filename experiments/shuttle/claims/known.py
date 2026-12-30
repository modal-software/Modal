#!/usr/bin/env python3
"""How many calls give a number known while compiling, and to what kind of function: what specializing by value
could work on. Reads the tree v2 prints. usage: known.py MODAL FILE..."""
import re, subprocess, sys
from collections import Counter

count, files = Counter(), 0
for path in sys.argv[2:]:
    r = subprocess.run([sys.argv[1], "--ast", path], capture_output=True, text=True, timeout=20)
    if r.returncode:
        continue
    files += 1
    stack, root = [], []
    for line in r.stdout.splitlines():
        text = line.lstrip()
        node = (len(line) - len(text), text, [])
        while stack and stack[-1][0] >= node[0]:
            stack.pop()
        (stack[-1][2] if stack else root).append(node)
        stack.append(node)

    def walk(n):
        yield n
        for k in n[2]:
            yield from walk(k)

    every = [n for r_ in root for n in walk(r_)]
    made = {}
    for n in every:
        m = re.match(r"method (\w+)\((.*)", n[1])
        if m:
            inside = [k[1] for k in walk(n)]
            made[m[1]] = "calls itself or loops" if f"ident {m[1]}" in inside or any(k.startswith("for") for k in inside) \
                else "calls others" if "call" in inside else "short" if len(inside) < 40 else "long, calls nobody"
    for n in every:
        if n[1] != "call" or not n[2] or not n[2][0][1].startswith("ident "):
            continue
        name, given = n[2][0][1][6:], n[2][1:]
        if name not in made:
            continue
        known = [bool(re.match(r"(number|true|false|string|char)", g[1])) for g in given]
        kind = "no argument" if not known else "all known" if all(known) else "some known" if any(known) else "none known"
        count[made[name], kind] += 1
total = sum(count.values())
cols = ["none known", "some known", "all known", "no argument"]
print(f"{files} files, {total} calls by name to a function of the same file")
print(f"  {'the function called':24}" + "".join(f"{c:>14}" for c in cols))
for row in ["short", "long, calls nobody", "calls others", "calls itself or loops"]:
    print(f"  {row:24}" + "".join(f"{count[row, c]:>8} {100 * count[row, c] / total:4.1f}%" for c in cols))
