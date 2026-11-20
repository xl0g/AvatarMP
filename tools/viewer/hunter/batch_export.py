#!/usr/bin/env python3
"""Resumable batch export of AFOP characters, creatures, gear and all animations with Hunter.

Needs Hunter running with the game loaded (hunterctl.sh start + load), Load Images/Materials/Sounds
off, export directory = _external/viewer-out. Batches are search-box substrings computed from the
asset name list; a batch is skipped when every expected .cast already exists. Progress goes to
_external/viewer-out/export.log.

Usage: batch_export.py [--plan] [--only REGEX] [--max-batch N]
"""
import argparse
import os
import re
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent.parent
OUT = REPO / "_external" / "viewer-out"
LIST = REPO / "_external" / "hunter" / "assetlist_models_anims.txt"
CTL = HERE / "hunterctl.sh"
LOG = OUT / "export.log"

MODEL_PREFIXES = [
    "blue/baked/characterart/",
    "blue/baked/dlc_shared/gear/",
    "blue/baked/dlc_shared/character/",
    "blue/baked/dlc_shared_year2/art/character/",
]
ANIM_RE = re.compile(r"^[^/]+/baked/snowdrop/animation/|^blue/baked/animation/")

ROW0, ROWH, LASTROW, VISIBLE = 140, 28, 934, 30


def log(msg):
    line = time.strftime("%Y-%m-%d %H:%M:%S ") + msg
    print(line, flush=True)
    with open(LOG, "a") as f:
        f.write(line + "\n")


def wi(*args):
    subprocess.run([str(CTL), "wi", *map(str, args)], check=False, capture_output=True)


def target_path(name, is_anim):
    return OUT / ("animations" if is_anim else "models") / (name + ".cast")


def split(names, prefix, limit):
    """Split names sharing `prefix` into substrings prefix+chars with at most `limit` matches each."""
    groups = defaultdict(list)
    for n in names:
        rest = n[len(prefix):]
        groups[rest[:1]].append(n)
    out = []
    for ch, members in sorted(groups.items()):
        p = prefix + ch
        if len(members) > limit and ch:
            out.extend(split(members, p, limit))
        else:
            out.append((p, members))
    return out


def plan(names, limit):
    anims = [n for n in names if ANIM_RE.search(n)]
    models = [n for n in names if any(n.startswith(p) for p in MODEL_PREFIXES)]
    batches = []
    by_dir = defaultdict(list)
    for n in anims:
        by_dir[n.rsplit("/", 1)[0] + "/"].append(n)
    for d, members in sorted(by_dir.items()):
        batches += [(t, m, True) for t, m in split(members, d, limit)]
    model_batches = []
    for p in MODEL_PREFIXES:
        members = [n for n in models if n.startswith(p)]
        model_batches += [(t, m, False) for t, m in split(members, p, limit)]
    batches = model_batches + batches  # models first: small and most useful
    # A term must not match other names (search is a plain substring); fold in what it matches.
    lower = [(n, n.lower()) for n in names]
    final = []
    for term, members, is_anim in batches:
        tl = term.lower()
        hits = [n for n, l in lower if tl in l]
        final.append((term, members, is_anim, len(hits)))
    return final, len(anims), len(models)


def missing(members, is_anim):
    return [n for n in members if not target_path(n, is_anim).exists()]


def count_existing(members, is_anim):
    return sum(1 for n in members if target_path(n, is_anim).exists())


def run_batch(term, members, is_anim, hits):
    wi("sclick", 392, 72); time.sleep(0.4)   # Clear
    wi("sclick", 182, 72); time.sleep(0.3)
    wi("utype", term)
    wi("skey", "0x0D")
    time.sleep(2.5 + hits / 4000)
    wi("sclick", 400, ROW0); time.sleep(0.4)
    if hits > 1:
        if hits <= VISIBLE:
            wi("sshiftclick", 400, ROW0 + (hits - 1) * ROWH)
        else:
            wi("sdrag", 1877, 127, 1877, 1000); time.sleep(1.2)
            wi("sshiftclick", 400, LASTROW)
        time.sleep(0.6)
    wi("sclick", 167, 975)
    # Wait until files stop appearing.
    start = time.time()
    last, last_change = count_existing(members, is_anim), time.time()
    while True:
        time.sleep(3)
        now = count_existing(members, is_anim)
        if now != last:
            last, last_change = now, time.time()
        if now >= len(members):
            break
        if time.time() - last_change > max(20, 0.02 * len(members)):
            break
    return last, time.time() - start


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--plan", action="store_true")
    ap.add_argument("--only", default=None)
    ap.add_argument("--max-batch", type=int, default=1500)
    ap.add_argument("--retries", type=int, default=1)
    ap.add_argument("--min-free-gb", type=float, default=40)
    ap.add_argument("--max-gb", type=float, default=55)
    args = ap.parse_args()
    names = [l.rstrip("\n") for l in open(LIST, encoding="utf-8") if l.strip()]
    batches, na, nm = plan(names, args.max_batch)
    if args.only:
        batches = [b for b in batches if re.search(args.only, b[0])]
    total = sum(len(b[1]) for b in batches)
    if args.plan:
        print(f"animations {na}, models {nm}, batches {len(batches)}, files {total}")
        for t, m, a, h in batches:
            print(f"{h:6d} {len(m):6d} {'A' if a else 'M'} {t}")
        return 0
    OUT.mkdir(parents=True, exist_ok=True)
    log(f"start: {len(batches)} batches, {total} files")
    t0 = time.time()
    done_before = sum(count_existing(m, a) for _, m, a, _ in batches)
    for i, (term, members, is_anim, hits) in enumerate(batches, 1):
        st = os.statvfs(OUT)
        free_gb = st.f_bavail * st.f_frsize / 2**30
        used_gb = int(subprocess.run(["du", "-sb", str(OUT)], capture_output=True, text=True).stdout.split()[0]) / 2**30
        if free_gb < args.min_free_gb or used_gb > args.max_gb:
            log(f"stopping: free {free_gb:.0f} GiB, viewer-out {used_gb:.1f} GiB (limits {args.min_free_gb}/{args.max_gb})")
            break
        for attempt in range(args.retries + 1):
            miss = missing(members, is_anim)
            if not miss:
                break
            got, secs = run_batch(term, members, is_anim, hits)
            log(f"batch {i}/{len(batches)} '{term}': {got}/{len(members)} present ({secs:.0f}s, attempt {attempt + 1})")
        done = sum(count_existing(m, a) for _, m, a, _ in batches)
        el = time.time() - t0
        rate = (done - done_before) / el if el > 0 else 0
        eta = (total - done) / rate if rate > 0 else 0
        size = subprocess.run(["du", "-sb", str(OUT)], capture_output=True, text=True).stdout.split()[0]
        log(f"progress {done}/{total} files, {int(size) / 2**30:.2f} GiB, ETA {eta / 60:.0f} min")
    left = [n for _, m, a, _ in batches for n in missing(m, a)]
    log(f"finished: {total - len(left)}/{total} exported, {len(left)} missing")
    if left:
        (OUT / "export_missing.txt").write_text("\n".join(left) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
