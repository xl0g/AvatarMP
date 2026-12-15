# Kingdoms Connected (KCDC) study: what AvatarMP should take from it

Status: study, 2026-12-15. **Implemented 2026-12-15: P0, P1, P2, P3 and the architecture item "one
stream, one clock per body", with the movement state on the `Player` object (`RemoteMovement`, with
`Reset()`); see `docs/design/sync.md`. Not measured live yet.** Read-only on both trees. **No KCDC code is copied into AvatarMP.** The
mechanisms are described, and their reasons quoted where KCDC's comments give them. AvatarMP
re-implements them in its own terms.

Sources:

- **KCDC**: `/home/x0g/Downloads/mod-main`, referred to as `K:`. Its code paths are relative to `K:code/`.
- **AvatarMP**: `~/Documents/AvatarMP-review`, referred to as `A:`. Its code paths are relative to `A:code/`.
- **Framework**: `A:_external/framework/code/framework/src`, referred to as `F:`.

Version note: KCDC pins Framework **41.4.0** (`K:cmake/FrameworkPin.cmake:36`). AvatarMP is on
44.1.1. Every Framework file quoted here was read in the 44.1.1 tree. The parts KCDC relies on are
`SnapshotBuffer`, `NetworkEntity`'s two channels, rate bands and the nametag widget. Re-check them
against the 41.4 tag before treating a detail as identical.

Tags used below: **[code]** = read in the source; **[inferred]** = deduced, not measured;
**[measure]** = what a test session has to show before the point is accepted.

---

## 0. Key findings

| # | Finding | Where |
|---|---|---|
| 1 | KCDC presents a remote player from **one stream and one clock**. The owner's pose and input travel together on the Framework transform channel, ~20 bytes quantized, at 30/20/10 Hz by distance. They are pushed into one `SnapshotBuffer` stamped with `GetLastTransformTime()`, and sampled once a frame at the buffer's slewed `RenderTime`. The sampled pose then drives three things: the body's native input, a correction velocity, and the facing. | K:shared/features/player/player_entity.h:596-668, K:client/src/features/player/player.cpp:267-326, 1081-1098 |
| 2 | AvatarMP shows a remote player through **five resampling stages and three clocks**. (a) The owner sends its movement block 20 Hz over an RPC (`AnimationState` part 2), on its own clock. (b) The receiving client hands the *latest* block to its in-process server agent every server tick (~30 Hz), without sampling. (c) The heading comes from a *different* stream, the Framework transform buffer, which sits 100 ms behind. (d) The game's in-process replication collects the record every ~100 ms. (e) The game's own `RemotePose` ring plays it ~300 ms deep on the observer. Varying content age is what produces the speed pulses. AvatarMP's own RE notes this, and fixed it for riding (`SampleValues`) but not for on foot. | A:client/src/game/guest_movement.cpp:1302-1354, A:client/src/game/player_clone.cpp:1918-1931, A:docs/re/native/replication.md §2.1-2.3 |
| 3 | AvatarMP sends every high-rate movement and animation message as `UnreliableSequenced` on **one ordering channel** (`Channel::Presentation`). Arrows and shots go out `ReliableOrdered` on that **same** channel, in both directions, and the server relays every player's messages on it. In RakNet's reliability layer, a sequenced packet whose ordering index is ahead of a missing reliable-ordered packet waits in the ordering heap (head-of-line blocking). Older sequence numbers on a channel are dropped across all players and parts. **Likely cause of bursts and teleports under loss.** | A:client/src/core/application.cpp:701-730, A:server/src/features/player/player_module.cpp:135-139, F:networking/channels.h:21-29; RakNet `ReliabilityLayer.cpp:1238-1366` (reference source, MafiaNet derives from it; verify in MafiaNet) |
| 4 | **Nametags.** KCDC projects the **neck bone of the body actually drawn**, read live inside the ImGui callback, plus 0.5 m. It runs on the game thread after the native frame, with the render camera. It has occlusion rays (budget 16 per frame, valid 0.25 s), fades, light-dependent reach, scaling, a voice icon and health from the replicated soul. AvatarMP projects the **Framework transform sample** at a fixed 3.2 m above it, captured one frame earlier. That sample is ~100 ms behind the owner, while the drawn replica `r0` is ~300-400 ms behind, so the tag *leads* the body by 1-2 m when running. | K:client/src/features/player/player_nametags.cpp:90-112, 265-310; A:client/src/core/application.cpp:895, 1332-1350 |
| 5 | **"Markers at ~2 FPS".** `UI.marker` takes a fixed world position. The CTF script re-sends the carried flag's marker once a second (`markersTick` every other 500 ms tick). KCDC never polls a position from a script: anything that follows a body is resolved per frame on the client from the drawn body. | A:resources/examples/ctf/server/main.js:233-236, 250-254; A:client/src/features/script_ui/script_ui.cpp:223-233, 403-418 |
| 6 | **"Attach props re-spawn every frame".** AvatarMP re-creates a carried prop, as a despawn plus a spawn, whenever its bone pose moved 0.15 m or turned 0.10, at most every 100 ms. KCDC binds a mesh to a **bone socket on the character** once (`CA_BONE` attachment plus `CCGFAttachment`), so the engine carries it. It is applied once per state revision and never re-placed. | A:client/src/features/world/world_service.cpp:40-90, 130-137; K:client/src/features/animation/animation_service.cpp:522-575 |
| 7 | **"Messages loop".** KCDC messages are client-local *events* handed to the native HUD queue. Every server-authored state is fenced against stale owner echoes (`ServerField`, `stateEpoch`, revisions). AvatarMP has no fence. Two loop shapes fit the code: (a) health-derived death detection flips when a stale "dead" report arrives after a server respawn heal, so `playerDeath` → `"You died"` → respawn → again; (b) zone membership without hysteresis, checked every 200 ms on raw positions, so `zoneLeave`/`zoneEnter` oscillate at an edge and `"Back to the arena"` repeats. **[measure]** which one, from the server log. | A:server/src/features/script_api/script_api.cpp:1341-1374, 1411-1443 |
| 8 | KCDC's remote body is a **real native player** (`C_Player` on a channel id ≥ 0x8000). Its local-player side effects are contained by hooks. It is driven by the owner's **input**, replayed through its own input handlers, plus a **position correction** injected into its own movement pass (`ForceMovement`). That keeps the engine animating gait, tags and blends natively and never fighting a teleport. AvatarMP's native agent fed the owner's **movement block** through the receiver is the same idea at the state level. Its weak point is not the body type, it is the uneven feed (finding 2) and the second interpolator it then passes through. | K:client/src/features/player/native_player_module.h:52-93, .cpp:787-833 |

Plan headline (§12): fix the transport (separate channels, no sequenced-behind-reliable), then
make on-foot use a fixed-delay sample on the owner's clock with one clock end to end, as riding
already does. After that, anchor every overlay (tags, markers, props) to the drawn replica `r0`'s
bones at draw time. Replace prop respawns with a native bone attachment. Fence server-authored state
against stale owner reports, and give zones hysteresis.

---

## 1. Architecture, side by side

| Aspect | KCDC | AvatarMP | Adopt? (impact, cost) |
|---|---|---|---|
| **Process and modules** | One client DLL (`KCDCClient`), one server, a launcher. Everything is restarted on update. | Core `AvatarMPClient.dll` plus hot-reloaded `AvatarMPGame.dll` (`game/`), a Linux server, a launcher and a proxy. Hot reload loses the replica-to-player mapping (A:CLAUDE.md). | Keep the hot reload; it is AvatarMP's iteration advantage. Adopt KCDC's rule that state lives on objects (below), so a reload has less module-static state to lose. |
| **Where the mod ticks** | Everything on the **game thread**, right after the native frame: hook `CCryAction::PostUpdate`, call the original, then `app->Update()` (K:client/src/core/boot/engine.cpp:17-30). Network pump, replica callbacks, `Human::Frame`, nametags, spawner: one thread, one order. | `Application::Update` runs from the **present hook** on the presenting thread (A:client/src/core/hooks/swap_chain.cpp:328-356). That thread pumps the network, runs `SyncPlayers` and reads the local player cross-thread. `PlayerService::Update` and the character drive run on the game's **server thread** (WorldOwner tick, ~30 Hz). Capture runs on the client animation thread. Three threads meet through mutexed globals in `game/`. | **High impact.** It cannot all be one thread (the in-process server is its own thread). Still, define one "client presentation tick" on the game's client thread for everything that reads the drawn world: overlays, the bone reads for tags and props, the local capture. Keep the network pump where it is, but hand data over in queues stamped with the owner's time. Cost: medium. |
| **Feature layout and roles** | Feature folders with the Framework's five roles: Entity `Human : HumanEntity`, services owned by `Application` with `Update()`/`Reset()` swept in `core/feature_registry.cpp`, bindings `*_scripting`, thin hooks, native overrides. `LocalEvents` is the one dispatcher for local-player events (K:AGENTS.md "Local events"). | Started for players (`features/player/`, `PlayerService` owned by the Application, A:docs/design/remote_players_v2.md). Most behaviour still lives in `game/*.cpp` as anonymous-namespace globals (`gRemote`, `gLookMutex` maps, `gPlacedAt`, `static` locals inside functions such as `player_clone.cpp:1797-1865`). | **High** for stability: per-object state, cleared in `Reset()`, survives reconnects and reloads predictably. Cost: high, do it incrementally per feature. |
| **Entity model** | One `HumanEntity` holds everything a body is. Owner-written reliable delta fields, `ServerField`s (verdicts the owner never echoes), a quantized transform tier carrying pose and input, a pose incarnation fenced against the soul's, and `transformReady` gating the spawn (K:shared/features/player/player_entity.h). | `PlayerEntity`: owner fields (crouch, jumps, weapon, mount, health, form, humanLook), `look` as a server field, the **default** raw transform (40 B). Movement, animation variables and extra blocks travel **outside** the entity as RPC parts 0-3. | **High.** Put the movement sample and its timestamp on the transform tier (one clock, per-entity ordering, rate bands, interest culling for free), or at least on per-entity ordering channels. |
| **Hooks and SDK** | `sdk/` types with `static_assert` layouts. Calls go through `hook::this_call`/`hook::call` (no cast function pointers). All patterns live in `SDK::gPatterns` (a 2,900-line `patterns.h`) and fail at load. Rules 1-10 of K:AGENTS.md: no loose offsets, no forward-declared engine types, state on objects. | Raw RVAs and offsets at call sites (`kGetBlockRva = 0x94D500`, `agent + 0xBC8`, `tp + 0xC8`) behind `__try`, a few `FindPattern`s, `tools/re/port.py` for game updates. | **Medium-high** for update survival. Start a typed `sdk/` for the 10 most-touched objects (agent, movement component, state container, block descriptor, teleport controller). Cost: medium, incremental. |
| **Scripting** | Generated `scripting-api/*.d.ts` (server 10k lines, client 5.9k). Events are documented at registration (strings inside `player_scripting.cpp`). Scripts express *state* (`playAnimation` is state, streams to late joiners). | `script_api.cpp` with JS resources, documented in `docs/design/scripting_api.md`. `UI.*` are fire-and-forget commands. | Medium: make the API state-shaped where late joiners matter (markers on entities, attachments, animations). |
| **UI stack** | Native Flash HUD for messages (`ui_hud_notifications`), native action hints, ImGui for nametags (one pass), CEF for web panels. | ImGui for everything in game (toasts, center, markers, nametags), CEF for panels. | Low-medium: keep ImGui, but adopt KCDC's pass discipline (§5). |
| **Testing and QA** | `KCDCTests`, one executable, 127 files under `code/tests` (policies such as `JudgeItemCarryReport` are unit-tested). Agent-led QA with reserved slots, a test intent per client, `KCDC_AGENT_TESTING` builds (K:AGENTS.md §11, "Agent-led game tests"). | `core/checks.h` observer checks, `scripts/test_session.sh` phases with `MUST_PASS`, recordings replay. | AvatarMP's observer checks are stronger for sync. Adopt unit tests for **pure policies** (snap/correction maths, zone hysteresis, fences), as KCDC tests `CorrectionSpeedLimit` and `locomotion_ut`. Cost: low. |
| **Docs and agents** | `AGENTS.md` (718 lines) of non-negotiable rules with *why*. Feature docs per system. Comments explain the reason for every constant. | CLAUDE.md, rich RE docs with [code]/[live] tags. | Copy the *style* of constant comments (each constant says what was measured). |
| **Build and release** | Prebuilt Framework SDK pin with a SHA-256, one canonical build script. | Container build, SDK pin. | Already aligned. |

Ranked by impact on quality and stability: (1) one clock and one stream per body, on the transform
tier; (2) a single presentation tick on the client thread for everything that reads the drawn
world; (3) state on objects with `Reset()`; (4) a typed SDK for the hot objects; (5) unit-tested
policies.

---

## 2. KCDC player replication, end to end

### 2.1 The shared entity `HumanEntity` (K:shared/features/player/player_entity.h)

Two Framework channels (F:networking/replication/network_entity.cpp:335-401):

- **Transform tier** (`SerializeTransform`, channel 0). Unreliable, written every serialize tick,
  deduplicated by memcmp, ordered **per entity** by the sender timestamp
  (`sentAt >= _lastTransformTime`, network_entity.cpp:418-433). An idle body is refreshed every
  500 ms for 2 s, then every 5 s (network_entity.h:266-272).
- **State tier** (`SerializeFields`, channel 1). Reliable ordered, delta-coded by the
  VariableDeltaSerializer. A field is sent only when it changed; a fresh peer gets everything.

**Transform tier, field by field** (player_entity.h:596-668; bits on the wire):

| Field | Encoding | Bits | Why (KCDC comment) |
|---|---|---|---|
| epoch | raw u8 prefix, added by the Framework | 8 | fences a ForceState against in-flight owner poses |
| `poseIncarnation` | low 4 bits, widened against `soul.incarnation` (`WidenIncarnation`, :683-687) | 4 | "a pose captured against the previous body can land after its replacement": drop it rather than snap the new body (:291-305) |
| `transformReady` | bool | 1 | remote spawn is held until a pose exists, "so the body appears where the player is rather than at the origin" (:278-282) |
| position x, y | `FloatBits` [-2048, 6144], 22 bits | 44 | 2 mm steps over the real level extent (:55-67) |
| position z | `FloatBits` [-256, 768], 19 bits | 19 | |
| velocity x, y | `SignedSteps` ±32 m/s, 11 bits | 22 | an exact zero, "a body at rest would read as creeping" with FloatBits (:689-707) |
| velocity z | `SignedSteps` ±64 m/s, 9 bits | 9 | "read only to extrapolate a few tens of ms" (:81-88) |
| yaw | `FloatBits` [-π, π], 12 bits | 12 | the base orientation is a pure Z rotation; 0.09° (:69-73) |
| `headLookReady` + look yaw 9 + pitch 8 | | 1 + 17 | "a unit vector has two degrees of freedom" (:75-79) |
| `inAir` | bool, debounced 0.2 s by the owner | 1 | keeps extrapolation from projecting a takeoff velocity through the descent (:349-355) |
| `input` (`PlayerInput::Serialize`, K:shared/features/player/player_input.h:91-123) | steering bit, then i8 moveX/moveY; run, sprint, crouch; jumps as a 3-bit wrapping count; inSaddle, then 3-bit sprint and slowdown press counts | 8 at rest, 24 moving (+6 in the saddle) | "Discrete inputs travel as wrapping counts rather than edges, because a count survives a dropped packet and an edge does not" (player_input.h:13-15) |
| ladder climb input | bit, then 8-bit signed steps | 1-9 | the blend coordinate of the climb fragment |
| sharpening | bit when idle | ≥1 | |

Total ≈ 145-165 bits ≈ **19-21 bytes per pose**, against AvatarMP's 40-byte raw transform plus
~150-byte block plus animation parts. A stale pose (wrong incarnation, or a bad read) is **rolled
back** to the previous values (`restoreStale`, :602-607), so a bad packet never moves the body.

**State tier**: soul (RPG state with revision and validity quarantine, :529-542), equipment as
item-class hex, wear, visor, fall sequence plus hit offset, appearance, disguise, bodyHidden,
stance, actions, hand item classes, ladder and battlement guids, combat revision and fields,
missile. **Server fields** (`ServerField`): the carried player, item and ground item, put-down, and
on the server stream only: station, dice, animation, face, progression, nametag
(:574-587). A `ServerField` is *absent from the owner's upstream on both ends*, so "the owner
cannot echo back a value the server has since changed" (F:networking/replication/network_entity.h:109-119).

**Streaming** (`kStreamRange = 250`, :284-289). The entity starts `alwaysVisible`
(K:server/src/core/server.cpp:197-203) and demotes itself to range streaming on its first real
pose (`OnDeserialized`, player_entity.h:512-516): "a client that never reports simply stays visible
rather than becoming a body nobody can see".

### 2.2 Rates, interest and server tick

- The server tick defaults to `tickInterval = 0.016667` (F:integrations/server/instance.h:199);
  KCDC does not override it (K:server/src/main.cpp). The client's serialize interval is set to the
  server's tick (F:integrations/client/instance.cpp:825-828), so **the owner serializes upstream at
  60 Hz**, deduplicated.
- Rate bands, transform tier only (K:server/src/core/interest_config.h:20-38). Default
  `{near 50 m, mid 150 m, mid 33 ms, far 50 ms}`. `HumanEntity`: **near 33 ms (30 Hz) inside 50 m,
  50 ms (20 Hz) to 150 m, 100 ms (10 Hz) beyond.** "Their poses are input replayed between samples,
  so they need no more than 30 Hz up close" (:29-34).
- Interest: XY ground plane, stream-out margin 25 m, look-ahead 1 s, rebuild every 100 ms. A budget
  of the **nearest 64 humans** per viewer: "The game itself budgets 70 fully simulated humans"
  (:29-35). NPCs: 48 ("A tester saw remote players slide on 256 and stop at 48", :43-51).
- The server does **no smoothing and no movement validation** of player poses. It is a relay. A
  teleport is an RPC to the owner (K:server/src/features/player/player_roster.cpp:150-167); the
  owner moves, and receivers see a jump past the buffer's warp threshold.

### 2.3 Owner capture, every game frame (`Human::CaptureLocalState`, K:client/src/features/player/player.cpp:482-652)

Called from `Human::Frame` (:336-350), from `PlayerService::Update`, from the session tick, from
`Application::PostUpdate`, after the native frame. It samples:

1. Position and rotation from the local player entity, rejected if not finite (:556-562).
2. Velocity: first the commanded `GetMovementVelocity` (:564-572), then **overwritten** by the
   physics living status `vel − velGround`, clamped to the wire range (:626-632). That is the
   travel over the ground, platform excluded.
3. Input: raw move axes from `C_PlayerInput` (+0x294) scaled to ±127. In orbit camera the actual
   walked vector is sent instead, "Sending the keys would have every copy strafe or back-pedal
   while it travels forward" (:587-601). run = run mode or analog, sprint. In the saddle: rider
   input toggles plus press counts, a new press detected by the stamp of its time (:609-620). Jump
   and slowdown counts come from the `PlayerService` hooks (:621-622).
4. `inAir = bFlying && timeFlying >= 0.2 s` (:633). "Physics reports flying on every step off a
   stair" (:121-123).
5. `transformReady = soul.valid`, `poseIncarnation = soul.incarnation` (:640-641).
6. Locomotion tags (local observation, not serialized), body actions, station, ladder (guid plus
   climb velocity), lean, combat, head look. The head look is the movement state eye direction,
   or the view camera forward when seated, riding or leaning, or the orbit's bounded head look
   (:740-773).
7. Equipment fingerprinted on equip events. Wear read every 1 s (`kWearCaptureMs`, :226, 534-537).

Nothing is sent from here. The Framework serializes the replica on its tick and dedups unchanged
bytes.

### 2.4 Receiver: `Human::OnDeserialized` (player.cpp:267-326)

On the network pump (game thread). It marks dirty flags for equipment, wear and appearance, notes
perks and hand classes. Then, **only** if `transformUpdated && transformReady && poseIncarnation ==
soul.incarnation`, it builds a `PoseSnapshot` {position, velocity, rotation, inAir, input,
fallSequence, lookPitch} and calls `_snapshots.Push(pose, GetLastTransformTime())` (:316-325).
`GetLastTransformTime()` is the sender's send time shifted to the local clock by RakNet. It is the
transform's own time, not `lastUpdateTime`, which "can advance on a state-only packet"
(F:networking/replication/network_entity.h:284-289).

### 2.5 Presentation, every frame (`Human::PresentRemoteState`, player.cpp:864-1358)

Order of operations:

1. **Correction ring shift** (:866-868): `_correctionSteps = {0, s0, s1, s2}`. The last three
   frames' steps are "in flight".
2. **Lifecycle gates** (:869-968): no valid soul → despawn. A new incarnation, owner or epoch →
   reset or rebuild. No entity → `RequestSpawn` (one ticket in flight, retry delay, :1360-1403). A
   gender change rebuilds on the other skeleton. A missing entity (level change) resets every
   latch and clears the buffer.
3. **Soul, outfit, wear, appearance, disguise, visibility, visor** reconciled against the native
   model (:972-1012). Each only when its dirty flag is set; weapons retried on an interval, "rather
   than re-dressed every frame" (:979-984).
4. **Who owns movement this frame** (:1014-1079): door interaction, station or dice, shared
   animation (`IsInSharedAnimation`, "asked of the body rather than remembered"), death, ragdoll
   (`limp`), body actions, seat. The riding history is cleared on dismount, *before* sampling,
   "A pose already sampled from that history would otherwise steer the dismounted body back
   towards the saddle" (:1067-1078).
5. **Sample** (:1081-1098): `drawn = PoseRenderTime(_snapshots)` (the buffer's slewed clock),
   `Sample(drawn, pose, &held)`. If the buffer is empty, use the live wire values. If `held`
   (before history, or past the extrapolation cap), `HoldLocomotion`: velocity 0, input released,
   tags cleared (K:client/src/common/replication/pose_snapshot.cpp:40-46). A body whose owner
   stopped reporting stands rather than walks on.
6. **Discrete events at the drawn time**. A jump starts "when the drawn pose reaches the one that
   counted it" (:1100-1110), pending at most 500 ms (`kJumpPendingMs`). A fall is replayed when the
   drawn pose's `fallSequence` changes, struck at the owner's hit offset from where *this* body
   stands, opening a 5 s recovery window (:1112-1122). Knockout comes from the soul (:1124-1142).
7. **Position correction** (:1198-1236). Only when nothing else owns the body:
   - error = sampled pose − entity position.
   - **Snap** if `|errXY| > 2.5 m` or `|errZ| > 3.0 m` (6.0 m airborne). These are
     CryEngine `CNetLerper::SSettings` values (:125-129). During fall recovery the XY snap becomes
     the buffer's `warpBase` (8 m).
   - Otherwise, on the ground: `lerpVelocity = (errXY − Σ in-flight steps) / max(0.1 s, dt / 0.4)`
     (:1223-1224). Speed-limited by `RemoteCorrectionSpeedLimit` (:838-862 →
     K:shared/game/locomotion_bands.h:92-105): headroom = `min(bandMax − travelSpeed, travelSpeed − bandMin)`
     of the gait's animated speed band, floor 0.5 m/s, ramping to 12 m/s
     (`kMaxLerpSpeed`) between 50% and 100% of the snap distance. "every metre per second of it is a
     metre per second the feet slide" (locomotion_bands.h:74-79). Below 2 cm and stopped: nothing
     (`kMinLerpDistance`).
   - Why the in-flight subtraction: "A correction step reaches the body frames after it is stored
     ... about four frames, whatever their length ... the error ran past the pose and circled it
     every ~0.6 s" (player.cpp:139-153).
   - `correction = lerpVelocity · dt`, stored as `_correctionSteps[0]` and handed to
     `NativePlayerModule::SetMovementCorrection` (:1278-1279).
8. **Facing** (:1237-1276): `SetBaseRotation(yaw)`, the *body* yaw from the pose, not the look
   ("fed as the base, that offset and that step went into the whole body"), then
   `SetViewRotation(yaw, pitch)`, then `SetCombatLook`. The entity is **never rotated directly**:
   the engine's turn blend arbitrates.
9. **Head look** (:1281-1340): only when the body is held (cart, saddle, seat, lean, looking aside
   past 0.26 rad, kept above 0.10 rad, hysteresis). The target is eased over 150 ms,
   "a head followed a quick turn in steps".
10. **Input replay** (`ApplyNetworkMovement`, :2477-2586). The axes are rotated from the owner's
    body frame into this body's current frame (:2494-2507), then `SetMovementInput`, `SetRunMode`,
    sprint state (enters the native transition without the hold delay, :2533-2541). Jump via
    `RequestJump` only while grounded and not already jumping (:2543-2558). **In the air**:
    `pe_action_set_velocity` = owner horizontal velocity plus catch-up `(gap / 0.25 s)` capped at
    +3 m/s. Takeoff vertical speed = max(owner, own). "Physics controls the fall and collisions;
    this path never sets the airborne position" (:2560-2584). In the saddle the axes go through the
    stick handlers plus `MountSteer`, and the rider press counts are replayed one per step
    (`ReplayRiderActions`, :2588-2627).

### 2.6 The native player module (K:client/src/features/player/native_player_module.{h,cpp})

- **Remote body = real `C_Player`** on channel id ≥ `kRemoteChannelBase = 0x8000`, "the engine's
  own 'who drives this actor' field". It is recorded at `Init` in lock-free sets, by address and
  entity id (h:52-93; cpp:158-190).
- **Containment**: every native that would treat the body as *the* local player (camera, HUD,
  action maps, save locks, script globals, NPC manager cache, combat local player, audio) is
  hooked. It decides by the body, or by a thread-local `RemoteScope` (h:96-120).
  `RemoteActionScope` makes `IsPlayerControlled` answer false so natives take the NPC branch.
- **Correction injection** (`SubmitCharacterMoveRequest`, cpp:787-833). After the original, for a
  `eCMT_Normal` request only (other types carry a jump), take this frame's stored step and call
  `IAnimatedCharacter::ForceMovement(QuatT{identity, (x, y, 0)})`. It "reaches physics in the same
  `pe_action_move`, collisions and ground state intact". The stride (travel speed) is computed from
  the input alone, so the correction never changes the gait choice. Translation only.
- **Combat filter** (cpp:835-878). A remote fighter is given its own camera manager holding the
  owner's look. The listener's own lock-on movement runs on a scratch request, because it
  "steered that by how the body really moved since its last pass -- on a copy, the correction's own
  step ... so the copy swung around its drawn pose".
- **Alignment solvers are disabled on copies** (cpp:878-): the owner already aligned, and it is
  replicated.

### 2.7 Ladders, seats, horses, falls

- Ladder: a held state `ladderGuid` (the level guid is the same on every machine) plus climb input
  on the transform tier. The receiver enters the engine's ladder action, so Mannequin picks the
  get-on, climb and get-off fragments (player_entity.h:360-380; player.cpp:1943-2025).
- Seat or saddle: the pose is ignored. In the saddle the replayed rider input steers the **horse
  copy**, which runs its own `SnapshotBuffer` with the **same config**. The rider and the horse are
  serialized by the same owner on the same tick, so both buffers carry the same sender timestamps.
  "a rider and the animal under it are the same pose a frame apart, and two clocks would let the
  body drift out of its own saddle" (K:client/src/common/replication/pose_snapshot.h:89-94).
- Ragdoll: positions are not stated while the ragdoll moves the body. After getting up, the gap is
  closed at ≤ 3 m/s for 5 s instead of snapped (player.cpp:155-165, 1189-1197).

---

## 3. `SnapshotBuffer` in depth (F:utils/snapshot_buffer.h)

| Part | Algorithm | Lines |
|---|---|---|
| Ring | 32 entries {snapshot, time}. `Push` ignores time 0 and any time ≤ newest (per-entity ordering). | :51-83, 191 |
| Jitter estimate | gap = t − prev. First gap sets `avg`. Then `jitter = mix(jitter, |gap − avg|, 0.1)` and `avg = mix(avg, gap, 0.1)`. | :61-68 |
| Warp | `dist(new, prev) > warpBase + warpPerSpeed · |prev.velocity|` → `Clear()`. Clear also resets the render clock, so the sampler latches the new pose. | :70-74, 145-151 |
| Effective delay | adaptive: `clamp(avg + 3·jitter, minDelay, maxDelay)`. Else `interpDelayMs`. | :157-163 |
| Presentation clock | starts at `now − delay` (not while that is ≤ 0). Then each call adds the elapsed wall time plus a correction toward the target, clamped to **±10% of elapsed**. It keeps fractional milliseconds. "Directly subtracting a new delay can reverse motion on a late packet, or jump forward as jitter decays." | :165-188 |
| Sample | empty → false. 1 entry → hold it. `rt ≤ oldest` → hold oldest. `rt ≥ newest` → `Extrapolate(newest, min(dt, maxExtrapolation))`, `held = dt ≥ cap`. Else `Blend` of the bracketing pair with `alpha = (rt − a) / (b − a)`. | :88-143 |
| Default policy | position mix, rotation slerp, velocity = displacement over the bracket. | :236-256 |

**KCDC's configuration** (`PoseBufferConfig`, K:client/src/common/replication/pose_snapshot.cpp:48-61):
`maxExtrapolationMs = 50` ("so a stop does not create a large position error"), `warpBase = 8`,
`warpPerSpeed = 4`. Everything else is default: **adaptive on, 50-200 ms**. The policy
(pose_snapshot.cpp:4-38) blends position, rotation and lookPitch, **interpolates the reported
velocity** ("Differentiating sparse positions would turn packet timing and corrections into movement
spikes"), and holds discrete fields (stance, inAir, input, fallSequence) at the older value until
alpha reaches 1. Extrapolation drops the vertical velocity in the air unless it is a physics
velocity. The one config is shared by players, horses, dogs, carts and NPCs (horse.h:460,
dog.h:314, cart.h:273, npc.h:444). Every event on a body (swings, jumps) is scheduled against the
same `PresentedPoseTime` (player.h:138).

**AvatarMP's configuration** (A:client/src/features/player/player.cpp:14-25): adaptive **off**,
100 ms fixed. The reason given is that idle refreshes (500 ms) grow the adaptive delay, which then
trails after a stop. That is a real effect of the adaptive mode: `avg` drifts toward 500 ms while
idle, the delay clamps at 200 ms, and the ±10% slew needs ~1.5 s to come back to ~50 ms. KCDC
accepts it, and it is masked by input replay plus a correction velocity, which keep the body
walking natively while the drawn pose catches up. **For AvatarMP a fixed delay is right**, as long
as one fixed delay is used *everywhere* (see §10).

---

## 4. Remote body type: native player vs AI actor

KCDC spawns `ActorClassNames::Player` with a channel id, a blank soul and properties per gender
(player.cpp:1376-1403). It deliberately does **not** set `bIsDummy`: the body registers with the
NPC manager as Player.lua registers every player, "a C_NPC record with the blank soul's empty
brain" (:1391-1395). The engine does not fight it because:

- **AI**: the brain is empty and alignment solvers are off on copies. Behaviour is the engine's own
  player code fed replicated input.
- **Physics**: a normal living entity. Corrections go through the movement pass (collisions kept).
  A snap uses `SetPos` only past the CNetLerper thresholds. Airborne velocity is set by
  `pe_action_set_velocity`. A station body is placed with `ENTITY_XFORM_IGNORE_PHYSICS`.
- **Animation graph**: Mannequin tags come out of the replayed input (pace, direction, stance).
  Crouch is set as a state through `SetCrouchRequested(want, false)`, because the key is a toggle.
  Ladder and seat are the engine's actions.
- **Containment**: §2.6.

**AFOP equivalent.** AvatarMP's character is a native player agent on the in-process server,
behind a fake `RServer_Client`. It is fed the owner's on-foot, riding or flying block through the
game's receiver, plus extra blocks 14 (look and aim point) and 82 (movement input)
(A:client/src/game/guest_movement.h:7-11, 89-97). That is KCDC's "real player body" at the
**state** level. The game's own movement context then moves the agent, and the game's own
replication shows it as replica `r0` on our client. Mapping:

| KCDC | AFOP equivalent today | Gap |
|---|---|---|
| input replay through native handlers | block 82 (movement input) plus block 9 values into the receiver | block 9 carries the *result* (position), so the agent is moved to the owner's position rather than walking there |
| correction velocity in the movement pass | none: the block position is the target, and `PlaceEntity` writes the entity every tick (player_clone.cpp:1918-1921) | entity writes on the server agent are fine. On the observer, `RemotePose` interpolates, so the visible smoothing is the native ring's |
| one presentation clock | three: owner block time (v4 `taken32`), Framework transform time, server collect time | §10 |
| snap thresholds 2.5 / 3 / 6 m | `DriveOnFoot` gap > 20 m → old path (Teleport via `CharacterSync`: far > 20 m for 750 ms) | no intermediate band. Between 2.5 and 20 m nothing closes the gap except the next block |

---

## 5. Nametags and overhead UI

### 5.1 KCDC (`NametagPass`, K:client/src/features/player/player_nametags.{h,cpp}, player_nametag_policy.h)

**When and where in the frame.** `CCryAction::PostUpdate` runs the native frame first, then
`app->Update()` (K:client/src/core/boot/engine.cpp:17-30). Inside it, the Framework's
`Instance::Update` order is: network pump → scripting → **ImGui `Wrapper::Update`, which runs the
widget queue** → web → `PostUpdate` (F:integrations/client/instance.cpp:529-563). The session state
pushes the nametag widget during `PostUpdate` (K:client/src/core/states/session_connected.cpp:44-60),
so it runs in the next frame's `Wrapper::Update`. That is **after that frame's native update and
animation, before the next `Human::Frame`**: "Read the pose and project it there, not after placing
next tick's bodies against this tick's camera/pose". The tag therefore reads the bone pose that is
about to be rendered, with that frame's render camera. That is why it never lags.

**Pipeline per frame** (`Render`, cpp:115-163):

1. `Begin` (:188-243). The tag toggle is on. No tags while the scoreboard (Flash) is shown, because
   it would show through. `DisplaySize > 0`. Background draw list. Font `NotoSerif-Bold`. Camera
   = `view->GetRenderCamera()->GetPosition()`. Layout from `LightDrawDistance`.
2. **Light-driven reach** (policy.h:32-76; cpp:245-263): 25 m in daylight, 5 m at night, ramped
   over dawn (05-07 h) and dusk (18-21 h) of the world clock (or the faked hour), eased at 1
   span/s. `fadeStart = 0.7 · reach`.
3. **Pre-cull on the replicated position** (no engine call): distance² ≥ (reach + 4 m slack)² →
   reset the fade. The slack "Covers the gap between the replicated position the pre-cull runs on
   and the interpolated body" (policy.h:100-101). Own player skipped (cpp:133). A crouched
   ("concealed") body: once faded out it costs a flag read; "a name floating over a hedge gives
   away exactly what it hides" (h:75-80). Server-flagged NPCs share the buffer.
4. **Sort nearest first**: occlusion changes fastest there, and the rays are shortest.
5. **ResolveAnchor** (:265-310). Entity exists and is not hidden or invisible. **Distance measured
   again on the entity's actual position**. Alpha > 0. Character exists and
   `IsCharacterVisible()`. **Neck joint**: `GetJointIDByBoneID(BONEID_NECK)`, then
   `GetAbsJointByID` (model space) × `GetSlotWorldTM(0)`, finite (:90-112). "A guessed standing
   height can expose crouching players behind cover." Both the neck and neck + 0.5 m
   (`kNeckClearance`) must project with `IRenderer::ProjectToScreen`. Percent × display size gives
   screen space. No bone → no tag (no fallback height).
6. **Occlusion** (:322-334, 381-398). At most `kBudgetPerFrame = 16` rays, re-traced every 0.08 s
   per body, a clear answer valid for **0.25 s** (`kMaxAge`): "running out of budget can delay a
   tag appearing but can never keep one alive over a player who has stepped behind cover"
   (policy.h:78-110). The ray goes from the camera to a probe point pulled back by ¼ of the
   entity's smallest bound, "the same offset `CPlayerVisTable::DoVisibilityCheck` applies"
   (cpp:63-88). It skips four colliders: local entity, local skeleton, target entity, target
   skeleton.
7. **Fade**: `NameTagFadeStep(fade, visible, dt, 8/s)`. One alpha drives name, bar and voice: "The
   bar must never leave on its own: the bottom anchor reserves its height" (cpp:375-378).
8. **Style**: `fontSize = displayHeight · 0.0185` (20 px at 1080p, survives any resolution), bottom
   anchor, no backdrop, colour from the replicated `NametagState` (server-written, 0xAARRGGBB). A
   script note line (`Nametags.setLabel`) rides the same fade.
9. **Voice**: framework `IsSpeakerTalking(owner GUID)`, fade in 10/s and out 4/s, level from
   `GetSpeakerLevel`, waves = tier + 1 (cpp:359-373).
10. **Scale and lift** (F:external/imgui/widgets/nametag.h:218-240): scale `nearScale 1.35 →
    farScale 0.75` between `scaleStart = 3 m` and `scaleEnd = 25 m`. Pixel lift up to 20 px from
    8 m to the reach. KCDC overrides the widget's 50 m defaults so "a body five metres away draws
    at the same size at noon and at midnight" (cpp:37-45).
11. **Health**: `human->soul.HealthPercent()`, the owner-written reliable soul (no interpolation:
    it is a discrete value). Shown when `NametagState.components` has Health.
12. **Resolution, DSR, UI scale**: the Framework sets `DisplayFramebufferScale` from the back
    buffer each frame (F:external/imgui/wrapper.cpp:266-290). Sizes are fractions of the display
    height.

### 5.2 AvatarMP today

- Data: `_nametags` is filled in `SyncPlayers` with `shown.position`, the **Framework transform
  sample**, 100 ms fixed delay (A:client/src/core/application.cpp:856-860, 895).
- Draw: a widget pushed in `PostUpdate` (:983-1019) calls `DrawNametags` (:1332-1350), which
  projects `position + 3.2 m` with `Game::WorldToScreen`. That function copies the client view
  matrix at call time (A:client/src/game/camera.cpp:328-352). Culling: `depth > 80` and the widget's
  default `drawDistance 50` (so effectively 50 m by camera depth, not distance). Default style: no
  fade, occlusion, height scaling or bone.
- Thread: the present thread (`OnPresent` → `Update`). The drawn replica `r0` is animated by the
  game's client thread.
- Health: `player->health / maxHealth`, owner-written (or server-enforced) fields. OK.

**Why it "does not follow the character".** The body you see is `r0`, which runs behind
owner-time by ≈ block age (0-50 ms) + network + client tick (0-33 ms) + server collect (0-100 ms)
+ `RemotePose` depth (~300 ms, `N = 300/100 + 1 = 4` segments, A:docs/re/native/replication.md:106-113).
The tag runs at owner-time − 100 ms. At 5 m/s the tag is 1-1.5 m ahead. It also uses its own
interpolator, so it moves smoothly while the body pulses: they visibly disagree.

### 5.3 AvatarMP target design

1. **Anchor**: `Game::ReplicaOfPlayer(id)` → `Game::AgentBoneWorld(r0, "<head or neck bone>")`
   (both exist: A:client/src/game/player_clone.cpp:1418, A:client/src/game/retarget.cpp:3383; the
   world service already uses them for props). Add clearance plus `kNeckClearance`. No bone →
   **no tag**, as KCDC does. Fallback only for forms (creatures or aircraft): their root plus the
   form's height.
2. **Read at draw time**, inside the ImGui widget, not cached from `SyncPlayers`. Ideally, run the
   overlay on the game's client thread after the animation update. If the bone read must stay on
   the present thread, do the same read-at-draw with the camera matrix taken at the same point.
   **[measure]**: screen-space distance between the tag and the projected head bone, per frame, at a
   sprint (target < 2 px).
3. Pre-cull on the replicated position plus slack, sort nearest first, fade 8/s, distance alpha
   from a fixed reach (AFOP has no KCD-style darkness need; use 40-60 m), scale ramp in metres,
   `fontSize = displayHeight · k`.
4. Occlusion: only if an AFOP raycast is safe to call from that thread (RE item). Otherwise skip it.
   Never draw through a menu or full-screen UI.
5. Replicate a `NametagState` on `PlayerEntity` (`GetNametag()`, `ServerField`s), so scripts can set
   colour, text and components (team colours).
6. **Markers**: add an entity-relative form `UI.marker(id, {entity: playerId, bone?, offset?}, ...)`,
   resolved per frame from the drawn body like the tag. Scripts stop polling positions (CTF's
   `markersTick` goes away).

---

## 6. Carrying and attaching

**KCDC.**

- **Bodies and items** (K:docs/item-carrying.md, K:docs/player-carrying.md): the carry is the game's
  own action. Replicated as **held state** on the carrier (`carriedNetworkId`, `carriedItemClass`,
  `carriedGroundItemNetworkId`, `carriedItemPuttingDown`, all `ServerField`s: a server verdict, so a
  late joiner sees it). The receiver **reconciles against what the engine is actually running**:
  "What the engine holds, not what was last asked of it" (player.cpp:2864-2866, 2939-2940).
  Re-asking is guarded: a grab is "an action that enters on the queue's next update; asking again
  before then would queue a second one" (1 s, :2913-2918). Item carry: retry every 3 s, at most 3
  attempts, "Every ask makes an item" (:2981-2990). It waits for `IsSettled()` on both bodies. A
  put-down replays the owner's clip. A dropped item is **adopted** by the ground-item replica, so
  "nothing vanishes and reappears".
- **Props held in animations** (K:client/src/features/animation/animation_service.cpp:522-575): a
  `CA_BONE` socket per prop slot, made once per character and rebound after
  (`GetInterfaceByName` / `CreateAttachment` / `SetJointName`). `SetAttRelativeDefault(offset)`,
  `CCGFAttachment::Create(LoadStatObj(model))`, `AddBinding`, then `OnObjectModified` on the render
  proxy so the cached render objects pick up the new mesh (:577-588). Applied in `Start` only when
  the request **revision** changes (:337-353). A first revision seen on stream-in is "not news" for
  one-shots (:300-307). **Zero per-frame work**: the skeleton carries the mesh.

**AvatarMP** (A:client/src/features/world/world_service.cpp:40-90, 130-137). `PlaceCarried` computes
the bone world pose every `Sync()`. The prop is *made again* (despawn plus spawn) when it moved
0.15 m or turned 0.10, at most every 100 ms, because "The game knows no move for a spawned prop".
The server also moves the prop entity when it is 0.25 m from the follow point (`FollowScriptedProp`,
A:server/src/features/script_api/script_api.cpp:1391-1398), so revisions churn too. Result: a
walking carrier re-spawns the flag about 10 times a second.

**Target.**

1. Short-term: never re-create on movement. Find the AFOP native setter for a spawned prop's
   transform (an entity world matrix write plus the render or physics update the game does for
   moving objects; RE item), and write it every presentation frame from the bone.
2. Proper: a native bone attachment. AFOP already draws weapons in remote agents' hands and gear on
   bones, so a "parent to bone" mechanism exists (RE: the weapon-in-hand attach path in
   `weapons.cpp` and the gear assembly). Bind once per carry revision, KCDC-style. The server stops
   following the prop while it is carried (attachment is state, not position).
3. **[measure]**: spawn and despawn count per second for a carried prop (target 0 while carried);
   bone-to-prop offset error per frame.

---

## 7. Gamemode UI messages

**KCDC**: `Hud::ShowNotification` and `ShowInfoText(message, durationMs, priority)` hand
localization keys to the game's own HUD queue (K:client/src/features/ui/ui_hud_notifications.h:8-55,
.cpp). The header says: "Nothing here is replicated: the HUD draws on this client alone, so a
message everyone should see is sent to everyone and shown by each". Messages are *events*. The
native queue owns duration and priority. Any state a message is derived from is fenced, so it cannot
re-fire from an echo: `ServerField`s never travel upstream, `stateEpoch` rejects pre-override
poses, and soul and combat revisions reject stale updates (player_entity.h:410-419, 529-542).

**AvatarMP**: `UI.centerMessage` replaces `gCenter`, and toasts stack up to 6
(A:client/src/features/script_ui/script_ui.cpp:183-197). The client is not looping by itself; a
loop means the server **sends repeatedly**. Candidates read in the code:

1. **Death flip-flop.** `playerDeath` is derived from owner-reported health crossing 0
   (script_api.cpp:1341-1374). After `Players.respawn` heals on the server, an in-flight report
   from before the respawn (still dead) flips Alive → Dead again. That fires `playerDeath`, then
   `"You died"`, then a respawn timer, and so on. Nothing fences the report against the server's
   respawn (KCDC: `stateEpoch` plus `ForceState`, or a revision).
2. **Zone oscillation.** Zones are evaluated every 200 ms on raw relayed positions, with no
   hysteresis or dwell (script_api.cpp:1411-1443). At an edge, the position jitter of
   finding 3 produces leave/enter pairs, so `"Back to the arena"` repeats
   (A:resources/examples/deathmatch-lite/server/main.js:161-167).

Fixes: (a) a **life epoch** on the player: the server bumps it on respawn or revive, the owner echoes
it, and the server ignores health reports with an old epoch. The Framework's
`ForceState`/`stateEpoch` already does this for forced fields: put health into
`SerializeForcedState` and let the epoch fence it. (b) zones: leave radius = enter radius + margin
(1-2 m), plus a minimum dwell (≥ 500 ms) before emitting. (c) an optional `id` on `centerMessage`
and `notify`, so a repeat with the same id refreshes rather than re-shows. **[measure]**: count of
`playerDeath` and `zoneLeave` per player per minute in a session log (expect ≤ real events).

---

## 8. Animals, NPCs and horses

All of them share `PoseBufferConfig` and the same sampling and hold semantics (§3). The horse
`SampleRenderPose` holds locomotion past the newest packet, "the owner has stopped reporting, so
nothing says the animal is still going" (K:client/src/features/horse/horse.cpp:871-900). Riderless
horses are placed only when they fall more than a snap distance behind. In between, the facing is
written **only when it changed** ("every write raises the entity's transform events"), and travel
comes from navigation. NPC bodies are delegated to a simulating client (Framework
`DelegationPolicy`) and streamed with a 48 budget.

AvatarMP's mounts: `DriveMounted` samples riding and flying blocks at a fixed 100 ms behind the
sender's time and interpolates rider, mount and angles (A:client/src/game/guest_movement.cpp:421-491,
1356-1394). This is **the right design**, and on foot should get the same.

---

## 9. Other networking points in KCDC that matter

- The pose is on the **transform tier**: unreliable, per-entity timestamp ordering, rate bands,
  interest-culled, idle refresh, the epoch fence and `IsPoseServerAuthored` / `WasPoseForced`
  (F:networking/replication/network_entity.h:360-372). Nothing high-rate travels as a broadcast RPC.
- Discrete edges (attacks, doors, ledge grabs) go through one **ordered presentation stream**
  (`PresentationModule`, K:client/src/core/presentation_module.h) carrying a revision fence
  (`combatRevision`), so "an attack cannot pass a door interaction which was accepted first".
- Server: 60 Hz tick, no pose smoothing, budgets by type.

---

## 10. AvatarMP pipeline: the measured shape and its gaps

```
OWNER (client thread)               SERVER (Linux)                 OBSERVER client
CaptureLocalMovement each frame ─┐
  (memcmp → new)                  │
SendAnimation 20 Hz (GetTick64) ──┼─ AnimationState parts 0..3 ─▶ relay to ALL (no interest),
  part2 block v4 + taken32        │   UnreliableSequenced,         same channel 6, sequenced
  Framework transform (raw) ──────┼─ ch0 transform ──────────────▶ Player::OnDeserialized → TransformSnapshotBuffer (100 ms)
  velocity = EMA of finite diff   │                                 ApplyRemoteMovement → latest + history (v4 time)
                                  │                                 [present thread] SyncPlayers → shown pose (heading, nametag)
                                  │                                 [server thread ~30 Hz] DriveOnFoot(latest, NOT sampled)
                                  │                                    + PlaceEntity(block pos, transform heading)
                                  │                                 in-process replication: collect ≤ every 100 ms
                                  │                                 RemotePose ring, depth ≈ 4 × 100 ms → r0 drawn
```

| KCDC mechanism | AvatarMP now | Gap / effect | File |
|---|---|---|---|
| one stream (pose + input), transform tier | pose on the transform tier, block and anim vars on RPC parts | two streams, two orderings, two clocks | application.cpp:664-733, 784-793 |
| per-entity ordering by timestamp | `UnreliableSequenced` on one channel for all players and parts, shared with `ReliableOrdered` shots and arrows | drops across players, **head-of-line stalls behind a lost reliable packet** → bursts and teleports | application.cpp:701-707, 730; player_module.cpp:139 |
| rate bands by distance, budget 64 | none; RPC to everyone, regardless of stream range | bandwidth grows N²; distant players cost the same | player_module.cpp:135-139 |
| owner physics velocity | EMA(0.3) of finite differences timed by `GetTickCount64` (15.6 ms steps) | velocity spikes feed extrapolation and the turn rate | application.cpp:784-793 |
| sample at a slewed clock, hold past newest | on foot: **latest block** each tick, re-handed while < 500 ms old | content age 0-50 ms + tick quantization → uneven segments in the native ring → speed pulses (the RE doc's own diagnosis) | guest_movement.cpp:377-412, 1302-1354 |
| one clock for body and heading | position from the block (no delay), heading from the transform buffer (100 ms behind) | heading lags the position; the turn rate is derived from the wrong time | player_clone.cpp:1918-1921, application.cpp:866-886 |
| CNetLerper snap 2.5/3/6 m and a correction band | > 20 m for 750 ms → teleport repair | nothing below 20 m; the visible correction is whatever the native ring does | character_sync.h:28-36 |
| warp clears the buffer | `Rebase` (8 m, 1 s measure); the block path refuses > 20 m | OK for replays | guest_movement.cpp:341-372 |
| overlays from the drawn body | tags and markers from the wire pose or script positions | §5 | |
| props bound to bones | re-spawned on movement | §6 | |
| server-field fences | `look` is a server field; health and life unfenced | §7 | |

**What an AFOP equivalent of KCDC is.**

- **(A) Recommended.** Keep the native agent and the game's replication. Make the feed what the
  native ring expects: one block per server tick, sampled at `now − D` on the **owner's** clock
  (v4 `taken32` plus offset, which already exists), with every field taken from the same sample
  (position and heading together), and the reset flag `+0x30` forced to 0 except on a real warp
  (A:docs/re/native/replication.md:144-149). This is KCDC's "one buffer, one clock", applied before
  the game's own interpolator, which plays the role of KCDC's presentation. Optionally (RE) shorten
  the native ring depth constant `0x148E25F68 = 300` for our replicas only, to cut ~200 ms of
  latency.
- **(B) KCDC-literal.** Drive `r0` on the client side from a `SnapshotBuffer` sample, plus
  correction forced into its locomotion. That fights `RemotePose` and the project's own rule ("never
  write the clone's state ourselves when a receiver exists", remote_players.md). Not recommended,
  except as a narrow **correction** term if (A) leaves a measurable residual error.

---

## 11. Thread and clock rules to adopt

1. Every pose sample carries the **sender's time** and is consumed at **one** presentation time
   per body per frame. Rider and mount share it (KCDC pose_snapshot.h:89-94).
2. Timestamps come from QPC (`PreciseMs`) or MafiaNet time, never `GetTickCount64`, for anything
   interpolated (AvatarMP already learnt this for riding, guest_movement.cpp:291-302).
3. Overlays read the drawn body at draw time, with the camera of that frame.
4. Held state plus reconcile against what the engine runs, with in-flight guards and attempt caps,
   never "re-apply every frame".
5. Server-authored values are fenced (`ServerField`, epoch, revision) against stale owner echoes.

---

## 12. Prioritized implementation plan for AvatarMP

Each step: what to change, the files, what to measure (observer side, in numbers, per CLAUDE.md),
and the risks. Every fixed bug gets a check plus a `MUST_PASS` phase.

### P0: Instrument first (0.5 day) — done (sync.md 5: `SyncProbe`, `sync stats`, `sync:` trace)

- Per frame, for each `r0`: position, and the owner's position at the same owner timestamp (from a
  replay with known ground truth: `rec play` *where it was made*). Derive the latency (lag that
  minimizes error), the RMS error after removing the lag, the speed variance over 1 s windows, and
  the snap count.
- Network: per channel, packets per second, out-of-order drops (sequenced), and stalls (time
  between arrivals > 150 ms) for part 2.
- Files: `core/checks.h`, the `game/relay_probe.cpp` style, `scripts/test_session.sh` (new
  `sync.onfoot` phase).
- Baseline numbers go in `tests/baseline/`.

### P1: Transport (1 day) — expected to remove bursts and teleports under loss — done (sync.md 3)

1. Move `AnimationState` parts 2 and 3 (movement) off `Channel::Presentation`. Use **Unreliable**
   (not sequenced): v4 already carries `taken32`, and `ApplyRemoteMovement` orders by time
   (guest_movement.cpp:1237-1248). Or use sequenced on a dedicated channel per part. Keep
   arrows and shots `ReliableOrdered` on their own channel. Files: `client/src/core/application.cpp:701-730`,
   `server/src/features/player/player_module.cpp:135-139`, `server/src/features/combat/combat_module.cpp`
   (its relays), `shared` channel constants (AvatarMP-side enum values above the Framework's 0-6).
2. Relay only to connections that have the sender streamed (use the replication viewer sets), not
   to everyone. Optional: distance rate limit (30/20/10 Hz like KCDC's bands).
3. **Measure**: P0 stalls and drops before and after, with `tc netem loss 2% delay 60ms jitter 20ms`
   on the server's interface (Linux), and a replay running.
4. Risk: low. Recordings must still replay (they store parts as relayed).

### P2: On foot on one clock, fixed delay (1-2 days) — the main smoothness fix — done (sync.md 1; riding and flying read the same feed)

1. `DriveOnFoot`: use a `SampleValues`-style fixed-delay sample (on the owner's time, `D` ≈ 100 ms)
   instead of `TakeValues`. Interpolate position (+0x48) and the on-foot angle and velocity fields
   (RE the on-foot block's heading and velocity fields; `0x68` is 8 bytes, check). Hold the other
   fields at the earlier sample. Hand **one new sample per server tick**. Never re-hand an identical
   block with a new time. Force `+0x30 = 0` except after a warp or rebase. Files:
   `client/src/game/guest_movement.cpp:377-491, 1302-1354`.
2. `PlaceEntity` heading: take it from the **same sample** (block heading), not from the Framework
   transform. Files: `client/src/game/player_clone.cpp:1918-1921`, `client/src/core/application.cpp:856-886`.
3. Hold past newest: when the history runs out (> D + 50 ms without a block), stop advancing and
   send a "stopped" sample (velocity 0), as `HoldLocomotion` does.
4. **Measure**: speed variance of `r0` over 1 s at a steady run (target: within ±5% of the owner's),
   RMS error after the lag, snaps 0/min. Compare against riding's numbers, which already use this.
5. Risk: medium. The on-foot receiver may react to the time header (the riding note shows
   back-and-forth when re-handing). Keep the switch (`TestSwitches`) for A/B.

### P3: Owner sample quality (0.5 day) — done (sync.md 2, 4; velocity from block displacement on QPC, no physics velocity reversed)

- Velocity from the game's locomotion or physics velocity (agent or movement component), not
  finite differences. If that is unavailable, use finite differences on QPC time over the block's
  own position. Files: `client/src/core/application.cpp:784-793`.
- Override `PlayerEntity::SerializeTransform` with quantized fields (positions `FloatBits` over the
  AFOP world bounds, ±30 km at 2-3 mm needs ~24-25 bits per axis; yaw 12 bits; velocity
  `SignedSteps`; a `transformReady` bit). It halves the transform and gives exact-zero rest.
  Files: `shared/features/player/player_entity.h`.
- **Measure**: velocity noise at rest (target exactly 0), bytes per second per player.

### P4: Nametags from the drawn body (1 day)

- §5.3: bone anchor on `r0`, read at draw time, fade, scale by display height, nearest-first,
  `NametagState` on the entity, a voice icon fade.
- Files: `client/src/core/application.cpp:895, 1332-1350` (move into `features/player/player_nametags.{h,cpp}`),
  `shared/features/player/player_entity.h` (`NametagState`, `GetNametag`).
- **Measure**: per-frame screen distance between the tag and the projected head bone (< 2 px at a
  sprint); tag present iff `r0` is drawn.
- Risk: reading bones off the client thread. Check `AgentBoneWorld`'s safety at the present point
  (the world service already does it from `Sync()`).

### P5: Entity-relative markers (0.5 day)

- `UI.marker(id, {entity, bone?, offset?}, opts)` resolved per frame client-side. The CTF and DM
  scripts use it for the carried flag. Remove `markersTick`.
- Files: `client/src/features/script_ui/script_ui.cpp:223-236, 403-418`, server
  `features/script_api` (argument shape), `resources/examples/ctf/server/main.js:106-111, 233-236`.
- **Measure**: marker refresh = frame rate; the marker stays on the carrier's bone (screen error < 3 px).

### P6: Props stay attached (RE 1-2 days, then 1 day)

- RE AFOP's bone attachment (the weapon-in-hand and gear paths) or a moving-prop transform setter.
  Bind once per attach revision. Never despawn or spawn while carried. The server stops
  `FollowScriptedProp` for attached props (it only keeps the carrier id and bone).
- Files: `client/src/features/world/world_service.cpp:40-137`,
  `server/src/features/script_api/script_api.cpp:1377-1403`.
- **Measure**: spawns per second of a carried prop = 0; offset error per frame.
- Risk: native attach lifetime on `r0` re-creation (respawn, stream out). Detach on `r0` loss,
  re-attach on the new one (KCDC `IsStillThere`, animation_service.cpp:289-293).

### P7: Fences and hysteresis (0.5 day)

- A life epoch for health reports (put health in `SerializeForcedState`, bump on
  respawn/heal/revive). Zone leave margin plus dwell. Message ids.
- Files: `shared/features/player/player_entity.h`, `server/src/features/security/server_player.cpp`,
  `server/src/features/script_api/script_api.cpp:1341-1443`, `client/src/features/script_ui/script_ui.cpp:183-197`.
- **Measure**: `playerDeath` per real death = 1; zone events at a jittery edge = 0 spurious per minute.
- Unit tests for the zone hysteresis and the epoch fence (pure functions).

### P8: Native latency trim (RE, optional, after P2)

- Lower the `RemotePose` target depth (`0x148E25F68 = 300`) or the on-foot descriptor's min send
  interval (`desc+0xC0`) for our records only. Today the observer runs ≈ 300-400 ms behind.
- **Measure**: P0 latency (target ≤ 200 ms total). Risk: high (game globals shared with the local
  player's own replication). Only behind a switch.

### P9: Architecture adoptions (ongoing)

1. One client presentation tick on the game's client thread for overlays and bone reads.
2. Feature state onto objects with `Reset()` (start with `guest_movement`'s `gRemote` → `Player`).
3. A typed `sdk/` for agent, movement component, state container, descriptor and teleport controller.
4. Unit tests for policies.

**Order and expected effect**: P0 → P1 (bursts and teleports under loss) → P2 + P3 (steady motion,
heading coherent) → P4 + P5 (overlays glued to bodies) → P6 (no prop respawns) → P7 (no message
loops). P8 and P9 after.
