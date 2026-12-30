#!/usr/bin/env python3
# edit_diff.py [-n EDITS] [-s SEED] [-m MODE] [--made N] [--keep DIR] [--why] [FILE...]: a program kept open (--open) and
# edited says what a compile from nothing of the file as it is says: the same messages, with the lines and the
# columns, the same output and the same status, to the byte. Each file is edited at random EDITS times, one edit
# over the other, every second one being the undoing of the one before.
# --made: of N programs made here, where an edit is another body for a function, that calls others, writes what
# it is given, stops, fails: it is nearly always a good program, and says otherwise of itself. Sometimes the edit is
# of another file, that the program imports: of its text, or of whether it is there.
# With --run the functions of the two are compared too, by the hash of the code of each one with what it names
# (MODAL3_FACTS), and the machine code kept is made again and compared, to the byte.
# It says how many edits were answered in place, and how many began again; and an edit answered in place that
# made more again than it may is as wrong as one that answers something else: one body; and of the functions,
# those whose code is another, one for each edit, and those that say why they were asked for (`asked`).
# (from the root, after `make v3`)
import argparse, collections, fcntl, os, pathlib, random, re, select, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

a = argparse.ArgumentParser()
a.add_argument('-n', type=int, default=12)
a.add_argument('-s', type=int, default=1)
a.add_argument('-m', choices=['check', 'run', 'both'], default='both')
a.add_argument('-j', type=int, default=4)
a.add_argument('--made', type=int, default=0, metavar='N')
a.add_argument('--keep', metavar='DIR')
a.add_argument('--why', action='store_true', help='why the edits that were not answered in place were not')
a.add_argument('files', nargs='*')
args = a.parse_args()
src = pathlib.Path(__file__).with_name('keys_diff.py').read_text()
scope = {'re': re}  # (the same edits as the other judge's)
exec(src[src.index('TOKEN = '):src.index('STRUCT = ')], scope)
edited = scope['edited']
v3 = os.path.abspath(os.environ.get('V3', './modal3'))
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
env.setdefault('MODAL_JOBS', '2')
MARK = b'\x01== '
LIMIT = {'bodies': 1}
LONG = 5  # seconds: what a program may take


# The functions of a program: whose each is, and the hash of its code.
def facts(path):
    lines = open(path, errors='replace').read().split('\n')[:-1] if os.path.exists(path) else []
    return collections.Counter(' '.join([x[0]] + x[3:5]) for x in (l.split(' ') for l in lines))


# ... and of its code as it runs, after the gate.
def gated(path):
    return collections.Counter(open(path + '.gated', errors='replace').read().split('\n')) if os.path.exists(path + '.gated') else None


class Kept:
    def __init__(self, path, mode, facts):
        self.p = subprocess.Popen([v3, '--open', mode, path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, env=dict(env, MODAL3_FACTS=facts))
        fd = self.p.stderr.fileno()
        fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) | os.O_NONBLOCK)
        self.got = b''
        self.told = b''

    def answer(self):
        while not re.search(re.escape(MARK) + rb'[^\n]*\n', self.got):
            if not select.select([self.p.stdout], [], [], 4 * LONG)[0]:
                return None  # (the program does not end)
            more = os.read(self.p.stdout.fileno(), 1 << 16)
            self.errors()
            if not more:
                return None
            self.got += more
        self.errors()
        out, rest = self.got.split(MARK, 1)
        mark, self.got = rest.split(b'\n', 1)
        told, self.told = self.told, b''
        status, said = mark.decode().split(' ', 1)
        said, why = said.split(' why=')
        return (int(status), out, told), dict(x.split('=') for x in said.split()), why

    def errors(self):
        while True:
            try:
                more = os.read(self.p.stderr.fileno(), 1 << 16)
            except BlockingIOError:
                return
            if not more:
                return
            self.told += more

    def ask(self):
        self.p.stdin.write(b'\n')
        self.p.stdin.flush()
        return self.answer()

    def end(self):
        self.p.stdin.close()
        self.p.kill()
        self.p.wait()


# An edit, in the braces of something four times in five: most are written there, and it is what is asked of.
def changed(text, first, rng):
    for _ in range(8 if rng.random() < 0.8 else 1):
        try:
            new = edited(text, rng)
        except IndexError:  # (nothing is left of it)
            return first
        at = len(os.path.commonprefix([text, new]))
        if text.count('{', 0, at) > text.count('}', 0, at):
            break
    return new


HEAD = '''print := import("std").io.print
beside := import("beside")
assert := import("std").assert
e1: error
e2: error
u64 g0 = 3
u64 g1
u64 g2 = 9
u64 fuel
pair: struct { u64 a, u64 b }
arena: struct {
    u64 used,
}
start(self: arena): self {
    self.used = 0
    return &self
}
grab(self: arena, n: u64): u64 {
    at := self.used
    self.used = self.used + n
    return at
}
where(n: u64, site: site): u64 {
    print(site, n)
    return n
}
'''
ASKS = '''fails(a: u64): u64, error {
    if a > 3 { return e1 }
    return a
}
asks(a: u64): u64 {
    x, e := fails(a)
    if e {
        nil: return x
        e1: return 1
    }
    return 0
}
'''  # (what a function can fail with is asked of the graph of calls: it is closed)
KINDS = {  # its parameters, what of them is a number, and what it gives
    'p': ('(a: u64, b: u64): u64', ['a', 'b'], 0),
    'f': ('(a: u64): u64, error', ['a'], 1),
    'r': ('(x: *u64, a: u64): u64', ['a', '*x'], 0),
    's': ('(pair q, a: u64): u64', ['a', 'q.a', 'q.b'], 0),
    'm': ('(arena: arena, a: u64): u64, error', ['a'], 1),
    'u': ('(a: u64): u64', ['a'], 0),
    'n': ('(a: u64): u64', ['a'], 0),  # a loop: with a number given it runs while compiling, and is not copied
    'k': ('(a: u64): u64', ['a'], 0),  # it runs two of the `u` before it, each a branch of a fork
}


class Made:
    def __init__(self, rng):
        self.rng = rng
        self.kinds = [rng.choice('pppffrrssmmuukknnn') for _ in range(rng.randrange(4, 14))]
        self.bodies = [self.body(i) for i in range(len(self.kinds))]
        self.before, self.asks, self.wrong = None, rng.random() < 0.8, None
        self.last = [f'    {l}\n' for i in range(len(self.kinds)) for l in self.call(i, str(i % 5), f'v{i}')]

    def text(self):
        fns = [f'{k}{i}{KINDS[k][0]} {{\n{b}}}\n' for i, (k, b) in enumerate(zip(self.kinds, self.bodies))]
        shown = ''.join(f'    print({i}, v{i})\n' for i in range(len(self.kinds)))
        return HEAD + ASKS * self.asks + ''.join(fns) + 'main() {\n    print(asks(2))\n' * self.asks + 'main() {\n' * (not self.asks) + '    print(beside.other(3))\n    arena := arena.start()\n' + ''.join(self.last) + shown + '    print(arena.used)\n}\n'

    # The other files: `import("beside")` is the file beside the program, and that of the folder above when it is not
    # there. One of them has another text (of the same length), or is not there any more, or is there again.
    def files(self, folder):
        near, far = folder / 'beside.modal', folder.parent / 'beside.modal'
        file = self.wrong or (self.rng.choice([near, far]) if far.exists() else far)
        if file == near and near.exists() and self.rng.random() < 0.5:
            near.unlink()
            self.wrong = None
        else:
            self.wrong = file if not self.wrong and self.rng.random() < 0.3 else None
            more = ', b: u64' if self.wrong else ''  # (the call of it is an error, until the next edit)
            file.write_text(f'other(a: u64{more}): u64 {{\n    return a * {self.rng.randrange(10)}\n}}\n')

    # The other one it had, one more line in one, or another one.
    def change(self):
        turn = self.rng.random()
        if self.before and turn < 0.3:
            i, body = self.before
        elif turn < 0.6:
            i = self.rng.randrange(len(self.kinds))
            line = self.rng.choice(['print("more", a)', 'assert(a < 1000)', 'where(a)', f'n{len(self.bodies[i])} := 7 / (a + 1)', ''] +
                                   ([] if self.kinds[i] in 'un' else ['g2 = a + g1']))
            body = f'    {line}\n' + self.bodies[i]
        else:
            i = self.rng.randrange(len(self.kinds))
            body = self.body(i)
        self.before = i, self.bodies[i]
        self.bodies[i] = body
        return self.text()

    # The lines that call function i and leave a number in `to`.
    def call(self, i, given, to):
        k = self.kinds[i]
        if k in 'uk':
            return [f'{to}x, {to}e := {k}{i}({given})', f'{to} := {to}e.(nil: {to}x, _: 55)']
        if k == 'n':
            return [f'{to} := n{i}({given})']
        if k == 'p':
            return self.rng.choice([[f'{to} := p{i}({given}, 2)'], [f'{to}x, {to}e := p{i}({given}, 1)', f'{to} := {to}e.(nil: {to}x, _: 77)']])
        if k == 'r':
            return [f'u64 {to}r = {given}', f'{to} := r{i}(&{to}r, 3) + {to}r']
        if k == 's':
            return [f'pair {to}q = pair{{ a: {given}, b: 4 }}', f'{to} := s{i}({to}q, 5) + {to}q.a']
        said = [f'print("came", {to}e)'] if self.rng.random() < 0.4 else []
        return [f'{to}x, {to}e := {k}{i}({given})', *said, f'{to} := {to}e.(nil: {to}x, _: 99)']

    def body(self, i):
        rng, k = self.rng, self.kinds[i]
        _, names, fails = KINDS[k]
        names, lines = list(names), []
        if k == 'n':
            more = [j for j in range(i) if self.kinds[j] == 'n']
            term = f'n{rng.choice(more)}(i)' if more and rng.random() < 0.5 else rng.choice(['a', 'i', '7'])
            return f'    u64 t = {rng.randrange(9)}\n    for i: 1..{rng.randrange(1, 9)} {{ t = t * 3 + {term} }}\n    return t {rng.choice("+*")} 100 / {rng.choice(["a", "3", "5"])}\n'
        number = lambda: rng.choice(names + ['1', '2', str(rng.randrange(300))])
        for n in range(rng.randrange(0, 5)):
            what = rng.randrange(16)
            others = [j for j in range(i) if (k == 'm' or self.kinds[j] != 'm') and (k != 'u' or self.kinds[j] == 'u')]
            if k == 'u' and what == 4:
                continue  # (a branch of a fork writes nothing that others see)
            if what < 3 and others:
                j = rng.choice(others)
                lines += self.call(j, number(), f'c{n}')
                names.append(f'c{n}')
            elif what < 4:
                lines.append(f'print("{rng.choice(["one", "two", "a longer text of its own", str(rng.randrange(1000))])}", {number()})')
            elif what < 5:
                lines.append(f'g{rng.randrange(3)} = {number()} + 1')
            elif what < 6:
                names.append(f'g{rng.randrange(3)}')
            elif what < 7:
                lines.append(f'assert({number()} < {rng.choice([1, 1000, 1000000])})')
            elif what < 8:
                lines.append('')
            elif what < 9:
                lines.append(f'd{n} := {rng.randrange(1000)} / ({number()} + {rng.choice([0, 1, 1])})')
                names.append(f'd{n}')
            elif what > 11 and k != 'u':  # any other, those after it too: a few times, as it may be a circle
                j = rng.choice([j for j in range(len(self.kinds)) if k == 'm' or self.kinds[j] != 'm'])
                lines += ['if fuel < 9 {', '    fuel = fuel + 1'] + ['    ' + l for l in self.call(j, number(), f'c{n}')]
                lines += [f'    g1 = c{n}', '}']
            elif what == 11:
                lines.append(f'w{n} := where({number()})')
                names.append(f'w{n}')
            elif k in 'rs':
                lines.append({'r': '*x = *x + ', 's': 'q.a = q.b + '}[k] + number())
            elif k == 'm':
                lines.append(f't{n} := arena.grab({number()})')
                names.append(f't{n}')
            elif k == 'p' and not any('(' in l for l in lines):
                lines.append(f'if a > 0 {{ return p{i}(a / 2, b) + 1 }}')
        branches = [j for j in range(i) if self.kinds[j] == 'u'] if k == 'k' else []
        if branches:
            lines.append(f'o := a.pair{{ a: u{rng.choice(branches)}, b: u{rng.choice(branches)} }}')
            names += ['o.a', 'o.b']
        if fails and rng.random() < 0.6:
            lines.append(f'if {number()} > {rng.randrange(4)} {{ return {rng.choice(["e1", "e2"])} }}')
        lines.append(f'return {number()} {rng.choice("+*")} {number()}')
        return ''.join(f'    {l}\n' if l else '\n' for l in lines)


def one(job):
    path, mode = job
    rng = random.Random(f'{args.s} {path}')
    maker = Made(rng) if isinstance(path, int) else None
    folder = pathlib.Path(tempfile.mkdtemp(prefix='made')) / 'in' if maker else None
    if maker:
        folder.mkdir()
        path = str(folder / f'made{path}')
        maker.files(folder)
    text = first = maker.text() if maker else pathlib.Path(path).read_text()
    made, whys, wrong = collections.Counter(), collections.Counter(), []
    fd, new = tempfile.mkstemp('.modal', '.edit_', os.path.dirname(path) or '.')
    os.close(fd)
    pathlib.Path(new).write_text(text)
    has, wants = (os.path.join(tempfile.gettempdir(), os.path.basename(new) + x) for x in ('.kept', '.fresh'))
    kept = Kept(new, mode, has)
    work = collections.Counter()
    try:
        before, had, since = None, None, 0  # since: edits that were not lowered yet (there was an error)
        for i in range(args.n + 1):
            for f in (wants, wants + '.gated'):
                if os.path.exists(f):
                    os.unlink(f)
            try:
                r = subprocess.run([v3, mode, new], capture_output=True, stdin=subprocess.DEVNULL,
                                   env=dict(env, MODAL3_FACTS=wants), timeout=LONG)
                fresh = r.returncode & 255, r.stdout, r.stderr
            except subprocess.TimeoutExpired:
                break
            got = kept.ask() if i else kept.answer()
            wanted = facts(wants)
            what, since = None, since + 1
            if got is None:
                what = f'no answer (the process ended: {kept.p.poll()})'
            elif got[0] != fresh:
                what = 'another answer'
            elif any(int(got[1].get(k, 0)) > n for k, n in LIMIT.items()):
                what = f'more was made again than it may: {got[1]}'
            elif wanted and facts(has) != wanted:
                what = f'other functions: {(facts(has) - wanted) + (wanted - facts(has))}'
            elif wanted and gated(has) != gated(wants):
                what = f'other code: {(gated(has) - gated(wants)) + (gated(wants) - gated(has))}'
            elif got[1]['made'] == 'edited' and wanted and had:
                lowered, asked, other = int(got[1]['lowered']), int(got[1]['asked']), sum((wanted - had).values())
                work.update(lowered=lowered, asked=asked, other=other, patched=int(got[1]['patched']), ran=1)
                if lowered - asked > other + since:
                    what = f'more functions were made again than the {other} that are others: {got[1]}'
            if what:
                wrong.append((path, mode, what, before, text, got and got[0], fresh))
                break
            made[got[1]['made']] += i > 0
            if got[2]:
                whys[got[2]] += 1
            had = wanted or had if got[1]['made'] != 'whole' else wanted
            since = 0 if wanted else since
            if maker and (maker.wrong or rng.random() < 0.1):
                maker.files(folder)
            elif maker:
                before, text = text, maker.change()
            elif i % 2 and before is not None and rng.random() < 0.8:
                before, text = text, before
            else:
                before, text = text, changed(text, first, rng)
            pathlib.Path(new).write_text(text)
    finally:
        kept.end()
        for f in (new, has, wants, has + '.gated', wants + '.gated'):
            if os.path.exists(f):
                os.unlink(f)
        if maker:
            shutil.rmtree(folder.parent)
    return made, whys, wrong, work


files = args.files or list(range(args.made)) or [str(p) for r in ('examples', 'src/v3/tests') for p in sorted(pathlib.Path(r).rglob('*.modal'))
                       if 'slow_ct' not in str(p) and not p.name.startswith('.')]
modes = {'check': ['--check'], 'run': ['--run'], 'both': ['--check', '--run']}[args.m]
with ThreadPoolExecutor(args.j) as pool:
    done = list(pool.map(one, [(f, m) for m in modes for f in files]))
made, whys = sum((r[0] for r in done), collections.Counter()), sum((r[1] for r in done), collections.Counter())
wrong = [w for r in done for w in r[2]]
print(f'edit_diff: {len(files)} programs, {made["edited"]} edits answered in place, {made["none"]} that changed '
      f'nothing, {made["whole"]} began again; {len(wrong)} different')
work = sum((r[3] for r in done), collections.Counter())
if work['ran']:
    print(f'  {work["ran"]} of them were lowered: {work["other"]} functions were others, {work["lowered"]} were made '
          f'again ({work["asked"]} asked for by a callee or a line), {work["patched"]} calls were filled in again')
if args.why:
    for why, n in whys.most_common():
        print(f'  {n:6} {why}')
for i, (path, mode, what, x, y, got, fresh) in enumerate(wrong[:12]):
    print(f'  DIFF {path} {mode}: {what}')
    if args.keep:
        os.makedirs(args.keep, exist_ok=True)
        for name, t in ('was', x), ('now', y):
            pathlib.Path(args.keep, f'{i}{name}.modal').write_text(t or '')
        for name, r in ('got', got), ('fresh', fresh):
            pathlib.Path(args.keep, f'{i}{name}.txt').write_text(repr(r).replace('\\n', '\n'))
sys.exit(bool(wrong))
