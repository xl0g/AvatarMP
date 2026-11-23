"""E8 rel32 call sites (and E9 jumps) targeting a VA, in every executable section: callers.py <exe> <va>..."""
import mmap, re, struct, sys
f = open(sys.argv[1], 'rb'); d = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
targets = {int(a, 16) for a in sys.argv[2:]}
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
for s in range(nsec):
    o = pe + 24 + opt + 40 * s
    vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
    if not struct.unpack_from('<I', d, o + 36)[0] & 0x20000000:
        continue
    t = d[ro:ro + rs]
    for m in re.finditer(rb'[\xE8\xE9]', t):
        i = m.start()
        if i + 5 > len(t):
            break
        dest = base + va + i + 5 + struct.unpack_from('<i', t, i + 1)[0]
        if dest in targets:
            print('%s at %#x -> %#x' % ('call' if t[i] == 0xE8 else 'jmp', base + va + i, dest))
