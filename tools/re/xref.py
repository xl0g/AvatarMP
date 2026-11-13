"""RIP-relative LEA/MOV references in .text to a VA."""
import struct, sys
d = open(sys.argv[1], 'rb').read(); target = int(sys.argv[2], 16)
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    if d[o:o+5] == b'.text': vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8); break
t = d[ro:ro+rs]
for i in range(len(t) - 7):
    if t[i] in (0x48, 0x4C) and t[i+1] in (0x8D, 0x8B) and (t[i+2] & 0xC7) == 0x05:
        if base + va + i + 7 + struct.unpack_from('<i', t, i + 3)[0] == target:
            print(hex(base + va + i))
