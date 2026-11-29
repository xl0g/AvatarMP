# Playing as a human (static analysis)

Same build and conventions as `remote_player.md` (`afop.exe`, image base `0x140000000`). **[code]** = read
in disassembly, **[inferred]** = deduced. Patterns marked "unique" were checked to have exactly one hit
in the executable sections of **both** `afop.exe` and `afop_dump.exe`. Nothing here was run in game.

Chosen approach (user): **(c) a spawned human NPC is "the player"**, the real Na'vi player agent stays
alive but hidden. (a)/(b) are summarized in §7 only.

## 0. Summary

- There is **no playable human in the game**. The player body is picked from a per-character-type table
  (§7) whose types are all Na'vi (`Invalid, Adult, Moth, Solek, SolekYoung`, string `0x145C3B560`).
  `Agent.IsHuman` / `myIsHuman` are NPC-config flags; `myPlayerCharacters` / `myCoopPlayerCharacter`
  belong to the dialogue settings. No "possess"/"switch character" code exists (string search empty).
- **Recommended shape of (c): keep the real player as the leader.** The hidden Na'vi keeps the native
  input, camera, streaming, interactions, weapons and health; the human NPC is placed on the player's
  pose every tick with the move-order animation code we already have for NPC puppets
  (`server_world.cpp`). Then nothing has to be done for the camera or world streaming, and remote
  clients see the same NPC config as a puppet. The "NPC is the leader" variant (WASD → move orders,
  player pinned to the NPC) is §5, as a fallback if the Na'vi's traversal (big jumps, climbing) looks
  wrong on a human.
- New pieces found: client **agent visibility** setter (photo mode's "Toggle Agent Visibility"), server
  **SetFaction** vfunc, the player **character-type** setter and the character-definition table.

## 1. Hiding the real player

### 1.1 Client render visibility [code]

Photo mode's `RClient_ToggleAgentVisibilityNode` (Execute `0x14357A4A0`) toggles the local player:

```cpp
ent = GetLocalPlayerEntity();                       // client agent
a   = *(*(ent + 0xDE0) + 0x08);                     // the agent itself (back-pointer)
SetAgentVisible(a, !IsAgentVisible(a));
```

| Function | VA | Pattern (unique) |
|---|---|---|
| `IsAgentVisible(clientAgent)` = `byte [a+0xCEB]` | `0x1437A6C90` | `0F B6 81 EB 0C 00 00 C3` |
| `SetAgentVisible(clientAgent, u8 visible)`: `a+0xC4C = -1.0f; a+0xCEC = visible; a+0xCED = 1` (request + dirty) | `0x143819850` | `C7 81 4C 0C 00 00 00 00 80 BF 88 91 EC 0C 00 00 C6 81 ED 0C 00 00 01 C3` |
| per-frame apply (inside client agent update `0x1437CC190`) | `0x1437CC206` | `0F B6 93 EE 0C 00 00 84 D2 75 1F 84 C9 75 1B 38 8B ED 0C 00 00` |
| photo-mode toggle node Execute | `0x14357A4A0` | `48 83 EC 28 48 8B 05 ? ? ? ? 48 85 C0 74 5F 48 8B 88 28 01 00 00` |

The apply step (`0x1437CC206`): if `+0xCED` is set, `+0xCEB = +0xCEC`; then
`shown = +0xCEB && !+0xCEE && !cond` and it flips the render component `*(*(a+0x9E0)+8)` (flag
`+0x84` bit 1) through `0x142D23870` **[code]**. It works on any client agent, not only the local one.

- Ten callers of `SetAgentVisible`, several in the local-player controllers (`0x1440F5150`,
  `0x144091FA0`, `0x1441434B0`, `0x1442323C0`, jumps at `0x1440ED919`, `0x1440F6953`, `0x1440FBAF6`,
  `0x1440FBB16`) and a photo-mode listener `0x143831E50` that writes the global photo-mode byte
  `0x148E213D0` into it. Some of them will show the player again → **re-apply `SetAgentVisible(lp, 0)`
  every frame** (cheap: three stores) on the main thread **[inferred]**.
- Whether attached weapons/gear/arrows on the body are hidden with it is **not verified**; check in game.
- Dropped: `Agent:RClient_HideWorldDrawPlayer` / `…Other` (Execute `0x14356EFB0` / `0x14356EF60`) only set
  per-frame `RClient+0x1C2..0x1C5` flags that the renderer (`0x14395DF37`) uses to stop drawing the
  *world* (character-preview style), not to hide the player **[code]**.
- `Script:HideAgentForRemoteClientsNode` (`0x14104DFC0`) is co-op only (per-client replication timer via
  `0x1409D73D0` on the player link); not useful for us.

### 1.2 Server side (NPCs vs. the hidden Na'vi)

- The hidden player keeps its collision capsule; the puppet is placed inside it (placement does not
  push). Shots aimed at the puppet then most likely hit the bigger invisible Na'vi capsule → **the
  player takes the damage**, which is the behaviour we want for health/death **[inferred]**.
- If RDA NPCs keep shooting at the Na'vi (aiming ~3 m high, over the human's head), use the hooks we
  already have on server `IsHostile` `0x140D13100` / `IsFriendly` `0x140D130A0` (pvp_projectiles.md §1):
  while human mode is on, `IsHostile(npc, realPlayer)` → false, so the AI picks the puppet instead.
  The player-detection system (`Blue:BServer_BTSetPlayerDetectionStateNode`, `BT:DetectPlayerOnMovement`)
  may still target the player directly **[inferred]**; second step only.

## 2. The human NPC

### 2.1 Config

Spawn with `SpawnNpcAt(config, pos, heading, &record)` (server_world.cpp, as mounts.cpp does). Human
configs from `npc_configs.txt` (masked ones fit the "human with mask" goal):
`human_resistance_sniper_masked`, `human_resistance_munition_expert_male1_masked`,
`human_resistance_pilot_masked`, `human_resistance_mechanic_male1_masked`,
`human_resistance_researcher_male1_masked`, `human_resistance_male` / `_female`,
`resistance_soldier_grunt`, `rda_soldier_grunt_no_aggro_male` (RDA look). Avoid vendors/quest NPCs
(`*_vendor`, `*_questgiver`): they may carry interaction points. `human_ampsuit*` are AMP suits.

### 2.2 Keeping its brain out (existing, locomotion.md §3–4, already in server_world.cpp)

- Perception off: `perc = *(*(agent+0x690)+0x2848); perc+0x58 = 0; 0x140C24A90(perc)` (`CallPerceptionOff`).
- Locked MoveTo action (`+0x37 = 1`): the behaviour tree can start no action while it runs; retarget
  it in place (`+0x6C = 1`) (`CallPushMoveTo`).
- Exact placement each tick that keeps the move request alive (`CallPlace`: `SetPosition`,
  `SetHeading`, path-follower pose `mc+0x248/+0x254`, anim matrix sync).
- Also available: `Blue:DisableAgentMovement` / `Blue:DisableAgentShooting` BT nodes (descriptors
  `0x149847270` / `0x1498472D0`, node vtables `0x1459A7F60` / `0x1459A8280`, latent bodies not read).

### 2.3 Faction: make the world treat it like the player [code]

Server agent vtable `0x145975C38` slot `+0x250` = `SetFaction(agent, faction*)` `0x140D706F0` (unique
pattern `48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 48 8B CB E8 ? ? ? ? 48 8B CF 48 8B D8 E8`):
`agent+0x488 = faction` (base `0x141F63AE0`, + notify at `agent+0x160`), then writes the faction GUID
into the replicated agent state (`*(agent+0x1A0)+0x28`, `0x141F64500`). The `Blue:SetFaction` script node
(Execute `0x14139EE90`) calls exactly this vfunc. So, once after spawn:

```cpp
uintptr_t f = *(uintptr_t*)(realPlayerServerAgent + 0x488);
VCALL(puppet, 0x250)(puppet, f);   // RDA now hostile to it, resistance/Na'vi friendly (faction relation map)
```

Relation logic (pvp_projectiles.md §1): `IsHostile` = faction relation ≥ 3 and different party. The
party check (`*(*(a+0x690)+0x27B0)`) is not changed by this; fine for NPC-vs-puppet.

- Damage to the puppet itself: it is an NPC and can die (explosions, its own allies' friendly fire).
  Make it immune in our damage hook (`0x140A94330`, pvp_projectiles.md §2) when the victim is a
  human-mode puppet, or respawn it on death **[inferred]**.

### 2.4 Weapons / aiming (open)

The puppet carries the weapon of its config. NPC actions are typed (`0x1458DB130`: `NotSet, AimOn,
AimOff, Shoot, ShootSequence, AimAndShoot, AimAndShootSequence, MoveTo, RushTo, StopMove, Turn, …`); the
action controller is `*(npc+0x2890)` and `PushMoveTo` is `0x1409C3710` (locomotion.md §3). A push
function for `Shoot`/`AimOn` was **not** located (BT:Shoot `0x1409E46D0` dispatches through BT vfuncs
`+0x2A8/+0x2B0/+0x298`; BT:AimAtPosition body `0x140D7C580`). Note: the locked MoveTo (`+0x37`) blocks
other actions, aim/shoot included. With the leader variant the **player's own weapon fires** (from
the Na'vi's hand height), so firing works from day one; matching the puppet's aim pose is phase 2.

## 3. Camera and streaming

With the player as leader (recommended) nothing changes: the camera, streaming, interactions and
the minimap follow the hidden player, who stands where the puppet stands.

- Camera height: the TP camera is set for a ~3 m Na'vi, so it will sit high above a 1.8 m human.
  Leads, not read: TP presets `BClient:BClient_LocalPlayerTPCameraPresetType` (Execute `0x14355FA80`),
  per-character-type data in the character table (§7: SolekYoung is a smaller body, so the table may
  hold camera/capsule settings). `RClient_CameraLookAtTargetAgent` (`0x143563470`) is a raycast for what
  the camera looks at, not a follow target.
- Active camera object: `*(*(clientWorld+0x418)+0x48)` (camera.md). No "follow entity" setter was found;
  swapping `LocalPlayerInfo+0x10` to the NPC's handle (coop.md §6) would move every "local player"
  consumer (1,123 call sites of `GetLocalPlayerEntity`) and is not recommended.

## 4. Remote players

Every client runs its own world, so the hidden Na'vi is never seen by others. Add the chosen NPC
config name (or an index into a fixed list) to the pose/appearance RPC. Receivers:
1. spawn `SpawnNpcAt(config)` for that player (as mounts.cpp does), perception off, faction = their own
   local player's faction or a neutral one;
2. drive it from the received poses exactly like the old NPC puppets (move order for animation +
   exact placement, `gExactPlacement`), client-side placement every frame as for mounts;
3. hide that player's native clone: `SetAgentVisible(cloneClientReplica, 0)` every frame (and keep it
   parked/out of collision as the pool already does).
Animation fidelity = NPC locomotion (walk/run/stop/turn), no jump/climb/crouch.

## 5. Variant "NPC is the leader" (direct drive)

Only if the mirrored Na'vi movement looks wrong:
- Input: read the local player's own intent rather than raw keys, so gamepad/rebinds work — player
  anim variables `MovementVector` `+0x1694/+0x1698` and `LastMovementSpeed` `+0x1814` of the player
  variable object (remote_player.md §3), or `GetAsyncKeyState` WASD + camera forward (camera matrix row
  2, camera.md) for direction.
- Each server tick: target = puppet position + direction × (speed × 0.5 s), project on the nav-mesh,
  retarget the locked MoveTo (speed 1.5 walk / 4 run / 6 sprint).
- Each tick, after the puppet moved: teleport the hidden player onto the puppet (movement comp vfunc
  `+0xC8`, player.md §3) so camera and streaming follow. The player's own locomotion keeps fighting
  this every frame; a clean input block was not found (candidate: the hub "restricted movement" stance,
  `BServer_SetPlayerStanceNode` Execute `0x140E99230`, which sets the replicated stance state
  `*(agent+0x7A8)` type `0x1499A1618` `+0x30` to 2 or 0).
- No jump/climb: NPC locomotion only.

## 6. First experiment (leader = player)

Server thread (`WorldOwner::Tick` hook), on a debug key:
1. `npc = SpawnNpcAt("human_resistance_sniper_masked", playerPos + 2 m, heading, &record)`;
   `CallPerceptionOff(npc)`; `VCALL(npc,0x250)(npc, *(realAgent+0x488))` (SetFaction).
2. Every server tick: `pos/heading` = real server player agent `+0x94/+0xA0`; drive the puppet with
   the existing puppet code (`CallPushMoveTo` once, then retarget + `CallPlace`), speed = player speed.
Main thread, every frame:
3. `lp = GetLocalPlayerEntity()`; `SetAgentVisible(lp, 0)` (`0x143819850`). Optionally place the
   puppet's client replica on the local player's pose each frame (as mounts.cpp does) to remove lag.
4. Log: puppet agent, `*(npc+0x488) == *(realAgent+0x488)`, `byte [lp+0xCEB]` each second.
Check: the Na'vi disappears (gear too?), the human walks/runs under the camera with walk/run anims,
RDA soldiers react to the human (and whom they shoot), the human does not wander or flee, weapons
still fire, the player can still interact/loot. Then turn it off: `SetAgentVisible(lp, 1)`, despawn.
Use `SlowWalk` (input name at `0x145C41308`) to compare walk-speed sync.

## 7. Other approaches (short)

**(b) Data-driven body: character type table [code + dump].** The player's body is chosen on the
client by `{gender agent+0x204, character type agent+0x200}`:
- Server: `SetCharacterType(S, int* type)` `0x140D71CD0` (`S = *(agent+0x1F8)`, unique pattern
  `48 89 5C 24 10 57 48 83 EC 20 48 8B 41 58 48 8B DA 44 8B 02`) writes `*(S+0x58)+0x30` (same replicated
  block as gender, remote_appearance.md §2) then agent vfunc `+0x2B8`. Used by
  `Blue:Customization:CharacterTypeSetter` (Execute `0x1414D0170`, player agents only) and by the
  offworld-gameplay code (`0x140EE9080`, `0x140EFC1A0`; save fields `myIsInOffworldGameplay`,
  `myCharacterType`, `myReturnCharacterType`, `myReturnLocation`).
- Client body rebuild `0x14381B510` (unique pattern `48 89 5C 24 18 48 89 6C 24 20 56 57 41 56 48 83 EC 20
  8B 15 ? ? ? ? 48 8B F9 65 48 8B 04 25 58 00 00 00 BE EC 0E 00 00`):
  `def = CharDef(*(realmObj+0xD0), isMale, &type)` (`0x142A6E240`, VMP stub → `0x14F594650`, readable
  in the dump: male or non-Adult → `table+8+type*0x280`, female Adult → `table+0xC88`); `def+0x260` →
  `agent+0x980`; new 0x6B0 character display `0x1436A8110(mem, isMale, &type)` → `agent+0xA88`;
  `0x1436F09D0(display, def+0x30)`. The same lookup is used by the remote/local player creation
  (`0x143708460`, `0x14372DF40`) and by local-player controllers (`0x144173E54`, `0x1442xxxx`), so the
  entry probably carries locomotion/camera parameters too. A human body would need a human entry in
  that 0x280-byte format; none exists. In-game experiment if ever: dump the five entries, try
  `SetCharacterType` = 3 (Solek) / 4 (SolekYoung) on the player to see how much a type switch changes
  (body, camera, animation). Getter node `Agent:AgentNodeGetAgentCharacterType` = `0x141C0EA90`.
- The "player" agent template (coop.md §6) is not where the body comes from on the client.

**(a) Visual swap only** (human mesh on the Na'vi skeleton/graph): would need the character display
(`agent+0xA88`) to build from a human NPC visual; formats differ (NPC configs vs. the table above) and
the player animation graph expects the Na'vi skeleton. Not researched further.

## 8. Collision between the puppet and the hidden player

In-game (2026-11-17): with the human puppet walked onto our pose, the local player is pushed back
in a loop and cannot move forward. Static only, nothing below was run. Addresses read in
`afop_dump.exe` (protected stubs in `afop.exe` jump into `0x15xxxxxxx`, readable in the dump).

### 8.1 What is solid: the NPC replica's character phantoms (client) [code]

- An agent's character-physics component (`PhysComp`, base ctor `0x142854840`, same base as the
  player component of remote_collision.md §2.1) holds:
  `+0x08` owner, `+0x80` / `+0x90` two hash maps *key → array of physics-body wrappers*
  (entry stride 0x60, `entry+8` = `{wrapper** data; u32 count}`, lookup `0x143E04AE0(map, const int* key)`
  → index or -1), `+0xA0` active key (int, -1 = none), `+0xA8` the `PhysChar`/`hknpCharacterProxy`
  wrapper (local player only).
- On the client the component of **any** agent is `comp = *(ctl + 0x588)` where
  `ctl = *(clientAgent + 0x388)` is the agent's client controller (for NPCs the
  `ClientNPCController` we already hook, `ctl+0x5A0` = the agent). Also reachable as
  `*(*(clientAgent+0x1A8)+0x40)` (path used by the EnablePhantom node).
- The bodies in those maps are the **character phantoms**, created by the prefab-graph node
  `Blue:CharacterPhantom:Setup` (runtime vtable `0x146488660`, slot 12 `0x1441C9EF0`): for each shape of
  the node (box/capsule/cylinder/sphere, `0x14370A700`) a body is made and registered under a key
  with `0x1436F3AC0` (map `+0x80`) / `0x1436F2B20` (map `+0x90`), then key 0 is activated
  (`0x1436EE6B0` → `SetKey 0x143D82320`). It skips agents that own a character proxy
  (`0x14379CA20`: `comp+0xA8 != 0`) and NPCs whose config byte `cfg+0x29B` is 0
  (`0x141B664A0(*(agent+0x690))`). So NPCs get phantoms, the local player does not need them.
- `PhysComp::EnablePhantoms(comp, bool)` **`0x143DC1430`**: looks up the active key `+0xA0` in both maps
  and calls, for every wrapper, `PhysBody::AddToWorld 0x143430820` (enable) or
  `PhysBody::RemoveFromWorld 0x143430790` (disable). RemoveFromWorld (`→ 0x150AD2FA0`): `inner = *(w+0x40)`;
  if `inner+0x44 & 1` (in world), posts command `0xA0020` with the body to the physics world
  `*(inner+0x28)` (`0x1433C5400(*(world+0xF0), cmd)`) and clears the bit; under its own lock
  (`0x1433D4470` / `0x1431C4890`) **[code]**.
- `SetKey(comp, const int*)` `0x143D82320` (`→ 0x15213E190` → worker `0x143D0B390`): for keys 0..5 in both
  maps, adds the bodies of the new key to the world and removes all others, then `+0xA0 = key`. So a
  key change (stance, death: key 5 at `0x1437C3564`, ragdoll: `0x1436EE75B`) **re-adds** bodies.
- The game itself switches them off this way:
  - the local-player controllers when they create the proxy (`0x143C9E22D`: `EnablePhantoms(*(ctl+0x28), 0)`;
    dtor `0x143BF1664` re-enables) — the player's own phantoms would block its proxy;
  - dead agents (`0x1437AF209`, `0x1437C3541`), unless "keep collision capsule after death";
  - script node `Blue:CharacterPhantom:EnablePhantom` (Execute `0x1441D2380`:
    `EnablePhantoms(*(*(agent+0x1A8)+0x40), input)`);
  - a client NPC timer re-enables them (`0x143AEB3E1`, vtable slot of `0x146295E80`, when
    `*(0x143788670(agent)+0x2F8)` is set and a time `+0x300` has passed).

**Working conclusion [inferred, strong]:** the human NPC's **client replica** carries enabled
phantoms; `puppet_animation.cpp` places that replica on our own pose every frame (`PlaceEntity`), so
the local player's `hknpCharacterProxy` is depenetrated from them every frame; with move orders the
replica also walks ~0.4 s *ahead* along our way (goal lead in `DrivePuppet`), hence "pushed back,
cannot move forward". The layer of the phantom bodies was not read (set in protected code); layer
names (collision-layer debug table `0x148E147F0`, index = bit): 0 dynamic debris, 1 cover invisible,
2 agent, 3 aim transparent, 4 dynamic (simulate player), 5 dynamic, 6 ignore collision, 7 local
player, 8 player proxy, 9 collide with projectiles (`0x1433D4670` maps 9 → `0x240` = 9 + 6), 10 player
collision, 11 projectile detection, 12 transparent for projectiles, 13 LOS transparent, 14 cloth,
15 NPC suppression hit detection, 16 ragdoll, 17 transparent for camera, **18 agent phantom**,
19 agent triggers, 20 player/no dynamic objects, 21 dynamic objects only, 22 ignore IK, 23 flight,
24 flight envelope extender, 25 blocks sound, 26 local player trigger, 27 overhang, 28 phantom
dynamic collider, 29 player/ignore riding collision, 30 water landscape, 31 landscape.
Hitbox bodies (layer 2 "agent", +15 / +11) are a second, weaker suspect (§8.4).

### 8.2 Server side [inferred]

- The phantom/proxy code above is client code (controllers at `*(clientAgent+0x388)`); the in-process
  server has its own physics world (`*(serverWorld+0xD0)+0x18`, pvp_projectiles.md §7.2) and the
  server player agent has **no capsule** and is moved only by the client's movement messages
  (remote_collision.md §3). A server NPC therefore cannot push the server player, and no server
  "position correction from collision" was found. The only related server option is the
  `usespeedhackcheck` config flag (`0x140980FCC` → global `0x14971DC1A`), not followed; a speed check
  would not explain a push *against* our input.
- NPC-side options like `myAllowAgentCollision` (MoveTo order field `+0x54`, `0x141F83818`) and
  `myEnableCollisionAvoidanceTowardsPlayer` are path avoidance of the NPC itself, not physics.
- Nothing to change on the server for collision.

### 8.3 Fix (client, main thread) [code for the calls, effect inferred]

In the existing `ClientNPCController::Update` hook (`0x143AEA670`, puppet_animation.cpp), **after the
original**, for the human puppet's controller only (the same match that finds `mine`):

```cpp
using EnablePhantoms_t = void(__fastcall *)(uintptr_t comp, bool enable);
static auto EnablePhantoms = reinterpret_cast<EnablePhantoms_t>(gBase + 0x3DC1430);   // pattern below
uintptr_t comp = *(uintptr_t*)(controller + 0x588);            // PhysComp
if (comp && *(int*)(comp + 0xA0) != -1 && *(uintptr_t*)(comp + 0xA8) == 0)   // has phantoms, no proxy
    EnablePhantoms(comp, false);                               // every frame: SetKey / the re-enable timer add them back
```

- Re-applying every frame is cheap (one hash lookup per map, a lock and a bit test per body) and
  covers `SetKey` and the re-enable timer. Only the puppet is touched; other NPCs keep theirs.
- When human mode is switched off or the puppet is reused for something else: `EnablePhantoms(comp, true)`.
- Optional diagnostic (once a second): for key `*(int*)(comp+0xA0)` and both maps, index =
  `0x143E04AE0(comp+0x80 or +0x90, &key)`; entry = `*(uintptr_t*)map + 8 + index*0x60`; for each wrapper
  `w`: log `*(uintptr_t*)w - base` (vtable), `*(u8*)(*(w+0x40)+0x44) & 1` (in world) and the layer mask
  `w->vf+0x40(&mask)` (pvp_projectiles.md §7.1; expect bit 18). Expect bodies before, "not in world" after.
- Our hidden Na'vi: nothing to do (its controller already removed its own phantoms).

Patterns (unique in the executable sections of both `afop.exe` and `afop_dump.exe`):

| Function | VA | Pattern |
|---|---|---|
| `PhysComp::EnablePhantoms(comp, bool)` | `0x143DC1430` | `48 89 5C 24 18 48 89 6C 24 20 41 56 48 83 EC 20 83 B9 A0 00 00 00 FF` |
| `PhysBody::AddToWorld(w)` (`RemoveFromWorld` = `0x143430790`, protected stub) | `0x143430820` | `48 8B 49 40 B2 01 E9 ? ? ? ? CC` |
| key-switch worker `(comp, const int** key)` (not needed) | `0x143D0B390` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 4C 8B F2 4C 8B F9 33 F6 49 BC 19 7C 4A 7F B9 79 37 9E` |
| `Blue:CharacterPhantom:EnablePhantom` Execute (reference) | `0x1441D2380` | `48 83 EC 28 48 8B 8A 30 08 00 00 4C 8B D2` |

Data: node descriptors `0x149B869E0` (Collector), `0x149B86A40` (Setup), `0x149B86AA0` (EnablePhantom);
Setup runtime vtable `0x146488660`, EnablePhantom runtime vtable `0x146488948`; layer table `0x148E147F0`.

### 8.4 If it still pushes

1. Check with the diagnostic that the puppet's bodies left the world. If the player is still pushed,
   the next suspect is the replica's **hitbox** bodies (client hitbox controller, base ctor
   `0x141AB8770` called at `0x1437A71E6`, layer mask `agent+0xC38` = `1<<2`): find the controller
   pointer on the client agent (as `agent+0x380` on the server) and call `RemoveFromWorld 0x143430790`
   on each body of its body set (`*(ctrl+0x70)+0x68`, count `+0x70`). Then arrows/shots no longer hit
   the puppet either; the hidden Na'vi still takes them, which is what §1.2 wants.
2. Do not use "server NPC far away, only the replica moved": the solid bodies are the replica's own,
   and a far server NPC also takes the replica out of replication range.
3. Workaround that needs no RE: drop the per-frame client placement of the puppet onto our exact pose
   and keep it ~0.8 m behind (outside the proxy) — visibly wrong, test only.

Side note for remote_collision.md: remote player replicas register the same PhysComp but run no
local controller, so if the player prefab has a CharacterPhantom Setup their phantoms stay enabled
and native clones would already be solid **[inferred, check in game]**.

## 10. Visual swap, first live look (2026-11-27) [live]

New direction (user): keep the player's own Na'vi character (graph, animations, controller, camera)
and give it a human body, shrunk; NPC humans and Na'vi share a skeleton (a modder made every NPC dance
with the same animations).

- **Both bodies are gear graph objects.** Player, adult male (`*(local+0x200)` = 1, `*(local+0x204)` =
  1): character table `T = *(*(0x1498ADBB8)+0xD0)`, entry `def = T+8+type*0x280` (female adult
  `T+0xC88`); `def+0x30` = `{SSO16* data; u32 count}`, 3 strings:
  `blue/graph objects/gear/p_body_01_m.mgraphobject`, `.../p_body_01_fp_m.mgraphobject` (first person),
  `.../p_eyeexpression.mgraphobject`. The NPC `human_resistance_male` (config `+0x108`):
  `blue/graph objects/gear/cus_09_npc.mgraphobject` (motion `metrics_human`, `pattern_profile_friendly_human`).
- **Character display** `*(clientAgent+0xA88)` (vtable `0x146193A68`, both): the player's has its graph
  list at `+0x10` (0xF0-byte entries, key string first) and 2 more at `+0x20`; the human NPC's `+0x10` is
  empty and `+0xB0` lists its mesh part names (`cus_09_upperbody`, `cus_09_lowerbody`,
  `cus_09_accessories`, `cus_09_arms`, `head`, `teeth`, eyes, `GasMask`...).
- **Tried, no visible change:** `def+0x30[0]` pointed at the NPC's `cus_09_npc` string, then the client
  body rebuild `0x14381B510(local)` (returned 1), and the server's `SetCharacterType` (`0x140D71CD0`)
  to Solek (3) and back to Adult (1) (`*(local+0x200)` followed both). The Na'vi stayed as it was in
  both, Solek included: the rebuilt display is not what draws the worn body, or the drawn graphs are
  only made again on a re-dress. Restored.
- Next: the dresser's re-dress (gear_assembly.md §3/§7: the worn items' gear graph strings
  `item+0x180/+0x190`, then re-dress) with `cus_09_npc` as a graph, the Na'vi body and head hidden;
  then the scale (where the Solek/young bodies get theirs).

### 10.1 Second look (2026-11-27, read only) [live]

- NPC config `+0x108` is the NPC's body-and-outfit gear graph for Na'vi too: `navi_rainforest_hunter_male1`
  → `blue/graph objects/gear/rnf_hunter_1_m_npc.mgraphobject`, `human_resistance_male` →
  `.../gear/cus_09_npc.mgraphobject`. Same mechanism for both races.
- **NPC config `+0x1A0`: `metrics_navi` / `metrics_human`** (a named metrics set): the candidate for the
  body proportions and size, i.e. the "shrink" a human needs on the Na'vi skeleton. Not read yet.
- The player agent has no NPC config (`*(serverAgent+0x690)` = 0): its body comes from the character
  table entry and the display only.
- Live tries that went wrong (reverted by restarting the game): the client rebuild `0x14381B510` and the
  Solek/Adult switch left our own character moving in idle; `0x1515445F0(display, "p_body_01_m")`
  returned 1 and removed nothing visible; `cus_09_npc` dressed on the bracelet slot (override +
  `Dress`) drew nothing visible. Do not repeat them blind: find what draws the visible body first.
- Reflected struct with `myGear` (+0), `myCustomizationItems` (+0x10), `myMainGraphObject` (+0x20),
  `myBodyGraphObject` (+0x30), `myAnimationState`, `myFlyingAnimationState`, `myMTXKnifeItemType`,
  `myIsMale` (+0x70): registration `0x143B76BB0` (character creation menus, probably the preview).

### 10.2 What the body is made of, and two live swaps (2026-11-27) [code + live]

- **The visual is made once, when the agent is made**, from the rig string `agent+0x980` (copied from the
  character entry's `def+0x260` by the body rebuild): `0x1437A6D60` (a client agent virtual) creates it
  with `0x143707BB0` only while `*(*(agent+0x9E0)+0x10)` is empty. Changing the type or the entry of an
  existing agent changes nothing visible (the Solek switch of §10 included) [code + live].
- Rig per character type (`def+0x260`): Adult (1) `blue/graph objects/character/p_body_01_m_rig` (female
  adult too), 2 `.../character/p_kinglorqueen_character`, Solek (3, 4)
  `dlc3/graph objects/character/p_character_solek`. Human NPC `human_resistance_male`:
  rig `blue/graph objects/character/ca_rda_trp_01` (`agent+0x980`), body gear `gear/cus_09_npc`.
- Live, entry strings rewritten in place (their 64-byte buffers), a bot spawned after (its replica is
  made by the same remote-player path a real player's is), then restored:
  - rig `ca_rda_trp_01` + body `cus_09_npc`: the game made the server character but **no client
    replica at all** (the human rig is not a player rig);
  - player rig kept + body `cus_09_npc`: replica made, **no body drawn**, Na'vi head (a gear item) shown.
  So a human NPC's body does not draw on the player rig: its skinning does not fit the Na'vi player
  skeleton as it is.
- Consequence: the modder's "shrink and retarget" is an **asset** change (a human body mesh skinned to
  the Na'vi player skeleton, scaled), not a runtime switch. Runtime part for us afterwards: the new
  body graph in the character entry (or the gear) of human players, and a scale.

## 11. Runtime retarget: the skeletons (2026-11-27) [code + live]

Chosen way (user: "only if it is conclusive, no sync bug, as smooth as if it were made so"): the Na'vi
player stays the real player, hidden; a human puppet follows it, and every frame each human bone gets
the pose of the Na'vi bone of the same name (rotations as they are, the human's own bone lengths).

- **Bone matrices of an agent**: `P = *(*(agent+0x1A8)+0x4F8)`; `P+0x00` array of 4x4 float matrices
  (0x40 bytes, translation row `+0x30`, relative to the sector), `P+0x08` bone count, `P+0x10..+0x4F` the
  entity's own matrix (used for index -1), `P+0x74/+0x76/+0x78` int16 sector x/y/z times
  `*(float*)0x1460C1C8C` added to a translation. Getter `0x143E12C60(P, out, index)` [code], used by
  `AttachRiderToMount` `0x143CFDF00`.
- **Bone index by name**: `0x143DF0520(*(agent+0x1A8)... = P, name)`: skeleton resource
  `res = 0x142D5E740(holder, 0)` with `holder = (*(agent+0x850))->vf0(agent+0x850)` (an object embedded
  at `agent+0x850`); `map = *(res+0x60)+0x58`: sorted `{int nameId; int bone}` at `map+0x80`, count
  `map+0x88` (`0x141804450`). Name ids are global (`0x14989A098`: entries of 0x18 bytes, SSO name +
  id at `+0x10`, lookup `0x14180C010`), so the same name has the same id in every skeleton [code + live].
- Live: Na'vi player adult 192 bones, human NPC (`ca_rda_trp_01`) 411; **98 of the Na'vi's share a name
  with the human**: the whole body (pelvis, spine 1-4, neck, head, shoulders, arms and twists, hands,
  thumb/index/middle/pinky phalanges, legs and twists, feet, toe base) and the weapon bones
  (`L/R_handWeapon`, `L/R_weaponAttachmentHand`, `C_weaponMain`, `C_weaponAttachmentChest`,
  `C_weaponAttachmentWorld`). Na'vi only: tail (16), braid `C_hair_*` (16), kuru offsets, Na'vi toes,
  IK targets, camera markers, extra twists. Lists: `docs/re/skeletons/*.txt` (index, name, `=` shared).
- Next: the parent of each bone (from the skeleton resource), when to write the human's matrices
  (after its animation update, before skinning reads them), and whether skinning reads `P+0x00`.

### 11.1 The bone matrices at `P` are not the drawn pose (2026-11-27) [code + live]

- Writing the human's `P` matrices right after its animation update changed nothing on screen. Measured
  (`game/retarget.cpp`, counters per frame): the update itself never writes them; something else
  rewrites them before the next frame every time.
- Found with a guard page on the matrices (`ProbePoseWriter`, vectored handler): the writer is
  **`0x143D99B10(P)`** (write at `0x143D99D4D`), run on job threads about 10 times a second. It sets the
  sector and entity matrix from the agent (`P+0x50`), then for every bone
  `world[i] = rest[i] * world[parent[i]]` with `rest = *(skeletonRes+0x2840)` (4x4 per bone) and the parent
  list `*0x14181C1F0(skeletonRes)` (int16 per bone, -1 = the entity). **So `P` is the skeleton's rest pose
  placed on the entity, for gameplay attachments (the mount's saddle bone), not the animated pose.**
- Next: the animated pose the renderer skins with comes from the animation graph's evaluation
  (`crash_anim_after_gender.md`: evaluation context, per-clip bone channel lists `*(pose+0x278)`, bone
  mask `pose+0x250`, clip sampler `0x14179B530`). That is where the local rotations of each bone are, the
  right place to retarget by name (local rotations copied, the human's own bone lengths kept).

### 11.2 Runtime retarget works (2026-11-27) [live]

**A human NPC plays the Na'vi player's animations, live** (user: "it plays my animations well").
- The animated pose is the **animation instance's local pose**, written by the per-character evaluation
  `0x1418CDB90(instance, ...)` (job threads, once a frame): `instance+0x1410` translations,
  **`+0x1420` rotations (unit quaternions, w first)**, `+0x1430` scales, each `{vec4* data; u32 count}`
  indexed by skeleton bone. Rotations of most bones are near identity.
- `game/retarget.cpp`: hook on `0x1418CDB90`; after the source's evaluation its rotations are kept, after
  the target's the 98 bones shared by name get the source's rotation **as it is** (mode 0). The human's
  own translations (its bone lengths) are left: it keeps its proportions. One frame of lag at most (the
  source may be evaluated after the target).
- Not found yet: the link agent -> animation instance (neither holds the other directly; matched here by
  bone count: 192 = Na'vi player, 411 = the human). Mode 1 (motion from the rest pose `res+0x2840`) not
  needed so far.
- Writing into `+0x1410` (translations) by mistake gave a scrambled body: check the array before writing.

### 11.3 Follow, hide, camera; what is left (2026-11-27) [live]

- Agent -> animation instance: `(*(agent+0x388))->vf+0x158(controller, &out)` (as `0x143794440` does).
- The human follows the Na'vi: server agent placed every server tick, client replica every frame after
  its update (`PlaceEntity`); its phantoms out of physics every frame (no more pushing); the Na'vi hidden
  every frame (`0x143819850(agent, 0)`); the human camera forced on (`ForceHumanCamera`).
- Translations (`+0x1410`) are laid out like the rotations: an unused first float, then x, y (up), z.
  The two skeletons have the same pelvis height at rest (1.5994): the human's smaller look is not in its
  skeleton. Root and pelvis translations are copied (climbing and jumping move the body off the agent).
  The resource's rest rows `+0x2840` written as local translations scrambled the body: not that.
- The pose is written right after the graph evaluation `0x1418CDDA0(graph, ctx, pose = instance+0x11F0)`,
  before the instance's post-processing; the 27 shared twist/bend bones are not copied.
- Left (user, capture): a dark mesh stretched from the left hip to the knee, idle too (likely gear or a
  sling on human-only bones that keep the NPC's own pose); the player's weapon is not in the human's
  hands (the NPC's own rifle shows instead). Next: the parent list (`0x14181C1F0(res)`) to see which
  human-only bones hang where, and the NPC's own weapon off / ours attached to its weapon bones.

### 11.4 The "stretched leg" was the NPC's rifle; the human's hierarchy (2026-11-27) [live]

- **Parent list:** `0x14181C1F0(res)` returns `*(res+0x60)+0x80`, a `{int16 *data; u32 count}` with
  one parent per bone (-1 for the root).
- **Human tree:**
  - `L/R_upperLeg_bend01` hang from `C_pelvis` (siblings of the thigh), as do `L/R_upperArm_bend01`
    from the shoulder and `C_neck_bend01` from `C_spine_04`. The twist and expand bones hang from
    the bend bone.
  - The game itself gives each bend bone its main bone's rotation after our write: they were equal
    in the retargeted pose, so copying them ourselves changed nothing. Tried and reverted.
  - `*_driver*` bones keep an identity rotation even natively (rigid on their parent), and the
    `*_pilot` chain is independent even natively. Neither is the cause.
- **Method, now the way to find such faults:** dump the instance's rotations (`+0x1420`) and
  translations (`+0x1410`) natively and retargeted, build model space with the parent list
  (`world = parent * local`, quaternions w first), and compare each helper bone's offset in its
  owner bone's frame between the two. Every twist, bend and expand bone matched (median 0 m).
  Only the weapon bones were off, `C_weaponAttachmentWorld` by 0.8 m.
- **Cause:** `C_weaponMain` (under `C_spine_04`) is shared by name. It took the Na'vi's rotation
  but kept the NPC's translation, so the NPC's rifle hung from the hip to the opposite knee.
- **Fix:** the weapon bones (`C_weaponMain`, `C_weaponAttachmentChest`, `L/R_handWeapon`,
  `L/R_weaponAttachmentHand`) take the source's translations too, times the test's scale (0.72).
  The capture afterwards shows clean legs.

### 11.5 World-space retarget, roots, climbing (2026-11-28) [live]

- **World-space retarget (mode 2, the default).**
  - Each paired human bone takes the Na'vi bone's model-space rotation, times a rest correction.
    The correction turns the human bone's main child offset onto the Na'vi's: spine over legs, neck
    over shoulders, middle finger over the hand.
  - Unpaired human bones keep their own local rotation under the retargeted parent.
  - The plain local copy (mode 0) left the skeletons' rest differences in: 25 degrees at the lower
    back, 15 at the shoulders, 100-130 at the thumbs, which hang from an extra base bone in the human.
- **Roots.**
  - The Na'vi's `C_pelvis` is a root, beside `Marker`. Na'vi parents: `-1 -1 1 1 1 1 -1 6 …`.
  - The human's pelvis hangs from `Marker`.
  - The Na'vi's `Marker` carries a varying yaw and offset (turns, root motion; 15 degrees in one
    sample), and it is drawn over the whole model.
  - So the human's `Marker` takes the Na'vi's rotation and its offset unscaled. The Na'vi's other
    roots get its marker in front when their world rotations are built.
  - Holding the human's marker at identity (tried) lost the turn while moving.
- **Pelvis translation.**
  - It is placed from the Na'vi's feet: `anchor + (pelvis - anchor) * legRatio`, with
    `anchor = (mean foot x, lowest foot y, mean foot z)` in the Na'vi's model space.
  - Scaling from the entity's origin (11.3) lifted the human only 62% as high as a climb lifts the
    Na'vi, so it sank into the ledge and was teleported up at the end.
- **Measured.**
  - Tool: `tools/live/pose_compare.py <human instance> <navi instance>` reads both poses in one console
    batch. Reads spread over several calls compared different moments while running.
  - Running: median bone direction difference 2-5 degrees.
  - Feet at the Na'vi's foot heights (0.18 against 0.19 m).
- **The skeleton is not what stretches the mesh.**
  - Follow on and retarget off, the user saw no stretch ("ça bouge bien").
  - Instance `+0x1470..+0x14A8` hold four more 411-entry arrays: masks, not a previous pose.

### 11.8 Chain IK retarget, and the polluted NPC (2026-11-29) [live]

- **Retarget (mode 5, default).** Trunk, clavicles and head: the source's model rotations times the rest
  correction, each re-aimed at its main child; the head is re-aimed by its up axis (`C_head_target` on
  `C_head_Target`). Arms and legs: a two-bone IK.
  - The end (hand or foot) goes to the source's end offset from its upper joint, scaled to the limb's
    length.
  - The middle joint bends in the source's plane.
  - The end keeps its own orientation.
  - Measured: ends within 1 mm, knee and elbow bends within 0.3 degrees of the Na'vi's.
- **An NPC's graph does not rewrite every bone each frame.** Values written into bones it does not
  animate (weapon bones moved or scaled, helper bones) **stay for good**.
  - An NPC used for many experiments kept a heading-dependent defect with every switch off, even with
    the retarget off. A fresh NPC had none.
  - **Always test on a fresh NPC:** `tools/live/console.sh < tools/live/human.txt` spawns one.
  - Many "it changes nothing" results of 2026-11-28/29 came from testing fixes on a polluted NPC.
- **Other findings that hold.**
  - The human's NPC aim and look vectors (`AimVector`, `LookAtVector`, world space) are held straight
    ahead.
  - Its server agent is placed on the drawn Na'vi; the server copy of our heading was off by tens of
    degrees.
  - The whole Na'vi is hidden. Body-only hiding left the braid and tail drawn.
  - Pose arrays store their lanes as (w,z,y,x) and (-,z,y,x).
  - The drawn matrices of an agent carry its entity scale (0.99). Normalise rows before turning them
    into rotations, or the result depends on the heading. This tripped the measurement tools, not the
    game code.

### 11.9 TODO (left on 2026-11-29)

1. **Collisions and teleports while sliding (and possibly climbing and jumping).**
   - The human does not follow our height or collisions during a slide; it is put back in place
     afterwards.
   - Its server agent is now placed with its movement pose (`PlaceAgent`), which held its height in
     one 20 s test (max gap 9 cm). The slide still fails.
   - Measure with `tools/live/climb_watch.py <human agent> <navi agent> <s>` during a slide.
   - The trace lines `retarget height: before/after update` show which step pulls it back: the
     server replication, the human's own movement, or its physics.
2. **Heading-dependent defect coming back on a followed NPC.**
   - First cause found: its NPC graph believed it ran (`MovementSpeed` 5.4 m/s) and played its own
     locomotion. It is now held at 0.
   - If the defect comes back, diff the anim variables of the followed NPC with a fresh one (the
     session's diff script: `vars_of` over `*(*(*(agent+0x1A8)+0x508)+0x18)`). `pickat <config> x y z`
     picks the fresh one.
   - The user is not convinced it is fixed.
3. **The player's weapon in the human's hands** (option A, the Na'vi's own weapon at human scale).
   - The weapon is a separate entity with its own skeleton (`W_Root_JNT`), attached to `R_handWeapon` or
     `L_handWeapon` (attach struct: bone index `+0x8`, left hand `+0xC`; `FUN_14405a7d0`,
     `FUN_14414dd60`).
   - Hiding the Na'vi hides it. Moving the Na'vi's drawn weapon-bone matrices did not move it.
   - While the human follows, the Na'vi's weapon bones are sent 100 m down (`gHideSourceWeapon`).
4. **Proper feature:**
   - replace the console test (`tools/live/human.txt`) with a player option;
   - remote players;
   - a must-pass check;
   - remove the test switches (`retarget switch/only/side/yaw/rebuild/noweapon/mode`) and the
     diagnostics (jump detector, height and pelvis traces).
