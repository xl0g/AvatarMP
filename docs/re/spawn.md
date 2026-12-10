# Spawning, moving and despawning a character (static analysis)

Same build as `player.md` (`afop.exe` SHA-256 `98588da2…`), image base `0x140000000`. Patterns are
unique in the code section of both `afop.exe` and `afop_dump.exe`; `?` masks rel32/RIP-relative
displacements. Names are ours. Nothing here has been run in game yet: "confidence" is about what
the code does, the in-game checks say what to look at first.

## 0. The big picture (read first)

- **NPCs live in the local server, not in the client.** The single-player game runs a full Rogue
  server in-process (`RServer_*`). The spawn manager, the NPC config database and the agent factory
  are server objects. The client (`RClient`) only sees replicas. So a remote player's character
  should be spawned **on the server world**, and the client replica appears by the normal
  replication.
- **The server runs on its own thread.** `RServer_Module` is ticked by the module manager on the
  main thread, but its update (`0x140986FC0`, vtable slot 18) only sets a "run" flag
  (`[[mod+0x88]+0x80] = 1`). The real loop is a thread object (0x90 bytes, vtable `0x1458E2510`,
  created in `RServer_Module` init at `0x140981B37`) whose `Run` (`0x1409CF920`) sets the TLS realm
  byte to 3 and calls `WorldOwner::Tick` (`0x141153B20`) in a loop. **Every call below must run on
  that server thread** (hook `WorldOwner::Tick`), not on the main/render thread.
- **Realm.** Many functions pick a per-realm singleton with
  `realm = *(u8*)(TlsSlots[*(u32*)0x149C48740] + 0x3E0)` (gs:[0x58] array): `realm == 3` → server
  (`*(void**)0x1498ADBC0`), otherwise client (`*(void**)0x1498ADBB8`). The module wrappers set this
  byte for the thread that runs them. Code running inside the `WorldOwner::Tick` hook is already in
  realm 3; code on the main thread is not.
- Spawning is the game's own NPC pipeline: **request (0x60 B) → spawn record (0x238 B, persistent)
  → agent entity**. The record is created synchronously; the agent is created either immediately
  (see `+0x44 = 3` below) or later by the record's state machine.
- The game also has real co-op remote players (`RServer_Client::AddClientAgentToWorld`
  `0x1408FB510`, `IsRemotePlayer`, "Remote Player Server Basic"). Faking a whole client connection is
  much more work; not pursued, but it is the path to a character that is *exactly* a player.

## 1. Getting the server world and its spawn manager

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `RServer_Module*` global | `0x1496A17A0` | written at `0x14008087F` (`48 89 35 ? ? ? ?`) right after `RServer_Module` ctor `0x1408B1FD0` | High |
| `GetWorldOwner()` = `mod ? mod+0x90 : 0` | `0x14094F460` | `48 8B 05 ? ? ? ? 48 85 C0 74 08 48 8B 80 90 00` | High |
| `GetRogueServer()` = `GetWorldOwner()+0x48` | `0x14106EA10` | `48 83 EC 28 E8 ? ? ? ? 48 85 C0 74 09 48 8B 40 48` | High |
| `WorldOwner::Tick(worldOwner)` (server thread) | `0x141153B20` | `48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8D 4C` | Medium-high |
| Server thread `Run` | `0x1409CF920` | `40 53 55 56 57 41 56 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48` | High |
| Spawn manager ctor (0x1F8 B) `(mem, world)` | `0x140DBC7F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B EA 48 8B D9 E8 ? ? ? ? 33` | High |

```cpp
void* mod   = *(void**)0x1496A17A0;            // RServer_Module (vtable 0x1458E2530, "Rogue.Server")
void* owner = *(void**)((char*)mod + 0x90);     // WorldOwner, 0x1A8 B (ctor 0x140FD8440: "WorldOwner", "serverfpslimit")
void* rs    = *(void**)((char*)owner + 0x48);   // RogueServer, 0x1568 B (ctor 0x1408B0A80, "RogueServer")
void* world = *(void**)((char*)rs + 0x10);      // main server world, 0x6D0 B (ctor 0x140FD95A0, vtable 0x145A4A9C0)
void* smgr  = *(void**)((char*)world + 0x328);  // NPC spawn manager, 0x1F8 B
```

Evidence: `0x1408B0A80` stores the 0x6D0 world it constructs at `this+0x10`; the world's Init
(vtable slot 25, `0x14103CCD0`) allocates the 0x1F8 object with `0x140DBC7F0(mem, world)` and stores
it at `world+0x328` (`0x14103D1FD`), only when `byte [world+0xF0] != 0` (gameplay world). The client
world (0x780, `RClient`) has no spawn manager.

**Phases:** `RServer_PhaseHelper::PrivCreatePhase` (`0x140998AC0`) and `0x140925470` build more
0x6D0 worlds. If the player is in a phase, use the world of a server-side entity instead: every
entity has `world = vfunc +0x108 (entity)` (used that way at `0x141313AC0` and in `0x14133DB80`).

Spawn manager fields used below: `+0x28` group manager, `+0x30` agent factory, `+0x48` back pointer
to the world, `+0x58` default spawn callback, `+0xA8` records map, `+0xD8` pending map, `+0x1A0`
count of records created, `+0x1B0..0x1B2` flags.

## 2. NPC config ("archetype") lookup

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `NPCConfigDB::Find(db, const uint64_t uuid[2])` → `NPCConfig*` | `0x141D4AF00` | not unique (generic hash-map template); use the call site below or re-implement (layout given) | High |
| Call site: `SpawnNPCByConfigId` | `0x140E58800` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00 65 48 8B 04 25 58 00 00 00 33` | High |
| `Agent:GetNPCConfig` Execute | `0x141C77E00` | `40 53 48 83 EC 20 48 83 7A 20 00 48 8B DA 74 68 BA` | High |
| `Agent:GetNPCConfigName` Execute | `0x141C77D80` | `40 53 48 83 EC 20 48 83 7A 20 00 48 8B DA 74 68 48` | High |

```cpp
void* realmObj = *(void**)(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8);  // loads at 0x140E58856 / 0x140E58869
void* db       = *(void**)((char*)realmObj + 0x98);                   // NPC config hash map
// map layout (from 0x141D4AF00): +0x10 entries*, +0x18 u32 count, +0x1C u32 capacity
// entry i (0x18 B): { uint64 uuid[2]; NPCConfig* cfg; }  -- contiguous, so you can enumerate:
for (u32 i = 0; i < *(u32*)(db+0x18); ++i) { auto e = *(char**)(db+0x10) + i*0x18; NPCConfig* c = *(NPCConfig**)(e+0x10); }
```

- **Config name:** engine string at `cfg+0x378` (16 B; if `byte [cfg+0x387] != 0` the first qword is
  a `char*`, else the chars are inline) — from `Agent:GetNPCConfigName`. The UUID is printed with
  `"%016llX%016llX"` in the "NPCConfig [%s] not found" errors.
- **Config of an existing agent:** `cfg = *(*(agent+0x690)+0x20)` (from `Agent:GetNPCConfig`).
- Config fields used by the spawner: `+0x13A0` byte must be 0 (else the request is skipped),
  `+0x1554` int = default faction/team (copied to request `+0x40`), `+0x13D8/+0x13E0` child NPCs
  (riders etc., spawned automatically by `0x140F4B840`), `+0x149A`, `+0x149C`, `+0x1588`.
- The data folder is `npcconfigs` (`0x141DBCA70`); there is also `npcarchetypes` (a coarser enum
  used by filters, not by the spawner).

Which config is a Na'vi: unknown statically (names live in data). In game: enumerate the DB and
print `name`, or read `*(*(agent+0x690)+0x20)` on a Na'vi NPC you stand next to (server agent) and
on **the player agent** — if the player has an NPC config, that is the best candidate for remote
players (configs also have `myOppositeGenderNPCConfig`).

## 3. Spawning

### 3a. One-call spawn (recommended)

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `SpawnMgr::SpawnNPC` | `0x140E56720` | `48 8B C4 55 53 48 8D A8 68 FF FF FF 48 81 EC 88 01 00 00 48 89 70` | High (what it does), args medium |

```cpp
// returns the spawn record (0x238 B) or nullptr. heading arrives in xmm3 (checked: movaps xmm6,xmm3).
using SpawnNPC_t = void* (__fastcall*)(
    void* smgr, void* npcConfig, const float pos[3], float heading,
    const int* reason,        // -> req+0x4C   spawn reason enum (see below); game passes 0
    void* callbackObj,        // functor, slot0(cb, EntityHandle**) ; nullptr -> smgr+0x58 default
    const int* createMode,    // -> req+0x44   3 = create the agent immediately (see below); game passes 0
    const int* faction,       // -> req+0x40 -> record+0xF8: the nav LAYER (0 ground, 1 flying), not a faction
                              //    (docs/design/forms.md 7); use *(int*)(cfg+0x1554)
    const uint64_t* recordId, // 2 qwords; {0,0} -> new GUID generated
    const uint64_t* groupId,  // 2 qwords; pass 0x149A832E8 (the null GUID) -> new group
    const int* reqType,       // -> req+0x48   state type 1..6, 0 = default state; game passes 0
    const uint64_t* ownerId,  // 2 qwords; pass 0x149A832E8
    const int* reqUnk50);     // -> req+0x50   0
```

Evidence: it builds exactly the 0x60-byte request of §3b from its arguments (`0x140E089F0`), gets or
creates the group, constructs the record with `0x14117C2E0`, registers it, runs callbacks, then
returns the record whose id matches. Callers: `0x140E586D0` (all ints 0, callback = owner object)
and `0x1414C2620` ("Trying to spawn invalid NPC…", callback = 0x78-byte object). Use
`0x149A832E8` (a global holding the null 128-bit GUID) for the GUID arguments the game leaves null,
and pass a pointer to `{0,0}` for `recordId`.

**`createMode = 3`** (candidate): inside `0x140E56720`, if `req+0x44 == 3` and the record is new, it
calls `SpawnMgr::SpawnAgentForRecord(smgr, record, &2)` (`0x140F1E960`) immediately; that calls the
agent factory `0x140C9E410` (→ `0x140CB66D0`, the agent constructor known from `player.md`) and stores
the agent handle in `record+0x08`. With 0, the record waits for the record state machine (streaming
/ "safe spawn" rules, may not spawn in the player's view). If 3 misbehaves, use 0 and call
`0x140F1E960(smgr, record, &two)` yourself after `SpawnNPC` returns.

Spawn reason enum (string table at `0x145A4A8xx`, order assumed = value): `Invalid, StartSpawn,
DiscoverableSafeSpawn, UnconditionalSafeSpawn, CombatSpawn, ScriptedSpawn, UrgentScriptedSpawn,
GlobalOverrideScriptedSpawn, TeleportPoint`. The spawner entity path uses 3 or 5, the quest path 2.

### 3b. The request (0x60 B) and the batch submit (what the script node uses)

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `BuildSpawnRequest` (13 args) | `0x140DB5660` | `48 83 EC 18 8B 02 4C 8B` | High |
| `SpawnMgr::Submit(smgr, SpawnBatch*, callback)` → `Group*` | `0x140E56090` | `4C 89 44 24 18 55 53 56 57 41 54 41 55 48 8D 6C 24 D1` | High |
| Single-spawner helper (spawner entity → record handle) | `0x14133DB80` | – | High |

Request layout (from `0x140DB5660` and `0x140E56720`):

| Off | Type | Meaning |
|---|---|---|
| 0x00 | float[3] | position |
| 0x10 | u64[2] | record GUID (0 → generated) |
| 0x20 | float | heading (radians) |
| 0x28 | NPCConfig* | config |
| 0x30 | ptr | spawner entity (or 0) |
| 0x38 | ptr | spawner+0x110 or explicit (0) |
| 0x40 | int | faction (default cfg+0x1554) |
| 0x44 | int | create mode (3 = immediate) |
| 0x48 | int | state type (0 default, 1..6) |
| 0x4C | int | spawn reason |
| 0x50 | int | ? (0) |
| 0x54 | int, int, byte | {-1, 0, 1} by default |

Batch (`SpawnBatch`, on the stack in callers): `+0x00 float pos[3]`, `+0x0C float heading`,
`+0x10 u64[2] groupId` (null → new group), `+0x20 Entity* owner` (0), `+0x28 Request* reqs`,
`+0x30 u32 count`, `+0x34 u32 capacity`, `+0x38 byte`, `+0x40 u64[2]` owner id. Return value
`Group*`: `+0x00 EntityHandle** members`, `+0x08 u32 count`, `+0x10 u64[2] groupId`. Members are
**record** handles (`handle+0x28` = record, `handle+0x18` = record GUID).

### 3c. Spawn record (0x238 B, vtable `0x145A91C38`, ctor `0x14117C2E0`)

| Off | Meaning |
|---|---|
| +0x08 | `EntityHandle*` of the **agent** (null until created; `+0x28` = agent entity) |
| +0x10 | `EntityHandle*` of the record itself (GUID at `handle+0x18`) |
| +0x50 | group id (u64[2]) |
| +0x60 | state object (by request `+0x48`) |
| +0x80 | world |
| +0xB8 | NPCConfig* |
| +0xD0 | float[3] position (spawn) |
| +0xF4 | heading |
| +0xF8/+0xFC/+0x100/+0x108 | request +0x40/+0x50/+0x44/+0x4C |
| +0x104 | record state (0 new, 2 = agent spawned, …) |

Agent → record: `*(EntityHandle**)(agent+0xAC0)` is the record handle (set by `0x140C9E410`).

## 4. Despawning

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `SpawnMgr::DespawnRecord(smgr, record, bool force)` | `0x140E5C1F0` | `48 89 54 24 10 53 57 41 56 48 83 EC 30 45` | Medium-high |
| `SpawnMgr::DespawnGroup(smgr, const u64 groupId[2])` | `0x140E5C390` | `48 89 74 24 10 57 48 83 EC 20 48 8B F1 48 8B 49 28 E8` | High |
| `GroupMgr::FindByOwnerEntity(groupMgr, Entity*)` | `0x141275060` | `40 53 44 8B 49 20 4C 8B` | High |
| `Script:DespawnNPCNodeWithChildren` Execute | `0x140E8FB30` | `4C 8B DC 49 89 53 10 49 89 4B 08 55 53 41 55 49 8D 6B A1 48 81 EC F0` | High |

The despawn node does, per agent: `group = 0x141275060(*(smgr+0x28), agent)`;
`0x140E5C390(smgr, group+0x10)`. `DespawnGroup` calls `DespawnRecord(smgr, record, 0)` for each
member. `DespawnRecord` despawns the agent (`0x140F62560`) and/or marks the record for removal in
`smgr+0xD8`; the record is freed later, so **don't keep raw record/agent pointers**: keep the record
handle (`record+0x10`, refcounted: `lock inc [h+8]`, release with `0x143261190`) and check
`handle+0x28 != 0` before each use. Easiest: one group per remote player, despawn with
`DespawnGroup(smgr, &recordGroupId)` (`record+0x50`).

## 5. Moving every frame and heading

- The agent is built by `0x140CB66D0` (called from the factory `0x140C9E410`), the same function
  `player.md` found storing the movement component at `+0x388`. So the teleport of `player.md`
  applies: `comp = *(agent+0x388); (*(vtbl(comp)+0xC8))(comp, pos, heading)` (implementation for
  vtable `0x145AE1430` = `0x141339370`). Confidence medium: NPCs may get a different component class
  that overrides slot 25; check the vtable in game.
- Do it on the **server** agent from the server-thread hook. The client replica will follow through
  replication/interpolation. Writing the client replica directly will be overwritten.
- Heading = `entity+0xA0` (radians) as for the player.
- Server tick rate is limited by `serverfpslimit`; expect fewer server ticks than client frames.
  Interpolate on our side if it looks choppy.

### Keeping the AI out of the way (candidates)

- `Script:ScriptAgentDisableBehaviorModuleNode` Execute `0x140E8B730` (pattern
  `40 55 57 41 56 48 81 EC 60`): `mgr = *(agent+0xC30)` (behaviour-module manager);
  `0x140B2A0E0(mgr, hashedName, out)` finds a module by name, `0x140B29570` / `0x140BD7310` disable it.
  Module names come from data (the node's string property at `node+0x30`); unknown yet.
- `agent+0x690` is the NPC/AI component (`+0x20` = config).
- Use the faction of the player (or a non-hostile one) in request `+0x40` so other NPCs ignore it.
- Teleporting every server tick already overrides navigation; what remains to suppress is
  animation/combat behaviour.
- Other strings to follow: `Script:Quest:VAEnableBehaviorSuppression`,
  `Script:AgentReplaceAIPersonalityPackage`, `Script:SetNotDespawnAgentNode` (keep the record
  from being culled by distance).

## 6. Things checked and dropped

- `BClient:BenchmarkRecord_SpawnNPC` (vtable `0x146308CD0`): no logic in this build; its only
  overrides are trivial (`ret 0`, `mov al,1`). Not a client-side spawn path.
- No client-side (`RClient`) spawn manager: the client world ctor never sets `+0x328`.

## 7. Recommended approach

1. **Server-thread hook.** MinHook `WorldOwner::Tick` `0x141153B20` (`this` = WorldOwner). After the
   original, drain a lock-protected command queue filled by the main thread (spawn / move / despawn
   per remote player). Never touch server objects from the main thread.
2. **Resolve** `smgr` = `*(*(*(*(0x1496A17A0)+0x90)+0x48)+0x10)+0x328` (or `this+0x48` in the hook);
   null-check every link.
3. **Pick a config once:** enumerate `*(*(0x1498ADBC0)+0x98)` (realm 3), match by name at `+0x378`
   (or take the player's / a nearby Na'vi's `*(*(agent+0x690)+0x20)`). Skip configs with
   `byte [cfg+0x13A0] != 0`.
4. **Spawn:**
   ```cpp
   static const uint64_t zero[2] = {0,0}; const void* nullGuid = (void*)0x149A832E8;
   int reason = 3 /*UnconditionalSafeSpawn*/, mode = 3, faction = *(int*)(cfg+0x1554), z = 0;
   void* rec = SpawnNPC(smgr, cfg, pos, heading, &reason, nullptr, &mode, &faction,
                        zero, (const uint64_t*)nullGuid, &z, (const uint64_t*)nullGuid, &z);
   // keep: recHandle = *(void**)(rec+0x10) (lock inc [h+8]); groupId = *(u64(*)[2])(rec+0x50)
   ```
5. **Each server tick:** `rec = *(recHandle+0x28)`; `ah = *(rec+0x08)`; `agent = ah ? *(ah+0x28) : 0`;
   if `agent`: `comp = *(agent+0x388)`, call vfunc `+0xC8(comp, pos, heading)`.
6. **Despawn:** `DespawnGroup(smgr, groupId)` (`0x140E5C390`), then release `recHandle`.

## 8. In-game checks (in this order)

1. In a `WorldOwner::Tick` hook log `GetCurrentThreadId()` and the realm byte
   (`TLS+0x3E0`, expect 3); compare with the main-thread id from the RClient hook (expect different).
2. Walk the chain of §1, show `world`, `smgr` and `*(smgr+0x48) == world`. Show
   `*(u32*)(smgr+0x1A0)` (records created) and watch it grow as NPCs appear.
3. Enumerate the config DB (§2): count, first names. Read `*(*(playerServerAgent+0x690)+0x20)` and
   for a client entity the same offsets, to see whether the client also has it.
4. Spawn one NPC 3 m in front of the player with `mode = 3`; log the record, `record+0x08`, and the
   agent's `+0x94` / `+0x388` vtable. If nothing appears, retry with `mode = 0`, then try calling
   `0x140F1E960(smgr, rec, &two)`.
5. Teleport it in a circle every tick; check the client replica follows.
6. `DespawnGroup`; check `smgr+0x1A0` / agent disappears and the handle's `+0x28` becomes null.
7. If the player is in a phase/instance, compare `vfunc +0x108` of the server agent with `world`.
