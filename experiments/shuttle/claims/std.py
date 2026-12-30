#!/usr/bin/env python3
# std.py MODAL MODAL3: map, map and fold as std gives them (chain.modal), and the same count in one loop
# written by hand (plain.modal): v2's machine code, v2's C by gcc -O3 -march=native, and v3's --run. The best of 5, ms of processor.
import os, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
v2, v3 = sys.argv[1:3]
tmp = tempfile.mkdtemp()
quiet = {"stdout": subprocess.DEVNULL, "check": True}
answers = set()
for f in ("chain", "plain"):
    source, out = f"{here}/{f}.modal", f"{tmp}/{f}"
    subprocess.run([v2, "--backend", "native", "-o", out + "-v2", source], **quiet)
    subprocess.run([v2, "-o", out + ".c", source], **quiet)
    subprocess.run(["gcc", "-O3", "-march=native", "-w", out + ".c", "-o", out + "-gcc"], check=True)
    for name, cmd in (("v2, its own code", [out + "-v2"]), ("v2's C, gcc -O3 -march=native", [out + "-gcc"]), ("v3 --run", [v3, "--run", source])):
        best = 1e9
        for _ in range(5):
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE)
            answer = p.stdout.read()
            _, status, use = os.wait4(p.pid, 0)
            p.returncode = status
            if status: sys.exit(f"{cmd}: status {status}")
            answers.add(answer)
            best = min(best, (use.ru_utime + use.ru_stime) * 1000)
        print(f"{f:6} {name:32} {best:8.1f}")
if len(answers) > 1: sys.exit(f"different answers: {answers}")
