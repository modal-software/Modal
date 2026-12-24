#!/usr/bin/env python3
"""Summarize results/rows.json from sim.py: per edit kind and layout, median / p90 / max."""
import json, statistics, sys
from pathlib import Path
rows = json.loads(Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).parent / 'results' / 'rows.json').read_text())
def q(v, p):
    v = sorted(v); return v[min(len(v) - 1, int(p * len(v)))]
def st(v):
    return f'{statistics.mean(v):9.3f} {statistics.median(v):9.3f} {q(v,.9):9.3f} {max(v):9.3f}'
layouts = ['a'] + [k for k in rows[0] if k not in ('prog', 'kind', 'basefns', 'bsize', 'a')]
body = ('number', 'blank', 'bignum', 'dup')
groups = [('all', None), ('body edits (number, blank, bignum, dup)', body), ('number', ('number',)),
          ('blank', ('blank',)), ('bignum', ('bignum',)), ('dup', ('dup',)), ('comment', ('comment',)), ('global', ('global',)), ('error', ('error',)),
          ('newfn', ('newfn',)), ('std-comment', ('std-comment',)), ('std-blank', ('std-blank',))]
print(f'{len(rows)} edits, {len({r["prog"] for r in rows})} programs; columns: mean median p90 max')
for name, kinds in groups:
    rs = [r for r in rows if kinds is None or r['kind'] in kinds]
    if not rs: continue
    print(f'\n== {name}: {len(rs)} edits')
    for L in layouts:
        m = lambda f: [f(r[L]) for r in rs]
        same = [r[L]['same'] / r[L]['matched'] for r in rs if r[L]['matched']]
        pat = [r[L]['patches'] / r[L]['calls'] for r in rs if r[L]['calls']]
        print(f' [{L}]')
        print('   addresses kept / unchanged fns ', st(same))
        print('   byte diff between executables  ', st(m(lambda x: x['diff'])))
        print('   bytes written (new fns+patches)', st(m(lambda x: x['written'])))
        print('   calls needing a patch / calls  ', st(pat))
        if L != 'a':
            print('   empty space / band bytes       ', st(m(lambda x: x['empty'])))
            print('   band text / real text          ', st([r[L]['bands'] / r[L]['textreal'] for r in rs]))
sized = [r for r in rows if r['kind'] in body and r['a']['size'] != r['bsize']]
print(f'\n== body edits that change the size of the executable: {len(sized)} edits')
for L in layouts:
    same = [r[L]['same'] / r[L]['matched'] for r in sized if r[L]['matched']]
    pat = [r[L]['patches'] / r[L]['calls'] for r in sized if r[L]['calls']]
    print(f' [{L}] kept', st(same), '| patch', st(pat), '| diff', st([r[L]['diff'] for r in sized]),
          '| share of edits with every address kept', round(sum(1 for r in sized if r[L]['same'] == r[L]['matched']) / len(sized), 3))
print('\nfunctions per program (baseline): median', statistics.median(r['basefns'] for r in rows))
