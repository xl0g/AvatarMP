"""Snowdrop STF textures (docs/re/asset_streaming.md 2b): an image written as a game BC1 texture.

    python3 stf.py <template.dds> <image.png|porcelain> <out.dds>

The template (a game texture of the same size and format: 1024 x 1024 BC1, five entries) gives the header;
our mips are box-filtered, BC1-encoded (4-colour blocks), laid out as the game's: the small mips (1 .. 64)
smallest first plus its 8-byte marker, then 128 .. 1024; the 19-byte tail with our mean colour.
"""
import struct, sys
import numpy as np


def bc1(img):
    """img: (h, w, 3) floats 0..1, h and w multiples of 4 (or 1, 2: padded). Returns BC1 bytes."""
    h, w, _ = img.shape
    if h < 4 or w < 4:
        img = np.pad(img, ((0, max(0, 4 - h)), (0, max(0, 4 - w)), (0, 0)), mode='edge')
        h, w = img.shape[:2]
    blocks = img.reshape(h // 4, 4, w // 4, 4, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 3)
    lo, hi = blocks.min(1), blocks.max(1)

    def to565(c):
        r = np.round(c[:, 0] * 31).astype(np.uint32)
        g = np.round(c[:, 1] * 63).astype(np.uint32)
        b = np.round(c[:, 2] * 31).astype(np.uint32)
        return (r << 11) | (g << 5) | b

    def from565(v):
        return np.stack([((v >> 11) & 31) / 31, ((v >> 5) & 63) / 63, (v & 31) / 31], 1)

    c0, c1 = to565(hi), to565(lo)
    swap = c0 < c1
    c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    same = c0 == c1
    c0 = np.where(same & (c0 < 0xFFFF), c0 + 1, c0)  # keep 4-colour mode (c0 > c1)
    c1 = np.where(same & (c0 == 0xFFFF), c1 - 1, c1)
    p0, p1 = from565(c0), from565(c1)
    pal = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3], 1)  # (n, 4, 3)
    dist = ((blocks[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)  # (n, 16, 4)
    idx = dist.argmin(-1).astype(np.uint32)
    bits = (idx << (2 * np.arange(16, dtype=np.uint32))).sum(1).astype(np.uint32)
    out = np.zeros(len(blocks), dtype=[('c0', '<u2'), ('c1', '<u2'), ('i', '<u4')])
    out['c0'], out['c1'], out['i'] = c0, c1, bits
    return out.tobytes()


def mips(img):
    out = [img]
    while out[-1].shape[0] > 1:
        a = out[-1]
        out.append((a[0::2, 0::2] + a[1::2, 0::2] + a[0::2, 1::2] + a[1::2, 1::2]) / 4)
    return out


def bc7_constant(rgba):
    """One BC7 block (mode 6) of a single colour: endpoints 7 bits + a shared p-bit each (so the 8-bit values come
    out with the p-bit as their lowest bit: odd values when p = 1)."""
    p = 1
    e = [c >> 1 for c in rgba]
    v = 1 << 6  # mode 6
    pos = 7
    for c in range(4):
        for _ in range(2):
            v |= e[c] << pos
            pos += 7
    v |= p << pos
    v |= p << (pos + 1)
    return v.to_bytes(16, 'little')  # indices all 0: endpoint 0


def write_flat_normal(template, rgba=(129, 129, 255, 255)):
    """A flat normal map (format 331: BC7, 1024 x 1024, the small mips 1 .. 32 in the first entry, smallest
    first, no marker) on a template's header and tail."""
    t = open(template, 'rb').read()
    bits = struct.unpack_from('<Q', t, 4)[0]
    assert bits & 0x3FF == 331 and (bits >> 10) & 0x7FFF == 1024
    block = bc7_constant(rgba)
    data = bytearray(t[:0x4C])
    for size in [1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024]:
        data += block * max(1, (size // 4) ** 2)
    out = bytes(data) + t[-19:]
    assert len(out) == len(t), (len(out), len(t))
    return out


_BC7_WEIGHTS = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64])


def bc7(img):
    """img: (h, w, 4) uint8, h and w multiples of 4 (or 1, 2: padded). Mode 6 blocks (one subset, RGBA 7 bits and
    a p-bit of 1 per end, 4-bit indices): ends along each block's bounding box, turned per channel by its
    correlation with the widest one."""
    h, w, _ = img.shape
    if h < 4 or w < 4:
        img = np.pad(img, ((0, max(0, 4 - h)), (0, max(0, 4 - w)), (0, 0)), mode='edge')
        h, w = img.shape[:2]
    px = img.reshape(h // 4, 4, w // 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 4).astype(np.float64)
    lo, hi = px.min(1), px.max(1)
    main = (hi - lo).argmax(1)
    ref = np.take_along_axis(px, main[:, None, None].repeat(16, 1), 2)[:, :, 0]
    cov = ((px - px.mean(1, keepdims=True)) * (ref - ref.mean(1, keepdims=True))[:, :, None]).sum(1)
    e0 = np.where(cov < 0, hi, lo)
    e1 = np.where(cov < 0, lo, hi)
    q = lambda e: (np.clip(np.round((e - 1) / 2), 0, 127)).astype(np.int64)
    q0, q1 = q(e0), q(e1)
    v0, v1 = (q0 << 1 | 1).astype(np.float64), (q1 << 1 | 1).astype(np.float64)
    pal = ((64 - _BC7_WEIGHTS)[None, :, None] * v0[:, None, :] + _BC7_WEIGHTS[None, :, None] * v1[:, None, :] + 32) // 64
    idx = ((px[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1).argmin(-1)
    flip = idx[:, 0] >= 8  # the first index has 3 bits: its top bit 0
    q0[flip], q1[flip] = q1[flip].copy(), q0[flip].copy()
    idx[flip] = 15 - idx[flip]
    out = bytearray()
    for b in range(len(px)):
        v, pos = 1 << 6, 7
        for c in range(4):
            v |= int(q0[b, c]) << pos
            v |= int(q1[b, c]) << (pos + 7)
            pos += 14
        v |= 1 << 63 | 1 << 64
        pos = 65
        for i in range(16):
            bits = 3 if i == 0 else 4
            v |= int(idx[b, i]) << pos
            pos += bits
        out += v.to_bytes(16, 'little')
    return bytes(out)


def write_normal(template, normals, flip_y=True):
    """A tangent-space normal map (h, w, 3 floats -1..1, OpenGL's: green up) as the game's (format 331, BC7,
    1024 x 1024): x in alpha (and red), y in green (DirectX's: down, when flip_y), blue 255; the mips
    renormalised, smallest first."""
    t = open(template, 'rb').read()
    bits = struct.unpack_from('<Q', t, 4)[0]
    assert bits & 0x3FF == 331 and (bits >> 10) & 0x7FFF == 1024 == normals.shape[0] == normals.shape[1]
    data = bytearray(t[:0x4C])
    for level in reversed(mips(normals)):  # 1 .. 1024
        n = level / np.maximum(np.linalg.norm(level, axis=-1, keepdims=True), 1e-6)
        x, y = n[..., 0], -n[..., 1] if flip_y else n[..., 1]
        enc = lambda c: np.clip(np.round((c * 0.5 + 0.5) * 255), 0, 255)
        rgba = np.stack([enc(x), enc(y), np.full_like(x, 255), enc(x)], -1).astype(np.uint8)
        data += bc7(rgba)
    out = bytes(data) + t[-19:]
    assert len(out) == len(t), (len(out), len(t))
    return out


def single_entry(data):
    """The same texture with every mip in its first entry (read by path, as the loader reads the first; the
    streamer never asks for a bigger entry of a file the archives do not have)."""
    data = bytearray(data)
    bits = struct.unpack_from('<Q', data, 4)[0]
    entries = [x for x in struct.unpack_from('<16I', data, 0x0C) if x]
    size = sum((x & 0x7FFFFF) << (x >> 27) for x in entries)
    mips = sum((x >> 23) & 15 for x in entries)
    assert size < 1 << 23 and mips < 16
    bits = (bits & ~(0x3F << 56)) | (1 << 60)  # entry count: 0 + 1
    struct.pack_into('<Q', data, 4, bits)
    struct.pack_into('<16I', data, 0x0C, size | (mips << 23), *([0] * 15))
    return bytes(data)


def write(template, img):
    t = open(template, 'rb').read()
    bits = struct.unpack_from('<Q', t, 4)[0]
    w, h = (bits >> 10) & 0x7FFF, (bits >> 25) & 0x7FFF
    assert (w, h) == img.shape[1::-1] == (1024, 1024) and bits & 0x3FF in (284, 285)
    m = mips(img)  # 1024 .. 1
    small = b''.join(bc1(m[k]) for k in range(len(m) - 1, 3, -1))  # 1 .. 64
    data = t[:0x4C] + small + b'\xfa\x7f' * 4
    for k in (3, 2, 1, 0):  # 128 .. 1024
        data += bc1(m[k])
    mean = img.reshape(-1, 3).mean(0)
    tail = bytearray(t[-19:])
    struct.pack_into('<3e', tail, 11, *mean)
    out = data + bytes(tail)
    assert len(out) == len(t), (len(out), len(t))
    return out


def porcelain(n=1024):
    """White porcelain with blue bands and dots, in uv space (the teapot's patches each span 0..1)."""
    y, x = np.mgrid[0:n, 0:n] / n
    img = np.ones((n, n, 3)) * np.array([0.93, 0.93, 0.9])
    blue = np.array([0.12, 0.25, 0.65])
    band = (np.abs(y - 0.5) < 0.06) | (np.abs(y - 0.15) < 0.02) | (np.abs(y - 0.85) < 0.02)
    dots = ((x * 8 % 1 - 0.5) ** 2 + (y * 8 % 1 - 0.5) ** 2) < 0.04
    mask = band | (dots & (np.abs(y - 0.5) > 0.12))
    img[mask] = blue
    return img


if __name__ == '__main__':
    template, source, target = sys.argv[1:4]
    if source == 'flat-normal':
        open(target, 'wb').write(write_flat_normal(template))
        print(target)
        sys.exit(0)
    if source.startswith('mask:'):  # mask:r,g,b (0..1 each)
        img = np.ones((1024, 1024, 3)) * np.array([float(x) for x in source[5:].split(',')])
    elif source == 'porcelain':
        img = porcelain()
    else:
        from PIL import Image
        img = np.asarray(Image.open(source).convert('RGB').resize((1024, 1024)), dtype=float) / 255
    open(target, 'wb').write(write(template, img))
    print(target)
