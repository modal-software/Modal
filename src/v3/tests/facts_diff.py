#!/usr/bin/env python3
# facts_diff.py [FILE...]: what the job of a function gives (its code, its messages, the names of what it
# uses) does not change when the edit is elsewhere. Every program of the tree is edited three ways, and
# MODAL3_FACTS says the hash of each function before and after:
#   a line at the top; a function nobody calls at the top; the same function at the end; an error nobody
#   returns at the top; a file with one more error, imported before the others.
# One kind of function may change, and says so: one that has its own place in a text of the program
# (`site`), when lines move.
# (from the root, after `make v3`)
import collections, os, pathlib, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

v3 = os.path.abspath(os.environ.get('V3', './modal3'))
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
FN = 'nobody_calls_this(a: u64): u64 { return a + 4242 }\n'
BESIDE = '.facts_beside.modal'
EDITS = {
    'a line at the top': (('site',), lambda s: '-- a line\n' + s),
    'a function at the top': (('site',), lambda s: FN + s),
    'a function at the end': ((), lambda s: s.rstrip('\n') + '\n' + FN),
    'an error at the top': (('site',), lambda s: 'nobody_returns_this: error\n' + s),
    'a file imported first': (('site',), lambda s: f'nobody_asks_this := import("./{BESIDE[:-6]}")\n' + s),
}


def facts(path):
    with tempfile.NamedTemporaryFile(suffix='.facts') as f:
        subprocess.run([v3, '--emit-c', path], env=dict(env, MODAL3_FACTS=f.name), stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, timeout=30)
        # (the hash of what it gave, and whose it is: what it read is keys_diff.py's)
        return collections.Counter(re.sub(r'^(\w+) \w+ \w+', r'\1', l) for l in open(f.name, errors='replace').read().split('\n')[:-1])


def check(path):
    # (edited in its place, as its imports are relative to it, under another name: written beside it)
    text = open(path).read()
    here = os.path.dirname(path)
    fd, temp = tempfile.mkstemp(suffix='.modal', prefix='.facts_', dir=here)
    os.close(fd)
    try:
        open(temp, 'w').write(text)
        base = facts(temp)
        if not base:
            return None
        out = {}
        for name, (_, edit) in EDITS.items():
            open(temp, 'w').write(edit(text))
            now = facts(temp)
            out[name] = (sum(base.values()), list((now - base).elements()) if now else ['(refused)'])
        return path, out
    finally:
        os.remove(temp)


if len(sys.argv) > 1:
    files = sys.argv[1:]
else:
    files = [str(p) for d in ('examples', 'src/v3/tests/programs', 'src/v3/tests/jobs', 'src/v2/tests')
             for p in sorted(pathlib.Path(d).rglob('*.modal')) if 'slow_ct' not in str(p) and p.name[0] != '.']
beside = {os.path.join(os.path.dirname(f), BESIDE) for f in files}
try:
    for b in beside:
        open(b, 'w').write('nobody_returns_this_either: error\n')
    with ThreadPoolExecutor(4) as pool:
        done = [r for r in pool.map(check, files) if r]
finally:
    for b in beside:
        os.remove(b)
wrong = 0
for name, (may, _) in EDITS.items():
    total = sum(o[name][0] for _, o in done)
    changed = [(p, c.split(' ')) for p, o in done for c in o[name][1]]
    bad = [(p, c) for p, c in changed if not set(c[3:]) & set(may)]
    wrong += len(bad)
    print(f'{name}: {len(done)} programs, {total} functions, {len(changed)} changed, {len(bad)} with no right to')
    if bad:
        print('   ', ', '.join(f'{os.path.basename(p)}:{" ".join(c[2:])}' for p, c in bad[:12]))
sys.exit(wrong != 0 or not done)
