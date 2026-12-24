"""Where a fresh process's time goes (study START-01, START-02). Run after make, from anywhere.

Each case is a command on a program in one of three states: first (no cache at all), again (nothing
changed) and edit (one function changed since the last run). Cases are interleaved at random. The
compiler's own spans (--spans) are on the system's monotonic clock, as this script's, so the time
before its main and after its end is known too. Half the runs go without --spans, and the totals are
theirs. --cold asks the system to drop the files' pages before each run. --versus compares this modal
with another one (a path beside it, so that it finds std), run by run, and what --spans itself costs.
Pin it to a processor (taskset -c 2): the differences are smaller than what moving between them costs."""
import argparse
import math
import os
from pathlib import Path
import random
import shutil
import statistics
from tempfile import TemporaryDirectory
from time import perf_counter_ns

ROOT = Path(__file__).resolve().parents[3]
MODAL = str(ROOT / "modal")


def many(n, changed=0):
    """n functions, all reached. changed: a constant of the one in the middle."""
    body = "".join(f"u64 f{i}(u64 x) {{ return (x + {i + (changed if i == n // 2 else 0)}) * 3 }}\n" for i in range(n))
    # (calls in groups: one body with thousands of calls would be a program of another kind)
    groups = range(0, n, 64)
    body += "".join(f"u64 g{g}(u64 x) {{\n    u64 s = 0\n"
                    + "".join(f"    s = s + f{i}(x)\n" for i in range(g, min(n, g + 64))) + "    return s\n}\n" for g in groups)
    calls = "".join(f"    s = s + g{g}(seed)\n" for g in groups)
    return ('print := import("std").io.print\nu64 seed = 1\n' + body
            + "main(): u8 {\n    u64 s = 0\n" + calls + "    print(s)\n    return 0\n}\n")


def hello(changed=0):
    return f'print := import("std").io.print\nmain(): u8 {{\n    print("hello", {changed})\n    return 0\n}}\n'


def run(cmd, env):
    """Starts cmd; what it used, and its spans when it prints them."""
    out_r, out_w = os.pipe()
    err_r, err_w = os.pipe()
    began = perf_counter_ns()
    pid = os.posix_spawnp(cmd[0], cmd, env, file_actions=[
        (os.POSIX_SPAWN_DUP2, out_w, 1), (os.POSIX_SPAWN_DUP2, err_w, 2),
        (os.POSIX_SPAWN_CLOSE, out_r), (os.POSIX_SPAWN_CLOSE, err_r)])
    os.close(out_w)
    os.close(err_w)
    first = os.read(out_r, 1)
    seen = perf_counter_ns()
    while os.read(out_r, 65536):
        pass
    text = b""
    while chunk := os.read(err_r, 65536):
        text += chunk
    os.close(out_r)
    os.close(err_r)
    _, status, used = os.wait4(pid, 0)
    ended = perf_counter_ns()
    if status:
        raise RuntimeError(f"{cmd}: status {status}: {text[-400:]!r}")
    r = {"total": ended - began, "first byte": seen - began if first else math.nan,
         "cpu": (used.ru_utime + used.ru_stime) * 1e9, "faults": used.ru_minflt,
         "major": used.ru_majflt}
    marks = {}
    for line in text.decode(errors="replace").splitlines():
        w = line.split()
        if line.startswith("span "):
            r["span " + w[1]] = int(w[2])
        elif line.startswith("used "):
            r[w[1]] = int(w[2])
        elif line.startswith("at "):
            marks[w[1]] = int(w[2])
    if marks:
        r["span process"] = marks["main"] - began   # started, its pages mapped, until main
        r["span exit"] = ended - marks["end"]       # what it took to leave, and to be waited for
        r["to program"] = marks["program"] - began if marks["program"] else math.nan
    return r


def drop(paths):
    for top in paths:
        for p in [top] if top.is_file() else top.rglob("*"):
            if p.is_file():
                fd = os.open(p, os.O_RDONLY)
                os.fsync(fd)
                os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
                os.close(fd)


def files(folder):
    return {p: (p.stat().st_size, p.stat().st_ino) for p in folder.rglob("*") if p.is_file()}


def p50(v):
    return statistics.median(v)


def p95(v):
    return sorted(v)[math.ceil(.95 * len(v)) - 1]


def measure(name, make, rounds, cold, modes):
    env0 = {k: v for k, v in os.environ.items() if not k.startswith("MODAL_") and k != "CC"}
    data = {}
    with TemporaryDirectory(prefix="modal-spans-", dir=os.environ.get("TMPDIR")) as tmp:
        root = Path(tmp)
        commands = {
            "native": ["-b", "native", "--run"],
            "cache": ["-b", "native", "--cache", "--run"],
            "C": ["--run"],
        }
        rng = random.Random(77)
        edits = 0
        for i in range(rounds):
            cases = [(m, s, spans) for m in modes for s in ("first", "again", "edit") for spans in (0, 1)]
            rng.shuffle(cases)
            for mode, state, spans in cases:
                edits += 1
                folder = root / f"{mode}-{state}-{spans}"
                if state == "first":
                    shutil.rmtree(folder, ignore_errors=True)
                fresh = not folder.exists()
                folder.mkdir(exist_ok=True)
                src = folder / "main.modal"
                env = dict(env0, TMPDIR=str(folder), MODAL_CACHE=str(folder / "cache"))
                exe = str(folder / "program")
                build = [MODAL, "-b", "native", "-o", exe, str(src)]
                cmd = [MODAL, *commands[mode], str(src)] if mode != "built" else [exe]
                if fresh or state == "edit":
                    if state == "edit" and fresh:
                        src.write_text(make(0))
                        run(build if mode == "built" else cmd, env)
                    src.write_text(make(edits if state == "edit" else 0))
                if mode == "built" and fresh or mode == "built" and state == "edit":
                    cost = run(build + (["--spans"] if spans else []), env)
                    if state != "again": # (that folder is built once: a single sample)
                        data.setdefault(("build", state, spans), []).append(dict(cost, written=0))
                    if state == "edit":
                        continue
                if fresh and state == "again":
                    run(cmd, env)
                if cold:
                    drop([Path(MODAL), ROOT / "std", folder])
                before = files(folder)
                r = run(cmd + (["--spans"] if spans and mode != "built" else []), env)
                after = files(folder)
                r["written"] = sum(v[0] for p, v in after.items() if before.get(p) != v)
                r["kept"] = sum(v[0] for p, v in after.items() if p != src)
                data.setdefault((mode, state, spans), []).append(r)
    return data


def report(name, data):
    print(f"\n## {name}\n")
    print("| mode | state | first byte ms p50 | total ms p50 | p95 | cpu ms | peak KB | faults | read B | written B | kept B |")
    print("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    keys = sorted({k[:2] for k in data}, key=lambda k: (k[0], ("first", "again", "edit").index(k[1])))
    for mode, state in keys:
        off, on = data.get((mode, state, 0), []), data.get((mode, state, 1), [])
        runs = off or on
        col = lambda key: p50([r.get(key, 0) for r in runs])
        said = lambda key: f"{p50([r[key] for r in on if key in r]):.0f}" if any(key in r for r in on) else "-"
        print(f"| {mode} | {state} | {col('first byte') / 1e6:.3f} | {col('total') / 1e6:.3f} "
              f"| {p95([r['total'] for r in runs]) / 1e6:.3f} | {statistics.mean(r['cpu'] for r in runs) / 1e6:.2f} "
              f"| {said('peak_kb')} | {col('faults'):.0f} | {said('read')} | {col('written'):.0f} | {col('kept'):.0f} |")
    names = ["process", "driver", "read", "parse", "check", "vm", "lower", "optimize", "emit", "cache", "cc", "load",
             "protect", "thread", "run", "publish", "exit"]
    used = [k for k in keys if data.get((*k, 1)) and "span check" in data[(*k, 1)][0]]
    print("\nExclusive time of each span, microseconds, p50 (p95):\n")
    print("| span | " + " | ".join(f"{m} {s}" for m, s in used) + " |")
    print("|---|" + "---:|" * len(used))
    for n in names:
        cells = []
        for k in used:
            v = [r.get("span " + n, 0) / 1e3 for r in data[(*k, 1)]]
            cells.append(f"{p50(v):.0f} ({p95(v):.0f})")
        print(f"| {n} | " + " | ".join(cells) + " |")


def versus(name, make, rounds, other):
    """Pairs of runs, one right after the other in random order: the median of their differences, and
    its 95% interval (by resampling). A difference of medians would carry the machine's slow drift."""
    env0 = {k: v for k, v in os.environ.items() if not k.startswith("MODAL_") and k != "CC"}
    rng = random.Random(78)
    rows = {}
    with TemporaryDirectory(prefix="modal-spans-", dir=os.environ.get("TMPDIR")) as tmp:
        sides = [("spans", (MODAL, []), (MODAL, ["--spans"]))]
        if other:
            sides.append((Path(other).name, (str(Path(other).resolve()), []), (MODAL, [])))
        for i in range(rounds + 1):
            for what, a, b in sides:
                for mode in ("native", "cache"):
                    for state in ("again", "edit") if mode == "cache" else ("again",):
                        got = [None, None]
                        for side in rng.sample((0, 1), 2):
                            exe, more = (a, b)[side]
                            folder = Path(tmp) / f"{what}-{mode}-{state}-{side}"
                            folder.mkdir(exist_ok=True)
                            src = folder / "main.modal"
                            if not i or state == "edit":
                                src.write_text(make(i if state == "edit" else 0))
                            env = dict(env0, TMPDIR=str(folder), MODAL_CACHE=str(folder / "cache"))
                            got[side] = run([exe, "-b", "native", *(["--cache"] if mode == "cache" else []), "--run", *more, str(src)], env)
                        if i: # (the first one fills the cache)
                            rows.setdefault((what, mode, state), []).append(got)
    print(f"\n## {name}: pairs\n")
    print("| what changes | mode | state | total ms before | after | difference us (95%) | first byte us (95%) |")
    print("|---|---|---|---:|---:|---:|---:|")
    for (what, mode, state), pairs in rows.items():
        cells = []
        for key in ("total", "first byte"):
            d = [(y[key] - x[key]) / 1e3 for x, y in pairs]
            again = sorted(p50(rng.choices(d, k=len(d))) for _ in range(1000))
            cells.append(f"{p50(d):+.0f} ({again[25]:+.0f} to {again[974]:+.0f})")
        before, after = (p50([p[s]["total"] for p in pairs]) / 1e6 for s in (0, 1))
        print(f"| {'--spans' if what == 'spans' else 'since ' + what} | {mode} | {state} | {before:.3f} | {after:.3f} | {cells[0]} | {cells[1]} |")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-n", type=int, default=51, help="runs of each case")
    parser.add_argument("--sizes", default="0,256,4096", help="functions in the program (0: hello)")
    parser.add_argument("--modes", default="native,cache,C,built")
    parser.add_argument("--cold", action="store_true", help="drop the files' pages from memory before each run")
    parser.add_argument("--versus", nargs="?", const="", help="only compare: what --spans costs and, given another modal, the two")
    args = parser.parse_args()
    if args.n < 1:
        parser.error("positive sample count required")
    for size in map(int, args.sizes.split(",")):
        name = "hello" if not size else f"{size} functions"
        make = hello if not size else lambda changed, size=size: many(size, changed)
        if args.versus is not None:
            versus(name, make, args.n, args.versus)
            continue
        report(name, measure(name, make, args.n, args.cold, args.modes.split(",")))


if __name__ == "__main__":
    main()
