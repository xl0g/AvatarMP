"""Ports addresses from one game build to the next: python3 -I tools/re/port.py <old dump> <new dump> <va|rva>...
    or: ... <old dump> <new dump> --registry [--write]  (every entry of code/client/src/sdk/addresses.inl)

Code addresses: the bytes at the old address, with branch targets and rip-relative displacements masked,
looked up in the new dump's executable sections (grown until unique; else anchored on an earlier
instruction of the same stretch). Data addresses: the old code referencing them (rip-relative), that code
ported, and the new reference decoded. Prints "old new how" per address ("?" when not found).
"""
import re
import struct
import sys

import capstone

BASE = 0x140000000


def load(path):
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    opt = struct.unpack_from('<H', d, pe + 20)[0]
    secs = []
    for i in range(nsec):
        o = pe + 24 + opt + 40 * i
        vs, va = struct.unpack_from('<II', d, o + 8)
        ch = struct.unpack_from('<I', d, o + 36)[0]
        secs.append((va, va + vs, bool(ch & 0x20000000)))
    return d, secs


def is_code(secs, rva):
    return any(a <= rva < b and x for a, b, x in secs)


cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
cs.detail = True


def masked(d, rva, n):
    """Bytes from rva over whole instructions up to about n bytes, as (bytes, mask) with relocatable parts masked."""
    out, mask = bytearray(), []
    for ins in cs.disasm(d[rva:rva + n + 16], BASE + rva):
        b = bytes(ins.bytes)
        m = [True] * len(b)
        if ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL):
            if len(b) >= 5 and ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
                imm = ins.imm_size or 4
                for k in range(len(b) - imm, len(b)):
                    m[k] = False
        if ins.disp_size == 4 and any(op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP for op in ins.operands):
            for k in range(ins.disp_offset, ins.disp_offset + 4):
                m[k] = False
        out += b
        mask += m
        if len(out) >= n:
            break
    return bytes(out), mask


def regex(b, m):
    return b''.join(re.escape(bytes([x])) if k else b'.' for x, k in zip(b, m))


class Port:
    def __init__(self, old, new):
        self.a, self.asecs = load(old)
        self.b, self.bsecs = load(new)
        self.bcode = [(s, e) for s, e, x in self.bsecs if x]

    def find(self, rx, limit=2):
        hits = []
        for s, e in self.bcode:
            for m in re.finditer(rx, self.b[s:e], re.S):
                hits.append(s + m.start())
                if len(hits) >= limit:
                    return hits
        return hits

    def code(self, rva):
        for n in (16, 24, 32, 48, 64, 96, 128):
            b, m = masked(self.a, rva, n)
            if sum(m) < 8:
                continue
            hits = self.find(regex(b, m))
            if len(hits) == 1:
                return hits[0], f'sig {len(b)}'
            if not hits:
                break
        # Anchored earlier: a unique stretch up to 0x80 bytes before, same distance after.
        for back in range(4, 0x100, 4):
            start = rva - back
            b, m = masked(self.a, start, back + 32)
            if len(b) < back or sum(m) < 12:
                continue
            hits = self.find(regex(b, m))
            if len(hits) == 1:
                new = hits[0] + back
                # the instruction boundary must agree
                if self.a[rva:rva + 2] == self.b[new:new + 2] or not m[back]:
                    return new, f'anchored -{back:#x}'
        return None, 'not found'


def port_one(port, rva):
    if is_code(port.asecs, rva):
        new_rva, how = port.code(rva)
        if new_rva is None:
            new_rva, how = call_port(port, rva)
    else:
        new_rva, how = data_port(port, rva)
    return new_rva, how


def port_registry(port, write):
    """Every RVA of code/client/src/sdk/addresses.inl; --write rewrites them, and empties the CODE
    signatures of moved entries (refill them with registry_signatures.py <new dump> --write)."""
    import os
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'code', 'client', 'src', 'sdk', 'addresses.inl')
    entry = re.compile(r'^(\s*AVATARMP_(CODE|DATA|VTABLE|PATTERN)\((\w+),\s*(?:"[^"]*",\s*)?)(0x[0-9A-Fa-f]+)(.*)$')
    lines = open(path).read().split('\n')
    for i, line in enumerate(lines):
        m = entry.match(line)
        if not m:
            continue
        rva = int(m.group(4), 16)
        new_rva, how = port_one(port, rva)
        shown = f'{new_rva:#x}' if new_rva is not None else '?'
        print(f'{m.group(3)} {rva:#x} {shown} {how}', flush=True)
        if write and new_rva is not None and new_rva != rva:
            rest = m.group(5)
            if m.group(2) == 'CODE':
                rest = re.sub(r'^,\s*"[^"]*"', ', ""', rest)
            lines[i] = f'{m.group(1)}{new_rva:#X}'.replace('0X', '0x') + rest
    if write:
        open(path, 'w').write('\n'.join(lines))


def main():
    old, new = sys.argv[1], sys.argv[2]
    port = Port(old, new)
    if '--registry' in sys.argv[3:]:
        port_registry(port, '--write' in sys.argv[3:])
        return
    for arg in sys.argv[3:]:
        v = int(arg, 16)
        rva = v - BASE if v >= BASE else v
        new_rva, how = port_one(port, rva)
        shown = f'{new_rva:#x}' if new_rva is not None else '?'
        print(f'{rva:#x} {shown} {how}', flush=True)


def call_port(port, rva):
    """A thunk or changed function: its old call sites (E8/E9 rel32) ported, the new call targets decoded."""
    import numpy as np
    votes = {}
    for s, e, x in port.asecs:
        if not x:
            continue
        seg = np.frombuffer(port.a[s:e], dtype=np.uint8)
        n = len(seg) - 5
        rel = (seg[1:n + 1].astype(np.int64) | (seg[2:n + 2].astype(np.int64) << 8) | (seg[3:n + 3].astype(np.int64) << 16) | (seg[4:n + 4].astype(np.int64) << 24))
        rel = np.where(rel >= 1 << 31, rel - (1 << 32), rel)
        pos = np.arange(n, dtype=np.int64) + s
        hits = np.nonzero(((seg[:n] == 0xE8) | (seg[:n] == 0xE9)) & (rel == rva - (pos + 5)))[0][:8]
        for h in hits:
            site = s + int(h)
            new_site, _ = port.code(site)
            if new_site is None or port.b[new_site] not in (0xE8, 0xE9):
                continue
            t = new_site + 5 + int.from_bytes(port.b[new_site + 1:new_site + 5], 'little', signed=True)
            votes[t] = votes.get(t, 0) + 1
    if not votes:
        return None, 'not found (no call site ported)'
    best = max(votes, key=votes.get)
    return best, f'calls: {votes[best]}/{sum(votes.values())} sites'


def data_port(port, rva):
    import numpy as np  # fast scan for references
    votes = {}
    for s, e, x in port.asecs:
        if not x:
            continue
        seg = np.frombuffer(port.a[s:e - ((e - s) % 1)], dtype=np.uint8)
        n = len(seg) - 4
        if n <= 0:
            continue
        disp = (seg[:n].astype(np.int64) | (seg[1:n + 1].astype(np.int64) << 8) | (seg[2:n + 2].astype(np.int64) << 16) | (seg[3:n + 3].astype(np.int64) << 24))
        disp = np.where(disp >= 1 << 31, disp - (1 << 32), disp)
        pos = np.arange(n, dtype=np.int64) + s
        for k in (0, 1, 2, 4):
            hits = np.nonzero(disp == rva - (pos + 4 + k))[0][:6]
            for h in hits:
                ref = s + int(h)  # disp position in old
                # find the instruction holding it: try starts up to 10 bytes back
                for back in range(2, 11):
                    st = ref - back
                    ins = next(cs.disasm(port.a[st:st + 16], BASE + st), None)
                    if ins and ins.disp_offset == back and ins.size == back + 4 + k:
                        new_ins, _ = port.code(st)
                        if new_ins is None:
                            break
                        ni = next(cs.disasm(port.b[new_ins:new_ins + 16], BASE + new_ins), None)
                        if ni and ni.disp_size == 4:
                            d = int.from_bytes(port.b[new_ins + ni.disp_offset:new_ins + ni.disp_offset + 4], 'little', signed=True)
                            t = new_ins + ni.size + d
                            votes[t] = votes.get(t, 0) + 1
                        break
            if len(votes) and max(votes.values()) >= 3:
                break
        if votes and max(votes.values()) >= 3:
            break
    if not votes:
        return None, 'data: no reference ported'
    best = max(votes, key=votes.get)
    return best, f'data: {votes[best]}/{sum(votes.values())} references'


if __name__ == '__main__':
    main()
