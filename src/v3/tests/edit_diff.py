#!/usr/bin/env python3
# edit_diff.py [-n EDITS] [-s SEED] [-m MODE] [--keep DIR] [--why] [FILE...]: a program kept open (--open) and
# edited says what a compile from nothing of the file as it is says: the same messages, with the lines and the
# columns, the same output and the same status, to the byte. Each file is edited at random EDITS times, one edit
# over the other, every second one being the undoing of the one before.
# It says how many edits were answered in place, and how many began again; and an edit answered in place that
# made more again than it may (one body; of the functions, those whose text or whose callees' face changed) is
# as wrong as one that answers something else. (from the root, after `make v3`)
import argparse, collections, fcntl, os, pathlib, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

a = argparse.ArgumentParser()
a.add_argument('-n', type=int, default=12)
a.add_argument('-s', type=int, default=1)
a.add_argument('-m', choices=['check', 'run', 'both'], default='both')
a.add_argument('-j', type=int, default=4)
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


class Kept:
    def __init__(self, path, mode):
        self.p = subprocess.Popen([v3, '--open', mode, path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, env=env)
        fd = self.p.stderr.fileno()
        fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) | os.O_NONBLOCK)
        self.got = b''
        self.told = b''

    def answer(self):
        while not re.search(re.escape(MARK) + rb'[^\n]*\n', self.got):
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


def one(job):
    path, mode = job
    rng = random.Random(f'{args.s} {path}')
    text = first = pathlib.Path(path).read_text()
    made, whys, wrong = collections.Counter(), collections.Counter(), []
    fd, new = tempfile.mkstemp('.modal', '.edit_', os.path.dirname(path) or '.')
    os.close(fd)
    pathlib.Path(new).write_text(text)
    kept = Kept(new, mode)
    try:
        before, got = None, kept.answer()
        for i in range(args.n + 1):
            try:
                r = subprocess.run([v3, mode, new], capture_output=True, env=env, timeout=30)
                fresh = r.returncode & 255, r.stdout, r.stderr
            except subprocess.TimeoutExpired:
                break
            what = None
            if got is None:
                what = f'the process ended ({kept.p.wait()})'
            elif got[0] != fresh:
                what = 'another answer'
            elif any(int(got[1].get(k, 0)) > n for k, n in LIMIT.items()):
                what = f'more was made again than it may: {got[1]}'
            if what:
                wrong.append((path, mode, what, before, text, got and got[0], fresh))
                break
            made[got[1]['made']] += i > 0
            if got[2]:
                whys[got[2]] += 1
            if i % 2 and before is not None and rng.random() < 0.8:
                before, text = text, before
            else:
                before, text = text, changed(text, first, rng)
            pathlib.Path(new).write_text(text)
            got = kept.ask()
    finally:
        kept.end()
        os.unlink(new)
    return made, whys, wrong


files = args.files or [str(p) for r in ('examples', 'src/v3/tests') for p in sorted(pathlib.Path(r).rglob('*.modal'))
                       if 'slow_ct' not in str(p) and not p.name.startswith('.')]
modes = {'check': ['--check'], 'run': ['--run'], 'both': ['--check', '--run']}[args.m]
with ThreadPoolExecutor(args.j) as pool:
    done = list(pool.map(one, [(f, m) for m in modes for f in files]))
made, whys = sum((r[0] for r in done), collections.Counter()), sum((r[1] for r in done), collections.Counter())
wrong = [w for r in done for w in r[2]]
print(f'edit_diff: {len(files)} programs, {made["edited"]} edits answered in place, {made["none"]} that changed '
      f'nothing, {made["whole"]} began again; {len(wrong)} different')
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
