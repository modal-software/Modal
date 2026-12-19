#!/usr/bin/env python3
"""size_sites.py: the trap/panic sites in native x86-64 ELFs (`modal -b native`), with the bytes
each kind takes: `lea rsi,[rip+9]; mov rdi,..; push rax; call panic` (16 bytes) followed by the
inline message word (8 bytes, panic number in the top byte) and its text. Also the literal
`lea r,[rip+2]; jmp +n` (9 bytes) overhead per inline string and duplicated message texts.
usage: size_sites.py ELF...   Prints per kind: sites, bytes, bytes a shared message would save."""
import re, struct, sys, collections
PAT = re.compile(rb'\x48\x8d\x35\x09\x00\x00\x00...\x50\xe8....', re.S)
tot = collections.defaultdict(lambda: [0, 0, 0])
size = 0
for f in sys.argv[1:]:
    d = open(f, 'rb').read(); size += len(d)
    seen = collections.Counter(); per = collections.defaultdict(list)
    for m in PAT.finditer(d):
        e = m.end(); w = struct.unpack_from('<Q', d, e)[0]
        ln = w & 0xffffffffffff; kind = w >> 56
        if ln > 200 or kind == 0: continue
        txt = d[e + 8:e + 8 + ln]
        per[kind].append(txt)
    for k, ts in per.items():
        c = collections.Counter(ts)
        t = tot[k]
        t[0] += len(ts); t[1] += sum(16 + 8 + len(x) for x in ts)
        t[2] += sum((n - 1) * (8 + len(x)) for x, n in c.items())  # duplicates of the same text
print('total ELF bytes', size)
names = {1: 'panic 1 (bounds?)', 2: 'panic 2', 3: 'panic 3', 4: 'panic 4', 5: 'panic 5', 6: 'panic 6'}
for k, (n, b, s) in sorted(tot.items()):
    print(f'kind {k}: {n} sites, {b} bytes ({100*b/size:.1f}% of ELF), dup text bytes {s}')
