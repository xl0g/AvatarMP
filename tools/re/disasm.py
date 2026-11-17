"""Disassembles a VA range of a PE (mmap, capstone): disasm.py <exe> <va> <length>."""
import capstone, mmap, struct, sys
f = open(sys.argv[1], 'rb'); d = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
pe = struct.unpack_from('<I', d, 0x3c)[0]; n = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<Q', d, pe + 48)[0]
a = int(sys.argv[2], 16); cnt = int(sys.argv[3], 0)
for i in range(n):
    o = pe + 24 + opt + 40 * i; vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
    if base + va <= a < base + va + max(vs, rs):
        off = ro + (a - base - va)
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        for ins in md.disasm(d[off:off + cnt], a):
            print(hex(ins.address), ins.mnemonic, ins.op_str)
