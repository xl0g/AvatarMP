"""E8 rel32 call sites in .text targeting a VA."""
import struct, sys, re
d = open(sys.argv[1], 'rb').read(); target = int(sys.argv[2], 16)
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    if d[o:o+5] == b'.text': vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8); break
t = d[ro:ro+rs]
for m in re.finditer(b'[\xE8\xE9]', t):
    i = m.start()
    if i + 5 <= len(t) and base + va + i + 5 + struct.unpack_from('<i', t, i + 1)[0] == target:
        print(hex(base + va + i))
