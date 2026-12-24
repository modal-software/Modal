#!/usr/bin/env python3
"""size_fn.py: per-function bytes of a native x86-64 ELF made by `modal -b native` (no symbols).
usage: size_fn.py ELF [MIRDUMP]   MIRDUMP = output of `modal --mir -b native --target x86_64-linux`
Function starts = the entry point's callees' targets (call/jmp rel32 into the segment); the
segment is code with literals inline, so the disassembly is approximate near literals.
Prints: header (segment size, runtime tail, user bytes), then functions by size."""
import re, struct, subprocess, sys
elf = sys.argv[1]
data = open(elf, 'rb').read()
entry = struct.unpack_from('<Q', data, 24)[0]
base = 0x400000
out = subprocess.run(['objdump', '-D', '-b', 'binary', '-mi386:x86-64', '-M', 'intel',
                      '--adjust-vma=0x400000', elf], capture_output=True, text=True,
                     env={'LC_ALL': 'C'}).stdout
starts = {entry}
for m in re.finditer(r'\t(?:call|jmp)\s+0x([0-9a-f]+)\s*$', out, re.M):
    t = int(m.group(1), 16)
    if base <= t < base + len(data): starts.add(t)
# first user function = first byte after the headers
first = base + 0xaf
starts.add(first)
s = sorted(a for a in starts if a >= first)
end = base + len(data)
fns = [(a, (s[i + 1] if i + 1 < len(s) else end) - a) for i, a in enumerate(s)]
names = []
if len(sys.argv) > 2:
    names = re.findall(r'^fn (\S+)\s+frame', open(sys.argv[2]).read(), re.M)
print(f'file {len(data)} entry {entry:#x} functions {len(fns)} mir_names {len(names)}')
for a, n in sorted(fns, key=lambda x: -x[1]):
    print(f'{n:6d} {a:#x}')
