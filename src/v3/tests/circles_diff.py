#!/usr/bin/env python3
# circles_diff.py [PROGRAMS] [SEED]: the functions whose result nobody wrote, against a model of its own.
# Programs of functions that name one another, some with the result's type written and some without, in one
# file or in several that import each other. The rule (docs/tear-study.md §7): when a function with nothing
# written comes back to itself through others with nothing written, it is an error; one type written in the
# circle is enough. For each program the model says how many circles there are, and:
#   - v3 refuses it, with one error for each circle and no other, or runs it;
#   - some are methods: `self.f(k)` names one, `made().f(k)` only may, as what is before the dot does not say
#     its type. A circle that goes by one of these is refused too, but where the type is asked for;
#   - what it prints is what it prints with every type written;
#   - the functions in another order, and 1 or 4 workers in a drawn order, change nothing of that;
#   - writing what each message suggests leaves a program that compiles.
# (from the root, after `make v3`)
import os, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

v3 = os.path.abspath(os.environ.get('V3', './modal3'))
programs = int(sys.argv[1]) if len(sys.argv) > 1 else 150
seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
env.pop('TEAR_JITTER', None)


def made(rng):
    n, files, methods = rng.randint(2, 9), rng.choice([1, 1, 2, 3]), rng.choice([0, 0, .5, .8])
    fns = []
    for i in range(n):
        to = [rng.randrange(n) for _ in range(rng.choice([0, 1, 1, 2]))]
        # the type that decides: a base value of it, whatever is called; every call goes down by one
        fns.append(dict(name=f'f{i}', file=rng.randrange(files), to=to, written=rng.random() < .35, add=rng.randint(1, 9),
                        method=rng.random() < methods))
    return fns, files


def said(a, b):  # does the call of b in a say which it is?
    return not b['method'] or (a['method'] and a['file'] == b['file'])


def circles(fns, sure=True):
    free = [i for i, f in enumerate(fns) if not f['written']]
    fns = [dict(f, to=[t for t in f['to'] if not sure or said(f, fns[t])]) for f in fns]
    def reach(a):
        seen, todo = set(), [t for t in fns[a]['to'] if t in free]
        while todo:
            x = todo.pop()
            if x not in seen:
                seen.add(x)
                todo += [t for t in fns[x]['to'] if t in free]
        return seen
    r = {i: reach(i) for i in free}
    return {frozenset(j for j in free if j == i or (j in r[i] and i in r[j])) for i in free if i in r[i]}


def name(fns, k, i, by_self=False):  # as file k writes it
    f = fns[i]
    if f['method'] and by_self and f['file'] == k:
        return f'self.{f["name"]}'
    return ('' if f['file'] == k else f'm{f["file"]}.') + ('made().' if f['method'] else '') + f['name']


def text(fns, files, order, all_written=False, suggested=()):
    out = []
    for k in range(files):
        s = 'print := import("std").io.print\n' if k == 0 else ''
        s += ''.join(f'm{j} := import("./{"main" if j == 0 else f"m{j}"}")\n' for j in range(files) if j != k)
        lines = {True: '', False: ''}
        for i in order:
            f = fns[i]
            if f['file'] != k:
                continue
            value = ' + '.join(['k * %d' % f['add']] + [name(fns, k, t, f['method']) + '(k - 1)' for t in f['to']])
            body = f'if k {{ 0: {f["add"]}, _: {value} }}' if f['to'] else f'k + {f["add"]}'
            w = f['written'] or all_written or f['name'] in suggested
            me = 'self, ' if f['method'] else ''
            lines[f['method']] += (f'u64 {f["name"]}({me}u64 k): {body}\n' if w else
                                   f'{f["name"]} := ({me.replace(",", f": p{k},")}k: u64): {body}\n')
        if lines[True]:
            lines[True] = f'p{k}: struct {{\n    u64 v\n{lines[True]}}}\np{k} made() {{ return p{k}{{ v: 1 }} }}\n'
        s += lines[True] + lines[False] if order[0] % 2 else lines[False] + lines[True]
        if k == 0:
            s += 'main() {\n' + ''.join(f'    print({name(fns, 0, i)}(3))\n' for i in range(len(fns))) + '}\n'
        out.append(s)
    return out


def run(srcs, jobs, jitter=None):
    with tempfile.TemporaryDirectory(prefix='circles.') as d:
        for k, s in enumerate(srcs):
            open(f'{d}/{"main" if k == 0 else f"m{k}"}.modal', 'w').write(s)
        e = dict(env, MODAL_JOBS=str(jobs), **({'TEAR_JITTER': str(jitter)} if jitter else {}))
        r = subprocess.run([v3, '--run', f'{d}/main.modal'], env=e, capture_output=True, text=True, timeout=20)
        errors = [l for l in r.stderr.splitlines() if l.startswith('error')]
        return r.returncode, r.stdout, sorted(re.sub(r'^error \[.*/(\w+)\.modal:\d+:\d+\]', r'\1', l) for l in errors)


def check(k):
    rng = random.Random(f'{seed} {k}')
    fns, files = made(rng)
    order = list(range(len(fns)))
    want, asked = circles(fns), circles(fns, False)
    srcs = text(fns, files, order)
    first = run(srcs, 1)
    bad = []
    found = [l for l in first[2] if 'depends on itself' in l]
    if len(found) != len(want):
        bad.append(f'{len(want)} circles, but {first[2][:3]}')
    if asked and not first[2]:
        bad.append('a circle that nobody saw')
    if [l for l in first[2] if l not in found and 'is not known here' not in l] or (first[2] and not asked):
        bad.append(f'other errors: {first[2][:3]}')
    whole = run(text(fns, files, order, True), 1)
    if whole[0] or (not asked and first[1] != whole[1]):
        bad.append(f'prints {first[1]!r}, and with every type {whole[1]!r} {whole[2][:2]}')
    if run(srcs, 4, 3) != first:
        bad.append('another answer with 4 workers')
    rng.shuffle(order)
    other = run(text(fns, files, order), 4, 5)
    if (other[0], other[1], len([l for l in other[2] if 'depends on' in l])) != (first[0], first[1], len(found)):
        bad.append(f'another answer in another order: {other[2][:2]}')
    if want:
        words = re.findall(r'as in `(\S+) (\w+)\(', ' '.join(found))
        if [t for t, _ in words if t != 'u64']:
            bad.append(f'suggests {words}')
        again = run(text(fns, files, order, suggested={n for _, n in words}), 1)
        # (a circle may hold a smaller one, that the first type written does not open)
        left = [dict(f, written=f['written'] or f['name'] in {n for _, n in words}) for f in fns]
        if bool(again[2]) != bool(circles(left, False)):
            bad.append(f'what is suggested does not compile: {again[2][:2]}')
    return len(want), bool(asked) and not want, any(f['method'] for f in fns), bad, srcs


with ThreadPoolExecutor(4) as pool:
    done = list(pool.map(check, range(programs)))
wrong = [(b, s) for *_, b, s in done if b]
print(f'{programs} programs ({sum(d[2] for d in done)} with methods): {sum(d[0] > 0 for d in done)} with a circle '
      f'({sum(d[0] for d in done)}), {sum(d[1] for d in done)} with one that only the types say; {len(wrong)} wrong')
for b, s in wrong[:3]:
    print('  ' + '; '.join(b)[:400] + '\n' + '\n--\n'.join(s))
sys.exit(len(wrong) != 0)
