# HUD popups a server must be able to hide (issue #2) — static analysis

Build **6afc9cd7** (`_external/re/new/afop_dump.exe`, image base `0x140000000`). Every address is
for that build unless marked *old* (69bc83b2, the Ghidra project; in `0x1439…`–`0x1444…`
old = new + 0x20, around `0x1406…`/`0x1431…` old = new − 0x20). Nothing here has been run in game.
Tags: **[code]** read in the disassembly/decompiler, **[inferred]** deduced, to check live.

With `Hud.setVisible(false)` (UI stack `HideHUD`, `world_control.md` §1c) and the pieces
`Tutorials`/`NearbyDiscoveries`/`QuestTracker` off, three of the four remaining popups are not HUD
pieces at all: they are entries of the game's **client notification system** ("Blue
Notification"), which the UI graphs read through the `Notification:*` nodes. One manager holds
them, every popup comes from a typed constructor, and **each notification type has a data flag
`myIsEnabled` that the game checks before queuing**. The fourth (weapon/ammo widget) is UI-graph
data whose switch could not be named statically (§4).

Summary of the switches:

| Popup | What it is | Cleanest switch |
|---|---|---|
| "Nouvelle recette apprise" | Event notification 14 `RecipeUnlocked` | `myIsEnabled` of Event 14 = 0 (§1.4), or hook the poster `0x143D09B30` |
| item pickup ("Ceinturon de …") | Log notification 4 `ItemReceived` | ours: grant with a reason the client does not announce (§2.2); all: `myIsEnabled` of Log 4 = 0, or hook `ShouldNotifyItem` `0x14445D500` |
| "Points de compétences obtenus" | Event notification 37 `SkillPointIncrease` | `myIsEnabled` of Event 37 = 0, or the currency's `myShowNotification` (§2.3) |
| weapon/ammo widget (bottom right) | UI-graph widget, not a notification | a `Gfx_MovablePieceID` piece whose name is data: dump the 68 names live (§4) |

---

## 1. The notification system

### 1.1 Manager [code]

- `CW = GetClientWorld()` **`0x1435A4B10`** (`*(*(*(0x149ADB058)+0x128)+0x28)`, `world.md`);
  0 before the world exists.
- **`mgr = *(CW + 0x5F8)`**, 0xD0 bytes, built in the client world init (`0x1438AB55F`, ctor
  **`0x143999790`**). Getter `0x1438E6F60` (`mov rax,[rcx+0x5F8]; ret`, folded copy `0x1438E6F70`).
  Every `Notification:*` node Execute and every post function goes through it.
- Buckets `b`: 0 = Event, 1 = Critical, 2 = Log (enum "Event, Critical, Log",
  `Blue Notification Bucket Type`).

| Off | Meaning |
|---|---|
| `+b*0x28 + 0x00/0x08` | handle array / count (handle `+0x08` refcount, `+0x28` the notification) |
| `+b*0x28 + 0x10/0x18` | second handle array / count (pending vs displayed **[inferred]**) |
| **`+0x78 + b*0x10` / `+0x80 + b*0x10`** | **per-type settings pointer array / count** (sized 0x35 Event, 0x4B Critical, Log in the ctor) |
| `+0xA8` | `myServerData` array |
| `+0xB8` | ref-counted helper (vt `0x14628BE58`) |
| `+0xC0` | data subscription to **`myNotificationSettings`** (`0x142CC88F0(obj, "myNotificationSettings", cb)`) |
| `+0xC8` | u8 = launch option **`suppressquestnotifications`** (`0x1431A1F90(*(0x1499E3588), …)`; use not traced) |

- Settings load (callback `0x143B0C270` → `0x1518B2BC0`, decompiled *old* `0x143B0C290`): parses
  the sections `myEvents` → `+0x78`, `myCriticals` → `+0x88`, `myLogs` → `+0x98`,
  `myServerData` → `+0xA8`. Per entry the type is resolved by enum name, a settings object made by
  `0x143A1A890(&type)` (default 0x20 B, vt `0x146278260`; larger classes for some types), then
  filled from the data; types without a data entry get a default object.
- **Settings object** (base serializer `0x143B788E0`, `0x143B793C0`) [code]:

| Off | Field |
|---|---|
| `+0x08` | f32 `myDisplayDelay` |
| `+0x0C` | f32 `myDisplayDuration` |
| **`+0x10`** | **u8 `myIsEnabled`** |
| `+0x14` | enum `myShortcutType` |
| `+0x18` | u32 `myPriority` (≤ 0x100) |

- `Mgr::ApplySettings(mgr, n)` **`0x143B7D4A0`** (`4C 8B CA 8B 52 30 48 03`):
  `if (n->type < count[b] && n->type) n->vfunc[1](n, settings[b][n->type])` → `n+0x28`.
- **`Mgr::Add(mgr, Handle* out, Notification* n)` `0x1439E6970`**: 5-byte `jmp` into VMProtect
  (`0x151AA9BA0`); takes ownership of `n`, returns a ref-counted handle (released with
  `0x1432611B0`).

### 1.2 Notification object [code]

Base vtable `0x146278218`; Log notifications derive from `0x146278CE8`.

| Off | Meaning |
|---|---|
| `+0x00` | vtable (`[0]` dtor(flag), `[1]` SetSettings, `[4]` CanMerge, `[5]` Merge) |
| `+0x18/+0x20` | source GUID, copied from an inventory context when `ctx+0x58 == 2` (Quest) |
| `+0x28` | settings of the type (ApplySettings) |
| `+0x30` | u32 bucket |
| `+0x34` | u32 type (enum of the bucket, §5) |
| `+0x3C/+0x40` | f32 = -1 |
| `+0x4C` | u8 merge with a queued notification of the same type |
| `+0x50…` | payload |

### 1.3 Post template (every popup) [code]

Each post function (≈50, e.g. `0x1443828B0`, decompiled *old* `0x1443828D0`):

```c
mgr = *(GetClientWorld() + 0x5F8);                 // returns NULL if no client world
n   = new (alloc(size)) Derived(args);               // sets bucket/type
ApplySettings(mgr, n);                               // inlined in a few posters
if (!n->settings || !n->settings->myIsEnabled || n->type == 0) { n->vfunc[0](n, 1); return NULL; }
if (n->merge && a queued one of the same type accepts it) { queued->Merge(n); delete n; return NULL; }
Add(mgr, &h, n); release(h); return n;
```

The game itself uses the `type == 0` exit: the Discovery ctor `0x143994210` sets `type = 0` when
the piece `Map` is disabled. Callers of the posters ignore or NULL-check the result.

### 1.4 Switches, from cleanest

1. **Data flag, no hook**: `settings = (*(void***)(mgr + 0x78 + b*0x10))[type]`;
   `*(u8*)(settings + 0x10) = 0` disables the type, write the saved value back to restore. Every
   poster checks it, inlined or not. Client main thread; `mgr` is per client world and the arrays
   are filled when `myNotificationSettings` loads: apply once `mgr` and `settings` are non-null,
   re-apply when `CW+0x5F8` changes (new world) **[inferred: lifetime]**.
2. **Hook `ApplySettings` `0x143B7D4A0`**: when `(n+0x30, n+0x34)` is filtered, return without
   calling the original: `n+0x28` stays 0 (the ctors zero it) and the poster deletes `n`. Leaves the
   data untouched and can filter on the payload, but misses posters that inline ApplySettings (the
   three issue-#2 posters call it).
3. Per-popup poster hooks (§2): return NULL without calling the original.

Never filter inside `Add` (ownership and the poster's returned pointer).

---

## 2. The popups of issue #2

### 2.1 "Nouvelle recette apprise" — Event 14 `RecipeUnlocked` [code]

- Ctor `0x1439A4CD0` (0x70 B, vt `0x1462785A8`, `+0x68` recipe, …).
- **Poster `0x143D09B30(Recipe** recipe, ctx)`** (`40 53 57 48 83 EC 38 48 8B DA 48 8B F9 E8`).
- Only caller: `0x143E79FA0(clientPlayer, list)`, which, for each 0x78-byte entry of a recipes
  message, resolves the recipe (`0x1428E2680`), records it (`0x14287EE90`) and posts the popup when
  the entry's reason (`entry+0x70`, inventory reason enum §5.4) is **2 Quest, 3 Vendor,
  0x17 Script, 0x33 Debug, 0x34 Reward or 0x40 ForceEquip**. Its caller is the client message
  handler `0x1435BF390` (then `0x143E78150`).
- So recipes learned with reason `0x17` (what our look code uses for items, §2.2) are announced;
  whether our grants are what unlocks them is **[inferred]**.

### 2.2 Item pickup — Log 4 `ItemReceived` (5 = `ItemRemoved`) [code]

- Ctor `0x143993F80` (jmp → `0x15157F7B0`, 0x70 B, vt `0x146278D48`): bucket 2,
  `type = 4 + (removed != 0)`, `+0x60` item ref, source GUID from `ctx` when reason == 2.
- **Poster `0x1443828B0(item+0x10, int* removed, ctx)`**.
- Callers: the client inventory's notifying overrides (inventory vtable `0x146512518`):
  - `+0x88` **AddItem** `0x144460F50`: `AddItem(inv, item, ctx)` (`0x142963CD0`), then
    `if (ShouldNotifyItem(inv, ctx)) Post(item+0x10, &0, ctx)`;
  - `+0x50` **ReplaceItem** `0x144453830` (same gate);
  - a third, relocated caller `0x152852A00`.
  These run when the server's replicated "item added" (`0x1499A2018`, `remote_gear.md` §1)
  reaches the owning client.
- **`ShouldNotifyItem(inv, ctx)` `0x14445D500`** (5-byte jmp → `0x152A54B60`, a leaf switch on
  `ctx+0x58`) returns true for the reasons **2, 3, 5, 0xF, 0x10, 0x11, 0x17, 0x18, 0x19, 0x1B,
  0x1D–0x26, 0x28–0x2C, 0x2E, 0x33, 0x34, 0x35, 0x38, 0x3B, 0x3C, 0x40** (names §5.4).
- **Our own grants**: `appearance.cpp` `Wear()` adds with `kReasonScript = 0x17` for the local
  player, which is on that list → the popup. A reason that is replicated (not in
  `0x00, 0x08, 0x0B, 0x0D, 0x0E, 0x30, 0x36, 0x37, 0x3A, 0x3D, 0x46`, `remote_gear.md`) **and**
  not on the list keeps the item reaching the client without the popup: **`0x45 Outfit`** or
  **`0x32 HiddenReward`** (the game's own silent pending-reward reason, `item_catalog.md` §2.3).
  It also takes the item out of the recipe-popup reasons (§2.1). Other effects of the reason on
  the server (quests, codex, "AcquiredFirstTime") are **[inferred: none for these]**, check live.
- **All pickups on server request**: `myIsEnabled` of Log 4 (and 5) = 0, or MinHook
  `ShouldNotifyItem` (its first instruction is a `jmp rel32`, which MinHook relocates) to return
  false while the flag is set.

### 2.3 "Points de compétences obtenus" — Event 37 `SkillPointIncrease` [code]

- Posted by the client wallet change handler **`Wallet::OnChange(wallet, op, u32* reason, info,
  bool silent)` `0x1438F20D0`**: after applying the change, if `!silent`, the currency definition's
  **`+0xB4 myShowNotification`** is set and the reason is not `0x16 Offering` / `0x3E Respawn`:
  - currency category `def+0x58 == 3` (ammo): Log 9 `AmmunitionObtained` (`0x14383B0C0`);
  - **category 7** (skill points): **poster `0x14383BE40(&type = 0x25, &old, &new, ctx)`** → ctor
    `0x1439A5050` (vt `0x146278880`, `+0x50` old, `+0x54` new);
  - otherwise op 1/4: `0x14383B4E0` (currency popup, Log `CurrencyObtained` **[inferred]**).
  (`def+0xB5` = `myShowReachedCapNotification`, serializer `0x141DB22A0`.)
- Switches: `myIsEnabled` of Event 37 = 0; or the skill-point currency's `myShowNotification`
  (`def+0xB4`) = 0 (also hides nothing else); or hook the poster `0x14383BE40`.
- `HealthIncrease` (Event 36, ctor `0x1439923B0`, posters `0x14383AE90`, `0x1438EF0D0`) is the
  sibling "value increase" popup.

---

## 3. Other posters (for a complete `Notifications` API) [code]

Event (bucket 0):

| Type | Ctor / poster | Vtable |
|---|---|---|
| 1 SimpleMessage | poster `0x14396ED80` (inline) | `0x146278FA0` |
| 2/12/13/46 Discovery/LandmarkReward/LandmarkEntered/FieldLabActivated (by kind) | ctor `0x143994210` (`Map` piece check) | `0x146278278` |
| 14 RecipeUnlocked | `0x1439A4CD0` / `0x143D09B30` | `0x1462785A8` |
| 18 CollectibleCollected | poster `0x14396D5C0` (inline, inlines ApplySettings) | `0x1462783F0` |
| 21 BiomeDiscovered | `0x1439928F0` | `0x1462784F8` |
| 27 Focus | poster `0x14396E5C0` | `0x1462786B0` |
| 28 SongcordBeadUnlocked | `0x1439A4EB0` | `0x146278708` |
| 29/30 FestivalStarted/Ended | `0x143993050` | `0x146278778` |
| 31 FestivalChallengeExpired | poster `0x143D09910` (generic) | `0x1462782D0` |
| 32/33 OpenWorldActivityDiscovered/Completed | `0x14399A160` | `0x1462787D0` |
| 34 RegionDiscovered | `0x1439A4D90` | `0x146278550` |
| 35 ClanJoinedResistance | `0x143992B30` | `0x146278828` |
| 36 HealthIncrease | `0x1439923B0` | `0x146278FF8` |
| 37 SkillPointIncrease | `0x1439A5050` / `0x14383BE40` | `0x146278880` |
| 38 MapReferenceReward | `0x1439958C0` | `0x1462788D8` |
| 39 ItemSlotUnlocked | `0x1439A4E10` (→ `0x1515BC2C0`) | `0x146278930` |
| 44 FlyZoneUnlocked | `0x143993240` | `0x1462789F8` |
| 45 ApexSkillUnlocked | `0x143992630` | `0x146278A50` |
| 47/48 DirehorseRaceStarted/TimeAdded | poster `0x14396DDB0` | `0x146278AA8` |
| 49 DirehorseRaceCompleted | poster `0x14396DB10` | `0x146278B00` |
| 50 ConvoyCompleted | poster `0x14396D870` | `0x146278B58` |
| any (type argument) | `0x1439A4BC0` (→ `0x1515BB520`), `0x1439940D0`, `0x143994150`, `0x14396E060`, `0x14396E310` | `0x1462782D0`, `0x146278448`, `0x1462789A0`, `0x1462784A0`, `0x146278658` |

Quest objective/mission popups come from the big quest handler `0x143C8FAF0` (types computed).
Critical (bucket 1): `0x143992E50` (type argument, vt `0x146278BB0`), group messages
`0x143993DD0` (vt `0x146278BF8`), 2 TrialTimer `0x1439A4F30`.
Log (bucket 2): 1 SimpleMessage poster `0x14396F100`; 4/5 Item `0x143993F80`; 7 EnteredSafeZone
`0x1439A5370`; 9 AmmunitionObtained `0x143992430` / `0x14383B0C0`; 11 FestivalWeeklyRewardReady
`0x143993150`; 12 VanityItemGranted `0x1439A5130` / `0x143688570`; 13 PouchFull poster
`0x14396E870`; currency `0x14383B4E0` (ctor virtualized).

---

## 4. HUD pieces (`Gfx_MovablePieceID`) and the weapon widget

### 4.1 What the enum is [code]

- Enum definition `0x1496F8A60` (getter `0x140646CE0`, value vtable `0x14582CD20`, data name
  `UI:MovablePiece`, settings field `myMoveableUIPieceList`). It is a **dynamic enum**: the names
  and indices come from data, not from the exe. Layout: `+0x08` first node of a name tree
  (node: `+0x00` left, `+0x08` parent, `+0x10` right, `+0x1C` u32 index, `+0x20` inline name),
  `+0x18` node count = **0x44 (68 pieces)** in the dump **[count: inferred]**, `+0x70/+0x78` and
  `+0x80/+0x88` parent/child enums, `+0x90` u8 finalized (1 in the dump), `+0x98` name.
- `EnumValue::SetByName` `0x1431C52A0`: if the enum is **not** finalized it *registers* an unknown
  name as a new value (`0x1431B9200`); once finalized it only looks up (`FindIndex(def, name, 1, 0)`
  `0x1431944D0`, 0x7FFFFFFF if unknown). `SetHudPiece` should use `FindIndex` (or check `+0x90`)
  so a typo before the data load cannot create a piece **[code: SetByName; timing inferred]**.

### 4.2 Names the code itself uses [code]

| Name | Index (live trace) | Where |
|---|---|---|
| `Compass`, `Enemies`, `IncomingDamage`, `Healthbar`, `Energy`, `Stamina`, `Max_Healthbar`, `StatusEffects`, `IkranIndicator` | ? | HUD options handler `0x1439ECD50` |
| `NearbyDiscoveries` | 25 | same |
| `Tutorials` | 48 | same, and `0x143675E30` |
| `QuestTracker` | 35 | `0x1439ECFC0` |
| `PhotoMode` | ? | `0x143549D80` (photo mode availability) |
| `Map` | ? | `0x140012FD0`, `0x140BA15F0`, Discovery ctor `0x143994210` |
| `WeaponWheel`, `FoodWheel` | ? | `0x143A440D0` (wheel opening checks both pieces) |

The other ~52 names exist only in data. `LookAround`, `Weapons`, `InteractAlternative`,
`Dismount`, `Action` are **not** pieces: the options handlers `0x1439ECAF0`/`0x1439ECA00` set
them by name in another named-value map (`0x142DFC730`, values 2/3/5; button prompts
**[inferred]**).

### 4.3 The weapon/ammo widget

No code path names it; it is not a notification (no weapon type among the notification
classes) and ignores the stack `HideHUD` flag. It is most likely one of the data-only pieces
**[inferred]**. Leads if the piece dump does not show it: the `Weapons` prompt mode above, and the
game setting key `HUDMode` (static `EnumValue` at `0x140038AC0`, `HUDConfigs` next to it).

---

## 5. Enums

### 5.1 Event types (bucket 0), string `0x145D68290`

0 Default, 1 SimpleMessage, 2 Discovery, 3 MissionNoteFound, 4 MissionStarted, 5 MissionCompleted,
6 RepeatableMissionFailed, 7 QuestRestarted, 8 MissionNextToSelect, 9 MissionObjectiveStarted,
10 MissionObjectiveCompleted, 11 MissionObjectiveFailed, 12 LandmarkReward, 13 LandmarkEntered,
**14 RecipeUnlocked**, 15 CodexEntryUnlocked, 16 CodexEntryUpdated, 17 CodexEntryCompleted,
18 CollectibleCollected, 19 MissionGaugeStarted, 20 MissionGaugeCompleted, 21 BiomeDiscovered,
22 TradeRequestPending, 23 TradeRequestDeclined, 24 ScanCompleted, 25 QuestTracked,
26 DisharmonyWarning, 27 Focus, 28 SongcordBeadUnlocked, 29 FestivalStarted, 30 FestivalEnded,
31 FestivalChallengeExpired, 32 OpenWorldActivityDiscovered, 33 OpenWorldActivityCompleted,
34 RegionDiscovered, 35 ClanJoinedResistance, 36 HealthIncrease, **37 SkillPointIncrease**,
38 MapReferenceReward, 39 ItemSlotUnlocked, 40 JournalEntryCharacterUnlocked,
41 JournalEntryCharacterUpdated, 42 JournalEntryWorldKnowledgeUnlocked,
43 JournalEntryWorldKnowledgeUpdated, 44 FlyZoneUnlocked, 45 ApexSkillUnlocked,
46 FieldLabActivated, 47 DirehorseRaceStarted, 48 DirehorseRaceTimeAdded,
49 DirehorseRaceCompleted, 50 ConvoyCompleted, 51 JournalCompletionReward, 52 MuralDiscovered.

### 5.2 Critical types (bucket 1), string `0x145D686D0`

0 Default, 1 GroupInvite, 2 TrialTimer, 3 UplayReward, 4 Achievement, 5–45 group/session messages
(GroupMemberRevived … UbisoftConcurrentSessionDetected), 46–65 clan messages, 66 GroupVoteKick,
67–72 Remnants, 73 TradeNoPlaceForNewLootPile, 74 TradeSpecifiedLootPileNotFound.

### 5.3 Log types (bucket 2) = `BShared_ServerNotificationType`, string `0x145D68E50`

0 Default, 1 SimpleMessage, 2 ServerPoorConnection, 3 ServerShutdown, **4 ItemReceived**,
5 ItemRemoved, 6 GroupLeaderChanged, 7 EnteredSafeZone, 8 CurrencyObtained, 9 AmmunitionObtained,
10 CurrencyMax, 11 FestivalWeeklyRewardReady, 12 VanityItemGranted, 13 PouchFull.

### 5.4 Inventory reason (`ctx+0x58`), string `0x145C42830`

0 Undefined, 1 Invalid, 2 Quest, 3 Vendor, 4 CurrencyConversion, 5 PlayerTrade, 6 ConsoleCommand,
7 Ammo, 8 LoadFromPersistence, 9 NPCKill, 0xA Consume, 0xB LoadDefault, 0xC Mailbox,
0xD/0xE RequestStashTransferTo/From, 0xF/0x10 ClanStashTransferTo/From, 0x11 ImproveTalent,
0x12 CurrencyCapChanged, 0x13–0x15 HardCurrency*, 0x16 Offering, 0x17 Script, 0x18 HarvestWorld,
0x19 HarvestAgent, 0x1A FieldCrafting, 0x1B AssemblyCrafting, 0x1C UpgradeCrafting,
0x1D AssemblyCraftingFirstTime, 0x1E LandmarkDiscovered, 0x1F LandmarkDefeated,
0x20 InteractionPoint, 0x21 MountPetting, 0x22 GameplayEffect, 0x23 LootPile,
0x24 AcquiredFirstTime, 0x25 Collectable, 0x26 Remnant, 0x27 AchievementReward, 0x28 Soothing,
0x29 GameplayStatistic, 0x2A ClanChallengesChest, 0x2B Festivals, 0x2C DynamicCampaign,
0x2D TalentBranchUnlock, 0x2E AirQualityThreshold, 0x2F UpgradeItem, 0x30 RequestDestroy,
0x31 Checkpoint, 0x32 HiddenReward, 0x33 Debug, 0x34 Reward, 0x35 Overflow,
0x36 CraftingModifyOverflow, 0x37 OverflowTransfer, 0x38 TemporaryGear, 0x39 Monetization,
0x3A RequestConsume, 0x3B GenerateAssembledItem, 0x3C DefaultAmmo, 0x3D CraftingModify,
0x3E Respawn, 0x3F WalletDependency, 0x40 ForceEquip, 0x41 Revocation, 0x42 ImproveHomeUpgrade,
0x43 WeaponInteractionPoint, 0x44 JournalCompletion, 0x45 Outfit.

---

## 6. Addresses (6afc9cd7) for `sdk/addresses.inl`

| Name | RVA | First bytes | Note |
|---|---|---|---|
| `GetClientWorld` | `0x35A4B10` | `48 8B 05 ? ? ? ? 48` | |
| `NotificationMgr_Ctor` | `0x3999790` | | offset `CW+0x5F8` from `0x1438AB56E` |
| `Notification_ApplySettings` | `0x3B7D4A0` | `4C 8B CA 8B 52 30 48 03` | unique |
| `Notification_Add` | `0x39E6970` | `E9` | VMProtect thunk; resolve from the `call` at `0x14396D791` |
| `Notification_PostRecipe` | `0x3D09B30` | `40 53 57 48 83 EC 38 48 8B DA 48 8B F9` | |
| `Notification_PostItem` | `0x43828B0` | `40 53 56 57 48 83 EC 30 49 8B D8 48 8B FA 48 8B F1` | |
| `Notification_PostEventValues` (skill points) | `0x383BE40` | `40 53 56 57 41 56 48 83 EC 48 49 8B D9 49 8B F8 48 8B F2 4C 8B F1` | |
| `Wallet_OnChange` | `0x38F20D0` | `48 89 5C 24 08 4C 89 44 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C` | |
| `Inventory_ShouldNotifyItem` | `0x445D500` | `E9` | thunk; resolve from the `call` at `0x144460F87` |
| `ClientInventory_AddItemNotify` | `0x4460F50` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B D8 48 8B FA 48 8B F1 E8` | vtable `0x146512518` `+0x88` |
| `Recipes_OnLearned` | `0x3E79FA0` | `40 53 41 54 41 55 41 56 41 57 48 83 EC 30 4C 8B F2` | |
| `PieceEnum_FindIndex` | `0x31944D0` | `48 89 6C 24 18 48 89 74 24 20 41 56 48 83 EC 20` | |
| `PieceEnum_Def` | data `0x96F8A60` | | |

---

## 7. Implementation plan

1. **SDK**: add the entries of §6; typed classes `C_NotificationManager` (`+0x78` settings
   arrays, `static_assert` size 0xD0), `C_Notification` (`+0x30` bucket, `+0x34` type),
   `C_NotificationSettings` (`+0x10 myIsEnabled`); `C_ClientWorld::GetNotificationManager()` for
   `+0x5F8`.
2. **Game module** (`game/notifications.cpp`): `SetNotificationEnabled(bucket, type, bool)` keeps
   a wanted-state table, saves the data value the first time, and writes `myIsEnabled` from the
   client main-thread update whenever `CW+0x5F8` or the settings pointer changes (new world,
   settings reload). Restore on unload and on hot reload.
3. **Script API** (client natives, beside `Hud`): `Notifications.setEnabled(bucket, type,
   enabled)` with names (`"Event.RecipeUnlocked"`, `"Log.ItemReceived"`,
   `"Event.SkillPointIncrease"`) taken from §5; server-driven through the existing resource
   events. Roleplay resource: disable Event 14, Event 37, Log 4/5 (and keep Log 13 PouchFull
   maybe).
4. **Our grants**: in `appearance.cpp`, switch the local `Wear()` reason from `0x17` to `0x45`
   (or `0x32`) once §8 step 3 confirms the item still reaches the client and is worn; this removes
   the pickup and recipe popups at the source without hiding real pickups.
5. **Pieces**: `Hud.setPiece` via `FindIndex` (no registration); add `Hud.pieces()` that walks
   the enum tree (§4.1) and returns `[{name, index}]`; document the list in the API once dumped.
6. **Checks**: a `hud.notifications` check (the flags read back as written after a world load) and
   a test-session phase: grant an item with the new reason and assert no `Log 4` entry in
   `mgr+0x50` (bucket 2 lists) within 2 s.

## 8. Live checks (exact experiments, main session)

1. **Settings flags**: on the running game, read `mgr = *(CW+0x5F8)`, then for b = 0..2 the
   arrays `*(mgr+0x78+b*0x10)` / counts `*(u32*)(mgr+0x80+b*0x10)`; print `type, +0x08, +0x0C,
   +0x10, +0x18` of each non-null settings. Expect counts 53/75/14 and `+0x10` = 1 for the
   popups seen in game. (`r`/`rq` console reads only.)
2. **Disable one type**: write `0` to `settings[0][14]+0x10`, trigger a recipe unlock (or a
   `Wear()` of an item that brings one); expect no popup and `0x143D09B30` returning 0 (trace
   probe). Same with `settings[2][4]` and a `Wear()` of an unowned item ("Ceinturon…" case);
   with `settings[0][37]` and a skill-point gain.
3. **Silent reason**: `Wear()` an unowned item with reason `0x45`, then `0x32`; check on the
   owner that the item exists in the client inventory and is worn, that no pickup popup shows,
   that `ShouldNotifyItem` was called with that reason (probe) and returned 0, and that an
   observer still sees the equip. Compare with `0x17`.
4. **Piece dump**: walk `*(0x1496F8A60+0x08)` in order (successor as in `0x1431944D0`) and log
   `index name` for every node; confirm 68 entries and the indices 25/35/48. Then hide each
   candidate whose name mentions weapon/ammo/equip/bow/arrow and screenshot the bottom-right
   widget; record which one hides it.
5. **`suppressquestnotifications`**: read `*(u8*)(mgr+0xC8)`; if a launch option exists, note what
   it hides (quest popups) for servers that want it.
