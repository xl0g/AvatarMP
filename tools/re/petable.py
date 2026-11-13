"""Dump qwords around a VA, resolving pointers to C strings."""
import struct, sys
d = open(sys.argv[1], 'rb').read(); center = int(sys.argv[2], 16); n = int(sys.argv[3]) if len(sys.argv) > 3 else 24
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]; secs = []
for i in range(nsec):
    o = pe + 24 + opt + 40 * i; nm = d[o:o+8].rstrip(b'\0').decode(); vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8); secs.append((nm, va, ro, rs))
def va2off(v):
    for nm, va, ro, rs in secs:
        if base + va <= v < base + va + rs: return v - base - va + ro
def sec(v):
    for nm, va, ro, rs in secs:
        if base + va <= v < base + va + rs: return nm
for k in range(-n, n + 1):
    v = center + 8 * k; q = struct.unpack_from('<Q', d, va2off(v))[0]; s = sec(q); txt = ''
    if s in ('.rdata', '.data'):
        o = va2off(q); raw = d[o:o+48].split(b'\0')[0]
        if raw and all(32 <= b < 127 for b in raw): txt = raw.decode()
    print(f'{hex(v)}  {hex(q):>20}  {s or "":7} {txt}')
