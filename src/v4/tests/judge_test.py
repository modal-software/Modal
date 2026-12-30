#!/usr/bin/env python3
# judge_test.py: does the judge see a compiler that is wrong? What v2's native backend answers is given to it
# as if it were v4's, with one lie at a time.
#
#   src/v4/tests/judge_test.py        (from the root, after `make`; some seconds)
import contextlib
import io
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import judge  # noqa: E402

honest, asked = judge.ask, {}  # what v2 answered: it is asked once, and each lie changes the same answers


def places(log, start):
    """Moves the line of each place that comes after `start` one down."""
    return re.sub(r"(%s[^:\n]*:)(\d+)(?=:\d+)" % start, lambda m: m[1] + str(int(m[2]) + 1), log, flags=re.M)


def told(how, lie, status, out, log, name):
    if how == "check":
        if lie == "accepts":
            return 0, out, ""
        if lie == "refuses" and not status:
            return 1, out, "error [%s:1:1]: no\n" % name
        if lie == "line":
            return status, out, places(log, r"^error \[")
    if how == "sig" and lie == "effects":
        return status, out.replace(b"effects: prints", b"effects: none"), log
    if how == "run":
        if lie == "byte" and out:
            return status, out[:-1] + bytes([out[-1] ^ 1]), log
        if lie == "status":
            return status + 1, out, log
        if lie == "place":
            return status, out, places(log, r"^(?!error)")
        if lie == "cannot":
            return 1, b"", "modal4: unsupported: everything\n"
        if lie == "falls":
            return -11, b"", ""
    return status, out, log


def verdict(lie, paths):
    """(right, caught) when what is asked of v4 is answered with this lie."""
    how_v2 = judge.ASK["v2"]
    real = {"check": how_v2["check"], "sig": how_v2["sig"], "deliver": how_v2["deliver"],
            "run": how_v2["run"]["native"]}

    def ask(cmd, path):
        how = cmd[1]
        if how == "deliver":
            return 1, b"", ""  # (the size is not compared)
        if (how, path) not in asked:
            asked[how, path] = honest(real[how], path)
        return told(how, lie, *asked[how, path], judge.home(path)[1])

    judge.ask = ask
    said = io.StringIO()
    with contextlib.redirect_stdout(said):
        passed = judge.do_compare("v4", paths, os.cpu_count(), False)
    m = re.search(r"(\d+) as they must be, (\d+) wrong, (\d+) it cannot run yet", said.getvalue())
    return passed, int(m[1]), int(m[2]) + int(m[3]), said.getvalue()


# a lie, and the least number of programs that it must be caught in
LIES = [("accepts", 250), ("refuses", 400), ("line", 250), ("byte", 350), ("status", 380), ("place", 20),
        ("effects", 100), ("cannot", 380), ("falls", 380)]


def main():
    os.environ.setdefault("MODAL_STD", os.path.abspath("std"))
    judge.ASK["v4"] = {"check": ["v4", "check"], "sig": ["v4", "sig"], "deliver": ["v4", "deliver"],
                       "run": {"native": ["v4", "run"]}}
    skip = {p for p, (what, _) in judge.load_rulings().items() if what == "skip"}
    paths = [p for p in judge.corpus(judge.CORPUS) if p not in skip]
    _, right, base, said = verdict("", paths)
    print("no lie: %d right, %d caught: what v2's native does wrong, or cannot run" % (right, base))
    if "-v" in sys.argv:
        print(said)
    missed = 0
    for lie, least in LIES:
        passed, _, caught, _ = verdict(lie, paths)
        ok = not passed and caught - base >= least
        missed += not ok
        print("%-8s caught in %3d programs more%s" % (lie, caught - base, "" if ok else "  <- at least %d" % least))
    sys.exit(missed != 0)


main()
