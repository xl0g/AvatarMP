#!/usr/bin/env python3
"""Read-only layout probe for the AFOP Snowdrop archive (rogue/sdf/pc/data).

Prints the sdf.sdftoc header, checks the section layout adds up, reports whether the
file table is encrypted, and classifies the first block of every .sdfdata file by its
leading bytes. It never decrypts or decompresses game content and never writes to the
game folder. See docs/tools/model_viewer.md.

Run with a memory cap (files are mmapped, nothing large is read into memory):
  systemd-run --user --scope -q -p MemoryMax=4G -p MemorySwapMax=0 \
      python3 -I tools/viewer/sdf_probe.py "<AFOP>/rogue/sdf/pc/data"
"""
import collections
import math
import mmap
import os
import struct
import sys

TAG_MASSIVE = b"massive\0"
TAG_UBISOFT = b"ubisoft\0"
TAG_SIZE = 48  # "massive\0" + 32-byte hash + "ubisoft\0"
DDS_HEADER_SLOT = 0x98
SIGNATURE_SIZE = 0x140
LOCALE_COUNT = 10

BLOCK_KINDS = {
    b"\x8c\x0a": "oodle kraken",
    b"\xcc\x0a": "oodle kraken (flagged)",
    b"\x8c\x0c": "oodle leviathan",
    b"\x8c\x06": "oodle mermaid",
    b"RI": "RIFF (wwise audio)",
    b"KB": "bink video",
    b"\x00\x00": "zero / padding",
}


def entropy(data):
    counts = collections.Counter(data)
    return -sum(c / len(data) * math.log2(c / len(data)) for c in counts.values())


def probe_toc(path):
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        magic, ver, ft_dec, ft_comp, first, ndata, ndds, nset = struct.unpack_from("<4sIiiiiii", m, 0)
        if magic != b"WEST":
            sys.exit(f"{path}: bad magic {magic!r}")
        print(f"sdftoc: version 0x{ver:X}, file table {ft_comp} B packed -> {ft_dec} B, "
              f"{ndata} data file slots, {ndds} DDS headers, {nset} index-range settings")
        o = 0x30
        if m[o:o + 8] != TAG_MASSIVE or m[o + 40:o + 48] != TAG_UBISOFT:
            sys.exit("start tag missing")
        o += TAG_SIZE
        has_sign, is_encrypted = m[o], m[o + 1]
        o += 2
        print(f"signed: {bool(has_sign)}, file table encrypted: {bool(is_encrypted)}")
        if has_sign:
            o += SIGNATURE_SIZE
        settings = [struct.unpack_from("<Ii", m, o + 8 * i) for i in range(nset)]
        o += 8 * nset
        print("index ranges (hash, value):", ", ".join(f"{h:08X}={v}" for h, v in settings))
        locales = [m[o + 6 * i:o + 6 * i + 6].split(b"\0")[0] for i in range(LOCALE_COUNT)]
        o += 6 * LOCALE_COUNT
        print("locales:", ", ".join(l.decode("ascii", "replace") for l in locales if l.isascii() and l[:1].isalpha()))
        sizes = struct.unpack_from(f"<{ndata}I", m, o)
        o += 4 * ndata
        bad = sum(1 for i in range(ndata) if m[o + TAG_SIZE * i:o + TAG_SIZE * i + 8] != TAG_MASSIVE)
        o += TAG_SIZE * ndata + 8 * ndata  # tags + per-file hashes
        o += DDS_HEADER_SLOT * ndds
        end_ok = m[o + ft_comp:o + ft_comp + 8] == TAG_MASSIVE
        print(f"data files in use: {sum(1 for s in sizes if s)}, bad data-file tags: {bad}")
        print(f"file table at 0x{o:X}, end tag ok: {end_ok}, "
              f"layout accounts for {o + ft_comp + TAG_SIZE} of {len(m)} bytes")
        head = bytes(m[o:o + 4096])
        print(f"file table first bytes {head[:16].hex()}, entropy {entropy(head):.3f} bits/byte "
              f"({'looks encrypted' if entropy(head) > 7.9 and head[:1] != b'x' else 'looks plain'})")


def probe_data(directory):
    kinds = collections.Counter()
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".sdfdata"):
            continue
        with open(os.path.join(directory, name), "rb") as f:
            head = f.read(10)
        if head[:4] != b"BERG":
            kinds["no BERG header"] += 1
            continue
        kinds[BLOCK_KINDS.get(head[8:10], "other (raw, zlib-framed or possibly encrypted)")] += 1
    print("sdfdata files by first block (after 'BERG' + u32 version):")
    for kind, n in kinds.most_common():
        print(f"  {n:5d}  {kind}")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    directory = sys.argv[1]
    probe_toc(os.path.join(directory, "sdf.sdftoc"))
    probe_data(directory)


if __name__ == "__main__":
    main()
