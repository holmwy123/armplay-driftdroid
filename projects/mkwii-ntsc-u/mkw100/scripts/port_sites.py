#!/usr/bin/env python3
"""MKW100's PAL site lists -> NTSC-U (RMCE01): each address moves with the function it's in
(PAL MAP.txt function -> the same function in our NTSC-U MAP.txt, same offset inside it), else by
the mkw-sp chunk table (region_port.json). Every result is checked later against the USA binaries."""
import bisect, json, re, sys
pal_map, usa_map, port_json, src, dst = sys.argv[1:6]
def load_map(p):
    out = []
    for l in open(p):
        if l.startswith('#') or not l.strip(): continue
        a, _, name = l.rstrip('\n').partition(' ')
        out.append((int(a, 16), name.strip()))
    return sorted(out)
pal = load_map(pal_map); usa = load_map(usa_map)
pal_starts = [a for a, _ in pal]
usa_by_name = {}
for a, n in usa:
    usa_by_name.setdefault(n, []).append(a)
pj = json.load(open(port_json))
chunks = sorted((int(s, 16), int(e, 16), int(d, 16)) for s, e, d in pj['chunks'])
def by_chunk(a):
    for s, e, d in chunks:
        if s <= a < e: return a - s + d
    return None
stats = {'function': 0, 'chunk': 0, 'none': 0, 'disagree': 0}
def port(a):
    i = bisect.bisect_right(pal_starts, a) - 1
    c = by_chunk(a)
    if i >= 0:
        start, name = pal[i]
        cand = usa_by_name.get(name) or usa_by_name.get('0x%08x' % start) or []
        if len(cand) == 1:
            u = cand[0] + (a - start)
            if c is not None and c != u: stats['disagree'] += 1
            stats['function'] += 1; return u
    if c is not None: stats['chunk'] += 1; return c
    stats['none'] += 1; return None
out = []; missing = []
for line in open(src):
    m = re.match(r'^(\s*(?:deref\s+)?)0x([0-9A-Fa-f]{8})(.*)$', line.rstrip('\n'))
    if not m: out.append(line.rstrip('\n')); continue
    u = port(int(m[2], 16))
    if u is None: missing.append(line.strip()); out.append('# (no NTSC-U address) ' + line.strip()); continue
    rest = m[3]
    of = re.search(r'\bof 0x([0-9A-Fa-f]{8})', rest)
    if of:
        uo = port(int(of[1], 16))
        if uo is None: missing.append(line.strip()); out.append('# (no NTSC-U address) ' + line.strip()); continue
        rest = rest[:of.start(1)] + '%08X' % uo + rest[of.end(1):]
    out.append('%s0x%08X%s  # PAL 0x%s' % (m[1], u, rest, m[2].upper()))
open(dst, 'w').write('\n'.join(out) + '\n')
print(src.split('/')[-1], stats, 'missing', len(missing))
