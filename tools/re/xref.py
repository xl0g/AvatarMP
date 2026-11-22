"""RIP-relative LEA/MOV references to a VA, in every executable section: xref.py <exe> <va>..."""
import mmap, struct, sys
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
    for i in range(len(t) - 7):
        if t[i] in (0x48, 0x4C) and t[i + 1] in (0x8D, 0x8B) and (t[i + 2] & 0xC7) == 0x05:
            tgt = base + va + i + 7 + struct.unpack_from('<i', t, i + 3)[0]
            if tgt in targets:
                print(hex(tgt), hex(base + va + i))
