"""Find a string in a PE file, then data qwords pointing to it and RIP-relative LEA/MOV references."""
import struct, sys, re
d = open(sys.argv[1], 'rb').read(); name = sys.argv[2].encode() + b'\0'
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 24 + 24)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    nm = d[o:o+8].rstrip(b'\0').decode(); vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
    secs.append((nm, va, vs, ro, rs, struct.unpack_from('<I', d, o + 36)[0]))
def off2va(off):
    for nm, va, vs, ro, rs, ch in secs:
        if ro <= off < ro + rs: return base + va + off - ro
def va2off(v):
    for nm, va, vs, ro, rs, ch in secs:
        if base + va <= v < base + va + rs: return v - base - va + ro
print('sections', [(s[0], hex(base + s[1])) for s in secs])
text = next((s for s in secs if s[0] == '.text'), None) or next(s for s in secs if s[5] & 0x20000000)  # .text, else first executable section (.xpdata)
for m in re.finditer(re.escape(b'\0' + name), d):
    off = m.start() + 1; sva = off2va(off)
    print(f'string at {hex(sva)}')
    for p in re.finditer(re.escape(struct.pack('<Q', sva)), d):
        pva = off2va(p.start()); nxt = struct.unpack_from('<Q', d, p.start() + 8)[0]; prv = struct.unpack_from('<Q', d, p.start() - 8)[0]
        print(f'  data ptr at {hex(pva)}  prev={hex(prv)} next={hex(nxt)}')
    # rip-relative: 48 8D 0D/15/05/.. (lea r, [rip+disp32]) — scan .text for disp hitting sva
    _, tva, tvs, tro, trs, _ = text; t = d[tro:tro+trs]
    for i in range(len(t) - 7):
        if t[i] in (0x48, 0x4c) and t[i+1] == 0x8d and (t[i+2] & 0xc7) == 0x05:
            disp = struct.unpack_from('<i', t, i + 3)[0]
            if base + tva + i + 7 + disp == sva:
                print(f'  lea at {hex(base + tva + i)} reg={(t[i+2]>>3)&7}')
