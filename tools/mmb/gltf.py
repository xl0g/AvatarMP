"""glTF 2.0 (.gltf + .bin) to the geometry tools/mmb writes: positions, normals, tangents, uvs, indices.

    python3 gltf.py <model.gltf> <template.mmb> <out.mmb> [--region u0 v0 u1 v1] [--textures <D.dds> <M.dds> <N.dds>]

--textures: the first material's textures written as the game's (1024 x 1024), on these templates (game
textures of the same kinds): <out>_D.dds (base colour, BC1), <out>_M.dds (metal in R, roughness in G, B 1;
BC1), <out>_N.dds (normal map, BC7, x in alpha, y in green flipped to DirectX's).

Every mesh primitive of every node is taken (node transforms applied), in metres, y up (glTF's axes are the
game's). The template's LODs are filled from our mesh: LOD 0 whole, the others simplified by vertex clustering.
"""
import json, math, os, struct, sys

_COMPONENTS = {5120: 'b', 5121: 'B', 5122: 'h', 5123: 'H', 5125: 'I', 5126: 'f'}
_COUNT = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}


def _accessor(g, buffers, index):
    a = g['accessors'][index]
    view = g['bufferViews'][a['bufferView']]
    data = buffers[view['buffer']]
    fmt = _COMPONENTS[a['componentType']]
    n = _COUNT[a['type']]
    size = struct.calcsize('<' + fmt)
    stride = view.get('byteStride') or size * n
    base = view.get('byteOffset', 0) + a.get('byteOffset', 0)
    out = []
    for i in range(a['count']):
        v = struct.unpack_from('<%d%s' % (n, fmt), data, base + i * stride)
        out.append(v if n > 1 else v[0])
    return out


def _matrix(node):
    if 'matrix' in node:
        m = node['matrix']
        return [[m[c * 4 + r] for c in range(4)] for r in range(4)]
    t = node.get('translation', [0, 0, 0])
    x, y, z, w = node.get('rotation', [0, 0, 0, 1])
    s = node.get('scale', [1, 1, 1])
    r = [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
         [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
         [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]
    return [[r[i][0] * s[0], r[i][1] * s[1], r[i][2] * s[2], t[i]] for i in range(3)] + [[0, 0, 0, 1]]


def _mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def _norm(v):
    n = math.sqrt(sum(c * c for c in v)) or 1.0
    return tuple(c / n for c in v)


def load(path):
    g = json.load(open(path))
    here = os.path.dirname(path)
    buffers = [open(os.path.join(here, b['uri']), 'rb').read() for b in g['buffers']]
    pos, nrm, uv, idx = [], [], [], []

    def visit(n, parent):
        node = g['nodes'][n]
        m = _mul(parent, _matrix(node))
        if 'mesh' in node:
            for p in g['meshes'][node['mesh']]['primitives']:
                if p.get('mode', 4) != 4:
                    continue
                a = p['attributes']
                base = len(pos)
                for x, y, z in _accessor(g, buffers, a['POSITION']):
                    pos.append(tuple(m[i][0] * x + m[i][1] * y + m[i][2] * z + m[i][3] for i in range(3)))
                normals = _accessor(g, buffers, a['NORMAL']) if 'NORMAL' in a else [(0, 1, 0)] * (len(pos) - base)
                for x, y, z in normals:
                    nrm.append(_norm(tuple(m[i][0] * x + m[i][1] * y + m[i][2] * z for i in range(3))))
                uv.extend(_accessor(g, buffers, a['TEXCOORD_0']) if 'TEXCOORD_0' in a else [(0.0, 0.0)] * (len(pos) - base))
                ii = _accessor(g, buffers, p['indices']) if 'indices' in p else list(range(len(pos) - base))
                idx.extend(i + base for i in ii)
        for c in node.get('children', []):
            visit(c, m)

    ident = [[1 if i == j else 0 for j in range(4)] for i in range(4)]
    scene = g['scenes'][g.get('scene', 0)] if 'scenes' in g else {'nodes': range(len(g['nodes']))}
    for n in scene['nodes']:
        visit(n, ident)
    return pos, nrm, tangents(pos, nrm, uv, idx), uv, idx


def tangents(pos, nrm, uv, idx):
    """Per-vertex tangents from the uv derivatives, made orthogonal to the normal."""
    acc = [[0.0, 0.0, 0.0] for _ in pos]
    for t in range(0, len(idx), 3):
        a, b, c = idx[t:t + 3]
        e1 = [pos[b][k] - pos[a][k] for k in range(3)]
        e2 = [pos[c][k] - pos[a][k] for k in range(3)]
        du1, dv1 = uv[b][0] - uv[a][0], uv[b][1] - uv[a][1]
        du2, dv2 = uv[c][0] - uv[a][0], uv[c][1] - uv[a][1]
        det = du1 * dv2 - du2 * dv1
        if abs(det) < 1e-12:
            continue
        r = 1.0 / det
        tv = [(e1[k] * dv2 - e2[k] * dv1) * r for k in range(3)]
        for v in (a, b, c):
            for k in range(3):
                acc[v][k] += tv[k]
    out = []
    for n, tv in zip(nrm, acc):
        d = sum(tv[k] * n[k] for k in range(3))
        t = [tv[k] - n[k] * d for k in range(3)]
        if sum(x * x for x in t) < 1e-12:
            t = [1.0, 0.0, 0.0] if abs(n[0]) < 0.9 else [0.0, 0.0, 1.0]
        out.append(_norm(t))
    return out


def simplify(g, cells, uv_grid=4):
    """Vertex clustering: vertices in one grid cell (cells across the largest extent) and close in uv merged;
    triangles left without area dropped."""
    pos, nrm, tan, uv, idx = g[:5]
    lo = [min(p[k] for p in pos) for k in range(3)]
    ext = max(max(p[k] for p in pos) - lo[k] for k in range(3)) or 1.0
    step = ext / cells
    key_of, rep = {}, []
    remap = []
    for i, p in enumerate(pos):
        key = tuple(int((p[k] - lo[k]) / step) for k in range(3)) + (round(uv[i][0] * uv_grid), round(uv[i][1] * uv_grid))
        if key not in key_of:
            key_of[key] = len(rep)
            rep.append([])
        rep[key_of[key]].append(i)
        remap.append(key_of[key])
    P, N, T, U = [], [], [], []
    for group in rep:
        k = len(group)
        P.append(tuple(sum(pos[i][c] for i in group) / k for c in range(3)))
        N.append(_norm(tuple(sum(nrm[i][c] for i in group) for c in range(3))))
        T.append(_norm(tuple(sum(tan[i][c] for i in group) for c in range(3))))
        U.append(tuple(sum(uv[i][c] for i in group) / k for c in range(2)))
    out, seen = [], set()
    for t in range(0, len(idx), 3):
        a, b, c = (remap[i] for i in idx[t:t + 3])
        if a == b or b == c or a == c:
            continue
        key = tuple(sorted((a, b, c)))
        if key in seen:
            continue
        seen.add(key)
        out += [a, b, c]
    used = sorted(set(out))
    new = {v: i for i, v in enumerate(used)}
    return ([P[v] for v in used], [N[v] for v in used], [T[v] for v in used], [U[v] for v in used], [new[v] for v in out])


def textures(path, templates, out_base):
    """The first material's base colour, metal-roughness and normal textures to the game's STF files."""
    import numpy as np
    from PIL import Image
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'stf'))
    import stf
    g = json.load(open(path))
    here = os.path.dirname(path)
    mat = g['materials'][0]
    pbr = mat.get('pbrMetallicRoughness', {})

    def image(ref):
        uri = g['images'][g['textures'][ref['index']]['source']]['uri']
        return np.asarray(Image.open(os.path.join(here, uri)).convert('RGB').resize((1024, 1024), Image.LANCZOS)) / 255.0
    written = []
    if 'baseColorTexture' in pbr:
        open(out_base + '_D.dds', 'wb').write(stf.write(templates[0], image(pbr['baseColorTexture'])))
        written.append(out_base + '_D.dds')
    if 'metallicRoughnessTexture' in pbr:
        a = image(pbr['metallicRoughnessTexture'])  # glTF: roughness in G, metal in B
        open(out_base + '_M.dds', 'wb').write(stf.write(templates[1], np.stack([a[..., 2], a[..., 1], np.ones_like(a[..., 0])], -1)))
        written.append(out_base + '_M.dds')
    if 'normalTexture' in mat:
        open(out_base + '_N.dds', 'wb').write(stf.write_normal(templates[2], image(mat['normalTexture']) * 2 - 1))
        written.append(out_base + '_N.dds')
    return written


def lods(g, cells=(None, 18, 11, 6)):
    return [g if c is None else simplify(g, c) for c in cells]


if __name__ == '__main__':
    import mmb, shapes, write_mmb
    src, template, target = sys.argv[1:4]
    geo = [shapes.fix_winding(x) for x in lods(load(src))]
    if '--region' in sys.argv:
        r = tuple(float(x) for x in sys.argv[sys.argv.index('--region') + 1:][:4])
        geo = [shapes.uv_into(x, r) for x in geo]
    if '--textures' in sys.argv:
        t = sys.argv[sys.argv.index('--textures') + 1:][:3]
        print('textures', textures(src, t, os.path.splitext(target)[0]))
    out = write_mmb.hide_other_meshes(write_mmb.write_lods(template, 0, lods_geometry=geo), 0)
    open(target, 'wb').write(out)
    m = mmb.read(bytes(out))['meshes'][0]
    print(target, len(out), 'bytes; classic', m['v128'], 'LODs', [(l[0], l[1] // 3) for l in m['lods']])
