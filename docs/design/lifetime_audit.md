# Lifetime and thread audit (2026-11-25)

Read from the code only (no game run). Scope: `game/player_clone.cpp`, `game/server_world.cpp`,
`game/mounts.cpp`, `game/appearance.cpp`, `game/guest_requests.cpp`,
`features/world/world_service.cpp`, plus what they hand pointers to. Threads as the code's comments
name them: **server** = `WorldOwner::Tick` (`OnServerTick`, `PlayerService::Update`,
`ProcessNativePlayers`, `WorldService::Update`); **main** = the frame (`AnimUpdate` hook,
`Application`, `WorldService::Sync`).

What a "guard" buys: `__try` catches a read of unmapped memory, not a read of memory freed and
reused, and not a game function that runs on garbage and corrupts state before it faults. A kept
pointer is safe only if it is checked against something the game keeps up to date.

## Fixed on this branch

- `server_world.cpp` `NpcAgent`, `ReadNpcPose`, `DriveNpcTo`: the spawn record `WorldService` keeps
  in `_spawned` across ticks is now checked with `RecordAlive` (spawn record vtable `0x145A91C38`,
  spawn.md 3c, and an agent handle) before its agent is used. Before, a record freed by the game
  still gave an "agent" that `SetAgentHealth` (Kill / SetHealth) and `DriveNpcTo` (teleport, move
  orders) were called on.
- `player_clone.cpp` `CheckWorn` (server thread): the replica came from `gReplicaOfPlayer` with no
  age check, and `ReadReplicatedOverrides` / `ReplicatedOverrideKeys` call the game's `GetBlock`
  on it. Now only a replica drawn within the last second, as every other caller of
  `ReplicaOfPlayer` already does. Our own agent (`gLocalForRespawn`) is described only while
  `gLocalInWorld`.

## Findings, most likely to crash first

| # | Where | What is kept | When it dangles | Suggested fix |
|---|---|---|---|---|
| 1 | `server_world.cpp:1191` `PlayingWorld()`, used at `:1335` (`ApplyWorldRules`: `SetAmbient` `:1355`, quests), `:1426` (`ApplyEntityStateChanges`), `:1751`/`:1794` (props) | `gLastSpawnManagerWorld`, the world the last spawn manager was built for | From the world's teardown until the next `SpawnMgr` ctor (region change, back to menu, a reload kept through `Keep`). `SetAmbient` calls `0x140AD4660`/`0x140AD67C0` every 5 s on `*(*(world+0x178)+0xA0)` with no vtable check (`SetWorldTime` has one) | Each tick, take the live world from `worldOwner` → rogue server → world (as the 10 s report in `OnServerTick` does) and use `PlayingWorld()` only when they match; or at least require `CurrentSpawnManager()`. Not changed here: whether the two always match in normal play is not measured (the report line prints "consistent"/"MISMATCH": check a trace) |
| 2 | `features/world/world_service.h:74` `_spawned`, `world_service.cpp:146` | Spawn records of server NPCs, kept across ticks and across worlds (the comment wants them to survive a game-module reload) | The game despawns the NPC itself, or a new world replaces the spawn manager. `RecordAlive` (fixed above) catches a freed record only while its memory still holds the vtable; a record reused for another spawn passes it | Drop `_spawned` when `CurrentSpawnManager()` changes, as `UpdatePuppets` (`server_world.cpp:1120`) does for puppets (needs a small accessor, e.g. a world generation counter in `server_world.h`). A record found dead should be marked failed so it is made again; today the NPC stays absent until its revision changes |
| 3 | `mounts.cpp:573` `gPendingMount`, used `:581-585` | Our summoned mount's agent, up to 10 s | The mount is removed (world change, despawn, killed) before it gets its GUID. `Link(localAgent, gPendingMount, 1)` is a game call on it | Keep only the type, and read the mount again each tick from our mounting component's slot, as `SpawnFor` (`mounts.cpp:349`) does (`mc+0x238+type*0x50` → handle → record → entity → agent); clear it when our agent changes |
| 4 | `features/player/player_mount.cpp:248-252` (server thread) | `ReplicaOfPlayer` result without its age | Replica not drawn for long (streamed out, replaced). `DescribeReplication` → `BlockOf` calls `GetBlock` on it, from the server thread on a main-thread object | Use it only when `replicaAge < 1000`, as `player_service.cpp:634` does (outside this audit's files, so left) |
| 5 | `mounts.cpp:649` `gMountReplica` (player → mount replica), `:1213` written each frame, cleared only in `ReleaseMountOf` (player leaves) | Client mount replica | The mount replica is destroyed (dismount and despawn, streamed out) while its player stays. Readers: `RemotePoseUpdate` `:754-779` (fallback only: `LinkClient` writes the stale mount's GUID into the rider's MC and calls `SetMountType`; `FlagRiding` copies its matrix), `MeasureNativeRiders` `:844`, `ObserveRiderReplica` `:984`, `MountReplicaOf` | Store the time it was last drawn with it (as `gReplicaSeenAt` does for riders) and ignore it after ~1 s |
| 6 | `server_world.cpp:268` `gSpawnedRecord` (test spawn, F9/F10) | A spawn record, until F10 | World change: `ProcessTestRequests` (`:426`) reads it for 6 s and `CallDespawn` uses its copied group on the new manager. Reads are guarded; low | Clear it when `CurrentSpawnManager()` changes |
| 7 | `server_world.cpp:1163` `UpdatePuppets` → `DrivePuppet` | Puppet records | The game despawns the puppet's NPC (not a manager change): `AgentOf` without `RecordAlive`, then teleport/move-order calls. Only in the human-play mode | `RecordAlive(puppet->record)` before `AgentOf` (needs a forward declaration: `RecordAlive` is defined at `:1844`) |
| 8 | `mounts.cpp:960` `NativeRider::replica`, read every frame by `MeasureNativeRiders` `:844` | Rider replica | Replica destroyed while the rider still rides on its owner's side. `ReadReplica` / `ReadPosition` are guarded reads; garbage measures only | Clear `state.replica` when `ReplicaOfPlayer` age > 1 s |

### Identity by address (no crash, wrong behaviour after a reuse)

Several maps and statics take an agent's address as its identity. A new agent at the same address
(the allocator reuses freed blocks) inherits the old one's state:

- `player_clone.cpp:1658` `givenTo`/`seen` and `:1706` `spawnedFor`/`spawnAgent`: the starting
  loadout and the server's spawn point are given "once per agent". A new world whose agent lands at
  the old address gets neither. Reset them when `gLocalInWorld` goes false.
- `player_clone.cpp:1752` `gMyLookWorn` and `appearance.cpp:1448` `gDressed[agent]` (`sameBody`):
  our own look is not given again to a new agent when it equals the last one, and our own agent's
  `gDressed` entry is never erased. Same reset.
- `player_clone.cpp:1036` `gReplicaFirstSeen`: the 2 s settle before weapons/animation (a crash
  70 ms after a new replica got them, 2026-11-18) is skipped for a replica at a reused address. It
  is erased on `ForgetCharacter`, but not when the game destroys a replica on its own (streamed out
  and back). Key it by player and reset it when `gReplicaSeenAt` shows a gap of more than ~1 s.
- `mounts.cpp:786` `gRiderPlayer` / `gLinkedType`: replica → player, erased only when the player
  leaves.
- `server_world.cpp:2399` `gHiddenAgent`: our hidden Na'vi (human play). If the agent goes while
  hidden, any agent later at that address is hidden by `SetVisible`/`HiddenCheck`.
- `guest_requests.cpp:167` `gMade` keeps item pointers; only compared (`IsItemWorn`) and discarded by
  item id, so harmless.

### Threads

No game call was found on the wrong thread in these files: the server-thread functions
(`ProcessNativePlayers`, `SummonPending`, `ChangeLook`, `Request*`, `WorldService::Update`,
`SpawnProp` through the console's `s ` prefix) only touch server objects, and the main thread
(`ShowReplica`, `ShowRemoteMount`, `RemotePoseUpdate`) only client replicas. Exceptions, both
cross-thread reads of client replicas from the server thread: `CheckWorn` (narrowed above) and
`player_mount.cpp:252` (finding 4). `GetBlock` is assumed read-only.

`gDressed` (`appearance.cpp:414`) and `gActivityLoops` have no mutex; every caller found is on the
server thread, so this holds as long as `ApplyLook` / `SetNpcActivity` are not called from the main
thread (the console's default is the main thread: `SetNpcActivity` must be run with `s `).

## Code whose effect is silently dead

Like `7dd8f2d`'s check on `Game::GetRemotePlayers()` (empty every frame with native characters):

- `core/application.cpp:746` `Game::GetPuppetStats(player->GetNetworkID(), ...)`: the "sync gap"
  shown for each remote player. The stats are published only by `DrivePuppet`, for the poses of
  `SetRemotePlayers`, which `application.cpp` sets to `{}` every frame (or to our own pose, id
  `0xFFFFFFFF`, in human play). Every remote player shows "no character"; `gStats` is also never
  cleared, so the human's entry stays after human play ends.
- `server_world.cpp:2410` `SetReplicaHidden` / `gHiddenReplicas`: never called (parking was dropped
  in remote_players_v2), so `IsHiddenByUs` checks 16 empty slots on every `SetVisible` and hidden
  check. Remove.
- `server_world.cpp:426` `ProcessTestRequests`: once a test NPC is out, it runs every tick until F10
  (the early return needs both no request and no record). Harmless, but not "untouched".
- `game/entity_states.cpp`: with `kShare` false, `SetBitHook` only traces and
  `ApplyEntityStateChanges` (every tick) always finds `gIn` empty. Intended for now; the server side
  is now off by default too (`share_entity_states`).
- `mounts.cpp` `RemoteMounted` / `gShown` and `RemotePoseUpdate`'s linking: fallback only
  (`gFallbackPuppetMounts`, default off), so `ProcessNativePlayers`' `!RemoteMounted(...)` is always
  true in the native path. Intended, but the check reads as if it mattered there.
