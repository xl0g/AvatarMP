"""Live, read-only look at the running game (Linux: /proc/<pid>/mem of afop.exe under Wine).

blocks.py snapshot <out.json>   the local player's client agent: its replicated state blocks
                                 (container *(agent+0x7A8), blocks at C+0x80, docs: GetBlock
                                 0x14094D4E0) with their first 0x600 bytes, and its riding vars.
blocks.py diff <a.json> <b.json> blocks whose bytes differ, with the differing offsets."""
import json, struct, subprocess, sys

LOCAL_GLOBAL = 0x149ADB058   # 0x1435A16B0 (the local player agent) reads it
TYPES_TABLE  = 0x1499A2520   # block type descriptors by id
TYPES_COUNT  = 0x1499A25E8
BLOCK_BYTES  = 0x600

def pid():
    out = subprocess.run(['pgrep', '-x', 'afop.exe'], capture_output=True, text=True).stdout.split()
    if not out:
        out = [l.split()[0] for l in subprocess.run(['ps', '-eo', 'pid,comm'], capture_output=True, text=True).stdout.splitlines() if 'afop' in l]
    return int(out[0])

class Mem:
    def __init__(self, p): self.f = open(f'/proc/{p}/mem', 'rb')
    def read(self, a, n): self.f.seek(a); return self.f.read(n)
    def q(self, a): return struct.unpack('<Q', self.read(a, 8))[0]
    def i(self, a): return struct.unpack('<i', self.read(a, 4))[0]
    def f32(self, a): return struct.unpack('<f', self.read(a, 4))[0]

def local_agent(m):
    a = m.q(LOCAL_GLOBAL)
    for off in (0x128, 0x28, 0x3E8, 0x10, 0x28):
        if not a: return 0
        a = m.q(a + off)
    return a

def snapshot(out):
    m = Mem(pid())
    agent = local_agent(m)
    c = m.q(agent + 0x7A8)
    blocks = m.q(c + 0x80)
    count = m.i(TYPES_COUNT)
    ctrl = m.q(agent + 0x388)
    vars_ = m.q(m.q(ctrl + 0x590) + 0x10)
    snap = {'agent': hex(agent), 'container': hex(c), 'vars': hex(vars_),
            'IsMounted': m.i(vars_ + 0x1E4), 'MountedStateMode': m.i(vars_ + 0x1154), 'blocks': {}}
    for idx in range(count):
        b = m.q(blocks + idx * 8)
        if 0x10000 < b < 0x7FFFFFFFFFFF:
            try:
                snap['blocks'][idx] = {'at': hex(b), 'bytes': m.read(b, BLOCK_BYTES).hex()}
            except (OSError, ValueError):
                pass
    json.dump(snap, open(out, 'w'))
    print(f"agent {snap['agent']} container {snap['container']} vars {snap['vars']}: IsMounted {snap['IsMounted']}, MountedStateMode {snap['MountedStateMode']}, {len(snap['blocks'])} blocks")

def diff(a, b):
    A, B = json.load(open(a)), json.load(open(b))
    print(f"IsMounted {A['IsMounted']} -> {B['IsMounted']}, MountedStateMode {A['MountedStateMode']} -> {B['MountedStateMode']}")
    for idx in sorted(set(A['blocks']) & set(B['blocks']), key=int):
        x, y = bytes.fromhex(A['blocks'][idx]['bytes']), bytes.fromhex(B['blocks'][idx]['bytes'])
        offs = [o for o in range(0, len(x), 4) if x[o:o + 4] != y[o:o + 4]]
        if offs:
            print(f"block {idx:>4} at {A['blocks'][idx]['at']}: {len(offs)} dwords differ, first at " + ' '.join(hex(o) for o in offs[:12]))
    for idx in sorted(set(A['blocks']) ^ set(B['blocks']), key=int):
        print(f"block {idx:>4} only in {'a' if idx in A['blocks'] else 'b'}")

if __name__ == '__main__' and sys.argv[1] in ('snapshot', 'diff'):
    {'snapshot': lambda: snapshot(sys.argv[2]), 'diff': lambda: diff(sys.argv[2], sys.argv[3])}[sys.argv[1]]()


# --- Block map: which state blocks a player's agent has, their fields, and which ones get written ---

def fields_of(m, desc):
    """(offset, size) of each field, from the type descriptor: count at +0xA0, metas (0xC0 each) at
    +0x98, the slot word at meta+0xB0 (low half: offset from block+0x28, high half: slot size)."""
    count = m.i(desc + 0xA0)
    metas = m.q(desc + 0x98)
    out = []
    for f in range(max(0, min(count, 128))):
        word = struct.unpack('<I', m.read(metas + f * 0xC0 + 0xB0, 4))[0]
        out.append((word & 0xFFFF, word >> 16))
    return out

def block_map(m, agent):
    c = m.q(agent + 0x7A8)
    blocks = m.q(c + 0x80)
    table = m.q(TYPES_TABLE)
    count = m.i(TYPES_COUNT)
    found = {}
    for idx in range(count):
        b = m.q(blocks + idx * 8)
        if not (0x10000 < b < 0x7FFFFFFFFFFF):
            continue
        try:
            desc = m.q(b + 0x18)
            if desc != m.q(table + idx * 8):   # not a block of that type: past the array's end
                continue
            fl = fields_of(m, desc)
        except (OSError, ValueError, struct.error):
            continue
        size = 0x18 + max((o + s for o, s in fl), default=0)
        found[idx] = (b, fl, size)
    return found

def watch(agents, seconds, out):
    """Samples every 50 ms: per agent, per block, how many samples changed each field."""
    import time
    m = Mem(pid())
    maps = {name: block_map(m, a) for name, a in agents.items()}
    last, changes = {}, {}
    end = time.time() + seconds
    samples = 0
    while time.time() < end:
        for name, bm in maps.items():
            for idx, (b, fl, size) in bm.items():
                try:
                    data = m.read(b, size)
                except (OSError, ValueError):
                    continue
                key = (name, idx)
                if key in last:
                    for f, (o, s) in enumerate(fl):
                        # A field's slot: [block+0x18+offset, +size): node pointer, dirty byte, value
                        # (riding block: 0x48, 0x60, 0x80 as its writer has them). Past the node.
                        lo, hi = 0x18 + o + 8, 0x18 + o + s
                        if data[lo:hi] != last[key][lo:hi]:
                            changes.setdefault(key, {}).setdefault(f, 0)
                            changes[key][f] += 1
                last[key] = data
        samples += 1
        time.sleep(0.05)
    rows = []
    idxs = sorted(set(i for bm in maps.values() for i in bm))
    names = list(agents)
    for idx in idxs:
        nf = max(len(maps[n][idx][1]) for n in names if idx in maps[n])
        row = {'block': idx, 'fields': nf}
        for n in names:
            if idx not in maps[n]:
                row[n] = 'absent'
            else:
                ch = changes.get((n, idx), {})
                row[n] = f'{len(ch)} fields changed, {sum(ch.values())} changes'
                row[n + '_detail'] = {f: c for f, c in sorted(ch.items())}
        rows.append(row)
    json.dump({'samples': samples, 'agents': {k: hex(v) for k, v in agents.items()}, 'rows': rows}, open(out, 'w'), indent=1)
    for row in rows:
        cells = '  '.join(f'{n}: {row[n]:<32}' for n in names)
        print(f"block {row['block']:>4} ({row['fields']:>3} fields)  {cells}")

def server_agent_of_local(m, world_owner):
    return m.q(m.q(m.q(world_owner + 0x60) + 0x10) + 0xA0)

if __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] == 'watch':
    # watch <seconds> <out.json> name=0xaddr ... (or ours=server:<world owner>)
    m0 = Mem(pid())
    agents = {}
    for spec in sys.argv[4:]:
        name, addr = spec.split('=')
        agents[name] = server_agent_of_local(m0, int(addr.split(':')[1], 16)) if addr.startswith('server:') else int(addr, 16)
    watch(agents, float(sys.argv[2]), sys.argv[3])
