"""Writes a Snowdrop .MMB: a template's file (bones, mesh names, attributes, materials' order) with its first mesh's
geometry replaced by ours, as one unpacked LOD (docs/re/mmb_format.md).

    python3 write_mmb.py <template.mmb> <out.mmb> teapot <TeapotGeometry.js>
"""
import math, struct, sys
import mmb


def pack(fmt, *v): return struct.pack('<' + fmt, *v)


def write_name(s): return pack('H', len(s)) + s.encode('latin1')


def mesh_header(m, ver):
    out = write_name(m['name'])
    out += pack('3f', *m['bbox_min']) + pack('3f', *m['bbox_max']) + pack('f', m['radius'])
    out += pack('3f', *m['center']) + pack('f', m['b0']) + pack('f', m['b4'])
    if ver < 0xC: out += b'\0'
    if ver > 9: out += pack('B', m['flags'])
    out += pack('H', len(m['attributes'])) + b''.join(pack('HBB', *a) for a in m['attributes'])
    out += pack('H', len(m['bones'])) + b''.join(raw + pack('H', b) for raw, b in m['bones'])
    if ver > 0xC and m['bones']: out += pack('H', m['bone_x'])
    if ver > 0xD: out += pack('B', m['packed'])
    out += pack('B', len(m['lods'])) + pack('I', m['lod_x'])
    for l in m['lods']:
        out += b''.join(pack('I', x) for x in l)
    out += pack('B', len(m['list1'])) + b''.join(pack('I', x) for x in m['list1'])
    if ver > 0xF: out += pack('B', len(m['list2'])) + b''.join(pack('I', x) for x in m['list2'])
    out += pack('I', m['x2'])
    out += pack('B', len(m['list3'])) + b''.join(pack('I', x) for x in m['list3'])
    out += pack('HH', m['stride0'], m['stride1']) + pack('I', m['x3'])
    out += pack('III', m['v108'], m['v10c'], m['v128'])
    if ver > 0x10: out += pack('I', m['x4'])
    return out


def snorm8(x): return max(-127, min(127, int(round(x * 127))))


def vertex_buffer(m, positions, normals, tangents, uvs, indices):
    """One LOD's bytes as the game lays them (0x14020ED30): stream 0, stream 1 aligned to its stride, indices,
    the whole aligned to stride 0."""
    s0, s1 = m['stride0'], m['stride1']
    attrs = m['attributes']
    # Positions are int16 / 32768 times a whole scale, the 4th component (the game takes it off the first vertex,
    # mesh +0x2C): the power of two at or above twice the largest coordinate, 1 at least (cup 1, bowl 2, clothes 4).
    extent = max(abs(c) for p in positions for c in p)
    scale = 1
    while scale < 2 * extent:
        scale *= 2
    uv_sets = uvs if uvs and isinstance(uvs[0][0], tuple) else [(uv,) for uv in uvs]
    buf = bytearray()
    for p in positions:
        v = bytearray()
        for fmt, sem, fl in attrs:
            if fl & 0x80: continue
            if (fmt, sem) == (6, 0):
                v += pack('3f', *p)
            elif (fmt, sem) == (11, 0):
                v += pack('4h', *(max(-32767, min(32767, int(round(c / scale * 32768)))) for c in p), scale)
            else:
                raise ValueError('stream 0 attribute %r not written' % ((fmt, sem, fl),))
        assert len(v) == s0, (len(v), s0)
        buf += v
    off1 = len(buf)
    if s1:
        off1 = ((len(buf) + s1 - 1) // s1) * s1
        buf += b'\0' * (off1 - len(buf))
        for n, t, sets in zip(normals, tangents, uv_sets):
            v = bytearray()
            for fmt, sem, fl in attrs:
                if not fl & 0x80: continue
                if (fmt, sem) == (61, 4): v += pack('4b', *(snorm8(c) for c in n), -1)
                elif (fmt, sem) == (61, 5): v += pack('4b', *(snorm8(c) for c in t), 127)
                elif (fmt, sem) == (19, 7):
                    uv = sets[min(fl & 0x7F, len(sets) - 1)]
                    v += pack('2h', *(int(round(min(1.0, max(-1.0, c)) * 32767)) for c in uv))
                else: raise ValueError('stream 1 attribute %r not written' % ((fmt, sem, fl),))
            assert len(v) == s1, (len(v), s1)
            buf += v
    offi = len(buf)
    buf += struct.pack('<%dH' % len(indices), *indices)
    end = ((len(buf) + s0 - 1) // s0) * s0
    buf += b'\0' * (end - len(buf))
    return bytes(buf), off1, offi


def replace_first_mesh(template, geometry, float_positions=False):
    d = open(template, 'rb').read()
    f = mmb.read(d)
    ver = f['version']
    assert len(f['meshes']) == 1, 'templates with one mesh only for now'
    m = dict(f['meshes'][0])
    positions, normals, tangents, uvs, indices = geometry
    assert len(positions) < 65536
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    center = [(lo[k] + hi[k]) / 2 for k in range(3)]
    radius = max(math.dist(center, p) for p in positions)
    m.update(bbox_min=tuple(lo), bbox_max=tuple(hi), center=tuple(center), radius=radius, b0=radius, b4=radius)
    m['packed'] = 0
    if float_positions:
        # Format 6 (3 x f32): the game then takes no scale off the first vertex (0x140291B90).
        m['attributes'] = [((6, 0, fl) if (fmt, sem) == (11, 0) else (fmt, sem, fl)) for fmt, sem, fl in m['attributes']]
        m['stride0'] = 12
    data, off1, offi = vertex_buffer(m, positions, normals, tangents, uvs, indices)
    m['v108'], m['v10c'], m['v128'] = len(positions), len(indices), len(data)
    # The file: everything before the first mesh's header (magic, size, id, bones, mesh count) kept.
    lod = [len(positions), len(indices), 22 * len(positions), 0, off1, offi, 0, len(data), 0]
    m['lods'] = [lod]
    head = bytearray(d[:m['at']])
    header = mesh_header(m, ver)
    lod[6] = len(head) + len(header)  # the data follows the header
    header = mesh_header(m, ver)
    out = head + header + data
    struct.pack_into('<I', out, 4, len(out))  # size_a: what is read at once (all of it)
    return bytes(out)


if __name__ == '__main__':
    template, target, kind = sys.argv[1:4]
    if kind == 'teapot':
        import teapot
        geometry = teapot.build(sys.argv[4])
    out = replace_first_mesh(template, geometry, float_positions='--float' in sys.argv)
    open(target, 'wb').write(out)
    back = mmb.read(out)
    print(target, len(out), 'bytes; mesh', back['meshes'][0]['name'], 'lods', back['meshes'][0]['lods'], 'headers end', back['headers_end'])


def replace_mesh_in_place(template, index, geometry):
    """Mesh `index` of a template (an unpacked one) given our geometry in each of its LODs, its header keeping its
    size: the data goes at the file's end, so nothing else in the file moves."""
    d = open(template, 'rb').read()
    f = mmb.read(d)
    ver = f['version']
    m = dict(f['meshes'][index])
    assert m['packed'] == 0, 'an unpacked mesh only'
    positions, normals, tangents, uvs, indices = geometry
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    center = [(lo[k] + hi[k]) / 2 for k in range(3)]
    radius = max(math.dist(center, p) for p in positions)
    m.update(bbox_min=tuple(lo), bbox_max=tuple(hi), center=tuple(center), radius=radius, b0=radius, b4=radius)
    data, off1, offi = vertex_buffer(m, positions, normals, tangents, uvs, indices)
    at = len(d)
    lods = []
    n = len(m['lods'])
    for i, old in enumerate(m['lods']):
        dest = (n - 1 - i) * len(data)  # smallest LOD first in the buffer, as the game stacks them
        lods.append([len(positions), len(indices), 22 * len(positions), dest, dest + off1, dest + offi, at, len(data)] + old[8:])
    m['lods'] = lods
    m['v108'], m['v10c'], m['v128'] = n * len(positions), n * len(indices), n * len(data)
    header = mesh_header(m, ver)
    assert len(header) == m['end'] - m['at'], (len(header), m['end'] - m['at'])
    return d[:m['at']] + header + d[m['end']:] + data
