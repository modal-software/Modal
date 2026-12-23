# errors_diff.py [PROGRAMS] [SEED]: what can come back from each function, against a model of its own.
# Programs of functions that call one another, in one file or in several that import each other: with
# recursions, calls that are jumps, divisions, errors that go up, are caught, or are caught and read by
# nobody, functions made once per type and literals. For each one the model below works out what an error
# can be (to be the same as the `errors:` of --sig), and which `x, y := f()` can only give nil (as many
# as the warnings). v3 is to say both, and the very same text with 1 worker and with 4 in drawn orders.
#   V3=./modal3 V2=./modal python3 src/v3/tests/errors_diff.py 300
# (from the root, after `make modal3`. With V2, the programs where nothing goes round and nothing is made
# once per type are asked of v2 too: what v2 says of the others depends on which body it checks first.
# Those that differ are kept.)
import os, random, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

v3 = os.path.abspath(os.environ.get('V3', './modal3'))
v2 = os.environ.get('V2') and os.path.abspath(os.environ['V2'])
programs = int(sys.argv[1]) if len(sys.argv) > 1 else 300
seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
env = dict(os.environ, MODAL_STD=os.environ.get('MODAL_STD', os.getcwd() + '/std'))
env.pop('TEAR_JITTER', None)
folder = tempfile.mkdtemp(prefix='errors_diff.')
HEAD = '''print := import("std").io.print
type := import("std").type
e1: error
e2: error
P: struct {
    u64 x
    u64 y
}
'''


class Fn:  # one function, or one it is made into for a type
    def __init__(self, frame=False, division=False, errors=()):
        self.frame = frame
        self.own = ({'panic.division'} if division else set()) | set(errors)
        self.calls = []  # (whom, does an error go up, does a panic, does it stay a call, does nobody read it)

    def reads_none(self):  # the error of one that says it can fail, whatever it does
        self.own.add('panic.unhandled')


def closed(fns):
    """name -> what can come back from it"""
    reach = {}
    for f in fns:
        seen, work = set(), [f]
        while work:
            for c in fns[work.pop()].calls:
                if c[0] not in seen:
                    seen.add(c[0])
                    work.append(c[0])
        reach[f] = seen
    back = {f: set(d.own) for f, d in fns.items()}
    for f, d in fns.items():  # a recursion with a call that stays a call can fill the stack
        if any((stays or d.frame) and f in reach[g] for g, _, _, stays, _ in d.calls):
            back[f].add('panic.stack')
    more = True
    while more:
        more = False
        for f, d in fns.items():
            for g, errors, panics, _, unread in d.calls:
                up = {e for e in back[g] if (panics if e.startswith('panic.') else errors)}
                up |= {'panic.unhandled'} if unread and back[g] else set()
                more |= not up <= back[f]
                back[f] |= up
    return back, any(f in reach[f] for f in fns)


def made(r):
    n, nfiles, many = r.randrange(3, 40), r.choice([1, 1, 2, 3]), r.choice([0, .2])
    back = r.choice([0, 0, .1, .3])
    home = [r.randrange(nfiles) for _ in range(n)]
    fails = [r.random() < .25 for _ in range(n)]
    types = [r.random() < many and not fails[i] for i in range(n)]
    fns, asks, text = {}, [], [[] for _ in range(nfiles)]  # asks: (file, a mark in its text, whom)
    ring = [i for i in range(n) if home[i] == 0 and not fails[i] and not types[i]][:r.choice([0, 0, 0, 0, 1, 2, 3])]
    after = dict(zip(ring, ring[1:] + ring[:1]))  # (a recursion where every call is a jump: a loop)
    for i in range(n):
        at, b, whom = home[i], [], []
        frame, division = r.random() < .2, r.random() < .15
        if frame:
            b.append('p := P{ x: a, y: a }\nt = t + p.x')
        if division:
            b.append('t = t + 100 / (a + %d)' % r.randrange(2))
        errors = {'e%d' % r.randrange(1, 3) for _ in range(r.randrange(3))} if fails[i] else set()
        b += ['if a == %d { return %s }' % (r.randrange(9), e) for e in sorted(errors)]
        lits, blind, last = {}, set(), 'return t'

        def call(j, arg):
            of = r.choice(['u8', 'u64', 'i32']) if types[j] else None
            name = '%sf%d' % ('' if home[j] == at else 'm%d.' % home[j], j)
            return ('f%d' % j, of), '%s(%s%s)' % (name, of + ', 3, ' if of else '', arg)

        if i in after:
            g, c = call(after[i], 'a / 2')
            last = 'return ' + c
            whom.append((g, False, True, False, False))
        for k in range(r.randrange(4)):
            j = r.randrange(n) if r.random() < back else r.randrange(i) if i else None
            if j is None:
                continue
            how = r.random()
            if fails[j] and fails[i] and how < .4:
                g, c = call(j, 'a / 2')
                b.append('x%d := %s\nt = t + x%d' % (k, c, k))
                whom.append((g, True, True, True, False))
            elif not fails[j] and how < .3:
                g, c = call(j, 'a / 2')
                b.append('t = t + ' + c)
                whom.append((g, False, True, True, False))
            elif not fails[j] and how < .5 and not types[j] and last == 'return t':
                g, c = call(j, 'a / 2')
                last = 'return ' + c
                jumps = home[j] == at and not fails[i] and not types[i]
                whom.append((g, False, True, not jumps, False))
            else:
                mark = '%d.%d' % (i, k)
                literal, read = how > .85, r.choice(['!=', '!=', 'if', '.', None])
                g, c = call(j, 'b' if literal else 'a / 2')
                use = {'!=': 'if y%d != nil { %s }', 'if': 'if y%d {\n    nil: %s\n    _: %s\n}'}.get(read)
                one = 'return 1' if literal else 't = t + 1'
                use = use and (use % ((k, one) if read == '!=' else (k, one.replace('1', '2'), one)))
                lines = 'x%d, y%d := %s -- %s' % (k, k, c, mark)
                if read == '.':
                    use = '%sy%d.(nil: x%d, _: 9)' % ('return ' if literal else 't = t + ', k, k)
                body = lines + ('\n' + use if use else '')
                if literal:
                    if read != '.':
                        body += '\nreturn x%d' % k if read != 'if' else ''
                    b.append('h%d := (b: u64): u64 {\n    %s\n}\nt = t + h%d(a / 2)' % (k, body.replace('\n', '\n    '), k))
                    lits[k] = (g, False, False, True, not read)
                    whom.append(('h', k))
                else:
                    b.append(body + '\nt = t + x%d' % k)
                    whom.append((g, False, False, True, not read))
                if not fails[j]:
                    asks.append((at, mark, g))
                elif not read:
                    blind.add(k if literal else None)
        body = '\n'.join(['u64 t = a', 'if a == 0 { return 1 }'] + b + [last]).replace('\n', '\n    ')
        text[at].append('f%d(%sa: u64): u64%s {\n    %s\n}\n' % (
            i, 'T: type, v: T, ' if types[i] else '', ', error' if fails[i] else '', body))
        for of in ['u8', 'u64', 'i32'] if types[i] else [None]:
            f = fns['f%d' % i, of] = Fn(frame, division, errors)
            f.calls = [((i, of, w[1]), False, True, True, False) if w[0] == 'h' else w for w in whom]
            for k, w in lits.items():
                fns[i, of, k] = Fn()
                fns[i, of, k].calls = [w]
            for k in blind:
                (f if k is None else fns[i, of, k]).reads_none()
    roots = r.sample(range(n), min(n, r.randrange(1, 6)))
    main = []
    for i in roots:
        name = '%sf%d(%s3)' % ('' if home[i] == 0 else 'm%d.' % home[i], i, 'u8, 3, ' if types[i] else '')
        main.append('    x%d, y%d := %s -- main.%d\n    if y%d != nil { return 1 }\n    print(x%d)\n' % (i, i, name, i, i, i))
        if not fails[i]:
            asks.append((0, 'main.%d' % i, ('f%d' % i, 'u8' if types[i] else None)))
    for at in range(nfiles):
        r.shuffle(text[at])
    text[0].insert(r.randrange(len(text[0]) + 1), 'main(): u8 {\n%s    return 0\n}\n' % ''.join(main))
    # a function made once per type is made for those it is called with, from one that is made
    alive, work = set(), [f for f in fns if len(f) == 2 and f[1] is None] + [
        ('f%d' % i, 'u8') for i in roots if types[i]]
    while work:
        f = work.pop()
        if f not in alive:
            alive.add(f)
            work += [c[0] for c in fns[f].calls]
    fns = {f: d for f, d in fns.items() if f in alive}
    names = ['main.modal' if at == 0 else 'm%d.modal' % at for at in range(nfiles)]
    out = {}
    for at in range(nfiles):
        others = ''.join('m%d := import("./%s")\n' % (o, names[o]) for o in range(nfiles) if o != at)
        out[names[at]] = HEAD + others + ''.join(text[at])
    can, circle = closed(fns)
    never = set()
    for at, mark, g in asks:
        line = next((k for k, l in enumerate(out[names[at]].split('\n'), 1) if l.endswith('-- ' + mark)))
        whose = int(mark.split('.')[0]) if not mark.startswith('main') else None
        asked = whose is None or any(('f%d' % whose, of) in alive for of in ['u8', 'u64', 'i32', None])
        if asked and not can[g]:
            never.add((names[at], line))
    return out, never, {f: s for f, s in can.items() if len(f) == 2}, circle, circle or nfiles > 1 or any(types)


def says(binary, args, path, **more):
    try:
        p = subprocess.run([binary] + args + [path], env=dict(env, **more), capture_output=True, timeout=30, text=True)
        return p.stdout, p.stderr, p.returncode
    except subprocess.TimeoutExpired:
        return '', 'it did not end', -1


def warned(text):
    return {(os.path.basename(f), int(l)) for f, l in
            re.findall(r"^warning \[(.*):(\d+):\d+\]: '\w+' is always nil", text, re.M)}


def listed(text):
    """(name, type) -> the errors of --sig"""
    can, now = {}, None
    for l in text.split('\n'):
        head = re.match(r' +(f\d+)\((?:type, (\w+), )?', l)
        if head and 'generic:' not in l:
            now = head.group(1), head.group(2)
            can[now] = set()
        elif l.strip().startswith('errors: ') and now:
            can[now] = set(l.split(': ', 1)[1].split(', '))
        elif not l.startswith('      '):
            now = None
    return can


def check(i):
    where = '%s/%d' % (folder, i)
    os.mkdir(where)
    out, never, can, circle, beyond = made(random.Random(seed * 1000003 + i))
    for name, text in out.items():
        with open('%s/%s' % (where, name), 'w') as f:
            f.write(text)
    path = where + '/main.modal'
    one = says(v3, ['--sig', '--warn'], path, MODAL_JOBS='1')
    why = []
    if one[2]:
        why.append('it is not a good program: ' + one[1][:300])
    if warned(one[1]) != never:
        why.append('always nil: only v3 %s, only the model %s' % (sorted(warned(one[1]) - never), sorted(never - warned(one[1]))))
    sig = listed(one[0])
    if sig != can and not one[2]:
        f = next(f for f in sorted(set(sig) | set(can), key=str) if sig.get(f) != can.get(f))
        why.append('%s: v3 %s, the model %s' % (f, sorted(sig.get(f, ['not there'])), sorted(can.get(f, ['not there']))))
    for k in range(3):
        if says(v3, ['--sig', '--warn'], path, MODAL_JOBS='4', TEAR_JITTER=str(1 + (i + k) % 50)) != one:
            why.append('4 workers say another thing')
    plain = says(v3, ['--check', '--warn'], path, MODAL_JOBS='4')
    if warned(plain[1]) != never:
        why.append('--check does not warn as --sig')
    if v2 and not beyond and warned(says(v2, ['--warn', '--eager'], path)[1]) != never:
        why.append('v2 says another thing')
    if not why:
        shutil.rmtree(where)
    return why, path, len(never), len(can), sum('panic.unhandled' in s for s in can.values()), circle, beyond


# where a limit of build.modal says a function can stop the program: for an error that comes back unread,
# in the function that does not read it, not in the one it comes from (v2 says the same)
REASON = {
    'build.modal': 'build := import("std").build\nnet := build.domain("net").allow("prints")\n',
    'net/mod.modal': 'version := "0.1.0"\n',
    'net/wire.modal': 'far(n: u64): u64 { return 100 / n }\nhalf(n: u64): u64 {\n    x, e := far(n)\n    return x\n}\n'
                      'outer(n: u64): u64 { return half(n) + 1 }\n',
    'main.modal': 'wire := import("./net/wire")\nmain(): u8 { return u8(wire.outer(4)) }\n'}


def reason():
    where = folder + '/reason'
    os.makedirs(where + '/net')
    for name, text in REASON.items():
        with open('%s/%s' % (where, name), 'w') as f:
            f.write(text)
    wrong = [b for b in filter(None, [v3 + ' --check', v2]) if "(a panic can stop the program, through 'half', wire.modal:2)"
             not in says(b.split()[0], b.split()[1:], where + '/main.modal')[1]]
    if not wrong:
        shutil.rmtree(where)
    return [(where + '/main.modal', ['the reason is another one: ' + b]) for b in wrong]


with ThreadPoolExecutor(3) as pool:
    done = list(pool.map(check, range(programs)))
wrong = [(d[1], d[0]) for d in done if d[0]] + reason()
print('errors_diff: %d programs (%d where something goes round%s), %d functions, %d can stop for an error nobody read, '
      '%d errors are always nil; %d different' % (
          programs, sum(d[5] for d in done), ', %d asked of v2' % sum(not d[6] for d in done) if v2 else '',
          sum(d[3] for d in done), sum(d[4] for d in done), sum(d[2] for d in done), len(wrong)))
for path, why in wrong[:10]:
    print('DIFF %s: %s' % (path, '; '.join(why)))
if not wrong:
    os.rmdir(folder)
sys.exit(bool(wrong))
