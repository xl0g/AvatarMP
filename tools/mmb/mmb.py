"""Snowdrop .MMB (mesh) reader, version 0x11 as Avatar: Frontiers of Pandora reads it (docs/re/mmb_format.md).

Read off the game's parser: 0x14027A800 (file, bones), 0x140281810 (each mesh's header), 0x14027E350 (each
mesh's data, after all the headers).
"""
import struct, sys


class Reader:
    def __init__(self, data, at=0):
        self.d, self.o = data, at

    def take(self, n):
        v = self.d[self.o:self.o + n]
        if len(v) != n:
            raise EOFError("at 0x%x" % self.o)
        self.o += n
        return v

    def u8(self): return self.take(1)[0]
    def u16(self): return struct.unpack('<H', self.take(2))[0]
    def u32(self): return struct.unpack('<I', self.take(4))[0]
    def f32(self, n=1):
        v = struct.unpack('<%df' % n, self.take(4 * n))
        return v[0] if n == 1 else v
    def name(self):
        return self.take(self.u16()).decode('latin1')


def read_mesh_header(r, ver):
    m = {'at': r.o, 'name': r.name()}
    m['bbox_min'] = r.f32(3)
    m['bbox_max'] = r.f32(3)
    m['radius'] = r.f32()
    m['center'] = r.f32(3)
    m['b0'], m['b4'] = r.f32(), r.f32()
    if ver < 0xC: r.u8()
    m['flags'] = r.u8() if ver > 9 else 0
    m['attributes'] = [(r.u16(), r.u8(), r.u8()) for _ in range(r.u16())]
    m['bones'] = [(r.take(0x40), r.u16()) for _ in range(r.u16())]
    if ver > 0xC and m['bones']: m['bone_x'] = r.u16()
    m['packed'] = r.u8() if ver > 0xD else 0
    lods = []
    n = r.u8()
    m['lod_x'] = r.u32()
    for _ in range(n):
        l = [r.u32()]
        if ver < 0xC: r.u32()
        l += [r.u32() for _ in range(7)]
        if ver > 10: l.append(r.u32())
        if ver > 0xD and m['packed']: l += [r.u32() for _ in range(7)]
        lods.append(l)
    m['lods'] = lods
    m['list1'] = [r.u32() for _ in range(r.u8())]
    if ver > 0xF: m['list2'] = [r.u32() for _ in range(r.u8())]
    m['x2'] = r.u32()
    m['list3'] = [r.u32() for _ in range(r.u8())]
    m['stride0'], m['stride1'] = r.u16(), r.u16()  # +0x28, +0x2A: bytes per vertex in each stream
    m['x3'] = r.u32()
    m['v108'], m['v10c'], m['v128'] = r.u32(), r.u32(), r.u32()
    if ver > 0x10: m['x4'] = r.u32()
    m['end'] = r.o
    return m


def read(data):
    r = Reader(data)
    magic = r.take(4)
    assert magic[:3] == b'MMB', magic
    ver = magic[3]
    f = {'version': ver, 'size_a': r.u32()}
    if ver > 0xE: f['id'] = r.u32()
    f['bones'] = [(r.name(), r.f32(16), r.u16()) for _ in range(r.u32())]
    n = r.u32()
    f['meshes'] = [read_mesh_header(r, ver) for _ in range(n)]
    f['headers_end'] = r.o
    return f


if __name__ == '__main__':
    f = read(open(sys.argv[1], 'rb').read())
    print('version', hex(f['version']), 'size_a', f['size_a'], 'id', hex(f.get('id', 0)), 'bones', len(f['bones']))
    for b in f['bones'][:5]: print('  bone', b[0], 'parent', b[2])
    for m in f['meshes']:
        print('mesh', m['name'], 'at', hex(m['at']), '-', hex(m['end']))
        for k, v in m.items():
            if k not in ('name', 'bones', 'at', 'end'): print('   ', k, v)
    print('headers end', hex(f['headers_end']))


def read_lod_geometry(data, mesh, lod=0):
    """A classic (unpacked) LOD's vertices and indices: positions (m), normals, tangents, uvs, indices."""
    L = mesh['lods'][lod]
    nv, ni, dest, off1, offi, at = L[0], L[1], L[3], L[4], L[5], L[6]
    s0, s1 = mesh['stride0'], mesh['stride1']
    scale = struct.unpack_from('<h', data, at + 6)[0] or 1
    positions = [tuple(c / 32768 * scale for c in struct.unpack_from('<3h', data, at + s0 * i)) for i in range(nv)]
    normals, tangents, uvs = [], [], []
    b1 = at + off1 - dest
    for i in range(nv):
        v = data[b1 + s1 * i:b1 + s1 * (i + 1)]
        normals.append(tuple(c / 127 for c in struct.unpack_from('<3b', v, 0)))
        tangents.append(tuple(c / 127 for c in struct.unpack_from('<3b', v, 4)))
        sets = len(v) // 4 - 2
        uvs.append(tuple(tuple(c / 32767 for c in struct.unpack_from('<2h', v, 8 + 4 * k)) for k in range(sets)))
    indices = list(struct.unpack_from('<%dH' % ni, data, at + offi - dest))
    if s0 > 8:  # skinned: weights then bone indices, 16 bytes after the position
        skin = [bytes(data[at + s0 * i + 8: at + s0 * (i + 1)]) for i in range(nv)]
        return positions, normals, tangents, uvs, indices, skin
    return positions, normals, tangents, uvs, indices
