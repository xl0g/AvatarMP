#!/usr/bin/env python3
"""Looks for readable strings reachable from an address: in its first bytes, and one or two pointer
hops away. Usage: strscan.py <address> [size] [depth]"""
import sys, re, struct
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
def read(addr, n):
    try:
        b = pc.read_bytes('0x%x' % addr, n)
        return b if len(b) == n else None
    except Exception:
        return None
seen = set()
def scan(addr, size, depth, path):
    if addr in seen or depth < 0: return
    seen.add(addr)
    b = read(addr, size)
    if not b: return
    for m in re.finditer(rb'[A-Za-z_][A-Za-z0-9_/.\- ]{4,}', b):
        print('%s+0x%x: %s' % (path, m.start(), m.group(0).decode()))
    if depth == 0: return
    for off in range(0, size - 7, 8):
        p = struct.unpack_from('<Q', b, off)[0]
        if 0x100000000 <= p < 0x400000000 and p % 8 == 0:
            scan(p, 0x80, depth - 1, '%s+0x%x>' % (path, off))
a = int(sys.argv[1], 16); size = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x200; depth = int(sys.argv[3]) if len(sys.argv) > 3 else 2
scan(a, size, depth, hex(a))
