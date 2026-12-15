"""Builds (scripts/build_windows_container.sh, build_linux_server.sh) as background jobs, and the game
module deploy (scripts/deploy_game.sh) with its safety rules."""

import fcntl
import os
import re
import subprocess
import threading
import time
import uuid

import config
import game
import logs
from protocol import ToolError

WINDOWS_TARGETS = {"AvatarMPGame", "AvatarMPClient", "AvatarMPProxy", "AvatarMPLauncher"}
CONFIGS = {"Debug", "Release", "RelWithDebInfo"}
ERROR_RX = re.compile(r"(\berror\b\s*[A-Z]*\d*\s*:|\berror:|FAILED:|fatal error|undefined reference|LNK\d{4}|ninja: build stopped|CMake Error)", re.I)

# Run before a hot reload: nothing of ours may stay hooked into a character across the reload.
TEARDOWN = ["capsule human off", "s rfollow off", "retarget off"]

_jobs = {}
_jobs_lock = threading.Lock()
_kind_busy = {}


def _lock_busy(path):
    """True when another process holds the build script's flock (entrypoint.sh: build.lock)."""
    if not path.exists():
        return False
    with open(path, "a") as f:
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return True
        fcntl.flock(f, fcntl.LOCK_UN)
    return False


def _summarize(job):
    lines = []
    try:
        with open(job["log"], "r", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        pass
    errors = []
    for l in lines:
        if ERROR_RX.search(l) and l not in errors:
            errors.append(l[:400])
            if len(errors) >= 20:
                break
    out = {k: job[k] for k in ("id", "target", "config", "kind", "state", "exit_code", "started", "log", "command")}
    out["seconds"] = round((job.get("ended") or time.time()) - job["t0"], 1)
    out["success"] = job["state"] == "done" and job["exit_code"] == 0
    out["first_errors"] = errors
    out["tail"] = [l[:400] for l in lines[-25:]]
    return out


def _run_job(job):
    try:
        with open(job["log"], "w") as log:
            proc = subprocess.Popen(job["argv"], cwd=str(config.REPO), stdout=log, stderr=subprocess.STDOUT,
                                    stdin=subprocess.DEVNULL, start_new_session=True)
            job["pid"] = proc.pid
            job["exit_code"] = proc.wait()
    except OSError as e:
        job["exit_code"] = -1
        with open(job["log"], "a") as log:
            log.write(f"could not start: {e}\n")
    job["ended"] = time.time()
    job["state"] = "done"
    with _jobs_lock:
        _kind_busy.pop(job["kind"], None)


def build(target, config_name="Release", wait=True, timeout_s=900):
    if target in WINDOWS_TARGETS:
        kind = "windows"
        if config_name not in CONFIGS:
            raise ToolError("config: Debug, Release or RelWithDebInfo")
        argv = ["bash", str(config.REPO / "scripts/build_windows_container.sh"), target, config_name]
        if _lock_busy(config.REPO / "_external/msvc-wine/build.lock"):
            raise ToolError("another MSVC/Wine build holds this checkout's build.lock")
    elif target == "linux-server":
        kind = "linux"
        if config_name not in CONFIGS:
            raise ToolError("config: Debug, Release or RelWithDebInfo")
        argv = ["bash", str(config.REPO / "scripts/build_linux_server.sh"), config_name]
    else:
        raise ToolError("target: one of " + ", ".join(sorted(WINDOWS_TARGETS)) + " or linux-server")
    with _jobs_lock:
        if kind in _kind_busy:
            raise ToolError(f"a {kind} build is already running", job=_kind_busy[kind])
        jid = uuid.uuid4().hex[:8]
        config.SCRATCH.mkdir(parents=True, exist_ok=True)
        job = {"id": jid, "target": target, "config": config_name, "kind": kind, "argv": argv,
               "command": " ".join(argv[1:]), "state": "running", "exit_code": None, "t0": time.time(),
               "started": time.strftime("%H:%M:%S"), "log": str(config.SCRATCH / f"build-{jid}.log")}
        _jobs[jid] = job
        _kind_busy[kind] = jid
    threading.Thread(target=_run_job, args=(job,), daemon=True).start()
    if wait:
        return build_status(jid, wait_s=timeout_s)
    return _summarize(job)


def build_status(job_id=None, wait_s=0):
    with _jobs_lock:
        if job_id is None:
            return {"jobs": [_summarize(j) for j in _jobs.values()]}
        job = _jobs.get(job_id)
    if not job:
        raise ToolError(f"no build job {job_id} (jobs live as long as this MCP server)")
    end = time.monotonic() + max(0.0, min(float(wait_s), 3600.0))
    while job["state"] == "running" and time.monotonic() < end:
        time.sleep(0.5)
    out = _summarize(job)
    if job["state"] == "running":
        out["note"] = "still running: call build_status with this id"
    return out


def deploy(teardown_timeout=20, reload_wait_s=40):
    """scripts/deploy_game.sh, refused while the game boots or loads; teardown commands first."""
    running = bool(game.game_processes())
    st = game.status()
    steps = []
    if running:
        if not st["in_world"]:
            raise ToolError("refused: the game is running but not in world (" + st["state"] + "); a reload during boot or "
                            "loading hangs it. Retry once it is in world.", state=st["state"])
        # A load started after the last "phase 13" line (fast travel) is caught by status(); also refuse
        # when the world finished loading only seconds ago.
        since = st["session"].get("in_world_since")
        if since:
            age = logs.age_seconds("[" + since + "]")
            if age is not None and age < 10:
                raise ToolError("refused: the world finished loading less than 10 s ago; retry shortly")
        teardown = game.console_run(TEARDOWN, timeout=teardown_timeout, checked=False)
        steps.append({"teardown": teardown["results"], "done": teardown["done"]})
        if not teardown["done"]:
            raise ToolError("refused: the teardown commands did not complete; nothing deployed", teardown=teardown)
    trace_from = logs.size(config.TRACE)
    env = dict(os.environ, AVATARMP_GAME_DIR=str(config.GAME_DIR), AVATARMP_PREFIX=str(config.PREFIX))
    run = subprocess.run(["bash", str(config.REPO / "scripts/deploy_game.sh")], cwd=str(config.REPO), env=env,
                         capture_output=True, text=True, timeout=600, stdin=subprocess.DEVNULL)
    out = {"game_running": running, "steps": steps, "exit_code": run.returncode,
           "output": (run.stdout + run.stderr)[-6000:].splitlines()}
    if run.returncode != 0:
        raise ToolError("deploy_game.sh failed", **out)
    if running and "reload requested" in run.stdout:
        end = time.monotonic() + reload_wait_s
        reload_lines = []
        while time.monotonic() < end:
            lines, _ = logs.read_forward(config.TRACE, trace_from, 8 << 20)
            reload_lines = [l[:300] for l in lines if "game module" in l]
            if any("reloaded in" in l or "NOT LOADED" in l or "not unloaded" in l for l in reload_lines):
                break
            time.sleep(0.5)
        out["reload_trace"] = reload_lines[-20:]
        out["reloaded"] = any("reloaded in" in l for l in reload_lines)
        out["note"] = "a hot reload loses the replica-to-player mapping of existing characters: respawn the bot"
    return out
