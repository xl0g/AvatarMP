"""Bytes for the CODE entries of the address registry: python3 tools/re/registry_signatures.py <dump> [--write]

Reads code/client/src/sdk/addresses.inl, and for each AVATARMP_CODE entry prints the first ~16 bytes at
its RVA in the dump (tools/re/port.py's masking: call/jump targets and RIP-relative displacements as
"?"). A dump hooked by us at that address (E9 first) gets its first five bytes masked. --write puts
them into entries whose signature is empty, and checks the others (prints MISMATCH). Also checks
every PATTERN entry's expected RVA. Run without -I (capstone).
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import port  # noqa: E402

REGISTRY = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'code', 'client', 'src', 'sdk', 'addresses.inl')
CODE = re.compile(r'^(\s*AVATARMP_CODE\((\w+),\s*(0x[0-9A-Fa-f]+),\s*)"([^"]*)"(\).*)$')
PATTERN = re.compile(r'^\s*AVATARMP_PATTERN\((\w+),\s*"([^"]*)",\s*(0x[0-9A-Fa-f]+|0)\)')


def signature(d, rva, n=16):
    if d[rva:rva + 16] == bytes(16):
        return ''  # unreadable when dumped (protected page)
    b, m = port.masked(d, rva, n)
    if b and b[0] == 0xE9:
        m = [False] * min(5, len(m)) + m[5:]
    return ' '.join(f'{x:02X}' if k else '?' for x, k in zip(b, m))


def matches(d, rva, sig):
    toks = sig.split()
    for k, t in enumerate(toks):
        if t != '?' and d[rva + k] != int(t, 16):
            return False
    return True


def main():
    d, _ = port.load(sys.argv[1])
    write = '--write' in sys.argv
    lines = open(REGISTRY).read().split('\n')
    bad = 0
    for i, line in enumerate(lines):
        m = CODE.match(line)
        if m:
            name, rva, sig = m.group(2), int(m.group(3), 16), m.group(4)
            if sig:
                ok = matches(d, rva, sig) or (d[rva] == 0xE9 and matches(d, rva + 5, ' '.join(sig.split()[5:])))
                if not ok:
                    bad += 1
                    print(f'MISMATCH {name} {rva:#x}: {sig} / dump {signature(d, rva)}')
            else:
                new = signature(d, rva)
                print(f'{name} {rva:#x} {new}')
                if write and new:
                    lines[i] = f'{m.group(1)}"{new}"{m.group(5)}'
            continue
        m = PATTERN.match(line)
        if m and m.group(3) != '0':
            name, pat, rva = m.group(1), m.group(2), int(m.group(3), 16)
            toks = ['?' if t.startswith('?') else t for t in pat.split()]
            if not matches(d, rva, ' '.join(toks)):
                bad += 1
                print(f'MISMATCH {name} {rva:#x}: pattern not at its RVA')
    if write:
        open(REGISTRY, 'w').write('\n'.join(lines))
    print(f'{bad} mismatches')


if __name__ == '__main__':
    main()
