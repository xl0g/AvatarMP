"""Paths and settings, all overridable from the environment (the "env" block of .mcp.json)."""

import os
from pathlib import Path

HERE = Path(__file__).resolve().parent


def _env(name, default):
    value = os.environ.get(name)
    return value if value else default


REPO = Path(_env("AVATARMP_REPO", str(HERE.parents[2])))
PREFIX = Path(_env("AVATARMP_PREFIX", str(Path.home() / "Games/Heroic/Prefixes/default/Title")))
GAME_DIR = Path(_env("AVATARMP_GAME_DIR", str(PREFIX / "drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP")))
PROJECT_DIR = GAME_DIR / "AvatarMP"
TRACE = PROJECT_DIR / "trace.log"
CONSOLE_LOG = PROJECT_DIR / "console.log"
CONSOLE_IN = PROJECT_DIR / "console" / "in"
CRASHES = PROJECT_DIR / "crashes"

# Server: stdin FIFO and stdout log. Empty: read from the running AvatarMPServer's fd 0 and 1.
SERVER_FIFO = _env("AVATARMP_SERVER_FIFO", "")
SERVER_LOG = _env("AVATARMP_SERVER_LOG", "")
SERVER_HTTP = _env("AVATARMP_SERVER_HTTP", "http://127.0.0.1:27015")

# Screenshots: "x,y wxh" (grim -g) for the game window, else found with hyprctl by class/title.
GAME_WINDOW = _env("AVATARMP_GAME_WINDOW", "")
GAME_WINDOW_MATCH = _env("AVATARMP_GAME_WINDOW_MATCH", r"afop|frontiers of pandora|steam_app")
SCRATCH = Path(_env("AVATARMP_MCP_SCRATCH", str(Path(os.environ.get("XDG_RUNTIME_DIR", "/tmp")) / "avatarmp-mcp")))

MAX_OUTPUT_CHARS = int(_env("AVATARMP_MCP_MAX_OUTPUT", "20000"))
