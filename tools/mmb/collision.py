"""A prop's collision (.mphys) as a box around our model (docs/re/collision.md): the engine's unit box
(`sd_default_box_1x1x1_center.mphys`, two shapes) renamed to the collision names a template's graph object asks
for, and every coordinate of it moved to our box.

    PHYS, u32 version, u32 offset of section B, u32 n, u32 offset of each section B block;
    section A: per shape: name\\0, u16, half extents (3 f32), 4x4 matrix, ..., a Havok tag file (convex polytope:
               8 vertices as f32 x3, 6 planes as f32 x4, radius 0.01), its AABB, ff ff;
    section B: per shape: 08 00, u32 size, ..., a Havok tag file (the same box quantized: AABB, 11/11/10-bit
               steps), ff ff.
"""
import struct

RADIUS = 0.01
HALF = 0.49999988079071045        # fc ff ff 3e: the unit box's half extent
INNER = (0.49000000953674316, 0.4899999797344208)  # 4b e1 fa 3e, 4a e1 fa 3e: half extent less the radius
UNIT = 1.0
STEPS = (struct.unpack('<f', bytes.fromhex('0010003a'))[0], struct.unpack('<f', bytes.fromhex('0010003a'))[0],
         struct.unpack('<f', bytes.fromhex('0620803a'))[0])


def _f(data, o):
    return struct.unpack_from('<f', data, o)[0]


def _near(v, targets, eps=1e-6):
    return any(abs(abs(v) - t) < eps for t in targets)


def _scale_shapes(data, center, half):
    """Every coordinate of the unit box (found by its values, at any byte offset) moved to `center` +- `half`."""
    out = bytearray(data)
    n = len(data)
    done = set()

    def put(o, v):
        struct.pack_into('<f', out, o, v)
        done.update(range(o, o + 4))

    o = 0
    while o + 4 <= n:
        if o in done:
            o += 1
            continue
        v = _f(data, o)
        # Eight vertices: 24 floats of +-(0.5 - radius), axis = index % 3.
        if _near(v, INNER) and o + 96 <= n and all(_near(_f(data, o + 4 * k), INNER) for k in range(24)):
            for k in range(24):
                a = k % 3
                s = 1 if _f(data, o + 4 * k) > 0 else -1
                put(o + 4 * k, center[a] + s * (half[a] - RADIUS))
            o += 96
            continue
        # A plane: axis-aligned unit normal, then -(0.5 - radius).
        if o + 16 <= n and _near(_f(data, o + 12), INNER) and _f(data, o + 12) < 0:
            nrm = [_f(data, o + 4 * k) for k in range(3)]
            axes = [k for k in range(3) if abs(abs(nrm[k]) - 1) < 1e-5]
            if len(axes) == 1 and all(abs(nrm[k]) < 1e-5 for k in range(3) if k != axes[0]):
                a = axes[0]
                s = 1 if nrm[a] > 0 else -1
                put(o + 12, -(s * center[a] + half[a] - RADIUS))
                o += 16
                continue
        # An AABB corner: three floats of +-0.5.
        if _near(v, (HALF,)) and o + 12 <= n and all(_near(_f(data, o + 4 * k), (HALF,)) for k in range(3)):
            for k in range(3):
                s = 1 if _f(data, o + 4 * k) > 0 else -1
                put(o + 4 * k, center[k] + s * half[k])
            o += 12
            continue
        # The quantization steps (x, y on 11 bits, z on 10) of a 1 m box.
        if o + 12 <= n and all(abs(_f(data, o + 4 * k) - STEPS[k]) < 1e-9 for k in range(3)):
            for k in range(3):
                put(o + 4 * k, STEPS[k] * 2 * half[k])
            o += 12
            continue
        o += 1
    return bytes(out)


def _rename(data, old, new):
    """A shape's name changed: the header's offsets after it moved by the difference."""
    i = data.index(old + b'\0')
    delta = len(new) - len(old)
    out = bytearray(data[:i] + new + data[i + len(old):])
    b_offset, count = struct.unpack_from('<II', out, 8)
    struct.pack_into('<I', out, 8, b_offset + delta if b_offset > i else b_offset)
    for k in range(count):
        at = 16 + 4 * k
        v = struct.unpack_from('<I', out, at)[0]
        struct.pack_into('<I', out, at, v + delta if v > i else v)
    return bytes(out)


def box(unit_box, center, half, physics_name=None, query_name=None):
    """unit_box: the engine's sd_default_box_1x1x1_center.mphys bytes."""
    data = _scale_shapes(unit_box, center, half)
    if physics_name:
        data = _rename(data, b'sd_default_box_1x1x1_center_Concrete_MCOL', physics_name.encode())
    if query_name:
        data = _rename(data, b'sd_default_box_1x1x1_center_COL', query_name.encode())
    # Each shape's header: name\0, u16, then its half extents (not a corner: no centre in them).
    out = bytearray(data)
    for name in (physics_name or 'sd_default_box_1x1x1_center_Concrete_MCOL', query_name or 'sd_default_box_1x1x1_center_COL'):
        at = out.index(name.encode() + b'\0') + len(name) + 1 + 2
        struct.pack_into('<3f', out, at, *half)
    return bytes(out)


def bounds(positions):
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    return [(lo[k] + hi[k]) / 2 for k in range(3)], [max(0.02, (hi[k] - lo[k]) / 2) for k in range(3)]
