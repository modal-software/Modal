# cut_diff.py REF [FILES] [SEED]: files made at random to deceive who scans and parses a file in
# pieces (front.c): valid code inside comments, texts and brackets, lines that go on in the next
# one, things that are never closed. What v3 says of each, with the file cut every 16 to 512 bytes
# and 4 workers in a drawn order (TEAR_JITTER), is what the binary REF says of it with 1 worker and
# the file whole.
#   V3=./modal3 python3 src/v3/tests/cut_diff.py ./modal3 2000
# (from the root, after `make modal3`; the files that differ are kept, and named)
import os, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ref = os.path.abspath(sys.argv[1])
v3 = os.path.abspath(os.environ.get('V3', './modal3'))
files = int(sys.argv[2]) if len(sys.argv) > 2 else 1000
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
env.pop('TEAR_JITTER', None)  # (REF is to cut nothing)
folder = tempfile.mkdtemp(prefix='cut_diff.')

BAD = ['}', '{', '$', '}-', '-{', '"', ')', '(', 'f(', 'x', 'x: u8 = $1', 'u8', 'u8 q(u8 x): x + "',
       'q := 1 }', 'q := { 1', 'struct', 'x = 3', '\\', '\0', 'x: u8 = 1\0', '-- \0', '-{\0}-', '"\0"']
HANGING = ['q%d:', 'q%d := 1 +', 'q%d: u8 = 2 *', 'q%d := (1 +', 'q%d := -', 'q%d: u8 =', 'q%d :=',
           'u8 q%d,', 'q%d: u8,', 'q%d()', 'u8 q%d(u8 x):', 'q%d(x: u8):', 'q%d: struct', 'u8 -- %d']
FUNCTION = ['u8 %s(u8 x): x + %d', 'u8 %s(u8 x) {\n    return x + %d\n}',
            '%s(x: u8): u8 { return x + %d }', 'u8 %s(u8 x):\n    x + %d']


def program(r):
    names, calls = iter(range(1, 1000)), []

    def name(kind):
        return kind + str(next(names))

    def function(f):
        return r.choice(FUNCTION) % (f, r.randrange(1, 60))

    def plain():
        if r.random() < .6:
            f = name('f')
            calls.append(f + '(1)')
            return function(f)
        c = name('c')
        calls.append(c)
        return r.choice(['%s: u8 = %d', '%s := %d']) % (c, r.randrange(90))

    def decoy():  # valid code that is not there, and then the real one under the same name
        f = name('f')
        calls.append(f + '(2)')
        inside = function(f) if r.random() < .7 else 'z%s: u8 = 1' % f
        inside += ''.join('\n' + function(name('g')) for _ in range(r.randrange(3)))
        kind = r.randrange(4)
        if kind == 0:
            hidden = '-{\n%s\n%s' % (inside, r.choice(['-- }-', '}-', 'x := 1 -- }-', '-- a\n}-', '"}-"']))
        elif kind == 1:
            hidden = '-{ %s\n-- }-' % inside
        elif kind == 2:
            hidden = 't%s := "\n%s\n%s' % (f, inside, r.choice(['"', '-- "', 'x: u8 = 3 -- "']))
        else:
            hidden = '-- ' + inside.split('\n')[0]
        return hidden + '\n' + function(f)

    def onward():  # what the next line, at its beginning, goes on with
        a, b = name('k'), name('k')
        calls.extend([a, b])
        form = r.choice(['%s: u8 = 1 +\n%s', '%s: u8 =\n%s', '%s :=\n%s', '%s: u8 = (1 +\n%s)',
                         '%s: u8 = %s\n+ 1', '%s: u8\n= %s', '%s: u8 = 1 *\n%s'])
        return '%s: u8 = %d\n' % (b, r.randrange(9)) + form % (a, b)

    def flat():  # a body whose lines look like declarations
        f, v = name('h'), name('v')
        calls.append(f + '(3)')
        return 'u8 %s(u8 x) {\n%s := x + 1\n%sb: u8 = 2\nreturn %s + %sb\n}' % (f, v, v, v, v)

    bad, hanging = (lambda: r.choice(BAD)), (lambda: r.choice(HANGING) % r.randrange(100, 200))
    one_trap = r.random() < .55  # (many at once hide one another)
    kinds = [plain] if one_trap else [plain] * 5 + [decoy] * 4 + [onward] * 2 + [flat] * 2
    out = [r.choice(kinds)() for _ in range(r.randrange(3, 14))]

    def put(text):
        out.insert(r.randrange(len(out) + 1), text)

    if one_trap:
        put(r.choice([bad, hanging, hanging, hanging, decoy, onward, flat, plain])())
    else:
        for trap in (bad, hanging):
            if r.random() < .35:
                put(trap())
    if r.random() < .3:
        put('')
    put('main(): u8 {\n' + ''.join('    print(%s)\n' % c for c in calls) + '    return 0\n}')
    out.insert(0 if r.random() < .7 else r.randrange(len(out) + 1), 'print := import("std").io.print')
    return '\n'.join(out) + ('\n' if r.random() < .8 else '')


def says(binary, mode, path, **more):
    try:
        p = subprocess.run([binary, mode, path], env=dict(env, **more), capture_output=True, timeout=20)
        return p.stdout, p.stderr.decode(errors='replace'), p.returncode
    except subprocess.TimeoutExpired:
        return b'', 'it did not end', -1


def check(i):
    path = '%s/%d.modal' % (folder, i)
    with open(path, 'w') as f:
        f.write(program(random.Random(seed * 1000003 + i)))
    same, good, cut = True, False, (0, 0)
    for mode in ('--sig', '--emit-c'):
        want = says(ref, mode, path, MODAL_JOBS='1')
        got = says(v3, mode, path, MODAL_JOBS='4', TEAR_JITTER=str(1 + i % 6))
        same &= got == want
        good = want[2] == 0
    told = says(v3, '--resolve', path, MODAL_JOBS='4', TEAR_JITTER=str(1 + i % 6), MODAL3_JOBS_STATS='1')[1]
    told = re.search(r'(\d+) made in pieces, .*?(\d+) cut in vain', told)
    if told:
        cut = int(told[1]), int(told[2])
    if same:
        os.unlink(path)
    return same, good, cut, path


with ThreadPoolExecutor(3) as pool:
    done = list(pool.map(check, range(files)))
different = [path for same, _, _, path in done if not same]
print('cut_diff: %d files (%d of them good programs), %d made in pieces, %d cut in vain; %d different' % (
    files, sum(good for _, good, _, _ in done), sum(c[0] for _, _, c, _ in done),
    sum(c[1] for _, _, c, _ in done), len(different)))
for path in different[:20]:
    print('DIFF ' + path)
if not different:
    os.rmdir(folder)
sys.exit(bool(different))
