# Remote player appearance (static analysis, partial)

Same build and conventions as `remote_player.md` (`afop.exe`, image base `0x140000000`).
**[code]** = read in decompiled/disassembled code, **[inferred]** = deduced. Nothing here was run in game.

## 0. Summary

- Appearance is **server-authoritative and replicated**: every player agent has a server
  *customization component* `S = *(agent+0x1F8)` (ctor `0x140C55970`, vtable `0x14597B770`) that owns
  ~9 replicated state blocks on the agent's replication component `*(agent+0x7A8)`. The client
  replica has its own customization component at the same offset (`*(replica+0x1F8)`, built by
  `0x1436A56C0`) which subscribes to the same 9 state types. The local client never changes its look
  directly: the customization UI nodes send *request* messages to the server (§3), the server
  handler updates `S`'s state, and the state replicates to every client **[code]**.
- The persistent copy lives in the login/character blob: `L = *(conn+0x210)`, `C = *(L+0x3E0)`
  (character save, a reflected object), profile `P = field(C, *(u16*)(C+0x432))` with `myIsMale`,
  `myFacialCustomizationValues`, `myCurrentOverrides`, `myCurrentTransmogData`, … (§1) **[code]**.
- **Every server request handler also writes the new value back into `P` of the *agent's* client
  (`agent → *(agent+0xB48)+0x38 → +0x08 conn → +0x210 → +0x3E0 → +0x430`)** **[code]**. With the clone
  sharing the real player's `L`, calling those handlers on the clone would change the real save.
  So: write the clone's replicated state **directly** (the same "set value / dirty flag / notify"
  pattern the handlers use), never through the handlers, unless the clone has a private `L`.

## 1. Reflected data objects (login blob, save)

Snowdrop reflected objects: `obj+0x08` = layout (lazily created by `0x14105D250`), `obj+0x10` = data
(inline, or a heap pointer when `obj+0x32 & 1`), `obj+0x30` u16 field count. Each field has a 4-byte
*handle* inside the object: `u16 backOffset` (handle address − object base) and `u16 index`. The field
data pointer is `0x141075CC0(handleAddr − backOffset, index)` (= `data + layout.offsets[index]`)
**[code]**. A shallow `memcpy` of such an object shares its heap data → **never copy them with memcpy**.

### 1.1 Character save object `C = *(L+0x3E0)` (most-derived ctor `0x140FB9D40`, vtable `0x1458E7208`)

Built by a chain of ~110 one-field ctors (`0x140FB88E0 … 0x140FB9D40`). Handles relevant here **[code]**:
`+0x164` myCharacterCustomization, `+0x160` myInventory, `+0x2A8` myAchievements (used by the loadout
code in `CreateClientAgent`), `+0x378` myCharacterCustomization, `+0x3D8` myInventory,
`+0x3E0` myCompanion, `+0x428` myCompanion, `+0x430` **myProfile** (the one `CreatePlayerAgent` reads).

### 1.2 Profile `P` (ctor `0x140FB1370`, vtable `0x145A74B80`) [code]

| handle | field | notes |
|---|---|---|
| (+0x38) | myGpid | profile GUID |
| +0x3C / +0x40 | myIsTrialAccount / myIsBot | |
| +0x54 | myIsNewCharacter | |
| +0x58 | myIsCustomized | `CreatePlayerAgent` **writes 1** here (`0x140CB70D0`) |
| +0x5C | **myIsMale** | read by `CreatePlayerAgent` into the agent create-info |
| +0x6C | **myFacialCustomizationValues** | array {int type, float value} |
| +0x70 | myPronounType | |
| +0x74 | **myCurrentOverrides** | gear visual overrides |
| +0x78 | myCurrentTransmogData | |
| +0x7C | myCurrentWeaponInfo | |
| +0x80 / +0x84 | myCurrentBansheeOverrides / Pattern | |

Profile writers called by the server handlers: `0x14103E670(P, isMale, &int)` (gender + int),
`0x1410E1410(P, &type, value)` (facial value), `0x141145440(P, &kind, &slot, guid*)`,
`0x141145130(P, outfitGuid)`, `0x141148060..0x141148260` (outfit slot items) **[code]**.

### 1.3 Compact look type `T_look` (ctor `0x140FC5070`, vtable `0x145A73CE8`) [code]

`mySourceProfileGpid`, `+0x3C myIsValid`, `+0x40 myIsMale`, `+0x44 myPronounType`,
`+0x48 myFacialCustomizationValues`, `+0x4C myCustomizationFeatureItemTypes`. Used as `myCustomization`
inside the companion object (`C+0x3E0`, `0x140FAD5B0`) and probably the profile list's "ProfileVisualData".
This is the game's own minimal description of a body: gender, pronoun, facial sliders, and the
customization-feature item *types* (hair, eyes, tattoos, scars, warpaint … are items).

## 2. Server customization component `S = *(agent+0x1F8)` [code]

`S+0x08` agent. Replicated state blocks (each created by `0x14094D4E0(*(agent+0x7A8), meta+0xD4)`):

| S off | meta global | contents (from handlers) |
|---|---|---|
| +0x48 | `0x1499A0D80` | ? |
| +0x50 | `0x1499A1708` | **facial values**: map type→entry (`+0x30` map, entry type `0x1499A16D0`, value float at entry `+0x30`), clamped |
| +0x58 | `0x1499A16B0` | **gender** u8 at `+0x60` (dirty `+0x58`, listener `+0x50`), int at `+0x48` (dirty `+0x40`, listener `+0x38`); mirrored to `agent+0x204` / `agent+0x208` |
| +0x60 | `0x1499A2118` | map keyed 1..5 of GUIDs (outfit slot parts) |
| +0x68 | `0x1499A21E0` | **gear overrides**: map (`+0x20`) slot→entry {`+0x30/+0x38` item GUID, `+0x50/+0x58` GUID, `+0x70` int}; also filled in `CreatePlayerAgent` from the profile |
| +0x70 | `0x1499A18D0` | map keyed by byte: {`+0x50/+0x58`, `+0x70/+0x78` GUIDs} (banshee pattern/decal) |
| +0x78 | `0x1499A1980` | ? |
| +0x80 | `0x1499A19B8` | **current outfit** GUID `+0x30/+0x38` |
| +0xF8 | `0x1499A1DA8` | unlock lists (known outfits `+0x1B0`, `+0x1F0`, `+0x210`) |

Replicated value pattern (all setters): `if (blk+V != new) { blk+V = new; blk+(V-8) = 1 /*dirty*/; if (blk+(V-0x10)) 0x14090A9B0(); }`.

Server request handlers (registered in the ctor, callbacks on `agent+0x7A8`): `0x140D0A280` set gender
(`msg+0x30` bool, `+0x48` int) → then `0x140D23E20(S)` (refresh) and writes `P`; `0x140D0A010`
randomize/set customization feature in slot (`msg+0x48` slot 0x10..0x1F, 0x20 = all) via
`0x141D59D70(S,&slot,bool,0)` → equips an inventory item through `*(agent+0x210)` vfunc `+0x58`;
`0x140D0CFB0` facial value (`msg+0x30` type, `+0x48` float) → `0x140D710C0(S,&type,value)`;
`0x140D0A970` outfit; `0x140D0A7D0` / `0x140D0B120` banshee; ~20 more (`0x140D0A4F0`, `0x140D0A660`,
`0x140D0A380`, `0x140D0B2B0`, `0x140D0B5A0`, `0x140D0AED0`, `0x140D0B730`, `0x140D0C890`, …).
Script node `Agent:SetIsMale` (`0x140CCD330`) calls `0x140D71D30(S, isMale)` which sets only the
replicated gender + `agent+0x204` and does **not** touch the profile.

## 3. Client side [code]

`0x1435A16B0()` = local player agent; `*(agent+0x1F8)` = client customization component
(`0x14377BC20`). UI nodes only send requests: `SetFacialCustomizationValue` → `0x143807FE0(comp,&type,v)`
(msg type `0x1499A0D30`), `ApplyOverride` → `0x1438061D0(comp,item)` (msg `0x1499A2310`, item GUID
`item+0xC8/+0xD0`), `OutfitApply` (`0x143F77DE0`, msg `0x1499A1028`). The client component's
subscriptions to the 9 state types are in `0x1436A56C0`.

Client state callbacks registered by `0x1436A56C0` (state type → callback) **[code]**:
facial `0x1499A1708` → `0x143798E00`; gear overrides `0x1499A21E0` → `0x143797A30`; gender `0x1499A16B0`
→ `0x143798AC0`; `0x1499A0D80` → `0x143797860`; `0x1499A18D0` → `0x1437983F0`; `0x1499A2118` →
`0x143799CB0`; `0x1499A1980` → `0x143797610`. The gender callback copies `state+0x60` to
`agent+0x204`/`+0x874`, `state+0x48` to `agent+0x208`, and rebuilds the body (`0x14381B510(agent)`,
`0x1438316A0(agent)`); for a remote replica nothing else is needed. The gear-override callback looks
up each override key (a 16-byte item GUID) in the replica's **inventory** (`0x14377F840`) and rebuilds
the slot through the character display `*(agent+0xA88)` (`0x143823230`, `0x1438173F0`,
`0x1436F0CE0`). So gear and overrides need the items to exist in the agent's replicated inventory.
Note: in `afop.exe` `0x143798AC0` is a VMProtect jump stub (body only readable in the dump) — do not
hook it.

## 4. What a look is (answer to Q1/Q2)

| Part | Server (authoritative, replicated) | Persistent (login blob) | Serialize as |
|---|---|---|---|
| Gender | `*(S+0x58)+0x60` u8, mirror `agent+0x204` | `P.myIsMale` (+0x5C) | u8 |
| Pronoun type (0..3) | `*(S+0x58)+0x48` int, mirror `agent+0x208` | `P.myPronounType` (+0x70) | u8 |
| Facial sliders | `*(S+0x50)` map, types **0..0x11** (0x12 = invalid), float clamped | `P.myFacialCustomizationValues` (+0x6C, map type→float, writer `0x1410E1410`) | 18 floats |
| Customization features (hair, eyes, tattoos, scars, warpaint, …) | items equipped in **inventory** equipment slots `0x10..0x1F` (`*(agent+0x210)`, equipped item per slot at `inv+0xA8+slot*8`, item slot `itemType+0x130`) | `myInventory` | item-type GUID per slot |
| Gear (head/torso/legs/arms/waist/songcord) | inventory equipped items | `myInventory` | item-type GUID per slot |
| Gear visual overrides | `*(S+0x68)` map slot→{item GUID} | `P.myCurrentOverrides` (+0x74) | GUID per slot |
| Outfit | `*(S+0x80)+0x30/+0x38` GUID | (outfit fields via `0x141145130`) | GUID |

Minimal message for the **body** (verified path): `{u8 isMale, u8 pronoun, float facial[18]}` = 74 bytes.
Gear/features add one 16-byte item-type GUID per slot. The game's own compact equivalent is `T_look`
(§1.3: isMale, pronoun, facial values, customization-feature item types).

Reading it on the sender (their own game, own in-process server, server thread): `R` = real client
(remote_player.md §5), `A = *(R+0xA0)`, `S = *(A+0x1F8)` (check vtable `base+0x597B770`):
`isMale = *(u8*)(*(S+0x58)+0x60)`, `pronoun = *(int*)(*(S+0x58)+0x48)`, facial value `t` =
`GetFacialValue(S, &t)` = `0x140CF5AA0` (S vtable slot 5; returns 0.0 if unset) **[code]**.
Gear item types: not mapped yet (inventory `*(A+0x210)`, equipped list `inv+0xA8[slot]`, entry → item
`+0x28` → `+0x08`; item-type GUID read by the client at item `+0xC8/+0xD0` **[inferred]**).

## 5. Recipe (server side, apply to the clone; preferred)

The clone is made exactly as in remote_player.md §5 (shared `L`, read only). Then, on the server
thread, after `AddClientAgentToWorld`, apply the remote look **to the clone's `S` only**, without any
write reaching `L`:

```cpp
uintptr_t S = *(uintptr_t*)(cloneAgent + 0x1F8);          // vtable base+0x597B770
// 1. Gender: game setter that does not touch the profile (Agent:SetIsMale node uses it)
SetIsMale(S, look.isMale);                                // 0x140D71D30
// 2. Pronoun: same replicated-value pattern, by hand
uintptr_t g = *(uintptr_t*)(S + 0x58);
if (*(int*)(g + 0x48) != look.pronoun) {
    *(int*)(g + 0x48) = look.pronoun; *(u8*)(g + 0x40) = 1;
    if (void* par = *(void**)(g + 0x38)) MarkDirty(par);  // 0x14090A9B0(parent), see §9
}
*(int*)(cloneAgent + 0x208) = look.pronoun;
// 3. Facial sliders: the server setter, with its profile write suppressed (see below)
for (int t = 0; t < 0x12; ++t) { g_suppressProfileWrites = true; SetFacialValue(S, &t, look.facial[t]); g_suppressProfileWrites = false; }   // 0x140D710C0
```

`SetFacialValue` (`0x140D710C0`) ends with `0x1410E1410(P_real, &type, v)`, i.e. a write to the **real**
profile. Install a MinHook on `0x1410E1410` (and, if you later use the other handlers, on
`0x14103E670`, `0x141145440`, `0x141145130`) that returns immediately while a thread-local
`g_suppressProfileWrites` is set; otherwise call the original. Alternatively re-implement the first
half of `0x140D710C0` (map find `0x140CF8D60(blk+0x30,&t)`, create entry `0x142A48BA0` /
`0x142A6EA20` / `0x140B44070`, insert `0x140C64E50`, key lists `0x140C8A920(blk+0x40/+0x50)`), which
is more fragile. Do **not** call the request handlers (`0x140D0A280`, `0x140D0A010`, `0x140D0A970`, …)
without that guard: all of them write `P` of the real player.

Replication then carries the values to every client and the replica's callbacks rebuild the body
(§3) **[code for both ends; the end-to-end effect is inferred]**. Values set before the replica
exists are sent with its initial state **[inferred]** — if not, re-apply one tick after creation.

Gear / customization features / overrides / outfit: **not solved yet**. They need the item to be in
the clone's server inventory `*(clone+0x210)` and equipped there (equip = inventory vfunc `+0x58`
`(inv, itemEntry, 1)`, as `0x140CBCEF0` → `0x141D59D70` do for features) **[code]**. Open: whether the
clone's inventory is backed by the shared `L` (`myInventory`) — if it is, equipping on the clone
would change the real save. Until that is checked, leave gear as the local player's. A safe test:
call `RandomizeFeature(S, &slot, 0)` = `0x140CBCEF0` for slot 0x10 on the clone **with a backup of the
save** and see whether the local player's hair changes after reload.

### Private login blob (rejected for now)

A private `L'` per clone would make every handler safe, but `L`/`C`/`P` are reflected objects with
heap-allocated data (§1): a byte copy shares the heap, and no clone/copy function for them was found.
Building one would mean constructing a fresh `C` (`0x140FB9D40` on an object of unknown size) and
filling it — not worth it for the body; reconsider only for gear if the inventory turns out to be
backed by `L`.

## 6. Client-only alternative

The client never applies a look locally; it only reacts to replicated state (§3). Overwriting the
replica's received state (`*(replica+0x1F8)` state blocks) and calling the callbacks by hand would
work in principle, but the gender callback is virtualized in `afop.exe` and any later server
update would overwrite it. Use the server path.

## 7. Addresses and patterns

All patterns are unique in the executable sections of both `afop.exe` and `afop_dump.exe`
(`?` = masked rel32 / RIP disp32).

| Function | VA | Pattern |
|---|---|---|
| Server customization comp ctor (`S`) | `0x140C55970` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D 6C 24 80 48 81 EC 80 01 00 00 48 8B DA 48 8B F9 E8 ? ? ? ? 45 33 FF 48 89 9F 00 01` |
| `SetIsMale(S, u8)` (no profile write) | `0x140D71D30` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 41 58 0F B6` |
| `SetFacialValue(S, int* type, float)` (writes P!) | `0x140D710C0` | `40 55 57 48 83 EC 38 83 3A 12 48 8B` |
| `GetFacialValue(S, int* type)` (S vt slot 5) | `0x140CF5AA0` | `48 83 EC 28 48 8B 49 50 48 85 C9 74` |
| gender request handler (writes P) | `0x140D0A280` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 48 8B 69 08 48 8B F2 0F` |
| outfit request handler (writes P) | `0x140D0A970` | `40 55 53 41 56 48 8D 6C 24 B9 48 81 EC B0 00 00` |
| randomize feature slot `(S, int* slot, u8)` | `0x140CBCEF0` | `40 53 48 83 EC 20 8B 02 45 33 C9 48` |
| profile write: facial (hook to suppress) | `0x1410E1410` | `48 89 5C 24 08 57 48 83 EC 30 48 63 02 0F 29 74` |
| profile write: gender+pronoun | `0x14103E670` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 0F B7 41 5C 48 8D` |
| profile write: override/banshee | `0x141145440` | `40 55 48 8B EC 48 83 EC 30 49 63 00` |
| profile write: outfit | `0x141145130` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 81 D8` |
| reflected field resolve `(obj, idx)` | `0x141075CC0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA` |
| Profile ctor | `0x140FB1370` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC 70 80 61 32 FC` |
| get replicated state block `(repComp, u16 id)` | `0x14094D4E0` | `40 55 56 57 41 57 48 83 EC 28 48 8B` |
| client customization comp ctor | `0x1436A56C0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D 6C 24 80 48 81 EC 80 01 00 00 48 8B F2` |
| client gender callback (VMP stub, don't hook) | `0x143798AC0` | — |

Data: `S` vtable `0x14597B770`, client comp vtable `0x146195140`, Profile vtable `0x145A74B80`, `C`
vtable `0x1458E7208`, `T_look` vtable `0x145A73CE8`; state metas (globals holding the meta pointer,
`meta+0xD4` = id): `0x1499A0D80`, `0x1499A1708` (facial), `0x1499A16B0` (gender), `0x1499A1DA8`,
`0x1499A2118`, `0x1499A21E0` (overrides), `0x1499A18D0`, `0x1499A1980`, `0x1499A19B8` (outfit);
request metas `0x1499A0D30` (facial), `0x1499A2310` (override), `0x1499A1028` (outfit).

## 8. Risks

1. **Profile writes.** Every request handler writes the real player's profile through the clone's
   shared `L`. Only `0x140D71D30` and direct state writes are free of that; `0x140D710C0` needs the
   suppression hook on `0x1410E1410`. Back up the save before every test.
2. `CreatePlayerAgent` itself writes `P.myIsCustomized = 1` and may call `0x141145250` on the shared
   profile (gear-override init) — already the case today; harmless for a customized character.
3. (Resolved, §9) `0x14090A9B0` takes the field's parent pointer (`value-0x10`) and marks the chain dirty.
4. Gear and customization features are inventory items; that part is open (§5).
5. Replication timing of state set right after creation is inferred.

---

# Part 2 — gear, hair/tattoos (customization features), visual overrides

(Second pass, static only. Part 1 recipe — gender + facial — is confirmed working in game.)

## 9. Replicated-value helper (verified)

`0x14090A9B0(parent)` = `MarkDirty`: `parent+8 = 1`, then walks `parent = *parent` setting `+8 = 1` up the
chain (`48 8B 01 C6 41 08 01 48 85 C0 74 13`) **[code]**. Every replicated field is
`{ +0 parent*, +8 u8 dirty, +0x10 value }` laid out as `value-0x10 / value-8 / value`, so the game's
setter is exactly:

```cpp
template<class T> void SetRep(uint8_t* blk, size_t valOff, T v) {
    if (*(T*)(blk + valOff) == v) return;
    *(T*)(blk + valOff) = v;
    *(uint8_t*)(blk + valOff - 8) = 1;
    if (void* p = *(void**)(blk + valOff - 0x10)) MarkDirty(p);   // 0x14090A9B0
}
```

Keyed maps inside a state block (`blk+0x20` = map header): find-or-create entry
`0x140C66CA0(blk+0x20, int* key)` (int keys, entry type meta `0x1499A19E8`) and
`0x140C66DB0(blk+0x20, u64[2]* key)` (16-byte keys, meta `0x1499A21B0`). Both create the entry
(`0x142A48BA0`/`0x142A6EA20`/`0x140B44070`), insert it, append the key to the block's "changed"
key lists (`blk+0x40`, `blk+0x50`), drop it from the "removed" list (`blk+0x60`), and mark the map
dirty — **no profile/login write** **[code]**. Map storage for enumeration (sender side): entries at
`*(blk+0x30)`, count `*(u32*)(blk+0x38)`; int-key maps have 0x10-byte slots `{u32 key; void* entry}`,
16-byte-key maps 0x18-byte slots `{u64 key[2]; void* entry}` **[code, from the client callbacks
`0x143799CB0` / `0x143797A30` and `0x140D0A970`]**.

## 10. Q1 — is the clone's server inventory backed by `L`? (mostly verified)

- `*(agent+0x210)` is **an object embedded in the agent's own player component**: player component
  ctor `0x140C59DF0` → base `0x140C55570(pc, agent, 0)` → `0x140A27CD0(pc+0xE48, agent)` and
  `agent+0x210 = pc+0xE48` **[code]**. Class: server inventory, vtable `0x14590B070`, shared base ctor
  `0x142854E30`. It is **per agent**, not a view of `L.myInventory`; its item lists are filled from the
  login data at creation (loadout in `CreateClientAgent` / save load) **[the fill itself: inferred,
  not traced]**.
- Layout used below **[code]**: pouch lists `inv+0x28 + pouch*8` (pouch 9 = customization-feature
  pouch, as used by `0x141D59D70`), each pouch `{+0x08 elem**, +0x10 u32 count}`, element → `+0x28`
  item entry, entry `+0x08` = item type; equipped item per equipment slot `inv+0xA8 + slot*8`
  (`slot = *(u32*)(itemType+0x130)`); `inv+0x218` = equip listener array (0x50-byte entries, callback
  at `+0x40`, ctx `+0x48`).
- Equip = inventory vtable slot 11 (`+0x58`) `0x140AD7E80(inv, entry, u8)` →
  1. `0x1428AB9C0(inv, entry)` (shared): unequips the previous item (inv vfunc `+0x60`), sets
     `inv+0xA8[slot]`, pouch vfunc `+0x48`, agent vfunc `+0x368(agent,0)`, `0x142966D50`,
     `agent+0x278` component vfunc `+0x60` for kind-2 agents (mount/banshee items);
  2. `0x140B8DF50(inv, entry, 1, u8)`: replication message `0x1499A2248` to the owner's connection
     (the clone's fake connection drops it), `0x14098C3D0` on `agent->vfunc+0x108`, then **every
     listener in `inv+0x218`**;
  3. `0x140A89EF0`: equipment stat effects on `*(agent+0xBB0)`.
  None of the code of these three functions touches `conn+0x210`, `L`, `C`, `P` or `client+0x3C0`
  **[code]**. **Not verified:** the listeners in `inv+0x218` (who registers them is unknown), the
  vfuncs called in step 1, and the save system's own sync (closing state `0x14092AE20` →
  `0x140BF38D0` writes agent progress into `L` — never run it on the clone). So "equip on the clone
  writes nothing reachable from L" is **likely but not proven**.

## 11. Q2 — hair, tattoos, other customization features

- They are **inventory items** (item kind `CustomizationFeature`) in pouch 9, equipped in equipment
  slots **0x10..0x1F** of `*(agent+0x210)`. No `S` state block holds them; the only `S` code that
  touches them is `RandomizeFeature` (`0x140CBCEF0(S, int* slot, u8)` → `0x141D59D70` picks an item
  of that slot in pouch 9 → inventory `+0x58` equip) and handler `0x140D0A010` **[code]**. The replica
  draws them from its replicated inventory **[inferred: the inventory replication path was not
  read]**.
- Minimal per-slot data: the **item-type GUID** (16 bytes, `itemType+0xC8`), keyed by slot
  (0x10..0x1F). `itemType+0xC8` is the id the game itself sends in override requests and resolves with
  the item DB `0x1423C0630(*(realm+0x218), guid*)` **[code]**.
- Sender (own game, server thread): `inv = *(A+0x210)`; for `slot` in 0x10..0x1F:
  `h = *(void**)(inv+0xA8+slot*8)`; if `h`: `e = *(void**)(h+0x28)`, `type = *(void**)(e+0x08)`,
  GUID = `*(u64[2]*)(type+0xC8)` **[inferred from `0x14377F840` / `0x1428AB9C0` field use]**.
- Clone write (no `S` setter exists, and no profile write on the path below **[code]**): in the
  clone's inventory, find the pouch-9 element whose `*(*(elem+0x28)+0x08)+0xC8` equals the GUID;
  `entry = *(elem+0x28)`; if not already equipped (`0x1428F68F0(inv, entry)` returns 0 → not
  equipped) call `(*(fn**)(*(void**)inv + 0x58))(inv, entry, 1)`. The clone's inventory is a copy of
  the **local** player's, so this works only for feature items the local player owns; default
  features are likely all granted (`myHasDefaultCustomizationItems`) **[inferred]**. If the item is
  missing, skip it (creating items was not researched).
- Do **not** use handler `0x140D0A010` on the clone (after equipping it calls `0x14103E670` on the
  real `P`); `0x140CBCEF0` has no profile write but picks a random item.

## 12. Q3 — gear as worn, visual only

Two `S` blocks change how gear *looks* without touching inventories **[code]**:

| block | key | entry fields | server request handler (writes P!) | client callback |
|---|---|---|---|---|
| `*(S+0x60)` meta `0x1499A2118` — **gear overrides** (`P.myCurrentOverrides`) | int visual slot = `itemType+0x134` of the worn item | `+0x30/+0x38` override item-type GUID | `0x140D0AED0` → profile `0x1411451B0` | `0x143799CB0` |
| `*(S+0x68)` meta `0x1499A21E0` — **transmog / outfit parts** (`P.myCurrentTransmogData`) | 16-byte part id (`itemType+0xE8`) | `+0x30/+0x38` item-type GUID, `+0x50/+0x58` GUID (material/tint), `+0x70` int | outfit `0x140D0A970`, `0x140D0A7D0`… | `0x143797A30` |

The override callback (`0x143799CB0`) looks up, for each changed key, the item equipped in that
visual slot of the **replica's inventory** (`0x1428D9D10(inv, &key, &list)`, then
`*(entry+8)+0x134 == key`) and re-dresses it with the override type; with nothing equipped in that
slot it does nothing **[code]**. So an override re-skins whatever the clone wears there — the clone
wears the local player's gear, so all slots the local player has filled can take the remote
player's look.

**Read (sender, own server agent `A`, `S = *(A+0x1F8)`, `inv = *(A+0x210)`):** for each equipped
gear item (`inv+0xA8[slot]` non-null, slots below 0x10): `type` as in §11, `key = *(u32*)(type+0x134)`;
the visual worn there is the override if `*(S+0x60)` has an entry for `key` with a non-zero GUID at
`+0x30` (enumerate as in §9), else `type+0xC8`. Send `{u32 key, u64 guid[2]}` per slot.

**Write (clone):**
```cpp
uint8_t* ov = *(uint8_t**)(cloneS + 0x60);
for (auto& g : look.gear) {
    uint8_t* e = (uint8_t*)FindOrCreateIntEntry(ov + 0x20, &g.key);   // 0x140C66CA0
    // 16-byte value: set both halves, then dirty + MarkDirty once
    if (memcmp(e + 0x30, g.guid, 16)) {
        memcpy(e + 0x30, g.guid, 16); e[0x28] = 1;
        if (void* p = *(void**)(e + 0x20)) MarkDirty(p);              // 0x14090A9B0
    }
}
```
No profile write on this path (the handler `0x140D0AED0` is bypassed) **[code]**. The handler's own
validity checks (item must be kind 4 / vanity-unlocked in `S+0xF8`) are skipped too — whether the
client renders a non-vanity gear type as an override is **not verified**; if it doesn't, fall back
to equipping the item in the clone's inventory (§11 method, gear slots) when the local player owns
it.

Outfits (`S+0x80` + per-part entries in `S+0x68` + slots 1..5 of `S+0x60`) need the outfit to be in
the clone's unlock list `*(S+0xF8)+0x1B0` and the handler writes `P` through `0x141145130`,
`0x141148060/0x141148160/0x1411480E0/0x1411481E0/0x141148260`. Not recommended; the per-slot
override above already reproduces an outfit's look if the sender sends the effective visual per slot.

## 13. Profile/login writers to suppress (if any handler is ever called on the clone)

`0x1410E1410` facial, `0x14103E670` gender/pronoun, `0x1411451B0` override, `0x141145440`
banshee/transmog, `0x141145130` outfit id, `0x141148060`, `0x141148160`, `0x1411480E0`,
`0x1411481E0`, `0x141148260` outfit part slots, `0x141145250` override reset (called by
`CreatePlayerAgent`). The recipes in §11–§12 call none of them.

## 14. Patterns (unique in both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `MarkDirty(parent)` | `0x14090A9B0` | `48 8B 01 C6 41 08 01 48 85 C0 74 13` |
| map find-or-create, int key | `0x140C66CA0` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F1 48 8B FA 48 83 C1 10 E8 ? ? ? ? 48 85 C0 74 13 48 8B 00 48 8B 5C 24 38 48 8B 74 24 40 48 83 C4 20 5F C3 48 8B 05 ? ? ? ? B2 01 48 89 6C 24 30 0F B7 88 D4 00 00 00 E8 ? ? ? ? 48 8B E8 ? ? ? ? AC` |
| map find-or-create, 16-byte key | `0x140C66DB0` | same as above with last byte `B3` |
| inventory equip (vt slot 11) | `0x140AD7E80` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 0F B6 F0 48 8B DA 48 8B F9 E8 ? ? ? ? 84 C0 75 10 48 8B 5C 24 30 48 8B 74 24 38 48 83 C4 20 5F C3 44 0F B6 CE 41 B0` |
| shared equip core | `0x1428AB9C0` | `40 55 53 56 57 41 54 48 8B EC 48 83` |
| is-equipped `(inv, entry)` | `0x1428F68F0` | `48 8B 42 08 44 8B 80 30 01 00 00 4E` |
| find entry in pouch `(inv, int* pouch, itemType)` | `0x1428D5740` | `8B 02 49 8B D0 48 8B 4C C1 28 E9 ? ? ? ? CC 48 89 5C 24 08 48 89 6C` (runs into the next function) |
| items of a slot `(inv, int* slot, list*)` | `0x1428D9C30` | `48 83 EC 28 48 63 12 4C 8B D1 83 FA` |
| override request handler (writes P) | `0x140D0AED0` | `48 89 5C 24 20 56 57 41 57 48 83 EC 20 65 48 8B` |
| profile write: override | `0x1411451B0` | `48 89 5C 24 18 48 89 6C 24 20 56 57 41 56 48 83 EC 20 8B 02` |
| server inventory ctor | `0x140A27CD0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D 6C 24 80 48 81 EC 80 01 00 00 48 8B DA 48 8B F9 E8 ? ? ? ? 48 8D 05 ?` |
| player component base ctor | `0x140C55570` | `4C 89 44 24 18 48 89 54 24 10 48 89 4C 24 08 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 28 48 8B EA 48 8B` |
| outfit part profile writers | `0x141148060` / `0x141148160` / `0x1411480E0` / `0x1411481E0` / `0x141148260` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 81` + `F0` / `F4` / `F8` / `FC` / `00` |

## 15. First safe in-game test

Back up the save. With one clone spawned (local game only, no second player needed):
1. On the server thread, log for the **local** player's `A`: every `inv+0xA8[slot]` (slot, `type+0x130`,
   `type+0x134`, GUID `type+0xC8`), and the entries of `*(S+0x60)` and `*(S+0x68)` (§9 enumeration).
   This checks the layouts read-only.
2. Then, for the clone only, write one override (§12) on the torso key with the GUID of a *different*
   gear item from that log (e.g. the legs item's type, or a vanity item seen in `S+0x60`). Expect the
   clone's torso to change and the local player not to.
3. Quit without saving / reload the backup and confirm the local player's look is unchanged.
Only after that try one feature equip on the clone (§11, slot 0x10 hair, picking a different pouch-9
item) and re-check the local player's hair after reload.
