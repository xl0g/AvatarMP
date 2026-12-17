# Harvest nodes shared by all players (static analysis, draft)

Goal: the MP server owns every harvest node's state (available / harvested until T), all players see the
same plant picked or regrown, a harvest counts only if the node is available, the yield and quality come
from the server.

Build: **current game build 6afc9cd7** (`_external/re/new/afop_dump.exe`). All addresses below are for
it unless marked "old" (69bc83b2, the Ghidra project). In `0x1409…–0x1429…` code moved +0x20 between
the two builds; every address here was ported one by one with `tools/re/port.py`.
Tags: **[code]** read in decompiled or disassembled code, **[inferred]** deduced, nothing here was run.
Background: `harvest_food_craft.md` §1 (old addresses), `level_entities.md` §2 (registry, uids),
`world_control.md` §2 (prop system), `docs/design/inventory_status_2026-12-10.md` §3.1–3.3.

---

## 1. What a harvest node is

### 1.1 The Object Spawner spawns plants as dynamic props of the prop system [code]

- `OS = *(reg+0x108)`, `reg = *(W+0x178)`. Ctor `0x14129CEB0`, dtor `0x1412B2B20`, vtable `0x145AFBF70`
  (one virtual: the destructor; everything else is called directly). Size 0x168.
- The level places **spawner entities**: level entities with the graph components
  `blue:ObjectSpawnerComponent`, `blue:ObjectSpawnerPointNode`, `blue:HarvestSpawnerPointNode`
  (registered in `0x1412BF120`; descriptor vtables `0x145AFBE98`, `0x145AFB8C0`, `0x145AFBBB0`).
  They are kind-0 level entities: their uid and GUID come from the level's GUID table and are the
  same on every client (`level_entities.md` §2d).
- The registry notifies the OS when such an entity streams in or out [code]:
  - `Registry::OnEntityAdded` `0x1415182F0` → component type id `*(u32*)0x148DD5A38` →
    **`OS::OnEntityAdded(OS, uid, compList)` `0x141313670`**: under the lock `OS+0x138`, for every
    component with `comp+0x5C != -1`, adds its position (`comp+0x40`) to the dirty-area grid at
    `OS+0x98` (`0x1413050C0`; 1024 buckets, cell 256 m; a second grid at `OS+0x40`, cell 128 m).
  - `Registry::OnEntityRemoved` `0x141518A90` → **`OS::OnEntityRemoved(OS, uid, comp)` `0x141313820`**
    → `0x14133F380` under the same lock.
- The spawn data is baked per level: asset type **`ObjectSpawnerData`**, extension `lookup`, folder
  `objspawnleveldata` (type descriptor at `0x148DF97B0`) [code: strings; reader not followed].
- `OS+0x128` is a map keyed by the **spawner entity uid** (entries 0x38 B, value object with a vtable
  at `+0x08`; count `OS+0x130`) [code: dtor and the node below].
- **What gets spawned is a prop**: `Script:GetSpawnedObjectsForEntity` (Execute `0x1412EB460`, node
  vtable `0x145AFC4C0`) reads the spawner uid, finds its entry with `0x1412F7820(OS+0x128, &uid)`, then
  asks the prop system `PropSys = *(W+0x4A0)` for the props of that entry (`0x1414F52C0(propSys, entry,
  &outArray)`). The objects a player harvests are those props (prop vtable `0x1458E29F8`, registry uid
  at `prop+0xF8`, GUID handle `prop+0x28`, `*(h+0x18)` = prop UID; `world_control.md` §2b).
- Spawned props get runtime registry uids (kinds 2/3, `level_entities.md` §2a); their GUID is in the
  registry's runtime map `reg+0x80`. The per-object spawn record `{+4 rarity, +8 config id}` is read by
  `OS::GetHarvestedItemType` `0x1427B16C0` (jmp stub into virtualised code).

## 2. The harvest flow (on the game's server thread) [code]

| Step | Function (new) | What |
|---|---|---|
| Interaction start | `0x140C0BED0` | resolves the target ref (`ctx+0x10`, 16 B `{u64, u32, u32 provider}`) through `*(W+0x1B0)`; provider 2 = `*(*(W+0x1B0)+0x28)`. Writes the harvest point into the player's interaction data. Calls `(*(P+0x798))->vf+0x28(comp, node+0xC0, recordUid, 0)` with the registry record of the object (`0x141D55BA0` = `Registry::Find(reg, uid(obj+0x68))`). |
| Action complete | `0x140AFDCD0` / `0x140C0D340` (on-foot class) | `ResolveObjectRef(*(W+0x1B0), &h, ctx+0x10)` `0x140A02730`; if resolved → `0x140B8FD40` |
| Build result + grant | `0x140B8FD40` (twin `0x141313E00`) | `HarvestResult::Init(r, h, kind 3, score = *(*(P+0x798)+0xB4), type = node+0xF8)` `0x140DB6CE0` → **`PlayerHarvest::Grant(*(P+0x7D8), r)` `0x140F53CD0`** → interaction-point reward (reason 0x20) → environment progress `0x140F5DA80` |
| Other grant callers | `0x140B93FB0` (mounted), `0x1412DB4D0` (`Harvest Blue Entity Action`), `0x141496EA0` (trigger reaction) | same `Grant` |
| Item creation | `0x140E426E0` `CreateHarvestItem` → quality `0x1423C11A0` | then `AddHarvested` `0x1412B7270` → `AddItem` reason 0x18 |

Neither the complete functions nor `Grant` touch the plant: no despawn, no flag, no timer
[code]. What removes the plant is not in this C++ path (see §3).

## 3. Leads on plant state (to be refined)

- `blue:RemoveHarvestPointNode` (Execute `0x142796190`) calls `(*(entity+0x288))->vf+0x10()` on the
  entity of pin 0 [code]: a graph node the harvest interaction graph can run after the action.
- `SetHarvestInteractionEnabled(x, const u32 ref[4], u8 on)` `0x1415500D0` → `0x14154FFB0`: resolves
  `ref` through `*(W+0x1B0)` (`0x140D8FD80`), keeps a per-object override record (`+0x58` enabled byte,
  default `obj+0x1B8`), notifies [code].
- Save fields seen: `myExhaustedUIDs`, `myExhaustedStatisticRewardUIDs` (writer `0x140FB35A0`),
  `myExhaustedStates` (`0x140A341B0`), `myLootSources` (loot sources, not plants yet).
