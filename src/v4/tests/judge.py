#!/usr/bin/env python3
# judge.py: what the language does today, program by program, and whether another compiler does the same.
#
#   src/v4/tests/judge.py --record             ask v2 about every program and write record.jsonl
#   src/v4/tests/judge.py                      ask v2 again: the record must not have moved
#   src/v4/tests/judge.py --as v3              ask ./modal3 (or --as v4) and compare with the record
#   src/v4/tests/judge.py --features           every feature of features.tsv has a program that uses it
#   ... [-v] [--bin PATH] [FILE or FOLDER ...]  only these; -v says every difference in full
#
# From the root, after `make` (and `make v3`). A program is a .modal file of CORPUS, the one that a folder
# with an `entry` file names, or a part of a text: FILE.cases#NAME (each part begins with `=== NAME`) and
# FILE.md#N (the N-th block marked `modal`). What is compared: accepted or refused; when refused, that the first
# error is at the line of one that v2 says (the words may get better); when it runs, the output, the status and the place it stopped at; the
# effects and the errors deduced of each function. The size of what is delivered is added up, not compared.
#
# rulings.tsv holds what is right where v2 is wrong, or where its two backends disagree. A ruling beats the
# record. The record is of v2 alone: it is written by nothing but --record.
import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.relpath(os.path.dirname(os.path.abspath(__file__)))
RECORD = os.path.join(HERE, "record.jsonl")
CORPUS = ["examples", "src/v2/tests/study", "src/v3/tests/programs", "experiments/shuttle/programs",
          "experiments/shuttle/regress", "experiments/shuttle/defects", os.path.join(HERE, "programs"),
          "docs/linguagem.md", "README.md", os.path.join(HERE, "refused.cases"), os.path.join(HERE, "accepted.cases")]
LIMIT = 20  # seconds for one program; the slowest takes about one
KEPT = 4000  # bytes of an output kept whole; a longer one is kept as its size and its sum

# how each compiler is asked: to check, and to run (one answer for each way it has of running)
ASK = {
    "v2": {"check": ["./modal", "--warn"], "sig": ["./modal", "--sig"],
           "deliver": ["./modal", "--backend", "native", "-o"],
           "run": {"c": ["./modal", "--backend", "c", "--run"],
                   "native": ["./modal", "--backend", "native", "--run"]}},
    "v3": {"check": ["./modal3", "--check", "--warn"], "sig": ["./modal3", "--sig"], "deliver": ["./modal3", "--out"],
           "run": {"native": ["./modal3", "--run"]}},
    # (v4 does not say yet what it deduces: "sig" comes back with J5)
    "v4": {"check": ["./modal4", "--check"], "deliver": ["./modal4", "--out"],
           "run": {"native": ["./modal4", "--run"]}},
}


WORK = tempfile.TemporaryDirectory(prefix="modal-judge-")  # where the parts of a text become files


def parts(name):
    """The programs written in the text `name`: (its name in it, the program)."""
    with open(name) as f:
        body = f.read()
    if name.endswith(".md"):
        found = re.findall(r"^```modal\n(.*?)^```$", body, re.M | re.S)
        return [(str(n), t) for n, t in enumerate(found, 1)]
    return re.findall(r"^=== (\S+)\n(.*?)(?=^=== |\Z)", body, re.M | re.S)


def unpack(name):
    """Makes the programs of a text into files, and gives what each is called here."""
    folder = os.path.join(WORK.name, name.replace("/", "."))
    os.makedirs(folder, exist_ok=True)
    for part, body in parts(name):
        with open(os.path.join(folder, part + ".modal"), "w") as f:
            f.write(body)
    return ["%s#%s" % (name, part) for part, _ in parts(name)]


def home(path):
    """Where a program is compiled and run, and its name there: its corpus folder when an `entry` names
    it, the folder of its text when it is a part of one, else the root."""
    if "#" in path:
        text_name, part = path.split("#")
        return os.path.join(WORK.name, text_name.replace("/", ".")), part + ".modal"
    folder = os.path.dirname(path)
    while folder:
        if os.path.exists(os.path.join(folder, "entry")):
            return folder, os.path.relpath(path, folder)
        folder = os.path.dirname(folder)
    return ".", path


def ask(cmd, path):
    """(status, output, error output); a status under 0 is the signal that ended it."""
    at, name = home(path)
    cmd = [os.path.abspath(cmd[0])] + cmd[1:] + [name]
    try:
        p = subprocess.run(cmd, cwd=at, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=LIMIT)
        return p.returncode, p.stdout, p.stderr.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return 124, b"", "timeout"
    except OSError as e:
        sys.exit("judge: %s: %s" % (cmd[0], e.strerror))


def corpus(roots):
    """Every program under roots, as the path a compiler is given, in one order."""
    found = []
    for root in roots:
        name, _, part = root.partition("#")
        if name.endswith((".cases", ".md")):
            found += [p for p in unpack(os.path.relpath(name)) if not part or p.endswith("#" + part)]
            continue
        if os.path.isfile(root):
            found.append(os.path.relpath(root))
            continue
        for folder, inner, files in os.walk(root):
            inner.sort()
            if "entry" in files:
                inner.clear()
                with open(os.path.join(folder, "entry")) as f:
                    found.append(os.path.relpath(os.path.join(folder, f.read().strip())))
                continue
            found += [os.path.relpath(os.path.join(folder, f)) for f in sorted(files) if f.endswith(".modal")]
    return found


# ---- what a compiler says of a program -------------------------------------------------------------


def errors(log):
    """The place of each error, in the order they came: FILE:LINE."""
    found = re.findall(r"^error \[(.*?)(?: \(.*?\))?:(\d+):\d+\]", log, re.M)  # (of what it was made)
    return ["%s:%s" % place for place in found]


def text(out):
    if len(out) > KEPT:
        return "%d bytes, sum %08x" % (len(out), sum(b * (i % 65521 + 1) for i, b in enumerate(out)) & 0xFFFFFFFF)
    return out.decode("utf-8", "replace")


def running(cmd, path):
    status, out, log = ask(cmd, path)
    for left in re.findall(r"/tmp/modal-run-\d+\.c", log):  # the C that v2 keeps when cc refuses it
        if os.path.exists(left):
            os.remove(left)
    log = re.sub(r"/tmp/modal-run-\d+", "/tmp/modal-run", log)
    if errors(log) or re.search(r"^fatal: |unsupported:", log, re.M):
        why = re.search(r"^(?:error \[.*?\]|\S+: unsupported|fatal): (.*)$", log, re.M)
        return {"cannot": why.group(1) if why else log.strip()[:200]}
    stop = re.findall(r"^(\S+\.modal:\d+:\d+: .*)$", log, re.M)
    told = {"status": status, "out": text(out)}
    if status == 124 and log == "timeout":
        told = {"cannot": "it does not end in %d s" % LIMIT}
    elif status and (stop or log.strip()):
        told["stop"] = stop[-1] if stop else log.strip()[-200:]
    return told


def contract(cmd, path):
    """What the compiler deduced of each function written in the program: its effects and its errors."""
    told, name = [], None
    _, out, _ = ask(cmd, path)
    ours = out.decode("utf-8", "replace").partition("== functions: %s\n" % home(path)[1])[2]
    for line in ours.split("\n== ")[0].splitlines():
        head = re.match(r"  (?! )(?:.* )?([\w.]+)\(", line)
        fact = re.match(r"      (effects|errors): (.*)", line)
        if head:
            name = head.group(1)
        elif line.startswith("    ") and not line.startswith("     "):
            name = None  # one made of the function above: its name is each compiler's own
        elif fact and name:
            told.append("%s %s: %s" % (name, fact.group(1), fact.group(2)))
    return told


def size(cmd, path):
    """The bytes of the program delivered (0: it cannot be)."""
    file = os.path.join(WORK.name, "delivered-%d" % threading.get_ident())
    status, _, _ = ask(cmd + [file], path)
    if status or not os.path.exists(file):
        return 0
    n = os.path.getsize(file)
    os.remove(file)
    return n


def judged(name, path):
    """What the compiler `name` answers about the program at path."""
    how = ASK[name]
    status, _, log = ask(how["check"], path)
    cannot = re.search(r"^\S+: unsupported: (.*)$", log, re.M)
    if status and cannot:  # it does not read all of the language yet, and says so
        return dict({"refused": errors(log)} if errors(log) else {"runs": {"native": {"cannot": cannot.group(1)}}},
                    size=0, cannot=cannot.group(1))
    if status:
        return {"refused": errors(log) or ["no place, status %d" % status]}
    answers = {way: running(cmd, path) for way, cmd in how["run"].items()}
    told = {"runs": answers, "size": size(how["deliver"], path)}
    return dict(told, contract=contract(how["sig"], path)) if "sig" in how else told


# ---- the record, and what beats it -----------------------------------------------------------------


def load_record():
    with open(RECORD) as f:
        return {r.pop("program"): r for r in map(json.loads, f)}


def rows(name):
    """The rows of a table of this folder: fields parted by tabs; a line that begins with # is a comment."""
    with open(os.path.join(HERE, name)) as f:
        for n, line in enumerate(f, 1):
            if line.strip() and not line.startswith("#"):
                yield n, [x.strip() for x in line.rstrip("\n").split("\t") if x.strip()]


def load_rulings():
    """program -> (what is right, why)."""
    out = {}
    for n, row in rows("rulings.tsv"):
        if len(row) != 3 or not re.match(r"refused:\d+$|prints:\S+$|as:(c|native)$|accepted$|open$|skip$", row[1]):
            sys.exit("judge: rulings.tsv:%d: not a ruling" % n)
        out[row[0]] = (row[1], row[2])
    return out


def fixed(path, rulings):
    """Whether what v2 answers is worth keeping: not when it runs a program that it should refuse."""
    return not rulings.get(path, ("",))[0].startswith("refused")


def split(record):
    """Whether the two backends of v2 disagree about a program that both run."""
    told = [a for a in record.get("runs", {}).values() if "cannot" not in a]
    return len(told) == 2 and told[0] != told[1]


def right(path, record, rulings):
    """What a compiler must answer: ("refused", lines), ("runs", answer), ("accepted",)
    or ("open", why)."""
    ruling = rulings.get(path, ("",))[0]
    kind, _, arg = ruling.partition(":")
    if kind == "open":
        return "open", rulings[path][1]
    if kind == "refused":
        return "refused", ["%s:%s" % (home(path)[1], arg)]
    if kind == "accepted":
        return ("accepted",)
    if kind == "prints":
        with open(os.path.join(os.path.dirname(path), arg), "rb") as f:
            return "runs", {"status": 0, "out": text(f.read())}
    if "refused" in record:
        return "refused", record["refused"]
    runs = record["runs"]
    if kind == "as":
        return "runs", runs[arg]
    if split(record):
        return "open", "v2's backends disagree, and no ruling says which is right"
    told = [a for a in runs.values() if "cannot" not in a]
    return ("runs", told[0]) if told else ("accepted",)


def contract_differs(record, got):
    """The first thing deduced that is not in the record, or is missing from what was answered."""
    if "contract" not in got:
        return None
    want, have = record.get("contract", []), got["contract"]
    odd = sorted(set(want) ^ set(have))
    return "deduced: %s%s" % ("" if odd[0] in want else "not ", odd[0]) if odd else None


def differs(want, got):
    """Why the answer got is not what is right (None: it is)."""
    why = differs_at(want, got)
    return "cannot run it: %s" % got["cannot"] if why and "cannot" in got else why


def differs_at(want, got):
    if want[0] == "refused":
        if "refused" not in got:
            return "accepted, and it must be refused at %s" % want[1][0]
        if got["refused"][0] not in want[1]:  # (of many errors, which one v2 says first is of its passes)
            return "refused at %s, and the first error is at %s" % (got["refused"][0], want[1][0])
        return None
    if "refused" in got:
        return "refused at %s, and it must be accepted" % got["refused"][0]
    if want[0] == "accepted":
        return None
    for way, answer in got["runs"].items():
        if "cannot" in answer:
            return "%s: cannot run it: %s" % (way, answer["cannot"])
        for part in ("status", "stop", "out"):
            if answer.get(part, "") != want[1].get(part, ""):
                return "%s: %s is %r, and it must be %r" % (way, part, answer.get(part), want[1].get(part))
    return None


# ---- the features ----------------------------------------------------------------------------------


def source(path):
    """A program and its build.modal, without comments; a block comment leaves `-{BLOCK`, to be found as a feature."""
    at, name = home(path)
    body = ""
    for file in (os.path.join(at, name), os.path.join(at, os.path.dirname(name), "build.modal")):
        if os.path.exists(file):
            with open(file, errors="replace") as f:
                body += f.read()
    body = re.sub(r"-\{(.|\n)*?\}-", "-{BLOCK", body)
    return re.sub(r"--[^\n]*", "", re.sub(r"[ \t]+$", "", body, flags=re.M))


def answers(line):
    """Whether ./modal answers what a row `$ OPTIONS FILE => TEXT` says."""
    options, _, wanted = line[1:].partition("=>")
    cmd = options.replace("@", os.path.join(WORK.name, "delivered")).split()
    status, out, log = ask(["./modal"] + cmd[:-1], cmd[-1])
    return status in (0, 1) and wanted.strip() in out.decode("utf-8", "replace") + log


def std_names():
    """What std shows: the names of std/mod.modal, and the functions of its files (not the steps of another:
    `each_from` is of `each`)."""
    names = set()
    for file in sorted(os.listdir("std")):
        with open(os.path.join("std", file)) as f:
            names |= set(re.findall(r"^(?:nil |T |\w+ )?(\w+)\((?:self|xs|s|path|out|bool)\b", f.read(), re.M))
    with open("std/mod.modal") as f:
        names |= set(re.findall(r"^(\w+) :?= ", f.read(), re.M))
    return {n for n in names if not re.search(r"_(from|at|into|to)$|^terminated$", n)}


def do_features(verbose):
    record, rulings = load_record(), load_rulings()
    runs = {}
    for path, r in record.items():
        if any("cannot" not in a for a in r.get("runs", {}).values()) and rulings.get(path, ("",))[0] != "open":
            runs[path] = source(path)
    missing, n = [], 0
    for line, row in rows("features.tsv"):
        n += 1
        if len(row) != 3:
            sys.exit("judge: features.tsv:%d: three fields, parted by tabs" % line)
        if row[2].startswith("$"):
            found = ["./modal " + row[2]] if answers(row[2]) else []
        else:
            how = re.compile(row[2], re.M)
            found = [p for p, body in runs.items() if how.search(body)]
        if not found:
            missing.append("no program: %s (features.tsv:%d)" % (row[1], line))
        elif verbose:
            print("  %-60s %4d  %s" % (row[1], len(found), found[0]))
    everything = "\n".join(runs.values())
    for name in sorted(std_names()):
        if not re.search(r"\b%s\b" % name, everything):
            missing.append("no program uses std's %s" % name)
    print("%d features, %d without a program, over %d programs that run" % (n, len(missing), len(runs)))
    print("".join("  %s\n" % m for m in missing), end="")
    return not missing


# ---- the commands ----------------------------------------------------------------------------------


def everyone(name, paths, jobs):
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        return dict(zip(paths, pool.map(lambda p: judged(name, p), paths)))


def do_record(paths, jobs):
    told = everyone("v2", paths, jobs)
    with open(RECORD, "w") as f:
        for path in paths:
            f.write(json.dumps({"program": path, **told[path]}, ensure_ascii=False) + "\n")
    refused = sum("refused" in r for r in told.values())
    ran = sum(any("cannot" not in a for a in r.get("runs", {}).values()) for r in told.values())
    print("recorded %d programs: %d refused, %d run, %d only checked" % (
        len(told), refused, ran, len(told) - refused - ran))
    rulings = load_rulings()
    lost = [p for p in told if split(told[p]) and p not in rulings]
    for path in lost:
        print("  no ruling: v2's backends disagree about %s" % path)
    return not lost


def do_again(paths, jobs, verbose):
    record, rulings, moved = load_record(), load_rulings(), []
    told = everyone("v2", paths, jobs)
    for path in paths:
        if path not in record:
            moved.append("%s: not in the record" % path)
        elif told[path] != record[path] and fixed(path, rulings):
            moved.append("%s: v2 answers another thing%s" % (path, "\n    record %s\n    now    %s" % (
                record[path], told[path]) if verbose else ""))
    print("judge: %d programs, %d moved" % (len(paths), len(moved)))
    print("".join("  %s\n" % m for m in moved), end="")
    return not moved


def do_compare(name, paths, jobs, verbose, least=None):
    record, rulings = load_record(), load_rulings()
    paths = [p for p in paths if p in record]
    told = everyone(name, paths, jobs)
    same, wrong, cannot, waiting = 0, [], [], 0
    for path in paths:
        want = right(path, record[path], rulings)
        if want[0] == "open":
            waiting += 1
            continue
        why = differs(want, told[path])
        if not why and want[0] != "refused":
            why = contract_differs(record[path], told[path])
        if not why:
            same += 1
        elif "cannot run it" in why:
            cannot.append("%s: %s" % (path, why))
        else:
            wrong.append("%s: %s" % (path, why))
    print("%s: %d programs: %d as they must be, %d wrong, %d it cannot run yet, %d with no answer yet" % (
        name, len(paths), same, len(wrong), len(cannot), waiting))
    both = [(record[p]["size"], told[p]["size"]) for p in paths if record[p].get("size") and told[p].get("size")]
    print("  %d delivered by both: %d bytes in all, and %d by v2" % (
        len(both), sum(b for _, b in both), sum(a for a, _ in both)))
    for line in wrong + (cannot if verbose else []):
        print("  " + (line if verbose else line[:240]))
    if least is not None:
        if same < least:
            print("  %d were as they must be before: some were lost" % least)
        return not wrong and same >= least
    return not wrong and not cannot


def main():
    ap = argparse.ArgumentParser(usage="judge.py [--record | --features | --as NAME] [-v] [-j N] [FILE ...]")
    ap.add_argument("--record", action="store_true")
    ap.add_argument("--features", action="store_true")
    ap.add_argument("--as", dest="name", choices=sorted(ASK), default="v2")
    ap.add_argument("--bin", help="the compiler to ask, in the place of the usual one")
    ap.add_argument("--least", type=int, metavar="N", help="for a compiler that is not whole yet: what it cannot run is "
                    "no failure, while N programs are as they must be")
    ap.add_argument("-v", dest="verbose", action="store_true")
    ap.add_argument("-j", dest="jobs", type=int, default=os.cpu_count())
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    os.environ.setdefault("MODAL_STD", os.path.abspath("std"))
    os.environ.pop("MODAL_CACHE", None)
    if a.bin:
        how = ASK[a.name]
        for cmd in [*(how[k] for k in ("check", "sig", "deliver") if k in how), *how["run"].values()]:
            cmd[0] = a.bin
    if a.record and a.files:
        sys.exit("judge: the record is written whole")
    skip = {p for p, (right_is, _) in load_rulings().items() if right_is == "skip"}
    began, paths = time.time(), [p for p in corpus(a.files or CORPUS) if p not in skip]
    if a.features:
        unpacked = corpus([c for c in CORPUS if c.endswith((".md", ".cases"))])
        ok = bool(unpacked) and do_features(a.verbose)
    elif a.record:
        ok = do_record(paths, a.jobs)
    elif a.name == "v2":
        ok = do_again(paths, a.jobs, a.verbose)
    else:
        ok = do_compare(a.name, paths, a.jobs, a.verbose, a.least)
    print("%.0f s" % (time.time() - began))
    sys.exit(not ok)


if __name__ == "__main__":
    main()
