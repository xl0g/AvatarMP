"""A small house (walls with a door and windows, a gable roof, a floor) as a triangle list, outward faces and
inner faces; `detail` subdivides every quad (LODs of different vertex counts)."""
import math


def _quad(out, a, b, c, d, n, detail, uv_scale=0.12):
    """a b c d counter-clockwise seen from where n points; subdivided detail x detail."""
    pos, nrm, tan, uv, idx = out
    base = len(pos)
    t = [b[k] - a[k] for k in range(3)]
    l = math.sqrt(sum(x * x for x in t)) or 1.0
    t = tuple(x / l for x in t)
    for i in range(detail + 1):
        for j in range(detail + 1):
            u, v = i / detail, j / detail
            p = [a[k] + (b[k] - a[k]) * u + (d[k] - a[k]) * v + (c[k] - b[k] - d[k] + a[k]) * u * v for k in range(3)]
            pos.append(tuple(p))
            nrm.append(n)
            tan.append(t)
            # world-scaled uvs (planar on the quad), wrapped by the texture sampler
            du = math.dist(a, b) * u * uv_scale
            dv = math.dist(a, d) * v * uv_scale
            uv.append((du % 1.0, dv % 1.0) if False else (du, dv))
    w = detail + 1
    for i in range(detail):
        for j in range(detail):
            p00, p10, p01, p11 = base + i * w + j, base + (i + 1) * w + j, base + i * w + j + 1, base + (i + 1) * w + j + 1
            idx += [p00, p10, p11, p00, p11, p01]


def house(detail=1, w=6.0, dpt=5.0, h=3.0, roof=1.8, wall=0.15, inner=True, openings=True):
    out = ([], [], [], [], [])
    x0, x1, z0, z1 = -w / 2, w / 2, -dpt / 2, dpt / 2

    def wall_face(p0, p1, y0, y1, n, holes=()):
        """A vertical wall from p0 to p1 (x, z), cut by holes [(u0, u1, y0, y1)] along it."""
        L = math.dist(p0, p1)
        at = lambda u, y: (p0[0] + (p1[0] - p0[0]) * u / L, y, p0[1] + (p1[1] - p0[1]) * u / L)
        cuts = sorted(holes)
        # strips between holes
        us = [0.0]
        for u0, u1, _, _ in cuts:
            us += [u0, u1]
        us.append(L)
        for k in range(0, len(us), 2):
            if us[k + 1] > us[k]:
                _quad(out, at(us[k], y0), at(us[k + 1], y0), at(us[k + 1], y1), at(us[k], y1), n, detail)
        for u0, u1, hy0, hy1 in cuts:
            if hy0 > y0:
                _quad(out, at(u0, y0), at(u1, y0), at(u1, hy0), at(u0, hy0), n, detail)
            if hy1 < y1:
                _quad(out, at(u0, hy1), at(u1, hy1), at(u1, y1), at(u0, y1), n, detail)

    door = (2.4, 3.6, 0.0, 2.2)
    if not openings:
        door = win_a = win_b = win_s = None
    if openings:
        win_a, win_b = (0.8, 1.8, 1.0, 2.0), (4.2, 5.2, 1.0, 2.0)
        win_s = (1.8, 3.2, 1.0, 2.0)
    holes = lambda *h: tuple(x for x in h if x)
    for inset, sign in ((0.0, 1.0), (wall, -1.0))[:2 if inner else 1]:
        a0, a1, b0, b1 = x0 + inset, x1 - inset, z0 + inset, z1 - inset
        f = lambda n: tuple(sign * c for c in n)
        # front (z1, facing +z) with the door and two windows; back (z0); sides with a window each
        wall_face((a0, b1), (a1, b1), 0.0, h, f((0, 0, 1)), holes(door, win_a, win_b))
        wall_face((a1, b0), (a0, b0), 0.0, h, f((0, 0, -1)), holes(win_a, win_b))
        wall_face((a1, b1), (a1, b0), 0.0, h, f((1, 0, 0)), holes(win_s))
        wall_face((a0, b0), (a0, b1), 0.0, h, f((-1, 0, 0)), holes(win_s))
    # gable ends (triangles as degenerate-free quads: two triangles meeting at the ridge)
    for z, n in ((z1, (0, 0, 1)), (z0, (0, 0, -1))):
        for zz, sgn in ((z, 1.0), (z - (wall if z == z1 else -wall), -1.0)):
            nn = tuple(sgn * c for c in n)
            _quad(out, (x0, h, zz), (0.0, h + roof, zz), (0.0, h + roof, zz), (x1, h, zz), nn, detail)
    # roof: two slopes, overhanging 0.4 m, both sides
    oh = 0.4
    for side in (-1, 1):
        xe = side * (w / 2 + oh)
        ye = h - oh * roof / (w / 2)
        nx, ny = side * roof, w / 2
        l = math.hypot(nx, ny)
        n = (nx / l, ny / l, 0.0)
        a, b, c, d = (xe, ye, z1 + oh), (xe, ye, z0 - oh), (0.0, h + roof, z0 - oh), (0.0, h + roof, z1 + oh)
        if side < 0:
            a, b, c, d = b, a, d, c
        _quad(out, a, b, c, d, n, detail)
        _quad(out, d, c, b, a, tuple(-x for x in n), detail)
    # floor
    _quad(out, (x0, 0.02, z1), (x1, 0.02, z1), (x1, 0.02, z0), (x0, 0.02, z0), (0, 1, 0), detail)
    return out


def tiny():
    """One triangle 5 mm wide, under the ground: stands for a mesh we want gone."""
    p = [(0.0, -0.5, 0.0), (0.005, -0.5, 0.0), (0.0, -0.5, 0.005)]
    return p, [(0, 1, 0)] * 3, [(1, 0, 0)] * 3, [(0, 0)] * 3, [0, 2, 1]
