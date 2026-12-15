#!/usr/bin/env python3
"""AvatarMP MCP server (stdio): drive and observe the running game and the AvatarMP server.

Run: python3 tools/mcp/avatarmp_mcp/server.py   (see README.md)
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import config  # noqa: E402
import game  # noqa: E402
import logs  # noqa: E402
import ops  # noqa: E402
import server_ctl  # noqa: E402
from protocol import Server, ToolError  # noqa: E402

VERSION = "0.1.0"

INSTRUCTIONS = """Tools for AvatarMP (Avatar: Frontiers of Pandora multiplayer). Start with game_status / server_status.
The user launches the game; this server never launches it, never writes game memory, never restarts the server.
Console and sampling tools need the game in world. deploy_game_module refuses while the game boots or loads."""


def _str(d, k, default=None):
    v = d.get(k, default)
    return None if v is None else str(v)


def t_game_status(a):
    return game.status()


def t_game_console(a):
    cmds = a.get("commands")
    if isinstance(cmds, str):
        cmds = [cmds]
    if not isinstance(cmds, list):
        raise ToolError("commands: a list of console lines")
    return game.console_run(cmds, timeout=a.get("timeout", 30))


def t_trace_query(a):
    r = logs.query(config.TRACE, _str(a, "pattern"), _str(a, "since"), max(1, min(int(a.get("max_lines", 50)), 2000)),
                   a.get("since_offset"), boot_marker=game.BOOT_MARKER)
    r["path"] = str(config.TRACE)
    return r


def t_crash_latest(a):
    return game.latest_crash(max_chars=int(a.get("max_chars", 16000))) or {"report": None, "note": "no crashes folder"}


def t_sample(a):
    return game.sample(expression=_str(a, "expression"), kind=a.get("kind", "f"), count=a.get("count", 1),
                       command=_str(a, "command"), frames=a.get("frames", 60), interval_ms=a.get("interval_ms", 1),
                       server_thread=bool(a.get("server_thread", False)), timeout=a.get("timeout"))


def t_screenshot(a):
    return game.screenshot(_str(a, "region"), a.get("scale"))


def t_server_command(a):
    return server_ctl.command(a.get("line", ""), a.get("wait_ms", 1500))


def t_server_log(a):
    return server_ctl.log_query(_str(a, "pattern"), _str(a, "since"), a.get("max_lines", 100), a.get("since_offset"))


def t_server_status(a):
    return server_ctl.status()


def t_server_test(a):
    lines = a.get("lines")
    if isinstance(lines, str):
        lines = [lines]
    return server_ctl.test_command(lines or [])


def t_deploy(a):
    return ops.deploy(reload_wait_s=a.get("reload_wait_s", 40))


def t_build(a):
    return ops.build(a.get("target", ""), a.get("config", "Release"), bool(a.get("wait", True)), a.get("timeout_s", 900))


def t_build_status(a):
    return ops.build_status(a.get("job_id"), a.get("wait_s", 0))


SINCE = {"type": "string", "description": "boot (newest session), HH:MM[:SS] (time of day), or 30s / 5m / 2h ago"}
OFFSET = {"type": "integer", "description": "only lines at or after this byte offset (pass a previous end_offset to read incrementally)"}

TOOLS = {
    "game_status": ("Is the game running, booting or in world; build stamps (deployed vs repo build, loaded module); "
                    "newest trace session (world load, module reloads, last exception); last trace lines; newest crash.",
                    {"type": "object", "properties": {}}, t_game_status),
    "game_console": ("Run lines on the game's live console (code/client/src/core/live_console.cpp; 'help' lists them). "
                     "Prefix 's ' for the game's server thread. Returns each command's output. Refuses memory writes "
                     "(w, wq, wi, wf, ws, blockw, alloc, call, callf, watch...). Requires the game running.",
                     {"type": "object", "required": ["commands"], "properties": {
                         "commands": {"type": "array", "items": {"type": "string"}, "maxItems": 200},
                         "timeout": {"type": "number", "default": 30, "maximum": 600}}}, t_game_console),
    "trace_query": ("Search the game's trace.log (regex, case-insensitive) backward from its end; returns the newest "
                    "matching lines in file order and end_offset for incremental reads.",
                    {"type": "object", "properties": {"pattern": {"type": "string"}, "since": SINCE,
                                                      "max_lines": {"type": "integer", "default": 50, "maximum": 2000},
                                                      "since_offset": OFFSET}}, t_trace_query),
    "crash_latest": ("The newest crash report (AvatarMP/crashes/*.txt) with its text, dump path, older report names, newest freeze log.",
                     {"type": "object", "properties": {"max_chars": {"type": "integer", "default": 16000}}}, t_crash_latest),
    "sample_per_frame": ("Sample a value about once per frame with the console's loop: either expression+kind "
                         "(rf/ri/rq/rb/p of a console expression such as [local+0x7A8]+0x10) or a read-only command "
                         "(e.g. 's pos'; all numbers of its output). Returns per-sample values with ms timestamps "
                         "and per-column min/max/mean/max_step. Needs the game in world.",
                         {"type": "object", "properties": {
                             "expression": {"type": "string", "description": "console expression without spaces"},
                             "kind": {"type": "string", "enum": ["f", "i", "q", "b", "p"], "default": "f"},
                             "count": {"type": "integer", "default": 1, "maximum": 64, "description": "values per sample"},
                             "command": {"type": "string", "description": "instead of expression: a console command whose numbers are sampled"},
                             "frames": {"type": "integer", "default": 60, "maximum": 2000},
                             "interval_ms": {"type": "integer", "default": 1, "description": "console wait between samples; 1 = next frame"},
                             "server_thread": {"type": "boolean", "default": False},
                             "timeout": {"type": "number"}}}, t_sample),
    "screenshot": ("Capture the game window (or region) with grim into the scratch folder; returns the PNG path (read it to see it).",
                   {"type": "object", "properties": {
                       "region": {"type": "string", "description": "\"x,y wxh\" desktop coordinates; default: the game window"},
                       "scale": {"type": "number", "description": "grim output scale, e.g. 0.5"}}}, t_screenshot),
    "server_command": ("Write one line to the AvatarMP server's stdin FIFO (e.g. 'restart roleplay' reloads a resource) and "
                       "return the server log lines that followed. Refuses lines that stop/restart the server.",
                       {"type": "object", "required": ["line"], "properties": {
                           "line": {"type": "string"}, "wait_ms": {"type": "integer", "default": 1500, "maximum": 30000}}}, t_server_command),
    "server_log": ("Search the server's log (its stdout file) backward; same filters as trace_query.",
                   {"type": "object", "properties": {"pattern": {"type": "string"}, "since": SINCE,
                                                     "max_lines": {"type": "integer", "default": 100, "maximum": 2000},
                                                     "since_offset": OFFSET}}, t_server_log),
    "server_status": ("Server process (pid, cwd, stdin/stdout), FIFO, log tail, players from GET /avatarmp on loopback.",
                      {"type": "object", "properties": {}}, t_server_status),
    "server_test": ("POST lines to the server's loopback test endpoint /avatarmp/test (rec play <file> <nick> [loop here], "
                    "rec stop, bot ..., tp x y z).",
                    {"type": "object", "required": ["lines"], "properties": {"lines": {"type": "array", "items": {"type": "string"}}}}, t_server_test),
    "deploy_game_module": ("Run scripts/deploy_game.sh (copies the build to the game; a running game hot-reloads AvatarMPGame.dll). "
                           "Refused while the game boots or loads; in world it first runs 'capsule human off', 's rfollow off', "
                           "'retarget off'. Waits for the reload in the trace.",
                           {"type": "object", "properties": {"reload_wait_s": {"type": "number", "default": 40}}}, t_deploy),
    "build": ("Build a target: AvatarMPGame / AvatarMPClient / AvatarMPProxy / AvatarMPLauncher (MSVC container) or linux-server. "
              "wait=true blocks up to timeout_s; returns success, first errors, log tail, and a job id for build_status.",
              {"type": "object", "required": ["target"], "properties": {
                  "target": {"type": "string"}, "config": {"type": "string", "enum": ["Debug", "Release", "RelWithDebInfo"], "default": "Release"},
                  "wait": {"type": "boolean", "default": True}, "timeout_s": {"type": "number", "default": 900, "maximum": 3600}}}, t_build),
    "build_status": ("A build job's state and result (no job_id: all jobs of this session); wait_s waits for it to end.",
                     {"type": "object", "properties": {"job_id": {"type": "string"}, "wait_s": {"type": "number", "default": 0}}}, t_build_status),
}


class Docs:
    """docs/design/*.md and docs/re/native/*.md as read-only resources."""

    ROOTS = ("docs/design", "docs/re/native")

    def _files(self):
        for root in self.ROOTS:
            d = config.REPO / root
            if d.is_dir():
                yield from sorted(d.glob("*.md"))

    def list(self):
        return [{"uri": "avatarmp://" + str(p.relative_to(config.REPO)), "name": str(p.relative_to(config.REPO)),
                 "mimeType": "text/markdown"} for p in self._files()]

    def read(self, uri):
        for p in self._files():
            if uri == "avatarmp://" + str(p.relative_to(config.REPO)):
                return "text/markdown", p.read_text("utf-8", "replace")
        return None


def main():
    Server("avatarmp", VERSION, TOOLS, Docs(), INSTRUCTIONS).serve()


if __name__ == "__main__":
    main()
