"""Strings a function references (RIP-relative LEA/MOV to a printable C string): funcstrings.py <exe> <va>...
The function's bounds come from .pdata (as funcstart.py)."""
import capstone, mmap, struct, sys, bisect
f = open(sys.argv[1], 'rb'); d = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
pe = struct.unpack_from('<I', d, 0x3c)[0]; n = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
secs = []
for i in range(n):
    o = pe + 24 + opt + 40 * i; vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8); secs.append((va, max(vs, rs), ro, rs))
def off(v):
    r = v - base
    for va, sz, ro, rs in secs:
        if va <= r < va + sz and r - va < rs: return ro + r - va
    return None
exc_rva, exc_size = struct.unpack_from('<II', d, pe + 24 + 112 + 3 * 8)
eo = off(base + exc_rva); funcs = [struct.unpack_from('<III', d, eo + i * 12) for i in range(exc_size // 12)]
starts = [b for b, e, u in funcs]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
for a in sys.argv[2:]:
    va = int(a, 16); i = bisect.bisect_right(starts, va - base) - 1; b, e, u = funcs[i]
    code = d[off(base + b):off(base + b) + (e - b)]
    found = []
    for ins in md.disasm(code, base + b):
        for op in ins.operands:
            if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                t = ins.address + ins.size + op.mem.disp; o = off(t)
                if o is None: continue
                s = d[o:o + 120].split(b'\0')[0]
                if len(s) >= 5 and all(32 <= c < 127 for c in s): found.append(s.decode())
    print('== %#x (%#x-%#x):' % (va, base + b, base + e), ' | '.join(dict.fromkeys(found))[:900])
