# Character sync: one judge, ordered repairs

Status: built 2026-11-25 on branch `sync-supervisor`, not yet run in game.

## Why

Remote characters went out of sync in ways nothing reported: past 20 m `DriveOnFoot` hands no
movement block and the per-tick placement takes over silently; a teleport controller left busy
pins the agent to its target (docs/re/teleport_controller.md); the earlier fix for it lived in a
code path that never ran with native characters. Each failure surfaced later, elsewhere, as "the
other player stands idle and slides".

## What

`Features::Player::CharacterSync` (features/player/character_sync.h), called by
`PlayerService::PlanLooksAndDeaths` on the game's server thread, once per character per tick.

- **Observation**: the character's position (`ReadEntityPosition`), its player's native pose
  (`PoseOfPlayer`), its teleport controller (`Game::ReadTeleport`: state, wait, flags, target and
  the world's area lists state 2 waits on). Dead-here and riding characters are not judged (other
  code places them), nor a character in its first 3 s.
- **Verdict**: `Synced` (within 20 m and controller idle), `Far`, `Busy` (controller in 2..6),
  `Repairing`, `Stuck`. Every tick one `sync.character` check line goes to checks.log (pass while
  in sync or in a transient state younger than 750 ms), so `scripts/test_session.sh` and its
  baseline catch any regression of it.
- **Repairs, in order, each once per episode, each given 1.5 s**:
  1. Controller busy for 2 s: state 2 → `Game::ForceFinishTeleport` (what the game's instant branch
     runs); states 5/6 → `SettleTeleport` (a game client's answers).
  2. Far for 750 ms with the controller idle → `Game::RequestTeleport` to the player's pose: the
     game's own teleport, instant (`tp+0xD5`), so the game places the agent and its movement
     context consistently, instead of our per-tick placement that a busy controller overrides.
  3. Still busy or far after that → the character is replaced (despawn job, a new one follows),
     at most once per player per 15 s; past the budget the character is `Stuck` and fails its check.
- Every transition is traced (`sync: … a -> b (why; teleport state …)`) and every repair leaves a
  breadcrumb (`sync unblock`, `sync teleport`, `sync replace`) for crash reports.

## Game layer

`game/teleport.{h,cpp}` drives the controller from what docs/re/teleport_controller.md found:
`ReadTeleport`, `TeleportDebug`, `RequestTeleport` (vf+0x28 with a 0x50-byte request: delay 0,
kind 1, override, server timer), `ForceFinishTeleport` (vf+0x38, vf+0x40, state 6), and marks the
agent's replication link dirty as the controller's update does. Every call checks the controller's
vtable (`0x14597B820`) first and leaves any other alone.

## To check in game (two players)

1. Normal play: `sync.character` passes; no `sync:` transition lines but brief `teleport running`.
2. One player fast-travels or respawns far away: on the other game `far: native teleport to the
   pose`, then `-> synced` within about 2 s, and the replica walks again.
3. If `teleport held: unblocked by hand` shows with `area lists` non-zero, state 2 was the cause.
4. `sync replace` should be rare; `stuck` means the repairs do not work for that case: send the
   trace lines.
