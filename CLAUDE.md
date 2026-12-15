# CLAUDE.md

AvatarMP: an RP multiplayer (FiveM-like) for Avatar: Frontiers of Pandora on the MafiaHub Framework.
Every client runs the game's own in-process server (the solo game is a host); our remote players are
native characters on that server (`c0`, server agent) whose client replicas (`r0`) are what the
player sees. The Linux server (`code/server`) relays between the games.

## Rules of work (from the project owner)

- Commit as the owner only: `git -c user.name=xl0g -c user.email=53918010+xl0g@users.noreply.github.com commit`.
  No Co-Authored-By, no mention of Claude. Commit freely, **never push unless told "push"**.
- Replies in French; code, commits, UI text in English.
- **Never claim a fix without measuring it on the observer side** (the replica the user sees), in
  numbers, before handing it over. Never ask the user to test a guess.
- **No blind guessing.** When something does not replicate, read the engine's code path first
  (Ghidra, below) and probe it live; write the finding in `docs/re/native/` with [code]/[live] tags.
- **Never regress.** Every fixed bug gets a check (`core/checks.h`) and a test-session phase whose
  check is must-pass (`MUST_PASS` in `scripts/test_session.sh`, docs/design/regression_testing.md),
  in the same commit series as the fix.
- Test on the running game: live console and hot reload, not a relaunch per build. Ask before
  restarting the server. Never run a second game instance (the license refuses it).
- Never bypass the DRM, never hook or contact Ubisoft services.
- Cap memory of any RE run: `systemd-run --user --scope -q -p MemoryMax=4G -p MemorySwapMax=0`.

## Build, deploy, run

```bash
scripts/build_windows_container.sh AvatarMPGame Release    # hot-reloadable module (docker must run)
scripts/build_windows_container.sh AvatarMPClient Release  # core + module (core needs a game restart)
scripts/build_linux_server.sh && scripts/run_server.sh     # server (builds/linux/bin)
scripts/deploy_game.sh                                     # copies to the game; reloads the module if running
```

- Two client DLLs: `AvatarMPClient.dll` (core: features/, core/, checks; restart needed) and
  `AvatarMPGame.dll` (game/: hooks and engine code; `deploy_game.sh` hot-reloads it). A hot reload
  loses the replica-to-player mapping of existing characters: respawn the bot after one.
- Game files and logs: `<prefix>/.../games/AFOP/AvatarMP/` (`trace.log`, `checks.log`, `console.log`).

## Live tools

- `tools/live/console.sh 'chars' 's block c0 9' 'block r0 9'` (docs/re/native/live_console.md). `s ` runs
  on the game's server thread. `chars` names `c0`/`r0`/`p0`; `block <agent> <id>`, `blocks`, `r/rq/ri/rf`,
  `w/wi/wq/wf`, `let`, `call`. Re-read an object's address before writing to it (they are recreated
  on reconnects).
- Test endpoint: `curl -X POST --data 'rec play <file> <nick> loop here' http://127.0.0.1:27015/avatarmp/test`
  (`rec stop`, `bot ...`, `tp x y z`). Recordings: `builds/linux/bin/recordings/`, test ones in
  `tests/recordings/`.
- **Judge riding (anything on terrain) only with a replay where it was made**: `tp x y z` beside it,
  then `rec play <file> <nick>`. `here` moves the replay onto other ground: the mount tilts nose down
  and looks like a sync bug.
- `scripts/test_session.sh [phase...]`: one game session through every phase, observer-side
  checks per phase, regressions against `tests/baseline/` and the must-pass checks.

## Game SDK and addresses (non-negotiable)

- **No loose offsets in game code.** A game object's layout lives in a typed class in
  `code/client/src/sdk/` (`C_Agent`, `C_MountComponent`, `C_SpawnRecord`...): private members with
  offset comments (`// 0x94 - 0xA0`), unknown bytes as `m_opaqueNNNN[]` pads, `static_assert` of every
  member's offset and of the known size. Call sites use the accessors, never `ptr + 0x...`. A new
  field goes into its class first; no doxygen, no vtable-index comments (CLAUDE.md of MafiaMP's SDK style).
- **Every game address is in `sdk/addresses.inl`** (CODE with its first bytes, DATA, VTABLE, PATTERN
  with its expected RVA), resolved and checked once at load (`SDK::Addresses()`). No RVA constant,
  `GetModuleHandleW(nullptr) + 0x...` or `FindPattern` in feature code. A failed entry is 0: test it
  and turn the feature off; call through `SDK::Call<Sig>` (a no-op on 0) or `SDK::VirtualAt`.
- A failure shows at startup: `sdk: <module>: Name (0x14...): why` in the trace, the `sdk.addresses`
  check, and a red notice in the world. On a game update: `python3 tools/re/port.py --registry
  [--write]`, then `python3 tools/re/registry_signatures.py <dump> --write` (fills empty
  signatures, reports mismatches) and raise `kGameVersion`.
- Still to move (call sites not migrated yet, their addresses already checked in the registry):
  `game/guest_movement.cpp`, `features/player/player_native.cpp`; raw RVAs remain in weapons,
  appearance, player_clone, asset_override, session_start, guest_requests, hud, live_console...

## Reverse engineering

- Ghidra project `_external/ghidra/avatar`, program `/afop_dump.exe` (runtime dump, image base
  0x140000000), fully analyzed 2026-11-27. Re-run: `tools/re/ghidra/analyze.sh` (Java 21, 10 GB cap).
- Headless, read-only, Ghidra closed: `tools/re/ghidra/decompile.sh <out> [x:]<addr>...` (C of the
  functions, `x:` adds references) and `tools/re/ghidra/find_operands.sh <out> "+ 0xcc]" ...`.
- `0x14F...` thunks jump into virtualized code: unreadable; go around them (callers, live probes).
- Live probes go in the game module (`game/relay_probe.cpp` is one: bounded trace output).

## Replication facts that cost days (docs/re/native/replication.md)

- Per entity, a replication record = the agent's container `*(agent+0x7A8)`: GUID `+0x2F8/+0x300`
  (ours "MPRATAVA" + index), blocks by id `+0x80`, last-send tree `+0x130` (keyed by block id, not an
  array), forward list `+0x150` (0x50-byte entries), `+0x2C9` has-forwards.
- A block descriptor (`*(game+0x99A12B0)` for on-foot): `+0xC0` min send interval (ms), `+0xC8`
  throttle mode, `+0xCC` relay mode, `+0xD4` block id.
- **`desc+0xCC == 1` (on-foot, block 9): the server relays the block only as a forwarded copy of a
  message its owner sent** (receive `0x142A74850` copies it to `+0x150`). Writing the block on the
  server agent moves the agent but never the replicas. `ForwardOnFoot` (`game/guest_movement.cpp`)
  pushes a copy into `+0x150` right before the record's collect `0x142A91FD0`, because the list is
  emptied earlier in the same tick. `desc+0xCC == 0` blocks (riding 11, ...) relay from the dirty state.
- Our characters' records are collected only in full-state mode (`0x142A91FD0`, every ~100 ms),
  never per peer (`0x142A0B510`).
- Received blocks are applied by the type's receiver (on-foot `0x141082D00`) with a header carrying
  the clock at `+0x20/+0x28`; descriptor/receiver per kind in `KindInfo` (`game/guest_movement.cpp`).
