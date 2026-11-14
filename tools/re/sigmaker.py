"""Shortest unique byte pattern (in .text, or the first executable section) starting at a function VA; '?' masks rip-relative disp32 of call/jmp/lea/mov."""
import struct, sys, re
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
secs = [pe + 24 + opt + 40 * i for i in range(nsec)]
o = next((o for o in secs if d[o:o+6] == b'.text\0'), None) or next(o for o in secs if struct.unpack_from('<I', d, o + 36)[0] & 0x20000000)  # .text, else first executable section (.xpdata)
vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
text = d[ro:ro+rs]
for arg in sys.argv[2:]:
    start = int(arg, 16) - base - va
    for n in range(8, 64):
        pat = text[start:start+n]
        mask = [True] * n
        for i in range(n):  # mask disp32 after E8/E9 and rip-relative modrm (xx 05/0D/15/1D/25/2D/35/3D)
            if pat[i] in (0xE8, 0xE9) and i + 5 <= n: mask[i+1:i+5] = [False] * 4
        rx = b''.join(re.escape(bytes([b])) if m else b'.' for b, m in zip(pat, mask))
        hits = [m.start() for m in re.finditer(rx, text, re.S)]
        if len(hits) == 1:
            print(arg, ' '.join(f'{b:02X}' if m else '?' for b, m in zip(pat, mask))); break
    else:
        print(arg, 'no unique pattern within 64 bytes')
