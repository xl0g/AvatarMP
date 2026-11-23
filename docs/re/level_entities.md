# Level entities: decor characters, the entity registry, removal and picking (static analysis)

Same build as `world.md` / `world_control.md` (image base `0x140000000`). Analysed on
`_external/re/afop_dump.exe` with capstone (no Ghidra). Names are ours. Nothing here has been run in
game. Tags: **[code]** = read in the disassembly, **[inferred]** = deduced, check in game.
Thread: **server** = the in-process game server thread (`WorldOwner::Tick` hook, realm 3; console
lines starting with `s `), **client** = main thread.

Patterns: made with `tools/re/sigmaker.py` on the dump; `?` masks rel32. Re-check them on
`afop.exe` before relying on them.

**AvatarMP note.** Every player runs their own game server in process (`world_sync.md`). "Server" below
means *that* local server: what it replicates reaches only the same player's client. A removal list
therefore comes from the MP server and every client applies it to its own game server (and client),
the same way as `world_npcs`.

---

## 0. Answers in short

| Question | Answer | Conf. |
|---|---|---|
| What are the decor humans? | **Ghost CAP NPCs.** A CAP script ("CAP Script", `ASSETTYPE_CAPSCRIPT`: an animation performance such as sit-and-drink, placed in the level with prop bindings and channels) can run *as a ghost*: the server activates it by its own conditions, and the client draws a character for each free channel from an NPC config, with no agent, AI or name. | High that ghost CAPs exist and work this way [code]; high that they are the coffee drinkers [inferred: matches every observation, verify with §5] |
| Who creates/destroys one? | Server: `CAPInst::ActivateGhost` `0x141437870` / `CAPInst::DeactivateGhost` `0x1414381C0` on the CAP entity's instance (`entity+0x2D0`). Client: the CAP instance loads one character per channel (`0x144260620`), keeps it in a map at `+0xAF8`. | High [code] |
| Best way to remove one | Server: `DeactivateGhost(capEnt+0x2D0)`, and **hook `ActivateGhost`** to refuse the CAP entities on the removal list, so it stays off when the area streams in again. The game has no persisted "ghost off" state. | High (calls) [code]; medium (visual result) [inferred] |
| Furniture / static props | No generic "hide entity" exists in this build (no node, no entity-state bit). Destructibles: `Destruction::DestroyEntity` (the `Script:DestroyEntity` node). Dynamic props spawned from slots: `PropSys::Despawn`. Plain static meshes: client-side only, not found (§3e). | see §3 |
| Identity | u32 **uid** per world (`entity+0xF8`); level entities get theirs from the level's GUID table, so the uid and the 128-bit GUID (`*(entity+0x28)+0x18`) are the same on every client. Registry record: position at `+0x30`. | High [code] |
| Picking | Walk the registry by distance (record `+0x30`), or use the CAP entities seen by the `ActivateGhost`/register hooks; the game's own aim target is in `*(local+0x250)` (`+0x5278` entity, `+0x5280` "aiming at a ghost"). | High (layout) [code]; medium (aim fields) |

---

## 1. The decor humans: ghost CAP NPCs

### 1a. Evidence

- Strings: `CAPScript:ActivateGhostCAP` / `DeactivateGhostCAP` ("CAPScript/Activate Ghost CAP"),
  CAP data fields `ghostActivationConditions`, `ghostCullingZoneTag`, `ghostNPCConfig`,
  `ghostDisableLightweightNPC`, `validNPCConfigs`, `propBindings` (loader `0x141435790`), CAP manager
  settings `myGhostCAPConditions`, `myGhostCAPActivationConditions` (`0x141408FA0`),
  `myGhostSequenceAgentLODSettings`, client class `BClient_CAPScript_GhostNPCLoader`, player node
  `Blue/Player/Weapon/Get Player Is Aiming At Ghost`, and the frame markers
  `WorldModel_UpdateCAPScriptGhostNPCLoaders`, `WorldModel_UpdateCAPScriptGhostColliders` [code].
- The ghost start path (`ActivateGhost` → `0x14143A110`, followed 3 calls deep, 224 functions)
  never reaches `SpawnMgr::SpawnNPC` `0x140E56720`, `Submit` `0x140E56090`, `SpawnAgentForRecord`
  `0x140F1E960`, the agent factory `0x140C9E410` or the agent ctor `0x140CB66D0` [code]. This
  matches "no agent constructor or spawn-record path creates them".
- The NPC config of a ghost comes from the NPC config DB (`R+0x98`, `0x141D4AFE0` find by name), so
  it looks like a villager/RDA character but has no name and no AI [code + inferred].

Ruled out:
- `Crowd`, `CrowdStation`: only listed in `0x141D57ED0` (a list of level entity type names) which
  has no caller or reference in this build; no crowd system exists [code]. Legacy Division types.
- AI LOD `Lightweight, Impostor, Virtual` (`0x1458DC590`) and `Blue Agent Impostor *`: LOD states of
  *agents* (virtual agents, agent impostor manager) [inferred from names]; an agent must exist first.
- Ambient NPC system (`*(reg+0xA0)`, `world_control.md` §4a): its NPCs are bound to props
  ("Ambient NPC Draw Parent Prop Link") but the system is switched off with `world_spawning`; it
  remains a candidate only if §5 fails.

### 1b. Server side (the CAP manager decides)

`capMgr = *(world + 0x88)` (getters `0x141060180` / `0x141060190`; `capMgr+0x08` = world) [code].
A CAP entity (server script entity class, vtable around `0x1458E27C8`) embeds its CAP instance at
`+0x2D0`; `*(inst+0) = entity` (back pointer) [code].

CAP entity fields used [code]:

| Off | Meaning |
|---|---|
| `+0x28` | refcounted handle; `*(h+0x18)` = 128-bit entity GUID |
| `+0x40` | 0x40-byte transform copied into the registry record (`CreateRecord`) |
| `+0x94` | position (float[3]) used for ghost conditions |
| `+0xF8` | u32 uid in the world registry |
| `+0x158` | engine string: NPC config name used when no override is given |
| `+0x178`, `+0x180` | u64[2] key of the CAP script data in the realm table (`R->vfunc+0x30`, map `+0x50`, entries 0x58 B, data at `+0x10`; ghost NPC config of the data at `+0x48`) |
| `+0x188` | culling-zone tag (`ghostCullingZoneTag`) |

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`CAPInst::ActivateGhost(inst)`**: if the CAP data exists and (manually activated `0x1415029F0` or conditions `0x1413A6440(data, world, ent+0x94)`), picks a sequence and starts the ghost channels with an NPC config (`0x14143A110`) | `0x141437870` | `40 55 53 56 41 55 41 56 41 57 48 8D 6C 24 A8` | High [code] |
| **`CAPInst::DeactivateGhost(inst)`**: finds the running script instance for `ent+0xF8` (`*(reg+0x140)`), stops it (`0x14142D7E0`) | `0x1414381C0` | `48 8B C4 55 57 48 8D 68 A1 48 81 EC B8 00 00 00 48 89` | High (what) [code] |
| `CAPMgr::Register(capMgr, ent)`: on add-to-world; CAPs for which `0x141404160(inst)` is true go into the group of their culling-zone tag (`ent+0x188`, map `+0x38`) and wait for the group; the others are activated at once if their position passes the area check (`world+0x118`, `0x142762BA0`) and are kept in the cell map (`+0x28`) | `0x14148E510` | `40 55 53 56 57 48 8D 6C 24 E8 ? ? ? ? 01 00 00 48` (*fragile*) | High [code] |
| `CAPMgr::Unregister(capMgr, ent)` (on remove-from-world, after `DeactivateGhost`) | `0x14153CC80` | `40 55 53 56 57 41 56 48 8B EC 48 83 EC 50 4C` | High [code] |
| `CAPMgr::ManualActivate(capMgr, ent, cfgList)` (the `Activate Ghost CAP` node) | `0x141489110` | `40 53 56 57 41 56 48 83 EC 58 48` | High [code] |
| `CAPMgr::ManualDeactivate(capMgr, Handle* h, bool deactivateNow)` (the `Deactivate Ghost CAP` node): drops the manual activation; with `true` deactivates unless conditions still hold | `0x1414C2A00` | `48 89 5C 24 10 48 89 6C 24 18 56 57 41 55 41 56 41 57 48 83 EC 30 8B` | High [code] |
| `CAPMgr::SetGroupActive(list, bool)` (zone tags: Activate/Deactivate every CAP of a group) | `0x14155A4A0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 8B 79` | High [code] |
| `CAPMgr::ActivateGroup(capMgr, …)` | `0x14151F0D0` | `40 53 48 83 EC 30 48 8D 59 28 48 8B CB E8 9E` (*fragile*) | Medium [code] |
| CAP entity AddToWorld (gets the uid, creates the registry record, `OnEntityAdded`, then `CAPMgr::Register`) | `0x14097E170` | `48 89 5C 24 18 57 48 83 EC 30 80 B9` | High [code] |
| Ghost conditions check `(capData+0x10, world, const float pos[3])` | `0x1413A6440` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 48 8B EC 48 83 EC 70 80` | Medium [code] |

Script nodes [code] (Execute = node vtable slot 12, world from the context entry of type `0x148DBCDE8`):

| Node | Descriptor vtable | Node vtable | Execute |
|---|---|---|---|
| `CAPScript:ActivateGhostCAP` | `0x145B516D0` | `0x145B51440` | `0x1413DDD50` (→ `ManualActivate`) |
| `CAPScript:DeactivateGhostCAP` | `0x145B519C0` | `0x145B51730` | `0x1413DE460` (→ `ManualDeactivate(capMgr, &h, pin1)`) |

Activation triggers, all ending in `ActivateGhost` [code]: `CAPMgr::Register` (stream-in),
`ManualActivate`, zone-tag group activation (`0x14151F0D0`, `0x14155A4A0`). So a hook on
`ActivateGhost` sees every activation.

### 1c. Client side (what draws them)

The client CAP instance (`BClient_CAPScriptInstance`) follows the replicated CAP state. Per channel
(up to 32, 0x28 B each at `state+0x108`) that has no bound agent, it loads a ghost character
(`0x14423D310`) [code]:

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| Client CAP update (per channel → load ghost) | `0x14423D310` | `48 8B C4 55 56 48 8D 68 A1 48 81 EC E8 ? ? ? ? 89 58 E8` (*fragile*) | High [code] |
| **`ClientCAP::LoadGhostNPC(inst, const u32* channel, cfgOrNull, u8 flag)`**: map `inst+0xAF8` channel → loader (0x50 B, vtable `0x14647DD98`, `+0x28` owner, `+0x30` id, `+0x38` NPC config, `+0x48` the character) | `0x144260620` | `48 89 5C 24 10 55 56 57 41 54 41 57 48 83 EC 20` | High [code] |
| Ghost loader step: builds the character visual (`0x143707BB0`, character resource) and stores it at `loader+0x48` | `0x1441918D0` | `48 8B C4 55 53 48 8D A8 A8 FE FF FF 48 81 EC 48 02 00 00 8B` | Medium [code] |

Destroying a ghost on the client = dropping its loader from `inst+0xAF8` (the refcounted character is
released with it) [inferred]. Collision: the "ghost colliders" step follows the same instances
[inferred from the frame marker].

### 1d. Lifecycle

Level streams in → CAP entity AddToWorld (`0x14097E170`) → uid + registry record → `CAPMgr::Register`
→ (conditions / zone) → `ActivateGhost` → replicated channel state → client loads one character per
free channel. Stream-out → `0x14097F780` → `0x14140F930` → `DeactivateGhost` + `Unregister`.
Nothing about the activation is saved [code: no persistence call on these paths].

---

## 2. Level entity identity: the world registry

`reg = *(world + 0x178)` (server ctor `0x14145DD60`, vtable `0x145B6D108`; client ctor `0x144034D70`,
vtable `0x146437700`; same base, same `Find`) [code].

### 2a. uid layout [code]

| Bits | Meaning |
|---|---|
| 24–31, 16–23 | 2-byte **sector key** (`uid >> 24`, `uid >> 16` as two bytes) |
| 14–15 | **kind**: 0 → map `reg+0x50` (level entities); 1–3 → map `reg+0x68`; 2 and 3 are runtime-created (their GUID is in `reg+0x80`) |
| 0–13 | index |

Invalid uid = `*(u32*)0x148DFB388`.

### 2b. Containers [code]

| Off | What |
|---|---|
| `+0x08` | lock of the record pool |
| `+0x38` | free list of 0x68-byte **records** (`0x1428810E0` allocates more) |
| `+0x40` | set by the base ctor (`0x14285BB70`, virtualized); the live read gave 851 elements. Not read by any path analysed; most likely the record pool's chunk list or a flat uid list [inferred] |
| `+0x50` / `+0x68` | two **sector maps** (kind 0 / kinds 1–3): `+0` RW lock, `+0x08` array of `{u16 key; pad; Bucket* b}` (0x10 B), `+0x10` count. These are the arrays seen at `+0x58` and `+0x70` |
| `+0x80` | runtime uid → GUID map: entries 0x18 B `{u32 uid; pad; u64 guid[2]}`, count `+0x88`, capacity `+0x8C` |
| `+0x98` | world |
| `+0xA0` | ambient NPC system; `+0xB0`, `+0xB8`, `+0xC8`, `+0xD0`, `+0xD8`, `+0x100`, `+0x108`… component managers notified by `OnEntityAdded` |
| `+0xC0` | destruction system (vtable `0x145B77300`, §3b) |
| `+0xE0` | entity-state manager (`world.md` §4) |
| `+0xE8` | per-uid enable flags (vtable `0x145B7E200`, §3d) |
| `+0x140` | uid → running script instances (`0x140A02B90(mgr, &uid, &out)`) |

**Bucket** (one per sector) [code, from `Find` and `GetComponent`]:
`+0x00` RW lock; `+0x08` main map uid → record (`entries*`, `+0x10` count, `+0x14` capacity);
`+0x18 + t*0x10` map uid → component of type `t` (`entries*`, `+0x20 + t*0x10` count, `+0x24 + t*0x10`
capacity). Map entries are 0x10 B `{u32 uid; pad; void* value}`, followed in memory by the chain
array (`entries + cap*0x10`, u32 each) and the heads (`entries + cap*0x14`). Hash: `h = uid *
0x9E3779B97F4A7C19; (h>>32 ^ h) % (2*cap-1)`.

Component type ids `t` are u32 globals assigned at start-up (`0x148DFB358`, `0x148DD5A38`,
`0x148DEA51C`, `0x148DD8730`, `0x148DF97A0`, `0x148DFB370`, `0x148DEA520`, `0x148DFB374`,
`0x148DF9790`, `0x148DFB380`, `0x148DF97AC`, `0x148DF5C70`… read in `OnEntityAdded`) [code].

### 2c. Record (0x68 B, what `Find` returns) [code]

| Off | Meaning |
|---|---|
| `+0x00..+0x3F` | transform copied from the entity (`entity+0x40`); **position = `+0x30` float[3]** |
| `+0x40` | u32 uid |
| `+0x48`, `+0x50` | `Component**`, u32 count. `comp->vfunc+0x60()` → flags (bit `0x20` used by §3d), `comp->vfunc+0x90(comp, bool disabled, ctx)` |
| `+0x58` | used by the prop system's replication (`world_control.md` §2b) |
| `+0x60` | 4th argument of `CreateRecord` (0 for script entities) |

There is no general back pointer from a record to the entity object [code for script entities].

### 2d. Functions

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| `Registry::Find(reg, u32 uid)` → record | `0x1428BE330` | `40 55 57 48 83 EC 28 8B C2` | High [code] |
| **`Registry::GetComponent(reg, u32 type, u32 uid)`** → component or 0 | `0x1428BDBA0` | `40 56 57 48 83 EC 28 41 8B C0` | High [code] |
| `Registry::CreateRecord(reg, uid, const float xf[16], void*, void*)` | `0x14289C9A0` | `48 89 5C 24 18 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 20 48` | High [code] |
| vfunc `+0x08` **`OnEntityAdded(reg, uid)`** (notifies every manager that has a component for it; called on stream-in / spawn) | `0x1415182D0` | `48 89 5C 24 08 48 89 7C 24 18 89 54 24 10 55 48 8B EC 48 83 EC 20 48` | High [code] |
| vfunc `+0x10` `OnEntityRemoved(reg, uid)` | `0x141518A70` | `48 89 5C 24 08 48 89 7C 24 18 89 54 24 10 55 48 8B EC 48 83 EC 20 8B` | High [code] |
| vfunc `+0x38` `GetOrAllocUid(reg, u32* out, entity)`: `entity+0xF8` if set; else the **level table** (GUID → uid); else a new runtime uid near `entity+0x94` | `0x1414E7A60` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B 80` | High [code] |
| vfunc `+0x48` **`GetGUID(reg, u64 out[2], u32 uid)`**: level table, else `reg+0x80` | `0x1414F6350` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 98` | High [code] |
| Level table GUID → uid `(lvl, u32* out, const u64 guid[2])`, `lvl = *(*(*(world+0xD0)+0xF0)+0x1288)` | `0x14239D080` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 0F B6 41` | High [code] |
| Level table uid → GUID (stub, callable) | `0x14241D520` | `E9 ? ? ? ? 5E 0E 8C` (*fragile*, stub) | High [code: caller] |
| `Entity::SetUid(entity, uid)` = `mov [rcx+0xF8], edx` | `0x141F63790` | – | High [code] |

So, **from a uid**: record = `Find`; position = record `+0x30`; GUID = `GetGUID`; "type" = which
component maps hold it (`GetComponent(reg, t, uid)` for the type ids above; a CAP entity is the one
the CAP manager registered, §1b). **From an entity object**: uid = `+0xF8`, GUID = `*(+0x28)+0x18`,
position `+0x94`, world = `vfunc+0x108`. Level entities get their uid from the level's GUID table, so
the same level entity has the same uid and GUID in every player's game [code: `GetOrAllocUid`];
store the GUID in the removal list and keep the uid as a cache.

### 2e. Enumerating (picking by distance) [code]

```cpp
for (int m : {0x50, 0x68}) {
    auto map = reg + m;                                    // lock at +0 (read lock 0x1432A4DE0 / unlock 0x1432B51A0)
    for (u32 s = 0; s < *(u32*)(map + 0x10); ++s) {
        auto bucket = *(char**)(*(char**)(map + 0x08) + s * 0x10 + 8);
        auto ents   = *(char**)(bucket + 0x08);
        for (u32 i = 0; i < *(u32*)(bucket + 0x10); ++i) {
            u32   uid = *(u32*)(ents + i * 0x10);
            char* rec = *(char**)(ents + i * 0x10 + 8);
            float* p  = (float*)(rec + 0x30);              // distance to the player / aim point
        }
    }
}
```

Run it on the server thread (the registry is touched by the server tick); a client-world registry
(`*(CW+0x178)`) has the same layout for the client's own entities.

---

## 3. Removing a level entity

No generic "hide/show/enable entity" node exists in this build: `Script:ObjectState:SetEnabled`
(Execute `0x140E71710`) is an empty stub; the entity-state bits are
`Inspected, Harvested, RecipeAcquired, RevealedByQuest, Killed, Triggered, UsedInCooking,
ItemAcquired` (enum string `0x145D69B20`, candidate), none of them "hidden" [code]. The ways that
exist depend on what the entity is.

### 3a. Ghost CAP NPCs (the decor humans) — recommended

1. **Remove now** (server thread): `DeactivateGhost(capEnt + 0x2D0)` `0x1414381C0` [code]. The game's
   own node does the same through `ManualDeactivate(capMgr, &handle, 1)` `0x1414C2A00`, which keeps
   the ghost if its conditions still hold, so call `DeactivateGhost` directly.
2. **Keep it removed**: MinHook `CAPInst::ActivateGhost` `0x141437870`; in the hook,
   `ent = *(void**)inst`, and if `*(u32*)(ent+0xF8)` (or the GUID `*(*(ent+0x28)+0x18)`) is on the
   removal list, return without calling the original. This covers stream-in, zone groups and quest
   nodes (§1b). Nothing is persisted by the game, so the hook is the persistence.
3. The client follows by replication (the channel state drives `ClientCAP::LoadGhostNPC`) [inferred].
   If it does not, the client-only fallback is a hook on `ClientCAP::LoadGhostNPC` `0x144260620` that
   skips blacklisted instances (needs the client CAP instance → entity link, not resolved).

Both players see the same result because every client applies the same list to its own game
server. Thread: server.

### 3b. Destructible entities (crates, barricades…)

`Script:DestroyEntity` (descriptor `0x145B830B0`, node `0x145B82E20`, Execute `0x1414DB0B0`) [code]:
`Destruction::DestroyEntity(*(reg+0xC0), u32 uid, &nullHandle /*0x14981EA78*/)` `0x1414C5160`
(pattern `48 89 5C 24 08 48 89 74 24 18 89 54 24 10 57 41`). It only acts on uids registered as
destructible (`dmgr+0x18` map, health `+0x0C` > 0, `+0x10` not yet destroyed) and then calls
`dmgr->vfunc+0x28` (`0x14154FB40`) [code]. `Script:DestroyEntitiesInRadius` (Execute `0x1414DAF80`)
queues `{pos, radius, handle}` on `dmgr+0x40` under `dmgr+0x38` [code]. Destruction state is a
replicated system (`DestructionSystem` frame marker); persistence across stream-out not checked.

### 3c. Dynamic props placed by the level (`DynamicPropSlot`)

These are props of the prop system (`world_control.md` §2): `PropSys::Despawn(*(world+0x4A0),
&{propUid, owner, layer})` `0x1414C43C0`, replicated to the client by the prop spawn/despawn events.
The prop's owner must be the one that spawned it; take it from the prop object when found by uid
(`prop+0xF8`) [inferred]. On stream-in the slot spawns it again: hook `PropSys::SpawnDynamic`
`0x1415550E0` and refuse requests whose position/info matches the list [inferred].

### 3d. Per-uid enable flags (`reg+0xE8`) — lead

Vtable `0x145B7E200` (server), `0x14645B2D0` (client): slot 1 `Remove(uid)` `0x1415192F0`, slot 2
**`SetEnabled(mgr, u32 uid, bool enabled, bool)`** `0x14154F780` (pattern
`44 88 4C 24 20 89 54 24 10 41`): only for uids already in its map, it calls
`comp->vfunc+0x90(comp, !enabled, ctx)` on every component of the record whose flags have bit `0x20`;
the client version only stores the two bytes; `HasEntry(mgr, uid)` `0x1428EC480` [code]. What the
flagged components are (interaction points, collision…) is unknown; a live test can tell
(call slot 2 for a uid that `HasEntry` accepts, see what changes).

### 3e. Plain static meshes (furniture that is part of the level art)

Not resolved. The server loader ignores render-only types (`Camera, Decal, Light, Tree, StaticMeshSector,
Proxy Mesh…`, list `0x141D58D70` added by `0x142CF5370`, virtualized) [code], so such meshes are
probably not in the server registry at all and only exist in the client's streaming. Leads:
- check in game whether the furniture has a uid: walk the **client** registry (`*(CW+0x178)`, §2e)
  around it; if it has one, dump its record's components (`+0x48`) and look for a render/collision
  component;
- server debug command `ToggleSpawnedObjectsDisabled` (index 158 in the name table `0x145975130`),
  handler not found;
- calling `OnEntityRemoved` (`vfunc+0x10`) for a uid out of band would make every manager drop its
  state for it while the record stays: **risky**, not recommended.

### 3f. Re-applying on stream-in (hook points)

| Hook | Thread | Sees | Use |
|---|---|---|---|
| `CAPInst::ActivateGhost` `0x141437870` | server | every ghost activation | refuse listed CAPs (§3a) |
| `Registry::OnEntityAdded` (vfunc `+0x08`, `0x1415182D0`) | server | every entity entering the world, by uid | re-apply §3b/§3d after calling the original |
| `PropSys::SpawnDynamic` `0x1415550E0` | server | every dynamic prop spawn | refuse listed props (§3c) |
| `CAPMgr::Register` / `Unregister` | server | CAP entities in/out | keep the list of live CAP entities for picking (§4) |

---

## 4. Picking

### 4a. Distance (recommended for the editor)

- **Ghosts**: keep a set of live CAP entities from the `CAPMgr::Register`/`Unregister` hooks (or
  every `ActivateGhost`); pick the one whose `+0x94` is nearest to the player or to the aim point.
- **Anything with a uid**: walk the registry (§2e) and take the nearest record (`+0x30`); report the
  uid, the GUID (`GetGUID`) and which component maps hold it.

### 4b. The game's aim target (client) [code unless noted]

`aim = *(local + 0x250)` (local client agent: `0x1435A16B0`, same chain as the console's `local`;
`local+0xCE9` = is local player). `UpdateAimTarget(aim)` `0x14446C760` (pattern
`48 89 5C 24 10 48 89 7C 24 18 55 48 8D AC 24 10 F8`) computes it every frame and calls
`SetAimTarget` `0x14445C570` (pattern
`48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 30 48 8B D9 4D`):

| Off | Meaning |
|---|---|
| `+0x5254` | vec3, aim origin (also sent to the server) |
| `+0x3E90`, `+0x3E9C` | vec3 pairs from the ray (direction / hit, candidate) |
| `+0x5248..+0x5250` | vec3 copied from the ray result, candidate **hit point** [inferred] |
| `+0x5260` / `+0x5268` | handle of the aimed **agent**, hostile / other (by faction check `0x141D2FEF0`) |
| `+0x5270` | int, target kind |
| `+0x5278` | refcounted handle of the aimed **entity** (generic); `*(h+0x18)` GUID, `*(h+0x28)` object |
| `+0x5280` | byte **aiming at a ghost** (read by `Get Player Is Aiming At Ghost`, Execute `0x143F4F280`) |

A ghost has no entity handle of its own; when `+0x5280` is set, combine the hit point with §4a to get
the CAP entity.

---

## 5. First experiment (live console, no rebuild)

Goal: prove that a coffee drinker is a ghost CAP and remove it. Stand in a Resistance base next to a
seated drinker. `tools/re/trace_sets/ghosts.txt` is the trace set used below (deploy it with the other
sets).

1. **Who draws it.** Walk out of the base until the drinkers stream out, then:
   ```
   trace ghosts
   ```
   walk back in, wait until they are visible, `untrace`. Expected in `calltrace.log`: a burst of
   `CAPMgr_Register`, then `CAPInst_ActivateGhost`, then `ClientCAP_LoadGhostNPC` (one per drinker).
   If none appear while the drinkers appear, the hypothesis is wrong (fall back to the ambient
   system, §1a).
2. **Find the one in front of you.** For each `CAPInst_ActivateGhost` line take `rcx` = `inst`:
   ```
   s let inst 0x<rcx>
   s let ent [inst]
   s rf ent+0x94 3
   rf local+0x94 3
   s ri ent+0xf8
   s rq [ent+0x28]+0x18 2
   ```
   Keep the instance whose position is ~1 m from the drinker; note its uid and GUID.
3. **Remove it** (server thread):
   ```
   s call 0x1414381C0 inst
   wait 2000
   ```
   Expected: that drinker (or the whole performance of that CAP) disappears; its chair stays.
   Then bring it back to confirm identity: `s call 0x141437870 inst`.
4. **Registry cross-check**:
   ```
   s let sw [[wo+0x48]+0x10]
   s let reg [sw+0x178]
   s call 0x1428BE330 reg <uid>
   s rf <rax>+0x30 3
   ```
   The record's `+0x30` should equal the CAP entity transform position (`ent+0x70`).
5. **Picking check** (client): aim at the drinker, `rb [local+0x250]+0x5280 1` → expect 1;
   `rf [local+0x250]+0x5248 3` → compare with the drinker's position.
6. **Stream-out/in**: walk away and back after step 3: the drinker returns (no persistence), which is
   what the `ActivateGhost` hook (§3a) has to prevent.

If step 3 removes nothing on screen, call it with the client watching `ClientCAP_LoadGhostNPC`
(trace again): no new load after a deactivate means the client keeps the old character, and the
client-side fallback (§3a.3) is needed.

---

## 6. Open questions

- Are the coffee drinkers ghost CAPs (§5 step 1)? Everything else in §1/§3a depends on it.
- Does the client unload the ghost character when the server deactivates (replication of the
  channel state), and does the ghost collider go with it?
- `reg+0x40` (851 elements): built by a virtualized ctor; record pool chunks or a uid list?
- What components does `reg+0xE8 SetEnabled` toggle (bit `0x20` components)? Could it disable
  interaction/collision of any entity?
- Static furniture: is it in the client registry at all, and is there a render/collision component to
  switch off? Where is `ToggleSpawnedObjectsDisabled` handled?
- Is destruction (§3b) persisted / replicated to a re-streamed area, and does it work on level
  furniture that is destructible?
- `+0x5248` / `+0x5278` of the aim component: confirm hit point and generic entity target in game.
- Phase worlds: a CAP in a phase world uses that world's `+0x88` manager and `+0x178` registry; the
  `ActivateGhost` hook covers all worlds, the registry walk must use the player's world.
