#!/usr/bin/env python3
"""Checks ported NTSC-U site lists against the USA main.dol/StaticR.rel (run on the owner's own machine;
reads the game's code, writes only counts and site addresses)."""
import re, struct, sys
dol, rel, *lists = sys.argv[1:]
REL_LOAD = 0x8050BF60
code = {}
d = open(dol, 'rb').read()
for i in range(7):
    off, addr, size = struct.unpack_from('>I', d, i*4)[0], struct.unpack_from('>I', d, 0x48+i*4)[0], struct.unpack_from('>I', d, 0x90+i*4)[0]
    if size: code[(addr, addr+size)] = d[off:off+size]
r = open(rel, 'rb').read()
nsec, sectab = struct.unpack_from('>II', r, 0x0C)
for i in range(nsec):
    o, sz = struct.unpack_from('>II', r, sectab + i*8)
    if o & 1 and sz:
        a = REL_LOAD + (o & ~1); code[(a, a+sz)] = r[o & ~1:(o & ~1)+sz]
def word(a):
    for (s, e), b in code.items():
        if s <= a < e: return struct.unpack_from('>I', b, a - s)[0]
    return None
for path in lists:
    ok = bad = 0; bads = []
    for line in open(path):
        m = re.match(r'^\s*(deref\s+)?0x([0-9A-F]{8})\s*(.*)$', line)
        if not m: continue
        a = int(m[2], 16); w = word(a); rest = m[3]; op = None if w is None else w >> 26
        if 'player-slot' in path:
            good = (op == 7 and (w & 0xFFFF) == 0xF0) if "deref" not in rest else (op in (32,34,36,38,40,42,44,14) or (op is not None and 32 <= op < 56))
        else:
            kind = rest.split()[1] if len(rest.split()) > 1 else ''
            # scale: mulli / rlwinm (slwi) / add; step: addi / load-store with update; accept any integer ALU or memory op
            good = op in (7, 14, 15, 21, 31) or (op is not None and 32 <= op < 56)
        if good: ok += 1
        else: bad += 1; bads.append('0x%08X op=%s' % (a, op))
    print(path, 'ok', ok, 'bad', bad, bads[:10])
