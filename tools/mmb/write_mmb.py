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


# Vertex colour (format 0x0E, semantic 8): on props it picks a material layer (255,0,0 / 0,255,0 / 0,0,255,
# alpha 255 on the tent); white, all layers at once, left a mesh drawn in the shadows only.
VERTEX_COLOUR = (255, 0, 0, 255)


def snorm8(x): return max(-127, min(127, int(round(x * 127))))


def vertex_buffer(m, positions, normals, tangents, uvs, indices, skin=None):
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
            if fmt in (14, 15) and sem in (2, 3):
                continue  # skinning: written once below, after the position
            if (fmt, sem) == (6, 0):
                v += pack('3f', *p)
            elif (fmt, sem) == (11, 0):
                v += pack('4h', *(max(-32767, min(32767, int(round(c / scale * 32768)))) for c in p), scale)
            else:
                raise ValueError('stream 0 attribute %r not written' % ((fmt, sem, fl),))
        if s0 > len(v):
            v += skin[len(buf) // s0] if skin else b'\0' * (s0 - len(v))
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
                elif (fmt, sem) == (14, 8): v += bytes(VERTEX_COLOUR)
                elif (fmt, sem) == (8, 7):  # uv as 2 x f32
                    uv = sets[min(fl & 0x7F, len(sets) - 1)]
                    v += pack('2f', *uv)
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
    lod = [len(positions), len(indices), offi // (4 if m["x3"] else 2), 0, off1, offi, 0, len(data), 0]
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
    d = template if isinstance(template, (bytes, bytearray)) else open(template, 'rb').read()
    d = bytes(d)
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
    buf, off1, offi = vertex_buffer(m, positions, normals, tangents, uvs, indices)
    parts = split_classic(m, len(positions), buf, off1, offi, len(indices))
    n = len(m['lods'])
    lods, blocks, cpos = [None] * n, [], 0
    at = len(d)
    for i in range(n - 1, -1, -1):  # smallest LOD first, laid out as the game computes it (0x14020ED30)
        data, p1, pi, end = classic_layout(m, parts, cpos)
        lods[i] = [len(positions), len(indices), pi // (4 if m['x3'] else 2), cpos, p1, pi, at, end - cpos] + m['lods'][i][8:]
        blocks.append(data)
        at += len(data)
        cpos = end
    m['lods'] = lods
    m['v108'], m['v10c'], m['v128'] = n * len(positions), n * len(indices), cpos
    header = mesh_header(m, ver)
    assert len(header) == m['end'] - m['at'], (len(header), m['end'] - m['at'])
    return d[:m['at']] + header + d[m['end']:] + b''.join(blocks)


def half_bits(x): return struct.unpack('<H', struct.pack('<e', x))[0]


# The game's meshlet vertices use exponents 2..8 (mostly 6..8); smaller ones drew giant geometry up close.
MIN_EXPONENT = 6


def build_meshlets(positions, indices, max_vertices=64, max_triangles=64):
    """Greedy meshlets in index order: ([vertex ids], [(a, b, c) local]) each."""
    out, verts, local, tris = [], [], {}, []
    for t in range(0, len(indices), 3):
        tri = indices[t:t + 3]
        new = [v for v in dict.fromkeys(tri) if v not in local]
        if tris and (len(verts) + len(new) > max_vertices or len(tris) >= max_triangles):
            out.append((verts, tris))
            verts, local, tris = [], {}, []
            new = list(dict.fromkeys(tri))
        for v in new:
            local[v] = len(verts)
            verts.append(v)
        tris.append(tuple(local[v] for v in tri))
    if tris:
        out.append((verts, tris))
    return out


def packed_lod(m, template_extras, positions, normals, tangents, uvs, indices, skin=None):
    """One LOD's meshlet bytes (docs/re/mmb_format.md): table (16 + 16 bytes each), vertices, attributes, triangles.
    Returns (bytes, meshlets, vertices offset, attributes offset, triangles offset)."""
    meshlets = build_meshlets(positions, indices)
    extent = max(abs(c) for p in positions for c in p)
    scale = float(struct.unpack('<e', struct.pack('<e', extent * 1.01))[0])
    sbits = half_bits(scale)
    entries, extras, vbytes, abytes, tbytes = bytearray(), bytearray(), bytearray(), bytearray(), bytearray()
    _, a1, _ = vertex_buffer(m, positions, normals, tangents, uvs, [])
    attr_data, s1 = None, m['stride1']
    whole, off1, _ = vertex_buffer(m, positions, normals, tangents, uvs, [])
    vstart, tstart = 0, 0
    for k, (verts, tris) in enumerate(meshlets):
        pts = [positions[v] for v in verts]
        lo = [min(p[i] for p in pts) for i in range(3)]
        hi = [max(p[i] for p in pts) for i in range(3)]
        origin_q = [max(-32767, min(32767, int(round((lo[i] + hi[i]) / 2 / scale * 32768)))) for i in range(3)]
        origin = [c / 32768 * scale for c in origin_q]
        entries += struct.pack('<IIhhhH', vstart | (len(verts) << 23), tstart | (len(tris) << 23), origin_q[0], origin_q[1], origin_q[2], sbits)
        # Second 16 bytes: word 0 the bounding sphere's centre (3 x signed 10 bits), word 3's low 10 bits its
        # radius, in units of scale / 512 (checked on every meshlet of the game's props); word 3's bits 10..19 the
        # normal cone, its top a kind (0x15, 0x7: words 1 and 2 used; 0x5: not).
        unit = scale / 512
        c = [(lo[i] + hi[i]) / 2 for i in range(3)]
        cq = [max(-511, min(511, int(round(c[i] / unit)))) for i in range(3)]
        cr = [q * unit for q in cq]
        rad = max(math.dist(cr, p) for p in pts)
        rq = min(1023, int(math.ceil(rad / unit)) + 1)
        # The plain kind the game uses too (pr_msv_0369): no normal cone (bits 10..19 all set), no LOD data.
        w0 = (cq[0] & 1023) | ((cq[1] & 1023) << 10) | ((cq[2] & 1023) << 20)
        # Bits 10..19: all set on props (no cone), 0 on the game's skinned meshes.
        extras += struct.pack('<4I', w0, 0, 0, (0x500000 if m['stride0'] > 8 else 0x5FFC00) | rq)
        for v in verts:
            off = [positions[v][i] - origin[i] for i in range(3)]
            e = MIN_EXPONENT
            while max(abs(o) / scale * 2 ** (23 - e) for o in off) > 32767:
                e += 1
            vbytes += struct.pack('<4h', *(int(round(o / scale * 2 ** (23 - e))) for o in off), e)
            if m['stride0'] > 8:  # skinned: the same 16 bytes as the classic vertex (weights, then bone indices)
                vbytes += skin[v] if skin else b'\0' * (m['stride0'] - 8)
            abytes += whole[off1 + s1 * v: off1 + s1 * (v + 1)]
        for a, b, c in tris:
            tbytes += struct.pack('<I', a | (b << 10) | (c << 20))
        vstart += len(verts)
        tstart += len(tris)
    table = entries + extras
    data = table + vbytes + abytes + tbytes
    return bytes(data), len(meshlets), len(table), len(table) + len(vbytes), len(table) + len(vbytes) + len(abytes)


def replace_first_mesh_packed(template, geometry):
    """The first (packed) mesh of a one-mesh template replaced by our geometry: one LOD, classic and meshlets."""
    d = open(template, 'rb').read()
    f = mmb.read(d)
    ver = f['version']
    assert len(f['meshes']) == 1
    m = dict(f['meshes'][0])
    assert m['packed']
    T = m['lods'][0]
    base = T[14] - T[9]
    extras = [d[base + T[9] + 16 * T[10] + 16 * k: base + T[9] + 16 * T[10] + 16 * (k + 1)] for k in range(T[10])]
    positions, normals, tangents, uvs, indices = geometry
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    center = [(lo[k] + hi[k]) / 2 for k in range(3)]
    radius = max(math.dist(center, p) for p in positions)
    m.update(bbox_min=tuple(lo), bbox_max=tuple(hi), center=tuple(center), radius=radius, b0=radius, b4=radius)
    classic, off1, offi = vertex_buffer(m, positions, normals, tangents, uvs, indices)
    packed, count, ov, oa, ot = packed_lod(m, extras, positions, normals, tangents, uvs, indices)
    m['v108'], m['v10c'], m['v128'] = len(positions), len(indices), len(classic)
    lod = [len(positions), len(indices), offi // (4 if m["x3"] else 2), 0, off1, offi, 0, len(classic), 0,
           0, count, ov, oa, ot, 0, len(packed)]
    m['lods'] = [lod]
    head = bytearray(d[:m['at']])
    header = mesh_header(m, ver)
    lod[6] = len(head) + len(header)
    lod[14] = lod[6] + len(classic)
    header = mesh_header(m, ver)
    out = head + header + classic + packed
    struct.pack_into('<I', out, 4, lod[14])  # read at first: up to the meshlets, as the cup's file
    return bytes(out)


def rebuild(template, index, geometry):
    """A template's mesh `index` (a packed one) replaced by our geometry (one LOD, classic and meshlets); the
    other meshes kept with their data, all of it laid out again: headers, then each mesh's LODs."""
    d = open(template, 'rb').read()
    f = mmb.read(d)
    ver = f['version']
    meshes = [dict(m) for m in f['meshes']]
    m = meshes[index]
    assert m['packed']
    T = m['lods'][0]
    base = T[14] - T[9]
    extras = [d[base + T[9] + 16 * T[10] + 16 * k: base + T[9] + 16 * T[10] + 16 * (k + 1)] for k in range(T[10])]
    positions, normals, tangents, uvs, indices = geometry
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    center = [(lo[k] + hi[k]) / 2 for k in range(3)]
    radius = max(math.dist(center, p) for p in positions)
    m.update(bbox_min=tuple(lo), bbox_max=tuple(hi), center=tuple(center), radius=radius, b0=radius, b4=radius)
    classic, off1, offi = vertex_buffer(m, positions, normals, tangents, uvs, indices)
    packed, count, ov, oa, ot = packed_lod(m, extras, positions, normals, tangents, uvs, indices)
    m['v108'], m['v10c'], m['v128'] = len(positions), len(indices), len(classic)
    m['lods'] = [[len(positions), len(indices), offi // (4 if m["x3"] else 2), 0, off1, offi, 0, len(classic), 0,
                  0, count, ov, oa, ot, 0, len(packed)]]
    # Data blocks: (mesh, lod, field, bytes). Classic data first for every mesh, the meshlets after (as the cup).
    blocks = []
    for i, mm in enumerate(meshes):
        if i == index:
            blocks.append((i, 0, 6, classic))
        else:
            for li, l in enumerate(mm['lods']):
                blocks.append((i, li, 6, d[l[6]:l[6] + l[7]]))
    first_packed = len(blocks)
    for i, mm in enumerate(meshes):
        if i == index:
            blocks.append((i, 0, 14, packed))
        elif mm['packed']:
            for li, l in enumerate(mm['lods']):
                blocks.append((i, li, 14, d[l[14]:l[14] + l[15]]))
    head = bytearray(d[:meshes[0]['at']])
    size = len(head) + sum(len(mesh_header(mm, ver)) for mm in meshes)
    at = size
    for n, (i, li, field, data) in enumerate(blocks):
        if n == first_packed:
            read_first = at
        meshes[i]['lods'][li][field] = at
        at += len(data)
    out = head + b''.join(mesh_header(mm, ver) for mm in meshes) + b''.join(b[3] for b in blocks)
    struct.pack_into('<I', out, 4, read_first)
    return bytes(out)


def classic_layout(m, parts, start):
    """One classic LOD at buffer offset `start`, laid out as the game computes it (0x14020ED30): stream 0, stream 1
    aligned (absolute) to its stride, indices, then aligned to stride 0. parts = (stream0, stream1, indices) bytes.
    Returns (bytes from start, offset of stream 1, offset of indices, end) in absolute buffer terms."""
    s0, s1 = m['stride0'], m['stride1']
    v0, v1, ix = parts
    at = start + len(v0)
    p1 = ((at + s1 - 1) // s1) * s1 if s1 else at
    pi = p1 + len(v1)
    end = pi + len(ix)
    end = ((end + s0 - 1) // s0) * s0
    data = v0 + b'\0' * (p1 - at) + v1 + ix
    data += b'\0' * (end - start - len(data))
    return data, p1, pi, end


def split_classic(m, nv, buf, off1, offi, ni):
    """A classic LOD's bytes (laid out from 0) split into its three parts."""
    s0, s1 = m['stride0'], m['stride1']
    return buf[:s0 * nv], buf[off1:off1 + s1 * nv], buf[offi:offi + 2 * ni]


def write_lods(template, index, lods_geometry=None, raw_lods=None):
    """Mesh `index` of a template (packed) given new LODs, as many as the template has: each either our geometry
    (classic + our meshlets) or raw parts ((stream0, stream1, indices), meshlet bytes, meshlet count, section
    offsets). Engine-exact classic layout; meshlets contiguous; other meshes kept."""
    d = template if isinstance(template, (bytes, bytearray)) else open(template, 'rb').read()
    d = bytes(d)
    f = mmb.read(d)
    ver = f['version']
    meshes = [dict(m) for m in f['meshes']]
    m = meshes[index]
    assert m['packed']
    # Each meshlet's second 16 bytes carry what picks the LOD (errors close to the LODs' switch values): each of
    # our LODs takes the template's same LOD's.
    extras_of = []
    for T in m['lods']:
        base = T[14] - T[9]
        extras_of.append([d[base + T[9] + 16 * T[10] + 16 * k: base + T[9] + 16 * T[10] + 16 * (k + 1)] for k in range(T[10])])
    n = len(m['lods'])
    items = []
    if lods_geometry is not None:
        all_pos = [p for g in lods_geometry for p in g[0]]
        lo = [min(p[k] for p in all_pos) for k in range(3)]
        hi = [max(p[k] for p in all_pos) for k in range(3)]
        center = [(lo[k] + hi[k]) / 2 for k in range(3)]
        radius = max(math.dist(center, p) for p in all_pos)
        m.update(bbox_min=tuple(lo), bbox_max=tuple(hi), center=tuple(center), radius=radius, b0=radius, b4=radius)
        for li, g in enumerate(lods_geometry):
            positions, normals, tangents, uvs, indices = g[:5]
            skin = g[5] if len(g) > 5 else None
            buf, off1, offi = vertex_buffer(m, positions, normals, tangents, uvs, indices, skin)
            parts = split_classic(m, len(positions), buf, off1, offi, len(indices))
            packed, count, ov, oa, ot = packed_lod(m, extras_of[min(li, n - 1)], positions, normals, tangents, uvs, indices, skin)
            items.append((len(positions), len(indices), parts, packed, count, (ov, oa, ot)))
    else:
        items = raw_lods
    assert len(items) == n
    lods, classic_blocks, packed_blocks = [None] * n, [None] * n, [None] * n
    # LOD field [2]: the LOD's first index in the mesh's buffer seen as an index buffer (its index offset over
    # the index size; checked on 167 LODs of the game's files). A wrong one draws the wrong triangles.
    isize = 4 if m['x3'] else 2
    cpos = ppos = 0
    for i in range(n - 1, -1, -1):  # smallest LOD first in both buffers
        nv, ni, parts, packed, count, (ov, oa, ot) = items[i]
        data, p1, pi, end = classic_layout(m, parts, cpos)
        old = m['lods'][i]
        lods[i] = [nv, ni, pi // isize, cpos, p1, pi, 0, end - cpos, old[8], ppos, count, ppos + ov, ppos + oa, ppos + ot, 0, len(packed)]
        classic_blocks[i], packed_blocks[i] = data, packed
        cpos, ppos = end, ppos + len(packed)
    m['lods'] = lods
    m['v108'] = sum(it[0] for it in items)
    m['v10c'] = sum(it[1] for it in items)
    m['v128'] = cpos
    blocks = []
    for i in range(n - 1, -1, -1):
        blocks.append((index, i, 6, classic_blocks[i]))
    for j, mm in enumerate(meshes):
        if j != index:
            for li, l in enumerate(mm['lods']):
                blocks.append((j, li, 6, d[l[6]:l[6] + l[7]]))
    first = len(blocks)
    for i in range(n - 1, -1, -1):
        blocks.append((index, i, 14, packed_blocks[i]))
    for j, mm in enumerate(meshes):
        if j != index and mm['packed']:
            for li, l in enumerate(mm['lods']):
                blocks.append((j, li, 14, d[l[14]:l[14] + l[15]]))
    head = bytearray(d[:meshes[0]['at']])
    at = len(head) + sum(len(mesh_header(mm, ver)) for mm in meshes)
    read_first = None
    for k, (j, li, field, data) in enumerate(blocks):
        if k == first:
            read_first = at
        meshes[j]['lods'][li][field] = at
        at += len(data)
    out = head + b''.join(mesh_header(mm, ver) for mm in meshes) + b''.join(b[3] for b in blocks)
    struct.pack_into('<I', out, 4, read_first)
    return bytes(out)


def hide_other_meshes(data, keep):
    """Every unpacked mesh but `keep` turned into one 5 mm triangle under the ground (the cup's liquid would
    show as a disc through ours)."""
    out = bytes(data)
    for j, m in enumerate(mmb.read(out)['meshes']):
        if j != keep and not m['packed']:
            p = [(0.0, -0.5, 0.0), (0.005, -0.5, 0.0), (0.0, -0.5, 0.005)]
            out = replace_mesh_in_place(out, j, (p, [(0, 1, 0)] * 3, [(1, 0, 0)] * 3, [(0, 0)] * 3, [0, 2, 1]))
    out = bytearray(out)
    struct.pack_into('<I', out, 4, len(out))
    return bytes(out)


def empty_mesh(template):
    """A packed one-mesh file (the cup's liquid plane, PR_MSV_2338_A) with each LOD one 5 mm triangle under the
    ground: served in its place, the object shows nothing of it."""
    p = [(0.0, -0.5, 0.0), (0.005, -0.5, 0.0), (0.0, -0.5, 0.005)]
    tiny = (p, [(0, 1, 0)] * 3, [(1, 0, 0)] * 3, [(0, 0)] * 3, [0, 2, 1])
    n = len(mmb.read(template if isinstance(template, (bytes, bytearray)) else open(template, 'rb').read())['meshes'][0]['lods'])
    out = bytearray(write_lods(template, 0, lods_geometry=[tiny] * n))
    struct.pack_into('<I', out, 4, len(out))
    return bytes(out)
