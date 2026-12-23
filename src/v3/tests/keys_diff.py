#!/usr/bin/env python3
# keys_diff.py [--check] [-n EDITS] [-s SEED] [FILE...]: a result that was kept may be used again when what its job
# read is the same. Every program of the tree loses each of its lines in turn (the first 150), and is edited
# at random EDITS times (a token becomes another of the file, two lines change places, a line comes twice or
# goes, a function comes at the top), and compiled from nothing each
# time, and MODAL3_FACTS gives, of each function: what its job gave, the key of what it read, and what the
# check answered of its body. Of all the compiles of a program:
#   with the same key and the same answers, a function is the same. One that is not is a thing its job
#     read and nobody noted: the check fails.
#   with the same key and other answers, it is the check that read something the lowering did not: those
#     are counted, and are what the check has to note (docs/tear-arquitetura.md, step 6).
# It also says how many functions an edit makes again by the key, and how many came out different.
# With --check it is the job that checks a body, not the one that lowers a function (MODAL3_CHECKS): what it
# gave is what is known of each node and every message, so an edit that is refused counts as well.
# (from the root, after `make v3`)
import argparse, os, pathlib, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

a = argparse.ArgumentParser()
a.add_argument('-n', type=int, default=25)
a.add_argument('-s', type=int, default=1)
a.add_argument('-v', action='store_true')
a.add_argument('--check', action='store_true')
a.add_argument('files', nargs='*')
a = a.parse_args()
v3 = os.path.abspath(os.environ.get('V3', './modal3'))
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
TOKEN = re.compile(r'"(?:[^"\\\n]|\\.)*"|\w+|[-+*/%<>=!&|^]+')
KINDS = [re.compile(r'\d'), re.compile(r'[ui](8|16|32|64)$|int$|bool$'), re.compile(r'"'), re.compile(r'\w'),
         re.compile(r'.')]
FN = 'nobody_calls_this(a: u64): u64 { return a + 4242 }\n'


def edited(text, rng):
    lines = text.split('\n')
    how = rng.randrange(10)
    if how < 6:  # a token becomes another of its kind, from the file or near it
        spans = [m.span() for m in TOKEN.finditer(text)]
        at, end = rng.choice(spans)
        was = text[at:end]
        kind = next(k for k in KINDS if k.match(was))
        others = sorted({text[x:y] for x, y in spans if kind.match(text[x:y])} - {was})
        if kind is KINDS[0]:
            others = [str(int(was) + 1) if was.isdigit() else '7', '0', '3']
        elif kind is KINDS[1]:
            others = ['u8', 'u32', 'u64', 'i64']
        return text[:at] + rng.choice(others or [was]) + text[end:]
    i = rng.randrange(len(lines))
    if how == 6:
        j = min(len(lines) - 1, i + 1)
        lines[i], lines[j] = lines[j], lines[i]
    elif how == 7:
        lines.insert(i, lines[i])
    elif how == 8:
        del lines[i]
    else:
        lines.insert(0, rng.choice([FN, '-- a line', 'out := 3', 'late_error: error']))
    return '\n'.join(lines)


def facts(path):
    with tempfile.NamedTemporaryFile(suffix='.facts') as f:
        try:
            subprocess.run([v3, '--check' if a.check else '--emit-c', path],
                           env=dict(env, **{'MODAL3_CHECKS' if a.check else 'MODAL3_FACTS': f.name}), stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=5)
        except subprocess.TimeoutExpired:
            return []  # (an edit may ask the compiler for a very long run)
        return [tuple(l.split(' ', 3)) for l in open(f.name, errors='replace').read().split('\n')[:-1]]


def check(path):
    # (beside the program, as its imports are relative to it)
    text, rng = open(path).read(), random.Random(f'{a.s} {path}')
    fd, temp = tempfile.mkstemp(suffix='.modal', prefix='.keys_', dir=os.path.dirname(path))
    os.close(fd)
    try:
        open(temp, 'w').write(text)
        base = facts(temp)
        if not base:
            return None
        gave, by_key, wrong, unsaid = {}, {}, [], []
        keys0, gave0 = {f[1:3] for f in base}, {f[0] for f in base}
        ran = again = other = total = 0
        lines = text.split('\n')
        edits = [text] + ['\n'.join(lines[:i] + lines[i + 1:]) for i in range(min(len(lines), 150)) if lines[i].strip()]
        edits += [edited(text, rng) for _ in range(a.n)]
        for k, t in enumerate(edits):
            if k:
                open(temp, 'w').write(t)
            now = facts(temp) if k else base
            ran += bool(k and now)
            for res, key, ans, name in now:
                if k:
                    total += 1
                    again += (key, ans) not in keys0
                    other += res not in gave0
                was = gave.setdefault((key, ans), (res, t))
                if was[0] != res:
                    wrong.append((name, was[1], t))
                if by_key.setdefault(key, (ans, t))[0] != ans:
                    unsaid.append((name, by_key[key][1], t))
        return path, ran, total, again, other, wrong, unsaid
    finally:
        os.remove(temp)


def shown(x, y):
    x, y = x.split('\n'), y.split('\n')
    d = [i for i in range(min(len(x), len(y))) if x[i] != y[i]][:1]
    return f'{x[d[0]].strip()!r} / {y[d[0]].strip()!r}' if d else 'at the end'


files = a.files or [str(p) for d in ('examples', 'src/v3/tests/programs', 'src/v3/tests/jobs', 'src/v2/tests')
                    for p in sorted(pathlib.Path(d).rglob('*.modal')) if 'slow_ct' not in str(p) and p.name[0] != '.']
with ThreadPoolExecutor(4) as pool:
    done = [r for r in pool.map(check, files) if r]
ran, total, again, other = (sum(r[i] for r in done) for i in range(1, 5))
wrong = [(r[0], w) for r in done for w in r[5]]
unsaid = [(r[0], w) for r in done for w in r[6]]
print(f'{len(done)} programs, {ran} edits {"checked" if a.check else "that compile"}, {total} {"bodies" if a.check else "functions"}: {again} made again by the key, '
      f'{other} came out different')
print(f'{len(wrong)} the same by the key and different; {len(unsaid)} that only the check knows are different')
for title, l in ('READ AND NOT NOTED', wrong), ('of the check', unsaid if a.v else []):
    for path, (name, x, y) in l[:25]:
        print(f'  {title}: {path}: {name.split(" ", 1)[1]}: {shown(x, y)}')
sys.exit(len(wrong) != 0 or not ran)
