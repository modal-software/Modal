#!/usr/bin/env python3
# drawn.py: programs made at random, run by v2 and by v4. Each must print the same, end the same way and stop at
# the same place, however v4 makes it.
#
#   src/v4/tests/drawn.py [--of KIND] [--from SEED] [-n N] [-j N] [--bin PATH]
#
# From the root, after `make modal modal4`. KIND: `any` (functions, loops, arrays, types), `known` (functions that
# choose by an argument that is known, and may stop), `array` (map and fold), `side` (unions, nil, errors:
# sides.py). The other generators are those of the prototype (experiments/shuttle), where each is a file that also
# runs: only the part that makes programs is read.
#
# v4 makes each program as it does always, by the simple route, and without some of its optimizations, drawn; and the
# file it makes with three workers, in an order that is drawn, has the same bytes as with one. When v4 differs from
# the native code of v2, the C of v2 is asked: two that agree are right. Where v2 makes no code at all, v3 answers.
import argparse
import concurrent.futures
import os
import random
import re
import subprocess
import sys
import tempfile
import threading

import sides  # (beside this file)

FROM = "experiments/shuttle/"
MOST = 1 << 24  # bytes of an output: a random program may print for as long as it runs
KINDS = {"any": ("fuzz.py", "\nMORE = "), "known": ("known.py", "\ndef run("), "array": ("promise.py", "\ndef run("),
         "side": None}


def generator(kind):
    """seed -> the text of a program."""
    if kind == "side":
        return lambda seed: sides.Made(random.Random(seed)).program()
    file, end = KINDS[kind]
    with open(FROM + file) as f:
        source = f.read().partition(end)[0]
    names, argv = {"__name__": kind}, sys.argv
    sys.argv = ["", "modal", "modal"]
    exec(compile(source, FROM + file, "exec"), names)
    sys.argv = argv
    if kind == "any":
        # (what two numbers with no type give over 63 bits waits for the owner: docs/pendencias.md)
        return lambda seed: re.sub(r"(?m)^    print\((\d+) ([+*]) (\d+)\)\n", lambda m: m[0] if (
            int(m[1]) + int(m[3]) if m[2] == "+" else int(m[1]) * int(m[3])) < 2**63 else "",
                                   names["Gen"](seed).program())
    if kind == "known":
        return lambda seed: names["program"](random.Random(seed))
    return lambda seed: names["Gen"](random.Random(seed)).program()


def run(cmd, limit, env=None):
    """(status, output, the first line of the errors), or None: it took too long, or said too much."""
    with tempfile.TemporaryFile() as err, subprocess.Popen(
            cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=err, env=dict(os.environ, **(env or {}))) as p:
        late = []
        clock = threading.Timer(limit, lambda: (late.append(1), p.kill()))
        clock.start()
        out = p.stdout.read(MOST)
        if len(out) == MOST:
            late.append(1)
            p.kill()
        p.wait()
        clock.cancel()
        err.seek(0)
        lines = [x for x in err.read(1 << 16).decode("utf-8", "replace").splitlines() if x.strip()]
        return None if late else (p.returncode, out, lines[0] if lines else "")


def judge(bin4, path, seed):
    """What came of one program: (kind of answer, what to say)."""
    r = random.Random(seed)
    want = run(["./modal", "--backend", "native", "--run", path], 10)
    if want and "]: backend native: " in want[2]:
        want = run(["./modal", "--backend", "c", "--run", path], 60)
    if want and "]: backend c: " in want[2]:  # what neither makes (an array of the module)
        want = run(["./modal3", "--run", path], 10)
    if want is None:
        return "too long", ""
    refused = want[2].startswith(("error [", "fatal"))
    asked = [(["--jobs", "1"], {})] if refused else [
        (["--jobs", "1"], {}), (["--jobs", "3"], {"TEAR_JITTER": str(seed % 1000 + 1)}), (["--plain"], {}),
        (["--plain", str(r.randrange(1, 256))], {}), (["--plain", str(1 << r.randrange(8))], {})]
    sided, made = "same", []
    for how, env in asked:
        exe = "%s.%d" % (path, len(made))
        said = run([bin4, *how, "--out", exe, path], 60, env)
        if said is None:
            return "DIFFERENT", "%s: the compiler does not end" % " ".join(how)
        if said[0]:
            if "unsupported" in said[2]:
                return "not read yet", said[2]
            if refused and said[2].startswith("error ["):
                return ("refused by both" if said[2] == want[2] else "refused with other words"), "%s | %s" % (want[2], said[2])
            return "DIFFERENT", "%s: refused: %s | %s" % (" ".join(how), said[2], want[2])
        if refused:
            os.remove(exe)
            return "refused by v2 alone", want[2]
        with open(exe, "rb") as f:
            made.append(f.read())
        got = run([exe], 90)
        os.remove(exe)
        if got != want:
            old = run(["./modal", "--backend", "c", "--run", path], 60)
            if got != old:
                return "DIFFERENT", "%s: %s | %s" % (" ".join(how), str(got)[-300:], str(want)[-300:])
            sided = "as the C of v2"
        if len(made) == 2 and made[0] != made[1]:
            return "DIFFERENT", "three workers make other bytes"
    return ("same, and stops" if want[2] and sided == "same" else sided), ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--of", dest="kind", choices=sorted(KINDS), default="any")
    ap.add_argument("--from", dest="first", type=int, default=1)
    ap.add_argument("-n", type=int, default=200)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--bin", default="./modal4")
    a = ap.parse_args()
    make, folder, count = generator(a.kind), tempfile.mkdtemp(prefix="modal-drawn-"), {}

    def one(seed):
        path = os.path.join(folder, "%s%d.modal" % (a.kind, seed))
        with open(path, "w") as f:
            f.write(make(seed))
        kind, why = judge(a.bin, path, seed)
        if kind != "DIFFERENT":
            os.remove(path)
        return seed, kind, why, path

    with concurrent.futures.ThreadPoolExecutor(a.j) as ex:
        for seed, kind, why, path in ex.map(one, range(a.first, a.first + a.n)):
            count[kind] = count.get(kind, 0) + 1
            if kind == "DIFFERENT" and count[kind] <= 10:
                print("DIFFERENT %s: %s" % (path, why[:700]))
            elif count[kind] == 1 and why:
                print("(%s: %s)" % (kind, why[:200]))
    print("%s: %s" % (a.kind, ", ".join("%d %s" % (n, k) for k, n in sorted(count.items()))))
    if not count.get("DIFFERENT"):
        os.rmdir(folder)
    sys.exit("DIFFERENT" in count)


if __name__ == "__main__":
    main()
