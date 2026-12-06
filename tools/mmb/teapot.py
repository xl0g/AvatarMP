"""The Utah teapot (Newell's 32 Bezier patches) as triangles: positions, normals, tangents, uvs, indices.

The patch data is read as numbers from three.js's TeapotGeometry.js (given as the first argument).
"""
import math, re


def load_patches(js_path):
    text = open(js_path).read()
    def array(name):
        body = text[text.index('const %s = [' % name):]
        body = body[:body.index('];')]
        return [float(x.replace(' ', '')) for x in re.findall(r'-\s*\d+(?:\.\d+)?|\d+(?:\.\d+)?', body.split('[', 1)[1])]
    patches = [int(x) for x in array('teapotPatches')]
    verts = array('teapotVertices')
    pts = [tuple(verts[i:i + 3]) for i in range(0, len(verts), 3)]
    base = 1 if min(patches) == 1 else 0
    return [[pts[i - base] for i in patches[p:p + 16]] for p in range(0, len(patches), 16)], pts


def bern(t):
    s = 1 - t
    return (s * s * s, 3 * t * s * s, 3 * t * t * s, t * t * t)


def bern_d(t):
    s = 1 - t
    return (-3 * s * s, 3 * s * s - 6 * t * s, 6 * t * s - 3 * t * t, 3 * t * t)


def eval_patch(cp, u, v, bu, bv):
    x = y = z = 0.0
    for i in range(4):
        for j in range(4):
            w = bu[i] * bv[j]
            p = cp[i * 4 + j]
            x += w * p[0]; y += w * p[1]; z += w * p[2]
    return (x, y, z)


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a):
    l = math.sqrt(a[0] ** 2 + a[1] ** 2 + a[2] ** 2)
    return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-12 else (0.0, 0.0, 0.0)


def build(js_path, segments=8, scale=0.25):
    patches, _ = load_patches(js_path)
    # Newell's teapot is z-up; the game is y-up: (x, y, z) -> (x, z, -y). Its base sits at z = 0.
    to_game = lambda p: (p[0] * scale, p[2] * scale, -p[1] * scale)
    positions, uvs, tangents, indices = [], [], [], []
    n = segments
    for cp in patches:
        start = len(positions)
        for a in range(n + 1):
            for b in range(n + 1):
                u, v = a / n, b / n
                p = eval_patch(cp, u, v, bern(u), bern(v))
                du = eval_patch(cp, u, v, bern_d(u), bern(v))
                positions.append(to_game(p))
                tangents.append(norm(to_game(du)))
                uvs.append((v, u))
        for a in range(n):
            for b in range(n):
                i0 = start + a * (n + 1) + b
                i1, i2, i3 = i0 + 1, i0 + n + 1, i0 + n + 2
                indices += [i0, i1, i2, i1, i3, i2]
    indices = orient(positions, indices)
    # Smooth normals: face normals summed over vertices at the same place (patch seams, the poles).
    key = lambda p: (round(p[0], 5), round(p[1], 5), round(p[2], 5))
    acc = {}
    for t in range(0, len(indices), 3):
        a, b, c = (positions[i] for i in indices[t:t + 3])
        fn = cross(sub(b, a), sub(c, a))
        for i in indices[t:t + 3]:
            k = key(positions[i])
            s = acc.get(k, (0.0, 0.0, 0.0))
            acc[k] = (s[0] + fn[0], s[1] + fn[1], s[2] + fn[2])
    normals = [norm(acc[key(p)]) for p in positions]
    # Degenerate triangles out (the patches collapse to points at the lid's top and the bottom).
    clean = []
    for t in range(0, len(indices), 3):
        a, b, c = indices[t:t + 3]
        pa, pb, pc = positions[a], positions[b], positions[c]
        if math.sqrt(sum(x * x for x in cross(sub(pb, pa), sub(pc, pa)))) > 1e-10:
            clean += [a, b, c]
    return positions, normals, tangents, uvs, clean


def orient(positions, indices):
    """Newell's patches are not all wound alike: triangles turned consistently across shared edges (welded by
    position), then each connected part turned outwards (positive signed volume about its centroid)."""
    key = lambda i: tuple(round(c, 5) for c in positions[i])
    tris = [list(indices[t:t + 3]) for t in range(0, len(indices), 3)]
    edges = {}
    for f, tri in enumerate(tris):
        k = [key(i) for i in tri]
        for e in range(3):
            a, b = k[e], k[(e + 1) % 3]
            if a != b:
                edges.setdefault(frozenset((a, b)), []).append(f)
    def directed(f, a, b):
        k = [key(i) for i in tris[f]]
        return any(k[e] == a and k[(e + 1) % 3] == b for e in range(3))
    seen = [False] * len(tris)
    for start in range(len(tris)):
        if seen[start]:
            continue
        seen[start] = True
        part, queue = [start], [start]
        while queue:
            f = queue.pop()
            k = [key(i) for i in tris[f]]
            for e in range(3):
                a, b = k[e], k[(e + 1) % 3]
                for g in edges.get(frozenset((a, b)), []):
                    if g == f or seen[g]:
                        continue
                    # consistent neighbours run the shared edge the other way
                    if directed(g, a, b):
                        tris[g][1], tris[g][2] = tris[g][2], tris[g][1]
                    seen[g] = True
                    part.append(g)
                    queue.append(g)
        pts = [positions[i] for f in part for i in tris[f]]
        c = [sum(p[k] for p in pts) / len(pts) for k in range(3)]
        vol = 0.0
        for f in part:
            a, b, d = (sub(positions[i], c) for i in tris[f])
            x = cross(a, b)
            vol += x[0] * d[0] + x[1] * d[1] + x[2] * d[2]
        if vol < 0:
            for f in part:
                tris[f][1], tris[f][2] = tris[f][2], tris[f][1]
    return [i for t in tris for i in t]
