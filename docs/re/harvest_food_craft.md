# Harvesting, carcass loot, food, crafting, feeding (static analysis)

Same build and conventions as `item_catalog.md` (`afop_dump.exe`, image base `0x140000000`, addresses are
preferred-base VAs). **[code]** = read in decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game. Patterns are from `tools/re/sigmaker.py` on the dump (`?` = masked rel32);
re-check them on `afop.exe` before relying on them. "fragile" = the pattern contains a jump stub or a
call displacement.

Thread: everything that grants, removes or consumes items runs on the **server** thread (the in-process game
server, realm 3, `WorldOwner::Tick` hook). The client only plays the interaction and sends its result.

Common abbreviations: `P` = the player agent (server), `inv = *(P+0x210)`, `rep = *(P+0x7A8)` (replicator),
`W = P->vfunc+0x108()` (server world), `reg = *(W+0x178)` (world registry, `level_entities.md` §2).

---

## 0. Summary

| Topic | Answer | Conf. |
|---|---|---|
| **Single choke point for plant harvest grants** | `PlayerHarvest::Grant(harvComp = *(P+0x7D8), HarvestResult* r)` **`0x140F53CB0`**. Every non-animal harvest source ends here (on-foot harvest interactions, mounted/ikran harvest, the `Harvest Blue Entity Action` interaction node, a trigger reaction). It creates the item(s) with reason `HarvestWorld` (0x18) and adds them to `inv`. | High [code] |
| Which plant, which item | `r+0x50` = resolved object (`{refcounted handle, object}`), `r+0x60` = item type (from the interaction node, else from the object's Object Spawner config, `0x1426CAD40`), `r+0x58` = source kind, `r+0x5C` = harvest-interaction score (0 = failed). | High [code] |
| Quality | Item "value" (`info+0xC`, 0..1) = `0x1423C1180(ctx)` over the item type's harvestable-environment preset (`type+0x1A0`): position, direction, world, player, interaction score → time of day / weather / altitude factors. Factors met are attached to the item (`0x1426AB3B0`, list at `item+0x30`). Bonus copies: player stats `0x128` (+ `0x177` for some types). | High (call shape) [code]; medium (factor semantics) [inferred] |
| Minigame result | Player component `*(P+0x798)`: `+0xB4` float score, `+0xD0` int stage/outcome (1..4), vfunc `+0x38` = finish. Written from the client's interaction (not traced). | Medium [code + inferred] |
| Suppress the game's grant | Hook `0x140F53CB0`: read `P = *(harvComp+8)`, `r+0x50/+0x58/+0x5C/+0x60`, send "harvested" to the MP server, and do **not** call the original (or call it with notifications off and remove the items). | High [code] |
| Animal carcass loot | `AgentHarvestable::Harvest(comp, P)` `0x140B903E0` (component on the dead NPC, vtable around `0x14597BAF8`) → `0x140B399E0` → **`RewardComp::Queue(*(P+0xB58), reward, ctx)` `0x1409531C0`** with reason `HarvestAgent` (0x19). Reward table = NPC config `+0x7B0` `+0x78/+0x80` (normal / clean-kill). Second carcass path `0x140B93240` (same reward call). | High [code] |
| Plant state (harvested / regrow) | Not resolved end to end. Two systems carry state: (a) the Object Spawner (`*(reg+0x108)`), which spawns the harvestable objects (runtime uids kinds 2/3) and knows their item type; (b) a registry component manager (vtable `0x145B819B0`) that keeps "loot/harvestable instances" and mirrors them into the **entity-state bits** of nearby level entities (`Harvested`, `Triggered`, `ItemAcquired`, `UsedInCooking`) via `EntityStates::SetBit`. Harvest itself does not call `SetBit` directly. | Medium [code + inferred] |
| Food: eat | Client sends the replicated message `0x1499A2170` (item instance id); server handler **`Inventory::OnRequestConsume` `0x140B3C380`** → `GetConsumeMode` `0x1428D82B0` → remove the marker item (`0x140AAB840`, pouch vfunc `+0x30`) and/or **take 1 from the wallet** (`0x140BD43C0` → wallet `Subtract` `0x14114ACF0`) → **`ApplyConsumeEffects(item, A)` `0x1412C8F80`** → `OnItemConsumed` `0x140B881D0` → reply with reason `RequestConsume` (0x3A). Never calls `AddItem`/`RemoveItem`, as seen live. | High [code] |
| Food stack count / effect | The stack count is the **wallet amount** `*(A+0x738)` keyed by `*(type+0x1A8)+0x18` (entry `+0x18` i64; Get/Set/Add/Subtract = store vfuncs `+0x38/+0x48/+0x68/+0x70`, `ammo.md` §1). Effects = consumable setup(s) of the type (`0x1428E24B0(*(realm+0x2A0), type)`), lists of GameplayEffect GUIDs applied through `*(W+0x2B8)` in `0x1412C8F80`. | High (calls) [code]; setup layout [inferred] |
| Crafting / cooking | Client message → `0x140B3C6E0` → **`Craft(comp, req)` `0x140B36200`**: recipe = `0x1428E2780(*(realm+0x200), req+0x30)`, ingredients = item ids `req+0x78` (count `req+0x90`), extra types `req+0x98`. Ingredients removed with `RemoveItem` reason `FieldCrafting` 0x1A / `AssemblyCrafting` 0x1B (`0x140C30150`); result created by `0x140ACA310`, or, for an instant consumable result (cooked meal, `0x142444CF0`), its effect is applied directly. | High [code]; cooking specifics [inferred] |
| Feeding / offering | Mount petting/feeding reward `0x140B3FA20` (reason `MountPetting` 0x21, via `0x1409531C0`). Offering basket `0x14283AAA0` removes the item with reason `Offering` 0x16. | High (calls) [code]; medium (names) [inferred] |

---

## 1. Harvesting plants

### 1.1 Enums (strings in the exe)

- Item add/remove reason (`0x145C42830`, full list): `10 Consume, 22 Offering, 23 Script, **24 HarvestWorld**,
  **25 HarvestAgent**, 26 FieldCrafting, 27 AssemblyCrafting, 28 UpgradeCrafting, 29 AssemblyCraftingFirstTime,
  32 InteractionPoint, 33 MountPetting, 34 GameplayEffect, 35 LootPile, 36 AcquiredFirstTime, 52 Reward,
  53 Overflow, 58 RequestConsume, 61 CraftingModify` (index = value) [code].
- Harvest quality factor (`0x145D6AE20`): `0 Invalid, 1 HarvestInteraction, 2 TimeOfDay, 3 WeatherCondition,
  4 HuntingPerformance, 5 BaseScore, 6 WindDirection, 7 ProximityToTag` [code: string].
- Harvest interaction animation type (`0x145D69D40`): `Undefined, Stick, Seed, Pod, Leaf, Flower, Fruit, Loot,
  Grab, Lift, Break, Pluck, QuickThrow`. Ritual harvesting (`0x145C832E0`): `Extended, Short, QuickGrab`.
- Entity-state bits (`0x145D69B20`): `0 Inspected, 1 Harvested, 2 RecipeAcquired, 3 RevealedByQuest, 4 Killed,
  5 Triggered, 6 UsedInCooking, 7 ItemAcquired`.

### 1.2 What a harvestable plant is [code + inferred]

- The interaction target is an **object reference** (16 bytes `{u64, u32, u32 provider}`) that the
  interaction context carries at `ctx+0x10`. `ResolveObjectRef(*(W+0x1B0), outHandle, ref)` `0x140A02710`
  turns it into a refcounted handle `{int* rc; object*}` (provider = `*(mgr+0x18 + ref.provider*8)`,
  vfunc `+0x10`). 112 callers: it is the generic "object id → object" service, not harvest-specific.
- The object has a 16-byte GUID at `obj+0x68`; `0x1428C5B00` packs it into a registry **uid**. Plants are
  runtime-created objects (uid kind bits 14–15 = 2 or 3, `level_entities.md` §2a) spawned by the
  **Object Spawner** system `OS = *(reg+0x108)` (ctor `0x14129CE90`, created in the server registry ctor
  `0x14145DD60`). `OS::GetHarvestedItemType(OS, uid)` `0x1427B16A0` (jmp stub, body virtualised) looks up the
  spawn record `{+4 rarity, +8 config id}` and returns the item type from the config table `*(realm+0x418)`
  (entry `(idx+4)*0x18`). The script node `Blue/Get Object Spawner Harvested Item Type` (Execute
  `0x142794B40`) and `Get Object Spawner Rarity` (`0x142794CC0`) use exactly these.
- `GetHarvestedItemType(W, objHandle*)` `0x1426CAD40` = `OS::GetHarvestedItemType(*(reg+0x108),
  uid(obj+0x68))` — what `Grant` uses when the interaction node did not name an item type.
- The player-side interaction runtime classes (one per harvest action node; Execute-like methods return a
  state 2..6) [code]:

| vtable (start) | update | complete → grant | notes |
|---|---|---|---|
| `0x14590AB48` | `0x140ADD870` (reads stage `*(P+0x798)+0xD0`) | `0x140C0D320` / `0x140AFDCB0` → **`0x140B8FD20`** | start `0x140C0BEB0` (resolves the target, writes the harvest-point position into the player's interaction data) |
| `0x145AF2888` | `0x1412DC820` | `0x14133CEB0` / `0x1412ECE20` → **`0x141313DE0`** | requires `+0x100` and `+0x108` set (two-stage ritual) [inferred] |

`0x140B8FD20` and `0x141313DE0` are twins (different member offsets): build the result with
`HarvestResult::Init(r, objHandle, &kind=3, score=*(*(P+0x798)+0xB4), itemType=node+0xF8/+0xB0)`
`0x140DB6CC0`, call `Grant`, store the score in `*(P+0x2D0)+0x100`, then if score > 0 queue an extra reward
(`*(realm+0x208)` lookup of `node+0xE0/+0x98`, reason `InteractionPoint` 0x20) and update the harvestable
environment progress `0x140F5DA60` (replicated block `0x1499A1EA0`, saved via `0x141146850`).

Other `Grant` callers [code]: `0x140B93F90` (mounted/ikran "flying harvestable", kind 4, score 1.0),
`0x1412DB4B0` (runtime class of the `Blue/Interaction/Action/Harvest Blue Entity Action` node, slot in
vtable `0x145BA01D0`, kind 2, score 1.0), `0x141496E80` (a trigger reaction, vtable `0x145B91410`: item type
GUID at `this+0x18`, kind 1, score 1.0, position = `P+0x94`).

### 1.3 `HarvestResult` (built by `0x140DB6CC0` / `0x140DB6CE0`) [code]

| off | field |
|---|---|
| `+0x00..+0x3F` | transform (position `+0x30`, direction `+0x20`); valid when `+0x40 != 0` |
| `+0x40` | u8 transform valid (else the object's own transform `*(obj)+0x10` is used) |
| `+0x50` | `objHandle*` (`+0x08` = the harvested object) |
| `+0x58` | u32 source kind: 1 trigger reaction, 2 Harvest Blue Entity Action, 3 on-foot harvest interaction, 4 mounted harvest |
| `+0x5C` | float harvest-interaction score (0 → failed harvest, no item) |
| `+0x60` | `ItemType*` to grant (0 → from the Object Spawner) |

### 1.4 `PlayerHarvest::Grant(harvComp, r)` `0x140F53CB0` [code]

`harvComp = *(P+0x7D8)` (`+0x08` = P; `+0x58/+0x60/+0x64` latest-harvest UI fields, dirty bits
`0xE6..0xE8` on `*(P+0x6C8)`; `+0x70` stats object, `+0x30` successful-harvest counter).

```
type = r+0x60 ? r+0x60 : GetHarvestedItemType(W, r+0x50)        // 0x1426CAD40
if (!type) { clear latest-harvest UI; return; }
if (r+0x5C == 0) {                                               // failed harvest
    0x140D8D150(*(W+0x438), 0x149991B28, P.guid);                // event
    SetLatestHarvest(harvComp, 0, 0)  0x140F5F940;  return;
}
if (r+0x58 == 3) { ++stats+0x30; save 0x141149CD0(saved player, n); }  // "successful harvests"
rec  = OS record of the object (0x141D55B80)                     // parent uid for quality
item = CreateHarvestItem(harvComp, score=r+0x5C, type, rec, xf)   // 0x140E426C0
SetLatestHarvest(harvComp, item, score)                           // 0x140F5F940 (UI: factors met)
n    = floor(stat 0x128 of P) (+1 if 0x14244CB80(type) && stat 0x177 > 0)   // bonus copies
repeat n: copy = factory(MakeItemInfo(type, src=7), value=item+0x1C); copy factors (0x1426A7300);
          AddHarvested(P, copy, ctx(reason 0x18), &mode=0) 0x1412B7250 || DropToLootPile(P, copy) 0x1412B6990;
          0x14098A7A0(world event sink, P, &objGuid, copy)        // "item harvested" event (type 0x55)
AddHarvested(P, item, ctx(0x18), &0) || DropToLootPile(P, item); 0x14098A7A0(...)
```

- `CreateHarvestItem(harvComp, float score, ItemType* type, rec, xf)` `0x140E426C0`: if
  `type+0x1A0` (harvestable environment preset) → `value = clamp01(0x1423C1180(ctx))` with ctx
  `{xf pos/dir, W, P, type, parent uid, score, in-tag-area 0x1427D1160}`, then `MakeItemInfo(info, type, &7)`,
  `info+0xC = value`, factory create `0x1412D35D0`, attach factor list `0x1426AB3B0`. Without a preset the
  value is 0. Item instance: `+0x08` type, `+0x1C` value, `+0x30` factor list (0x20-byte entries,
  `+0x0C` int value, `+0x10` factor type §1.1) [code].
- `AddHarvested(P, item, ctx, int* mode)` `0x1412B7250`: `ctx+0x58 == 0x39` → stash path; mode 1 →
  `0x140A8BB70`; else `AddItem` `0x140A8A7F0` (`item_catalog.md` §4). On success it writes the replicated
  "acquired item" block `0x1499A0D28` (GUID `+0x30`, factors `+0x48`) and queues it (`0x142A7C5D0`).
- `DropToLootPile(P, item)` `0x1412B6990`: inventory full → loot pile (reason `LootPile` 0x23).
- **Measured live** (hooks on `AddItem` `0x140A8A7F0` / `RemoveItem` `0x140ACE640`, coordinator):
  every plant harvest is one `AddItem(inv, item, ctx)` with `ctx+0x58 = 0x18 HarvestWorld`, e.g.
  `item_craftingmaterial_fungi_001_a` (pouch 1), `item_craftingmaterial_lichen_001_a` (pouch 0),
  `item_ammocomponent_oilyseed` (pouch 2). If the item joins an existing stack, the instance passed
  in is freed after the call. So in an `AddItem` hook, copy anything you need *before* calling
  the original. **No `EntityStates` bit changes on harvest**, which matches §1.6. Statically, the
  `AddItem` callers with reason 0x18 are `AddHarvested 0x1412B7250` (from `Grant`, plus
  `0x140963F80` and `0x140ECED60` (a loot-source pickup that resolves an object GUID `+0x68`
  through realm `+0x4C8` [inferred])) and the pick-up action `0x142216610` (through `TryAddItem`).

### 1.5 Quality minigame (angle / time / weather) [code + inferred]

- Client side the interaction result lands in `*(P+0x798)`: stage `+0xD0` (1 abort, 2 fail, 3 success,
  4 other — mapped to the action's return codes in `0x140ADD870`/`0x1412DC820`) and score `+0xB4`. The
  "angle" part is the ritual look limit (`myRitual{Extended,Short,QuickGrab}LookLimitationAngle`, generic
  harvestable component serializer `0x14294C9C0`) [inferred].
- Time of day / weather / altitude / tag proximity are evaluated server-side in `0x1423C1180` from the item
  type's environment preset (`myHarvestingEnvironmentPreset`, realm data `HarvestableEnvironmentSetting_*`)
  [inferred from the ctx and strings; function body not read].
- The harvestable environment progress (repeated perfect harvests unlock "max quality"):
  `0x140F5DA60(harvComp, typeGuid, presetId)` → realm `*(realm+0x208)+0x88`, saved with `0x141146850`,
  replicated in block `0x1499A1EA0` [code].

### 1.6 Plant state: harvested, regrow, entity-state bits [code + inferred]

- `EntityStates::SetBit` `0x14295B880` has 13 callers; none is in the harvest path above. The
  harvest-related ones belong to a **registry component manager** (vtable `0x145B819B0`; slots:
  `+0x10` `0x1415181A0` add instance from an entity record, `+0x18` `0x141518970` remove by uid,
  `+0x38` `0x14156E720` update, `+0x40` `0x14153BE50` remove instance by id). Each instance
  (`+0x40` position, `+0xA8` id, `+0xAC` radius, `+0xB4` config index into `*(realm+0x408)` (0x80-byte
  entries), `+0xD8` spawned visual `0x1412CB6C0`, `+0x88/+0x90` interaction point `0x1430012E0`/`0x1430497F0`)
  counts itself into every level entity within its radius (`0x14150CB20`), and the manager sets
  `SetBit(esm, uid, bit, count > 0)`, `bit = 0x1428D37E0(configType)`:
  `0/10/11/12 → Harvested(1)`, `1 → Triggered(5)`, `2 → ItemAcquired(7)`, `3 → UsedInCooking(6)`.
  So these bits are **derived** state on a *parent* entity ("harvestables present on parent",
  `TriggerCondition:HarvestablesPresentOnParentCondition`), rebuilt from the instances, not an
  authoritative "this plant was picked" flag. Replaying them across players is pointless; this explains the
  "hundreds of bits a minute" seen by `entity_states.cpp`.
- Disabling the harvest interaction of an object: `SetHarvestInteractionEnabled(x, const u32 ref[4], u8 on)`
  `0x1415500B0` (→ `0x1423B2C60()` system → `0x14154FF90`); the agent path calls it with `{objId, 2}` on
  harvest/death.
- Removal of a harvest point: node `blue:RemoveHarvestPointNode` (Execute `0x142796170`) calls
  `(*(entity+0x288))->vfunc+0x10`. Respawn/regrow timers: not found (Object Spawner internals are partly
  virtualised: `0x1427B16A0`, `0x1427B27A0` callers sit in `0x14E…`/`0x152…`).
- **Practical consequence:** to mark a plant harvested for everyone, do it on each player's own game server
  by the object the plant *is* (the spawned object / uid from `r+0x50`), not by entity-state bits. Two
  candidate mechanisms, to test in game: (1) `SetHarvestInteractionEnabled(ref, 0)` (keeps the mesh, blocks
  the interaction), (2) remove the spawned object through the same path the game uses after a successful
  harvest — trace what the harvested object's handle does after `Grant` returns (break on `obj` refcount /
  `OS` record removal). Open question (§7).

---

## 2. Animal carcasses (HarvestAgent)

`AgentHarvestable` component on the dead NPC (vtable around `0x14597BAF8`; `+0x08` NPC agent, `+0x10/+0x18`
object id for `SetHarvestInteractionEnabled`, `+0x20` u8 armed, `+0x21` u8 interaction on) [code]:

| Function | VA | Pattern |
|---|---|---|
| **`AgentHarvestable::Harvest(comp, P)`** (vtable slot) | `0x140B903E0` | `40 55 56 57 41 56 48 8D 6C 24 C8` |
| `AgentHarvestable::TryAutoHarvest(comp)` (owner is a player with `+0x514 == 2`) | `0x140B88F90` | `40 53 48 83 EC 30 48 8B D9 E8 B2 A9` (fragile) |
| `GrantAgentLoot(comp, reward, int* clean, P)` | `0x140B399E0` | `4C 89 44 24 18 55 57 41 54 41 55 41 56 41 57 48 8D` |
| Carcass list loot (entries `0x110` at `this+0x150`, state `+0xCC`: 3 → 4 looted, reward `+0xF0`) | `0x140B93240` | `40 55 56 57 41 57 48 81 EC 58` |
| **`RewardComp::Queue(*(P+0xB58), reward, ctx)`** (queues into `comp+0x10`, 0x170-byte entries; reason `ctx+0x60`; `0x24` AcquiredFirstTime handled at once) | `0x1409531C0` | `48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 55 41 56 48 8D AC` |

`Harvest`: `data = *(*(npc+0x690)+0x20)+0x7B0` (`0x1428D68F0`); `clean = data+1 && *(*(npc+0x690)+0x28B0)+0x90 == 4`
(kill type 4, probably a clean bow kill) [inferred]; `reward = *(data+0x78 + clean*8)` (`0x1428D68A0`);
missing → `"DEV: HARVEST REWARD DOES NOT EXIST"`. `GrantAgentLoot`: records the kill in `*(P+0x7D8)`
(`0x140E0AF20`), builds the reward ctx `0x141B618D0(ctx, reward, &0x19, pos)` + `0x141AC2C70`, then
`0x1409531C0(*(P+0xB58), reward, ctx)`; empty result → `"DEV: HARVEST REWARD EXISTS BUT IS EMPTY"`. Then
the loot event `0x14098A7A0`, `0x14097BB50`, a profile/codex update `0x140BD9AA0(*(npc+0xBB0), …)`, and
`SetHarvestInteractionEnabled({id, 2}, 0)` [code].

The reward queue is processed later (items created there; not followed). **To suppress carcass loot:**
hook `0x1409531C0` and drop calls whose `*(int*)(ctx+0x60)` is `0x19` (or hook `0x140B903E0` and do not
call the original; then also call `SetHarvestInteractionEnabled` yourself so the carcass is marked looted).

---

## 3. Food

### 3.1 Item type fields [code: serializer `0x14267F6C0`]

| off | field |
|---|---|
| `+0x128` | kind (17 Food; stackables are kind 3 `Stackable`, below) |
| `+0x144` | u8 `myCanBeConsumedByPlayer` |
| `+0x1A8` | stackable data: **`+0x18` = wallet key (16 B)** holding the stack count, `+0x28` stackable subtype |
| `+0x1D0` | `myQuickConsumeRules` |
| (string) | `myConsumableSetup` (asset name, resolved at load; `ASSETTYPE_CONSUMABLEITEMSETUP`) |

`IsInstantConsumable(type)` `0x142444CF0` (pattern `83 B9 28 01 00 00 03 75 2E`): `kind == 3` and
`*(data+0x28)` in 1..3 — such types are never stored; crafting applies their effect at once [code +
inferred meaning].

### 3.2 Eating: the consume request [code]

**Correction to the first draft, and it explains the live test** ("eating calls neither AddItem nor
RemoveItem"): the stack count of a stackable consumable is **not on the item**. It is an amount in the
agent's **wallet / currency store `*(A+0x738)`** (vtable `0x14597B870`, `ammo.md` §1), keyed by the
16-byte key `*(type+0x1A8)+0x18`. The item in the pouch is only a marker that the player owns this
type (like ammo). `0x141ABCBC0(rec, key, n)` builds a `{key, i64 amount}` record. It is *not* an effect
descriptor, and `*(type+0x1A8)+0x18` is the wallet key, not an effect GUID.

Client → server replicated message on block `0x1499A2170` (registered in the server inventory ctor
`0x140A27CD0`, vtable `0x14590B070`); request `+0x30` = item instance id. Handler (`inv`; `A = *(inv+8)`
= owner agent, also stored at `inv+0x210`):

```
Inventory::OnRequestConsume(inv, msgHdr, req)                           0x140B3C380
  item = 0x1412F80A0(itemMgr(W), req+0x30)
  GetConsumeMode(inv, &mode, item.type, 0, 0)                           0x1428D82B0
  ctx  = 0x141B61BF0(ctx, &0x3A RequestConsume)
  mode 0 → RemoveOne(inv, item, ctx)            0x140AAB840   // non-wallet consumable: pouch removes one
  mode 1 → WalletTakeOne(inv, item, ctx)        0x140BD43C0   // wallet amount >= 2: amount -= 1, item stays
  mode 2 → RemoveOne + WalletTakeOne                          // last unit: marker item removed too
  on success: ApplyConsumeEffects(item, A) 0x1412C8F80        // <- the food effect
              OnItemConsumed(inv, item, &n, &mode, ctx) 0x140B881D0
  reply on 0x1499A2170: {+0x50 item id, +0x70 count, +0x88 reason 0x3A, +0xA0 success}
```

- `GetConsumeMode(inv, int* out, ItemType* t, u8 query, u8 force)` `0x1428D82B0`: 0 if `t` is not
  stackable (vfunc `+0x28`), is instant (`0x142444CF0`), or has no wallet key; with `force` it returns 2;
  else `(*(A+0x738))->Get(key)` (`+0x38`) → **`amount < 2 ? 2 : 1`** [code].
- `RemoveOne(inv, item, ctx)` `0x140AAB840` → `0x1428F65A0` (may-remove check; it also calls
  `CanConsume`) → `RemoveFromPouch(inv, item, &pouch, ctx, partial=1, force=0)` `0x142939150` →
  `0x1428F8BE0` (remove gate/notify) → **pouch vfunc `+0x30`(pouch, item, ctx.reason == 0x41)**
  (`+0x28` = remove whole item) → notification `0x14286E660`. This is a separate path from
  `RemoveItem 0x140ACE640` [code].
- **`WalletTakeOne(inv, item, ctx)` `0x140BD43C0`** (first-draft name was "ApplyConsumableEffect"):
  `CanConsume(inv, type)` `0x142891B20`, `rec = {key = *(type+0x1A8)+0x18, 1}`,
  `(*(A+0x738))->vfunc+0x78(store, rec, ctx)` = `0x14114ADE0` → **`Subtract(store, key*, i64 n, ctx)`
  `0x14114ACF0`** (vfunc `+0x70`): key def `0x141D1B140` must exist and have `+0x90 != 1`; the
  write is `0x142BD7BC0` (entry `+0x18` amount -= n, `+0x28` = 0). Next comes the save write
  (`+0xA8` `0x140D843A0`), skipped if `*(u8*)(store+0x20)`, and the change event `+0xB0`
  `0x140C8FCF0`(…, 2, key, n, ctx) [code].
  **Stack count field = wallet entry `+0x18` (i64)**. Get = store vfunc `+0x38` `0x142A674F0`,
  Set = `+0x48` `0x141144E10`, Add = `+0x68` `0x14105EE10`, Subtract = `+0x70` `0x14114ACF0`
  (`ammo.md` §1).
- **`ApplyConsumeEffects(item, A)` `0x1412C8F80`**: this is where food acts. Requires
  `type+0x144` (`myCanBeConsumedByPlayer`) and the agent component `*(A+0x780)`. It builds the
  list of consumable setups, either one via `0x1428E24B0(*(realm+0x2A0), type)` or several via
  `0x1428C8310`. For each setup that passes `0x142892B70` (and the `0x1428CE9A0` weight when needed),
  it records the setup on the component (`0x140A9D9D0`), builds an effect context (`0x14134B180`),
  and applies every 16-byte effect GUID in the setup (`setup+0x00` array, count `+0x08`). Each
  GUID is resolved by `0x1423B24E0(*(realm+0x398), guid)` and applied through the gameplay-effect
  system `*(W+0x2B8)`: `0x1420F12C0` and `0x1420EF540`. Then the event `0x1409807A0` fires; for
  players (`A+0x514 == 2`) it also does the consumed-count save write `0x141152C40`. Callers:
  `0x140B3C380` (eat), `0x140ACA310` (crafted result), `0x140B8F5A0` (quick-slot use, below)
  [code; setup layout inferred].
- `OnItemConsumed` `0x140B881D0`: `0x142913D60` (consumed counter `inv+0x1B8` map, key `type+0xC8`),
  replicated block `0x1499A21A0` (item GUID `+0x50`, count `+0x70`, reason `+0x88`), events
  `0x141E1B670` (type 0x1F) and `0x141E1B530` (type 0x20, feeds `Script:InventoryItemConsumedListenerNode`)
  [code + inferred].
- `RemoveItem(inv, item, ctx)` `0x140ACE640` (`item_catalog.md` §4.6) has the same mode switch and calls
  `0x140BD43C0` (wallet take) for modes 1 and 2. It does not call `0x1412C8F80`.
- Quick-slot use: `0x140B8F5A0(slotComp = *(A+0x278), item, u32* slot)` (from `0x1412ED190`, which then
  calls `RemoveItem` with reason 0x20) calls `ApplyConsumeEffects`, updates replicated block
  `0x1499A21E8` (slot `+0x30`) and the save (`0x1411537F0`). Whether the food quick-consume
  (`BlueQuickConsume`, `myQuickConsumeRules`) takes this path or `0x1499A2170` is open [inferred].
- Consuming a "bundle" (`Consume` 0x0A): `0x141013400` grants the listed item types of a container type
  (realm `+0x48` tables). The same function is the wallet's "ensure marker item" (`ammo.md`) [code].

### 3.3 Cooking [code + inferred]

Cooking is crafting with a cooking recipe (discipline enum `0x145D6A9E0`: `None, Assembly, Cooking,
FieldCrafting`; recipe flags `myIsCookingRecipe`, `myIsSpecialtyRecipe`; station type `FoodStation`;
save fields `myStoredFavoriteCookingRecipes`, `myRecentlyCooked`, `myDiscoveredConsumableEffects`).
The result of a meal is usually an instant consumable: `Craft` (§4) sees `IsInstantConsumable(result)`
and calls `(*(P+0x250))->vfunc[0xA0/8](comp, stacks, *(type+0x1A8)+0x18)` instead of
creating an item, then raises event `0x14098BBD0` (type 2). That 16-byte value is the stackable key
(§3.2), so the call may be a wallet-like credit rather than an effect; not verified. The created-result
path `0x140ACA310` also calls `ApplyConsumeEffects` `0x1412C8F80` [code; meaning inferred]. The `UsedInCooking` entity-state bit is
derived (§1.6, config type 3), not set by the cooking call.

---

## 4. Crafting

| Function | VA | Pattern |
|---|---|---|
| Craft request message handler (reply block `0x1499A0EC0`/`0x1499A0F30`, success `+0x118`) | `0x140B3C6E0` | `48 89 5C 24 10 48 89 6C 24 20 56 57 41 56 48 83 EC 70 49` |
| **`Craft(comp, req)`** | `0x140B36200` | `48 89 54 24 10 48 89 4C 24 08 55 57 41 54 41 55 41 56` |
| Craft at a station (same body, station owner check) | `0x140954050` | – |
| Recipe lookup `(*(realm+0x200), guid)` | `0x1428E2780` | `48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8B DA 48 83 C1 08 E8 67` (fragile) |
| Recipe kind 1: consume + create `(comp, recipe, ingr, req+0x70, extras, …)` | `0x140C12B20` | `4C 89 4C 24 20 4C 89 44 24 18 55 56 41 54 41 55 48` |
| Recipe kind 2 (reason 0x1B, upgrade/modify) | `0x140C135C0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 56 41 57 48 8D 6C 24 B9 48 81 EC C0 00 00 00 48 8B FA 4D` |
| Recipe kind 3 | `0x140C137F0` | – |
| **`ConsumeIngredients(out, ingr, u8 field, inv)`** (`RemoveItem` reason 0x1A FieldCrafting / 0x1B AssemblyCrafting) | `0x140C30150` | `48 89 5C 24 18 48 89 6C 24 20 56 41 56 41 57 48 81 EC 50` |
| Create the result (`gear_assembly.md` §2.5) | `0x140ACA310` | `48 89 5C 24 10 4C 89 44 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 30` |

Request layout (`req = msg+0x20`) [code]: `+0x30` recipe GUID, `+0x70` options, `+0x78` list of ingredient
**item instance ids** (resolved with `0x1428D9E80(inv, ids, &out)`; must all exist: `out.count ==
req+0x90`), `+0x98` list of extra item-type GUIDs (catalog `0x1423C0630`, filtered by `0x1428EC940`),
`+0xC8`, `+0xE0`/`+0xE8` flags. Recipe: vfunc 0 = kind (1/2/3), `recipe+0x70` = result type.
The recipe DB `*(realm+0x200)` is the same "item assembly/recipe DB" as in `item_catalog.md`.

---

## 5. Feeding, petting, offering

| Function | VA | Pattern | What |
|---|---|---|---|
| Mount petting/feeding step (`this+0x2E8` mount handle, `+0x2F8` state; reward from realm table `+0x6E0`, reason `MountPetting` 0x21 via `0x1409531C0`) | `0x140B3FA20` | `4C 8B DC 48 81 EC 58 02` | [code]; "feeding" is inferred from `MountFeedingContext`, `myFeedingSequenceConsumeDelay`, `FeedingArm` |
| Offering basket: find item `0x1428D8510(inv, id)`, offerable `0x14244BA00(type)`, remove `0x1428F8BE0(inv, item, ctx(0x16), 0)` | `0x14283AAA0` | `48 89 5C 24 10 48 89 74 24 18 57 48 81 EC 80 00 00 00 8B` | [code] |
| Other `Offering` (0x16) remove | in `0x140EE6FF0` | – | not read |

Wildlife feeding with a thrown item ("FeedingWeaponBehaviour", `DLC2IkranTreatsFedNumber`) was not
followed.

---

## 6. What to hook for a server-authoritative inventory

All server thread. "Report" = send to the MP server; it decides and sends back what to add.

| Goal | Hook | In the hook |
|---|---|---|
| Know "player harvested object X" and stop the plant grant | **`0x140F53CB0`** `Grant(harvComp, r)` (pattern `40 55 53 56 57 41 56 41 57 48 8D AC 24 A8`) | `P = *(harvComp+8)`; object = `*(*(r+0x50)+8)`, its uid/GUID (`obj+0x68`), item type `r+0x60` (or `0x1426CAD40(W, r+0x50)`), kind `r+0x58`, score `r+0x5C`. Report, return without calling the original. Optional: call `SetLatestHarvest(harvComp, 0, score)` `0x140F5F940` for the UI. |
| Compute the game's quality without granting | call `CreateHarvestItem` `0x140E426C0` yourself, read `item+0x1C` and the factor list, drop the item | the item is refcounted; no inventory side effects [code] |
| Carcass loot | **`0x1409531C0`** filter `*(int*)(ctx+0x60) == 0x19` (also catches `0x140B93240`), or `0x140B903E0` | report NPC GUID (`*(*(comp+8)+0x28)+0x18`) and the reward; return 0 |
| Any reward/loot table grant | `0x1409531C0` | reasons: 0x18 harvest extras, 0x19 carcass, 0x20 interaction point, 0x21 mount petting |
| Eating | **`0x140B3C380`** `OnRequestConsume` (pattern `40 55 53 56 57 41 54 41 56 41 57 48 8D 6C 24 D9 48 81 EC A0 00 00 00 4C 8B F1`) | report item id `req+0x30` and do not call the original. When the MP server agrees, take one with `WalletTakeOne` `0x140BD43C0`, or `RemoveOne` `0x140AAB840` for mode 0, then call `ApplyConsumeEffects(item, A)` `0x1412C8F80`, or simply call the original. The reply is only for the client UI. |
| Effect only (server tells us "player ate X") | **`ApplyConsumeEffects(item, A)` `0x1412C8F80`** (pattern `4C 8B DC 55 41 55 41 56 49 8D 6B D8`) | it reads only `item+0x08` (type) [code], so a free-standing instance from `MakeItemInfo` + factory works [inferred] |
| Server sets a stack count (food, materials with a wallet key) | wallet `*(A+0x738)` vfunc `+0x48` Set (`rec = 0x141ABCBC0(rec, key, n)`, ctx `0x141B616F0`) | set `*(u8*)(store+0x20)` to skip the save write (`ammo.md` §1) |
| Crafting/cooking | **`0x140B36200`** `Craft(comp, req)` (or its handler `0x140B3C6E0`) | report recipe GUID + ingredient ids; return 0 → the game replies "failed" |
| Ingredient removal / item creation inside a craft we allow | `0x140C30150`, `0x140ACA310` | already covered by the AddItem/RemoveItem writers in `item_catalog.md` §4.5 |
| Offering | `0x14283AAA0` | report item id; return state 5 (not handled) |
| Pick-up of world items with reason `HarvestWorld` (seeds/fruit lying around) | `0x142216610` (interaction action: `0x1426CAD90(W, ref)` → `TryAddItem 0x1428F5700(inv, …, ctx 0x18)`) | report; return 3 (fail path) |

Catch-all safety net: the saved-inventory writers and `SetNotificationsEnabled` from `item_catalog.md`
§4.3/§4.5 still apply; with notifications off nothing granted by the game reaches the save.

### 6.1 Patterns not listed above

| Function | VA | Pattern |
|---|---|---|
| `CreateHarvestItem(harvComp, float score, type, rec, xf)` | `0x140E426C0` | `48 89 5C 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC D0 00 00 00 4C` |
| `HarvestResult::Init(r, h, int* kind, float score, type)` | `0x140DB6CC0` | `C6 41 40 00 48 89 51 50` |
| `SetLatestHarvest(harvComp, item, float)` | `0x140F5F940` | `48 8B C4 55 48 83 EC 70 48 89 58 10` |
| `AddHarvested(P, item, ctx, int* mode)` | `0x1412B7250` | `48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 30 4D` |
| `DropToLootPile(P, item)` | `0x1412B6990` | `48 89 5C 24 18 48 89 74 24 20 55 57 41 56 48 8D AC 24 90 FE` |
| Harvest action complete (class `0x14590AB48`) | `0x140AFDCB0` / `0x140C0D320` | `48 89 5C 24 10 48 89 74 24 18 57 48 81 EC 80 00 00 00 48 8B F9 49 8B F0 48 8B 49 30` / `… 48 8B 49 20` |
| Harvest action complete (class `0x145AF2888`) | `0x1412ECE20` / `0x14133CEB0` | `48 89 5C 24 10 48 89 74 24 18 57 48 81 EC 80 00 00 00 48 8B D9 49 8B F0 48 8B 49 30` / `… 48 8B 49 20` |
| Harvest from interaction (twins, no unique start pattern) | `0x140B8FD20` / `0x141313DE0` | – (hook `Grant` instead) |
| `Harvest Blue Entity Action` runtime execute | `0x1412DB4B0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 20 55 48 8D 6C 24 90` |
| Mounted harvest → Grant | `0x140B93F90` | `40 55 56 41 56 48 8D AC 24 D0` |
| Trigger reaction → Grant | `0x141496E80` | `48 89 5C 24 18 55 57 41 56 48 8D 6C 24 C0 48 81 EC 40 01 00 00 48 8B BA` |
| `ResolveObjectRef(*(W+0x1B0), out, ref)` | `0x140A02710` | `40 55 53 57 48 8D 6C 24 C0 48 81 EC 40 01 00 00 41 8B 40 0C 48 8B FA 48 8B 4C C1 18` |
| `GetHarvestedItemType(W, h)` | `0x1426CAD40` | `48 83 EC 28 48 8B 52 08 48 85` |
| `OS::GetHarvestedItemType(OS, uid)` (stub) | `0x1427B16A0` | `E9 ? ? ? ? 84 4F B4` (fragile) |
| `SetHarvestInteractionEnabled(x, ref, u8)` | `0x1415500B0` | `48 89 5C 24 08 57 48 83 EC 20 41 0F B6 D8 48` |
| `GetConsumeMode(inv, int*, type, u8, u8)` | `0x1428D82B0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 49 8B 00 4C 8B F1` |
| `CanConsume(inv, type)` | `0x142891B20` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 02 48 8B F9 48 8B CA 48 8B DA FF 50 28` |
| `RemoveOne(inv, item, ctx)` | `0x140AAB840` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 49 8B F0 48 8B FA 4C` |
| `WalletTakeOne(inv, item, ctx)` | `0x140BD43C0` | `48 89 5C 24 08 48 89 74 24 18 57 48 81 EC 10 01 00 00 48` |
| `ApplyConsumeEffects(item, A)` | `0x1412C8F80` | `4C 8B DC 55 41 55 41 56 49 8D 6B D8` |
| wallet `Subtract(store, key*, i64, ctx)` (vfunc `+0x70`) | `0x14114ACF0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 65 48 8B 04 25 58 00 00 00 49 8B F1` |
| wallet entry write (amount -= n) | `0x142BD7BC0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B D8 48 8B FA 48 8B F1 E8 43 4B` (fragile) |
| `RemoveFromPouch(inv, item, u32* pouch, ctx, u8 partial, u8 force)` (stub) | `0x142939150` | `E9 ? ? ? ? 9A DD 0F` (fragile) |
| consumable-setup record on agent `+0x780` comp | `0x140A9D9D0` | `40 55 53 57 41 55 48 8B EC 48 83 EC 68 41` |
| `OnItemConsumed(inv, item, int*, int*, ctx)` | `0x140B881D0` | `4C 8B DC 48 81 EC 88 00 00 00 41` |
| `IsInstantConsumable(type)` | `0x142444CF0` | `83 B9 28 01 00 00 03 75 2E` |
| Loot/harvestable instance manager update | `0x14156E720` | `40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 78 48 8B F9` |
| … count instance into entities + `SetBit` | `0x14150CB20` | `48 8B C4 44 88 40 18 48 89 50 10 48 89 48 08 57 48` |
| … remove instance by id | `0x14153BE50` | `48 89 5C 24 20 89 54 24 10 57 48 83 EC 20 8B` |
| config type → entity-state bit | `0x1428D37E0` | `8B 02 FF C0 83 F8 0F 77` |
| `EntityStates::SetBit` (already in `entity_states.cpp`) | `0x14295B880` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8D 69` |
| Pick-up action (reason 0x18) | `0x142216610` | `40 55 53 57 41 56 41 57 48 8D 6C 24 C9 48 81 EC B0 00 00 00 48` |
| Container "consume → grant contents" (reason 0x0A) | `0x141013400` | `40 53 55 48 81 EC B8 00` |

---

## 7. Open questions / first in-game tests

1. **Plant removal and regrow.** After `Grant` returns, what removes the plant mesh and when does it come
   back? Test: hook `Grant`, log `obj`, its uid (`0x1428C5B00(obj+0x68)`) and `OS` record, harvest one
   plant, then watch (a) `OnEntityRemoved` `0x141518A70` for that uid, (b) the instance manager remove
   `0x14153BE50`, (c) `SetHarvestInteractionEnabled` `0x1415500B0`. Whichever fires is the "mark harvested"
   call to replay on the other players' game servers (by uid; runtime uids are deterministic only if the
   spawner seeds are — check on two clients).
2. **Uids of spawned plants across players.** Kind 2/3 uids are runtime-allocated; confirm the same plant
   has the same uid/GUID on two clients before syncing by uid.
3. Who writes `*(P+0x798)+0xB4/+0xD0` (the client's minigame message) — needed only if we want the
   server to recompute or veto the score.
4. Quality formula `0x1423C1180` body (time-of-day/weather weights) — read only if the MP server must
   compute quality itself; otherwise let the client's game compute it via `CreateHarvestItem` and send
   the value.
5. Reward queue processing (where `0x1409531C0` entries become items) — not followed; hooking the queue
   call is enough to suppress.
6. Food: confirm in game that mode 1/2 = wallet take (log `(*(A+0x738))->Get(key)` before and after an
   eat), and whether quick-consume goes through `0x1499A2170` / `0x140B3C380` or the quick-slot path
   `0x140B8F5A0` (hook both, press the quick-consume key).
7. Consumable setup layout (`0x1428E24B0`, realm `+0x2A0`) and what `0x142892B70` / `0x1428CE9A0` filter
   (probably conditions and chance) — only needed to show the effect list in our own UI.
