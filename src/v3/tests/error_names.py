#!/usr/bin/env python3
# error_names.py: an error is its name and the file it is written in, and the number a program carries for it
# is a hash of the two (sema/module.c). Here, that it is so:
#   300 files, each with an error of the same name: no two of them are equal, and each prints its name;
#   100000 errors in a file: as many names hash alike by chance, and each is still itself;
#   the same ones written in the opposite order, in another folder, in a file of another name: the code of
#   each function is what it was.
# (from the root, after `make v3`)
import os, subprocess, sys, tempfile

v3 = os.path.abspath(os.environ.get('V3', './modal3'))
env = dict(os.environ, MODAL_STD=os.path.abspath(os.environ.get('MODAL_STD', 'std')))
PRINT = 'print := import("std").io.print\n'
wrong = 0


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as f:
        f.write(text)


def run(at, name, *mode, facts=None):
    r = subprocess.run([v3, *mode, name], cwd=at, env=dict(env, **({'MODAL3_FACTS': facts} if facts else {})),
                       capture_output=True, text=True, timeout=60)
    return r.stdout if r.returncode == 0 else f'status {r.returncode}: {r.stderr[:300]}'


def same(what, got, want):
    global wrong
    wrong += got != want
    print(f'{what}: {"as it should be" if got == want else "WRONG"}')
    if got != want:
        a, b = got.split('\n'), want.split('\n')
        print('   ', next(((x, y) for x, y in zip(a, b) if x != y), (len(a), len(b))))


def many(n, order):
    calls = [f'part{p}' for p in range(0, n, 2000)]
    return (PRINT + ''.join(f'e{i}: error\n' for i in order) +
            ''.join(f'part{p}() {{\n' + ''.join(f'    print(e{i})\n' for i in range(p, min(n, p + 2000))) + '}\n'
                    for p in range(0, n, 2000)) +
            'main() {\n' + ''.join(f'    {c}()\n' for c in calls) + '}\n')


with tempfile.TemporaryDirectory() as d:
    n = 300
    for i in range(n):
        write(f'{d}/files/m{i}.modal', f'bad: error\nown{i}: error\nf(a: u64): u64, error {{\n'
              f'    if a == 1 {{ return bad }}\n    if a == 2 {{ return own{i} }}\n    return a\n}}\n')
    write(f'{d}/files/main.modal', PRINT + ''.join(f'm{i} := import("./m{i}.modal")\n' for i in range(n)) +
          'is(a: error, b: error): u64 {\n    if a == b { return 1 }\n    return 0\n}\n'
          'main() {\n    u64 equal\n' +
          ''.join(f'    x{i}, e{i} := m{i}.f(1)\n    y{i}, o{i} := m{i}.f(2)\n    print(e{i}, o{i}, x{i} + y{i})\n'
                  for i in range(n)) +
          ''.join(f'    equal = equal + is(e{i}, e{k}) + is(o{i}, o{k}) + is(e{i}, o{k})\n'
                  for i in range(n) for k in (i - 1, i - 256, i // 2) if 0 <= k < i) +
          ''.join(f'    equal = equal + is(e{i}, m{i}.bad) * 1000\n' for i in range(n)) + '    print(equal)\n}\n')
    want = ''.join(f'bad own{i} 0\n' for i in range(n)) + f'{n * 1000}\n'
    same(f'{n} files', run(f'{d}/files', 'main.modal', '--run'), want)

    n = 100000
    write(f'{d}/one/a.modal', many(n, range(n)))
    write(f'{d}/another/folder/b.modal', many(n, reversed(range(n))))
    want = ''.join(f'e{i}\n' for i in range(n))
    facts = []
    for at, name in ((f'{d}/one', 'a.modal'), (f'{d}/another/folder', 'b.modal')):
        same(f'{n} errors, {name}', run(at, name, '--run', facts=f'{d}/facts'), want)
        # (whose it is has the path of the file: what the code is does not, but for the functions it names)
        lines = [l.split() for l in open(f'{d}/facts')]
        facts.append('\n'.join(sorted(f'{l[4]} {l[0]}' for l in lines if l[4] != 'main')))
    same('the code of their functions', facts[1], facts[0])
sys.exit(wrong != 0)
