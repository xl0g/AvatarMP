# Inventory: status and what is left (2026-12-10)

Static research on branch `main-work`. Nothing was run in game for this note. **[code]** = read in
decompiled or disassembled code, **[inferred]** = deduced, **[live]** = measured earlier (cited doc).
Addresses are **current build** (`_external/re/new/afop_dump.exe`), ported with `tools/re/port.py`
from the addresses in `docs/re/*` (old build). Every one below was ported one by one. As a rule of thumb,
code in `0x1409…–0x1429…` moved **+0x20** and code in `0x1436…–0x1442…` moved **−0x20**.

User decisions this note follows:
- The playable human is the hidden Na'vi underneath. It **shares the Na'vi's inventory**.
- The game's own inventory menu (key I) **stays the default UI**, FiveM style: the base exposes an API and
  servers may add their own pages.
- PvP fairness: **gains come from server-known sources only** (audit M2).

---

## 1. What exists today

### 1.1 Client (C++)

| What | Where | Notes |
|---|---|---|
| Hooks `AddItem` `0x140A8A810`, `RemoveItem` `0x140ACE660`, `RemoveOne` `0x140AAB860` (eating a non-wallet item) | `code/client/src/game/inventory_watch.cpp` (`InitInventoryWatch`, pattern + RVA check) | Trace `inventory add:/remove:` with item name, kind, pouch, reason (`ctx+0x58`). **[live]** harvest = `AddItem` reason `0x18` (`docs/re/harvest_food_craft.md` §1.4). |
| Harvest capture | same, `SetHarvestCapture` (mode 1: report and let the game keep it; mode 2: skip the game's add, test only) | Natives `Inventory.captureHarvest/takeHarvests` (`code/client/src/core/script_natives.cpp:290-378`). |
| Change events of our character | `InventoryWatchServerTick` / `TakeInventoryEvents` (inventory = `*(agent+0x210)`) | Non-wallet items: ±`ItemCount()`, which is **always 1** (`TODO`, stack count not measured). |
| Wallet (stack counts of materials, food, ammo) | `code/client/src/game/wallet.cpp` (`*(A+0x738)`, read every ¼ s, `SetWalletAmount` through the game's reserve setter, `a003685`) | A wallet gain within 2 s of the marker item's `AddItem` takes that add's reason. Otherwise the reason is `-1`. First 10 s after a spawn = baseline. |
| Pouch stock (pouches 0,1,2,3,12) | `inventory_watch.cpp` `ReadPouchTypes` (pouch `*(inv+0x28+p*8)`, `+0x08` handles, `+0x10` count, `handle+0x28` item) | `Inventory.call("stock")` returns wallet + pouch items (one each). |
| Generic native | `Inventory.call(op)`: `events`, `wallet`, `stock`, `sync`, `syncstate` | New ops are added in the game module. No core change needed. |
| Server → game sync (added 2026-12-10, **not yet run in game**) | `inventory_watch.cpp` `SetTarget` / `SyncServerTick` / `Apply`; `appearance.cpp` `AddItemsOfType` / `RemoveItemsOfType` / `HasItemOfType`; `wallet.cpp` `WalletReadNow` | `Inventory.call("sync", {items, prefixes})` stores the server's counts; the game's server thread applies them 12 s after a new agent (wallet read): wallet items by `SetWalletAmount` (marker added with `AddItem` when missing, removed at 0), other items added/removed one by one, reason `0x17` (replicated to our own client realm, so the menu shows it), notifications off and restored. Only kinds 0/3/17 in pouches 0–3 and 12, never worn items. Guard: `Record` skips while applying, and wallet changes equal to a value the sync set within 3 s are dropped. Trace `inventory sync: …`; `Inventory.call("syncstate")` gives the last report. |

### 1.2 Server (JS resource `resources/inventory/server/main.js`)

- Storage `inventory.db` (`node:sqlite`): `items(account,item,count)`, `accounts(imported)`, `log` (every verdict).
- Tracks only `item_craftingmaterial_*`, `item_ammocomponent_*`, `item_cookingingredient_*`, `item_foodmaterial_*`,
  `item_food_*`, `item_consumable_*`, `mount_food_*` (`PREFIXES`). Ammo, gear, weapons and quest items are left to the game.
- `inv:hello`: a **new** account (no `accounts` row and no items) gets the **starter kit** (`inventory.json`
  `"starterKit": {item: count}`; default `item_food_player_leanmeat_001` 3, `item_food_player_fruit_005` 3,
  `item_consumable_health_001` 2, `item_ammocomponent_stick_001` 10, `item_ammocomponent_oilyseed` 5,
  `item_craftingmaterial_fiber_001_a` 5). Stored accounts keep their items. The client's stock is only logged.
- `inv:events` → `judge()`:
  - Gain with reason `0x18`: accepted if the name is harvestable, ≤10 per event and ≤20 per 10 s.
  - **Any other gain is not credited** (`unverified gain (reason N): not credited` in the log).
  - A loss is taken from the server count; a loss beyond the count is logged `MISMATCH` and never refused.
- After every batch with a tracked item, after `inv:harvest`, `inv:drop`, `/give` and `hello`, the server
  sends `inv:items {items, prefixes}`; the client script passes it to `Inventory.call("sync")` (and resends it
  every 15 s, applied only when changed or for a new agent). The game then holds the server's counts.
- `inv:harvest` (older clients): the same checks. `inv:drop`: takes from the server count; the sync removes it
  from the game. `inv:give`: server.json `admins` (`Security.isAdmin(accountId)`, a new script global,
  `code/server/src/core/script_world.cpp`) or `inventory.json` `admins`; tracked items only.
- **Audit M2: closed server-side** (`security_audit_2026-12-10.md` §M2), except that harvests are still
  client-declared until step 3.

### 1.3 Client script and page (`resources/inventory/client/`)

- `main.js`:
  - Polls `Inventory.call("events")` every 500 ms and sends batches of 64.
  - Sends `hello` until answered.
  - F2 or `/inv` opens a CEF page. `/give` is forwarded.
- `inventory.html`: the list grouped by category, with counts, a highlight on new gains, and **Drop**.
- Bugs found while reading (fixed 2026-12-10):
  - **Drop** removed the item on the server only. Now the server's new counts are synced into the game.
  - The page category key `ingredient` never matched `item_cookingingredient_*`. Now `cookingingredient`
    (plus `consumable` and `mount_food` categories).

---

## 2. The plan's steps

| Step (docs/design/inventory.md) | Status | What is there / missing |
|---|---|---|
| 1 Measure | **partial** | Measured live: add, remove and remove-one traces; the wallet; harvest = `AddItem 0x18`; eating = a wallet change plus `RemoveOne`. Not measured: the stack count on non-wallet items, crafting/cooking, crate loot, carcass loot, the plant's state after a harvest, uids across clients. |
| 2 Server resource | **partial** | Storage, `inv:*` messages, `/give`. Missing: item definitions, `inv:use/craft/equip`, checks against server-known sources. |
| 3 Page | **partial**, and now **secondary** | List and drop only. The native menu is the default UI (§4.8). The page becomes an optional server page. |
| 4 Harvest end to end with shared nodes | **not started** | Gains are per-client reports. There is no `Grant` hook, no node ids, no shared plant state. |
| 5 Food with effects | **not started** | Eating only shows up as a wallet decrement that the server takes from its count. |
| 6 Crafting and cooking | **not started** | Observed only as removes with reason `0x1A/0x1B` and an "other" gain. |
| 7 Loot, drops, trades | **not started** | — |

---

## 3. Open questions, answered where static RE can

### 3.1 The hook that gives "harvested entity X" and its quality

`PlayerHarvest::Grant(harvComp = *(P+0x7D8), HarvestResult* r)` at **`0x140F53CD0`** is the single
choke point for every plant harvest source **[code]** (`harvest_food_craft.md` §1.4). It is on the game's
server thread. Inside it:

- **Object:** `*(*(r+0x50)+8)`. Its 16-byte GUID is at `obj+0x68`.
- **Item type:** `r+0x60`. When that is 0, `GetHarvestedItemType(W, r+0x50)` at `0x1426CAD60` gives it.
- **Source kind:** `r+0x58` (1 trigger, 2 Harvest Blue Entity Action, 3 on foot, 4 mounted).
- **Interaction score:** `r+0x5C` (0 = failed).
- **Quality:**
  - The game computes it in `CreateHarvestItem` `0x140E426E0` → item `+0x1C` (0..1) and the factor list at
    `item+0x30` (0x20-byte entries: value `+0x0C`, factor type `+0x10`).
  - The formula is `0x1423C11A0`. Its body was not read.
  - Bonus copies come from player stat `0x128`.
- **Other functions:** `SetLatestHarvest` `0x140F5F960` (UI), `AddHarvested` `0x1412B7270`,
  `DropToLootPile` `0x1412B69B0`, `HarvestResult::Init` `0x140DB6CE0`.
- **Callers of `Grant`:**

  | Caller | Address |
  |---|---|
  | On-foot interaction twins | `0x140B8FD40`, `0x141313E00` |
  | Mounted | `0x140B93FB0` |
  | Script action | `0x1412DB4D0` |
  | Trigger reaction | `0x141496EA0` |

- **Hook plan:** read the fields above **before** calling the original, then send
  `inv:harvest {key, type, kind, score, quality, factors}`.
- **The client's quality cannot be trusted.** It is computed on that client's game from the client's
  position, time and weather, and the minigame score is written by the client (`*(P+0x798)+0xB4/+0xD0`).
  The server can bound it (0..1, a cap per type) but cannot verify it. Fairness option: the server picks
  the quality itself, from the node's table and the server's time and weather.

### 3.2 Are entity uids the same on every client?

- **[code]** `0x1428C5B20` turns a GUID into a uid. The uid is a pure function of the GUID:
  `uid = (guid.byte[4] << 24) | (guid.byte[8] << 16) | u16 at guid+0xC`. That gives the sector key, the kind
  (bits 14–15) and the index. The invalid GUID maps to `*(u32*)0x148DFB388`.
- Level entities (kind 0) carry GUIDs from the level data, so the same entity has the same uid everywhere
  **[code + live, `world_sync.md`]**.
- **Harvestable plants are different.** They are kind 2/3 runtime objects of the Object Spawner
  (`*(reg+0x108)`). Their GUID comes from the registry's runtime map `reg+0x80`, and the index bits are
  allocated at spawn. `OS::GetHarvestedItemType` `0x1427B16C0` accepts only kinds 2/3 and looks up a spawn
  record `{+4 rarity, +8 config}` by uid **[code]**.
- Nothing seen derives the index from a fixed seed. Spawn order depends on streaming, so **assume the uid
  differs between clients** **[inferred]**.
- **Design that holds either way:** key a node by `(item type GUID, position rounded to 0.5 m)` taken from
  the object transform in `r` (`r+0x30` when `r+0x40 != 0`, else the object's own transform). Plants do not
  move. One live check settles the uid question for good: harvest-trace the same plant on two clients.

### 3.3 Showing a plant as harvested on another client

- **Entity-state bits are no use.** `Harvested` etc. are rebuilt from harvestable instances on parent
  entities (`harvest_food_craft.md` §1.6); they are not "this plant was picked".
- **Interaction off [code]:** `SetHarvestInteractionEnabled(x, const u32 ref[4], u8 on)` `0x1415500D0`.
  - It goes to `0x14154FFB0`, which resolves `ref` through `*(W+0x1B0)` (the `ResolveObjectRef` service).
  - It writes the "enabled" byte of the object's instance record (`+0x58`, default `obj+0x1B8`) and notifies.
  - The game's carcass path calls it with `{objId, 2}`.
  - Replaying it on another client needs that client's own object ref for the plant: find the Object
    Spawner object at the node's position and type. That lookup must still be written; the enumeration is in
    `level_entities.md` §2e.
- **Removing the mesh:** the script node `blue:RemoveHarvestPointNode` (Execute `0x142796190`) calls
  `(*(entity+0x288))->vfunc+0x10` **[code]**. What the game itself does to the plant after `Grant` (hide,
  despawn, regrow timer) is **unknown**: the Object Spawner internals are virtualised. Measure it live (§5, step 1).
- Fallback that needs no RE: give the interaction back but refuse the grant server-side ("already
  harvested, grows back in N min"), and draw nothing.

### 3.4 Eating and using items

This is complete statically **[code]** (`harvest_food_craft.md` §3).

- **Request path:** the client sends a request on block `0x1499A2170`. The server handler is
  `Inventory::OnRequestConsume` **`0x140B3C3A0`**.
- **Consume mode:** `GetConsumeMode` `0x1428D82D0`.
  - Mode 0: `RemoveOne` `0x140AAB860`.
  - Mode 1: `WalletTakeOne` `0x140BD43E0` (wallet `Subtract` `0x14114AD10`).
  - Mode 2: both.
- **Effect:** `ApplyConsumeEffects(item, A)` **`0x1412C8FA0`**. It reads only the item's type. Gameplay
  effects go through `*(W+0x2B8)`.
- **Quick-slot use:** `0x140B8F5C0`, called from `0x1412ED1B0`.
- **Server-authoritative eat:**
  1. Hook `OnRequestConsume` and send `inv:use {type}` without calling the original.
  2. The server checks and decrements its count.
  3. The server answers `inv:effect`.
  4. The client sets the wallet to the server count (`SetWalletAmount`) and calls `ApplyConsumeEffects`
     with a free-standing item of that type.
- Unknown: whether quick-consume goes through `0x1499A2170` or the quick-slot path. Hook both and press the key.

### 3.5 Crafting and cooking

This is complete statically **[code]** (`harvest_food_craft.md` §3.3, §4).

- **Handler and craft:** the handler is `0x140B3C700` → `Craft(comp, req)` **`0x140B36220`**.
- **Request fields:** recipe GUID `req+0x30`; ingredient instance ids `req+0x78` (count `+0x90`); extra type
  GUIDs `req+0x98`.
- **Recipe DB:** `*(realm+0x200)`.
- **Ingredients:** `ConsumeIngredients` `0x140C30170` (reasons `0x1A` field crafting, `0x1B` assembly).
- **Result:** `0x140ACA330`.
- **Cooked meals:** instant consumables (`IsInstantConsumable` `0x142444D10`). Their effect is applied at
  once and never stored.
- **Server-authoritative craft:**
  1. Hook `Craft`, send `inv:craft {recipe, ingredients by type}`, and return 0. The game then shows "failed".
  2. On the server's yes, call the original with notifications off, or apply the result.
- The recipe table can be seeded from the game's recipe DB, dumped once.

### 3.6 Loot from carcasses and crates

- **Carcass [code]:** `AgentHarvestable::Harvest(comp, P)` `0x140B90400` → `GrantAgentLoot` `0x140B39A00` →
  **`RewardComp::Queue(*(P+0xB58), reward, ctx)` `0x1409531E0`** with reason `0x19` at `ctx+0x60`.
  - Reward table: NPC config `+0x7B0`, `+0x78` normal / `+0x80` clean kill.
  - Carcass-list variant: `0x140B93260`.
- **`RewardComp::Queue` is the funnel for every table reward** (34 call sites). Seen reasons:
  - `0x18` harvest extras
  - `0x19` carcass
  - `0x20` interaction point
  - `0x21` mount petting
- **Crates and containers:**
  - They are "world loot sources": strings `blue:InteractionWorldLootSourceActionNode`,
    `EntityTriggerReaction:ExhaustWorldLootSource`, `TriggerCondition:LootSourceAvailableCondition`.
  - The world-loot-source pickup adds items with reason `0x18` at `0x140ECED80`, resolving the object GUID
    through realm `+0x4C8` **[code]**.
  - Dropped items are loot piles (reason `0x23`, `DropToLootPile`).
  - Which of the reward-queue callers is "open crate" is **not identified** **[inferred]**. One live crate
    opening with the existing `inventory add:` trace shows the reason and the caller.
- **Server-authoritative design:**
  - Server NPCs (`World.spawnNpc`): the server rolls the loot from its own table at the kill it already
    decides (audit M3 checks). The client's `Queue` call with `0x19` is dropped.
  - Crates: the same as nodes, keyed by position, with one opening per crate per respawn.

### 3.7 Weapon mods, and the human

- **What a weapon mod is:**
  - An item of kind 9 `WeaponPart` (`BlueItemTypeWeaponPart`), kept in pouch 4 `WeaponPart`.
  - Weapons are kind 2 Tool / kind 8 `WeaponBase`, assembled like gear (`gear_assembly.md`: parts at `item+0x40`).
  - The client nodes are `BClient:CraftingNode:ModifyItem` / `ModifyItemFromInventory`.
  - The server function that installs parts is **`0x14290EE70`** with reason `0x3D CraftingModify`. It
    also moves the clip and reserve (`SetClip` `0x142828C40`, `SetReserve` `0x1427BEAE0`) **[code]**.
  - Its old-build callers: `0x140B7B840`, `0x140BDEBC0` (server side), `0x143E19610` (client side).
- **Others see the mods [code]:** a remote player's weapon is drawn from the replicated weapon block. That
  block carries the full item description, parts included (`weapons.md` §0). A modified weapon therefore
  shows its mods to other players with no extra work **[inferred]**.
- **The human:**
  - The human is the hidden Na'vi underneath. Interactions, harvest, pickup, the native menu and mod
    installation all run on the Na'vi's agent, inventory and wallet. The human gets them for free, and the
    "shared inventory" decision costs nothing (`play_as_human.md` §1: interactions and looting stay the player's).
  - Visual gaps:
    - The harvest or pickup animation plays on the hidden Na'vi, not on the human.
    - The weapon in the human's hand is the Na'vi's weapon object (`b5f6aab`), so installed mods appear on it.
- **PvP:**
  - Mods change weapon stats, so installing one must be a server-checked request: the client sends
    `inv:modify {weapon, part}` and the server checks that it owns the part.
  - Part ownership must come from server-known sources (loot tables, crafting), never from `stock` imports.

### 3.8 The native menu's 3D character (paper doll)

**How the game builds it [code]:**

| Function | Current | Role |
|---|---|---|
| UI node Execute (pin 1 = an entity → client agent via `0x1453430AC`) | `0x1441C8E00` (twin `0x1441C8350`) | Calls the show entry with the agent the menu script passes. |
| Show entry `(ui, xf, agent, int* screenType, hideGear, …)` | `0x1442987F0` | `doll+0xA8 = *(agent+0x28)` (the agent's entity handle; `+0x28` back to the agent). **Skipped when `agent+0x514 == 2 && agent+0x200 == 2`.** |
| Tick | `0x1442843C0` → `0x1441F94F0` | Rebuilds on a pending state `doll+0xF4`. |
| Build | `0x144206930` | If `doll+0xA8` has no agent, or the screen-type check fails → **`0x1442076A0`: built from the global profile** (`*(0x1499096C0/C8)+0x30`, `0x14239F180` old), i.e. the **save's character**. |
| Fill from the agent | **`0x144207300(doll, &D, dollEntity)`** | `D` = a new 0x6B0 **dresser** (`0x1436A80F0`, vtable `0x146193A68` old = the same class as `agent+0xA88`). |
| Debug print | `0x144296A40` | `"[PAPERDOLL LOADING] Gear: "`: the dresser's graph list `D+0x10` (0xF0-byte entries). |

What the fill does with the source agent `src`:

- **Base body:** from the character table `*(realm+0xD0)`, indexed by (`src+0x200` id, `src+0x204`
  gender), through `0x1436F09B0(D, entry+0x30)`.
- **Body parts:** `0x143817E60(D, src+0x1B8)`. This entry did not port automatically; look it up by hand.
- **Skin variant:** `0x14381A750(D, *(S+0x58))` with `S = src+0x1F8`.
- **Every equipped slot 0..0x20:** `*(*(src+0x210)+0xA8+slot*8)+0x28` (`0x1428D3E00`).
  - Gear: skipped when "hide gear" is on.
  - Tool or weapon: `0x1441FB410`, the weapon model.
  - Other dressable kinds: dresser add-item `0x143737D20(D, item, 0)`.
- **Callbacks** are registered on `src`'s inventory (`0x14377A6A0`) so the doll refreshes on equip changes.
- The **outfit overrides `S+0x60` are not read** on this path.

**Why it shows the save's Na'vi [inferred]. Two candidates; one live read separates them:**
1. **No agent, so the profile path runs.** The show entry skips setting the target for a player with
   `+0x200 == 2`, or the menu script passes nothing. The doll is then built from the global profile, which is
   the save. Our look never reaches the save, by design.
2. **The agent path runs, but on stale data.**
   - The local *client* agent's inventory slots and `+0x200/+0x204` still hold the save's items and body.
   - `ApplyLook` equips on the **server** agent with notifications off (`appearance.cpp:253-406`), and the
     world shows the result through the replicated visual block and overrides.
   - Outfit overrides are never read by the doll.

**Cleanest fix.** Hook **`0x144207300`** (the fill) and also the profile path `0x1442076A0`. After the
original, overwrite `D` from what the world draws:
- **Na'vi:** copy the local client agent's own dresser `*(clientAgent+0xA88)`, which is the same class:
  - the slot strings, through `0x1436F0B30(D, &slot, name)`, the dresser's own add-graph-by-slot call used
    in the fill;
  - the id and gender `D+0x5E8/+0x5EC`;
  - and set the base body with `0x1436F09B0`.

  This shows exactly the world look, outfits included, with no item writes.
- **Human:** NPC dressers are empty (`human_looks.md`). Build `D` from the human replica's graph list
  `+0xAE8`, the same list our `0x1437A6D40` hook writes:
  - the base body `blue/graph objects/character/human_character_01.mgraphobject+root+d` in place of the
    Na'vi body entry;
  - each gear graph through `0x1436F0B30`.

  Whether the doll's rig and animation set accept a human body is **unknown**. Test it with `look set` on
  the doll's `D`.
- Do not change `doll+0xA8`: the menu's equip and inspect logic keeps working on the real Na'vi.

### 3.9 Address list (current build)

| Function | Address |
|---|---|
| `Grant` | `0x140F53CD0` |
| `CreateHarvestItem` | `0x140E426E0` |
| quality formula | `0x1423C11A0` |
| `AddHarvested` | `0x1412B7270` |
| `DropToLootPile` | `0x1412B69B0` |
| `GetHarvestedItemType` | `0x1426CAD60` |
| GUID→uid | `0x1428C5B20` |
| `SetHarvestInteractionEnabled` | `0x1415500D0` |
| `RemoveHarvestPointNode` | `0x142796190` |
| harvestable instance manager update | `0x14156E740` |
| … remove by id | `0x14153BE70` |
| `OnEntityRemoved` | `0x141518A90` |
| world pickup (0x18) | `0x142216630` |
| loot-source pickup | `0x140ECED80` |
| `OnRequestConsume` | `0x140B3C3A0` |
| `ApplyConsumeEffects` | `0x1412C8FA0` |
| `WalletTakeOne` | `0x140BD43E0` |
| `RemoveOne` | `0x140AAB860` |
| `GetConsumeMode` | `0x1428D82D0` |
| quick-slot use | `0x140B8F5C0` / `0x1412ED1B0` |
| craft handler | `0x140B3C700` |
| `Craft` | `0x140B36220` |
| `ConsumeIngredients` | `0x140C30170` |
| create result | `0x140ACA330` |
| `RewardComp::Queue` | `0x1409531E0` |
| `AgentHarvestable::Harvest` | `0x140B90400` |
| `GrantAgentLoot` | `0x140B39A00` |
| carcass list | `0x140B93260` |
| item modify (0x3D) | `0x14290EE70` |
| build from parts | `0x1412D5030` |
| `AddItem` | `0x140A8A810` |
| `RemoveItem` | `0x140ACE660` |
| `SetNotificationsEnabled` | `0x140C06120` |
| wallet Set | `0x141144E30` |
| wallet Subtract | `0x14114AD10` |
| `EntityStates::SetBit` | `0x14295B8A0` |

---

## 4. Next steps (ordered)

"Live" means the user does something in game with a trace on; the agent reads the trace. "Build" means it
can be written directly. Rule for every step: **the client asks, the server decides, and the game mirrors
the server.** A gain is accepted only from a source the server knows: a node it tracks, an NPC it killed, a
recipe it checked, or an admin `/give`.

1. **Close M2 now (build, server only).** **Done 2026-12-10** (starter kit, "other" gains not credited,
   admin `/give`, Drop and category fixed); harvest `0x18` stays accepted with its checks until step 3.
   - Drop the first-visit import, or replace it with a fixed starter kit from `inventory.json`.
   - Refuse "other" gains (log only).
   - Accept reason `0x18` only once step 3 can tie it to a node.
   - Fix Drop (also remove in the game: `SetWalletAmount` for wallet items, `RemoveItem` otherwise) and the
     `ingredient` category key.
2. **Server → game mirror (build).** **Built 2026-12-10, not yet run in game** (`Inventory.call("sync")`,
   §1.1). Live check: join, wait 12 s, look for `inventory sync:` traces and open the menu (I). `Inventory.call("set", {item, count})` in the game module, on the
   server thread, with notifications off so the save stays untouched:
   - wallet items: `SetWalletAmount`;
   - marker and pouch items: `AddItem` / `RemoveItem`.

   The server pushes its counts at join and after every verdict. The game's menu then shows the server's
   inventory. This replaces the "game is the source" model and makes the native menu the UI.
3. **Harvest with shared nodes.**
   - *Build:* hook `Grant` `0x140F53CD0`. Report `{type, pos, kind, score, quality}` and do not call the
     original (mode 2 exists as a switch). The server keys the node by type + position, checks distance
     (server position), node free, rate and type, rolls the yield, stores the regrowth time, and mirrors the
     result (step 2).
   - *Live:* harvest one plant with `inventory add:` plus a temporary trace on `Grant`,
     `SetHarvestInteractionEnabled`, `RemoveHarvestPointNode`, `OnEntityRemoved` and the instance-manager
     remove. This shows what hides the plant and whether it regrows on its own. Then the same plant on two
     clients: compare the GUID and uid.
   - *Build after the live step:* replay "harvested" on the other clients with the call found, and refuse
     grants for harvested nodes regardless.
4. **Eating (build, then a short live check).**
   - Hook `OnRequestConsume` and the quick-slot path. Send `inv:use`.
   - The server checks and decrements, then `inv:effect`. The client calls `ApplyConsumeEffects` and the
     mirror sets the wallet.
   - *Live:* eat once from the menu and once with the quick-consume key, to see which path each takes.
5. **Crafting and cooking.**
   - *Build:* dump the recipe DB `*(realm+0x200)` into the resource. Hook `Craft` → `inv:craft`. The server
     checks the ingredients and the station distance, then grants the result through the mirror. Cooked
     meals are instant consumables, so their effect goes through step 4's apply.
   - *Live:* craft one item and cook one meal with the traces on.
6. **Loot.**
   - *Build:* filter `RewardComp::Queue` reason `0x19` (and `0x18` extras). Server NPC kills roll from a
     server table.
   - *Live:* open one crate with the trace on. That identifies the crate reason and caller; then key crates
     by position like nodes.
   - Drops and trades are pure server work afterwards.
7. **Weapon mods.**
   - *Build:* hook `0x14290EE70` → `inv:modify`. The server checks that it owns the part.
   - *Live:* install a mod as the Na'vi and as the human. Confirm the remote replica shows the part (weapon
     block) and that the human's hand weapon shows it.
8. **Paper doll (§3.8).**
   - *Live, one read:* open the menu (I) with a temporary trace on `0x144206930`, logging `doll+0xA8`,
     `doll+0xF0`, and whether `0x1442076A0` (profile path) ran. Also read the local client agent's worn slots
     (`ReadWorn`) against the server agent's.
   - *Build:* the `0x144207300` post-hook copying the world dresser `+0xA88` (Na'vi) or the human's `+0xAE8`
     list into `D`.
9. **API for server pages (build).** Expose the server ledger to resources: `inv:items` / `inv:gained`
   already exist. Add `use/craft/equip/drop` requests so a server's own page can do what the native menu does.

**Unknown until measured:**
- the plant's removal and regrowth mechanism;
- whether plant uids match across clients;
- which reward caller is the crate;
- which path quick-consume takes;
- the stack count on non-wallet items;
- whether the doll takes the profile path;
- whether the doll rig accepts a human body.
