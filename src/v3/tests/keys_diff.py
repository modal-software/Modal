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
# A file that a main.modal imports is edited too, and main.modal compiled.
# With --check it is the job that checks a body, not the one that lowers a function (MODAL3_CHECKS): what it
# gave is what is known of each node, every message and what it left for after the bodies, so an edit that is
# refused counts as well. Here what is kept are the questions a body asked, and they are asked again as they
# would be to use a kept check (MODAL3_ASK): those of the program in the edited one, and those of the edited one
# in the program, which is the edit undone. A body with the same text and the same answers has to be given the
# same; one that is not asked something it did not note.
# (from the root, after `make v3`)
import argparse, os, pathlib, random, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

a = argparse.ArgumentParser()
a.add_argument('-n', type=int, default=25)
a.add_argument('-s', type=int, default=1)
a.add_argument('-v', action='store_true')
a.add_argument('--check', action='store_true')
a.add_argument('--keep', metavar='DIR', help='write there the two texts of each miss')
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


STRUCT = re.compile(r'^(\w+): struct\b', re.M)


def edits_of(text, rng):  # each line taken out, each struct where another is named, and a.n at random
    lines = text.split('\n')
    out = ['\n'.join(lines[:i] + lines[i + 1:]) for i in range(min(len(lines), 150)) if lines[i].strip()]
    names = STRUCT.findall(text)
    swaps = [text[:m.start()] + other + text[m.end():] for m in re.finditer(r'\b\w+\b(?!:)', text) if m.group() in names
             for other in names if other != m.group()]
    return out + rng.sample(swaps, min(len(swaps), 40)) + [edited(text, rng) for _ in range(a.n)]


fell = []


def ended(path, run):  # (a program that is refused ends by itself: a signal is the compiler's)
    if run.returncode < 0:
        fell.append(f'{path}: signal {-run.returncode}')
        if a.keep:
            os.makedirs(a.keep, exist_ok=True)
            shutil.copy(path, f'{a.keep}/fell{len(fell)}.modal')


def facts(path):
    with tempfile.NamedTemporaryFile(suffix='.facts') as f:
        try:
            ended(path, subprocess.run([v3, '--emit-c', path], env=dict(env, MODAL3_FACTS=f.name),
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5))
        except subprocess.TimeoutExpired:
            return []  # (an edit may ask the compiler for a very long run)
        return [tuple(l.split(' ', 3)) for l in open(f.name, errors='replace').read().split('\n')[:-1]]


def check(path):
    path, root = path if isinstance(path, tuple) else (path, None)
    text, rng = open(path).read(), random.Random(f'{a.s} {path}')
    away = None
    if root:  # a file that others import: a copy of the program, where that one is edited and `root` compiled
        away = tempfile.mkdtemp(prefix='keys_')
        shutil.copytree(os.path.dirname(root), away, dirs_exist_ok=True, ignore=shutil.ignore_patterns('.keys_*'))
        temp, root = (os.path.join(away, os.path.relpath(p, os.path.dirname(root))) for p in (path, root))
    else:  # (beside the program, as its imports are relative to it)
        fd, temp = tempfile.mkstemp(suffix='.modal', prefix='.keys_', dir=os.path.dirname(path))
        os.close(fd)
        root = temp
    try:
        open(temp, 'w').write(text)
        base = facts(root)
        if not base:
            return None
        gave, by_key, wrong, unsaid = {}, {}, [], []
        keys0, gave0 = {f[1:3] for f in base}, {f[0] for f in base}
        ran = again = other = total = 0
        edits = [text] + edits_of(text, rng)
        for k, t in enumerate(edits):
            if k:
                open(temp, 'w').write(t)
            now = facts(root) if k else base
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
        shutil.rmtree(away) if away else os.remove(temp)


def compiled(root, out, ask=None):
    open(out, 'w').close()
    e = dict(env, MODAL3_CHECKS=out, **({'MODAL3_ASK': ask} if ask else {}))
    try:
        ended(root, subprocess.run([v3, '--check', root], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                   timeout=5))
    except subprocess.TimeoutExpired:
        return [], []
    lines = [l.split('\t') for l in open(out, errors='replace').read().split('\n')[:-1]]
    return [l for l in lines if l[0] != '?'], [l[1:] for l in lines if l[0] == '?']


def check_asks(path):
    path, root = path if isinstance(path, tuple) else (path, path)
    text, rng = open(path).read(), random.Random(f'{a.s} {path}')
    # (a copy of the program: what it imports is relative to it, and may be above it)
    away = tempfile.mkdtemp(prefix='keys_')
    try:
        top = os.path.abspath(os.path.dirname(root)) # (as mkstemp gives it)
        path, root = os.path.abspath(path), os.path.abspath(root)
        fd, temp = None, None
        if path == root:
            fd, temp = tempfile.mkstemp(suffix='.modal', prefix='.keys_', dir=top)
            os.close(fd)
            root = temp
        else:
            shutil.copytree(top, away + '/p', ignore=shutil.ignore_patterns('.keys_*'))
            temp, root = (os.path.join(away, 'p', os.path.relpath(p, top)) for p in (path, root))
        one, two, back = away + '/one', away + '/two', away + '/back'
        open(temp, 'w').write(text)
        base, _ = compiled(root, one)
        if not base:
            return None
        gave0 = {(l[2].rsplit(' ', 1)[0], l[0]) for l in base}
        wrong, ran, again, other, total, never = [], 0, 0, 0, 0, 0
        edits = edits_of(text, rng)
        for t in edits:
            open(temp, 'w').write(t)
            now, asked = compiled(root, two, one)
            if not now:
                continue
            ran += 1
            total += len(now)
            other += sum((l[2].rsplit(' ', 1)[0], l[0]) not in gave0 for l in now)
            again += len(now) - sum(key == here for _, key, here, _, _ in asked)
            never += sum(key == 'never' for _, key, *_ in asked)
            wrong += [('', name, text, t) for gave, key, here, gives, name in asked if key == here and gave != gives]
            open(temp, 'w').write(text)
            wrong += [('undone: ', name, text, t) for gave, key, here, gives, name in compiled(root, back, two)[1]
                      if key == here and gave != gives]
        return path, ran, total, again, other, [(u + n + ' ', x, y) for u, n, x, y in wrong], [], never
    finally:
        shutil.rmtree(away)
        if temp and os.path.dirname(temp) == top:
            os.remove(temp)


def shown(x, y):
    x, y = x.split('\n'), y.split('\n')
    d = [i for i in range(min(len(x), len(y))) if x[i] != y[i]][:1]
    return f'{x[d[0]].strip()!r} / {y[d[0]].strip()!r}' if d else 'at the end'


files = a.files or [str(p) for d in ('examples', 'src/v3/tests/programs', 'src/v3/tests/jobs', 'src/v2/tests')
                    for p in sorted(pathlib.Path(d).rglob('*.modal')) if 'slow_ct' not in str(p) and p.name[0] != '.']
# (the files beside a main.modal, edited each in turn while main.modal is compiled)
for root in [f for f in files if f.endswith('/main.modal') and f != 'examples/main.modal']:
    near = [str(p) for p in sorted(pathlib.Path(root).parent.rglob('*.modal')) if p.name[0] != '.' and str(p) != root]
    files += [(p, root) for p in near[:12]]
with ThreadPoolExecutor(4) as pool:
    done = [r for r in pool.map(check_asks if a.check else check, files) if r]
ran, total, again, other = (sum(r[i] for r in done) for i in range(1, 5))
wrong = [(r[0], w) for r in done for w in r[5]]
unsaid = [(r[0], w) for r in done for w in r[6]]
what = ('checked', 'bodies') if a.check else ('that compile', 'functions')
print(f'{len(done)} programs, {ran} edits {what[0]}, {total} {what[1]}: {again} made again by the key, '
      f'{other} came out different')
print(f'{len(wrong)} the same by the key and different; ' +
      (f'{sum(r[7] for r in done)} asked something that has no name to ask it by again' if a.check else
       f'{len(unsaid)} that only the check knows are different'))
for i, (path, (_, x, y)) in enumerate(wrong[:25] if a.keep else []):
    os.makedirs(a.keep, exist_ok=True)
    for turn, text in ('a', x), ('b', y):
        open(f'{a.keep}/{i}{turn}.modal', 'w').write(text)
for title, l in ('READ AND NOT NOTED', wrong), ('of the check', unsaid if a.v else []):
    for path, (name, x, y) in l[:25]:
        print(f'  {title}: {path}: {name if a.check else name.split(" ", 1)[1]}: {shown(x, y)}')
for f in fell[:10]:
    print(f'  THE COMPILER FELL: {f}')
sys.exit(len(wrong) != 0 or not ran or len(fell) != 0)
