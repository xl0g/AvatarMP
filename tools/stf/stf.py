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
    if source == 'porcelain':
        img = porcelain()
    else:
        from PIL import Image
        img = np.asarray(Image.open(source).convert('RGB').resize((1024, 1024)), dtype=float) / 255
    open(target, 'wb').write(write(template, img))
    print(target)
