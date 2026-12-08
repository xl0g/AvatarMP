"""LOD0 geometry (positions, UV0, triangles, skinning) of every mesh of a Snowdrop .MMB, version 0x10/0x11,
and the file's skeleton (docs/re/mmb_format.md). The header reader is tools/mmb/mmb.py.

    python3 -I tools/re/mmb.py <file.mmb>                  mesh summary
    python3 -I tools/re/mmb.py <file.mmb> --check <file.cast>   compare with a Cast export

Positions are the file's: metres, Y up. To Cast space (Z up, centimetres): cast = 100 * (z, -x, y), and each
triangle (a, b, c) becomes (c, b, a). UVs: int16 / the set's divisor (header), V down as stored; Cast takes them unchanged.

Skinning: per vertex K (bone index into the FILE skeleton, weight) pairs, weights summing to 1. The skeleton's
`matrix` is each bone's bind pose LOCAL to its parent (4x4, row vectors: translation in the last row, metres,
Y up); world = local @ parent's world. Each mesh's `inverse_bind` is the inverse of its bones' world matrices.
"""
import importlib.util, os, struct, sys
import numpy as np

# tools/mmb/mmb.py under another name: this module is also called mmb.
_spec = importlib.util.spec_from_file_location(
    'mmb_header', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'mmb', 'mmb.py'))
header = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(header)

# Bytes per attribute format (the game's table 0x145BC4E30; only the formats met so far).
FORMAT_SIZE = {
    0x06: 12,  # 3 x f32 position
    0x08: 8,   # 2 x f32 uv
    0x0B: 8,   # 4 x int16: position (xyz / 32768 * w), or skin weights
    0x0E: 4,   # 4 x u8: skin weights, vertex colour
    0x0F: 4,   # 4 x u8 bone indices
    0x13: 4,   # 2 x int16 uv / 32767
    0x3C: 8,   # 4 x u16 bone indices
    0x3D: 4,   # 4 x int8 normal / tangent
}
SEM_POSITION, SEM_UV = 0, 7
SEM_WEIGHTS, SEM_BONES = 2, 3
WEIGHT_SCALE = {0x0B: ('<i2', 32767.0), 0x0E: ('u1', 255.0)}  # sums: exactly 32767 / 255 per vertex
BONE_TYPE = {0x0F: 'u1', 0x3C: '<u2'}  # indices into the mesh's bone list


def _attributes(mesh, semantic):
    """[(stream, byte offset, format)] of every set of an attribute, in declaration order."""
    offset, out = [0, 0], []
    for fmt, sem, fl in mesh['attributes']:
        stream = 1 if fl & 0x80 else 0
        if sem == semantic:
            out.append((stream, offset[stream], fmt))
        if fmt not in FORMAT_SIZE:
            raise ValueError('%s: attribute format 0x%x of unknown size' % (mesh['name'], fmt))
        offset[stream] += FORMAT_SIZE[fmt]
    return out


def skeleton(f):
    """[{name, parent (-1 none), matrix (4,4) local bind, world (4,4)}] of the file header's bones."""
    bones = []
    for name, m16, parent in f['bones']:
        local = np.array(m16, np.float64).reshape(4, 4)
        parent = -1 if parent == 0xFFFF else parent
        world = local @ bones[parent]['world'] if parent >= 0 else local
        bones.append({'name': name, 'parent': parent, 'matrix': local, 'world': world})
    return bones


def _skin(data, m, nv, starts, strides):
    """bone_indices (N,K) into the file skeleton, weights (N,K) f32 summing to 1, the mesh-local indices (N,K) and
    their format; all None if unskinned."""
    ws, bs = _attributes(m, SEM_WEIGHTS), _attributes(m, SEM_BONES)
    if not ws:
        return None, None, None, None
    weights, local = [], []
    for stream, off, fmt in ws:
        if fmt not in WEIGHT_SCALE:
            raise ValueError('%s: weight format 0x%x not handled' % (m['name'], fmt))
        dt, scale = WEIGHT_SCALE[fmt]
        weights.append(_stream_view(data, starts[stream], nv, strides[stream], off, 4 * np.dtype(dt).itemsize)
                       .view(dt).reshape(nv, 4).astype(np.float32) / scale)
    for stream, off, fmt in bs:
        if fmt not in BONE_TYPE:
            raise ValueError('%s: bone index format 0x%x not handled' % (m['name'], fmt))
        dt = BONE_TYPE[fmt]
        local.append(_stream_view(data, starts[stream], nv, strides[stream], off, 4 * np.dtype(dt).itemsize)
                     .view(dt).reshape(nv, 4).astype(np.int64))
    weights, local = np.concatenate(weights, 1), np.concatenate(local, 1)
    if weights.shape != local.shape:
        raise ValueError('%s: %d weights, %d bone indices' % (m['name'], weights.shape[1], local.shape[1]))
    remap = np.array([b for _, b in m['bones']], np.int64)  # mesh bone -> file skeleton bone
    return remap[local], weights, local, bs[0][2]


def _attribute(mesh, semantic, set_=0):
    """(stream, byte offset in the vertex, format) of an attribute; streams laid out in declaration order."""
    offset = [0, 0]
    for fmt, sem, fl in mesh['attributes']:
        stream = 1 if fl & 0x80 else 0
        if sem == semantic and (fl & 0x7F) == set_:
            return stream, offset[stream], fmt
        if fmt not in FORMAT_SIZE:
            raise ValueError('%s: attribute format 0x%x of unknown size' % (mesh['name'], fmt))
        offset[stream] += FORMAT_SIZE[fmt]
    return None


def _stream_view(data, start, count, stride, offset, width):
    raw = np.frombuffer(data, np.uint8, count=count * stride, offset=start).reshape(count, stride)
    return np.ascontiguousarray(raw[:, offset:offset + width])


def parse(data, lod=0):
    """{'skeleton': skeleton(), 'meshes': [{name, positions (N,3) f32 m Y-up, uv (N,2) f32 or None,
    indices (M,3) int, bone_indices (N,K) int into the skeleton or None, weights (N,K) f32 or None,
    bones (B,) int: the mesh's bone list as skeleton indices, inverse_bind (B,4,4), bone_local (N,K) the stored
    mesh-local indices, bone_format}]} for one LOD of each mesh."""
    data = bytes(data)
    f = header.read(data)
    meshes = []
    for m in f['meshes']:
        L = m['lods'][min(lod, len(m['lods']) - 1)]
        nv, ni, buf_off, s1_off, idx_off, file_off = L[0], L[1], L[3], L[4], L[5], L[6]
        s0, s1 = m['stride0'], m['stride1']
        if file_off + L[7] > len(data):
            raise ValueError('%s: LOD data at 0x%x+0x%x past the end of the file (0x%x): partial read?'
                             % (m['name'], file_off, L[7], len(data)))
        starts = (file_off, file_off + s1_off - buf_off)
        strides = (s0, s1)

        stream, off, fmt = _attribute(m, SEM_POSITION)
        if fmt == 0x0B:
            q = _stream_view(data, starts[stream], nv, strides[stream], off, 8).view('<i2').reshape(nv, 4)
            scale = float(q[0, 3]) or 1.0  # the game keeps the first vertex's 4th component
            pos = q[:, :3].astype(np.float32) / 32768.0 * scale
        elif fmt == 0x06:
            pos = _stream_view(data, starts[stream], nv, strides[stream], off, 12).view('<f4').reshape(nv, 3).copy()
        else:
            raise ValueError('%s: position format 0x%x not handled' % (m['name'], fmt))

        uv = None
        a = _attribute(m, SEM_UV, 0)
        if a:
            stream, off, fmt = a
            if fmt == 0x13:
                # Divisor per uv set: the header's third u32 list read as f32 (32767 mostly, 4096 for tiling hair).
                div = struct.unpack('<f', struct.pack('<I', m['list3'][0]))[0] if m['list3'] else 32767.0
                uv = _stream_view(data, starts[stream], nv, strides[stream], off, 4).view('<i2').reshape(nv, 2)
                uv = uv.astype(np.float32) / div
            elif fmt == 0x08:
                uv = _stream_view(data, starts[stream], nv, strides[stream], off, 8).view('<f4').reshape(nv, 2).copy()
            else:
                raise ValueError('%s: uv format 0x%x not handled' % (m['name'], fmt))

        itype = '<u4' if m['x3'] else '<u2'  # x3 non-zero: 32-bit indices [inferred from the parser, unseen]
        idx = np.frombuffer(data, itype, count=ni, offset=file_off + idx_off - buf_off).astype(np.int64)
        bone_indices, weights, local, bone_format = _skin(data, m, nv, starts, strides)
        meshes.append({'name': m['name'], 'positions': pos, 'uv': uv, 'indices': idx.reshape(-1, 3),
                       'bone_indices': bone_indices, 'weights': weights, 'bone_local': local,
                       'bone_format': bone_format,
                       'bones': np.array([b for _, b in m['bones']], np.int64),
                       'inverse_bind': np.array([np.frombuffer(raw, '<f4').reshape(4, 4) for raw, _ in m['bones']]
                                                ).reshape(-1, 4, 4),
                       'lods': len(m['lods']), 'packed': m['packed']})
    return {'skeleton': skeleton(f), 'meshes': meshes}


def to_cast(positions, indices):
    """File space (m, Y up) to Cast space (cm, Z up) and Cast's winding."""
    p = np.stack([positions[:, 2], -positions[:, 0], positions[:, 1]], 1) * 100.0
    return p, indices[:, ::-1]


def _cast(path):
    """({name: mesh props}, [bone props]) of a .cast file (github.com/dtzxporter/cast)."""
    b = open(path, 'rb').read()
    types = {0x62: 'u1', 0x68: '<u2', 0x69: '<u4', 0x6C: '<u8', 0x66: '<f4', 0x64: '<f8',
             0x7632: ('<f4', 2), 0x7633: ('<f4', 3), 0x7634: ('<f4', 4)}
    meshes, bones = {}, []

    def node(o):
        nid, size, _, pc, cc = struct.unpack_from('<IIQII', b, o)
        p, props = o + 24, {}
        for _ in range(pc):
            tid, ns, cnt = struct.unpack_from('<HHI', b, p); p += 8
            name = b[p:p + ns].decode(); p += ns
            if tid == 0x73:
                e = b.index(b'\0', p); props[name] = b[p:e].decode(); p = e + 1
                continue
            t = types[tid]
            dt, k = (t, 1) if isinstance(t, str) else t
            props[name] = np.frombuffer(b, dt, count=cnt * k, offset=p)
            p += np.dtype(dt).itemsize * cnt * k
        tag = nid.to_bytes(4, 'little')
        if tag == b'bone':  # before the children: Cast bone indices are in file order
            bones.append(props)
        for _ in range(cc):
            p = node(p)
        if tag == b'mesh':
            meshes[props.get('n')] = props
        return o + size

    o = 16
    for _ in range(struct.unpack_from('<I', b, 8)[0]):
        o = node(o)
    return meshes, bones


def _quat_matrix(q):
    x, y, z, w = (float(c) for c in q)
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                     [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                     [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


# File space -> Cast space as a matrix acting on column vectors (without the 100x).
_TO_CAST = np.array([[0, 0, 1], [-1, 0, 0], [0, 1, 0]], np.float64)


def check_skeleton(skel, cast_bones, meshes):
    """File bones vs the Cast skeleton by name: world position and rotation; each mesh's inverse bind vs world."""
    by_name = {c['n']: c for c in cast_bones}
    dp = dr = 0.0
    missing = [b['name'] for b in skel if b['name'] not in by_name]
    parents_ok = True
    for b in skel:
        c = by_name.get(b['name'])
        if c is None:
            continue
        cp = int(c['p'][0]) if 'p' in c else 0xFFFFFFFF
        cparent = cast_bones[cp]['n'] if cp < len(cast_bones) else None
        parents_ok &= cparent == (skel[b['parent']]['name'] if b['parent'] >= 0 else None)
        w = b['world']
        dp = max(dp, np.abs(100 * _TO_CAST @ w[3, :3] - c['wp']).max())
        # Row-vector rotation w[:3,:3] is the transpose of the column-vector one.
        dr = max(dr, np.abs(_TO_CAST @ w[:3, :3].T @ _TO_CAST.T - _quat_matrix(c['wr'])).max())
    di = max((np.abs(m['inverse_bind'][i] @ skel[j]['world'] - np.eye(4)).max()
              for m in meshes for i, j in enumerate(m['bones'])), default=0.0)
    good = not missing and parents_ok and dp < 0.01 and dr < 1e-3 and di < 1e-3
    print('skeleton     %d bones, %d not in the cast, parents %s, max |world pos| diff %.4f cm, max |world rot| diff '
          '%.1e, max |inverse_bind @ world - I| %.1e' % (len(skel), len(missing), 'equal' if parents_ok else 'DIFFER',
                                                       dp, dr, di), 'OK' if good else 'MISMATCH')
    return good


def _exporter_u16_sets(m):
    """Bone indices as the Cast exporter reads 4 x u16 index sets (0x3C): set s from byte 4 * s of the vertex's
    indices, not 8 * s. Its slots 4.. then repeat slots 2..; only matters past the 4th influence."""
    n, k = m['bone_local'].shape
    raw = np.ascontiguousarray(m['bone_local'].astype('<u2')).view(np.uint8).reshape(n, 2 * k)
    sets = [raw[:, 4 * s:4 * s + 8] for s in range(k // 4)]
    return m['bones'][np.ascontiguousarray(np.concatenate(sets, 1)).view('<u2').astype(np.int64)]


def _influences(bones, weights, names):
    out = {}
    for j, w in zip(bones, weights):
        if w > 0:
            out[names[j]] = out.get(names[j], 0.0) + float(w)
    return out


def check_skin(m, c, skel, cast_bones, tol=1.0 / 255 + 1e-6):
    """Per vertex: the set of (bone name, weight > 0) against the Cast export's wb/wv, weights within tol.
    A vertex that differs only as the exporter's misread of u16 index sets explains is counted apart."""
    if m['weights'] is None or 'wb' not in c:
        return (m['weights'] is None) == ('wb' not in c), 'skin %s/%s' % (
            'none' if m['weights'] is None else 'yes', 'none' if 'wb' not in c else 'yes')
    mi = int(c['mi'][0])
    cb, cw = c['wb'].reshape(-1, mi).astype(np.int64), c['wv'].reshape(-1, mi)
    names, cnames = [b['name'] for b in skel], [b['n'] for b in cast_bones]
    quirk = _exporter_u16_sets(m) if m['bone_format'] == 0x3C and m['weights'].shape[1] > 4 else None
    bad, explained, dw = 0, 0, 0.0
    for v in range(len(cb)):
        b = _influences(cb[v], cw[v], cnames)
        a = _influences(m['bone_indices'][v], m['weights'][v], names)
        if a.keys() != b.keys():
            if quirk is not None:
                e = _influences(quirk[v], m['weights'][v], names)
                if e.keys() == b.keys() and max(abs(e[k] - b[k]) for k in e) <= tol:
                    explained += 1
                    continue
            bad += 1
            continue
        dw = max(dw, max(abs(a[k] - b[k]) for k in a))
    sums = np.abs(m['weights'].sum(1) - 1).max()
    good = bad == 0 and dw <= tol and sums < 1e-5
    return good, 'skin K=%d/%d: %d verts differ%s, max |w| diff %.1e, max |sum-1| %.1e' % (
        m['weights'].shape[1], mi, bad,
        '' if quirk is None else ' (+%d as the export\'s u16 misread)' % explained, dw, sums)


def check(parsed, cast_path):
    cast, cast_bones = _cast(cast_path)
    meshes, skel = parsed['meshes'], parsed['skeleton']
    ok = check_skeleton(skel, cast_bones, meshes)
    for m in meshes:
        c = cast.get(m['name'])
        if c is None:
            print('%-12s not in the cast' % m['name'])
            continue
        cp, cu, cf = c['vp'].reshape(-1, 3), c['u0'].reshape(-1, 2), c['f'].reshape(-1, 3).astype(np.int64)
        p, f = to_cast(m['positions'], m['indices'])
        counts = (len(p), len(cp), len(f), len(cf))
        good = counts[0] == counts[1] and counts[2] == counts[3]
        line = '%-12s verts %d/%d tris %d/%d' % ((m['name'],) + counts)
        if good:
            dp = np.abs(p - cp).max()
            du = np.abs(m['uv'] - cu).max() if m['uv'] is not None else float('nan')
            same_f = bool((f == cf).all())
            line += '  max |pos| diff %.4f cm  max |uv| diff %.2e  faces %s' % (dp, du, 'equal' if same_f else 'DIFFER')
            skin_ok, skin_line = check_skin(m, c, skel, cast_bones)
            line += '  ' + skin_line
            good = dp < 0.01 and du < 1e-4 and same_f and skin_ok
        print(line, 'OK' if good else 'MISMATCH')
        ok &= good
    missing = set(cast) - {m['name'] for m in meshes}
    for n in sorted(missing, key=str):
        print('%-12s in the cast only' % n)
    return ok and not missing


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    parsed = parse(open(sys.argv[1], 'rb').read())
    print('skeleton     %d bones' % len(parsed['skeleton']))
    for m in parsed['meshes']:
        p, uv = m['positions'], m['uv']
        print('%-12s %6d verts %6d tris  LODs %d packed %d  bbox %s..%s m  uv %s' % (
            m['name'], len(p), len(m['indices']), m['lods'], m['packed'],
            np.round(p.min(0), 3), np.round(p.max(0), 3),
            'none' if uv is None else '%.3f..%.3f, %.3f..%.3f' % (uv[:, 0].min(), uv[:, 0].max(), uv[:, 1].min(), uv[:, 1].max())),
            '' if m['weights'] is None else ' skin K=%d, %d bones' % (m['weights'].shape[1], len(m['bones'])))
    if len(sys.argv) > 3 and sys.argv[2] == '--check':
        sys.exit(0 if check(parsed, sys.argv[3]) else 1)
