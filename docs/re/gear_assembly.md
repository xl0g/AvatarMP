# Assembled gear: bases, parts, building and showing them (static analysis)

Same build and conventions as `item_catalog.md` / `remote_appearance.md` (`afop.exe`, image base
`0x140000000`). **[code]** = read in decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game. Every pattern in §8 was checked unique in the executable sections of
both `afop.exe` and `afop_dump.exe`, at the same VA.

## 0. Summary

- **The look of worn gear is in the parts, not in the item type.** All torsos share one item type
  (`item_gear_assembled_torso`), all heads `item_gear_assembled_head`, and so on. An assembled item
  instance holds its parts in `item+0x40` (array of refcounted id objects, count `u32 item+0x48`); each
  part is an ordinary item instance (`*(idobj+0x28)`) whose type is a **gear base** (kind 6) or **gear
  part** (kind 7). The client dresser draws one gear graph **per part**, from the part's type
  (§3) **[code]**. Sending the assembled type GUID (what `Wear()` does now) carries no look at all.
- **Why `Wear()` fails for gear.** `CreateItemForAgent` cannot return 0 (both branches allocate an
  item), so the `-2` comes from **`AddItem`** **[code]**. The gear pouch (class vtable `0x14590F970`,
  pouch 13) has a **per-visual-slot capacity**: its "can add" (`+0x58` = `0x142444990` → `+0xB0` =
  `0x14244C4C0`) refuses when the count of items already held for that character slot
  (`type+0x134`) reaches the configured limit, or when no limit is configured for that slot
  **[code]**. The clone already holds the local player's torso/head/legs/... (one per slot), so a second
  gear item of the same slot is refused. (For `item_gear_assembled_*` our `findInPouch` returns the
  copy the clone already has → "already worn", which is why head/leg/waist "work" but show the
  *local* player's look.) The exact failing code is not proven; §6 gives a one-call diagnostic.
- **Game model [code + inferred]:** one assembled item per slot in the gear pouch; bases and parts are
  items of their own (pouch 5). Adding a **base** to an inventory that has *no* assembled item of the
  matching type makes the game wrap it into a new assembled item automatically (`AddItem` →
  `0x140B3E360` → `0x140AB5780`). Crafting (`0x140ACA310`) and gear modification (`0x14290EE50`,
  reason `CraftingModify` 0x3D) build/rebuild assembled items with `0x1412D5010`.
- **Recipe (§4):** free the slot (unequip + remove the clone's current item of that slot), build the
  part items from the GUIDs, build the assembled item with **`0x1412D5010(factory, info, &parts)`**,
  `AddItem`, equip. Notifications off as for features.
- **Per slot on the wire (§5):** the equipment slot (or the assembled type GUID) + the **ordered list
  of part type GUIDs** (base first). Optional: per-part transmog type (`part+0x178`).
- **Visual-only alternatives (§7):** `S+0x60` overrides still need vanity data (`type+0x238`) — gear
  bases/parts are ignored there. But **`S+0x68` (transmog, key = part category)** accepts any type
  with a graph-object mapping (`type+0x220 != 0`) or kind 10, no vanity check, and re-skins one part of
  the worn assembled item **[code]**. And on the client the override's own mechanism (write gear graph
  strings into the worn item's `+0x180/+0x190`, then re-dress) can be called directly with a base's
  graph strings **[code for the mechanism]**.

## 1. Data layouts [code]

### 1.1 Item instance (0x170 bytes, vtable `0x145AE5320`)

| off | meaning | source |
|---|---|---|
| `+0x08` | item type | everywhere |
| `+0x10` | id object (refcount `+0x08`, 16-byte instance id `+0x18/+0x20`, back-pointer to the item `+0x28`) | `0x1420DAB10`, `0x14377F840` |
| `+0x40` | **parts**: `idobj**` array | `0x1420DAB10` (append), dresser `0x143737D40` |
| `+0x48` / `+0x4C` | parts count / capacity (bit 31 = inline storage) | same |
| `+0x138/+0x140` | camo data (copied from a part type's `+0x240/+0x248`) | `0x14134AC70` |
| `+0x154` | rarity (from the recipe, `R+0x200 +0xC8` table) | `0x14134AC70`, `0x14290EE50` |
| `+0x15C` | value from recipe `+0x80` | `0x14134AC70` |
| `+0x178` | **transmog type** (set only if the type has `+0x220` mapping or kind 10) | `0x14445C450` |
| `+0x180` / `+0x190` | **visual override** gear graph strings (16-byte SSO), index = body (0 = `+0x180`, 1 = `+0x190`) | `0x14445B510`, `0x14442AF60` |
| `+0x1A0` | third override string (knife, kind 0x12) | same |
| `+0x1B0` | transmog material (from `R+0x4D8`) | `0x14445C440` |
| `+0x1B8` / `+0x1C0` | transmog material variant / index (`+0x1C0` falls back to `+0x154`) | `0x14445C490`, `0x14442B060` |

### 1.2 Create-info (0x30 bytes, `MakeItemInfo` `0x1412976E0`)

`+0x00 type*, +0x08 int source, +0x0C float 1.0, +0x10 int level/tier (0), +0x14 int (0),
+0x18 u8, +0x19 u8, +0x20 qword, +0x28 qword (0)`. Sub-infos for parts are copied from the parent with
`0x1412976A0(out, partType, parentInfo)` (copies `+0x08..+0x10`, `+0x19`, `+0x20`, `+0x28`).
**Nothing in the info selects a base or parts** — parts come either from a recipe (§2.2) or from the
explicit list passed to `0x1412D5010`.

### 1.3 Assembly DB `A = *(R+0x200)` and recipes

- Recipe lists at `A+0x08/+0x10`, `A+0x18/+0x20` (`0x1428CB1F0`), plus `A+0x48/+0x50`, `A+0x58/+0x60`
  (`0x1428C97D0`). Each list holds recipe pointers.
- Recipe: `+0x00` vtable (vfunc 0 returns its kind; `1` = gear assembly, used by `0x140AB5780`),
  `+0x08` slot array, `+0x10` u32 slot count, **`+0x70` output item type** (the assembled type),
  `+0x80` rarity key.
- Recipe slot: `+0x10` int (non-zero = fixed part `**(slot+8)`), `+0x18/+0x20` candidate category
  list, `+0x29` u8 "camo source", `+0x2C` level, **`+0x50` category** (object, GUID at `+0x18/+0x20`),
  **`+0x58` default part type** (or `+0x50` resolved through `0x1423C0870`).
- Part type ↔ slot: `0x14244AE70(partType, category)` = `partType+0x190` (category object) GUID
  `+0x18/+0x20` equals `category+0x18/+0x20`.
- Lookups:
  - `0x1428C9F40(A, &outList, type)`: all recipes whose output (`+0x70`) has the GUID of `type`.
  - `0x1428CB1F0(A, type)` / `0x1428E97E0(type)`: first recipe with output `type` (gear assembly
    recipe of an assembled type).
  - **`0x1428CB020(baseType)`**: the assembled output type for a base (via `0x1428C3C00`), 0 if none.

## 2. How the game builds assembled gear [code]

### 2.1 `CreateItemForAgent(agent, info)` = `0x1414B1610`

`0x1428C9F40(A, &list, info.type)`; no recipe → plain item `0x1412D35D0(factory, info)`; else
`0x141570350(agent, recipe, info, recipe)`: for each recipe slot it picks a part type (fixed type,
`+0x58` default, or the **first item type of the whole DB** that matches a candidate category, is not
assembled (`type+0x148 == 0`), has `type+0x230 >= level` (level = `info+0x10`, else slot `+0x2C`) and
passes `0x1427F5720(agent+0x338, type)` (first-party add-on list `type+0x178/+0x180`)), creates it
recursively (`0x141570760`) and finally `0x1412D5010(factory, info, &parts)`. Never returns 0 unless the
allocation fails. So `CreateItemForAgent(item_gear_assembled_torso)` gives a torso made of default
parts, not a chosen base.

### 2.2 `AddAssembled(inv, assembledType, idobj list*, ctx)` = `0x140AB5780`

Called by `AddItem`'s pre-step `0x140B3E360` (below). Builds `info = MakeItemInfo(assembledType, src 6)`.
For kind 1/2 (gear/tool) it walks the gear recipe `0x1428E97E0(assembledType)` slot by slot: uses a
given part whose type matches the slot category (`0x14244AE70`), else creates the slot's default part
`+0x58` with `CreateItemForAgent`. **It stops after the first part unless the game config
`*0x14239F130()` vfunc `+0xA8` returns true** (so normally: base only). Then
`item = 0x1412D5010(factory, info, &parts)` and `AddItem(inv, item, ctx(reason 0x3B, or 0x32 for
mailbox/hidden reward))`. Returns AddItem's result, not the item.

### 2.3 Base → assembled wrapping in `AddItem` (`0x140A8A7F0` → `0x140B3E360`)

If the added item's type is kind 6 or 8 (`0x142444EC0`), or kind 6..9 with reason Debug (0x33):
`asm = 0x1428CB020(baseType)`; **if the gear pouch has no item of type `asm`** (`0x1428EC940`), it calls
`0x140AB5780(inv, asm, [base], ctx)` and AddItem returns its result; the base itself is not added to a
pouch. Otherwise the base is added normally (pouch 5). This is the game's own "loot a base → wear it"
path.

### 2.4 Build from parts: `0x1412D5010(factory, info, list*)`

```
item = new 0x170; 0x1420307C0(item, &newInstanceId, info.type, &info.src, info.f0C); vtable 0x145AE5320
for e in list (u64* data, u32 count): if e && *(e+0x28): 0x1420DAB10(item, *(e+0x28))   // append part
0x14134AC70(item, info)     // rarity/camo from the recipe and the parts (needs the parts already in)
0x1421FF440(factory, item)  // register
return item
```
`0x1420DAB10(item, partItem)` = `item+0x40` append of `*(partItem+0x10)` with refcount +1 (thunk:
`add rdx,10h; add rcx,40h; jmp`). `factory` = `*(*(*(u64*)0x1496A17A0 + 0x90) + 0x48) + 0x30`
(`0x14094F460`, `0x141D196E0`), same as `CreateItemForAgent`.

### 2.5 Other users

Crafting `0x140ACA310` (recipe `param_2[0xE]` = output type, parts list, extra mods via `0x1420EE2B0`,
reasons 0x1B/0x1D); gear modification `0x14290EE50` (moves new parts out of the inventory with inv
vfunc `+0x70`, appends them with `0x1420DAB10`, reason 0x3D); loot/script add of a base goes through
§2.3; loadout `0x140B70050`; hidden rewards `0x140ACE730`. Shops/crafting UI end in the same helpers
**[inferred from the call graph, UI not read]**.

## 3. Q2 — how the client draws an assembled item [code]

Dresser `D = *(clientAgent+0xA88)`, body/gender byte `D+0x5EC`.
`Dress(D, item, 0)` = `0x143737D40`:
1. `graph = item->vfunc+0x10(item, gender, 0)` (the container's own graph; empty for assembled types
   **[inferred]**), registered for slot `type+0x130`.
2. If `item+0x180` **and** `item+0x190` are non-empty (visual override, §7.2): draw those, skip parts.
3. Else `0x1438173F0` (material/tint from `type+0x190`, rarity) and **`0x1436F0CE0(D, type, item+0x40, …)`**:
   for each part `p = *(idobj+0x28)` it gets the part's graph list with `0x14442AF60(p, &list, gender, 0)`
   and dresses each graph.

Part graph `0x14442AF60(p, out, g, alt)` (disassembled): `p+0x180+g*0x10` override string if set; else
if the **transmog type** `p+0x178` has a graph-object mapping `+0x220` → that mapping; else the part's
own type: `type+0x220` mapping (if the global flag `0x148DF5F81`), else `type+0x1F0+g*0x10` string, else
`type+0x210`. Material variant per part `0x14442B060`: `p+0x1C0` else `p+0x154` (rarity).

**Minimum per slot to reproduce a look:** the part types in order (base + parts). Rarity
(`item+0x154`) and camo come from the recipe and the parts (`0x14134AC70`), so building the item from
the same part types reproduces them. Transmog on a part (`p+0x178`) is extra; send it if non-null.

## 4. Q1 — recipe: give an agent a specific assembled gear and wear it (server thread)

```cpp
// agent = clone (or local player for a test); everything inside __try; realm 3 (WorldOwner::Tick).
uintptr_t D   = *(uintptr_t*)(*(uintptr_t*)(base + 0x98ADBC0) + 0x218);
uintptr_t inv = *(uintptr_t*)(agent + 0x210);
SetNotificationsEnabled(inv, 0);                                  // 0x140C06100

uintptr_t baseType = FindType(D, baseGuid);                      // 0x1423C0630
uintptr_t asmType  = AssembledTypeOfBase(baseType);              // 0x1428CB020 (or send it)
uint32_t  eq       = *(uint32_t*)(asmType + 0x130);              // equipment slot

// 1. free the slot: the gear pouch keeps one item per character slot
uintptr_t h = *(uintptr_t*)(inv + 0xA8 + eq * 8);                // equipped id object
uintptr_t old = h ? *(uintptr_t*)(h + 0x28) : 0;
if (!old) old = FindInPouch(inv, &kGearPouch13, asmType);        // 0x1428D5740
alignas(16) uint8_t ctx[0x80] = {}; int reason = 0x17;
AddCtxInit(ctx, &reason);                                        // 0x141B61BF0
if (old) {
    auto vt = *(void***)inv;
    ((void(*)(uintptr_t,uintptr_t,uint8_t))vt[0x60/8])(inv, old, 1);  // unequip (as 0x14290EE50)
    RemoveItem(inv, old, ctx);                                   // 0x140ACE640
}

// 2. part items (base first), plain items, no recipe logic
uintptr_t factory = *(uintptr_t*)(*(uintptr_t*)(*(uintptr_t*)(base + 0x96A17A0) + 0x90) + 0x48);
factory = *(uintptr_t*)(factory + 0x30);
void* ids[8]; uint32_t n = 0; int src = 6;                      // 6 = what 0x140AB5780 uses
for (guid : {baseGuid, partGuids...}) {
    alignas(16) uint8_t pi[0x30] = {};
    MakeItemInfo(pi, FindType(D, guid), &src);                   // 0x1412976E0
    uintptr_t part = CreatePlainItem(factory, pi);               // 0x1412D35D0
    ids[n++] = *(void**)(part + 0x10);
}
struct { void** data; uint32_t count, cap; } list { ids, n, n };

// 3. the assembled item, built like the game builds it
alignas(16) uint8_t info[0x30] = {};
MakeItemInfo(info, asmType, &src);
uintptr_t item = BuildAssembled(factory, info, &list);           // 0x1412D5010
AddCtxInit(ctx, &reason);                                        // fresh ctx
if (AddItem(inv, item, ctx))                                     // 0x140A8A7F0
    ((void(*)(uintptr_t,uintptr_t,uint8_t))(*(void***)inv)[0x58/8])(inv, item, 1);   // equip
SetNotificationsEnabled(inv, was);                               // clone: leave 0
```

Notes:
- **Shortcut (game's own path, base only):** after step 1, `CreateItemForAgent(agent, info(baseType))`
  (or `0x1412D35D0`) + `AddItem(inv, base, ctx)` makes the game build and add the assembled item
  itself (§2.3); then `FindInPouch(inv, &13, asmType)` and equip. Good first test because it needs no
  new functions; it ignores parts (default parts / none).
- The part items are owned only by the assembled item (refcounted ids); they are not added to a pouch
  (same as `0x14290EE50`, which takes them out of the inventory) **[code]**. Our own reference to each
  new part item is not released → a small leak per build **[inferred]**.
- `RemoveItem` on an equipped item: whether it unequips by itself was not traced; the explicit
  unequip (inv vfunc `+0x60(inv, item, 1)`, used by the game in `0x14290EE50`) is done first.
- Order of parts: put the base first; the dresser draws them in list order. Recipe slot order is
  base first in `0x140AB5780` **[inferred: the break after the first part only makes sense if slot 0
  is the base]**.
- Why the explicit list instead of `0x140AB5780`: that one keeps only the first part unless the config
  flag is set (§2.2), returns no item pointer, and uses reason 0x3B.

## 5. What the sender reads (own server agent `A`, `inv = *(A+0x210)`)

For each gear equipment slot `eq` (`< 0x10`) with `h = *(inv+0xA8+eq*8)`: `item = *(h+0x28)`,
`type = *(item+8)`. If `type+0x128 == 1` and `*(u32*)(item+0x48) > 0` (assembled): for
`i < *(u32*)(item+0x48)`: `p = *(*(u64**)(item+0x40))[i] + 0x28)`, part GUID `*(p+8)+0xC8`;
optional transmog GUID `*(p+0x178) ? *(p+0x178)+0xC8 : 0`. Send
`{u8 eq, u8 nParts, guid parts[n], guid transmog[n]}`; a plain gear item (no parts) keeps sending its
type GUID as now. `S+0x60` overrides (vanity) stay as they are (`remote_appearance.md` §12).

## 6. Diagnostic for the failing add (one call, read only)

```cpp
uintptr_t pouch = *(uintptr_t*)(inv + 0x28 + 13*8);              // gear pouch, vtable 0x14590F970
struct { void* d; uint32_t n, c; } noParts {};
int code = -1;
((int*(*)(uintptr_t,int*,uintptr_t,void*,void*))(*(void***)pouch)[0x58/8])(pouch, &code, type, &noParts, ctx);
// 0 ok, 2 refused by 0x14244C4C0 (slot full / no limit for the slot), 4 unique and owned,
// 7 first-party add-on missing
```
`0x14244C4C0`: pouch `+0x30` pouch id, `+0x48` u8 "no slot limit", `+0x60` config (slot → limit at
entry `+0x18`, map `+0x08`), `+0x50` map slot → count **[code]**. Also log `*(u8*)(pouch+0x48)` and the
count/limit for the slot. Full chain of `AddItem`: `0x140A8B8E0` → route `0x1428D82B0` (gear with a
blueprint key `type+0x1A8 → +0x18`: route 1 = "same type already held" → only learns the blueprint in
`agent+0x738` (= player component `+0xBD18`, set in `0x140C59DF0`) and does **not** add the item) →
`0x14287D0B0` → `0x14287D170` → `0x1428F54F0` (pouch `+0x58`, then `0x14288E4D0`) **[code]**.

## 7. Q3 — visual-only paths

### 7.1 `S+0x60` overrides (key = character slot) — vanity types only [code]

Client callback `0x143799CB0` requires `ov->+0x238` (vanity data) for non-banshee items; gear bases
(kind 6) and parts (kind 7) have none in the catalog sense (check `vanity=` in the dump) → ignored.
Unchanged from `item_catalog.md` §7.

### 7.2 Same mechanism, called directly on the client replica [code for each call; combination inferred]

What the override callback does per slot, with any strings:
```cpp
uintptr_t dresser = *(uintptr_t*)(clientAgent + 0xA88);
uint32_t eq = *(uint32_t*)(*(uintptr_t*)(wornItem + 8) + 0x130);
ClearSlot(dresser, &eq);                                         // 0x143823300
SetVisualOverride(wornItem, &graphForBody1, &graphForBody0, (void*)(base + 0x9A8CC78)); // 0x14445B510: +0x190, +0x180, +0x1A0
Dress(dresser, wornItem, 0);                                     // 0x143737D40
// restore: 0x144452A50(wornItem) then ClearSlot + Dress
```
`graphForBody0 = baseType+0x1F0`, `graphForBody1 = baseType+0x200` (SSO strings; fall back to `+0x210`
when empty). One graph only: parts and camo/material are lost, and a base whose look comes from its
graph-object mapping (`type+0x220 != 0`) has no usable strings. Purely client-side (client realm,
replica's worn item), so it survives only until the game re-dresses the slot.

### 7.3 `S+0x68` transmog (key = 16-byte part category) — accepts gear types [code]

Client callback `0x143797A30`: for each key finds the worn assembled item and its part with that
category (`0x14377F840`: category object `0x1428CB180(*(R+0x378), key)`; inventory items of the
category, or for players the worn item of the category's slot `cat+0x9C` and its part whose
categories (`0x14239ED40`) contain it). Then **no vanity check**: `0x1436F52C0(part, entry)` →
`0x14445C450(part, FindType(entry+0x30))` stores the type in `part+0x178` **if the type has a
graph-object mapping (`+0x220`) or is kind 10**; material from `entry+0x50` (`R+0x4D8`), variant
`entry+0x70`; then re-dresses the container through the parts path. So a base/part GUID of the **same
category** as the worn part works as a per-part visual override when its type has `+0x220`. Write it
on the clone with `0x140C66DB0` (16-byte key map, `remote_appearance.md` §9/§12). Key = the worn
part's category GUID (`partType+0xE8`, `myAssemblyPartCategory`) **[the key ↔ `+0xE8` mapping is from
`remote_appearance.md` §12, the lookup by `R+0x378` is code]**. It cannot add a part that the worn
item does not have.

## 8. Patterns (unique in both `afop.exe` and `afop_dump.exe`, same VA)

| Function | VA | Pattern |
|---|---|---|
| build assembled item from parts `(factory, info, list*)` | `0x1412D5010` | `48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 40 48 8B E9 ? ? ?` |
| add part to item `(item, partItem)` (thunk) | `0x1420DAB10` | `48 83 C2 10 48 83 C1 40 E9 ? ? ?` |
| inv: add assembled from type + parts `(inv, type, list*, ctx)` | `0x140AB5780` | `48 8B C4 4C 89 48 20 48 89 48 08 55 53 56 41 57` |
| AddItem pre-step: wrap a base `(inv, item, ctx)` | `0x140B3E360` | `48 89 5C 24 10 48 89 7C 24 18 55 41 56 41 57 48` |
| assembled type of a base `(baseType)` | `0x1428CB020` | `48 89 5C 24 08 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B F9 8B 15 ? ? ? ? 48 8B 1C D0 B8 EC 0E 00 00 80 3C 18 00 75 05 E8 ? ? ? ? 48 8B 0D ? ? ? ? 4C` |
| gear recipe of an assembled type `(type)` | `0x1428E97E0` | `48 89 5C 24 08 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B F9 8B 15 ? ? ? ? 48 8B 1C D0 B8 EC 0E 00 00 80 3C 18 00 75 05 E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B D7 B8 E0 03 00 00 80 3C 18 03 48 0F 44 0D 95 43 FC 06 48` (contains a RIP displacement: re-make after an update) |
| recipes with output type `(A, list*, type)` | `0x1428C9F40` | `41 54 41 56 48 83 EC 48 48 89 6C 24` |
| AddItem route + pouch add `(inv, u8* res, item, ctx)` | `0x140A8B8E0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 20 57 48 83 EC 30 49 8B F9 C6` |
| capacity check `0x1428F54F0` | `0x1428F54F0` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 30 33 F6 4D 8B` |
| client: set item visual override `(item, s190, s180, s1A0)` | `0x14445B510` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 49 8B D9 48 81 C1` |
| client: reset item visual override `(item)` | `0x144452A50` | `48 89 5C 24 08 57 48 83 EC 20 48 8D 99 80 01 00` |
| client: dresser clear slot `(dresser, u32* eqSlot)` | `0x143823300` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 02 48 8D 79 10 33 DB 48` |
| client: dresser dress item `(dresser, item, u8)` | `0x143737D40` | `48 85 D2 0F 84 9E 01 00 00 53 57 41` |
| client: re-dress hair under helmet `(ctx, type)` | `0x1436F4C20` | `40 53 56 57 48 83 EC 30 48 8B DA 48 8B F1 48 85` |

Already in `item_catalog.md` §5: `MakeItemInfo 0x1412976E0`, `CreateItemForAgent 0x1414B1610`, plain
item create `0x1412D35D0`, `AddCtxInit 0x141B61BF0`, `AddItem 0x140A8A7F0`, `RemoveItem 0x140ACE640`,
`SetNotificationsEnabled 0x140C06100`, DB lookup `0x1423C0630`, find in pouch `0x1428D5740`.
Data: item factory root `*(u64*)0x1496A17A0` (`+0x90` → `+0x48` → `+0x30`); empty SSO string
`0x149A8CC78`; gear pouch vtable `0x14590F970` (`+0x20` add `0x140A8A6B0`, `+0x48` equip sync
`0x140B7BCE0`, `+0x58` can-add `0x142444990`, `+0xB0` slot capacity `0x14244C4C0`); pouch class ctors
at `0x140ACB347..0x140ACB555` (vtables `0x14590F630/F700/F7D0/F8A0/F970/FA40/FB10`).

## 9. Risks

1. **Replication of the parts to the client replica is assumed**: the game's own path (§2.2) builds
   and adds exactly the same way, and coop players see each other's gear, so the item serializer
   very likely carries the parts. Not traced **[inferred]**.
2. Removing the clone's worn item: `RemoveItem` + the pouch remove sync run with notifications off
   (clone flag permanently 0) — required, or the real save loses that item (`item_catalog.md` §4.4).
   Never do step 1 on the local player.
3. Slot limit semantics (§6) are read from code, not observed; if the limit for a slot is 0 / absent,
   even an empty slot refuses — the diagnostic tells.
4. Gender: a base with only one of `+0x1F0/+0x200` filled is probably single-gender; the dresser
   then falls back to `+0x210` or draws nothing.
5. `0x140AB5780`/`0x140B3E360` use reason 0x3B and run the add finalizer; with notifications off no
   save/profile writes (same gate as before) **[code for the gate]**.
6. Leaked part references (small) and leaked ids if `AddItem` fails (release with `0x143261190` on
   the id object if needed **[inferred: it is the refcount release used everywhere]**).

## 10. First in-game test

Back up the save. Clone only, notifications off on the clone's inventory (as for features).
1. Log, for the **local** player, each equipped gear slot: item type name, `item+0x48` part count, and
   each part's type name/GUID (§5). Expect `item_gear_assembled_torso` with an
   `item_bespoke_gear_base_torso_*` first.
2. Clone: run the §6 diagnostic for `item_gear_assembled_torso` and log `code` → confirms the cause.
3. Clone: §4 recipe for the torso with one base GUID from the catalog that differs from the local
   player's (e.g. `item_bespoke_gear_base_torso_005`). Expect the clone's torso to change, the local
   player's not. If `AddItem` still fails, try the shortcut (base only, §4 notes) and log both.
4. Quit without saving, reload: the local player's gear and inventory unchanged.
