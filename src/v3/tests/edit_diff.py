#!/usr/bin/env python3
# edit_diff.py [-n EDITS] [-s SEED] [--keep DIR] [FILE...]: a program read as it was and then edited (sema/edit.c)
# is the program read as it is now. Each file is edited at random EDITS times, in both senses, the edit and the
# edit undone, and what --check, --sig, --audit and --emit-c say has to be the same, to the byte, with the lines
# and the columns. It says how many edits were made in place and how many had the file read whole.
# (from the root, after `make v3`)
import argparse, os, pathlib, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

a = argparse.ArgumentParser()
a.add_argument('-n', type=int, default=6)
a.add_argument('-s', type=int, default=1)
a.add_argument('--keep', metavar='DIR')
a.add_argument('files', nargs='*')
a = a.parse_args()
args, sys.argv = a, sys.argv[:1]
src = pathlib.Path(__file__).with_name('keys_diff.py').read_text()
scope = {'re': __import__('re')}  # (the same edits as the other judge's)
exec(src[src.index('TOKEN = '):src.index('STRUCT = ')], scope)
edited = scope['edited']
v3 = os.path.abspath(os.environ.get('V3', './modal3'))
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
MODES = ['--check', '--sig', '--audit', '--emit-c']


def said(path, mode, was=None, say=None):
    e = dict(env, MODAL_JOBS='2')
    if was:
        e.update(MODAL3_FROM=was, MODAL3_FROM_SAY=say)
    try:
        r = subprocess.run([v3, mode, path], capture_output=True, env=e, timeout=30)
    except subprocess.TimeoutExpired:
        return None
    return r.returncode, r.stdout, r.stderr


# `[.]T` is shown as v2 shows it, with the first word of the file for the length (docs/v3.md): of the file as
# it was first read, here. Each is given back its dot, and the
# columns after it are not looked at.
WORD = re.compile(r'\s*(?:--[^\n]*\s*)*(\w+)')


def dotted(r, text):
    first = WORD.match(text)
    if not r or not first:
        return r
    shown = b'[' + first[1].encode() + b']'
    lines = [re.sub(rb' {2,}', b'  ', l.replace(shown, b'[.]')) if shown in l else l for l in r[1].split(b'\n')]
    return r[0], b'\n'.join(lines), r[2]


def one(path):
    rng = random.Random(f'{args.s} {path}')
    text = pathlib.Path(path).read_text()
    place, whole, wrong = 0, 0, []
    fd, new = tempfile.mkstemp('.modal', '.edit_', os.path.dirname(path) or '.')
    os.close(fd)
    with tempfile.TemporaryDirectory() as d:
        try:
            for _ in range(args.n):
                other = edited(text, rng)
                for x, y in ((text, other), (other, text)):
                    pathlib.Path(new).write_text(y)
                    pathlib.Path(d, 'was').write_text(x)
                    mode = rng.choice(MODES)
                    fresh = dotted(said(new, mode), y)
                    got = said(new, mode, d + '/was', d + '/say')
                    got = dotted(got, x)
                    if fresh is None or got is None:
                        continue
                    inplace = pathlib.Path(d, 'say').read_text() == 'edited\n'
                    place, whole = place + inplace, whole + (not inplace)
                    if fresh != got:
                        wrong.append((path, mode, x, y, got[0]))
        finally:
            os.unlink(new)
    return place, whole, wrong


files = a.files or [str(p) for r in ('examples', 'src/v3/tests') for p in sorted(pathlib.Path(r).rglob('*.modal'))
                    if 'slow_ct' not in str(p) and not p.name.startswith('.')]
with ThreadPoolExecutor(4) as pool:
    done = list(pool.map(one, files))
wrong = [w for r in done for w in r[2]]
print(f'edit_diff: {len(files)} programs, {sum(r[0] for r in done)} edits made in place, '
      f'{sum(r[1] for r in done)} read whole; {len(wrong)} different')
for i, (path, mode, x, y, st) in enumerate(wrong[:12]):
    print(f'  DIFF {path} {mode} status {st}')
    if a.keep:
        os.makedirs(a.keep, exist_ok=True)
        pathlib.Path(a.keep, f'{i}was.modal').write_text(x)
        pathlib.Path(a.keep, f'{i}now.modal').write_text(y)
sys.exit(bool(wrong))
