# mistakes_diff.py [SEED] [N]: programs of the repository with one small mistake put in (a name, a type, a number, a
# `&`, a line taken out): does v3's check refuse what v2's refuses, and accept what it accepts?
# The places of the errors may differ (one mistake gives several, and each compiler goes on its own way): how many do
# is printed, and does not fail the test.
import glob, os, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

TOKEN = re.compile(r'--[^\n]*|"(?:\\.|[^"\\])*"|[A-Za-z_][A-Za-z_0-9]*|\d+|\s+|.', re.S)
NUMERIC = ('u8', 'u16', 'u32', 'u64', 'i32', 'i64', 'bool')
# Where the two are known to differ, and why (docs/v3.md §12 has the ones that wait for a decision):
KNOWN = {
    'has no layout in memory': 'v2 knows the layout of no slice but []u8',
    'no definition of': 'v2 says nothing of a clause whose parameter has an unknown type',
    'reads or writes memory the compiler does not have': 'v3 runs such a function while compiling',
    'is a type, not a function': 'v2 lets a module variable call a type',
    "'bool' is not declared": 'v3 takes it where only the size of the type is asked',
    "'error' is not declared": 'the same',
}


def mistake(r, text):
    words = TOKEN.findall(text)
    names = [i for i, w in enumerate(words) if re.match(r'[A-Za-z_]', w)]
    if len(names) < 8:
        return None
    how = r.randrange(7)
    if how == 6:
        lines = text.split('\n')
        i = r.randrange(len(lines))
        line = lines[i].strip()
        if not line or line.startswith('--') or line.count('{') != line.count('}'):
            return None
        return '\n'.join(lines[:i] + lines[i + 1:])
    among = [names, names, [i for i in names if words[i] in NUMERIC], [i for i, w in enumerate(words) if w.isdigit()],
             [i for i, w in enumerate(words) if w in '&*'], names][how]
    if not among:
        return None
    i = r.choice(among)
    words[i] = ['nope', words[r.choice(names)], r.choice(['u8', 'u64', 'bool', 'i32', '[]u8', '*u64', 'error']),
                r.choice(['true', '"x"', '300', '0', '99999999999', 'nil']), '', '&' + words[i]][how]
    return ''.join(words)


def errors(command, path):
    try:
        r = subprocess.run(command + [path], capture_output=True, text=True, timeout=20, errors='replace')
    except subprocess.TimeoutExpired:
        return None, set(), [], ''
    said = [x for x in (r.stdout + r.stderr).splitlines() if x.startswith('error')]
    return r.returncode, {re.sub(r'^error \[.*?:(\d+):\d+\]: .*$', r'\1', x) for x in said}, said, r.stderr


def main():
    seed, n = int(sys.argv[1]) if len(sys.argv) > 1 else 1, int(sys.argv[2]) if len(sys.argv) > 2 else 4000
    r = random.Random(seed)
    files = glob.glob('examples/**/*.modal', recursive=True) + glob.glob('src/v3/tests/programs/*.modal')
    texts = {}
    for f in sorted(files):
        with open(f) as at:
            text = at.read()
        if '/errors/' not in f and '/.' not in f and len(text) < 12000 and 'import("./' not in text:
            texts[f] = text
    made, names = [], list(texts)
    while len(made) < n:
        f = r.choice(names)
        text = mistake(r, texts[f])
        if text and text != texts[f]:
            made.append((f, text))
    v3, v2 = os.environ.get('MODAL3', './modal3'), os.environ.get('MODAL', './modal')
    count = dict.fromkeys(('same', 'places', 'part', 'known', 'slow'), 0)
    different = 0
    with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(3) as pool:
        def one(k):
            path = os.path.join(folder, 'm%d.modal' % k)
            with open(path, 'w') as at:
                at.write(made[k][1])
            return errors([v2], path), errors([v3, '--check'], path)

        for (f, text), (a, b) in zip(made, pool.map(one, range(n))):
            only = (a[2] if not b[2] else b[2] if not a[2] else [''])[:1]
            if a[0] is None and b[0] == 1:
                count['slow'] += 1  # (v2 goes round a struct that holds itself)
            elif a[0] == b[0] and a[0] in (0, 1):
                count['same' if a[1] == b[1] else 'places'] += 1
            elif 'checked only in part' in b[3]:
                count['part'] += 1
            elif only and any(k in only[0] for k in KNOWN):
                count['known'] += 1
            else:
                different += 1
                if different <= 5:
                    print('%s: v2 %s, v3 %s: %s' % (f, a[0], b[0], (only or [''])[0]))
                    print('\n'.join('  ' + y for x, y in zip(texts[f].split('\n'), text.split('\n')) if x != y)[:300])
    print('mistakes_diff: seed %d, %d programs: %d the same, %d with an error in another line, %d checked only in part, '
          '%d v2 does not end, %d known; %d different'
          % (seed, n, count['same'], count['places'], count['part'], count['slow'], count['known'], different))
    return different != 0


sys.exit(main())
