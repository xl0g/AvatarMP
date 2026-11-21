# Remote players, v2: shaped by the Framework's architecture

Status: plan, 2026-11-20. Follows `_external/framework/docs/project_architecture.md` (feature folders,
the five roles, services owned by the Application, Replica3 lifecycle) and
`starting_a_new_project.md` (the player feature first). Replaces the shape of
`code/client/src/game/player_clone.cpp`, `guest_movement.cpp`, `guest_requests.cpp`, `mounts.cpp`
(about 5 000 lines of state in anonymous namespaces, lists kept forever, gates and special cases),
not the native mechanisms they found, which stay (docs/design/remote_players.md, docs/re/*).

## The model (lightweight dedicated server, as MafiaMP)

- The Framework server is the authority. It holds every player's entity (pose, look, weapon, mount,
  health) and streams it to the clients within the entity's stream range.
- Each client's game shows the players streamed to it, and only those. A remote player exists on a
  client exactly while its replica exists there.

## Lifecycle comes from replication, not from a list we keep

`client/src/features/player/player.{h,cpp}`: `class Player final : public Shared::...::PlayerEntity`,
the client half that owns the native character (fake game client + agent on the in-process server).

| Replica3 hook | What happens | How |
|---|---|---|
| `OnConstructed` (streamed in) | a character is wanted | `PlayerService::RequestSpawn(this)` |
| `OnDeserialized` | its state changed | the player keeps the latest state; the service diffs it next tick |
| `DeallocReplica` (streamed out, left) | the character goes | `PlayerService::RequestDespawn(id)`; native objects are never touched from here |

Nothing is ever parked, hidden, reused or teleported away. `kStreamRange` on the entity sets how far
players are shown; a player beyond it costs the client nothing.

## One service, one work queue, a budget per tick

`client/src/features/player/player_service.{h,cpp}`, a member of `Application` (no singleton).
`Install()` registers the client entity type and RPC slots; `Update()` runs on the game's server
thread (WorldOwner::Tick hook, which only notifies the service); `Reset()` on disconnect drops
everything through the same despawn path.

Every native operation is a job in one queue, run on the server thread under a per-tick budget:

| Job | Cost class | Native path |
|---|---|---|
| Spawn | heavy | neutral character (AddNewCharacter), dressed before AddToWorld (docs/re/neutral_character.md, remote_gear_v2.md) |
| Despawn | heavy | the game's guest-leave path: enter 13, drain, remove connection, dtor (docs/re/guest_disconnect.md) |
| Body (gender, face) | heavy | gender and facial requests (guest_requests_looks.md) |
| Items (gear, features, outfit) | medium | grant, then equip/override requests; full slot: replace in place |
| Movement | light, every tick | the player's movement block into the character's own block + receiver (clone_context_tick.md) |

The budget (for example one heavy job and N medium jobs per tick) replaces every ad hoc gate
(1.5 s, one look per tick). Jobs for one player run in order; a despawn cancels that player's
pending jobs. A spawn never runs in the same tick as that player's body change.

## Adapters: one per domain, native calls only

Inside the feature (`player_movement.cpp`, `player_look.cpp`, `player_mount.cpp`): each takes the
player's wanted state and the character's current state and issues the game's own calls. No direct
memory writes where a request or receiver exists. Addresses and patterns move to `sdk/` /
`game/` as the reference asks; hooks stay thin (`player_hooks.cpp`).

## Verification is part of each adapter

After a job, the adapter reads the result back and logs any difference with what was wanted
(the worn check today: server inventory vs the replica, slot by slot). A known engine behaviour that
shows up there (slot 0x1B: the replica draws the observer's own hair cap) is handled in the look
adapter, not worked around elsewhere.

## Order of work

1. Feature folder and `Player` client entity; `PlayerService` with the queue; spawn/despawn from the
   Replica3 hooks, despawn through the native guest-leave path. Remove parking, the clone pool and
   SetNativePlayers' per-frame list. Verify: a player streams in, out, leaves, comes back.
2. Movement adapter (today's guest_movement) into the service.
3. Look adapter (today's guest_requests + ApplyLook before world) into the queue; slot 0x1B.
4. Mount adapter, the native riding way (guest_requests_mounts.md). Done 2026-11-21, untested in game:
   `features/player/player_mount.{h,cpp}` (policy, checks) over `game/native_mount.{h,cpp}` (native
   steps). The sender sends its active movement block (on foot 2, riding 8, flying 7: AnimationState
   part 2, version 3); a rider's character gets an owned mount NPC (AssignOwnedMount), the guest's
   mount-up request (jobs MountUp/Dismount), then its riding block every tick into its own block +
   receiver + context update (clone_context_tick.md 4). Blocks far from the shown pose (a replay
   played elsewhere) are rebased once measured for 1 s. The old puppet path stays behind
   `gFallbackPuppetMounts` (F8, Players: "Their mount: old puppet fallback"). Trace lines: `ride:`.
5. Weapons, PvP, mount puppets: same shape.
