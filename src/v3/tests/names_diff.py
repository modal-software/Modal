# names_diff.py REF [FILES] [SEED]: files of declarations made at random, in any order: structs with
# methods inside and outside their braces, overloads, clauses, imports; and about half of them with
# something wrong. What v3 says of each, declaring the file in pieces of 16 to 512 bytes with 4
# workers in a drawn order (TEAR_JITTER), is what the binary REF says of it with 1 worker and the
# file whole.
#   V3=./modal3 python3 src/v3/tests/names_diff.py ./modal3 2000
# (from the root, after `make modal3`; the files that differ are kept, and named)
import os, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ref = os.path.abspath(sys.argv[1])
v3 = os.path.abspath(os.environ.get('V3', './modal3'))
files = int(sys.argv[2]) if len(sys.argv) > 2 else 1000
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
env.pop('TEAR_JITTER', None)  # (REF is to cut nothing)
folder = tempfile.mkdtemp(prefix='names_diff.')
TYPES = ['u8', 'u16', 'u32', 'u64']


def program(r, module):
    calls, lines, numbers = [], [], iter(range(1, 1000))

    def name(kind):
        return kind + str(next(numbers))

    def overloads(self, call):  # the definitions of one name, in the order they are to be written
        f, own = name('o'), self + ', ' if self else ''
        if r.random() < .3:  # none takes the other values: only a warning, and any order is right
            values = r.sample(range(6), r.randrange(2, 5))
            lines.extend(call % (f, v) for v in values)
            return ['nil %s(%su8 %d) {\n    print(%d)\n}' % (f, own, v, v + 60) for v in values]
        if r.random() < .5:
            values = r.sample(range(6), r.randrange(1, 4))
            calls.extend(call % (f, v) for v in values + [9])
            clauses = ['u8 %s(%su8 %d): %d' % (f, own, v, v + 20) for v in values]
            return clauses + ['u8 %s(%su8 n): n' % (f, own)]
        some = r.sample(TYPES, r.randrange(1, 4))
        calls.extend(call % (f, '%s(%d)' % (t, k)) for k, t in enumerate(some))
        return ['u8 %s(%s%s x): %d' % (f, own, t, k + 40) for k, t in enumerate(some)]

    def struct():
        s, v = name('s'), name('v')
        fields = ['a', 'b', 'c'][:r.randrange(1, 4)]
        values = ', '.join('%s: %d' % (f, r.randrange(9)) for f in fields)
        inside, outside = ['    u8 %s,' % f for f in fields], []
        for _ in range(r.randrange(3)):
            m, self = name('m'), r.choice(['self', 'self: ' + s, 'self: self'])
            calls.append('%s{ %s }.%s()' % (s, values, m))
            form = r.choice(['u8 %s(%s): self.a', '%s(%s): u8 { return self.a + 1 }'])
            inside.append('    ' + form % (m, self))
        if r.random() < .3:
            inside.append('    %s: struct {\n        u8 q,\n        u8 q2(self): self.q\n    }' % name('n'))
        call = '%s{ %s }.%%s(%%s)' % (s, values)
        if r.random() < .4:
            inside.extend('    ' + d for d in overloads('self', call))
        for _ in range(r.randrange(4)):
            m = name('m')
            calls.append('%s{ %s }.%s()' % (s, values, m))
            form = r.choice(['u8 %s(self: %s): self.a', '%s(self: %s): u8 { return self.a + 2 }',
                             '%s := (self: %s): self.a + 3'])
            outside.append([form % (m, s)])
        if r.random() < .4:
            outside.append(overloads('self: ' + s, call))
        if r.random() < .3:  # a name defined inside goes on outside
            m = name('w')
            inside.append('    u8 %s(self, u8 x): x' % m)
            outside.append(['u8 %s(self: %s, u16 x): 7' % (m, s)])
            calls.extend(['%s{ %s }.%s(3)' % (s, values, m), '%s{ %s }.%s(u16(3))' % (s, values, m)])
        if r.random() < .3:  # an accessor, with the name of the field it reads
            outside.append(['u8 a(self: %s): self.a' % s])
            calls.append('%s{ %s }.a()' % (s, values))
        return [['%s: struct {\n%s\n}' % (s, '\n'.join(inside))]] + outside

    def plain():
        k = r.randrange(9)
        n = name('f')
        if k == 0:
            return [['%s: u8 = %d' % (n, r.randrange(99))]]
        if k == 1:
            return [['%s: []u8' % n]]
        if k == 2:  # an error (its number is that of its declaration)
            calls.append('%s1(1)' % n)
            handles = '%s1(x: u8): u8 {\n    y, e := %s2(x)\n    return e.(nil: y, %s: 7)\n}' % (n, n, n)
            fails = '%s2(x: u8): u8, error {\n    x.(1: { return %s })\n    return x\n}' % (n, n)
            return [['%s: error' % n], [handles], [fails]]
        if k == 3:
            return [['%s: u8, u16, nil' % n]]
        if k == 4:
            calls.append('%s(u8){ a: 1, b: 2 }.b' % n)
            return [['%s(T: type): struct {\n    T a,\n    T b,\n}' % n]]
        if k == 5:
            calls.append(n + '1(2)')
            return [['%s := import("std").io' % n], ['%s1 := (x: u8): x + 1' % n]]
        if k == 6:  # a function of the module, said to be so
            if r.random() < .4:
                own = ['self: ' + module, 'self'] if r.random() < .5 else ['self: ' + module]
                return [['u8 %s(%s, %s x): %d' % (n, r.choice(own), t, k)
                         for k, t in enumerate(r.sample(TYPES, 3))]]
            return [[r.choice(['u8 %s(self: %s): 4', '%s(self: %s): u8 { return 4 }']) % (n, module)]]
        if k == 7:
            if used or r.random() < .5:
                return [['u8 %s(self): 5' % n]]
            used.append('file')
            return [['val (\n    print as %s,\n    file\n): import("std").io' % n]]
        calls.append(n + '(4)')
        return [['%s(x: u8): u8 {\n    return x + 1\n}' % n]]

    used, groups = [], []
    for _ in range(r.randrange(2, 9)):
        groups += r.choice([struct, plain, lambda: [overloads('', '%s(%s)')]])()
    out = []  # each group in its order, in the midst of the others
    for g in groups:
        at = sorted(r.randrange(len(out) + 1) for _ in g)
        for k, d in enumerate(g):
            out.insert(at[k] + k, d)

    def wrong():
        some = r.choice([d for d in out if d])
        first = re.match(r'(?:u8 |nil )?(\w+)', some)[1]
        s = r.choice([d for d in out if ': struct {' in d and '(T' not in d] or [some])
        of = re.match(r'(?:u8 |nil )?(\w+)', s)[1]
        kind = r.randrange(15)
        if kind == 0:  # twice
            return some
        if kind == 1:  # its name is another thing too
            return r.choice(['%s: u8 = 1', '%s: struct {\n    u8 z,\n}', '%s(y: u8): u8 { return y }',
                             'u8 %s(u8 y): y', '%s := 3', '%s := import("std").io', 'u8 %s(u8 0): 1',
                             'u8 %s(self: ' + module + '): 2', 'u8 %s(self: ' + of + '): 2']) % first
        if kind == 2:  # of a type that is not of this file, or is not a struct
            return 'u8 %s(self: %s): 1' % (name('m'), r.choice(['u8', 'nothere', '[]u8', first, 'std.io', 'self']))
        if kind == 3:
            return 'u8 %s(u8 %d): 1' % (name('q'), r.randrange(9))  # none takes the others
        if kind == 4:
            f = name('q')
            return 'u8 %s(u8 n): n\nu8 %s(u8 0): 1' % (f, f)
        if kind == 5:
            f = name('q')
            return 'u8 %s(u8 n): n\nu8 %s(u8 m): 1' % (f, f)
        if kind == 6:
            f = name('q')
            return 'u8 %s(u8 3): 1\nu8 %s(u8 3): 2\nu8 %s(u8 n): n' % (f, f, f)
        if kind == 7:
            return '%s: struct {\n    u8 a,\n    u8 a,\n}' % name('s')
        if kind == 8:
            return '%s: struct {\n    u8 a,\n    u8 a(self): 1\n}' % name('s')
        if kind == 9:
            return '%s: struct {\n    u8 a,\n    u8 g(self: u16): 1\n}' % name('s')
        if kind == 10:
            return '%s{ a }' % of
        if kind == 11:
            return '%s: u8, u8, nil' % name('u')
        if kind == 14:  # a call that none of the definitions takes: they are listed
            call = r.choice(calls) if calls else 'nothing(1)'
            lines.append(call.replace('(', '(true, ', 1).replace('(true, )', '(true)'))
            return ''
        if kind == 12:  # goes on in the middle of the others
            return r.choice(['u8 %s(u8 1): 1', 'u8 %s(u8 x, u8 y): x', 'u8 %s(u16 0): 1',
                             'u8 %s(u8 _): 1']) % first
        t = name('g')
        return '%s := type.each(%s, F: u16)\nnil %s(self: %s) {}' % (t, of, name('m'), t)

    if r.random() < .5:
        for _ in range(r.randrange(1, 3)):
            out.insert(r.randrange(len(out) + 1), wrong())
    out.insert(r.randrange(len(out) + 1), 'print := import("std").io.print')
    out.insert(r.randrange(len(out) + 1), 'type := import("std").type')
    out.insert(r.randrange(len(out) + 1), 'main(): u8 {\n' + ''.join('    print(%s)\n' % c for c in calls)
               + ''.join('    %s\n' % l for l in lines) + '    return 0\n}')
    return '\n'.join(out) + '\n'


def says(binary, mode, path, **more):
    try:
        p = subprocess.run([binary] + mode.split() + [path], env=dict(env, **more), capture_output=True, timeout=20)
        return p.stdout, p.stderr.decode(errors='replace'), p.returncode
    except subprocess.TimeoutExpired:
        return b'', 'it did not end', -1


def check(i):
    path = '%s/p%d.modal' % (folder, i)
    with open(path, 'w') as f:
        f.write(program(random.Random(seed * 1000003 + i), 'p%d' % i))
    same, good = True, False
    warn = '--warn ' if i % 2 else ''  # (a file with a warning to say is declared in order)
    for mode in (warn + '--resolve', warn + '--sig', warn + '--emit-c'):
        want = says(ref, mode, path, MODAL_JOBS='1')
        for jobs, more in (('1', {}), ('4', {'TEAR_JITTER': str(1 + i % 48)})):
            same &= says(v3, mode, path, MODAL_JOBS=jobs, **more) == want
        good = want[2] == 0
    told = says(v3, warn + '--resolve', path, MODAL_JOBS='4', TEAR_JITTER=str(1 + i % 48), MODAL3_JOBS_STATS='1')[1]
    told = re.search(r'(\d+) made in pieces, (\d+) of them declared in order', told)
    if same:
        os.unlink(path)
    return same, good, bool(told and int(told[1])), bool(told and int(told[2])), path


with ThreadPoolExecutor(3) as pool:
    done = list(pool.map(check, range(files)))
different = [d[-1] for d in done if not d[0]]
print('names_diff: %d files (%d of them good programs), %d declared in pieces and %d of these again, in '
      'order (%d good); %d different' % (
          files, sum(d[1] for d in done), sum(d[2] for d in done), sum(d[3] for d in done),
          sum(d[1] and d[3] for d in done), len(different)))
for path in different[:20]:
    print('DIFF ' + path)
if not different:
    os.rmdir(folder)
sys.exit(bool(different))
