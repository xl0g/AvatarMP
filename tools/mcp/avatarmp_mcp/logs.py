"""Bounded reads of large append-only logs (trace.log is hundreds of MB): backward scans in chunks,
time-of-day filters, regex queries."""

import os
import re
import time

CHUNK = 1 << 20
_STAMP = re.compile(r"^\[(\d\d):(\d\d):(\d\d)(?:\.(\d{3}))?\]")


def line_seconds(line):
    """Time of day of a "[HH:MM:SS(.mmm)]" line in seconds, or None."""
    m = _STAMP.match(line)
    if not m:
        return None
    h, mi, s, ms = m.groups()
    return int(h) * 3600 + int(mi) * 60 + int(s) + (int(ms) / 1000 if ms else 0.0)


def now_seconds():
    t = time.localtime()
    return t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec + (time.time() % 1)


def age_seconds(line, now=None):
    """How long ago a stamped line was written, assuming it is less than a day old."""
    sec = line_seconds(line)
    if sec is None:
        return None
    now = now_seconds() if now is None else now
    return (now - sec) % 86400


def parse_since(since):
    """since: None | "boot" | "HH:MM:SS" | "<n>s|m|h" (ago). Returns ("boot",) / ("tod", sec) / ("ago", sec)."""
    if since in (None, ""):
        return None
    since = str(since).strip()
    if since == "boot":
        return ("boot",)
    m = re.fullmatch(r"(\d+(?:\.\d+)?)\s*([smh]?)", since)
    if m:
        value = float(m.group(1)) * {"": 1, "s": 1, "m": 60, "h": 3600}[m.group(2)]
        return ("ago", value)
    m = re.fullmatch(r"(\d\d):(\d\d)(?::(\d\d))?", since)
    if m:
        return ("tod", int(m.group(1)) * 3600 + int(m.group(2)) * 60 + int(m.group(3) or 0))
    raise ValueError(f"since: expected boot, HH:MM[:SS] or <n>s/m/h, got {since!r}")


def size(path):
    try:
        return os.path.getsize(path)
    except OSError:
        return 0


def read_backward(path, max_bytes):
    """Yields (offset, line) from the end of the file backward, at most max_bytes read."""
    try:
        f = open(path, "rb")
    except OSError:
        return
    with f:
        end = f.seek(0, os.SEEK_END)
        pos = end
        rest = b""
        floor = max(0, end - max_bytes)
        while pos > floor:
            step = min(CHUNK, pos - floor)
            pos -= step
            f.seek(pos)
            data = f.read(step) + rest
            parts = data.split(b"\n")
            rest = parts[0]
            offset = pos + len(parts[0]) + 1
            lines = []
            for part in parts[1:]:
                lines.append((offset, part))
                offset += len(part) + 1
            for off, part in reversed(lines):
                if part:
                    yield off, part.decode("utf-8", "replace").rstrip("\r")
        if pos == 0 and rest:
            yield 0, rest.decode("utf-8", "replace").rstrip("\r")


def read_forward(path, start, max_bytes):
    """(lines, end_offset): whole lines from start, at most max_bytes."""
    try:
        with open(path, "rb") as f:
            f.seek(start)
            data = f.read(max_bytes)
    except OSError:
        return [], start
    cut = data.rfind(b"\n")
    if cut < 0:
        return [], start
    data = data[: cut + 1]
    lines = [l.decode("utf-8", "replace").rstrip("\r") for l in data.split(b"\n")[:-1]]
    return lines, start + len(data)


def tail(path, n, max_bytes=1 << 20):
    out = []
    for _, line in read_backward(path, max_bytes):
        out.append(line)
        if len(out) >= n:
            break
    return list(reversed(out))


def query(path, pattern=None, since=None, max_lines=50, since_offset=None, max_scan=256 << 20,
          ignore_case=True, boot_marker=None, max_line_chars=400):
    """The last max_lines lines matching pattern (in file order), newer than since or since_offset."""
    rx = re.compile(pattern, re.I if ignore_case else 0) if pattern else None
    limit = parse_since(since)
    end = size(path)
    matches = []
    scanned_to = end
    stopped = "start of file"
    now = now_seconds()
    if since_offset is not None:
        since_offset = max(0, int(since_offset))
        max_scan = max(0, end - since_offset)
    for off, line in read_backward(path, max_scan):
        scanned_to = off
        if since_offset is not None and off < since_offset:
            stopped = "since_offset"
            break
        if limit:
            if limit[0] == "boot":
                if boot_marker and boot_marker in line:
                    if not rx or rx.search(line):
                        matches.append((off, line))
                    stopped = "boot"
                    break
            else:
                age = age_seconds(line, now)
                if age is not None:
                    cutoff = limit[1] if limit[0] == "ago" else (now - limit[1]) % 86400
                    if age > cutoff:
                        stopped = "since"
                        break
        if not rx or rx.search(line):
            matches.append((off, line))
            if len(matches) >= max_lines:
                stopped = "max_lines"
                break
    else:
        if scanned_to > 0 and since_offset is None:
            stopped = "max_scan"
    matches.reverse()
    return {
        "lines": [l if len(l) <= max_line_chars else l[:max_line_chars] + "..." for _, l in matches],
        "first_offset": matches[0][0] if matches else None,
        "end_offset": end,
        "scanned_bytes": end - scanned_to,
        "stopped_by": stopped,
    }
