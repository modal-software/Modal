#!/usr/bin/env python3
# copy_diff.py [PROGRAMS] [SEED]: programs made at random of many short functions that call one another
# with numbers that are known, half known or not known: what the gate (mir/gate.c) reads in the place of
# a call. They choose by what they are given, write what is outside (a global, a struct, an array, by
# reference), keep an array of their own, divide by what may be zero, read past an end, fail and are
# asked why; the callers are loops, and loops of loops. What --run does, copying and not copying, with a
# wrong value left in every register by every call, and what --vm and the C do, is what the plain tape
# does in the interpreter (--vm --no-fold): the same output, the same error output, the same status.
#   python3 src/v3/tests/copy_diff.py 1000 7
# (from the root, after `make v3`; the programs that differ are kept, and named. C=1 asks the C too)
import os, random, resource, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

v3 = os.path.abspath(os.environ.get('V3', './modal3'))
programs = int(sys.argv[1]) if len(sys.argv) > 1 else 500
seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
folder = tempfile.mkdtemp(prefix='copy_diff.')

TYPES = ['u64', 'u64', 'u64', 'i64', 'u32', 'i32', 'u16', 'u8', 'i8']
HEAD = '''print := import("std").io.print
panic := import("std").panic
odd: error
low: error
pair: struct { u64 a, u64 b }
u64 seen = 7
u64 turns = 5
[4]u64 kept
pair both = pair{ a: 3, b: 9 }
name(e: error): []u8 { return e.(nil: "fine", odd: "odd", low: "low", panic.division: "division", _: "another") }
'''


class Body:
    """The lines of one function, and what may be named in them."""

    def __init__(self, r, before):
        self.r, self.before, self.lines, self.names = r, before, [], 0
        self.vars, self.fixed, self.arrays, self.pairs, self.refs, self.views = {}, set(), [], [], [], []
        self.gives, self.fails, self.runs = None, False, 1

    def line(self, depth, text):
        self.lines.append('    ' * depth + text)

    def new(self, start='v'):
        self.names += 1
        return f'{start}{self.names}'

    def index(self, size):
        r, whole = self.r, [v for v, t in self.vars.items() if t == 'u64']
        if not whole or r.random() < 0.3:
            return str(r.randrange(size))
        v = r.choice(whole)
        return v if r.random() < 0.03 else f'{v} - {v} / {size} * {size}'

    def place(self, written=False):  # a u64 that is in memory
        r = self.r
        of = [f'{a}[{self.index(4)}]' for a in self.arrays] + [f'{p}.{r.choice("ab")}' for p in self.pairs]
        of += [f'*{p}' for p in self.refs] + [f'{x}[{self.index(2)}]' for x in self.views]
        if not self.alone:
            of += ['seen', 'both.a', 'both.b'] + ([] if written else [f'kept[{self.index(4)}]'])
        return r.choice(of) if of else None

    def leaf(self, t):
        r = self.r
        same = [v for v, of in self.vars.items() if of == t]
        if same and r.random() < 0.65:
            return r.choice(same)
        if t == 'u64' and r.random() < 0.4:
            at = self.place()
            if at:
                return at
        if self.vars and r.random() < 0.3:
            return f'{t}({r.choice(list(self.vars))})'
        return str(r.choice([0, 1, 1, 2, 3, 4, 7, 8, 10, 31, 100]))

    def expr(self, t, deep=0):
        r, k = self.r, self.r.random()
        if deep > 2 or k < 0.3:
            return self.leaf(t)
        if k < 0.42:
            call = self.call(t)
            if call:
                return call
        a, b = self.expr(t, deep + 1), self.expr(t, deep + 1)
        if a.isdigit() and b.isdigit():
            a = next((v for v, of in self.vars.items() if of == t), a)
        if k < 0.6:
            return f'({a} {"/"} {b if r.random() < 0.3 and not b.isdigit() and '(0)' not in b else r.choice([1, 2, 3, 5, 8, 10])})'
        return f'({a} {r.choice("++-*")} {b})'

    def test(self):
        r = self.r
        t = r.choice([of for of in self.vars.values()] or ['u64'])
        a = next((v for v in r.sample(list(self.vars), len(self.vars)) if self.vars[v] == t), '3' if self.alone else 'seen')
        b = str(r.choice([0, 1, 1, 2, 3, 4, 8])) if r.random() < 0.7 else self.leaf(t)
        one = f'{a} {r.choice(["==", "==", "!=", "<", ">", ">=", "<="])} {b}'
        return one if self.alone or r.random() < 0.85 else f'{one} {r.choice(["and", "or"])} seen {r.choice("<>")} 5'

    def given(self, takes):
        r, out = self.r, []
        for t in takes:
            if t == '*u64':
                own = [f'&{v}' for v, of in self.vars.items() if of == 'u64' and v not in self.fixed]
                out.append(r.choice(own + self.refs + ['&seen']))
            elif t == '*pair':
                out.append(r.choice([f'&{p}' if p[0] == 's' else p for p in self.pairs] + ['&both']))
            elif t == '*[..]u64':
                own = [f'&{a}' for a in self.arrays] + [f'&{a}[{self.r.choice(["1..", "..2", "1..3"])}]' for a in self.arrays]
                out.append(r.choice(own + self.views))
            elif t == 'pair':
                out.append(r.choice([p for p in self.pairs if p[0] == 's'] + ['both', 'pair{ a: 1, b: 2 }']))
            else:
                out.append(self.leaf(t))
        return ', '.join(out)

    def call(self, gives, fails=False):
        found = [f for f in self.before if f['gives'] == gives and f['alone'] >= self.alone and f['fails'] == fails and
                 (self.arrays or self.views or '*[..]u64' not in f['takes']) and f['runs'] * self.runs < 3000]
        if not found:
            return None
        f = self.r.choice(found)
        self.cost += f['runs'] * self.runs
        if f['alone'] and self.r.random() < 0.5:
            return f'{f["name"]}({", ".join(str(self.r.choice([0, 1, 2, 3, 5, 9, 60, 100, 127])) for _ in f["takes"])})'
        return f'{f["name"]}({self.given(f["takes"])})'

    cost = 1
    alone = False  # it works on what it is given and on its own memory: with numbers, it runs while compiling

    def statement(self, depth, left):
        r, k = self.r, self.r.random()
        mine = [v for v in self.vars if v not in self.fixed]
        if k < 0.25 or not self.vars:
            t = r.choice(TYPES)
            text = self.expr(t)
            v = self.new()
            self.line(depth, f'{t} {v} = {text}')
            self.vars[v] = t
        elif k < 0.45 and mine:
            v = r.choice(mine)
            self.line(depth, f'{v} = {self.expr(self.vars[v])}')
        elif k < 0.6:
            at = self.place(True)
            if at:
                self.line(depth, f'{at} = {self.expr("u64")}')
        elif k < 0.7 and left:
            self.block(depth, f'if {self.test()}', left, 1)
        elif k < 0.78 and left and self.runs < 100:
            v, n = self.new('i'), r.choice(['1..3', '0..4', '0..3' if self.alone else '0..turns', '2..6', '0..3'])
            self.fixed.add(v)
            self.block(depth, f'for {v}: {n}', left, 7, v)
        elif k < 0.84:
            a = self.new('a')
            self.line(depth, f'[4]u64 {a}')
            self.arrays.append(a)
        elif k < 0.89:
            s = self.new('s')
            self.line(depth, f'pair {s} = pair{{ a: {self.leaf("u64")}, b: {self.leaf("u64")} }}')
            self.pairs.append(s)
            if r.random() < 0.5:  # and a copy of one, that is another place
                c = self.new('s')
                self.line(depth, f'pair {c} = {r.choice([p for p in self.pairs if p[0] == "s"])}')
                self.pairs.append(c)
        elif k < 0.92 and len([p for p in self.pairs if p[0] == 's']) > 1:
            to, of = r.sample([p for p in self.pairs if p[0] == 's'], 2)
            self.line(depth, f'{to} = {of}')
        elif k < 0.95 and not self.alone:
            t = r.choice(TYPES)
            call = self.call(t, True)
            if call:
                v, e = self.new(), self.new('e')
                self.line(depth, f'{v}, {e} := {call}')
                self.line(depth, f'print({v}, name({e}))')
        else:
            call = self.call(None)
            if call:
                self.line(depth, call)

    def block(self, depth, head, left, runs, fixed=None):
        was = dict(self.vars), list(self.arrays), list(self.pairs)
        self.line(depth, head + ' {')
        self.runs *= runs
        if fixed:
            self.vars[fixed] = 'u64'
        for _ in range(self.r.randrange(1, 4)):
            self.statement(depth + 1, left - 1)
        if not fixed and self.gives and self.r.random() < 0.5:
            self.line(depth + 1, f'return {self.result()}')
        self.runs //= runs
        self.line(depth, '}')
        self.vars, self.arrays, self.pairs = was

    def result(self):
        if self.fails and self.r.random() < 0.3:
            return self.r.choice(['odd', 'low'])
        return self.expr(self.gives)


def function(r, number, before):
    b = Body(r, before)
    b.alone = r.random() < 0.5
    takes = [r.choice(TYPES if b.alone else TYPES + ['*u64', '*pair', 'pair', '*[..]u64']) for _ in range(r.choice([0, 1, 1, 2, 2, 3, 4]))]
    b.gives = r.choice(TYPES + ['u64', None])
    b.fails = b.gives is not None and r.random() < 0.2
    head = []
    for t in takes:
        p = b.new('p')
        if t == '*u64':
            b.refs.append(p)
        elif t == '*[..]u64':
            b.views.append(p)
        elif t in ('*pair', 'pair'):
            b.pairs.append(p)
        else:
            b.vars[p] = t
        moves = t in TYPES and r.random() < 0.3
        if not moves:
            b.fixed.add(p)
        head.append(f'{t} {p}' if moves else f'{p}: {t}')
    # (a pair given by value is only read: its fields are not among the places written)
    values = [p for p, t in zip(b.pairs, [t for t in takes if 'pair' in t]) if t == 'pair']
    b.pairs = [p for p in b.pairs if p not in values]
    for p in values:
        for f in 'ab':
            b.vars[f'{p}.{f}'] = 'u64'
            b.fixed.add(f'{p}.{f}')
    if r.random() < 0.3:  # an array written where only the run knows: it is in memory, copied or not
        a = b.new('a')
        b.line(1, f'[4]u64 {a}')
        b.arrays.append(a)
        b.line(1, f'{a}[{b.index(4)}] = {b.leaf("u64")}')
    if b.alone and r.random() < 0.6:  # a loop: this one is not copied, and may run while compiling
        t, v, i = r.choice(TYPES), b.new(), b.new('i')
        b.line(1, f'{t} {v} = {b.leaf(t)}')
        b.vars[v] = t
        b.fixed.add(i)
        b.block(1, f'for {i}: {r.choice(["1..3", "0..4", "2..9"])}', 1, 7, i)
        b.lines.insert(-1, f'        {v} = {v} {r.choice("+-*")} {b.leaf(t)}')
    for _ in range(r.choice([0, 0, 1, 1, 2, 3])):
        b.statement(1, 1)
    if b.gives:
        b.line(1, f'return {b.result()}')
    out = f': {b.gives}{", error" if b.fails else ""}' if b.gives else ''
    first = '' if b.gives else 'nil '
    before.append(dict(name=f'f{number}', takes=takes, gives=b.gives, alone=b.alone, fails=b.fails, runs=b.cost))
    return f'{first}f{number}({", ".join(head)}){out} {{\n' + '\n'.join(b.lines) + '\n}\n'


def program(number):
    r = random.Random(seed * 1000003 + number)
    before, text = [], HEAD
    for i in range(r.randrange(3, 10)):
        text += function(r, i, before)
    b = Body(r, before)
    for _ in range(r.randrange(4, 12)):
        b.statement(1, 3)
        if b.vars and r.random() < 0.3:
            b.line(1, f'print({r.choice(list(b.vars))}, seen)')
    out = list(b.vars) + [f'{a}[{i}]' for a in b.arrays for i in range(4)] + [f'{p}.a, {p}.b' for p in b.pairs]
    b.line(1, f'print({", ".join(out + ["seen", "both.a", "both.b", "kept[0]", "kept[1]", "kept[2]", "kept[3]"])})')
    return text + 'main() {\n' + '\n'.join(b.lines) + '\n}\n'


# What a program made wrong writes goes to a file, and no process from here on may write a longer one.
MOST = 4 << 20
resource.setrlimit(resource.RLIMIT_FSIZE, (MOST, MOST))


def ran(command, **more):
    with tempfile.TemporaryFile(dir=folder) as out, tempfile.TemporaryFile(dir=folder) as err:
        try:
            p = subprocess.run(command, env=dict(env, **more), stdout=out, stderr=err, timeout=20, stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            return None
        out.seek(0), err.seek(0)
        return p.returncode, out.read(), err.read()


def one(number):
    path = f'{folder}/p{number}.modal'
    with open(path, 'w') as f:
        f.write(program(number))
    want = ran([v3, '--vm', '--no-fold', path])
    if want is None:
        result = 'too long'
    elif b'error [' in want[2] or b'unsupported' in want[2] or b'warning [' in want[2]:
        result = 'refused: ' + want[2].decode(errors='replace').split(']: ')[1].split('\n')[0]
    else:
        ways = [('--run',), ('--run', '--no-copy'), ('--vm',)]
        for way in ways:
            if ran([v3, *way, path]) != want:
                return f'DIFFERS {" ".join(way)} {path}'
        if ran([v3, '--run', path], MODAL3_CUT_POISON='1') != want:
            return f'DIFFERS with a wrong value in every register: {path}'
        if os.environ.get('C') and ran([v3, '--run', '--backend', 'c', path]) != want:
            return f'DIFFERS as C: {path}'
        result = 'same' if want[0] == 0 else 'same, and it stops'
    os.remove(path)
    return result


if __name__ == '__main__':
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
    if not count.get('same', 0) + count.get('same, and it stops', 0):
        sys.exit('nothing was compared')
    sys.exit(1 if bad else 0)
