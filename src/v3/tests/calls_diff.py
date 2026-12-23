# calls_diff.py REF [PROGRAMS] [SEED]: programs made at random with many functions of different kinds,
# in several files, that call one another: some print to an `out` of their file, some fork, stop, fail,
# take a function or are made once per type. Which ones a worker lowers one after the other is different
# at each run, and nothing of one may be seen in the next: the C that v3 writes with 1 worker, and with 4
# in drawn orders (TEAR_JITTER), is what the binary REF writes with 1.
#   V3=./modal3 python3 src/v3/tests/calls_diff.py ./modal3 300
# (from the root, after `make modal3`; the programs that differ are kept, and named)
import os, random, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ref = os.path.abspath(sys.argv[1])
v3 = os.path.abspath(os.environ.get('V3', './modal3'))
programs = int(sys.argv[2]) if len(sys.argv) > 2 else 300
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
env.pop('TEAR_JITTER', None)  # (REF is to draw nothing)
folder = tempfile.mkdtemp(prefix='calls_diff.')

HEAD = '''print := import("std").io.print
panic := import("std").panic
type := import("std").type
two: struct { u64 a, u64 b }
bad: error
first(T: type, a: T, b: T): T { return a }
apply(x: u64, f: function(u64): u64): u64 { return f(x) }
'''
OUT = '''out: struct {
    u64 bytes,
}
new(self: out): self {
    self.bytes = 0
    return &self
}
put(self: out, b: u8) { self.bytes = self.bytes + 1 }
held(out: out): u64 { return out.bytes }
'''


def files(r):
    nfiles, n = r.randrange(2, 6), r.randrange(10, 70)
    home = [r.randrange(nfiles) for _ in range(n)]
    own_out = [r.random() < .4 for _ in range(nfiles)]
    kinds = ['plain', 'say', 'say', 'fork', 'div', 'index', 'stop', 'fails', 'generic', 'given', 'clauses',
             'caught', 'variable', 'text', 'loop']
    kind = [r.choice(kinds) for _ in range(n)]
    text = [HEAD + (OUT if o else '') for o in own_out]
    writes = [False] * n  # a variable of its module, or it calls who does: no branch of a fork calls it
    used = [set() for _ in range(nfiles)]

    def call(at, i, arg='n'):
        name = 'f%d' % i
        if home[i] != at:
            used[at].add((home[i], i))
        return '%s(%s)%s' % (name, arg, '.(error: 1)' if kind[i] == 'fails' else '')

    for i in reversed(range(n)):
        at, k = home[i], kind[i]
        later = [j for j in range(i + 1, n) if k != 'fork' or not writes[j]]
        called = [r.choice(later) for _ in range(r.randrange(4)) if later]
        writes[i] = k == 'variable' or any(writes[j] for j in called)
        calls = [call(at, j, r.choice(['n', 'n + 1', '3'])) for j in called]
        a, b = (calls + ['n * 2', 'n + 7'])[:2]
        total = ' + '.join(calls + ['n'])
        out = '    out := out.new()\n' if own_out[at] else ''
        body = 'return ' + total
        if k == 'say':
            body = out + '    print("f%d", n)\n    return %s' % (i, total + (' + held(out)' if out else ''))
        elif k == 'fork':
            a, b = (x + r.choice(['', '', ' + 100 / n', ' + n / (n - 2)']) for x in (a, b))
            body = 'o := n.two{ a: %s, b: %s }\n    return o.a + o.b' % (a, b)
        elif k == 'div':
            body = 'return %s + 100 / n' % total
        elif k == 'index':
            body = '[4]u64 t = {}\n    return t[n] + ' + total
        elif k == 'stop':
            body = '[8]u8 t = {}\n    (n == 3).(true: panic("f%d ", t[0..], " end\\n"))\n    return %s' % (i, total)
        elif k == 'generic':
            body = 'return first(u64, %s, %s) + u64(first(u%d, 3, 4))' % (a, b, r.choice([8, 16, 32]))
        elif k == 'given':
            body = 'return apply(%s, x: x + n) + apply(n, x: x * 2)' % a
        elif k == 'variable':
            text[at] += 'u64 v%d = %d\n' % (i, i)
            body = 'v%d = v%d + 1\n    return v%d + %s' % (i, i, i, total)
        elif k == 'text':
            body = 't := "of f%d"\n    return t.len + %s' % (i % 7, total)
        elif k == 'loop':
            body = 'u64 sum = 0\n    for i: 0..3 { sum = sum + i + %s }\n    return sum' % a
        elif k == 'caught' and later:
            j = r.choice(later)
            writes[i] |= writes[j]
            body = 'x, e := %s\n    return e.(nil: x, _: 9) + %s' % (call(at, j).split('.(')[0], total)
        if k == 'clauses':
            text[at] += 'u64 f%d(u64 0): %d\nu64 f%d(u64 n): %s\n' % (i, i, i, total)
        elif k == 'fails':
            text[at] += 'f%d(n: u64): u64, error {\n    if n { 7: return bad, _: return %s }\n}\n' % (i, total)
        else:
            text[at] += 'f%d(n: u64): u64 {\n    %s\n}\n' % (i, body.lstrip())
    roots = sorted(r.sample(range(n), min(n, r.randrange(1, 6))))
    main = nfiles  # (it only calls)
    used.append(set())
    said = ', '.join(call(main, i, '2') for i in roots)
    text.append('print := import("std").io.print\nmain(): u8 {\n    print(%s)\n    return 0\n}\n' % said)
    for at in range(nfiles + 1):
        heads = ''.join('f%d := import("m%d.modal").f%d\n' % (i, h, i) for h, i in sorted(used[at]))
        yield 'main.modal' if at == main else 'm%d.modal' % at, heads + text[at]


def says(binary, path, **more):
    try:
        p = subprocess.run([binary, '--emit-c', path], env=dict(env, **more), capture_output=True, timeout=20)
        return p.stdout, p.stderr.decode(errors='replace'), p.returncode
    except subprocess.TimeoutExpired:
        return b'', 'it did not end', -1


def check(i):
    where = '%s/%d' % (folder, i)
    os.mkdir(where)
    for name, text in files(random.Random(seed * 1000003 + i)):
        with open('%s/%s' % (where, name), 'w') as f:
            f.write(text)
    path = where + '/main.modal'
    want = says(ref, path, MODAL_JOBS='1')
    same = says(v3, path, MODAL_JOBS='1') == want
    for k in range(4):
        same &= says(v3, path, MODAL_JOBS='4', TEAR_JITTER=str(1 + (i + k) % 50)) == want
    if same:
        shutil.rmtree(where)
    return same, want, path


with ThreadPoolExecutor(3) as pool:
    done = list(pool.map(check, range(programs)))
different = [path for same, _, path in done if not same]
print('calls_diff: %d programs, %d of them good; %d different' % (
    programs, sum(want[2] == 0 for _, want, _ in done), len(different)))
wrong = [want[1] for _, want, _ in done if want[2]]
if wrong and '-v' in sys.argv:
    print('\n'.join(wrong[:3]))
for path in different[:20]:
    print('DIFF ' + path)
if not different:
    os.rmdir(folder)
sys.exit(bool(different))
