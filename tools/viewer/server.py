#!/usr/bin/env python3
"""Local server for the Cast model/animation viewer.

Serves tools/viewer/web and the exported assets under _external/viewer-out (read-only),
on 127.0.0.1 only. /api/list returns every .cast file with its kind (model or animation).
"""

import argparse
import http.server
import json
import os
import struct
import sys
import urllib.parse
from pathlib import Path

HERE = Path(__file__).resolve().parent
WEB = HERE / "web"
REPO = HERE.parent.parent
DEFAULT_ASSETS = REPO / "_external" / "viewer-out"

ID_MODEL = 0x6C646F6D
ID_ANIM = 0x6D696E61


def cast_kind(path):
    """Read the node headers under the root to tell models from animations."""
    try:
        with open(path, "rb") as f:
            head = f.read(16)
            if len(head) < 16 or head[:4] != b"cast":
                return None
            f.seek(16)
            root = f.read(24)
            _, root_size, _, props, children = struct.unpack("<IIQII", root)
            if props:
                return "unknown"
            off = 16 + 24
            end = 16 + root_size
            for _ in range(children):
                if off >= end:
                    break
                f.seek(off)
                hdr = f.read(24)
                if len(hdr) < 24:
                    break
                ident, size, _, _, _ = struct.unpack("<IIQII", hdr)
                if ident == ID_MODEL:
                    return "model"
                if ident == ID_ANIM:
                    return "animation"
                off += size
    except OSError:
        return None
    return "unknown"


class Handler(http.server.SimpleHTTPRequestHandler):
    assets_root = DEFAULT_ASSETS
    kind_cache = {}

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(WEB), **kwargs)

    def log_message(self, fmt, *args):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        if url.path == "/api/list":
            return self.send_list()
        if url.path.startswith("/assets/"):
            return self.send_asset(urllib.parse.unquote(url.path[len("/assets/"):]))
        return super().do_GET()

    def send_list(self):
        root = self.assets_root
        items = []
        if root.is_dir():
            for dirpath, _, files in os.walk(root):
                for name in files:
                    if not name.lower().endswith(".cast"):
                        continue
                    full = Path(dirpath) / name
                    st = full.stat()
                    key = (str(full), st.st_mtime_ns, st.st_size)
                    kind = self.kind_cache.get(key)
                    if kind is None:
                        kind = cast_kind(full) or "unknown"
                        self.kind_cache[key] = kind
                    items.append({
                        "path": full.relative_to(root).as_posix(),
                        "name": full.stem,
                        "kind": kind,
                        "size": st.st_size,
                    })
        items.sort(key=lambda i: i["path"])
        body = json.dumps({"root": str(root), "items": items}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def send_asset(self, rel):
        root = self.assets_root.resolve()
        target = (root / rel).resolve()
        if root not in target.parents or not target.is_file():
            self.send_error(404)
            return
        ctype = {
            ".png": "image/png",
            ".dds": "application/octet-stream",
            ".tga": "application/octet-stream",
        }.get(target.suffix.lower(), "application/octet-stream")
        size = target.stat().st_size
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(size))
        self.end_headers()
        with open(target, "rb") as f:
            while chunk := f.read(1 << 20):
                self.wfile.write(chunk)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--assets", type=Path, default=DEFAULT_ASSETS)
    args = ap.parse_args()
    Handler.assets_root = args.assets.resolve()
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"viewer: http://127.0.0.1:{args.port}/  assets: {Handler.assets_root}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
