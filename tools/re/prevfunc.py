"""Guess the start of the function holding a VA: the byte after the nearest preceding run of int3/ret padding."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    if d[o:o+5] == b'.text': vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
for a in sys.argv[2:]:
    off = int(a, 16) - base - va + ro
    p = off
    while p > ro and not (d[p-1] == 0xCC and d[p-2] == 0xCC):
        p -= 1
    print(a, hex(p - ro + va + base))
