"""The AvatarMP server (scripts/run_server.sh): its stdin FIFO, its log, its loopback HTTP API."""

import errno
import json
import os
import re
import stat
import time
import urllib.error
import urllib.request

import config
import logs
from game import _procs, _proc_start_epoch
from protocol import ToolError

# Lines that would stop the server: the user is asked first (CLAUDE.md: ask before restarting it).
STOP_WORDS = re.compile(r"^\s*(stop|quit|exit|shutdown|kill|restart\s*$)", re.I)


def server_processes():
    procs = _procs(lambda pid, comm: comm == "AvatarMPServer")
    for p in procs:
        p["start_epoch"] = _proc_start_epoch(p.pop("start_ticks"))
        p["started"] = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(p["start_epoch"]))
        for key, fd in (("stdin", 0), ("stdout", 1)):
            try:
                p[key] = os.readlink(f"/proc/{p['pid']}/fd/{fd}")
            except OSError:
                p[key] = None
        try:
            p["cwd"] = os.readlink(f"/proc/{p['pid']}/cwd")
        except OSError:
            p["cwd"] = None
    return procs


def _paths():
    procs = server_processes()
    fifo = config.SERVER_FIFO or next((p["stdin"] for p in procs if p.get("stdin", "") and p["stdin"].startswith("/")), "")
    log = config.SERVER_LOG or next((p["stdout"] for p in procs if p.get("stdout", "") and p["stdout"].startswith("/")), "")
    return procs, fifo, log


def _http_get(path):
    url = config.SERVER_HTTP.rstrip("/") + path
    if not re.match(r"^http://(127\.0\.0\.1|localhost|\[::1\])(:\d+)?/", url):
        raise ToolError("AVATARMP_SERVER_HTTP must be a loopback address")
    try:
        with urllib.request.urlopen(url, timeout=3) as r:
            return json.loads(r.read(65536).decode("utf-8", "replace"))
    except (urllib.error.URLError, OSError, json.JSONDecodeError) as e:
        return {"error": str(e)}


def status():
    procs, fifo, log = _paths()
    fifo_info = None
    if fifo:
        try:
            is_fifo = stat.S_ISFIFO(os.stat(fifo).st_mode)
        except OSError:
            is_fifo = None
        fifo_info = {"path": fifo, "is_fifo": is_fifo}
    started = None
    if log:
        hit = logs.query(log, r"successfully started", max_lines=1, max_scan=32 << 20)
        started = hit["lines"][-1] if hit["lines"] else None
    return {
        "server_running": bool(procs),
        "processes": [{k: v for k, v in p.items() if k != "start_epoch"} for p in procs],
        "fifo": fifo_info,
        "log": {"path": log or None, "size": logs.size(log) if log else None,
                "last_started_line": started, "last_lines": logs.tail(log, 15) if log else []},
        "http": _http_get("/avatarmp") if procs else None,
        "config": {"AVATARMP_SERVER_FIFO": config.SERVER_FIFO or "(from the process' stdin)",
                   "AVATARMP_SERVER_LOG": config.SERVER_LOG or "(from the process' stdout)"},
    }


def command(line, wait_ms=1500):
    line = str(line).strip()
    if not line or "\n" in line or "\r" in line:
        raise ToolError("line: one non-empty line")
    if len(line) > 4000:
        raise ToolError("line: at most 4000 characters")
    if STOP_WORDS.match(line):
        raise ToolError("refused: this would stop or restart the server; ask the user first")
    procs, fifo, log = _paths()
    if not procs:
        raise ToolError("the server is not running")
    if not fifo:
        raise ToolError("no stdin FIFO known: set AVATARMP_SERVER_FIFO (the server's stdin is not a named file)")
    try:
        if not stat.S_ISFIFO(os.stat(fifo).st_mode):
            raise ToolError(f"{fifo} is not a FIFO")
    except FileNotFoundError:
        raise ToolError(f"no {fifo}")
    start = logs.size(log) if log else 0
    try:
        fd = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
    except OSError as e:
        if e.errno == errno.ENXIO:
            raise ToolError("nobody reads the FIFO (server not attached to it)")
        raise
    try:
        os.write(fd, (line + "\n").encode())
    finally:
        os.close(fd)
    wait_ms = max(0, min(int(wait_ms), 30000))
    time.sleep(wait_ms / 1000)
    new, _ = logs.read_forward(log, start, 1 << 20) if log else ([], 0)
    out = new[-200:]
    return {"sent": line, "fifo": fifo, "log_lines_after": out, "lines_cut": max(0, len(new) - len(out))}


def log_query(pattern=None, since=None, max_lines=100, since_offset=None):
    _, _, log = _paths()
    if not log:
        raise ToolError("no server log known: set AVATARMP_SERVER_LOG (or start the server with stdout to a file)")
    result = logs.query(log, pattern, since, max(1, min(int(max_lines), 2000)), since_offset, max_scan=128 << 20)
    result["path"] = log
    return result


def test_command(lines):
    """POST /avatarmp/test on the loopback API (rec play, bot, tp...): queued for the next server update."""
    body = "\n".join(l.strip() for l in lines if str(l).strip())
    if not body:
        raise ToolError("no lines")
    url = config.SERVER_HTTP.rstrip("/") + "/avatarmp/test"
    if not re.match(r"^http://(127\.0\.0\.1|localhost|\[::1\])(:\d+)?/", url):
        raise ToolError("AVATARMP_SERVER_HTTP must be a loopback address")
    req = urllib.request.Request(url, data=body.encode(), method="POST")
    token = os.environ.get("AVATARMP_TEST_TOKEN")
    if token:
        req.add_header("X-AvatarMP-Test-Token", token)
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return {"status": r.status, "reply": r.read(2000).decode("utf-8", "replace"), "sent": body.split("\n")}
    except urllib.error.HTTPError as e:
        raise ToolError(f"HTTP {e.code}", sent=body.split("\n"))
    except (urllib.error.URLError, OSError) as e:
        raise ToolError(f"server API unreachable: {e}")
