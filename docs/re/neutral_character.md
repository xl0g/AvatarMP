# A neutral character for every clone (static analysis)

Same build and conventions as `clone_character.md` (`afop_dump.exe`, image base `0x140000000`).
**[code]** = read in decompiled or disassembled code, **[inferred]** = deduced. Nothing was run in game.
Names: `L` login/account data, `C = *(L+0x3E0)` current character, `P = Field(C+0x430)` profile,
`Field(h)` = `0x141075CC0(h - *(u16*)h, *(u16*)(h+2))`, `A` server agent, `inv = *(A+0x210)`,
`S = *(A+0x1F8)`, `U = *(S+0xF8)`.

## 0. Summary

- **Today every clone is a copy of the observer's own character** (`CopyCharacter` in
  `player_clone.cpp`: `AddCharacterCopy(L', realC)` + account copy `0x1410CD370` from the real `L`,
  inventory emptied). Everything in `C` other than the inventory (profile with known overrides and
  stat boosts, talents, quest progression, worlds, codex, customization block, resource levels) and
  the whole account block `L+0x3D0` (outfit/vanity unlocks → `U`) are the observer's.
- **The game's fresh-character path is `AddNewCharacter(L)` `0x14103B4A0`** (default `C` from the
  `C` ctor chain, `myIsNewCharacter = 1`) followed by the profile writes of `0x1453E2AA0`. It
  builds nothing from config beyond the ctor defaults: gear, features, stats and resources come later
  from the agent (§1) **[code]**. It can be called on our own private `L'` with no persistence and no
  store: everything it touches is that `L'` **[code]**.
- **Where the limits come from (§2):**
  - Gear pouch **per character slot** limit (`0x14244C4C0`): a **static game-data table**
    (`myInventorySettings`, field near the name `myNumberOfItems`), shared by every player of the
    realm, not a save field and not progression **[code for the source, field name inferred]**. The
    "one piece per slot" refusal is the game's model (one assembled item per slot), not the prologue.
  - **General pouch capacity** (`pouch+0x40`) = an **agent stat** (one stat id per pouch), i.e. from
    the stat system the talents/skills feed **[code for the stat read; talent link inferred]**.
  - Per-slot "unlocked" = a formula from the same table, used by UI/notifications only (not by the
    add check) **[code]**.
  - Health and other resources = stat max × the save's resource fractions `C+0x3B0` **[code]**.
  - Two per-object override flags exist: gear pouch `+0x48` ("no slot limit": skips the per-slot
    check, capacity ×10) and inventory `+0x1B0` (skips every add check) **[code]**.
- **Recommendation (§4):** **R1** fresh default character in the clone's own `L'`
  (`AddNewCharacter`, profile as the game writes it, `myIsNewCharacter = 0`, resources forced to
  full, **no account copy**), then the existing-character agent branch as today, the look from the
  network (ApplyLook before AddToWorld) and per-clone `+0x48` on the gear pouch. Identical on every
  client of the same build, independent of the local save. **R2** shipped template blob
  (deserialize + the same copy path). **R3** copy + sanitize (fallback recipe §3).

## 1. How the game makes a brand-new character

### 1.1 Data [code]

`0x1453E2AA0(req, holder, cloudSynced)` (frontend, new profile):

```
idx = AddNewCharacter(L)        // 0x14103B4A0: append zeroed C (ctor 0x140FB9D40 chain), P+0x54 myIsNewCharacter = 1,
                                //   P+0x50 = now, myCreatedChangelist, SelectCurrent(L)
P+0x38 gpid  = req+0x5C         P+0x5C myIsMale = req+0x49      P+0x3C = 1, P+0x40 = 0
P+0x58 myIsCustomized = req+0x48 myIsCloudSynced, P+0xE0 = req+0x4A (DLC3 prologue), myLastUsed = now
C+0x328 → +0x3C/+0x38 start zone / instance strings; C+0x428 → +0x48 → +0x38 = req+0x4C
→ serialize 0x14114BF50 + store                                          (we never do this part)
```

Nothing else: inventory, customization (`C+0x378`), talents, quests, unlock lists, pouch capacities
and stats are **not** built here. The `C` ctor is a chain of one ctor per reflected field (top
`0x140FB9D40` registers `myProfile` at `+0x430`, its base `0x140FB9C70` the previous field, …); every
field starts empty/default. Reflected field names of `C` (string block `0x145A7BAD0`..):
`myProfile, myAchievements, myLocation, myMounts, myQuickSelectionWheel, myCurrencyList, myTalents,
myInventory, myToolsAmmo, myToolsData, myQuestProgression, myEmotes, myTrackedItems, myRewardData,
myDNATrackingData, myWorlds, myProgression, myCicero, myHarvest, myResource, myCodex, myCollectibles,
mySongcord, myDisharmony, myFestival, myJournal, myFlightNotifications, myCharacterCustomization,
myCompanion, myHomeUpgrades`. Known offsets: `+0x2A8` loadout table, `+0x328` location, `+0x378`
customization, `+0x3B0` resources (fractions, §2.4), `+0x3D8` inventory, `+0x430` profile.
Profile progression fields (names, `0x145A866B0`..): `myKnownOverrides`, `myKnownDecalDatas`,
`myCurrentOverrides/TransmogData/Outfit`, `myHealthStatBoosts`, `myPostLaunchHealthStatBoosts`,
`myDirehorseSpeedStatBoosts`, `myBansheeStaminaStatBoosts`, `myPowerRank`, `myXPAmount`,
`myHasUnlockedRage`, `myNewGamePlusCount`, `myIsExpansionCharacter`, … — all default in a new `C`.

### 1.2 What the agent then builds (CreatePlayerAgent `0x140CB70D0`, clone_character.md §3) [code]

- `myIsNewCharacter == 1`: clears it, loadout `0x140B70050(inv)` (template items reason 0x0B,
  notifications **on**), subsystem inits (`0x140C13F70`, `0x140B703E0`, `0x14114A4D0`, `0x140B6FE30`),
  **resources from config** `0x1409830E0` (list at `*(agent+0x1A8)->vt+0x60` `+0x388`: `{id, fraction}`),
  `P+0xE0` → DLC3 prologue `0x14154E0A0`. This branch is the one the old new-character clone took
  (grey, crashed after a look change, clone_character.md §4).
- `myIsNewCharacter == 0` (the branch every clone takes today): **resources from `C+0x3B0`**
  (`0x1409706F0`), then `InventoryLoad 0x140B72530`: template items, the two `0x140B6FB10` passes
  (default features for empty slots `0x10..0x1F`), `LoadSavedInventory` of `myInventory` (empty in a
  new `C`, emptied in today's copy), `C+0x378` pass (empty), `0x140A8A250` (slot-0x12 fix, writes
  `C+0x378 → +0x48 = 1`, into `C'`), then `0x140D161B0` customization load from `P` and
  `Field(L+0x3D0)` (empty account → empty `U`).

### 1.3 Can it run on our thread without touching the real data? [code]

Yes. `AddNewCharacter(L')` and the field writes act only on `L'`, the holder that the clone's own
persistence component `fpc = *(fc+0x08)` built (`fpc+0x210`). Conditions already met by `MakeAgent`:
persistence parked (`*(int*)fpc = 0xC`, never loads, never stores), `fpc+0x210` never re-pointed to the
real `L`, server thread. `SelectCurrent 0x14108C5A0` stores a wild pointer if the gpid is not in the
list: set the gpid first (§4).

## 2. Where progression-dependent limits come from

### 2.1 Gear pouch per-character-slot limit (`0x14244C4C0`, gear pouch vt+0xB0) [code]

```c
bool SlotHasRoom(pouch, type) {                       // pouch 13, vtable 0x14590F970
  if (pouch+0x30 != type+0x12C && pouch+0x30 != 0xE && !vt+0x70() && !vt+0x88()) return false;
  slot = type+0x134;                                  // character item slot
  if (slot && !*(u8*)(pouch+0x48)) {
    v     = 0x1423BC7B0(*(pouch+0x60) + 8, &slot);    // hash map, 0x58-B entries {u32 key; value…}, returns entry+8
    limit = v ? *(u32*)(v+0x18) : 0;                  // = entry+0x20; no entry → 0 → refused
    held  = count map pouch+0x50 [slot] (0x1423BF210, {u32 key; u32 n})
    return held < limit;
  }
  return true;
}
```

`pouch+0x60` is set in the gear pouch ctor (`0x142030500` → stub `0x14DEC3F40`):
`*(pouch+0x60) = *(G + 0x440)` with `G = *(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8)`; `+0x50/+0x58 = 0`.
`G` is a per-realm game object built in `0x141ABACB0` (stored at `0x141ABCB38/45`); `G+0x440` is a
0x18-B object (vtable `0x145C83B58`) whose loader `0x14245EC60` reads the database entry named
**`myInventorySettings`** (`0x145DAD7A8`) and fills the map **[code]**. Strings next to that name:
`myNumberOfItems`, "Item unlock condition formula", "Loot unlock condition formula" → value layout
`+0x18 u32 myNumberOfItems`, `+0x20` formula string, `+0x30` compiled formula **[inferred names]**.

So the per-slot limit is **static data**, the same for the observer, the remote player and every
clone; it does not depend on the save **[code]**. Together with the game model (one assembled item
per slot, parts in pouch 5, gear_assembly.md) the limit for gear slots is most likely 1
**[inferred; read it in the test, §5]**.

"Slot unlocked" (`0x1424493C0(agent, &slot)`): looks up the same map in `G+0x440`, evaluates the
entry's formula with the agent (`0x141F842B0`), unlocked if > 0. Callers: the
`IsCharacterItemSlotUnlocked` script node (`0x1443F7F30`) and the "newly acquired slot" notifier
`0x141546510`. **Not** called by the add/equip checks **[code for the callers found by xref]**.

### 2.2 General pouch capacity [code]

Pouch base ctor `0x1420305D0(pouch, &pouchId, agent)`: `+0x18` stat id by pouch
(`0→0x20, 1→0x21, 2→0x22, 3→0x23, 4→0x25, 5→obfuscated const, 7→0x2A, 0xC→0x2C, 0xD (gear)→0x28,
0xE→0x29, 0xF→0x2B`, else `0x1D1` = no stat), `+0x20` agent, `+0x30` pouch id, `+0x40` capacity,
`+0x48` u8 flag = 0. Refresh (vt+0x08 `0x1424D1F30`, registered as stat listener by vt+0x10
`0x142209E80`): `cap = (int)Stat(*(agent+0x6C8), &statId)` (`0x141D182D0`); if `+0x48` → `vt+0xB8(pouch,
cap*10)`, else `+0x40 = cap` and notify. GetCapacity = vt+0x60 (`0x1423F35B0`, returns `+0x40`).
Used by the equip-swap check `0x142890BB0` (capacity vs held per pouch → codes 1/2), not by the
gear pouch's add check. The stat values come from the agent's stat system (talents, boosts, gear)
**[inferred: stat ids are per agent, talents/boosts are save fields]**.

### 2.3 Other add gates (chain `0x1428F54F0`, called with `inv`) [code]

- `*(u8*)(inv+0x1B0) != 0` → result 0 (accepted) without any pouch check. Writer not identified
  (140 byte writes to `+0x1B0` in the image; none in the inventory vtable).
- pouch index > 0xF → 1. Then pouch vt+0x58 (`0x142444990` for gear): `0x142422150` → 7 when the
  agent's ownership component `*(agent+0x338)` (`0x1427F5720`) lacks the item or one of its parts
  (skipped for reasons 8 LoadFromPersistence and 0x31) — **machine/entitlement dependent, not save
  dependent; a template cannot change it**; unique-and-owned → 4; slot check §2.1 → 2.
- Gear with a blueprint: `0x14288E4D0` (`agent+0x738`, blueprint learned) → 0/5/6.

### 2.4 Health and other resources [code]

Max values live at `stats + 0x7C + id*0x10`. Existing character: `0x1409706F0` sets current =
max × fraction, fraction = `0x14107AE30(Field(C+0x3B0), &id)`: `X = Field(C+0x3B0)`, floats at
`Field(X+0x50) + {id0:0, 1:4, 3:8, 5:0xC, 2:0x10, 6:0x14, 7:0x18, 9:0x1C, other:0x20}`. If health
(id 0) comes out 0 it takes a special path (`0x141F64270`). A fresh `C` has whatever the field ctor
puts there (not read) → **write 1.0f to the nine floats** for a full, known state.

### 2.5 Unlock lists [code]

`U` (outfits, vanity kinds, transmogs) is loaded by `0x140D161B0` from `Field(L+0x3D0)` `+0xC0 →
+0x58 → +0x60` and from `P` (`+0x88` overrides). Today `0x1410CD370` copies the observer's account
block in, so a clone has the observer's unlocks. Without the account copy, a fresh `L'` has an empty
account block → empty `U`; the native grants (`GrantItemOrUnlock 0x14114DC20`, `GrantOutfit
0x140D08BD0`, `GrantVanity 0x140D08D80`) then put in exactly what the network says
(guest_requests_looks.md §5).

## 3. Fallback: sanitize after copy (when a fresh `C` is rejected)

Keep today's `CopyCharacter` and add, all on the copy only:

| what | how | status |
|---|---|---|
| unlocks / account | **skip** `gAccountCopy(...)` (leave `L'+0x3D0` as the ctor made it) | [code] effect, [inferred] safe |
| inventory | as today (records `I+0x70` and pouch entries `I+0x3C` count = 0) | in production |
| resources | nine floats = 1.0f (§2.4) | [code] |
| gear slot limit | after CreateClientAgent: `*(u8*)(*(inv+0x28+13*8)+0x48) = 1` | [code] |
| profile progression (known overrides, stat boosts, XP, power rank, NG+), talents, quests, worlds, codex | **no safe reset found**: reflected containers need their type's own clear; writing counts to 0 like the inventory is untested for these types. Only a fresh `C` (§4 R1) clears them | — |

Never shared with the real data: the real `L`/`C` pointers (never write `fpc+0x210`, never pass the
real `L` to anything that writes), item instance ids (emptied), the account block (deep copy via
`0x1410CD370`, or none). Shared by design: `L+0x408/+0x410` (process-wide pointers, every `L` holds
the same values, session_isolation.md §5.1).

## 4. Recommended approach

### R1 (recommended): fresh default `C` in the clone's own `L'` — confidence medium

Server thread, `MakeAgent`, after `BuildClient`, before `RegisterConnection` (replaces
`CopyCharacter`; no copy from the observer at all):

```cpp
uintptr_t fpc = *(uintptr_t *)(fc + 0x08), Rpc = *(uintptr_t *)(R + 0x08);
*(int *)fpc = 0xC;                                         // persistence parked (as today)
uintptr_t Lp = *(uintptr_t *)(fpc + 0x210), L = *(uintptr_t *)(Rpc + 0x210);
// Lp+0x408 still 0 here: AddNewCharacter's own SelectCurrent does nothing
int idx = AddNewCharacter(Lp);                             // 0x14103B4A0 → 0
uintptr_t list = Field(Lp + 0x3D8);                        // {C* data; u32 count}
uintptr_t Cn = *(uintptr_t *)list + idx * 0x438, P = Field(Cn + 0x430);
const uint64_t gpid[2] = {kGpidTag, index};               // per clone (own tag), never the local player's
memcpy((void *)Field(P + 0x38), gpid, 16);                 // myGpid
*(uint8_t *)Field(P + 0x5C) = isMale;                      // from the network look
*(uint8_t *)Field(P + 0x58) = 1;                           // myIsCustomized
*(uint8_t *)Field(P + 0x54) = 0;                           // myIsNewCharacter: take the existing branch (today's)
// P+0x3C = 1, P+0x40 = 0 as 0x1453E2AA0; P+0xE0 stays 0 (no DLC3 prologue)
float *res = (float *)Field(Field(Cn + 0x3B0) + 0x50);     // §2.4
for (int i = 0; i < 9; ++i) res[i] = 1.0f;
memcpy((void *)(Lp + 0x3F8), gpid, 16);
*(uint64_t *)(Lp + 0x408) = *(uint64_t *)(L + 0x408);     // process-wide
*(uint64_t *)(Lp + 0x410) = *(uint64_t *)(L + 0x410);
SelectCurrent(Lp);                                         // 0x14108C5A0
if (*(uintptr_t *)(Lp + 0x3E0) != Cn) abort_clone();       // never create the agent on a wild C
// NO account copy. Then RegisterConnection, CreateClientAgent, InitClientAgent, QuietInventory,
// gear pouch flag: *(uint8_t *)(*(uintptr_t *)(inv + 0x28 + 13 * 8) + 0x48) = 1,
// grants for the look's outfits/vanity, ApplyLook (before AddToWorld, as today), AddToWorld.
```

Why: everything in `C'`/`P'`/`L'+0x3D0` is the game's own default, the same bytes on every client of
the same build; nothing is read from the local save; the agent takes the same existing-character
branch as today, with an inventory that is empty just like today's emptied copy **[code for each
step; overall inferred]**. The per-slot limit is not save-dependent anyway (§2.1); `+0x48` makes the
clone accept a second piece per slot.

Risks:
- The old "new character" try (grey, crash after a look change) used `myIsNewCharacter = 1`, shared
  item ids, a running persistence and creation during loading; none of those apply here, but the
  empty `C+0x378` still gives only default features until ApplyLook. ApplyLook runs before
  AddToWorld, so observers should never see the default **[inferred]**.
- Empty `myLocation`, `myWorlds`, loadout tables (`C+0x2A8`, `L+0x3D0 → +0x98`): CreateClientAgent and
  `0x140D15700` read them; the world/phase come from the client (`+0x650`), copied from the real one
  **[inferred harmless]**.
- Stats are the base values (no talents): lower max health/capacity than the observer. Intended:
  identical for every client.
- Entitlement gate (§2.3) still per machine.

### R2: shipped template blob — confidence medium-low

Same as today's copy, but the source is a reference account deserialized into a scratch holder:
`0x140FC8150(&H, 0)`, `0x14105E740(&H, &buf)` (`buf = {u8 *data; u32 size; …}`, as `0x143CBAC10` uses
`p+0x220`; exact struct **[inferred]**), `AddCharacterCopy(Lp, *(H.L+0x3E0))` with `Lp+0x3F8` = the
template's gpid, optional `0x1410CD370(Field(Lp+0x3D0), Field(H.L+0x3D0), 0, 1)` (generous unlocks),
inventory emptied, holder destroyed `0x140FDD250(&H)`. The blob is made once with the game's
serializer `0x14114BF50(&H, &buf)` from a chosen character and shipped with the mod. Identical on every
client; richer than R1 (talents, unlocks). Costs: buffer format, re-making the blob after game updates
(the loader handles old versions, `RServer_SaveGame2.cpp`), and copying a played character back in.

### R3: copy + sanitize — confidence high for what it fixes, low for neutrality

Today's path + §3. Fixes unlocks (no account copy), resources and the slot limit; leaves the
observer's profile, talents and quest data in the clone.

## 5. One in-game test (R1), trace points

1. Creation: `idx`, `Cn`, `*(Lp+0x3E0)`, the real `C` (must differ), `P'` bytes `+0x54/+0x58/+0x5C`,
   the nine resource floats, `*(int*)fpc` (= 0xC), save file mtime before/after the session.
2. After CreateClientAgent: health = `*(*(rc+0x68)+0x30)` > 0, `rc` = the resource component `0x1409706F0` is called with (clone alive), `U` list counts
   (`S+0xF8`, expect 0 before grants), feature items equipped in slots `0x10..0x1F`.
3. Gear pouch `p = *(inv+0x28+13*8)`: `*(u8*)(p+0x48)` before/after our write, `*(u32*)(p+0x40)`,
   and the slot table: `m = *(p+0x60)+8`, `n = *(u32*)(m+8)`, for each 0x58-B entry at `*(u64*)m`: key
   `+0x00`, limit `+0x20` — confirms §2.1 (expected gear slots = 1). Same table read from the local
   player's pouch must give the same values.
4. Look: ApplyLook report, then 60 s near the clone (no grey, no crash), one outfit request, one gear
   swap (second piece of a slot accepted with `+0x48`), one gender change before world entry.
5. Local player unchanged: its `L`, `C` pointers and record count before/after; its look and
   inventory; no new save written.

## 6. Addresses

| what | VA | note |
|---|---|---|
| `AddNewCharacter(L)` | `0x14103B4A0` | pattern in session_isolation.md §8 |
| `SelectCurrent(L)` | `0x14108C5A0` | |
| new-profile writer | `0x1453E2AA0` | reference only (stores) |
| `C` ctor (top of chain) | `0x140FB9D40` | |
| gear pouch slot check | `0x14244C4C0` | vt+0xB0 of `0x14590F970` |
| gear pouch ctor | `0x142030500` → `0x14DEC3F40` | `+0x60 = *(G+0x440)` |
| pouch base ctor | `0x1420305D0` | stat id per pouch |
| capacity refresh | `0x1424D1F30` | vt+0x08 |
| stat value | `0x141D182D0(stats, &id, 0)` | `stats = *(agent+0x6C8)` |
| settings object `G` | `*(0x1498ADBC0)` realm 3 / `*(0x1498ADBB8)` | built `0x141ABACB0` |
| inventory settings loader | `0x14245EC60` | `myInventorySettings` |
| u32-key map lookup | `0x1423BC7B0(map, &key)` | returns entry+8 |
| slot unlocked | `0x1424493C0(agent, &slot)` | formula |
| add check | `0x1428F54F0` | `inv+0x1B0` bypass |
| add-on gate | `0x142422150` | `*(agent+0x338)` |
| resources from save / config | `0x1409706F0` / `0x1409830E0` | `C+0x3B0` fractions |
| resource fraction read | `0x14107AE30` | |
| L deserialize / serialize | `0x14105E740` / `0x14114BF50` | holder ctor `0x140FC8150`, dtor `0x140FDD250` |
