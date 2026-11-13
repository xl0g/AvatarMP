"""Function containing each VA, from the PE exception directory (.pdata RUNTIME_FUNCTIONs), following chained unwind info to the primary entry."""
import struct, sys, bisect
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + 40 * i; vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8); secs.append((va, max(vs, rs), ro))
def rva2off(r):
    for va, sz, ro in secs:
        if va <= r < va + sz: return r - va + ro
exc_rva, exc_size = struct.unpack_from('<II', d, pe + 24 + 112 + 3 * 8)
o = rva2off(exc_rva); n = exc_size // 12
funcs = [struct.unpack_from('<III', d, o + 12 * i) for i in range(n)]
starts = [f[0] for f in funcs]
def primary(f):
    for _ in range(16):
        u = rva2off(f[2] & ~1); flags = d[u] >> 3; cnt = d[u + 2]
        if not (flags & 4): return f
        p = u + 4 + ((cnt + 1) & ~1) * 2; f = struct.unpack_from('<III', d, p)
    return f
for a in sys.argv[2:]:
    r = int(a, 16) - base; i = bisect.bisect_right(starts, r) - 1
    f = funcs[i]
    if f[0] <= r < f[1]:
        p = primary(f); print(a, hex(base + p[0]), hex(base + p[1]))
    else: print(a, 'none')
