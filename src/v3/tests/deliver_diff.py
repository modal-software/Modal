#!/usr/bin/env python3
# deliver_diff.py: the executable (--out) and the kept program (--run --keep), against --run.
#   python3 src/v3/tests/deliver_diff.py MODAL3 [FILE.modal ...]      (no file: every program there is)
#
# Of each program: its file writes and ends as --run does (what the compile wrote is of the compile), it is
# the same file with 1, 3 and 8 workers, and nothing is asked of the system that a program with no libc
# would not have. And of --keep: it serves again only while nothing it was made of is another.
import concurrent.futures as cf, glob, os, shutil, subprocess, sys, tempfile, time

ME = os.path.abspath(sys.argv[1])
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
os.environ.setdefault("MODAL_STD", os.path.join(ROOT, "std"))
TMP = tempfile.mkdtemp(prefix="deliver_")
bad = []


def run(*c, cwd=None, **env):
    try:
        r = subprocess.run(c, stdin=subprocess.DEVNULL, capture_output=True, timeout=20, cwd=cwd,
                           env={**os.environ, **env})
    except subprocess.TimeoutExpired:
        return b"", b"too long", None
    return r.stdout, r.stderr, 1 if r.returncode < 0 else r.returncode


def one(job):
    i, f = job
    out = f"{TMP}/{i}"
    said, err, status = run(ME, "--out", out, f, MODAL_JOBS="1")
    if status is None:
        bad.append((f, "too long to compile"))
        return "too long"
    if status:
        if os.path.exists(out):
            bad.append((f, "a file of a program that was refused"))
        return "refused" if b"error [" in err else "unsupported"
    first = open(out, "rb").read()
    for jobs in "38":
        run(ME, "--out", out + "j", f, MODAL_JOBS=jobs)
        if open(out + "j", "rb").read() != first:
            bad.append((f, f"another file with {jobs} workers"))
    a, b, c = run(ME, "--run", f), run(out), run(ME, "--run", "--keep", out + "k", f)
    if a != c:  # (its file has all the code: a program that asks nothing of the system ran while --out made it)
        bad.append((f, f"kept: {a[2]} {c[2]} | {a[0][-60:]} {c[0][-60:]} | {a[1][-90:]} {c[1][-90:]}"))
    if not a[0].startswith(said) or (a[0][len(said):], a[1], a[2]) != b:
        bad.append((f, f"{a[2]} {b[2]} | {a[0][-60:]} {b[0][-60:]} | {a[1][-90:]} {b[1][-90:]}"))
    [os.unlink(out + e) for e in ("", "j", "k")]
    return "same"


def expect(what, got, want):
    if got != want:
        bad.append((what, f"{got} and not {want}"))


# ---- --keep -------------------------------------------------------------------------------------


def keep():
    d = f"{TMP}/keep"
    os.mkdir(d)
    put = lambda name, text: open(f"{d}/{name}", "w").write(text)
    put("main.modal", 'print := import("std").io.print\nn := import("./n").n\n'
        "say(v: u8): u8 {\n    print(\"compiling\", v)\n    return v\n}\n"
        "k := say(3)\nmain(): u8 {\n    print(n + k)\n    return n\n}\n")
    put("n.modal", "u8 n = 5\n")
    k = f"{d}/kept"

    def go(who=ME, path="main.modal", cwd=d, at=k, more=(), **env):
        return run(who, "--run", "--keep", at, *more, path, cwd=cwd, **env)

    def served(what, want, **how):  # what it says, and whether the file is the one that was there
        was = os.stat(k).st_ino if os.path.exists(k) else 0
        said = go(**how)
        return expect(what, (said, os.path.exists(k) and os.stat(k).st_ino == was), want)

    settle = lambda: time.sleep(0.05)  # (a file this new is not noted: keep.c)
    settle()
    plain = run(ME, "--run", "main.modal", cwd=d)
    expect("a program that writes while it is compiled", (b"compiling" in plain[0], plain[2]), (True, 5))
    served("the first time", (plain, False))
    served("nothing changed", (plain, True))
    served("another number of workers", (plain, True), MODAL_JOBS="1")
    put("n.modal", "u8 n = 6\n"), settle()
    now = run(ME, "--run", "main.modal", cwd=d)
    expect("the change is seen", now[2], 6)
    served("a file it imports changed", (now, False))
    served("and then nothing", (now, True))
    os.utime(f"{d}/n.modal"), settle()
    served("a file written again as it was", (now, False))
    put("build.modal", "stack := 100000\n"), settle()
    served("a build.modal that was not there", (now, False))
    served("and then nothing (build.modal)", (now, True))
    os.unlink(f"{d}/build.modal")
    served("a build.modal that is there no more", (now, False))
    other = f"{d}/other"
    os.mkdir(other), shutil.copy(f"{d}/main.modal", other)
    open(f"{other}/n.modal", "w").write("u8 n = 9\n"), settle()
    served("the same words from another folder", (run(ME, "--run", "main.modal", cwd=other), False), cwd=other)
    served("back", (now, False))
    served("the program by another path", (now, False), path="./main.modal")
    served("back again", (now, False))
    shutil.copytree(os.environ["MODAL_STD"], f"{d}/std"), settle()
    served("another std", (now, False), MODAL_STD=f"{d}/std")
    served("back from it", (now, False))
    shutil.copy(ME, f"{d}/modal3"), settle()
    served("another compiler", (now, False), who=f"{d}/modal3")
    served("back to this one", (now, False))
    served("no folding", (now, False), more=["--no-fold"])
    served("back to folding", (now, False))
    go()
    whole = open(k, "rb").read()
    for cut in (1, 16, 24, 200, len(whole) - 100):  # not all of the note
        open(k, "wb").write(whole[:-cut])
        expect(f"a kept file without its last {cut} bytes", go()[1:], (
            f"modal3: '{k}' is not a program that --keep wrote: it is not written over\n".encode(), 70))
        expect("it is as it was", open(k, "rb").read() == whole[:-cut], True)
    os.unlink(k)
    put("n.modal", "u8 n = \n"), settle()
    expect("a program with an error", (go()[2], os.path.exists(k)), (1, False))
    put("n.modal", "u8 n = 7\n"), settle()
    for name in ("main.modal", "n.modal"):
        text = open(f"{d}/{name}", "rb").read()
        for how in (("--run", "--keep"), ("--out",)):
            expect(f"{how} over {name}", (run(ME, *how, name, "main.modal", cwd=d)[2], open(f"{d}/{name}", "rb").read()),
                   (70, text))
    expect("a folder", run(ME, "--out", d, "main.modal", cwd=d)[2], 70)
    expect("a folder that is not there", run(ME, "--out", f"{d}/no/x", "main.modal", cwd=d)[2], 70)
    os.symlink("/dev/full", f"{d}/full")
    expect("a device", run(ME, "--out", f"{d}/full", "main.modal", cwd=d)[2], 70)
    expect("--keep without --run", run(ME, "--keep", k, "main.modal", cwd=d)[2] in (64, 1, 2), True)
    for i in range(40):  # written again at once, as big as it was: the clock of files may say the same
        put("n.modal", f"u8 n = {i % 10}\n")
        expect("a file written again at once", go()[2], i % 10)
    left = [n for n in os.listdir(d) if n.endswith(".new")]
    expect("nothing left beside it", left, [])
    # What runs while --out makes the file does not know of a small stack.
    put("deep.modal", "u64 n = 500\ndown(k: u64): u64 {\n    [512]u64 room\n    room[n - k] = k\n"
        "    if k == 0 { return 0 }\n    return down(k - 1) + room[n - k]\n}\nmain(): u8 {\n    return u8(down(n) / 1000)\n}\n")
    for text, status in (("", 125), ("stack := 100000\n", 1)):
        put("build.modal", text)
        run(ME, "--out", f"{d}/deep", "deep.modal", cwd=d)
        expect("a small stack", (run(ME, "--run", "deep.modal", cwd=d)[2], run(f"{d}/deep")[2]), (status, status))
    # A stop: said by the kept program as by the other.
    put("stop.modal", 'u64 z = 0\nmain(): u8 {\n    z = 0\n    return u8(4 / z)\n}\n'), settle()
    want = run(ME, "--run", "stop.modal", cwd=d)
    expect("a stop", (want[2], go(path="stop.modal", at=f"{d}/s"), go(path="stop.modal", at=f"{d}/s")), (1, want, want))


files = sys.argv[2:]
if not files:
    for d in ("examples", "src/v3/tests/programs", "src/v3/tests/jobs", "experiments/shuttle"):
        files += sorted(glob.glob(f"{ROOT}/{d}/**/*.modal", recursive=True))
    # (slow_ct is a compile that does not end)
    files = [os.path.relpath(f, ROOT) for f in files if "/slow_ct/" not in f]
    os.chdir(ROOT)
try:
    count = {}
    with cf.ThreadPoolExecutor(4) as pool:
        for r in pool.map(one, enumerate(files)):
            count[r] = count.get(r, 0) + 1
    keep()
finally:
    shutil.rmtree(TMP, ignore_errors=True)
print(count, len(bad), "different")
for what, how in bad[:30]:
    print(" ", what, "|", how)
sys.exit(1 if bad else 0)
