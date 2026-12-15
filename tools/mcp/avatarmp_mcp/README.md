# AvatarMP MCP server

A local MCP server (stdio, Python 3 standard library only, no SDK) that lets an agent such as Claude
Code drive and observe the running game and the AvatarMP server with typed tools, instead of
`tools/live/console.sh` and grepping logs. It listens on nothing: the client starts it and talks over
stdin/stdout. Every tool has a timeout and caps its output.

## Enable in Claude Code

Copy `mcp.example.json` to the repository root as `.mcp.json` (project scope; nothing in the user's
global config changes), adjust `env`, then restart Claude Code and approve the `avatarmp` server
(`/mcp` shows it). Or: `claude mcp add avatarmp -s project -- python3 tools/mcp/avatarmp_mcp/server.py`.

## Tools

| Tool | What it does |
| --- | --- |
| `game_status` | running / booting / in world, build stamps (deployed vs repo build, loaded module link time), newest trace session, last trace lines, newest crash |
| `game_console` | lines for the live console (`help`, `form`, `ground`, `chars`, `s <server-thread cmd>`...), output per command |
| `trace_query` | regex over `trace.log`, `since` = `boot` / `HH:MM[:SS]` / `5m`, or `since_offset` for incremental reads |
| `crash_latest` | newest `crashes/*.txt` with its dump path, older reports, newest freeze log |
| `sample_per_frame` | the console's `loop` around `rf/ri/rq/rb/p <expr>` or a read-only command; numbers per sample, ms timestamps, per-column stats |
| `screenshot` | grim capture of the game window (hyprctl, or `AVATARMP_GAME_WINDOW`) into the scratch folder; returns the PNG path |
| `server_command` | one line on the server's stdin FIFO (`restart <resource>`), with the log lines that followed |
| `server_log` | regex over the server log, same filters as `trace_query` |
| `server_status` | process, FIFO, log tail, players (GET `/avatarmp` on loopback) |
| `server_test` | POST to the loopback test endpoint `/avatarmp/test` (`rec play`, `bot`, `tp`) |
| `deploy_game_module` | `scripts/deploy_game.sh` with the safety rules below; waits for the reload in the trace |
| `build`, `build_status` | `scripts/build_windows_container.sh <target>` or `build_linux_server.sh` as a background job: success, first errors, log tail |

Resources: `docs/design/*.md` and `docs/re/native/*.md` (`avatarmp://docs/...`).

## Safety

- Never writes game memory: console lines whose command is `w wq wi wf ws blockw alloc call callf
  watch walletset` or `assets save` are refused, also inside `loop` and `run` scripts.
- Never launches the game nor a second instance; console tools refuse when it is not running (a
  queued command file would run at its next start) and remove their file if it was not picked up.
- `deploy_game_module` refuses while the game boots, sits in menus or loads (the newest trace
  session must end on `world load: phase 13, progress 1.00`, at least 10 s ago); in world it first
  runs `capsule human off`, `s rfollow off`, `retarget off`.
- `server_command` refuses lines that stop or restart the server (ask the user).
- No network beyond 127.0.0.1; nothing contacts Ubisoft services.
- One build per kind at a time; a Windows build is refused while `_external/msvc-wine/build.lock` is held.

## Configuration (environment)

| Variable | Default |
| --- | --- |
| `AVATARMP_REPO` | the checkout holding this folder (builds and deploys use its `builds/` and `scripts/`) |
| `AVATARMP_PREFIX`, `AVATARMP_GAME_DIR` | as `scripts/deploy_game.sh` |
| `AVATARMP_SERVER_FIFO`, `AVATARMP_SERVER_LOG` | the running `AvatarMPServer`'s stdin and stdout files |
| `AVATARMP_SERVER_HTTP` | `http://127.0.0.1:27015` (loopback only); `AVATARMP_TEST_TOKEN` if the server sets one |
| `AVATARMP_GAME_WINDOW` | `x,y wxh`; else the hyprctl window matching `AVATARMP_GAME_WINDOW_MATCH` |
| `AVATARMP_MCP_SCRATCH` | `$XDG_RUNTIME_DIR/avatarmp-mcp` (screenshots, build logs) |
| `AVATARMP_MCP_MAX_OUTPUT` | `20000` characters of console output per call |

The server runs as `scripts/run_server.sh < fifo > log`; its FIFO and log are found from the process.
