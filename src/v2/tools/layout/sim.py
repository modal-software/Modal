#!/usr/bin/env python3
"""EXP-15 (study 8.5, 8.6 row 5): ceiling of a link layout that is stable by content.

Run after `make`, from anywhere:  python3 -I src/v2/tools/layout/sim.py [--jobs 4] [--out DIR]

For every program in examples/run, builds the native x86-64 ELF (no cache: a cached build is the
same file, R75), then builds edited copies (comment, blank line in a body, number in a body, new
global, new error, new unused function, and the same kinds in std). From each ELF it takes every
function: start = entry/first user byte + targets of `call rel32` (objdump), size = distance to the
next start, content hash = hash of the bytes with every call rel32 zeroed (what a relocatable F2
fragment is). Two layouts are simulated for the baseline and the edited build:
  (a) today's: the real ELF, functions in emission order;
  (b) address from the hash and the size class: one band per class, slots by hash (open addressing
      in hash order, so it does not depend on history), bands in ascending class order.
Nothing in the compiler or linker is changed. Limits: see the note in docs/study.md 8.6 row 5."""
import argparse, concurrent.futures as cf, hashlib, json, os, re, struct, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
MODAL = str(ROOT / "modal")
BASE = 0x400000
FIRST = BASE + 0xaf
LINE = re.compile(r'^\s*([0-9a-f]+):\t((?:[0-9a-f]{2} )+)\s*\t(\w+)\s+(.*)$')


def parse_elf(path):
    data = Path(path).read_bytes()
    entry = struct.unpack_from('<Q', data, 24)[0]
    out = subprocess.run(['objdump', '-D', '-b', 'binary', '-mi386:x86-64', '-M', 'intel',
                          '--adjust-vma=0x400000', str(path)], capture_output=True, text=True,
                         env={'LC_ALL': 'C'}).stdout
    calls = []  # (site address, target)
    for ln in out.splitlines():
        m = LINE.match(ln)
        if not m or m.group(3) != 'call':
            continue
        b = m.group(2).split()
        if len(b) != 5 or b[0] != 'e8':
            continue
        t = re.match(r'0x([0-9a-f]+)$', m.group(4).strip())
        if t:
            tgt = int(t.group(1), 16)
            if BASE <= tgt < BASE + len(data):
                calls.append((int(m.group(1), 16), tgt))
    starts = sorted({entry, FIRST} | {t for _, t in calls if t >= FIRST})
    starts = [a for a in starts if a >= FIRST]
    end = BASE + len(data)
    fns = []
    for i, a in enumerate(starts):
        z = starts[i + 1] if i + 1 < len(starts) else end
        fns.append({'addr': a, 'size': z - a})
    for f in fns:
        o = f['addr'] - BASE
        body = bytearray(data[o:o + f['size']])
        f['calls'] = []  # (offset in function, target function index)
        f['raw'] = bytes(body)
    idx = {f['addr']: k for k, f in enumerate(fns)}
    for site, tgt in calls:
        if site < FIRST or tgt not in idx:
            continue
        k = next_fn(fns, site)
        f = fns[k]
        off = site - f['addr']
        if off + 5 > f['size']:
            continue
        f['calls'].append((off, idx[tgt]))
    for f in fns:
        body = bytearray(f['raw'])
        for off, _ in f['calls']:
            body[off + 1:off + 5] = b'\0\0\0\0'
        f['hash'] = int.from_bytes(hashlib.blake2b(bytes(body), digest_size=8).digest(), 'big')
        f['norm'] = bytes(body)
    return {'data': data, 'fns': fns, 'prefix': data[:FIRST - BASE]}


def next_fn(fns, a):
    lo, hi = 0, len(fns) - 1
    while lo < hi:
        mid = (lo + hi + 1) // 2
        if fns[mid]['addr'] <= a:
            lo = mid
        else:
            hi = mid - 1
    return lo


def class_units(u, q):
    if q == 1:
        return 1 << (u - 1).bit_length()
    if u <= 4:
        return u
    step = 1 << ((u - 1).bit_length() - 1 - 2)
    return -(-u // step) * step


def slots_for(n, load):
    if load in ('geo', 'geo4'):  # 8 (geo) or 4 (geo4) sizes per octave: at most 12.5% or 25% over
        m = n + n // (8 if load == 'geo' else 4)
        step = 1 << max(0, m.bit_length() - (4 if load == 'geo' else 3))
        return -(-m // step) * step
    return 1 << max(0, (-(-n // 1) if load == 1.0 else int(-(-n // load))) - 1).bit_length()


def band_layout(build, q, load):
    """Returns (addr by function index, image bytes, text bytes, used bytes, band bytes)."""
    fns = build['fns']
    by = {}
    uniq = {}
    for k, f in enumerate(fns):
        uniq.setdefault(f['hash'], k)
    for h, k in uniq.items():
        cu = class_units(-(-fns[k]['size'] // 16), q)
        by.setdefault(cu, []).append(h)
    slot_addr = {}
    off = len(build['prefix'])
    bands = 0
    for cu in sorted(by):
        hs = sorted(by[cu])
        n = slots_for(len(hs), load)
        taken = {}
        for h in hs:
            s = h % n
            while s in taken:
                s = (s + 1) % n
            taken[s] = h
        for s, h in taken.items():
            slot_addr[h] = BASE + off + s * cu * 16
        off += n * cu * 16
        bands += n * cu * 16
    img = bytearray(off)
    img[:len(build['prefix'])] = build['prefix']
    addr = [slot_addr[f['hash']] for f in fns]
    done = set()
    for k, f in enumerate(fns):
        if f['hash'] in done:
            continue
        done.add(f['hash'])
        body = bytearray(f['norm'])
        for o, t in f['calls']:
            rel = (addr[t] - (addr[k] + o + 5)) & 0xffffffff
            body[o + 1:o + 5] = struct.pack('<I', rel)
        p = addr[k] - BASE
        img[p:p + len(body)] = body
    used = sum(fns[k]['size'] for k in uniq.values())
    return addr, bytes(img), bands, used


def real_layout(build):
    fns = build['fns']
    return [f['addr'] for f in fns], build['data']


def call_rels(build, addr, img):
    """(function hash, offset) -> rel32 value in the image, for every call."""
    d = {}
    for k, f in enumerate(build['fns']):
        for o, _ in f['calls']:
            p = addr[k] - BASE + o + 1
            d[(f['hash'], o)] = struct.unpack_from('<I', img, p)[0]
    return d


def diff_bytes(a, b):
    n = min(len(a), len(b))
    return sum(1 for u, v in zip(a, b) if u != v) + abs(len(a) - len(b))


def compare(base, edit, layout):
    """layout: callable(build)->(addr,img). Returns metrics of edit against base."""
    ba, bi = layout(base)
    ea, ei = layout(edit)
    first = {}
    for k, f in enumerate(base['fns']):
        first.setdefault(f['hash'], []).append(ba[k])
    seen = {}
    matched = same = 0
    changed_fns = 0
    for k, f in enumerate(edit['fns']):
        l = first.get(f['hash'])
        i = seen.get(f['hash'], 0)
        seen[f['hash']] = i + 1
        if l is not None and i < len(l):
            matched += 1
            same += (l[i] == ea[k])
        else:
            changed_fns += 1
    brel = call_rels(base, ba, bi)
    erel = call_rels(edit, ea, ei)
    calls = len(erel)
    patches = sum(1 for key, v in erel.items() if key in brel and brel[key] != v)
    written = sum(f['size'] for k, f in enumerate(edit['fns']) if f['hash'] not in first) + 4 * patches
    return {'fns': len(edit['fns']), 'matched': matched, 'same': same, 'new': changed_fns,
            'calls': calls, 'patches': patches, 'diff': diff_bytes(bi, ei), 'size': len(ei),
            'written': written}


def build_one(src, std, out):
    env = dict(os.environ, MODAL_STD=std)
    env.pop('MODAL_CACHE', None)
    r = subprocess.run([MODAL, '-b', 'native', '--target', 'x86_64-linux', '-o', out, src],
                       capture_output=True, env=env, cwd=ROOT)
    return r.returncode == 0


def numbers(lines):
    c = [i for i, l in enumerate(lines)
         if l.startswith('    ') and '"' not in l and '--' not in l and re.search(r'(?<![\w.\[])\d+(?![\w.\]])', l)]
    if not c:
        return []
    picks = sorted({c[0], c[len(c) // 3], c[2 * len(c) // 3], c[-1]})
    return picks


def bump(line):
    return re.sub(r'(?<![\w.\[])(\d+)(?![\w.\]])', lambda m: str(int(m.group(1)) + 1), line, count=1)


def edits_of(text):
    lines = text.split('\n')
    yield 'comment', '-- zz edit\n' + text
    yield 'global', 'u64 zz_g = 1\n' + text
    yield 'error', 'zz: error\n' + text
    yield 'newfn', 'u64 zz_fn(u64 x) { return x + 1 }\n' + text
    for i, l in enumerate(lines):
        if l.startswith('    ') and l.strip() and not l.strip().startswith('--'):
            yield 'blank', '\n'.join(lines[:i] + [''] + lines[i:])
            break
    for n, i in enumerate(numbers(lines)):
        yield 'number', '\n'.join(lines[:i] + [bump(lines[i])] + lines[i + 1:])
        if n == 1:  # a literal that needs a longer encoding: the function changes size
            yield 'bignum', '\n'.join(lines[:i] + [bump(lines[i]).replace(
                bump(lines[i]).strip(), re.sub(r'(?<![\w.\[])(\d+)(?![\w.\]])', lambda m: str(int(m.group(1)) + 100003), lines[i].strip(), count=1))] + lines[i + 1:])
    for i, l in enumerate(lines):  # one more statement: the function grows by a call
        if l.startswith('    ') and l.strip().startswith('print(') and l.rstrip().endswith(')'):
            yield 'dup', '\n'.join(lines[:i] + [l] + lines[i:])
            break


def work(job):
    prog, kind, text, stdkind = job
    with tempfile.TemporaryDirectory(prefix='layout-') as tmp:
        tmp = Path(tmp)
        std = str(ROOT / 'std')
        src = tmp / 'p.modal'
        if stdkind:
            shutil_std = tmp / 'std'
            subprocess.run(['cp', '-r', str(ROOT / 'std'), str(shutil_std)], check=True)
            f = shutil_std / 'io.modal'
            t = f.read_text()
            f.write_text('-- zz edit\n' + t if stdkind == 'comment' else
                         t.replace('\n    ', '\n\n    ', 1) if stdkind == 'blank' else t)
            std = str(shutil_std)
            src.write_text(Path(prog).read_text())
        else:
            src.write_text(text)
        out = tmp / 'o.elf'
        if not build_one(str(src), std, str(out)):
            return None
        return parse_elf(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--jobs', type=int, default=4)
    ap.add_argument('--out', default=str(Path(__file__).parent / 'results'))
    ap.add_argument('--limit', type=int, default=0)
    a = ap.parse_args()
    progs = sorted(str(p) for p in (ROOT / 'examples/run').glob('*.modal'))
    if a.limit:
        progs = progs[:a.limit]
    configs = {'pow2/load.75': (1, 0.75), 'quarter/load.75': (4, 0.75), 'quarter/load1': (4, 1.0), 'quarter/geo': (4, 'geo'), 'pow2/geo': (1, 'geo'), 'quarter/geo4': (4, 'geo4')}
    rows = []
    skipped = 0
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        base_jobs = {p: ex.submit(work, (p, 'base', Path(p).read_text(), None)) for p in progs}
        jobs = []
        for p in progs:
            b = base_jobs[p].result()
            if b is None:
                continue
            text = Path(p).read_text()
            for kind, t in edits_of(text):
                jobs.append((p, kind, ex.submit(work, (p, kind, t, None))))
            for sk in ('comment', 'blank'):
                jobs.append((p, 'std-' + sk, ex.submit(work, (p, 'std-' + sk, text, sk))))
        for p, kind, fut in jobs:
            e = fut.result()
            if e is None:
                skipped += 1
                continue
            b = base_jobs[p].result()
            row = {'prog': os.path.basename(p), 'kind': kind, 'basefns': len(b['fns']), 'bsize': len(b['data']),
                   'a': compare(b, e, real_layout)}
            for name, (q, load) in configs.items():
                def lay(build, q=q, load=load):
                    ad, im, _, _ = band_layout(build, q, load)
                    return ad, im
                row[name] = compare(b, e, lay)
                _, _, bands, used = band_layout(e, q, load)
                row[name]['empty'] = 1 - used / bands
                row[name]['textreal'] = len(e['data']) - len(e['prefix'])
                row[name]['bands'] = bands
            rows.append(row)
    os.makedirs(a.out, exist_ok=True)
    Path(a.out, 'rows.json').write_text(json.dumps(rows))
    print(len(rows), 'edits measured,', skipped, 'builds refused (not counted)')


if __name__ == '__main__':
    main()
