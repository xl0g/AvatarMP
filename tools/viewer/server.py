#!/usr/bin/env python3
"""Local server for the Cast model/animation viewer.

Serves tools/viewer/web and the exported assets under _external/viewer-out (read-only),
on 127.0.0.1 only. /api/list returns every .cast file with its kind (model or animation).
"""

import argparse
import mmap
import threading
import time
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


# ---------------------------------------------------------------- bone-name index

NODE_BONE = 0x656E6F62
NODE_CURVE = 0x76727563
TYPE_SIZE = {0x62: 1, 0x68: 2, 0x69: 4, 0x6C: 8, 0x66: 4, 0x64: 8, 0x7632: 8, 0x7633: 12, 0x7634: 16}


def cast_names(path):
    """Returns (kind, names): skeleton bone names for models, curve node names for animations
    (with duplicates, which mark mount clips that carry two rigs)."""
    with open(path, "rb") as f:
        try:
            mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        except ValueError:
            return None, []
    try:
        if mm[:4] != b"cast":
            return None, []
        kind = None
        names = []
        want = None
        stack = [(16, 16 + struct.unpack_from("<I", mm, 20)[0])]
        unpack = struct.unpack_from
        off = 16
        end_all = len(mm)
        # Iterative walk: header, properties, then children follow contiguously.
        while off + 24 <= end_all:
            ident, size, _, pcount, ccount = unpack("<IIQII", mm, off)
            if size < 24:
                break
            if ident == ID_MODEL and kind is None:
                kind = "model"
            elif ident == ID_ANIM and kind is None:
                kind = "animation"
            want = b"n" if ident == NODE_BONE else (b"nn" if ident == NODE_CURVE else None)
            p = off + 24
            for _ in range(pcount):
                tid, nsize, count = unpack("<HHI", mm, p)
                p += 8
                pname = mm[p:p + nsize]
                p += nsize
                if tid == 0x73:
                    e = mm.find(b"\0", p)
                    if want is not None and pname == want:
                        names.append(mm[p:e].decode("utf-8", "replace"))
                    p = e + 1
                else:
                    p += TYPE_SIZE.get(tid, 0) * count
            # Leaf nodes (bones, curves) skip to their end; containers descend into children.
            off = off + size if ccount == 0 else p
        return kind, names
    finally:
        mm.close()


def category(path):
    p = path.lower()
    if "/animation/" in p:
        return "Animations"
    if "/wildlife/" in p or "/fauna/" in p or "/gear/mount/" in p:
        return "Creatures & mounts"
    if "/gear/" in p:
        return "Gear & outfits"
    if "/player/" in p:
        return "Player (Na'vi)"
    if "/npc/" in p or "/character/" in p:
        return "NPCs & characters"
    return "Other"


class Index:
    """Bone/curve-name index of every .cast file, cached in <assets>/index.json."""

    VERSION = 2

    def __init__(self, root):
        self.root = root
        self.file = root / "index.json"
        self.lock = threading.Lock()
        self.names = []          # interned bone names
        self.name_id = {}
        self.sets = []           # list of tuples of name ids (deduplicated)
        self.set_id = {}
        self.files = {}          # rel path -> dict(m, s, k, set, n, d)
        self.postings = None     # name id -> list of anim set ids (built lazily)
        self.busy = False
        self.last_scan = 0.0
        self.cache = {}
        self.load()

    def intern(self, name):
        i = self.name_id.get(name)
        if i is None:
            i = self.name_id[name] = len(self.names)
            self.names.append(name)
        return i

    def intern_set(self, ids):
        key = tuple(sorted(set(ids)))
        i = self.set_id.get(key)
        if i is None:
            i = self.set_id[key] = len(self.sets)
            self.sets.append(key)
        return i

    def load(self):
        try:
            data = json.loads(self.file.read_text())
            if data.get("version") != self.VERSION:
                return
            self.names = data["names"]
            self.name_id = {n: i for i, n in enumerate(self.names)}
            self.sets = [tuple(s) for s in data["sets"]]
            self.set_id = {s: i for i, s in enumerate(self.sets)}
            self.files = data["files"]
        except (OSError, ValueError, KeyError):
            pass

    def save(self):
        with self.lock:
            data = {"version": self.VERSION, "names": self.names, "sets": [list(s) for s in self.sets],
                    "files": self.files}
        tmp = self.file.with_suffix(".tmp")
        tmp.write_text(json.dumps(data, separators=(",", ":")))
        os.replace(tmp, self.file)

    def scan(self):
        """Incremental update; returns the number of files (re)indexed."""
        if self.busy:
            return 0
        self.busy = True
        self.last_scan = time.time()
        changed = 0
        try:
            seen = set()
            last_save = time.time()
            for dirpath, _, files in os.walk(self.root):
                for name in files:
                    if not name.lower().endswith(".cast"):
                        continue
                    full = Path(dirpath) / name
                    rel = full.relative_to(self.root).as_posix()
                    seen.add(rel)
                    try:
                        st = full.stat()
                    except OSError:
                        continue
                    old = self.files.get(rel)
                    if old and old["m"] == st.st_mtime_ns and old["s"] == st.st_size:
                        continue
                    try:
                        kind, names = cast_names(full)
                    except (OSError, struct.error, ValueError):
                        kind, names = None, []
                    ids = [self.intern(n) for n in names]
                    with self.lock:
                        self.files[rel] = {"m": st.st_mtime_ns, "s": st.st_size, "k": kind or "unknown",
                                           "set": self.intern_set(ids), "n": len(set(ids)),
                                           "d": len(ids) - len(set(ids))}
                        self.postings = None
                        self.cache.clear()
                    changed += 1
                    if time.time() - last_save > 30:
                        self.save()
                        last_save = time.time()
            with self.lock:
                for rel in [r for r in self.files if r not in seen]:
                    del self.files[rel]
                    changed += 1
                if changed:
                    self.postings = None
                    self.cache.clear()
            if changed:
                self.save()
        finally:
            self.busy = False
        return changed

    def listing(self):
        with self.lock:
            out = []
            for rel, f in self.files.items():
                if f["k"] not in ("model", "animation"):
                    continue
                out.append({"path": rel, "name": rel.rsplit("/", 1)[-1][:-5], "kind": f["k"],
                            "size": f["s"], "bones": f["n"], "dup": f["d"], "cat": category(rel)})
        out.sort(key=lambda i: i["path"])
        return out

    def compatible(self, model_paths, min_ratio):
        key = (tuple(sorted(model_paths)), min_ratio)
        with self.lock:
            if key in self.cache:
                return self.cache[key]
            bones = set()
            for p in model_paths:
                f = self.files.get(p)
                if f:
                    bones.update(self.sets[f["set"]])
            if self.postings is None:
                post = {}
                anim_sets = {f["set"] for f in self.files.values() if f["k"] == "animation"}
                for sid in anim_sets:
                    for nid in self.sets[sid]:
                        post.setdefault(nid, []).append(sid)
                self.postings = post
            counts = {}
            for nid in bones:
                for sid in self.postings.get(nid, ()):
                    counts[sid] = counts.get(sid, 0) + 1
            nb = len(bones)
            set_score = {}
            for sid, c in counts.items():
                na = len(self.sets[sid])
                anim_ratio = c / na if na else 0
                # Mount clips carry the mount rig plus a rider rig, so only part of their nodes can
                # match; they still drive (nearly) the whole model skeleton.
                model_ratio = c / nb if nb else 0
                score = max(anim_ratio if c >= 8 else 0, model_ratio if c >= 20 else 0)
                if score >= min_ratio:
                    set_score[sid] = (round(score, 3), round(anim_ratio, 3), round(model_ratio, 3), c)
            result = []
            for rel, f in self.files.items():
                if f["k"] == "animation" and f["set"] in set_score:
                    sc, ar, mr, c = set_score[f["set"]]
                    result.append({"path": rel, "score": sc, "anim": ar, "model": mr, "matched": c})
            result.sort(key=lambda r: (-r["score"], r["path"]))
            self.cache[key] = result
            return result


class Handler(http.server.SimpleHTTPRequestHandler):
    assets_root = DEFAULT_ASSETS
    index = None

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(WEB), **kwargs)

    def log_message(self, fmt, *args):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(url.query)
        if url.path == "/api/list":
            return self.send_list(query)
        if url.path == "/api/compatible":
            return self.send_compatible(query)
        if url.path.startswith("/assets/"):
            return self.send_asset(urllib.parse.unquote(url.path[len("/assets/"):]))
        return super().do_GET()

    def send_json(self, obj):
        body = json.dumps(obj, separators=(",", ":")).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def send_list(self, query):
        if "rescan" in query or time.time() - self.index.last_scan > 30:
            start_scan(self.index)
        self.send_json({"root": str(self.assets_root), "indexing": self.index.busy,
                        "items": self.index.listing()})

    def send_compatible(self, query):
        models = query.get("model", [])
        min_ratio = float(query.get("min", ["0.6"])[0])
        self.send_json({"indexing": self.index.busy, "items": self.index.compatible(models, min_ratio)})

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


def start_scan(index):
    if index.busy:
        return

    def run():
        try:
            os.nice(10)
        except OSError:
            pass
        n = index.scan()
        if n:
            print(f"index: {n} files updated, {len(index.files)} total", flush=True)

    threading.Thread(target=run, daemon=True).start()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--assets", type=Path, default=DEFAULT_ASSETS)
    args = ap.parse_args()
    Handler.assets_root = args.assets.resolve()
    Handler.index = Index(Handler.assets_root)
    start_scan(Handler.index)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"viewer: http://127.0.0.1:{args.port}/  assets: {Handler.assets_root}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
