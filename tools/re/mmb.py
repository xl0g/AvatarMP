"""LOD0 geometry (positions, UV0, triangles) of every mesh of a Snowdrop .MMB, version 0x10/0x11
(docs/re/mmb_format.md). The header reader is tools/mmb/mmb.py.

    python3 -I tools/re/mmb.py <file.mmb>                  mesh summary
    python3 -I tools/re/mmb.py <file.mmb> --check <file.cast>   compare with a Cast export

Positions are the file's: metres, Y up. To Cast space (Z up, centimetres): cast = 100 * (z, -x, y), and each
triangle (a, b, c) becomes (c, b, a). UVs: int16 / the set's divisor (header), V down as stored; Cast takes them unchanged.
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
    """[{name, positions (N,3) f32 m Y-up, uv (N,2) f32 or None, indices (M,3) int}] for one LOD of each mesh."""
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
        meshes.append({'name': m['name'], 'positions': pos, 'uv': uv, 'indices': idx.reshape(-1, 3),
                       'lods': len(m['lods']), 'packed': m['packed']})
    return meshes


def to_cast(positions, indices):
    """File space (m, Y up) to Cast space (cm, Z up) and Cast's winding."""
    p = np.stack([positions[:, 2], -positions[:, 0], positions[:, 1]], 1) * 100.0
    return p, indices[:, ::-1]


def _cast_meshes(path):
    """{name: {vp, u0, f}} of a .cast file (github.com/dtzxporter/cast)."""
    b = open(path, 'rb').read()
    types = {0x62: 'u1', 0x68: '<u2', 0x69: '<u4', 0x6C: '<u8', 0x66: '<f4', 0x64: '<f8',
             0x7632: ('<f4', 2), 0x7633: ('<f4', 3), 0x7634: ('<f4', 4)}
    out = {}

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
        for _ in range(cc):
            p = node(p)
        if nid.to_bytes(4, 'little') == b'mesh':
            out[props.get('n')] = props
        return o + size

    o = 16
    for _ in range(struct.unpack_from('<I', b, 8)[0]):
        o = node(o)
    return out


def check(meshes, cast_path):
    cast = _cast_meshes(cast_path)
    ok = True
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
            good = dp < 0.01 and du < 1e-4 and same_f
        print(line, 'OK' if good else 'MISMATCH')
        ok &= good
    missing = set(cast) - {m['name'] for m in meshes}
    for n in sorted(missing, key=str):
        print('%-12s in the cast only' % n)
    return ok and not missing


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    ms = parse(open(sys.argv[1], 'rb').read())
    for m in ms:
        p, uv = m['positions'], m['uv']
        print('%-12s %6d verts %6d tris  LODs %d packed %d  bbox %s..%s m  uv %s' % (
            m['name'], len(p), len(m['indices']), m['lods'], m['packed'],
            np.round(p.min(0), 3), np.round(p.max(0), 3),
            'none' if uv is None else '%.3f..%.3f, %.3f..%.3f' % (uv[:, 0].min(), uv[:, 0].max(), uv[:, 1].min(), uv[:, 1].max())))
    if len(sys.argv) > 3 and sys.argv[2] == '--check':
        sys.exit(0 if check(ms, sys.argv[3]) else 1)
