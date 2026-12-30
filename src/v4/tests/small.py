#!/usr/bin/env python3
# small.py: the small programs of small.txt, by v2 and by v4: one question about the language each. They must print
# the same, end the same way, and refuse with the same first message at the same place.
#
#   src/v4/tests/small.py [NAME ...] [--bin PATH] [--show]
#
# From the root, after `make modal modal4`. What v4 does not read yet is counted apart. Where v4 differs on purpose,
# or where it waits for the owner, the program is in OTHER with the reason, and what v4 says there is fixed.
import argparse
import concurrent.futures
import os
import subprocess
import sys
import tempfile

# name: (why it differs, status of v4, its output or its first message)
OTHER = {
    "r1": ("v2 makes no code for an array of the module", 0, "0\n"),
    "t8": ("v2 stops before it writes what comes first in the same print", 1, "t8.modal:4:14: division by zero"),
}


def programs():
    made = {}
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "small.txt")) as f:
        for part in f.read().split("=== ")[1:]:
            name, _, text = part.partition("\n")
            made[name] = text
    return made


def run(cmd, folder):
    """(status, output, the first message)"""
    try:
        r = subprocess.run(cmd, cwd=folder, stdin=subprocess.DEVNULL, capture_output=True, timeout=20)
    except subprocess.TimeoutExpired:
        return "it does not end", "", ""
    said = [x for x in r.stderr.decode("utf-8", "replace").splitlines() if x.strip()]
    return r.returncode, r.stdout.decode("utf-8", "replace"), said[0] if said else ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("name", nargs="*")
    ap.add_argument("--bin", default="./modal4")
    ap.add_argument("--show", action="store_true", help="what both say, of each")
    a = ap.parse_args()
    all_, bin4, bin2 = programs(), os.path.abspath(a.bin), os.path.abspath("./modal")
    count = {}
    with tempfile.TemporaryDirectory(prefix="modal-small-") as folder:

        def one(name):
            with open(os.path.join(folder, name + ".modal"), "w") as f:
                f.write(all_[name])
            want = run([bin2, "--backend", "native", "--run", name + ".modal"], folder)
            if "is not supported yet" in want[2]:
                want = run([bin2, "--backend", "c", "--run", name + ".modal"], folder)
            return name, run([bin4, "--run", name + ".modal"], folder), want

        with concurrent.futures.ThreadPoolExecutor(4) as ex:
            for name, got, want in ex.map(one, a.name or all_):
                if name in OTHER:
                    why, status, said = OTHER[name]
                    kind = "other, and known" if (status, said) == (got[0], got[2] or got[1]) else "WRONG"
                elif "unsupported" in got[2]:
                    kind = "not read yet"
                else:
                    kind = "same" if got == want else "WRONG"
                count[kind] = count.get(kind, 0) + 1
                if kind == "WRONG" or a.show:
                    print("%s %s\n  v4 %s\n  v2 %s" % (kind, name, got, want))
    print("small: %d programs: %s" % (sum(count.values()), ", ".join("%d %s" % (n, k) for k, n in sorted(count.items()))))
    sys.exit("WRONG" in count)


if __name__ == "__main__":
    main()
