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
    if (*(void**)(g + 0x38)) NotifyChanged();             // 0x14090A9B0 — as the game does; check its args in game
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
3. Signature/semantics of `NotifyChanged` `0x14090A9B0` (called with no visible args after a dirty
   flag is set) were not checked; prefer the game setters where they exist.
4. Gear and customization features are inventory items; that part is open (§5).
5. Replication timing of state set right after creation is inferred.
