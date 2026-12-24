# kinds_diff.py [NAME]: the check of v3 against v2's on programs made of every pair of a few kinds, which no
# example covers one by one:
#   - what keeps an element (a vec, a struct with a body, one with a field, an array, one in another), what the
#     element is (a reference, a struct that holds one, a view), the value given (of a local, through a call,
#     of the module) and where it all is (locals, a parameter, a block, the module);
#   - a type, right or wrong, and the position of the declaration that says it;
#   - a slice, that writes or reads, of every holder, and where it is given;
#   - a path through modules, right or wrong, and the expression of a body it is in;
#   - the default of a parameter, its type and the call that leaves it out.
# In all, about 4,200 programs, in some ten seconds. Compared: the places of the errors (the words may differ, and an error said twice counts once). A program v3
# says that it checks only in part is counted apart. NAME: only the programs with it in their names.
import itertools, os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HEAD = '''print := import("std").io.print
vec := import("std").vec
node: struct { *u64 p, u64 n }
u64 ga = 1
[4]u64 gs = {}
id(p: *u64): *u64 { return p }
'''
ELEMENTS = {'ref': '*u64', 'node': 'node', 'view': '*[..]u64'}
HOLDERS = {  # the declarations, the type, and how the array in it is said
    'vec': ('', 'vec({T})', ''),
    'body': ('hold: struct {{ *[..]{T} , u64 k }}\n', 'hold', ''),
    'named': ('hold: struct {{ *[..]{T} items, u64 k }}\n', 'hold', '.items'),
    'arraybody': ('hold: struct {{ [4]{T} , u64 k }}\n', 'hold', ''),
    'arrayfield': ('hold: struct {{ [4]{T} items, u64 k }}\n', 'hold', '.items'),
    'array': ('', '[4]{T}', ''),
    'nested': ('inner: struct {{ [4]{T} , u64 k }}\nhold: struct {{ [2]inner , u64 k }}\n', 'hold', '[0]'),
}
VALUES = {
    'ref': ['&b', 'id(&b)', '&ga', '&w[1]', 'pp', 'x{I}'],
    'node': ['node{ p: &b, n: 1 }', 'node{ p: id(&b), n: 1 }', 'node{ p: &ga, n: 1 }', 'x{I}'],
    'view': ['w[1..]', '&w', 'gs[1..]', 'x{I}'],
}
LOCALS = '  u64 b = 2\n  [4]u64 w = {}\n  pp := &b\n'
CALLED = 'main(): u8 {\n  {H} y = {}\n  f({A})\n  return 0 }\n'
PLACES = {
    'local': 'main(): u8 {\n' + LOCALS + '  {H} x = {}\n  {S}\n  return 0 }\n',
    'before': 'main(): u8 {\n  {H} x = {}\n' + LOCALS + '  {S}\n  return 0 }\n',
    'block': 'main(): u8 {\n  {H} x = {}\n  if ga == 1 {\n' + LOCALS + '  {S}\n  }\n  return 0 }\n',
    'param': 'f(x: *{H}): u64 {\n' + LOCALS + '  {S}\n  return 0 }\n' + CALLED.replace('{A}', '&y'),
    'given': 'f(x: {H}): u64 {\n' + LOCALS + '  {S}\n  return 0 }\n' + CALLED.replace('{A}', 'y'),
    'module': '{H} x = {}\nmain(): u8 {\n' + LOCALS + '  {S}\n  return 0 }\n',
    'result': 'f(): {T} {\n' + LOCALS + '  {H} x = {}\n  {S}\n  return x{I} }\nmain(): u8 {\n  f()\n  return 0 }\n',
}
ADDRESSES = {
    'address': 'f(): *{T} {\n  {H} x = {}\n  return &x{I} }\nmain(): u8 {\n  f()\n  return 0 }\n',
    'addressp': 'f(x: *{H}): *{T} {\n  return &x{I} }\n' + CALLED.replace('{A}', '&y'),
    'bound': 'f(): *{T} {\n  {H} x = {}\n  q := &x{I}\n  return q }\nmain(): u8 {\n  f()\n  return 0 }\n',
}
TYPES = '''nope *nope [3]nope []nope [..]nope *[..]nope vec(nope) *vec(nope) [n]u64 [k]u64 [0]u8 [3]*u64 *[3]*u64
[2][3]u8 T []T *T text error u64 *pt [3]pt pt vec(pt) *vec(*pt) [4]u8 fn1 k function(u64):~u64 function(nope):~u64
vec pair(u8) pair(nope) pair(u8,~u8) io *pair(pt) other.x nil type void'''.split()
TYPE_HEAD = '''print := import("std").io.print
vec := import("std").vec
io := import("std").io
k: u64 = 3
pt: struct { u64 a }
pair(T: type): struct { T l, T r }
fn1(x: u64): u64 { return x }
'''
END = 'main(): u8 { return 0 }\n'
POSITIONS = {
    'last': 'f(x: {t}): u64 { return 1 }\n' + END,
    'first': 'f({t} x): u64 { return 1 }\n' + END,
    'called': 'f(a: u64, x: {t}, b: u8): u64 { return a }\nmain(): u8 {\n  f(1, 2, 3)\n  return 0 }\n',
    'gives': 'f(): {t} { return 0 }\n' + END,
    'field': 's: struct { u64 a, {t} b }\nmain(): u8 {\n  s x = {}\n  return 0 }\n',
    'fieldlast': 's: struct { a: u64, b: {t} }\n' + END,
    'method': 's: struct { u64 a, m(self, x: {t}): u64 { return 1 } }\n' + END,
    'inbody': 'main(): u8 {\n  {t} x = {}\n  return 0 }\n',
    'variable': '{t} x = {}\n' + END,
    'constant': 'x: {t} = {}\n' + END,
    'generic': 'f(T: type, v: T, x: {t}): T { return v }\nmain(): u8 {\n  f(u8, 1, 1)\n  return 0 }\n',
    'uncalled': 'f(T: type, v: T, x: {t}): T { return v }\n' + END,
    'clause': 'f(x: {t}): u64 { 1: 2, _: 3 }\n' + END,
    'alias': 'al: {t}\nf(x: al): u64 { return 1 }\n' + END,
    'withfn': 'g(f: function(u64): u64, x: {t}): u64 { return f(1) }\n' + END,
}
SLICED = {
    'vec': ('', 'vec(u32)'),
    'body': ('hold: struct { *[..]u32 , u64 k }\n', 'hold'),
    'named': ('hold: struct { *[..]u32 items, u64 k }\n', 'hold'),
    'array': ('', '[4]u32'),
    'arraybody': ('hold: struct { [4]u32 , u64 k }\n', 'hold'),
    'arrayfield': ('hold: struct { [4]u32 items, u64 k }\n', 'hold'),
    'view': ('', '*[..]u32'),
    'readview': ('', '[]u32'),
    'nested': ('inner: struct { [4]u32 , u64 k }\nhold: struct { [2]inner , u64 k }\n', 'hold'),
}
SLICES = """&x[..1] &x[1..] &x[1..2] &x x[1..] &(x)[..1] &x.items[..1] &x[1..][..1] &x[0][..1] &x[0] &(x[1..]) x &x.items
x.items &x[..1][0]""".split()
SLICE_USES = ['w := {E}', '*[..]u32 w = {E}', '[]u32 w = {E}', 'take({E})', 'w := {E}\n  w[0] = 3', 'for q: {E} { }']
SLICE_PLACES = {
    'local': 'main(): u8 {\n  {H} x = {}\n  {S}\n  return 0 }\n',
    'bound': 'main(): u8 {\n  {H} y = {}\n  x := y\n  {S}\n  return 0 }\n',
    'ref': 'main(): u8 {\n  {H} y = {}\n  x := &y\n  {S}\n  return 0 }\n',
    'param': 'f(x: {H}): u8 {\n  {S}\n  return 0 }\n' + END,
    'written': 'f({H} x): u8 {\n  {S}\n  return 0 }\n' + END,
    'given': 'f(x: *{H}): u8 {\n  {S}\n  return 0 }\n' + END,
    'module': '{H} x = {}\nmain(): u8 {\n  {S}\n  return 0 }\n',
    'constant': 'x: {H} = {}\nmain(): u8 {\n  {S}\n  return 0 }\n',
}
# (Left out: a local with the name of an import, which v2 takes for it; and `typeof`, of which v2 says one
# more error after the path's.)
OTHERS = {
    'util.modal': 'limit: u64 = 3\nhelp(x: u64): u64 { return x }\npt: struct { u64 a }\nsub := import("./dom/a")\n',
    'dom/mod.modal': 'helper(x: u64): u64 { return x }\na := import("./a")\n',
    'dom/a.modal': 'one: u64 = 1\npt: struct { u64 a }\n',
    'dom/in/mod.modal': 'implicit_self := true\n',
    'dom/in/a.modal': 'one: u64 = 1\n',
}
PATHS = """util.nope util.nope(1) util.pt.nope util.pt.a util.limit util.limit.nope util.help.nope util.help(1) util.sub.one
util.sub.nope util.sub.nope.more util.pt{~a:~1~} util.nope{~a:~1~} dom.helper(1) dom.a.one dom.a.nope dom.nope dom.nope(1)
panic.nope panic.index import("./util").nope import("./util").limit import("./util").help(2) import("./util").nope(2)
import("./util").(help,~nope) import("./util").(help,~limit) import("./util").nope.(help) import("std").nope
import("std").vec.nope import("std").panic.nope import("./dom/in/a").one import("./dom/in").one (util).nope""".split()
PATH_USES = ['x := {E}', '{E}', 'if {E} == 1 { return 1 }', 'x := 1 + {E}', 'x := util.help({E})', 'u64 x = {E}',
             'x := sizeof({E})', 'for x: {E} { }', 'f := (x: u64): u64 { return {E} }', '3.({E})', 'p := &{E}']
PATH_HEAD = 'util := import("./util")\ndom := import("./dom")\npanic := import("std").panic\n'
DEFAULT_TYPES = 'u8 u64 i8 bool []u8 *u64 error ?u64 pt [2]u8'.split()
DEFAULTS = ['0', '1', '300', '-1', '-129', '99999999999', 'true', 'false', '"x"', '""', '0xff']
DEFAULT_CALLS = ['f(1)', 'x := f(1)', '1.(f)', 'f(1, f(2))', 'f()']


def fill(text, **parts):
    for name, part in parts.items():
        text = text.replace('{%s}' % name, part)
    return text


def programs():
    for element, holder in itertools.product(ELEMENTS, HOLDERS):
        t = ELEMENTS[element]
        declared, h, inside = HOLDERS[holder]
        head, h, at = HEAD + declared.format(T=t), h.format(T=t), inside + '[1]'
        name = element + '_' + holder
        for i, value in enumerate(VALUES[element]):
            value = value.replace('{I}', at)
            steps = ['x%s = %s' % (at, value)]
            if value.startswith('node'):
                steps.append('x%s.p = %s' % (at, value[8:].split(',')[0]))
            if holder == 'vec':
                steps.append('x.push(%s)' % value)
            for place, (j, step) in itertools.product(PLACES, enumerate(steps)):
                yield '%s_%d%d_%s' % (name, i, j, place), head + fill(PLACES[place], H=h, S=step, T=t, I=at)
        for how, text in ADDRESSES.items():
            yield '%s_%s' % (name, how), head + fill(text, H=h, T=t, I=at)
    for (i, t), position, typed in itertools.product(enumerate(TYPES), POSITIONS, (0, 1)):
        head = 'type := import("std").type\n' * typed + TYPE_HEAD
        yield 'type%d%s_%s' % (i, 't' * typed, position), head + fill(POSITIONS[position], t=t.replace('~', ' '))
    for n, (holder, (i, e), place) in enumerate(itertools.product(SLICED, enumerate(SLICES), SLICE_PLACES)):
        declared, h = SLICED[holder]
        use = fill(SLICE_USES[(n + n // len(SLICE_PLACES)) % len(SLICE_USES)], E=e)
        text = HEAD + declared + 'take(w: *[..]u32): u64 { return w.len }\n' + fill(SLICE_PLACES[place], H=h, S=use)
        yield 'slice_%s_%d_%s' % (holder, i, place), text
    for (i, e), (j, use) in itertools.product(enumerate(PATHS), enumerate(PATH_USES)):
        body = 'main(): u8 {\n  %s\n  return 0 }\n' % fill(use, E=e.replace('~', ' '))
        yield 'path_%d_%d' % (i, j), PATH_HEAD + body
    for t, (i, v), (j, call) in itertools.product(DEFAULT_TYPES, enumerate(DEFAULTS), enumerate(DEFAULT_CALLS)):
        text = 'pt: struct { u64 a }\nf(a: u64, x: %s = %s): u64 { return a }\nmain(): u8 {\n  %s\n  return 0 }\n'
        yield 'default_%d_%d_%d' % (DEFAULT_TYPES.index(t), i, j), text % (t, v, call)


def errors(command, path):
    r = subprocess.run(command + [path], capture_output=True, text=True, timeout=30)
    said = r.stdout + r.stderr
    places = {re.sub(r'^error \[.*:(\d+:\d+)\]: .*$', r'\1', x.strip()) for x in said.splitlines() if x.startswith('error')}
    return places, r.returncode, 'checked only in part' in said


def main():
    only = sys.argv[1] if len(sys.argv) > 1 else ''
    made = [p for p in programs() if only in p[0]]
    v3, v2 = os.environ.get('MODAL3', './modal3'), os.environ.get('MODAL', './modal')
    different = accepted = part = 0
    with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(3) as pool:
        for name, text in OTHERS.items():
            os.makedirs(os.path.dirname(os.path.join(folder, name)), exist_ok=True)
            with open(os.path.join(folder, name), 'w') as f:
                f.write(text)

        def one(program):
            path = os.path.join(folder, program[0] + '.modal')
            with open(path, 'w') as f:
                f.write(program[1])
            return program, errors([v2], path), errors([v3, '--check'], path)

        for (name, text), (a, was, _), (b, now, partly) in pool.map(one, made):
            accepted += not a
            if a == b and was in (0, 1) and now in (0, 1):
                continue
            if name.startswith('path_') and was == now == 1 and b and b < a and min(b) == min(a):
                continue  # (v2 goes on to what the wrong path is given to: an error of the same mistake)
            if partly:
                part += 1
                continue
            different += 1
            if different <= 5:
                print('%s: v2 %d %s, v3 %d %s\n%s' % (name, was, sorted(a), now, sorted(b), text))
    print('kinds_diff: %d programs, %d of them good, %d checked only in part; %d different' % (len(made), accepted, part, different))
    return different != 0


sys.exit(main())
