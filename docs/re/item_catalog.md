# Item catalog, granting items, visual-only paths (static analysis)

Same build and conventions as `remote_appearance.md` (`afop.exe`, image base `0x140000000`).
**[code]** = read in decompiled/disassembled code, **[inferred]** = deduced. Nothing here was run in game.

## 0. Summary

- **Catalog.** `D = *(realm+0x218)` (realm object `*(realm==3 ? 0x1498ADBC0 : 0x1498ADBB8)`, i.e. the same
  `kServerRealmObjectRva = 0x98ADBC0` object on the server thread) holds **every item type**: a flat array
  `*(D+0x08)` of `u32 *(D+0x10)` item-type pointers, plus a GUID hash (`D+0x48`). Each item type has its
  GUID at `+0xC8`, its internal **instance-name** at `+0x98`, kind (`myItemTypeEnum`) at `+0x128`, pouch
  at `+0x12C`, equipment slot `+0x130`, character/visual slot `+0x134` — all taken from the game's own
  serializer **[code]** (§1, §2). Walk recipe in §3.
- **Granting any item.** The game's own script node `Script:AgentAddItemToInventory` (Execute
  `0x140E8AAC0`) is the clean model: build a create-info (`0x1412976E0`), create the item for the agent
  (`0x1414B1610`), add it with reason `Script` (`0x141B61BF0` + `0x140A8A7F0`), then equip
  (`0x140AD7E80`). No reward/progression logic is on that path **[code]** (§4).
- **The save is written by the inventory itself.** Every pouch add/move/equip mirrors the change into the
  login blob's saved inventory `C.myInventory` (`*(L+0x3E0)` handle `+0x3D8`) through
  `0x141014A10` / `0x14110C710` / `0x14110F4C0` / `0x141148EB0`, and `0x140B86120` adds events,
  quest/codex hooks and a profile bit write. **All of it is gated by the inventory's
  "notifications" flag**, which the game itself clears while loading the save:
  `SetNotificationsEnabled(inv, 0)` = `0x140C06100` **[code]** (§4.3). Clear it around (or, for clones,
  permanently instead of) any grant/equip.
- **Important for the current code:** `WriteFeatures` in `player_clone.cpp` equips on the clone's
  inventory with the flag still set, so each equip goes through pouch vfunc `+0x48` → `0x140B7BA40` →
  the **real** save's saved inventory (clone `agent+0xB48` → real client → shared `L`) **[code]** (§8).
- **Features without ownership:** there is no override-style block for hair/tattoos/etc.; the only path is
  inventory items (pouch 9, slots `0x10..0x1F`) — grant + equip (§6).
- **Overrides (`*(S+0x60)`):** the client callback `0x143799CB0` does **not** check unlocks, but it only
  renders an override type that has **vanity data** (`type+0x238 != 0`); a plain gear type is silently
  ignored. It also needs an item worn in that character slot (§7).

## 1. Item database `D = *(realm+0x218)` [code]

Realm selection (seen in `0x14377C0C0`, `0x1414B1610`, `0x140D0AED0`, …):
`realm = *(u8*)(TlsSlots[*(u32*)0x149C48740] + 0x3E0)`; object `R = *(realm==3 ? 0x1498ADBC0 : 0x1498ADBB8)`;
`D = *(R+0x218)`. On the server thread that is the same object as `server_world.cpp`'s
`kServerRealmObjectRva`. The client realm (`0x1498ADBB8`) has its own `D`; GUIDs are the same, pointers
differ **[inferred]**. Use the server one on the server thread.

| D offset | meaning | source |
|---|---|---|
| `+0x08` | `ItemType**` array (all item types) | `0x1423C0870` (linear scan) |
| `+0x10` | `u32` count | `0x1423C0870` |
| `+0x48` | hash entries, 0x18 bytes each `{u64 guid[2]; ItemType* type}`, followed by bucket/next arrays | `0x1423C0630` |
| `+0x50` | `u32` entry count | `0x1423C0630` |
| `+0x54` | `u32` bucket parameter (`n*2-1` buckets) | `0x1423C0630` |

Lookup by GUID: `ItemType* 0x1423C0630(D, const u64 guid[2])` (in `afop.exe` a 5-byte jmp thunk;
callable as is).

Other realm members met on the way: `R+0x200` item assembly/recipe DB (gear bases with parts),
`R+0x448` customization config (§6), `R+0x2A8`, `R+0x4D8`, `R+0x5B0` (item side tables, not needed).

### 1.1 Item type layout (native object; names from the serializer `0x14267F6C0`) [code]

| off | field | type / notes |
|---|---|---|
| `+0x00` | vtable | vfunc `+0x28` "is equippable gear", `+0x30` |
| `+0x18` | `myUIName` | 0x30-byte loc-string: `+0x18` 16-byte loc id, `+0x28` string (SSO, flag byte `+0x37`), `+0x38` int, `+0x40` u8 (layout from node `BClient:ItemTypeNode:Name` Execute `0x1443FA5A0`) |
| `+0x48` | `myUIDescription` | same 0x30 layout |
| `+0x78` | `myUIImage` | 0x30 |
| `+0x98` | **`:instance-name`** | SSO string, 16 bytes: `char* s = *(u8*)(t+0xA7) ? *(char**)(t+0x98) : (char*)(t+0x98)` (exact test used by `0x1420307C0`) |
| `+0xA8` | `:juice-filename` | SSO string, same scheme (flag `+0xB7`) **[inferred flag]** |
| `+0xC8` | **`:instance-uid`** | 16-byte GUID (the id used everywhere) |
| `+0xD8` | `myItemCategory` | |
| `+0xE8` | `myAssemblyPartCategory` | |
| `+0x118` | `myGearScore` | |
| `+0x128` | **`myItemTypeEnum`** (kind) | u32, enum §2.1 |
| `+0x12C` | **pouch** | u32, enum §2.2 (`0x1428D82B0`, `0x14287D0B0`: `inv+0x28+pouch*8`) |
| `+0x130` | **`myEquipmentSlot`** | u32 (features `0x10..0x1F`) |
| `+0x134` | **`myCharacterItemSlot`** | u32 — the "visual slot" key of the override map |
| `+0x13C` | `myIsWeapon` u8 | |
| `+0x13D..+0x13F` | `myIsTradable`, `myIsDestructible`, **`myIsHidden`** (`0x14244A350`, used to drop hidden features from randomize) | u8 |
| `+0x140` | `myAutoEquip` u8 | auto-equipped on add (`0x1420F2A20` in `0x140B86120`) |
| `+0x141` / `+0x142` | `myCanUnequip` / `myIsUnique` | u8 |
| `+0x145..+0x14C` | `myIsObtainable`, `myCanBeSold`, `myIsOfferable`, `myDisableAutoCraft`, `myHideQuality`, `myHideRarity`, `myShouldReplaceHair` (`+0x14B`), `myIsNewGamePlusItem` | u8 |
| `+0x158` | `myPartCategory` | |
| `+0x178` | `myFirstPartyAddonTypeAssociationList` | list `{u32*, u32 count @+0x180}` |
| `+0x190` | ptr, `+0x18/+0x20` GUID (linked type), `+0x9C` int | used by `0x1423C0870`, `0x14244B6D0` |
| `+0x1A8` | **subtype data pointer** (`myCustomizationData` for features, `myStackableData`, `myStoreBundleItemData`, … — one per subclass) | serializers `0x141336F70` etc. |
| `+0x1E8` | `myRequiresGearGraph` | |
| `+0x1EA` | `myIsCharacterSpecific` u8 | used by the save sync |
| `+0x1F0` | `myGearGraphFilenames.myFemale` | 16-byte SSO string |
| `+0x200` | `myGearGraphFilenames.myMale` | 16-byte SSO string |
| `+0x210` | `myGearGraphFilename` | 16-byte SSO string |
| `+0x220` | `myGraphObjectMapping` | |
| `+0x230` | `myRarityOverride` | copied into the item |
| `+0x238` | **`myVanityData`** ptr: `+0x08` int vanity kind (`0x14241FCE0`), `+0x10` u32 vanity id (key into `*(S+0xF8)+0x80`), `+0x18`/`+0x28` visual refs, `+0x38` SSO string | only vanity items |
| `+0x240` | `myItemCamoData` | |
| `+0x258` | `myIsCustomizationSharedWithGameMode` | |
| `+0x260` | `myBonusList` | |
| `+0x2A8` | `myTags` | |

**Gender restriction** is not a single field. Gear and features carry one gear graph per body
(`+0x200` male, `+0x1F0` female). A type with one of them empty is very probably meant for the other
gender only **[inferred]**. Dump both and check at runtime.

## 2. Enums (strings in the exe, values match the code)

### 2.1 `myItemTypeEnum` (`type+0x128`, string at `0x1458DB2B0`)

`0 Material, 1 Gear, 2 Tool, 3 Stackable, 4 MountFlying, 5 AITool, 6 GearBase, 7 GearPart, 8 WeaponBase,
9 WeaponPart, 10 SongcordHolder, 11 CustomizationFeature, 12 Vanity, 13 StoreBundle, 14 TimeSaver,
15 TimeSaverMaterialRarityToken, 16 FestivalWeeklyReward, 17 Food, 18 GearKnife, 19 Quest, 20 Invalid`.
Checked against code: `==4` banshee item (`0x14244B6C0`, override handler), `6/8` assembled bases
(`0x142444EC0`), `6..9` parts, `0x12` knife (`0x143799CB0`) **[code + inferred for the rest]**.

### 2.2 Pouch (`type+0x12C`, `inv+0x28+pouch*8`, string at `0x145A4A600`)

`0 GearAndWeaponMaterial, 1 FoodMaterial, 2 AmmoMaterial, 3 Food, 4 WeaponPart, 5 GearPart, 6 Overflow,
7 Mailbox, 8 Quest, 9 CustomizationFeature, 10 BansheeCustomization, 11 Unlimited, 12 QuickConsume,
13 Gear, 14 Stash, 15 HiddenItem` (matches the jump table in `0x140C06100`: 3 = Food class, 13 = Gear class).

### 2.3 Add/remove reason (ctx `+0x58`, string at `0x145C42830`)

`0x02 Quest, 0x03 Vendor, 0x06 ConsoleCommand, 0x08 LoadFromPersistence, 0x0B LoadDefault, 0x0C Mailbox
(no auto-equip), 0x17 Script, 0x23 LootPile, 0x32 HiddenReward, 0x33 Debug, 0x34 Reward, 0x38 TemporaryGear,
0x3D CraftingModify (no notification), 0x40 ForceEquip, 0x45 Outfit` (70 values, index = value).
`Script` (0x17) is what the script nodes use; it is not on any special-case list in `0x140B86120` except
the generic one **[code]**.

## 3. Recipe: dump the catalog (client, server thread, read only)

```cpp
// In the WorldOwner::Tick hook (realm 3). All reads; wrap in __try.
uintptr_t R = *(uintptr_t*)(gBase + 0x98ADBC0);
uintptr_t D = *(uintptr_t*)(R + 0x218);
uintptr_t* types = *(uintptr_t**)(D + 0x08);
uint32_t   n     = *(uint32_t*)(D + 0x10);
auto sso = [](uintptr_t p) -> const char* {       // 16-byte small string, flag in its last byte
    return *(uint8_t*)(p + 0xF) ? *(const char**)p : (const char*)p; };
for (uint32_t i = 0; i < n; ++i) {
    uintptr_t t = types[i]; if (!t) continue;
    const uint64_t* g = (const uint64_t*)(t + 0xC8);
    uint32_t kind = *(uint32_t*)(t+0x128), pouch = *(uint32_t*)(t+0x12C);
    uint32_t eq = *(uint32_t*)(t+0x130), cs = *(uint32_t*)(t+0x134);
    uintptr_t vanity = *(uintptr_t*)(t+0x238);
    fprintf(f, "%016llX%016llX\t%s\tkind=%u pouch=%u eq=%u char=%u hidden=%u auto=%u vanity=%d vkind=%d"
               "\tname=%s\tmale=%s\tfemale=%s\n",
        g[0], g[1], sso(t+0x98), kind, pouch, eq, cs, *(uint8_t*)(t+0x13F), *(uint8_t*)(t+0x140),
        vanity != 0, vanity ? *(int*)(vanity+8) : -1, sso(t+0x28), sso(t+0x200), sso(t+0x1F0));
}
```

Cross-check: `0x1423C0630(D, g)` must return `t` for every entry. Guard the strings (length cap,
`IsBadReadPtr`-style check) on the first run: the SSO flag offsets for `+0x28/+0x1F0/+0x200` are from
the serializer types, not from a reader **[inferred]**.

Useful filters: features = `kind==11`, pouch 9, `eq` in `0x10..0x1F`; gear = `kind` 1/6/18 with
`eq<0x10`; vanity (usable as override) = `vanity != 0`; banshee = `kind==4` or pouch 10.

## 4. Recipe: give an agent any item, then equip it (server thread)

### 4.1 What the game does (`Script:AgentAddItemToInventory`, Execute `0x140E8AAC0`) [code]

For each (agent, itemType, value, equip?) input:

```
info  = 0x1412976E0(info[0x30], itemType, &src=5)   // {+0 type, +8 src, +0xC 1.0f, +0x10..+0x2F 0}
*(u32*)(info+0xC) = value                            // node input; leave the default otherwise
item  = 0x1414B1610(agent, info)                     // creates the item instance (0x170-byte object)
inv   = *(agent+0x210)                               // 0x140CEF6E0
ctx   = 0x141B61BF0(ctx[0x80], &reason=0x17)         // 0x140C5AE70 init + ctx+0x58 = reason
0x140A8A7F0(inv, item, ctx)                          // AddItem -> pouch type+0x12C
if (equip) 0x140AD7E80(inv, item, 1)                 // inventory vt slot 11 (+0x58), see remote_appearance §10
```

- `0x1414B1610`: if the type is an assembled item in `*(R+0x200)` it builds it from parts through
  `0x141570350` (part picks depend on the agent: `0x1427F5720`), else `0x1412D35D0` (factory
  `*(*(*(0x1496A17A0)+0x90)+0x48)+0x30`, `new 0x170`, vtable `0x145AE5320`). Item instance: `+0x08`
  item type, `+0x10` refcounted id object (`+0x18/+0x20` 16-byte instance id, `+0x28` back-pointer),
  `+0x40/+0x48` part list, `+0x154` rarity. No save/profile access on that path **[code for the
  functions read; factory internals inferred]**.
- `0x140A8A7F0(inv, item, ctx)` → `0x140A8B8E0` (stackable split via `0x1428D82B0`) →
  `0x14287D0B0` → `0x14287D170` (capacity check `0x1428F54F0`, pouch vfunc `+0x20` add) →
  `0x142967D70` → **`0x140B86120`** (finalize). Returns true when added.
- Other item creation sites with the same building blocks: loadout `0x140B70050` (reason 0x0B),
  `0x140ACE730` (pending items from `L`, reason 0x32).

### 4.2 Side effects of a normal add (what to avoid)

`0x140B86120` (inv, item, &pouch, ctx, u8):
1. always: replicated "item added" state (`0x1499A2018` on `*(agent+0x7A8)`), auto-equip if
   `type+0x140` and reason ≠ Mailbox **[code]**;
2. **only if `*(u8*)(inv+0x221)`** (notifications): event queue `0x141E1B670`, quest item counters
   `0x140EF91C0`, owner notification + codex `0x140B909B0` (`0x140C12940`, `0x140C13C70`), knife
   `0x140C8E790`, discovery `0x141546510` (`agent+0xB58`), and **profile write** `0x1411449A0(P, &cat)`
   (ORs a category bit into the profile field at handle `+0xB8`, P of `agent+0xB48`'s client) **[code]**.

Pouch sync (all pouch classes, 8 template copies each): add `0x140A8AA60` →
**`0x141014A10(C.myInventory, item, &pouch, 0)`**; move `0x140BD6480`/`0x140BDDD70` →
`0x14110C710` / `0x14110F4C0`; equip changed = pouch vfunc `+0x48` (`0x140B7BA40`) →
**`0x141148EB0`** (via `0x1410705C0`/`0x1410706F0`), character-specific items → `C+0x378` handle
(`0x141013670`, `0x141153F70`, `0x1410CDF00`); material storage → `0x1410DE970` on `C+0x3D0` handle.
`C` is always `*(*(*(*(agent+0xB48)+0x38)+8)+0x210)+0x3E0` (`0x140CEFF40`) — **for a clone that is the
real player's save** **[code]**.

Every one of those sync functions first calls the pouch gate (`0x140C0A3C0` / `0x140C0A460` /
`0x140C0A500`): `*(u32*)(agent+0x514) == 2 && pouch.flag != 0`, where `pouch.flag` is `+0x50`
(`+0x78` Food pouch, `+0x68` Gear pouch) **[code]**.

### 4.3 The switch: `SetNotificationsEnabled(inv, u8)` = `0x140C06100` [code]

Sets `inv+0x221` and every pouch's flag (`inv+0x28..+0xA8`, offset per pouch class as above). The game
calls it with 0 before loading the saved inventory and with 1 after (`0x140B72530`). With it at 0:
no saved-inventory writes (add, move, equip), no events/quest/codex, no profile bit — the item is still
created, added, replicated and equipped.

```cpp
// server thread, agent = player agent (local player or clone)
uintptr_t inv = *(uintptr_t*)(agent + 0x210);
uint8_t was = *(uint8_t*)(inv + 0x221);
SetNotificationsEnabled(inv, 0);                         // 0x140C06100
alignas(16) uint8_t info[0x30] = {}, ctx[0x80] = {};
int src = 5, reason = 0x17;
MakeItemInfo(info, type, &src);                          // 0x1412976E0
uintptr_t item = CreateItemForAgent(agent, info);        // 0x1414B1610
if (item) {
    AddCtxInit(ctx, &reason);                            // 0x141B61BF0 (no destructor needed)
    if (AddItem(inv, item, ctx)) {                       // 0x140A8A7F0
        auto equip = (*(Equip_t**)inv)[0x58 / 8];        // 0x140AD7E80
        if (!IsEquipped(inv, item)) equip(inv, item, 1); // 0x1428F68F0
    }
}
SetNotificationsEnabled(inv, was);   // clone: keep 0 for good (see 4.4)
```

To find an item the agent already has: `0x1428D5740(inv, &pouch, type)` (returns the item; pouch 9 for
features) — grant only if it returns 0.

### 4.4 Clone vs local player

- **Clone:** call `SetNotificationsEnabled(cloneInv, 0)` once right after the clone exists and never set
  it back. Then nothing done to its inventory (by us or by the game) reaches the shared `L`. Also covers
  the existing `WriteFeatures` path (§8).
- **Local player:** items granted with the flag off are not in the saved inventory, so they vanish on
  reload (good for a server-driven look). Risk: if the flag is back on and the game later
  unequips/moves such an item (player uses the UI), the sync does not find it, logs
  `"Unable to modify equipped item [%s], it was not found in inventory"` and sets bit 2 of the saved
  inventory's object flags (`savedInv+0x32 |= 2`) **[code]**; the effect of that bit is unknown.
  Options: keep the flag off for the whole MP session (nothing the player does to the inventory is
  saved then), or re-equip the save's own items before the game saves. Back up the save.

### 4.5 Writers to hook as a safety net (call the original unless a thread-local guard is set)

`0x141014A10` saved-inventory add, `0x14110F4C0` / `0x14110C710` move, `0x14110C5D0` remove,
`0x141148EB0` saved equipped flag, `0x1410CDF20` / `0x1410CDF00` character-specific equip,
`0x1411449A0` profile category bit — plus the ones in `remote_appearance.md` §13.

### 4.6 Remove an item

`0x140ACE640(inv, item, ctx)` (reason 0x17 ctx as above) — used by `Script:BlueAgentInventoryModifierNode`
(`0x140E8BF90`); it ends in `0x140B96110` and the pouch remove sync (`0x14110C5D0` family) → same gate,
so do it with notifications off **[code for the call; remove sync inferred from the strings]**.

## 5. Patterns (unique in the executable sections of both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| item DB lookup by GUID (jmp thunk; pattern spans thunk + next body) | `0x1423C0630` | `E9 ? ? ? ? CC CC CC CC CC CC CC CC CC CC CC 48 83 EC 08 44 8B 49 50` |
| `AgentAddItemToInventory` Execute (reference) | `0x140E8AAC0` | `48 89 54 24 10 48 89 4C 24 08 57 41 56 48 81 EC` |
| `MakeItemInfo(info, type, int* src)` | `0x1412976E0` | `48 89 11 41 8B 00 89 41 08 33 C0 89` |
| `CreateItemForAgent(agent, info)` | `0x1414B1610` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 44 8B 05 ?` |
| item factory create `(factory, info)` | `0x1412D35D0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B F1 48 8B FA 48 8D 4C` |
| `AddCtxInit(ctx, int* reason)` | `0x141B61BF0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 8B 03 48` |
| ctx base init (called by it) | `0x140C5AE70` | `48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8D 71 08 48 8B F9 48 8D` |
| `AddItem(inv, item, ctx)` | `0x140A8A7F0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F1 49 8B F8 48 8B CA` |
| add finalize (events, profile bit) | `0x140B86120` | `4C 89 44 24 18 55 56 57 41 54 41 56 48 8B EC 48` |
| **`SetNotificationsEnabled(inv, u8)`** | `0x140C06100` | `4C 8D 49 28 88 91 21 02 00 00 4C 8D` |
| `RemoveItem(inv, item, ctx)` | `0x140ACE640` | `48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 40 49 8B F0 48 8B DA 4C 8B C2 48 8B F9 48 8D 54 24 68 E8 ? ? ? ? 4C 8B 43 08 48 8D 54 24 58 45 33 C9 C6 44 24 20 00 48 8B` |
| saved inventory: add (L writer) | `0x141014A10` | `4C 8B DC 45 88 4B 20 53 55 57 41 57` |
| saved inventory: move (L writer) | `0x14110C710` | `4C 8B DC 53 56 57 41 54 48 81 EC 68` |
| saved inventory: move/swap (L writer) | `0x14110F4C0` | `4C 89 4C 24 20 48 89 54 24 10 55 53 56 41 55 41 56 41 57 48` |
| saved inventory: remove (L writer) | `0x14110C5D0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 50 0F B7 42 38` |
| saved item: set equipped (L writer) | `0x141148EB0` | `48 89 5C 24 08 57 48 83 EC 20 48 83 C1 70 48 8B` |
| profile: item category bit (P writer) | `0x1411449A0` | `48 83 EC 28 8B 02 83 F8 03 0F 84 A1` |
| customization config: feature types of a slot `(cfg, list*, int* slot)` | `0x1428E5540` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 49 8B F0 48 8B FA 48 8B E9 ? ? ?` |

Already in `remote_appearance.md` §14: equip `0x140AD7E80`, is-equipped `0x1428F68F0`, find in pouch
`0x1428D5740`, items of a slot `0x1428D9C30`, `MarkDirty`, map find-or-create.
Data: item instance vtable `0x145AE5320`; base pouch vtable `0x14590F7D0` (`+0x20` add `0x140A8A5F0`,
`+0x30` `0x140ACE440`, `+0x38` move `0x140BDDD70`, `+0x40` `0x140C21560`, `+0x48` equip sync `0x140B7BA40`);
node vtable `Script:AgentAddItemToInventory` `0x145AE5348`.

## 6. Q3 — hair, tattoos, features without owning them

No visual-only block exists for them: none of the 9 customization state types carries feature item
types (the client callbacks `0x143797860`, `0x143797610`, `0x1437983F0`, `0x143799CB0`, `0x143797A30`
were read), and the client draws features from the equipped items of the replica's inventory
**[code for the callbacks; drawing path inferred]**. So: **grant the feature item (§4) and equip it**, on
the local player and on every clone. That works for any `kind==11` type of the catalog.

The game's own per-slot list of feature types (what the creator offers) is in the customization config
`cfg = *(R+0x448)`: `0x1428E5540(cfg, &outList, &slot)` (map at `cfg+0x08`, `{int slot; list*}` 0x10-byte
entries, list flag `+0x24`; a second map at `cfg+0x18` is used in game mode 3); `cfg+0x58` maps a head-gear
GUID to its hair replacement (used by `0x143799CB0` for key 1); `cfg+0x68/+0x70` slot list
(`0x141D59D70`) **[code]**. `RandomizeFeature` (`0x141D59D70`) drops `myIsHidden` types and picks only
among items the inventory has.

## 7. Q4 — what the override callback accepts (`0x143799CB0`, client) [code]

For each changed key `k` of `*(S+0x60)` (entry `+0x30/+0x38` GUID):
1. Finds the replica's inventory item(s) in character slot `k` (`0x1428D9D10`) and requires
   `item.type+0x134 == k`. **Nothing worn there → nothing happens.**
2. GUID zero → the worn item's own look is restored.
3. Else `ov = DB lookup(GUID)`; null → skipped. For a normal (non-banshee) worn item it then needs
   **`*(ov+0x238)` (vanity data) non-null**, else skipped; with it, it applies `vanity+0x18`/`+0x28` to the
   worn item (`0x14445B510`) and redraws the slot. Key 1 (head) additionally re-dresses slots `0x12` and
   `0x1B` (hair under helmets, via `cfg+0x58`).
4. Banshee items (`0x14244B560` true and a mount present) use `0x1423B2740(ov, 0/1)` instead.

**No unlock check** on the client: the unlock list `*(S+0xF8)` is only checked by the server request
handler `0x140D0AED0` (which we bypass), which also requires `vanity kind == 4` or `kind == 4`.
So: any **vanity** item type (catalog `vanity=1`) works as an override without ownership; a gear type
without vanity data is ignored. To show an arbitrary *gear* item, grant and equip it (§4) instead.
Whether some gear types also carry vanity data (`myCanBeUsedAsTransmog`, `+0x2F0`) is visible in the dump.

## 8. Risk in the current code

`player_clone.cpp` `WriteFeatures` equips via inventory vfunc `+0x58` on the clone. Equip →
`0x1428AB9C0` → pouch vfunc `+0x48` = `0x140B7BA40` → gate passes (player agent, flag set by the
inventory load) → `0x141148EB0` on the **real** save's saved inventory (equipped flag of the item with the
same instance id). The clone's items are copies with the real player's instance ids, so this most likely
flips the real save's equipped feature **[code for the path; ids being identical inferred]**.
Fix: `SetNotificationsEnabled(cloneInv, 0)` once before any write to the clone (§4.4).

## 9. Risks

1. Assembled gear (`kind` 6/8 with an entry in `R+0x200`) is built from parts the **agent** qualifies
   for (`0x1427F5720`); for an unrelated item the part pick may fail and give a partial item. Prefer
   `kind==1` / vanity / feature types first.
2. Unique items (`myIsUnique`) or a full pouch: `0x1428F54F0` refuses (`AddItem` returns false); the
   created item is then leaked (refcounted, small).
3. Inventory replication of the clone's items to the local client's replica is assumed (the existing
   gear/feature paths rely on it too); if equip messages only reach the owner connection
   (`0x140B8DF50`), clones may not show granted items — test it first.
4. Local player: see §4.4 (flag back on + player-initiated changes).
5. All calls on the server thread only (realm 3, `WorldOwner::Tick` hook); `0x1414B1610`,
   `0x140B86120` select the realm from TLS.

## 10. First in-game test

Back up the save.
1. Dump the catalog (§3) once to a text file; check the count (`D+0x10`), that GUID lookups round-trip,
   and that names look like item names. Note one hair feature (`kind 11`, `eq 0x10`) the player does
   **not** own and one vanity torso item.
2. Clone only: `SetNotificationsEnabled(cloneInv, 0)`, grant + equip the unowned hair (§4.3). Expect the
   clone's hair to change, the local player's not.
3. Clone only: override its torso key with the vanity item's GUID (remote_appearance §12). Expect the
   torso to change.
4. Quit without saving, reload: the local player's look and inventory must be unchanged.
Then the same grant on the local player (flag off during the call), and check that the item is gone
after a reload.
