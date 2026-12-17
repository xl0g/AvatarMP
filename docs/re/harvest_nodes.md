# Harvest nodes shared by all players (static analysis)

Goal: the MP server owns every harvest node's state (available / harvested until T). All players see
the same plant picked or regrown. A harvest counts only if the node is available. The yield and the
quality come from the server.

- **Build:** current game build 6afc9cd7 (`_external/re/new/afop_dump.exe`). Every address below is for
  it unless marked "old" (69bc83b2, the Ghidra project).
- **Porting:** in `0x1409…–0x1433…` code moved +0x20 between the two builds. Each address was ported
  with `tools/re/port.py`, or read from a call site or vtable in the new dump.
- **Tags:** **[code]** = read in decompiled or disassembled code. **[inferred]** = deduced. **[live]** =
  measured earlier (cited). Nothing in this note was run in game.
- **Background:**
  - `harvest_food_craft.md` §1 (old addresses): the grant path.
  - `level_entities.md` §2: registry and uids.
  - `world_control.md` §2: the prop system.
  - `docs/design/inventory_status_2026-12-10.md` §3.1–3.3.
- **Thread:** everything here runs on the game's **server** thread (the in-process server, `s ` in the
  console) unless noted.

---

## 0. Answers in short

| Question | Answer | Conf. |
|---|---|---|
| What is a plant? | A **dynamic prop** spawned by the **Object Spawner** (`OS = *(reg+0x108)`). It spawns at a **harvest spawner point**: a graph node of a level entity that carries a `blue:ObjectSpawnerComponent`. | High [code] |
| Stable id across clients | **(spawner entity uid or GUID, point index)**. The spawner is a level entity: its uid and GUID come from the level's GUID table, so they are the same everywhere. The point index is the point's position in the component's point list (graph data order). The plant's own registry uid is allocated at spawn from its position (`0x141487DB0`), so it **differs between clients and between spawns**. | High [code] for the fields; the cross-client equality is [inferred] from data, see §6 check 3 |
| Plant species at a node | **Fixed by level data:** the point's harvestable config id (`point+0x60`) gives the prop and the item type. | High [code] |
| Rarity at a node | **Random per spawn, per client:** `Decide` rolls a tier 0..3 with an RNG seeded from a xorshift value re-drawn on every player move. Whether the point spawns at all also comes from that roll. So **two clients may show a different tier, or a plant on one and none on the other.** | High [code] |
| Harvested state / regrow timer | **None found in C++.** `Grant` and the action-complete functions do not touch the plant. The OS keeps only "what is spawned now" (`W+0xB8` record per spawner). It despawns points beyond 153.6 m and re-rolls them on the next approach (spawn radius 128 m). So the game regrows by streaming. How the picked plant disappears is not in the C++ path: see §3 and live check 2. | High [code] (absence in the paths read); medium overall |
| Gate a harvest | `PlayerHarvest::Grant(*(P+0x7D8), r)` **`0x140F53CD0`**. Node = the OS uid of the harvested object (`uid(obj+0x68)`), mapped to (spawner, point) by our own map filled from **`OS::PersistSpawn` `0x1412B80A0`**. | High [code] |
| Block a node from spawning (streaming) | Hook **`HarvestSpawnerPoint::Decide` `0x1412C2F60`** (vtable `0x145AFBF48` slot 3): return false with `res+0 = -1`. Every spawn, including on stream-in, goes through it. | High [code] |
| Remove a visible plant now | **`OS::DespawnPoint(OS, point)` `0x14132A920`**: despawns the prop (`PropSys::Despawn`) and drops the spawn record. The point stays "processed", so it does not respawn while a player stays within 153.6 m. | High [code] |
| Regrow while a player stands near | Remove the point from the processed list `OS+0xE0` and from the active set `OS+0xC0` (`0x141329400`). The next tick re-queues it and calls `Decide` again. Or wait for the next stream cycle. | Medium [code + inferred] |

---

## 1. Harvest nodes: the Object Spawner

### 1.1 The pieces [code]

| What | Address | Notes |
|---|---|---|
| `OS` = `*(reg+0x108)`, `reg = *(W+0x178)`; getter `0x1414F1D20` | ctor `0x14129CEB0`, dtor `0x1412B2B20` | vtable `0x145AFBF70`: one virtual, the dtor. Size 0x168. |
| Graph component `blue:ObjectSpawnerComponent` | descriptor `0x145AFBE98`, node vtable `0x145AFBC10`, Execute **`0x1412EA790`** | collects the point nodes on its pins 1..n and gives each its index; registers the list in the registry (below) |
| Graph node `blue:HarvestSpawnerPointNode` | descriptor `0x145AFBBB0`, node vtable `0x145AFB920`, Execute `0x142793AD0`, create (vtable `+0x280`) `0x1412CC5F0` | creates a **HarvestSpawnerPoint**: pins = transform, harvestable config id (into `*(realm+0x418)`), "disabled" (pin 6) |
| Graph node `blue:ObjectSpawnerPointNode` | descriptor `0x145AFB8C0`, node vtable `0x145AFB630`, Execute `0x142794E90`, create `0x141313890` | generic object point (not harvest), kind 1 |
| Registry notification | `Registry::OnEntityAdded` `0x1415182F0` → type id `*(u32*)0x148DD5A38` → `OS::OnEntityAdded(OS, uid, list)` **`0x141313670`** | adds each point with index ≠ -1 to the point grid `OS+0x98` (cell 256 m) |
| | `Registry::OnEntityRemoved` `0x141518A90` → `OS::OnEntityRemoved` `0x141313820` (lock) → `0x14133F380` | drops the point from the queue/processed lists and the active set, calls `DespawnPoint` for each, erases `OS+0x128[uid]` |
| Baked level data | asset type `ObjectSpawnerData`, extension `lookup`, folder `objspawnleveldata` (descriptor `0x148DF97B0`) | reader not followed |
| Script nodes | `Script:GetSpawnedObjectsForEntity` Execute `0x1412EB460`; `Script:ObjectSpawnListener` (node vtable `0x145AEB668`, Execute `0x1412EBED0`); spawn listener add `0x1412C8C10` | the first one confirmed "spawned object = prop of the owner `OS+0x128[spawnerUid]`" |

**Registry component of type `*(u32*)0x148DD5A38`** (written by `0x1412EA790` through
`AddComponent 0x14289B920`, read with `Registry::GetComponent(reg, type, spawnerUid)` `0x1428BDBC0`) [code]:

```
struct SpawnerPointList { SpawnerPoint** arr; u32 count; u32 capacity; };   // arr[i]->index == i
```

The point index is assigned in `0x1412EA790` as the running count while the pins are walked. Points
the component rejects stay at -1: component pin 0 set, a point with `+0x5C == 0x7FFFFFFF`, or a
position that fails `0x142A7E350` / `0x140ED0E30`. **So `arr[i]->index == i` for every valid point**,
and the order is the graph's pin order [code].

### 1.2 `SpawnerPoint` (0x70 B, refcounted) [code: create functions above]

| Off | Harvest point (vtable `0x145AFBF48`) | Object point (vtable `0x145AFBEF8`) |
|---|---|---|
| `+0x00` | vtable (base `0x145AE0F48`) | same |
| `+0x08` | u32 refcount | same |
| `+0x10..+0x4F` | transform (rows, position `+0x40`) | same |
| `+0x50` | `PropSpawnInfo*` = `config+0xC0` (the plant prop) | `PropSpawnInfo*` (pin) |
| `+0x58` | u32 **spawner entity uid** | same |
| `+0x5C` | u32 **point index** (-1 invalid, `0x7FFFFFFF` disabled) | same |
| `+0x60` | u32 **harvestable config id** (`*(realm+0x418)` table, lookup `0x1423B3CA0`; config `+0x40` float / `+0x44` u8 loser's-luck add) | u8 fixed choice, `+0x61` u8 has-fixed-choice |
| vf `+0x10` | `Kind(out)` → 2 (`0x1412FB020`) | → 1 (`0x1412FB010`) |
| vf `+0x18` | **`Decide(point, res)` `0x1412C2F60`** | `Decide` `0x1412C2DA0` |

`Decide` result (`res`, built by `0x1427FAA90(&res, overrideArea, spawnerUid, &pos)`) [code]:
- `+0x00`: u32 choice. For a harvest point this is the **rarity tier 0..3**; -1 means do not spawn.
- `+0x04`: u8 "spawn as a prop now". The harvest `Decide` always sets it.
- `+0x08`: `float*` loser's-luck accumulator.
- `+0x18`: the RNG.

Harvest `Decide`:
1. Gets the config (`point+0x60`).
2. Draws a float.
3. Walks tiers 0..3, accumulating weights with the loser's-luck bonus.
4. Checks the tier's max amount for this spawner (`0x1427BBC40(ctx, spawnerUid, &tier)`, `0x14244B1F0`).
5. Returns `res+0 != -1`.

HarvestableConfig fields (strings at `0x145D9D130`): `myHarvestedItemTypeUID`, `myDynamicPropSpawnInfoUID`,
`myDefaultSpawnRatioGroup`, `mySpawnScenarios`, `myMaxAmount`, `myUsesLosersLuck`, `myGraphObjectFilepath`,
`myParentProp`, `myResourceSlots`, `myCodexEntry`. **There is no respawn or regrow duration.**

### 1.3 `ObjectSpawner` layout [code: ctor, tick, update, despawn]

| Off | Meaning |
|---|---|
| `+0x20` | world `W` |
| `+0x40` | u32 spawn seed. On every tick where a player moved, it is re-drawn from the global xorshift128 `0x14324A7D0`. Per point the RNG is seeded with `seed + point index + spawner uid` (`0x14326FA80`, stub). |
| `+0x48` | per-spawner tier counts. Add: `0x142760C70`. Remove: `0x14280CAE0`. Used for `myMaxAmount`. |
| `+0x60`, `+0x88/+0x90` | override-area grid; `VolumeModifier_ObjectSpawnerOverrideArea` volumes |
| `+0x98` | **point grid**. Entries `{float pos[3]; SpawnerPoint* p}`. Query `0x1412834A0`. |
| `+0xC0` | **active-point set** (queued or processed). Insert `0x141304A30` (true if new). Erase `0x141329400`. |
| `+0xD0 / +0xD8` | **queue**. Entries 0x20 B: `{pos[3], pad, +0x10 SpawnerPoint*, +0x18 min dist²}`. |
| `+0xE0 / +0xE8` | **processed list**, same entries: points spawned or tried. |
| `+0xF0 / +0xF8` | player positions of the last tick |
| `+0x100` | float spawn radius = **128.0**. Despawn at radius² × 1.44 (`0x145B02608`), i.e. **153.6 m**. |
| `+0x108`, `+0x118` | deferred spawns (object points that do not spawn at once; not harvest) |
| `+0x128` | map spawner uid → **prop owner** (0x38-B entries; find `0x1412F7820`, find-or-insert `0x1412A4F50`). The owner of every prop the spawner made. |
| `+0x138` | lock. Lock `0x1432DDA90`, unlock `0x1433083C0`. Held by the tick and by `OnEntityAdded/Removed`. |

### 1.4 The tick [code]

**`OS::Tick(OS)` `0x1413459F0`**:
1. Collects `+0x94` of the world's players (`0x142A665D0(W)`).
2. Sets `moved` when one moved enough or the count changed.
3. Under the lock, runs `DespawnFar(OS, moved, pos)` `0x141346800`, then `Update(OS, moved, pos)` `0x141347A20`.

The frame marker is `WorldModel_Blue_Late_UpdateObjectSpawnerSystem` [inferred].

**`Update`**:
1. If `moved`: re-draws the seed. Queries the grid around each player (radius 128 m). Each point that is
   new in the active set goes into the queue.
2. Drops queued points that are out of range.
3. Then, in a 2 ms budget per tick, for each queued point (moved to the processed list first):
   ```
   seed RNG(OS+0x40 + p->index + p->spawnerUid)
   res = 0x1427FAA90(override area at p's position, ...)
   if (!p->Decide(&res)) continue;                                   // call [rax+0x18] at 0x1413481C4
   uid = 0x141487DB0(reg, &uid, &p->pos, phase)                       // new runtime uid near the position
   0x142760BF0(OS, uid, p->spawnerUid, &res.choice, p->configId)      // spawn record {rarity, config} (stub)
   if (OS::SpawnProp(OS, p->info, &p->xf, uid, p->spawnerUid))        // 0x141308CB0
       OS::PersistSpawn(OS, &p->pos, p->spawnerUid, uid, (u8)p->index, &(u8)res.choice);  // 0x1412B80A0
       0x142760C70(OS+0x48, p->spawnerUid, &choice)
   else 0x14280DDD0(OS, uid)                                          // free the uid
   ```

**`DespawnFar`**: processed points farther than 153.6 m from every player → `DespawnPoint(OS, p)`,
erase from the active set, remove from the processed list.

**`OS::SpawnProp(OS, info, xf, uid, spawnerUid)` `0x141308CB0`**:
- It builds a `PropSpawnReq` (`world_control.md` §2b): prop UID `{0,0}`, entity id = `uid`,
  transform = `*xf`, info, owner = `OS+0x128[spawnerUid]`.
- It calls `PropSys::SpawnDynamic(*(W+0x4A0), &req)` `0x141555100`.
- Both callers pass `xf = &point->xf` (`point+0x10`).

**`OS::PersistSpawn` `0x1412B80A0`**:
- It writes an entry into the world's persistence object `*(W+0xB8)` (getter `0x14107B810`, the save
  object of `world.md` §4).
- The record is per spawner: key `0x14273BC30(tmp, spawnerUid)`, record `0x141285090`.
- Entry (0x10 B, vtable `0x145AFC860`): `+0x08` u32 object uid, `+0x0C` u8 point index, `+0x0D` u8 choice.
- Then it marks the record dirty (`vf+0x10`) and calls `0x1427E8FE0` (stub).

**`OS::DespawnPoint(OS, p)` `0x14132A920`**:
1. Finds the spawner's record in `*(W+0xB8)` and the entry with `+0x0C == p->index`.
2. Takes the choice back from `OS+0x48`.
3. If the uid is not a deferred spawn: finds the prop (`0x1414E11F0(propSys, out, &uid)`) and calls
   `PropSys::Despawn(propSys, {propUid, owner})` `0x1414C43E0`. It erases the owner when its prop list is empty.
4. Removes the entry (`0x14280C490`, which also appends the index to a byte list at record `+0x28+0x28`).
5. Marks the record dirty and calls `0x1427E8FE0(OS, spawnerUid, uid, &0)`.

**It does not touch the processed list or the active set.**

### 1.5 Identity, in short [code + inferred]

- **Stable key:** the spawner uid (`point+0x58`) or its GUID (`Registry::GetGUID(reg, out, uid)`
  `0x1414F6370`), plus the point index (`point+0x5C`).
  - The game itself keys the spawn record by `(spawnerUid, index)`, and seeds the RNG with
    `spawnerUid + index`.
  - Prefer the GUID on the wire. Keep the uid as a cache (`level_entities.md` §2d).
- **The plant's uid (kind 2/3) changes at every spawn.** `OS::GetHarvestedItemType(OS, uid)`
  `0x1427B16C0` (stub) reads the spawn record `{+4 rarity, +8 config}` of that uid. This is the uid that
  `Grant` gets from the harvested object: `0x1428C5B20(obj+0x68)`.
- Because the uid changes, map it back to the node with our own table, filled by a hook on
  `PersistSpawn`: uid → `(spawnerUid, index, choice, pos)`.

---

## 2. The harvest flow, and where to gate it [code]

| Step | Function | What |
|---|---|---|
| Interaction start | `0x140C0BED0` | Resolves the target ref (`ctx+0x10`, 16 B `{u64, u32, u32 provider}`) through `*(W+0x1B0)`. Writes the harvest point into the player's interaction data. Calls `(*(P+0x798))->vf+0x28(comp, node+0xC0, recordUid, 0)` with the registry record of the object (`0x141D55BA0` = `Registry::Find(reg, uid(obj+0x68))`). |
| Action complete (on-foot class) | `0x140AFDCD0` / `0x140C0D340` | `ResolveObjectRef(*(W+0x1B0), &h, ctx+0x10)` `0x140A02730`. If resolved → `0x140B8FD40`. Returns 6 (done). |
| Result + grant | `0x140B8FD40` (twin `0x141313E00`) | `HarvestResult::Init(r, h, kind 3, score = *(*(P+0x798)+0xB4), type = node+0xF8)` `0x140DB6CE0` → **`PlayerHarvest::Grant(*(P+0x7D8), r)` `0x140F53CD0`** → interaction-point reward (reason 0x20) → environment progress `0x140F5DA80` |
| Other grant callers | `0x140B93FB0` (mounted, kind 4), `0x1412DB4D0` (`Harvest Blue Entity Action`, kind 2), `0x141496EA0` (trigger reaction, kind 1) | same `Grant` |
| Item creation | `CreateHarvestItem` `0x140E426E0` → quality `0x1423C11A0` (uses the object's registry record, i.e. the rarity) | `AddHarvested` `0x1412B7270` → `AddItem` reason 0x18 |

- `HarvestResult` layout: `harvest_food_craft.md` §1.3. Fields used: `r+0x50` handle (`+8` = object),
  `r+0x58` kind, `r+0x5C` score, `r+0x60` item type, `r+0x30` position when `r+0x40 != 0`.
- **None of the functions above despawns, flags or times the plant** [code].
- **The gate is a `Grant` hook:**
  1. `uid = 0x1428C5B20(tmp, obj+0x68)` → our map → node key.
  2. Item type = `r+0x60`, or `0x1426CAD60(W, r+0x50)`.
  3. Report the harvest and do not call the original.
- Kind 4 (flying harvestables, `blue:FlyingHarvestableComponent`) and kind 1 may not be OS points: when
  the uid is not in our map, key them by `(item type, position rounded to 0.5 m)` (the
  `inventory_status` fallback) [inferred].

---

## 3. How the picked plant disappears (open)

The candidates below are in the code. Which one runs on a harvest is the first live check (§6, check 2).

- `blue:RemoveHarvestPointNode` (Execute `0x142796190`) calls `(*(entity+0x288))->vf+0x10()` on the
  entity of pin 0. A graph node the plant's interaction graph can run (`myGraphObjectFilepath`) [code].
  The class at `+0x288` was not identified.
- `PropSys::Despawn` `0x1414C43E0` has 13 callers. None of those read is a harvest path; the OS one is
  `DespawnPoint` [code].
- `SetHarvestInteractionEnabled(x, const u32 ref[4], u8 on)` `0x1415500D0` → `0x14154FFB0`.
  - It resolves `ref` through `*(W+0x1B0)` (`0x140D8FD80`).
  - It keeps a per-object override record (`+0x58` enabled, default `obj+0x1B8`) and notifies.
  - Callers: the carcass path (`0x140B88AE0`, `0x140B90400`), a script node `0x1412E4FA0` (list of refs +
    bool), trigger reactions (`0x1414A7EF0`, `0x1414CD4C0`) and others [code].
- If none fires, the plant stays as a prop and only its interaction or state changes. `PropState` is a
  replicated system (`Script:ScriptPropStateFlagsModifier`) [inferred].

Whatever the mechanism, the design in §5 does not depend on it:
- On other clients the plant goes away through `DespawnPoint`.
- On every client it cannot come back while harvested, because `Decide` is refused.

### 3.1 Not the same system: world loot sources

- Placed, fixed loot (crates and the like) belongs to another system:
  - `blue:InteractionWorldLootSourceActionNode`, `EntityTriggerReaction:ExhaustWorldLootSource`,
    `TriggerCondition:LootSourceAvailableCondition`.
  - A registry manager keeps its instances (vtable `0x145B819B0`, `harvest_food_craft.md` §1.6); its
    visual despawn is `0x1415127A0`.
- Its state **is saved per player:**
  - `myLootSources` holds `myExhaustedUIDs` and `myExhaustedStatisticRewardUIDs` (writer `0x140FB35A0`).
  - `myTimedStates` / `myExhaustedStates` (`0x140A341B0`).
  - Debug reset: `Blue_ResetAll_LootSources`.
- These are level uids, so they are stable. They can be shared the same way later. Not followed here.

---

## 4. Streaming

- A spawner is a level entity. When its sector streams in, `OnEntityAdded` adds its points to the grid.
  The OS only spawns points within 128 m of a player and despawns them beyond 153.6 m.
- Each (re)spawn runs `Decide` again: a new random tier, and possibly no plant [code].
- **Applying server state at stream-in needs one hook only:** `HarvestSpawnerPoint::Decide`
  `0x1412C2F60`. Every spawn of a harvest point goes through it (vtable slot 3, called at `0x1413481C4`).
  No per-entity stream-in hook is needed.
- The OS gathers player positions with `0x142A665D0(W)`. If our remote characters' server agents count
  as players there, plants also spawn around them on each game. That is harmless, but check it live
  (§6 check 6) [inferred].

---

## 5. Implementation plan

### 5.1 Node key and server state

- **Key:** `<spawner GUID hex>:<point index>`. Also send the spawner uid as a hint: it is equal on every
  client for level entities.
- **Server table:** `harvested[key] = untilMs`, plus optionally `rarity[key]` per regrowth cycle.
- **Regrow time:** in the resource config, per item type, with a default of, say, 10 minutes.
  The game has no value to copy.
- **Messages:**
  - `hv:harvest {key, uid, itemType, kind, score, pos}`, client → server.
  - `hv:state {key, untilMs}`, server → all, on change.
  - `hv:all [{key, remainingMs}]` on join.
- **Server checks for `hv:harvest`:**
  - The node is not harvested.
  - The player is near `pos`, from the server's own synced position.
  - The existing rate limits (`resources/inventory/server/main.js`, `judge`).
- **Server decision:**
  - Count and quality (0..1) from the node's item type and rarity.
  - Mark the node until `now + regrow`, broadcast it, credit the inventory. The existing `inv:items`
    sync puts the count in the game.

### 5.2 Game module (all new addresses into `sdk/addresses.inl`, typed SDK classes)

1. **SDK classes.**
   - `C_ObjectSpawner` (§1.3), `C_SpawnerPoint` (§1.2), `C_SpawnerPointList`.
   - Addresses:
     - Functions: `OS_PersistSpawn 0x1412B80A0`, `HarvestPoint_Decide 0x1412C2F60`,
       `OS_DespawnPoint 0x14132A920`, `OS_SetErase 0x141329400`, `Registry_GetComponent 0x1428BDBC0`,
       `Registry_GetGUID 0x1414F6370`, `Guid_ToUid 0x1428C5B20`, `OS_Lock 0x1432DDA90`,
       `OS_Unlock 0x1433083C0`, `PlayerHarvest_Grant 0x140F53CD0`.
     - Data: `OS point type id 0x148DD5A38`.
     - Vtables: `0x145AFBF48`, `0x145AFBEF8`.
2. **Hook `OS_PersistSpawn`.** After the original, store
   `uid → {spawnerUid, index, choice, pos, time}` in a map on the server thread. Overwrite on reuse.
   Optionally drop entries in a `DespawnPoint` hook.
3. **Hook `HarvestPoint_Decide(point, res)`.**
   1. Compute the key from `point+0x58` (GUID cached per uid) and `point+0x5C`.
   2. If the server marks it harvested and now < until: `*(u32*)res = -1`, return false.
   3. To make every client show the same plant: call the original, then force the server's choice.
      Available → `*(u32*)res = serverRarity; *(u8*)(res+4) = 1;` return true. This also overrides the
      random "no plant".
   4. Without a server rarity, leave the original result.
4. **Hook `Grant`.** This replaces the reason-0x18 trust in `inventory_watch.cpp`.
   1. Resolve the node via the map (§2), send `hv:harvest`, and do not call the original.
   2. `SetLatestHarvest(harvComp, 0, score)` `0x140F5F960` keeps the UI quiet.
   3. While the server path is being built, keep today's capture mode as a fallback switch.
5. **Apply `hv:state` (harvested), server thread.**
   1. `list = GetComponent(reg, *(u32*)0x148DD5A38, spawnerUid)`. If `list` and `index < list->count`
      and `list->arr[index]->index == index`, then `OS_Lock(OS+0x138)`,
      `DespawnPoint(OS, list->arr[index])`, `OS_Unlock`.
   2. Do nothing when the spawner is not streamed: `Decide` covers that case later.
   3. The harvester's own game has already removed its plant.
6. **Apply regrow (`untilMs` passed or `hv:state` with 0).**
   - v1: nothing. The plant comes back on the next approach (more than 153.6 m away, then back).
   - v2, under the lock: if the point is in the processed list `OS+0xE0` and no live uid in our map
     points to it, remove its entry (swap with the last, `--count` at `+0xE8`, as `0x14133F380` does)
     and erase it from the active set (`0x141329400(OS+0xC0, &point)`). The next tick re-queues it and
     `Decide` lets it spawn.
7. **Regression guard (project rule):**
   - A check, e.g. `harvest.node_state`: the server-harvested nodes around the player have no live prop.
   - A `MUST_PASS` test phase that harvests one node, then verifies `hv:state` and `DespawnPoint` on the
     same game.
8. **Quality:**
   - `CreateHarvestItem` uses the object's spawn record (rarity) and the environment.
   - For server quality: the server sends the value, and the game module creates the item with
     `MakeItemInfo` + `info+0xC = value` + factory (`harvest_food_craft.md` §1.4).
   - Or keep counts only (wallet items carry no per-item value; `inventory_status` §1.1).

---

## 6. Live checks for the main session

**Trace set** (save it as `AvatarMP/trace_sets/harvest_nodes.txt`; absolute addresses are taken as
RVAs from the image base, `code/client/src/core/call_trace.cpp`):

```
# Harvest nodes (docs/re/harvest_nodes.md). Server thread.
1412C2F60 HarvestPoint_Decide      # rcx point (+0x58 spawner uid, +0x5C index, +0x60 config), rdx res
141308CB0 OS_SpawnProp             # rcx OS, rdx info, r8 &point->xf, r9 uid
1412B80A0 OS_PersistSpawn          # rcx OS, rdx &pos, r8 spawner uid, r9 uid
14132A920 OS_DespawnPoint          # rcx OS, rdx point
1414C43E0 PropSys_Despawn          # rcx propSys, rdx req {propUid[2], owner, layer}
14154FFB0 HarvestInteraction_Set   # rcx system, rdx ref, r8b on
142796190 RemoveHarvestPoint_Exec
140F53CD0 PlayerHarvest_Grant      # rcx harvComp, rdx HarvestResult
```

1. **Spawns are OS props.**
   1. Run `trace harvest_nodes`, walk into fresh ground, then `untrace`.
   2. Expect bursts of `HarvestPoint_Decide` → `OS_SpawnProp` → `OS_PersistSpawn`, all three from
      `afop+0x134xxxx`.
   3. For one `OS_PersistSpawn`, note `r8` (spawner uid) and `r9` (uid).
   4. Read the point: `s rq <rcx of the Decide just before>+0x58` and `+0x5C`, `+0x60`, and the
      position with `s rf <point>+0x40 3`.
2. **What removes a picked plant.**
   1. With the trace on, harvest one plant.
   2. Expect one `PlayerHarvest_Grant`. Then see which of `PropSys_Despawn`, `OS_DespawnPoint`,
      `HarvestInteraction_Set`, `RemoveHarvestPoint_Exec` fires, and its `from afop+…` caller.
   3. Note whether the plant mesh disappears at once.
   4. Also check that `uid(obj+0x68)` in `Grant` equals the `r9` of that plant's `OS_PersistSpawn`:
      `s let o [[rdx+0x50]+8]`, then `s call 0x1428C5B20 <scratch 8 B> o+0x68` (it returns a pointer to
      the u32 uid). Cross-check the GUID with `GetGUID(reg, <scratch 16 B>, uid)`:
      `s call 0x1414F6370 <reg> <scratch> <uid>`, then `s rq o+0x68 2`.
3. **Stable key.**
   1. Note `(spawner uid, index, position, config)` for 3 plants.
   2. Walk more than 160 m away and come back. Expect the same `(spawner uid, index)` at the same
      position and config, with a **new** uid (and maybe another tier in `res+0`).
   3. Repeat after a game restart.
   4. Never run a second game instance.
4. **Despawn on demand.**
   1. Get the point of a visible plant (check 1), then:
      `s let os [[sw+0x178]+0x108]`, `s call 0x1432DDA90 os+0x138`, `s call 0x14132A920 os <point>`,
      `s call 0x1433083C0 os+0x138`.
   2. Expect the plant to disappear and stay away while you remain within 150 m.
   3. Walk away and back. It may come back: today nothing refuses `Decide`.
5. **Registry list.**
   1. `s call 0x1428BDBC0 <reg> <[0x148DD5A38] as u32> <spawner uid>` → `rax`.
   2. `s rq rax 2`: `arr`, then `count | cap`.
   3. Check `[[arr]+i*8]+0x5C == i`, and that the point found in check 1 is in it.
6. **Who counts as a player for the OS.**
   1. Run `s call 0x142A665D0 <sw>` with a remote character spawned.
   2. Read the list (`+0` pointer, `+8` count).
   3. If our `c0` is in it, plants spawn around remote players too.
7. **Fixed species.** For two different plants of one spawner, `+0x60` (config) must match the item
   granted (`inventory add:` line) on every visit.

---

## 7. Open questions

- The removal mechanism of a picked plant (§3). It decides whether the harvester's own game needs
  `DespawnPoint` too.
- `0x142760BF0`, `0x1427E8FE0`, `0x1427B16C0`, `0x14273BC30`: stubs into virtualised code. Their
  behaviour is inferred from their callers.
- Whether `*(W+0xB8)` spawn records reach the save file. They are removed on despawn, so they carry
  nothing across sessions anyway.
- The class at `entity+0x288` used by `RemoveHarvestPoint`.
- The object-point deferred path (`0x14131ED00`, `0x14133BAE0`: non-harvest objects, `res+4 == 0`).
