# regs_diff.py [PROGRAMS] [SEED]: programs made at random that keep many values alive at once: loops in
# loops, calls between two uses of a value, calls of itself at the end, stops caught half way, divisions
# by numbers, arrays read at sums, every width of integer. The machine code of --run, where those values
# are in registers, does what the interpreter does (--vm, which has none): the same output, the same error
# output, the same status. And again with a wrong value left in every register by every call
# (MODAL3_CUT_POISON), so that one that was not brought back is seen even when nothing changed it.
#   python3 src/v3/tests/regs_diff.py 2000 7
# (from the root, after `make v3`; the programs that differ are kept, and named)
import os, random, resource, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

v3 = os.path.abspath(os.environ.get('V3', './modal3'))
programs = int(sys.argv[1]) if len(sys.argv) > 1 else 1000
seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
folder = tempfile.mkdtemp(prefix='regs_diff.')

TYPES = ['u64', 'u64', 'u64', 'i64', 'i64', 'u32', 'i32', 'u16', 'i16', 'u8', 'i8']
NUMBERS = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 24, 25, 60, 64, 100, 127, 128, 255, 256, 641, 1000, 4096,
           32767, 65535, 65536, 1000003, 2**31 - 1, 2**31, 2**32 - 1, 2**32, 2**32 + 5, 10**12, 2**62, 2**63 - 1,
           2**63, 2**64 - 1]


def most(t):
    bits = int(t[1:])
    return 2**(bits - (t[0] == 'i')) - 1


class Function:
    def __init__(self, r, number, before):
        self.r, self.number, self.before = r, number, before
        self.takes = [r.choice(TYPES) for _ in range(r.choice([0, 1, 1, 2, 2, 3, 4, 7]))]
        self.gives = r.choice(TYPES)
        self.fails = r.random() < 0.2
        self.again = not self.fails and r.random() < 0.3
        # Many values that live to the end press the number of registers. Few of them, each read for the
        # last time somewhere, press where a register is given back and who must load it again.
        self.few = r.random() < 0.5
        self.vars = {}      # name: type
        self.fixed = set()  # those that are never written (a loop's, the count of a recursion)
        self.arrays = []
        self.lines = []
        self.names = 0
        self.runs = 1  # how many times the place we are at runs, at most

    def line(self, depth, text):
        self.lines.append('    ' * depth + text)

    def new(self, t):
        self.names += 1
        name = f'v{self.names}'
        self.vars[name] = t
        return name

    def number_of(self, t, least=0):
        return str(self.r.choice([n for n in NUMBERS if least <= n <= most(t)]))

    def leaf(self, t):
        r = self.r
        same = [v for v, of in self.vars.items() if of == t]
        if same and r.random() < 0.75:
            return r.choice(same)
        if self.vars and r.random() < 0.8:
            return f'{t}({r.choice(list(self.vars))})'
        return self.number_of(t)

    def value(self, t, depth):
        r = self.r
        if depth == 0 or r.random() < 0.15:
            return self.leaf(t)
        if r.random() < 0.15:  # (one place that reads a value twice, and may be the last)
            of = self.leaf(t)
            return f'{of} * {of}'
        if self.arrays and t == 'u64' and r.random() < 0.25:
            name, size = r.choice(self.arrays)
            return f'{name}[{self.index(size)}]'
        op = r.choice(['+', '+', '+', '-', '-', '*', '*', '/', '/', 'n'])
        a = self.value(t, depth - 1)
        if op == 'n':
            return f'{a} * {self.number_of(t)} + {self.leaf(t)}'
        if op == '/':
            if r.random() < 0.7:
                return f'({a}) / {self.number_of(t, 1)}'
            return f'({a}) / ({self.rest(t, r.choice([3, 7, 10, 60]))})'
        return f'({a} {op} {self.value(t, depth - 1)})'

    def rest(self, t, by, more=True):  # (from 1 on, or from 0)
        of = self.leaf(t)
        return f'{of} - {of} / {by} * {by}' + (f' + {by}' if more else '')

    def index(self, size):  # (never past the end, but for once in a while)
        r = self.r
        if r.random() < 0.02:
            return self.leaf('u64')
        return self.rest('u64', size, False) if r.random() < 0.7 else str(r.randrange(size))

    def test(self):
        t = self.r.choice(TYPES)
        return f'{self.value(t, 1)} {self.r.choice(["<", "<=", ">", ">=", "==", "!="])} {self.leaf(t)}'

    def call(self, depth):
        r = self.r
        g = r.choice(self.before)
        given = ', '.join(self.value(t, 1) for t in g.takes)
        if g.again:
            given = f'{r.randrange(5)}' + (', ' + given if given else '')
        if g.fails:
            x, e = self.new(g.gives), self.new('error')
            del self.vars[e]
            self.fixed.add(x)
            self.line(depth, f'{x}, {e} := f{g.number}({given})')
            self.line(depth, f'if {e} != nil {{ print({e}) }}')
            return
        old = [v for v, t in self.vars.items() if t == g.gives and v not in self.fixed]
        if old and r.random() < 0.5:
            self.line(depth, f'{r.choice(old)} = f{g.number}({given})')
        else:
            text = f'f{g.number}({given})'
            self.line(depth, f'{g.gives} {self.new(g.gives)} = {text}')

    def block(self, depth, left):
        kept = dict(self.vars)
        for _ in range(self.r.randrange(1, left)):
            self.statement(depth, left - 1)
        self.vars = kept

    def statement(self, depth, left):
        r = self.r
        what = r.random()
        if self.few:  # (more places where ways meet, more calls, fewer new values)
            what = r.choice([0.1, 0.4, 0.4, 0.4, 0.62, 0.7, 0.7, 0.8, 0.8, 0.8, 0.9, 0.9])
        writable = [v for v in self.vars if v not in self.fixed]
        if what < 0.3 or not writable:
            t = r.choice(TYPES)
            text = self.value(t, 2)
            self.line(depth, f'{t} {self.new(t)} = {text}')
        elif what < 0.6:
            v = r.choice(writable)
            self.line(depth, f'{v} = {self.value(self.vars[v], 2)}')
        elif what < 0.66 and self.arrays:
            name, size = r.choice(self.arrays)
            text = self.value('u64', 2)
            self.line(depth, f'{name}[{self.index(size)}] = {text}')
        elif what < 0.72 and self.before and self.runs <= 40:
            self.call(depth)
        elif what < 0.76:
            self.line(depth, f'print({", ".join(r.sample(list(self.vars), min(len(self.vars), 2)))})')
        elif left < 2:
            self.line(depth, f'print({r.choice(NUMBERS)})')
        elif what < 0.88:
            self.line(depth, f'if {self.test()} {{')
            self.block(depth + 1, left)
            if r.random() < 0.2:
                self.leave(depth + 1)
            if r.random() < 0.5:
                self.line(depth, '} else {')
                self.block(depth + 1, left)
            self.line(depth, '}')
        else:
            turns = r.choice([1, 2, 3, 5, 9])
            kept, runs = dict(self.vars), self.runs
            i = self.new('u64')
            self.fixed.add(i)
            start = r.randrange(3)
            self.line(depth, f'for {i}: {start}..{start + turns} {{')
            self.runs *= turns + 1
            self.block(depth + 1, left)
            self.line(depth, '}')
            self.vars, self.runs = kept, runs

    def leave(self, depth):
        if not self.gives:
            self.line(depth, 'return')
        elif self.fails and self.r.random() < 0.5:
            self.line(depth, f'return {self.r.choice(["bad", "worse"])}')
        elif self.again and self.r.random() < 0.7:
            given = ['left - 1'] + [self.value(t, 1) for t in self.takes]
            self.line(depth, f'if left > 0 {{ return f{self.number}({", ".join(given)}) }}')
            self.line(depth, f'return {self.value(self.gives, 1)}')
        else:
            self.line(depth, f'return {self.value(self.gives, 1)}')

    def text(self):
        r = self.r
        takes = [(f'a{n}', t) for n, t in enumerate(self.takes)]
        self.vars.update(takes)
        if self.again:
            takes.insert(0, ('left', 'u64'))
        for n in range(r.choice([0, 0, 1, 2])):
            size = r.choice([4, 7, 16])
            self.arrays.append((f'xs{n}', size))
            self.line(1, f'[{size}]u64 xs{n} = {{}}')
        for _ in range(r.choice([1, 2, 3]) if self.few else r.choice([1, 3, 6, 14])):
            t = r.choice(TYPES)
            text = self.value(t, 1)
            self.line(1, f'{t} {self.new(t)} = {text}')
        for _ in range(r.randrange(2, 9)):
            self.statement(1, 4)
        if r.random() < (0.2 if self.few else 0.8):  # (every value lives to the end)
            t = self.gives
            every = ' + '.join(v if of == t else f'{t}({v})' for v, of in self.vars.items())
            if every:
                self.line(1, f'{t} all = {every}')
                self.vars['all'] = t
        self.leave(1)
        head = f'f{self.number}({", ".join(f"{t} {n}" for n, t in takes)})'
        head = f'{head}: {self.gives}, error' if self.fails else f'{self.gives} {head}'
        return head + ' {\n' + '\n'.join(self.lines) + '\n}\n'


def program(number):
    r = random.Random(seed * 1000003 + number)
    made, text = [], 'print := import("std").io.print\nbad: error\nworse: error\n'
    for n in range(r.randrange(1, 6)):
        f = Function(r, n, list(made))
        text += f.text()
        made.append(f)
    main = Function(r, len(made), made)
    main.gives = None
    main.again = main.fails = False
    for t in ('u64', 'i64', 'u32'):
        main.line(1, f'{t} {main.new(t)} = {main.number_of(t)}')
    for _ in range(6):
        main.call(1)
        main.statement(1, 3)
    main.line(1, f'print({", ".join(main.vars)})')
    return text + 'main() {\n' + '\n'.join(main.lines) + '\n}\n'


# A program made wrong may print for ever: what it writes goes to a file, and no process from here on
# may write a longer one than this.
MOST = 4 << 20
resource.setrlimit(resource.RLIMIT_FSIZE, (MOST, MOST))


def run(path, *how, **more):
    with tempfile.TemporaryFile(dir=folder) as out, tempfile.TemporaryFile(dir=folder) as err:
        try:
            p = subprocess.run([v3, *how, path], env=dict(env, **more), stdout=out, stderr=err, timeout=int(os.environ.get('WAIT', 20)),
                               stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            return None
        out.seek(0), err.seek(0)
        return p.returncode, out.read(), err.read()


def one(number):
    path = f'{folder}/p{number}.modal'
    with open(path, 'w') as f:
        f.write(program(number))
    want = run(path, '--vm', '--no-fold')
    if want is None:
        result = 'too long'
    elif b'error [' in want[2] or b'unsupported' in want[2]:
        result = 'refused: ' + want[2].decode(errors='replace').split(']: ')[-1].split('\n')[0]
    elif run(path, '--run') != want:
        return f'DIFFERS {path}'
    elif run(path, '--run', MODAL3_CUT_POISON='1') != want:
        return f'DIFFERS with a wrong value in every register: {path}'
    else:
        result = 'same' if want[0] == 0 else 'same, and it stops'
    os.remove(path)
    return result


with ThreadPoolExecutor(4) as pool:
    results = list(pool.map(one, range(programs)))
count = {}
for x in results:
    count[x] = count.get(x, 0) + 1
bad = [x for x in results if x.startswith('DIFFERS')]
for x, n in sorted(count.items(), key=lambda p: -p[1])[:12]:
    if not x.startswith('DIFFERS'):
        print(f'{n:6} {x}')
print(f'{len(bad)} different')
print('\n'.join(bad[:20]))
if not bad:
    shutil.rmtree(folder)
ok = count.get('same', 0) + count.get('same, and it stops', 0)
if not ok:
    sys.exit('nothing was compared')
sys.exit(1 if bad else 0)
