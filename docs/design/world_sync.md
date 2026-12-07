# World sync

Status: steps 1 and 2 (static NPCs) built, 2026-11-23. Steps 3 (ownership, health) and 4 (entity states) written, 2026-11-24, not yet run.

## Inventory

### What is shared

- Players: their characters, looks, weapons and mounts. Each player's character is an agent we spawn on every other client's in-process game server. It is driven by its owner's own state blocks (`game/guest_movement.h`).
- Time of day and weather, through the server's GameRules.
- On or off for the ambient villagers (rule `ambient_npcs`, `amb+0x1D6`).

### What is not

Every client's own in-process game server spawns its world by itself. The live census (console `census`, the agents the animation update ran for) gave this around a Na'vi village, 2026-11-23: 44 agents animated, 22 of them within 300 m.

| Kind | Configs seen |
|---|---|
| Villagers | `navi_rainforest_gatherer_*`, `hunter_*`, `healer_*`, `musician_*`, `spinner_*` |
| Wildlife | `wildlife_hexapede_young`, `wildlife_crawler_scavenger_young` |
| NPC riders in the air | `wildlife_banshee_friendly_with_rider_*` |

Two players at the same spot see different agents, at different places, doing different things. The same goes for:

- RDA enemies and outposts;
- harvested plants and opened crates (entity states);
- animals killed.

## Levers already known (docs/re)

| Lever | Where | State |
|---|---|---|
| Global AI spawning gate (`-noaispawning`) | byte `0x148DCE1D9` (1 = on), read each server world update | read live; switching it not tried yet |
| AI gate (`-noai`) | byte `0x148DCE1D8` | read live |
| Ambient villagers | `*(*(world+0x178)+0xA0)+0x1D6` | used by the `ambient_npcs` rule |
| Spawn an NPC of a config at a place | `SpawnNpcAt` (`game/server_world.h`) | used for players' characters and mounts |
| Drive an agent from owner-sent blocks | `DriveOnFoot` / `DriveMounted` (`game/guest_movement.h`) | used for players |
| Entity identity and states | u32 UID per world; `EntityStates::SetBit(esm, out, uid, bit, on)` `0x14295B880` (replicated, persisted) | static only (`world.md` §4) |
| Spawn manager records | `smgr+0xA8`: a map of ~7,500 GUID → record | live: the records are spawn sources (encounters), not agents |

## Model: the server decides, one client simulates (FiveM's entity ownership)

1. **The server owns the list of world entities**: id, NPC config, position, state (alive, dead, harvested) and owner. Clients no longer spawn the world themselves. Their game's AI spawning and ambient spawning are off, and whatever they had spawned is removed.
2. **Every client spawns the same entities** on its game server, with the config and position the server gives. This is the path players' characters already use.
3. **One client simulates each entity**: the owner, by default the nearest player. Its game runs the AI, and it sends the entity's state blocks: on foot, riding or flying, health, as players' are. The others drive their copy from those blocks, like a remote player. Ownership moves when the owner leaves, as in FiveM.
4. **World objects** (plants, crates) are entity states. The server keeps the bits that differ from the defaults and replays them on every client with `SetBit`.
5. **Events** (outposts, combats, quests) come later, on top of 1–4.

## Step 3 as built: one client simulates each server NPC

- `WorldNpcEntity::GetDelegationPolicy` opts the entity into the Framework's delegation (`networking/replication/delegation.h`): the nearest player within 100 m becomes its owner, keeps it up to 140 m, no stealing by a nearer player (the NPC's walk lives in the owner's game). Nobody in range: dormant, the server holds its last pose. The server logs every change ("World NPC n: simulated by ...").
- The owner's game runs the NPC (AI, schedule). `Features::World::WorldService` reads its pose and health every server tick (`Game::ReadNpcPose`, `Game::ReadAgentHealth`) and writes them into the entity on the main thread (position, velocity, rotation, `health`), which travels upstream.
- The other clients drive their copy to that pose with native move orders (`Game::DriveNpcTo`, the human follow's technique): a lead of 0.4 s on the velocity, the owner's heading only on the stop order, the order unlocked on arrival, a teleport beyond 8 m.
- `revision` is raised when the server places the NPC anew (the editor's move, a respawn): every client spawns it again there. A pose change alone is the owner moving it.
- Health: the owner's game decides. A copy hurt elsewhere sends the damage (`Shared::RPC::NpcDamage`) to the server, which forwards it to the owner, or takes it off the entity when nobody simulates it; the copy is set back to the owner's health. Dead for the owner (`health` 0): killed on every copy. A copy killed alone is made again 2 s later unless the owner's died too.
- Respawn: `health` 0 for `npc_respawn_seconds` (server.json "mod", 60 by default): back where the server placed it, at full health, as a new revision.

## Step 4 as built: entity states

`game/entity_states.cpp` hooks `EntityStates::SetBit` `0x14295B880` on the game's server. Every change our game makes (not ours replayed) goes to the server (`Shared::RPC::EntityStates`), which keeps the last value of each (uid, bit), relays the change to everyone else, and sends them to a player joining (only with `share_entity_states` on, at most 8192). Off for now on both sides: the game sets hundreds of bits a minute on its own, and a joining player replaying them never got into the world. Received changes are replayed with `SetBit` on the entity-state manager `*(*(world+0x178)+0xE0)` at the next server tick. The first 200 changes of a session are in the trace, to see what harvesting, crates and pickups set. Not checked yet: whether harvest goes through it at all, and whether uids of dynamic entities are the same on every client (if not, they need filtering).

## What the admin decides (server.json "mod")

| Key | Values |
|---|---|
| `world_population` | `"native"` (default): each player's game peoples its world, not shared. `"server"`: only the server's NPCs exist. The game's own spawns are refused on every client: `SpawnMgr::SpawnNPC` and `SpawnMgr::SpawnAgentForRecord` are hooked; ours and the player's own mount go through |
| `world_npcs` | `[{"config": name, "position": [x, y, z], "heading": radians}]`: NPCs every client within 300 m spawns at that place (`WorldNpcEntity`, `Features::World::WorldService`) |

The client keeps the last `world_population` it was told in `AvatarMP/world_population.txt`, and applies it from its start. The rules come with the connection, in the same second the world starts to load. So on the very first start on a `"server"` server, the world may be peopled once.

| `editors` | Nicknames allowed to use the in-game world editor (F7); empty: everyone |
| `npc_respawn_seconds` | How long a dead server NPC stays dead (60) |
| `share_entity_states` | `false` (default): entity-state changes from players are dropped, not kept, relayed or sent to joiners. `true`: kept (at most 8192 (uid, bit), in memory only, never in `world.json`), relayed, and sent to each joining player. Clients do not send them for now (`kShare` in `game/entity_states.cpp`) |

### The world editor (F7)

v1 (2026-11-23): pick an NPC config (search over the game's 1,809), put it 3 m in front of you, and move or remove the server's NPCs around you. Edits go to the server (`Shared::RPC::WorldEdit`). It checks `editors`, applies them to the WorldNpc entities and keeps them in `world.json` beside it, read again at its start. Clients respawn an NPC the server moved.

v2 (2026-11-27, not yet tested in game): **props** and a **gizmo**.
- Props are `WorldPropEntity` (`shared/features/world/world_prop_entity.h`): name (a prop spawn info,
  `AvatarMP/props.txt` lists the 1,770 the game knows), position, heading, uniform scale, revision.
  From server.json `world_props` and world.json `props` (`{"name", "position", "heading", "scale"}`);
  the editor adds, moves and removes them (`WorldEdit` AddProp/RemoveProp/MoveProp). Each client
  within 300 m spawns the prop in its game (`Game::SpawnProp`, `WorldService::UpdateProps`) and checks
  it (`world.prop`, `world.prop.removed`; must-pass in the test session's `props` phase).
- Gizmo (ImGuizmo, the game's view and projection from `Game::CameraMatrices`): click a prop or NPC in
  the world, or Select in the lists; W move, E turn, R scale (props); let go and the new place goes to
  the server, which moves it for everyone (a new revision: every client spawns it again there).
  The prop system honours a uniform scale in its spawn matrix (a glTF whale spawned at 3 x showed about 3 m
tall, capture 2026-12-07; `s prop <name> [metres] [scale]`).

Still to come:
- NPCs playing an animation or activity in a loop (reverse: how the game starts an activity by name);
- props, from the static analysis of the prop system (`world_control.md` §2);
- removing what the level itself places, one by one. The coffee drinkers of a Resistance base are ghost CAPs: animation scenes the server activates, drawn without an agent (`docs/re/level_entities.md`). In `"server"` population they are refused at `CAPInst::ActivateGhost`, so the world is bare. `DeactivateGhost` takes them away live: 44 in a base, checked in game. The editor still has to pick one, keep a removal list on the server, and refuse those at activation.

Later, per category (wildlife, villagers, enemies, base staff): off, native-and-shared (the game picks around a player, the server spreads it), or server-defined zones and spawn points (then the world editor).

## Steps, each measured with the census before and after

1. Switch the AI spawning gate off live and watch the census: does spawning stop? Do existing agents stay or go? Then find how to remove the ones that exist (despawn by record or group).
2. Server-side world entity list, with server-chosen spawns: every client sees the same NPCs at the same places, standing still.
3. Ownership and state streaming: NPCs move the same way on every client.
4. Entity-state bits: logged while harvesting or opening, then replayed.
5. Persistence of the server's world, then the world editor on top of it.
