"""The running game: process, trace, crash reports, live console (AvatarMP/console/in -> console.log),
per-frame sampling, screenshots."""

import json
import os
import re
import shutil
import struct
import subprocess
import threading
import time
from pathlib import Path

import config
import logs
from protocol import ToolError

BOOT_MARKER = "logger ready"
CONSOLE_LOCK = threading.Lock()

# Console commands that write game memory (or call into it, or change page protection): never sent.
# The game also refuses most of them outside developer builds (live_console.cpp, security audit M6).
WRITE_COMMANDS = {"w", "wq", "wi", "wf", "ws", "blockw", "alloc", "call", "callf", "watch", "walletset"}


# ---------------------------------------------------------------- process

def _procs(match):
    found = []
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open(f"/proc/{pid}/comm") as f:
                comm = f.read().strip()
            with open(f"/proc/{pid}/stat") as f:
                stat = f.read()
        except OSError:
            continue
        state = stat.rsplit(")", 1)[1].split()[0]
        if state == "Z":
            continue
        if match(pid, comm):
            start_ticks = int(stat.rsplit(")", 1)[1].split()[19])
            found.append({"pid": int(pid), "comm": comm, "start_ticks": start_ticks})
    return found


def _proc_start_epoch(start_ticks):
    with open("/proc/stat") as f:
        btime = next(int(l.split()[1]) for l in f if l.startswith("btime"))
    return btime + start_ticks / os.sysconf("SC_CLK_TCK")


def game_processes():
    def match(pid, comm):
        if comm.lower() == "afop.exe":
            return True
        try:
            with open(f"/proc/{pid}/cmdline", "rb") as f:
                argv0 = f.read().split(b"\0")[0].decode("utf-8", "replace")
        except OSError:
            return False
        return re.split(r"[\\/]", argv0)[-1].lower() == "afop.exe"
    procs = _procs(match)
    for p in procs:
        p["started"] = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(_proc_start_epoch(p["start_ticks"])))
        p["start_epoch"] = _proc_start_epoch(p.pop("start_ticks"))
    return procs


# ---------------------------------------------------------------- build stamps

def pe_stamp(path):
    """The PE header's link time (hex, as the trace's "linked at") of a DLL, or None."""
    try:
        with open(path, "rb") as f:
            head = f.read(4096)
        pe = struct.unpack_from("<I", head, 0x3C)[0]
        if head[pe:pe + 4] != b"PE\0\0":
            return None
        return "%08x" % struct.unpack_from("<I", head, pe + 8)[0]
    except (OSError, struct.error):
        return None


def dll_info(path):
    path = Path(path)
    if not path.exists():
        return None
    st = path.stat()
    return {"linked": pe_stamp(path), "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)), "size": st.st_size}


def build_stamps():
    built = config.REPO / "builds/build-prod-64/bin"
    out = {}
    for name in ("AvatarMPClient.dll", "AvatarMPGame.dll"):
        deployed = dll_info(config.PROJECT_DIR / name)
        local = dll_info(built / name)
        out[name] = {"deployed": deployed, "built_in_repo": local,
                     "deployed_is_repo_build": bool(deployed and local and deployed["linked"] == local["linked"])}
    return out


# ---------------------------------------------------------------- session from the trace

def session_info(max_scan=256 << 20):
    """The newest session in trace.log: boot line, world load state, module reloads, last exception."""
    info = {"boot_line": None, "boot_offset": None, "last_world_load": None, "in_world_since": None,
            "module_linked": None, "last_module_reload": None, "last_exception": None, "last_line": None,
            "menu_reached": False}
    rx_load = re.compile(r"world load: phase (\d+), progress ([\d.]+)")
    for off, line in logs.read_backward(config.TRACE, max_scan):
        if info["last_line"] is None:
            info["last_line"] = line[:300]
        if info["last_world_load"] is None:
            m = rx_load.search(line)
            if m:
                info["last_world_load"] = {"line": line[:200], "phase": int(m.group(1)), "progress": float(m.group(2))}
        if info["last_module_reload"] is None and "game module: reloaded" in line:
            info["last_module_reload"] = line[:200]
        if info["module_linked"] is None:
            m = re.search(r"game module attached \(linked at ([0-9a-f]+)\)", line)
            if m:
                info["module_linked"] = m.group(1)
        if info["last_exception"] is None and re.search(r"\] exception [0-9a-f]{8} at", line):
            info["last_exception"] = line[:300]
        if "boot: reached the menu" in line:
            info["menu_reached"] = True
        if BOOT_MARKER in line:
            info["boot_line"] = line[:200]
            info["boot_offset"] = off
            break
    load = info["last_world_load"]
    info["world_loaded"] = bool(load and load["phase"] >= 13 and load["progress"] >= 0.999)
    if info["world_loaded"]:
        info["in_world_since"] = load["line"][1:13]
    return info


def status():
    procs = game_processes()
    running = bool(procs)
    trace_mtime = os.path.getmtime(config.TRACE) if config.TRACE.exists() else None
    sess = session_info()
    state = "not running"
    if running:
        start = min(p["start_epoch"] for p in procs)
        if trace_mtime is None or trace_mtime < start or sess["boot_offset"] is None:
            state = "booting (no trace from this process yet)"
        elif sess["world_loaded"]:
            state = "in world"
        elif sess["last_world_load"]:
            state = "loading or in menus (world load phase %d)" % sess["last_world_load"]["phase"]
        else:
            state = "booting"
    crash = latest_crash(max_chars=600)
    return {
        "game_running": running,
        "processes": [{k: v for k, v in p.items() if k != "start_epoch"} for p in procs],
        "state": state,
        "in_world": running and state == "in world",
        "session": sess if running else {"note": "game not running: the newest trace session below is a past one", **sess},
        "build": build_stamps(),
        "trace": {"path": str(config.TRACE), "size": logs.size(config.TRACE),
                  "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(trace_mtime)) if trace_mtime else None,
                  "last_lines": [l[:300] for l in logs.tail(config.TRACE, 12)]},
        "last_crash": crash,
    }


def require_in_world():
    st = status()
    if not st["game_running"]:
        raise ToolError("the game is not running (the user launches it; this server never does)", state=st["state"])
    if not st["in_world"]:
        raise ToolError("the game is not in world yet: " + st["state"], state=st["state"],
                        last_world_load=st["session"].get("last_world_load"))
    return st


# ---------------------------------------------------------------- crashes

def latest_crash(max_chars=16000):
    if not config.CRASHES.is_dir():
        return None
    reports = sorted(config.CRASHES.glob("*.txt"), key=lambda p: p.stat().st_mtime, reverse=True)
    freezes = sorted(config.PROJECT_DIR.glob("freeze_*.log"), key=lambda p: p.stat().st_mtime, reverse=True)
    if not reports:
        return {"report": None}
    newest = reports[0]
    text = newest.read_text("utf-8", "replace")
    dmp = newest.with_suffix(".dmp")
    return {
        "report": str(newest),
        "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(newest.stat().st_mtime)),
        "dump": str(dmp) if dmp.exists() else None,
        "text": text if len(text) <= max_chars else text[:max_chars] + "\n...(truncated)",
        "older": [p.name for p in reports[1:6]],
        "newest_freeze_log": str(freezes[0]) if freezes else None,
    }


# ---------------------------------------------------------------- live console

def split_commands(commands):
    lines = []
    for c in commands:
        for line in str(c).replace("\r", "").split("\n"):
            line = line.strip()
            if line:
                lines.append(line)
    return lines


def _words(line):
    if line.startswith("s ") or line.startswith("c "):
        line = line[2:].lstrip()
    return line.split()


def check_command(line, depth=0):
    """Refuses commands that write game memory, also inside loop and run."""
    words = _words(line)
    if not words:
        return
    cmd = words[0]
    if cmd in WRITE_COMMANDS:
        raise ToolError(f"refused: '{cmd}' writes game memory (this server never writes game memory)", command=line)
    if cmd.startswith("#"):
        raise ToolError("refused: '#' lines are the console's own markers", command=line)
    if cmd == "assets" and len(words) > 1 and words[1] == "save":
        raise ToolError("refused: 'assets save' writes files from game memory", command=line)
    if cmd == "clear":
        return
    if cmd == "loop" and len(words) > 3:
        body = line.split(None, 4 if line.startswith(("s ", "c ")) else 3)[-1]
        if depth > 4:
            raise ToolError("refused: nested loops", command=line)
        check_command(body, depth + 1)
    if cmd == "run":
        name = words[1] if len(words) > 1 else ""
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
            raise ToolError("refused: run needs a plain script name", command=line)
        script = config.PROJECT_DIR / "console" / f"{name}.txt"
        if not script.exists():
            raise ToolError(f"no {script}", command=line)
        if depth > 4:
            raise ToolError("refused: nested run", command=line)
        for inner in split_commands([script.read_text("utf-8", "replace")]):
            check_command(inner, depth + 1)


def _strip_stamp(line):
    return re.sub(r"^\[\d\d:\d\d:\d\d\.\d{3}\] ", "", line)


def group_output(lines):
    """console.log lines -> [{command, time, output[]}], split at the "> command" echoes."""
    groups = []
    for raw in lines:
        if "#done " in raw:
            continue
        text = _strip_stamp(raw)
        if text.startswith("> "):
            groups.append({"command": text[2:], "time": raw[1:13], "output": []})
        elif groups:
            groups[-1]["output"].append(text[2:] if text.startswith("  ") else text)
        else:
            groups.append({"command": None, "time": raw[1:13], "output": [text]})
    return groups


def console_run(commands, timeout=30.0, checked=True):
    """Sends lines to the live console, waits for its "#done <id>" marker, returns what they printed."""
    lines = split_commands(commands)
    if not lines:
        raise ToolError("no commands")
    if len(lines) > 200:
        raise ToolError("at most 200 lines per call")
    if checked:
        for line in lines:
            check_command(line)
    if not game_processes():
        raise ToolError("the game is not running: commands would wait and run at its next start, so none were sent")
    if not config.PROJECT_DIR.is_dir():
        raise ToolError(f"no {config.PROJECT_DIR}")
    timeout = max(1.0, min(float(timeout), 600.0))
    with CONSOLE_LOCK:
        config.CONSOLE_IN.mkdir(parents=True, exist_ok=True)
        start = logs.size(config.CONSOLE_LOG)
        cid = f"{time.time_ns()}-{os.getpid()}-mcp"
        tmp = config.CONSOLE_IN / f"{cid}.tmp"
        cmd_file = config.CONSOLE_IN / f"{cid}.cmd"
        tmp.write_text("\n".join(lines + [f"#done {cid}"]) + "\n")
        os.replace(tmp, cmd_file)
        marker = f"#done {cid}"
        collected = []
        pos = start
        end_at = time.monotonic() + timeout
        done = False
        while time.monotonic() < end_at:
            new, pos = logs.read_forward(config.CONSOLE_LOG, pos, 16 << 20)
            for line in new:
                if line.endswith(marker):
                    done = True
                    break
                collected.append(line)
            if done:
                break
            time.sleep(0.1)
        picked = not cmd_file.exists()
        if not picked:
            try:
                cmd_file.unlink()  # never leave commands queued for a later game start
            except FileNotFoundError:
                picked = True
    groups = group_output(collected)
    text_size = sum(len(l) for l in collected)
    truncated = False
    if text_size > config.MAX_OUTPUT_CHARS:
        truncated = True
        budget = config.MAX_OUTPUT_CHARS
        for g in groups:
            keep = []
            for l in g["output"]:
                if budget <= 0:
                    break
                keep.append(l)
                budget -= len(l)
            if len(keep) < len(g["output"]):
                g["output"] = keep + [f"...({len(g['output']) - len(keep)} more lines cut)"]
    result = {"done": done, "sent": lines, "results": groups, "truncated": truncated}
    if not done:
        result["note"] = ("not picked up (the game polls console/in every 100 ms in developer builds only): the file was removed"
                          if not picked else f"timed out after {timeout:.0f} s; the queue may still be running (send 'clear' to empty it)")
    return result


# ---------------------------------------------------------------- per-frame sampling

_NUM = re.compile(r"[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?|[-+]?(?:inf|nan)", re.I)


def _values(kind, output):
    vals = []
    for line in output:
        if kind == "p":
            m = re.search(r"= 0x[0-9a-f]+ \((-?\d+)\)", line)
            if m:
                vals.append(int(m.group(1)))
        elif kind in ("f", "i", "b"):
            m = re.match(r"\+[0-9a-f]+\s+(.*)", line)
            if m:
                if kind == "b":
                    vals += [int(x, 16) for x in re.findall(r"[0-9a-f]{2}", m.group(1))]
                else:
                    vals += [float(x) for x in _NUM.findall(m.group(1))]
        elif kind == "q":
            m = re.match(r"\+[0-9a-f]+\s+([0-9a-f]{16})", line)
            if m:
                vals.append(int(m.group(1), 16))
        else:
            if line.startswith("error:"):
                continue
            vals += [float(x) for x in _NUM.findall(line)]
    return vals


def sample(expression=None, kind="f", count=1, command=None, frames=60, interval_ms=1, server_thread=False, timeout=None):
    require_in_world()
    frames = max(1, min(int(frames), 2000))
    interval_ms = max(1, min(int(interval_ms), 10000))
    if command:
        body = command.strip()
        if "\n" in body:
            raise ToolError("command: one line")
        kind = "any"
    else:
        if not expression or re.search(r"\s", expression):
            raise ToolError("expression: a console expression without spaces (e.g. [local+0x7A8]+0x10)")
        count = max(1, min(int(count), 64))
        verb = {"f": "rf", "i": "ri", "q": "rq", "b": "rb", "p": "p"}.get(kind)
        if not verb:
            raise ToolError("kind: f (floats), i (int32), q (qwords), b (bytes) or p (the expression's value)")
        body = f"p {expression}" if kind == "p" else f"{verb} {expression} {count}"
    if server_thread and not body.startswith("s "):
        body = "s " + body
    check_command(body)
    line = f"loop {frames} {interval_ms} {body}"
    timeout = float(timeout) if timeout else frames * (interval_ms + 50) / 1000 + 15
    run = console_run([line], timeout=timeout)
    want = body[2:] if body.startswith("s ") else body
    samples = []
    t0 = None
    for g in run["results"]:
        if g["command"] is None or g["command"].removeprefix("s ") != want.removeprefix("c "):
            continue
        t = logs.line_seconds("[" + g["time"] + "]")
        t0 = t if t0 is None else t0
        errors = [l for l in g["output"] if l.startswith("error:")]
        entry = {"t_ms": round(((t - t0) % 86400) * 1000), "values": _values(kind, g["output"])}
        if errors:
            entry["error"] = errors[0]
        samples.append(entry)
    columns = []
    if samples:
        width = max(len(s["values"]) for s in samples)
        for i in range(min(width, 64)):
            col = [s["values"][i] for s in samples if len(s["values"]) > i and isinstance(s["values"][i], (int, float))]
            col = [v for v in col if v == v]
            if col:
                columns.append({"index": i, "min": min(col), "max": max(col), "mean": sum(col) / len(col),
                                "first": col[0], "last": col[-1], "max_step": max((abs(b - a) for a, b in zip(col, col[1:])), default=0)})
    dts = [b["t_ms"] - a["t_ms"] for a, b in zip(samples, samples[1:])]
    return {"command": line, "done": run["done"], "samples_got": len(samples), "frames_asked": frames,
            "mean_dt_ms": (sum(dts) / len(dts)) if dts else None, "columns": columns, "samples": samples,
            "note": "one sample per console wait (interval_ms; 1 = about one frame): timestamps are the console's, in ms",
            **({"console_note": run["note"]} if "note" in run else {})}


# ---------------------------------------------------------------- screenshots

def _game_window():
    if config.GAME_WINDOW:
        return config.GAME_WINDOW, "AVATARMP_GAME_WINDOW"
    if not shutil.which("hyprctl"):
        return None, "no hyprctl"
    try:
        clients = json.loads(subprocess.run(["hyprctl", "clients", "-j"], capture_output=True, text=True, timeout=5).stdout)
    except (subprocess.SubprocessError, json.JSONDecodeError):
        return None, "hyprctl failed"
    rx = re.compile(config.GAME_WINDOW_MATCH, re.I)
    for c in clients:
        if rx.search(c.get("class", "")) or rx.search(c.get("title", "")):
            (x, y), (w, h) = c["at"], c["size"]
            return f"{x},{y} {w}x{h}", f"hyprctl: {c.get('class')} / {c.get('title', '')[:60]}"
    return None, "no window matching " + config.GAME_WINDOW_MATCH


def screenshot(region=None, scale=None):
    if not shutil.which("grim"):
        raise ToolError("grim is not installed")
    source = "argument"
    if region:
        if not re.fullmatch(r"-?\d+,-?\d+ \d+x\d+", region.strip()):
            raise ToolError("region: \"x,y wxh\" in desktop coordinates")
        region = region.strip()
    else:
        region, source = _game_window()
        if not region:
            raise ToolError("game window not found (" + source + "): pass region or set AVATARMP_GAME_WINDOW; the whole desktop is never captured by default")
    config.SCRATCH.mkdir(parents=True, exist_ok=True)
    path = config.SCRATCH / time.strftime("shot-%Y%m%d-%H%M%S.png")
    n = 1
    while path.exists():
        path = config.SCRATCH / time.strftime(f"shot-%Y%m%d-%H%M%S-{n}.png")
        n += 1
    cmd = ["grim", "-g", region]
    if scale:
        cmd += ["-s", str(float(scale))]
    cmd.append(str(path))
    run = subprocess.run(cmd, capture_output=True, text=True, timeout=20)
    if run.returncode != 0:
        raise ToolError("grim failed", stderr=run.stderr[-2000:])
    return {"path": str(path), "region": region, "region_source": source, "bytes": path.stat().st_size,
            "game_running": bool(game_processes())}
