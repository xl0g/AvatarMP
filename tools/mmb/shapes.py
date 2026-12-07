"""Simple test shapes as triangle lists (positions, normals, tangents, uvs, indices[, skin]), outward-wound as the
game's (cross(b - a, c - a) along the normal)."""
import math, struct


def sphere(center, radius, rings=12, segments=18):
    pos, nrm, tan, uv, idx = [], [], [], [], []
    for r in range(rings + 1):
        th = math.pi * r / rings
        for sgm in range(segments + 1):
            ph = 2 * math.pi * sgm / segments
            n = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
            pos.append(tuple(center[k] + radius * n[k] for k in range(3)))
            nrm.append(n)
            tan.append((-math.sin(ph), 0.0, math.cos(ph)))
            uv.append((sgm / segments, r / rings))
    w = segments + 1
    for r in range(rings):
        for sgm in range(segments):
            a, b, c, d = r * w + sgm, r * w + sgm + 1, (r + 1) * w + sgm, (r + 1) * w + sgm + 1
            idx += [a, b, c, b, d, c]
    return pos, nrm, tan, uv, idx


def torus(center, major, minor, rings=24, sides=10):
    pos, nrm, tan, uv, idx = [], [], [], [], []
    for i in range(rings + 1):
        u = 2 * math.pi * i / rings
        for j in range(sides + 1):
            v = 2 * math.pi * j / sides
            n = (math.cos(v) * math.cos(u), math.sin(v), math.cos(v) * math.sin(u))
            pos.append((center[0] + (major + minor * math.cos(v)) * math.cos(u), center[1] + minor * math.sin(v),
                        center[2] + (major + minor * math.cos(v)) * math.sin(u)))
            nrm.append(n)
            tan.append((-math.sin(u), 0.0, math.cos(u)))
            uv.append((i / rings, j / sides))
    w = sides + 1
    for i in range(rings):
        for j in range(sides):
            a, b, c, d = i * w + j, i * w + j + 1, (i + 1) * w + j, (i + 1) * w + j + 1
            idx += [a, b, c, b, d, c]
    return pos, nrm, tan, uv, idx


def fix_winding(g):
    """Each triangle turned so its face normal follows the vertex normals."""
    pos, nrm, tan, uv, idx = g[:5]
    out = []
    for t in range(0, len(idx), 3):
        a, b, c = idx[t:t + 3]
        e1 = [pos[b][k] - pos[a][k] for k in range(3)]
        e2 = [pos[c][k] - pos[a][k] for k in range(3)]
        cr = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
        nn = [nrm[a][k] + nrm[b][k] + nrm[c][k] for k in range(3)]
        if math.sqrt(sum(x * x for x in cr)) < 1e-9:
            continue  # degenerate (no area): dropped, as the teapot's
        out += [a, b, c] if sum(cr[k] * nn[k] for k in range(3)) >= 0 else [a, c, b]
    return (pos, nrm, tan, uv, out) + tuple(g[5:])


def bound_to(g, bone):
    """Every vertex 100 % on one bone: weights (255, 0...), then indices (bone, 0...)."""
    skin = [bytes([255, 0, 0, 0, 0, 0, 0, 0, bone, 0, 0, 0, 0, 0, 0, 0])] * len(g[0])
    return tuple(g[:5]) + (skin,)


def merge(*gs):
    out = [[], [], [], [], [], []]
    for g in gs:
        base = len(out[0])
        for k in range(4):
            out[k] += g[k]
        out[4] += [i + base for i in g[4]]
        out[5] += g[5]
    return tuple(out)


# The Na'vi cup's texture is an atlas: its plain plank (u 0.07..0.27, v 0.32..0.90) takes a whole mesh.
CUP_PLANK = (0.07, 0.32, 0.27, 0.90)


def uv_into(g, region=CUP_PLANK):
    """Every uv (scaled down by the largest, when above 1) moved into one region of the texture."""
    u0, v0, u1, v1 = region
    big = max(1.0, max(max(abs(c) for c in uv) for uv in g[3]))
    uvs = [(u0 + (u1 - u0) * min(1.0, max(0.0, u / big)), v0 + (v1 - v0) * min(1.0, max(0.0, v / big))) for u, v in g[3]]
    return tuple(g[:3]) + (uvs,) + tuple(g[4:])
