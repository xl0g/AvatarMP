# World control for the MP server: HUD, props, time/weather, population (static analysis)

Same build as `world.md` / `spawn.md` (image base `0x140000000`). Analysed on
`_external/re/afop_dump.exe` with capstone (no Ghidra). Names are ours. Nothing here has been run
in game. Tags: **[code]** = read in the disassembly, **[inferred]** = deduced, check in game.
Thread: **client** = main thread (the `RClient_Module::Update` hook `0x1435FC1F0`), **server** =
in-process server thread (the `WorldOwner::Tick` hook, realm 3).

Patterns: `?` masks rel32 of call/jmp. Patterns were made with `tools/re/sigmaker.py` on the dump;
re-check them on `afop.exe` before relying on them (as `world.md` did).

---

## 1. HUD

### 1a. What the HUD is made of

The HUD is UI-graph data (Snowdrop `muigraph`), not C++ widgets. The code exposes three knobs the
graphs read: **UI pieces** (per-element on/off, the same thing as the HUD options menu), the
**UI stack flags** (a screen pushed on the stack can carry `HideHUD`), and photo mode state.
No "SetHudVisible" function or string exists in this build; the strings `HideHUD`, `Stack Hide HUD`
are the stack flag below.

### 1b. UI pieces (per element) — recommended

`ups = *(void**)0x1496A28B8` (client UI-piece settings object) [code].

Piece ids come from the data enum **`Gfx_MovablePieceID`** (enum definition `0x1496F8A60`, returned
by `0x140646CC0`, created lazily on first use) [code].
Names are data; the ones the game itself looks up by string (so they exist) [code]:

| Name | Used by |
|---|---|
| `Compass`, `Enemies`, `IncomingDamage`, `NearbyDiscoveries`, `Tutorials`, `Healthbar`, `Energy`, `Stamina`, `Max_Healthbar`, `StatusEffects`, `IkranIndicator` | HUD options handler `0x1439ECD70` |
| `QuestTracker` | HUD options handler `0x1439ECFE0` |
| `PhotoMode` | "Is Photo Mode Available" (`0x143549DA0`) |

Other candidates seen next to them in `.rdata` (not checked as piece names): `LookAround`,
`Weapons`, `InteractAlternative`, `Dismount`, `WeaponWheel`, `FoodWheel`.

Name → index (pattern `48 89 74 24 10 57 48 83 EC 20 48 8B 01 48 8B F2 48 8B F9 FF 50 08`): a 0x10-byte value object `{ void* vt = 0x14582CD20; int idx; }`,
`EnumValue::SetByName(&obj, const char* name)` **`0x1431C5280`** (returns false, idx = 0x7FFFFFFF if
unknown) [code]. After use the game calls `0x1431CE330(0x140646CC0(), &obj)` and
`0x14312CD80(&obj)` (release); with a plain stack object it is enough to read `idx`.

Layout of `ups` [code, from the getters]:

| Off | Meaning |
|---|---|
| `+0xE0` | piece descriptors, 0x28 B each; `+0x24` byte = "user-configurable" |
| `+0xF0` | **game override array**, 2 B per piece: `[0]` value, `[1]` override active |
| `+0x108` | current settings profile index (0..2) |
| `*(ups + (profile+0xB)*16)` | user settings, 0x1C B per piece: `+0x14` int enabled, `+0x18` byte set |

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| `UIPieces::IsEnabled(ups, int* out, u32 idx, int profile /*-1 = current*/)`: override → user setting → 1 | `0x14064C830` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 41 8B E9 41 8B F0` | High [code] |
| **`UIPieces::SetOverride(ups, u32 idx, const u8 v[2] /*{value, active}*/)`** (VMProtect stub, callable) | `0x14069FB10` | no unique pattern (stub); resolve the `call` rel32 at `0x143FAE788` (= handler pattern below + 0x28) | High [code: callers] |
| `UIPieces::SetUserSetting(ups, u32 idx, const int* enabled)` (options menu) | `0x14069F780` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B F0 8B DA 48 8B F9 E8` | High [code] |
| Client handler of the replicated override (below): `v = enabled ? {1,0} : {0,1}`; `SetOverride` | `0x143FAE760` | `48 83 EC 28 80 7A 48 00` | High [code] |

So **hide a piece**: `u8 v[2] = {0, 1}; SetOverride(ups, idx, v);` **restore**: `{1, 0}` (override
off → user setting applies). Client main thread. The game only ever writes `{0,1}` / `{1,0}`.
`{1,1}` (force on) also works per `IsEnabled` [code].

Server-driven variant (per player, replicated) [code]: script node `UI:Override:SetUIPieceEnabled`
("UI/Set UI Piece Enabled (Game)", descriptor `0x1498694B0`, node vtable `0x145F448B8`, Execute
`0x1427997E0`) takes `(agent, piece, enabled)`, creates a replicated struct of type
`*(0x1499A1530)` (0x50 B, vtable `0x145FAC2B0`, ctor `0x142A40290`) on the agent's replication
component `agent+0x7A8` (`0x142A7BD90(rc, type)`), sets `+0x30` = piece (byte, dirty `+0x28`) and
`+0x48` = enabled (byte, dirty `+0x40`), and sends it with `0x142A7C5D0(rc, &{rc+0x2F8, rc+0x300},
msg)`. The owning client applies it through `0x143FAE760`. Since our client code runs in every
process anyway, the client-side `SetOverride` is simpler; use the replicated path only if a remote
authority must drive it without our client code.

### 1c. Whole HUD: the UI stack `HideHUD` flag

UI stack: `stk = *(void**)0x1499A6730 + 0x90` [code]. `stk+0x10` = entries (0x28 B each),
`stk+0x18` = u32 count; entry `+0x20` = u32 flags. Flag bits (enum string at `0x146210910`, bit =
position) [code]: `0 CursorMode, 1 HideWorld, 2 BForBack, 3 UIExclusive, 4 HideHUD (0x10),
5 BlockTabbing, 6 HideTabs, 7 InvalidateInput`.

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| `UIStack::AnyHasFlags(stk, u32 mask)` (any entry, top→bottom) | `0x142C1B040` | `8B 41 18 83 E8 01 78 1C` | High [code] |
| `UIStack::TopHasFlags(stk, u32 mask)` | `0x142C746C0` | `83 79 18 00 74 1B 8B 41` | High [code] |
| `IsHUDHiddenByStack()` = `AnyHasFlags(stk, 0x10)`; registered as agent-HUD condition 8 "Stack Hide HUD" (nameplates/health bars) | `0x143848810` | `48 83 EC 28 48 8B 0D 15 DF` (*fragile*, RIP disp) | High [code] |

UI-graph nodes "UI stack has flag" (vtables `0x146213560` → Top, `0x146213850` → Any; shared
Execute `0x1438CD350` calls node vfunc `+0x280` with `1 << flag`) [code]. The HUD graphs use these
to hide themselves when a menu/photo-mode screen with `HideHUD` is on the stack [inferred: the
graphs are data].

**Recommended whole-HUD toggle** [inferred]: MinHook `AnyHasFlags` and `TopHasFlags`; when our
`gHideHud` flag is set and `(mask & 0x10)`, return true; else call the original. Cheap, both are
leaf functions called from the client main thread, safe to flip every frame. It also hides
nameplates/health bars (condition 8). It does not touch pause menus, which keep working.

### 1d. Photo mode

- `Photo Mode/Set Photo Mode` (`RClient_SetPhotoModeNode`, node vtable `0x146139728`): Execute is
  an empty stub (`ret 0`) in this build [code]; photo mode is driven by UI graphs and the BClient
  photo-mode nodes.
- "In photo mode" per agent: `*(u8*)(*(clientAgent+0x1A0) + 0x13E) & 1` (read by
  `Photo Mode/Get Agent Is In Photo Mode`, Execute `0x143545180`) [code]. Set by
  `0x1445FFC50` (virtual, slot of vtable `0x1465720C0` at `0x146572310`), cleared in the ctor of
  that object `0x1445FE730` [code]; this is the camera/render side, not the HUD.
- "Photo mode available" = UI piece `PhotoMode` enabled (`0x143549DA0`) [code] → hiding piece
  `PhotoMode` disables entering photo mode (useful for MP).
- How photo mode hides the HUD: by its UI screen carrying `HideHUD` (§1c) [inferred]; no code
  path writes a dedicated HUD flag.

### 1e. Other leads (not followed)

- Render-pass switches `UI.Pass.Normal.Enable` … `UI.Pass.Blur2.Enable` (table at `0x148DBEA00`,
  0x20 B per pass: name, profile names, ids) — hides *all* UI including menus [inferred].
- `myIsUINotificationDisabled` / `myIsUINotificationForCompletionEnabled` (strings at
  `0x14629A4F0`) for toasts; `myHudSettings`; `IsHiddenOnQuestTracker` (per-objective).

**First experiment (HUD):** on the client main thread, resolve `Compass` and `QuestTracker` with
`SetByName`, log the indices, call `SetOverride(ups, idx, {0,1})` and see them vanish; then hook
`AnyHasFlags`/`TopHasFlags` and force `0x10` → whole HUD gone; open the map/pause menu to check
menus still work.

---

## 2. Spawning props / world objects at runtime (server)

### 2a. What the game uses

Non-NPC objects are **props**, spawned from a **`DynamicPropSpawnInfo`** asset
(`RShared:DynamicPropSpawnInfo`, `ASSETTYPE_DYNAMICPROPSPAWNINFO`, data folder `dynamicpropspawns`).
Script nodes [code]:

| Node | Descriptor | Node vtable | Execute |
|---|---|---|---|
| `Script:ScriptDynamicPropSpawn` ("Script/Prop/Spawn Dynamic Prop") | `0x149866870` | `0x145A2B490` | `0x140E90440` |
| `Script:ScriptDynamicPropSpawnSnappedToNavmeshNode` | `0x1498668D0` | `0x145A2B720` | `0x140E90E60` |
| `Script:ScriptDynamicPropDespawn` | `0x149866930` | `0x145A2B9B0` | `0x140E901C0` |
| `Script:ScriptPropDeferDespawnAllOwned` | `0x149866990` | `0x145A57EA8` | `0x14104CB50` |
| `Script:ScriptPropSpawn` (by `PropSpawnType` id → info via `0x141D57800`) | `0x149866810` | `0x145A57BB0` | `0x1410578C0` |

Others (not followed): `EntityTriggerReaction:SpawnProp`, `BT:SpawnDynamicPropNode`,
`Script:ScriptCollectableSpawn`, `Script:SpawnParticleEffect`, `Script:SpawnGraphObject`,
object-spawner system (`blue:ObjectSpawnerComponent`, harvestables/loot points,
`BClient_ObjectSpawnerSystem`), server debug command `ToggleSpawnedObjectsDisabled` (§5).

### 2b. The prop system and the spawn call

`propSys = *(void**)(world + 0x4A0)` (ctor `0x14145CDE0` in the server world init) [code]. Server
thread, server world `SW` (`world.md`), or the phase world of the target area.

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`PropSys::SpawnDynamic(propSys, const PropSpawnReq* req)` → `Prop*` (0x160 B) or 0** | `0x1415550E0` | `40 57 41 56 48 81 EC 88 02` | High [code] |
| `PropSys::Register(propSys, prop, req)` (called by the above; adds to owner list, replication) | `0x1415561E0` | `48 8B C4 48 81 EC 88 01 00 00 48` | High [code] |
| **`PropSys::Despawn(propSys, const PropDespawnReq* req)`** | `0x1414C43C0` | `40 55 56 57 41 56 48 8D AC 24 38` | High (what) [code] |
| `PropSys::SpawnMany(propSys, {PropSpawnReq* arr; u32 n})` (loop, stride 0x90) | `0x141555D20` | – | High [code] |
| `GetPropOwner(scriptCtxEntity)` (owner from a script entity's components) | `0x1414F2840` | `40 53 48 83 EC 20 48 8B 51 10 48 8B 42` | High [code] |

`PropSpawnReq` (0x90 B, as `Script:ScriptDynamicPropSpawn` builds it at `rbp-0x60`) [code]:

| Off | Type | Value |
|---|---|---|
| 0x00 | u64[2] | prop UID; node passes `{0,0}`; non-zero UIDs already present under the owner are refused |
| 0x10 | u32 | entity id; node passes `*(u32*)0x148DFB388` (= invalid → a new one is allocated) |
| 0x20 | float[3][4] | rotation rows (identity = `0x1457C4230/40/60`); must not be skewed (checked `0x14341BBE0`) |
| 0x50 | float[4] | position, w = 1 (checked for a valid world position and inside the world bounds) |
| 0x60 | 0x10 | zero |
| 0x70 | `PropSpawnInfo*` | the asset (must have `+0x54 != 0` = loaded) |
| 0x78 | `PropOwner*` | **required** (dereferenced: `+0x18` u64[2] owner UID, `+0x28` world, filled if 0) |
| 0x80 | u8 | 1 |
| 0x81 | u8 | node input pin 3 (bool, used in `Register` → `0x1410CA430`; candidate "snap/physics") |
| 0x88 | refcounted ptr or 0 | layer/phase handle from `*(world+0x208)->vfunc+0x18`; may be 0 [code: null-checked] |

Result: `Prop*`; `prop+0x28` = refcounted handle (`lock inc [h+8]`, release `0x143261190`) whose
`+0x18` is the prop UID; `prop+0xF8` = entity UID in the world registry
(`Registry::Find(*(world+0x178), uid)`, `world.md` §4). Failures are logged with the strings at
`0x145B81050…0x145B81300`.

`PropDespawnReq` (0x20 B, `Script:ScriptDynamicPropDespawn`) [code]: `+0x00` u64[2] prop UID
(`*(handle+0x18)`), `+0x10` `PropOwner*`, `+0x18` layer handle (or 0).

**Owner** [code + inferred]: a prop must belong to an owner (quest/script entity). The node takes it
from its script entity with `GetPropOwner` (component of type `0x148DCD2D8` → `comp+0xB8`, or a
refcounted object of type `0x148DD9128`). Owner fields used: `+0x18` u64[2] UID (key of the owner's
prop list, `0x14146F800(propSys, &uid)`), `+0x28` world. Options: (a) capture a long-lived owner in
game (hook `0x1414F2840` and keep the return of one that lives the whole session) [inferred];
(b) allocate our own zeroed 0x40-byte owner with a unique UID at `+0x18` and the world at `+0x28`
[inferred, untested: `+0x00..+0x17` are never read by the spawn path seen].

**Replication** [inferred]: `Register` puts the prop in the owner list, the world registry, and calls
`0x142E017D0(*(registryEntry+0x58), prop)`; the client side has
`RClient_InGameNetworkEventHandler::HandlePropSpawnEvent`, i.e. props reach clients by the normal
server → client path. Nothing extra to send.

### 2c. Catalogue of spawnable props (runtime)

`propDb = *(void**)(R + 0x58)` with `R = *(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8)` (same realm
object as the NPC config DB at `R+0x98`) [code: `0x141555521`, `0x141556816`]:

| Off | Meaning |
|---|---|
| `propDb+0x08` | `PropSpawnInfo**` array |
| `propDb+0x10` | u32 count |
| `info+0x08` | u64[2] UID (lookup key) |
| `info+0x28` | name, engine string (16 B; `byte info+0x37 != 0` → first qword is `char*`) |
| `info+0x54` | byte loaded/valid |

| Function | VA | Pattern |
|---|---|---|
| `PropDb::FindByUID(propDb, const u64 uid[2])` → `PropSpawnInfo*` | `0x141D57900` | `48 89 5C 24 08 48 89 7C 24 10 44 8B 49 10 33 C0 4C 8B D2 45 85 C9 74 2B` |
| `PropDb::FindAllByName(propDb, Vector<Info*>* out, const char* name)` | `0x141D57830` | `48 89 5C 24 10 48 89 6C 24 18 48 89 7C 24 20 41 56 48 83 EC 20 C7` |

Enumerate `propDb` on the server thread and print names (like `docs/re/npc_configs.txt`).

**First experiment (props):** in the `WorldOwner::Tick` hook dump `propDb` names/UIDs; pick a crate
or campfire; build a `PropSpawnReq` 3 m in front of the player with a fake owner (b) and call
`SpawnDynamic(*(SW+0x4A0), &req)`; log the result, `prop+0xF8`, check it appears on the client; then
`Despawn` with `{uid = *(*(prop+0x28)+0x18), owner}`. If the fake owner crashes, hook
`0x1414F2840` while a quest spawns a prop and reuse that owner.

---

### 2d. Why our spawn faulted: the prop's world is the thread's current world [code]

Static analysis of `afop_dump.exe`, 2026-11-25. Not yet checked live.

- `SpawnDynamic` makes the prop with `0x1408B4B50` (vtable **`0x1458E29F8`**, base ctor
  `0x141AC2940`); the world it passes is `propSys+0x50`, and `Register` fills `owner+0x28` from it
  when 0. So neither our owner nor the prop system lacks a world.
- The prop's `GetWorld` (`vf+0x108`, `0x140963100`) does not read the object: it returns
  **`TLS[+0x18]`**, the thread's current world (`*(*(TEB+0x58) + __tls_index*8) + 0x18`, the
  index from afop.exe's TLS directory). The game sets it around its own world code
  (`guest_disconnect.md`: `TLS[+0x18] = world … = 0`).
- The faulting `0x14097E8F0` is the prop's `vf+0xA0` (also slot `+0xA0` of vtable `0x145AA7F98`):
  it calls `vf+0x108` and reads `world+0xD0`, then `+0x178` deeper. Our console command runs after
  the server tick, where `TLS[+0x18]` is 0.
- Fix (branch `props-current-world`): `SpawnProp`/`DespawnProp` set `TLS[+0x18] = world` around the
  game calls and put the previous value back (`CurrentWorld` in `server_world.cpp`).
- Entities the server ticks later get the slot from the game; anything else we call on an entity
  outside the tick (agents too: their `vf+0x108` is a different function) may need the same.

## 3. Time of day and weather

Fully covered in `world.md` §1 (all [code]); summary for the MP server:

- **Server-authoritative, replicated to every client**: `clock = *(SW+0x2A0)`;
  `Clock::SetTime(clock, u32 realMs, bool freezeAfter, const int* mode /*0 = instant*/)`
  `0x141269760` (pattern `81 FA 00 5C 26 05 0F 87 EC`); `SetFrozen` = vfunc `+0x48`
  `(clock, bool, 0)`; read with vfunc `+0x10` (h/m/s) and `+0x64` (Dawn/Day/Dusk/Night). Pause =
  freeze; **time scale**: hook `Clock::Advance` `0x142839EF0` and scale `*(T+0x08)` (realm timer
  delta) or call it n times; there is also the server debug command `SetEnvironmentTimeMultiplier`
  (and `WorldTime`, `ResetWorldTime`, `SetEnvironmentPreset`, `GameSpeed`, `GlobalGameSpeed`; name
  table `0x145975130`, 226 entries; handlers not located, they are reached through the debug
  message dispatcher) [code: strings only].
- **Per client** (visual only): client clock override `*(CW+0x2A0)`: `+0xB0` enable, `+0xA8` raw
  time, `+0xB1` frozen (`world.md` §1b).
- **Weather (server, per area)**: `wm = *(SW+0x370)`; `area = WeatherMgr::FindArea(wm, pos)`
  `0x1414EF110`; `WeatherState::SetTarget(area+0x100, &stateId, durationMs, &changeType /*3 =
  immediate*/, 0, 0)` `0x140D737D0`; lock with `area+0x154 = 2`; state ids from `area+0x140`;
  presets with `SetEnvPresetAll(wm, preset, blendMs)` `0x1415511A0`. Clients follow by replication
  [inferred in `world.md`].

First experiment: `world.md` §1 "In-game checks".

---

## 4. Ambient population, wildlife and story activity (server)

### 4a. Ambient NPCs (villagers, ambient creatures linked to props)

`amb = *(void**)(*(void**)(world + 0x178) + 0xA0)` (`Registry` → ambient system, `world.md` §5).

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`Ambient::Disable(amb, int keepExisting, bool)`**: sends the replicated "ambient off" state, `amb+0x1D6 = 0`; with `keepExisting == 0` despawns every live ambient group (`amb+0x150`, 0x110 B each) | `0x140AD4660` | `48 8B C4 41 56 48 83 EC 60 48 89 58` | High [code] |
| **`Ambient::Enable(amb)`** (sets `amb+0x1D6 = 1`, replicated) | `0x140AD67C0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B D9 48 8B 49 28` | High [code] |

Evidence: `Script:DisableAmbientNPCSpawning` (Execute `0x140E90120`) =
`Ambient::Disable(amb, 0, 0)`; `Script:EnableAmbientNPCSpawning` (Execute `0x140E913B0`) =
`Ambient::Enable(amb)`; both find the world in the node context (type `0x148DBCDE8`). Quests call
Enable again, so for MP either call `Disable(amb, 0, 0)` once and re-check `amb+0x1D6` each tick
(call `Disable` again when it flips to 1), or hook `Ambient::Enable` to return immediately.

### 4b. Global AI spawning gate (all spawn records, wildlife included)

`-noaispawning` clears the byte `0x148DCE1D9` (default 1); the world-update step `0x1409E82D0`
(`*(world+0x360)`, a list of pending 0x70-byte spawn jobs) returns at once while it is 0
[code, `world.md` §5]. Writable at runtime [inferred]. **Caution**: it very likely also stalls
records created by our own `SpawnNpcAt` unless they use create mode 3 (immediate agent creation in
`SpawnNPC`, `spawn.md` §3a) — test with a remote player spawned after flipping it.

### 4c. Wildlife / population budgets, encounters, quests (leads, not resolved)

- Population manager (server, `DebugTypes.Server.NPC.PopulationManager`): budget categories
  `Animals, AnimalsAmbient, Plants, PlantsAmbient, RDA, Object, Planimals, PlanimalsAmbient, Tutorial,
  MaxEnemies, MaxEnemiesHarvestable, MaxObjects, MaxObjectsHarvestable` (string `0x1458DC6B0`),
  `myDensityBudgetOverrides`, `myPopulationManagerSettings`. Object not located in the world yet.
- Wildlife spawns go through the NPC spawn manager (`world+0x328`, `spawn.md`) from spawn zones
  (`VolumeModifier_SpawnZone`, reasons `DiscoverableSafeSpawn`/`UnconditionalSafeSpawn`). Practical
  per-region thinning [inferred]: hook `SpawnMgr::SpawnNPC` `0x140E56720` / `SpawnMgr::Submit`
  `0x140E56090` on the server thread and refuse requests whose position is in a "no wildlife"
  region or whose config is not on an allow-list (our own `SpawnNpcAt` calls pass a marker).
- Server debug commands (name table `0x145975130`): `DespawnAllNPCs`,
  `DespawnAllNPCsExceptPlayerMount`, `DebugSetAmbientNpcsEnabled`,
  `DebugSetAmbientNpcSpawningEnabled`, `ResetAmbientNPCs`, `DisableBeastMasterSpawning`,
  `NamedNPC_ToggleSpawnAll`, `ToggleSpawnedObjectsDisabled`, `HideAgentGlobally`; dispatcher not found.
- `Script:ToggleHighAltitudeCritterSpawning` ("Script/Player/Toggle High Altitude Critter Spawning",
  registered at `0x1410FFC1A` through the template `0x140F8FB40`; descriptor not resolved).
- Story: `-disable_dynamiccampaign` skips creating the dynamic campaign object `world+0x3E0`
  (ctor `0x14145C630`, 0xE8 B, vtable `0x145B7EFB8`) at world init [code]; it is a command-line
  switch (parsed `0x14103E1FB`), so add it to the launch arguments. Quest brain / encounter cortex
  (`QuestBrain`, `myEncounterCortex`, `BServer_EncounterOccurrenceFrequency`,
  `EncounterCortexRegionSettings`) not located. Their nodes `QuestBrain:RegisterEncounterStatic` /
  `ForceEncounterForLandmark` share an empty Execute `0x143014320` in this build.

**First experiment (population):** in the `WorldOwner::Tick` hook call `Ambient::Disable(amb, 0, 0)`
and log `amb+0x1D6` each second; then flip `*(u8*)0x148DCE1D9 = 0` near a herd and watch whether new
wildlife stops appearing (and whether our `SpawnNpcAt` still works); start the game once with
`-disable_dynamiccampaign` and note what quest activity disappears.

---

## 5. Thread summary

| Feature | Thread | Call / field |
|---|---|---|
| HUD pieces | client main | `SetOverride(*(0x1496A28B8), idx, {0,1})` |
| Whole HUD | client main | hook `0x142C1B040` / `0x142C746C0`, force mask `0x10` |
| Props | server | `SpawnDynamic(*(SW+0x4A0), &req)` / `Despawn` |
| Time | server | `SetTime` / `SetFrozen` on `*(SW+0x2A0)` |
| Weather | server | `SetTarget(FindArea(*(SW+0x370), pos)+0x100, …)` |
| Ambient | server | `Ambient::Disable/Enable` on `*(*(SW+0x178)+0xA0)` |
