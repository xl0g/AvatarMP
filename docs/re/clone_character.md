# A clone with a proper character of its own (static analysis, work in progress)

Same build and conventions as `session_isolation.md` (`afop.exe`, image base `0x140000000`).
**[code]** = read in decompiled/disassembled code, **[inferred]** = deduced. Nothing run in game.

## 1. Reflected field accessor `0x141075CC0(base, index)` [code]

Every reflected field is a 4-byte **handle** `{u16 back, u16 index}` stored inside its owner's data.
`base = handleAddr - back` is the owner's reflected header:
`+0x08` layout (built lazily by `0x14105D250` from a type registry; `*layout` = u16 offset table),
`+0x10` data (inline, or a heap pointer when `+0x32 & 1`, used when the data is bigger than 0x20 B).
It returns `data + offsetTable[index]` — **a plain pointer to the field's storage**. Writing a u8/u32
through it is exactly what the game does (`0x1453E2AA0`: `*Field(P+0x5C) = req[0x49]` etc.), there is
no per-type setter. GUID fields are copied with `0x14345C6F0(dst, src)`.

```cpp
uintptr_t Field(uintptr_t h) { return FieldAt(h - *(uint16_t *)h, *(uint16_t *)(h + 2)); }
```

So the earlier "heap corruption from the accessor" was **not** the accessor (the code in
`player_clone.cpp` computes the handles like the game). See §3 for what else breaks.

## 2. How the game makes a new character [code]

`0x1453E2AA0(req, holder, cloudSynced)` (profile manager, frontend):
`AddNewCharacter(L)` (memset + `C` ctor, `myIsNewCharacter=1`, `myCreatedChangelist`, `SelectCurrent`)
→ myGpid=`req+0x5C`, myIsMale=`req+0x49`, `+0x3C`=1, `+0x40`=0, myIsCustomized=`req+0x48`,
myIsCloudSynced, `P+0xE0`=`req+0x4A`, myLastUsed=now, `C+0x328`→`+0x3C`/`+0x38` start zone/instance
name strings, `C+0x428`→`+0x48`→`+0x38` = `req+0x4C` → **serialize + store**. Nothing about
features, body or gear: those come later in the world (customization screen / loadout).

`AddNewCharacter` has exactly one caller (`0x1453E2AC5`, this function); `AddCharacterCopy` has exactly
one caller, `0x143CBAC10` (client), which is **the game's own "one character → fresh account" copy**:

```
holder A ← deserialize(blob)                       // 0x140FC8150 + 0x14105E740
holder B (fresh)                                   // 0x140FC8150
AddCharacterCopy(B.L, C_of_gpid)                   // 0x14103B6D0
0x1410CD370(Field(B.L+0x3D0), Field(A.L+0x3D0), 0, 1)   // copy the ACCOUNT-level data (L+0x3D0)
serialize(B) → send                                // 0x14114BF50
```

So a complete single-character `L` = character copy **plus** the account block `L+0x3D0`.

## 3. What the server reads when it builds a player agent [code]

`CreatePlayerAgent` `0x140CB70D0`, with `P = Field(C+0x430)`:

- `myIsMale` (+0x5C) → create info; `myPronounType` (+0x70); `myIsNewCharacter` (+0x54) chooses the branch:
  - **new** (`=1`): clears it, then loadout `0x140B70050(inv)` (template items, reason 0x0B, notifications
    on), `0x140C13F70(agent+0x230)`, `0x140B703E0(agent+0x278)`, `0x14114A4D0(agent+0x718)`,
    `0x140B6FE30(agent+0xBA8)`, stats `0x1409830E0`; afterwards writes `myIsCustomized = 1` when
    `*(S+8)+0x514 == 2`; `P+0xE0` set → `0x14154E0A0(client)` (DLC3 prologue).
  - **existing**: stats from `C+0x3B0` (`0x1409706F0`); `P+0xD0==0 && P+0xC8>0` → `0x140B703E0`, and
    gear overrides rebuilt from the equipped items (`0x1428D4240` → `S+0x68`, `P` overrides).
- `0x140D15700` (agent load from character data, both branches) → `InventoryLoad` `0x140B72530`, then
  **`0x140D161B0(S)` = customization load**: gender/pronoun from `P`, then the **account block**
  `Field(L+0x3D0)` → `+0xC0` → `+0x58` → `+0x60` (0x70-byte entries: unlocked customization/outfit
  entries replicated into `S+0xF8`), `0x141074170`/`0x1410741E0` lists, `P+0x88` (0x68-byte entries
  into `S+0x68`), … Also `0x140D15700` reads `Field(L+0x3D0)` → `+0xC8` (`0x140D0E690`) and `C+0x3DC`.
- `InventoryLoad` (`0x140B72530`):
  1. template items (reason 8); 2. notifications off; `0x140B74690`; **`0x140B6FB10(inv, list, 1)` ×2**
     (lists `+0x7C/+0x80` of `0x140CEF590(agent)`). Each call ends with the **default-feature pass**:
     for slots `0x10..0x1F` (skipping `0x10`/`0x12` when `agent+0x200` is 3 or 4) every type of the
     slot's default list `0x1428E5490(*(world+0x448), &slot)` that the inventory lacks
     (`0x1428EC940`) is built (`0x1412D35D0`, fresh id), added (reason **0x0B**) and, if the slot is
     empty (`0x1428D3DE0`), equipped + replicated (`0x1428AB9C0`, `0x140B8DF50(…,1,…)`).
  3. **only for an existing character** (notifications were off on entry):
     `LoadSavedInventory 0x140B74D10(inv, Field(C+0x3D8))`, then `0x140B6FB10` over the two lists of
     `C+0x378` (character customization: per-type "equipped" flags `0x1410C62F0`, values
     `0x1410C6C20` → `item+0x150`), the consumed-count map, notifications on, `0x140A8A250`
     (slot-0x12 fix-up, sets `C+0x378`→`+0x48` = 1).

## 4. Diagnosis: why the new-character clone is grey and fragile

Code facts: a new `C` has empty `myInventory`, empty `C+0x378` customization block, empty
`P.myFacialCustomizationValues` / overrides / pronoun, and `L'+0x3D0` (fresh account) is empty. Its
agent takes the **new-character branch**, which the game only ever runs once per profile, right before
the in-game character creator (`myIsCustomized = 0`, `-showCustomization`) fills `C+0x378`, the profile
and the feature items. **[inferred]**: the skin/hair/clothes a normal player shows come from that
filled state (C+0x378 customization details + saved feature/gear items re-equipped by step 3); the
default-feature pass alone (step 2) does not give a finished look, hence the grey body. Nothing in the
game ever builds an agent from a "customized but never edited" new character, so it is an untested
state for every later system; the exact crash after a look change was **not** located statically
(candidates: the new-branch subsystems above running on a fake client, and the first writes into empty
reflected containers of `P'` by `0x1410E1410` / `0x1411451B0`).

**Conclusion: don't build clones as new characters.** Use the path the game runs for every loaded
player — an existing, fully customized character — with private data and private item ids.

## 5. Item instance ids inside `myInventory` (`I = Field(C+0x3D8)`) [code]

Read from `LoadSavedInventory 0x140B74D10`, `0x1412D3680`, `0x141070810`/`0x141070780`, `0x140F67C10`.
Every list handle gives `{T* data; u32 count}` through `Field`.

| where | stride | instance id (16 B) | used by |
|---|---|---|---|
| `I+0x70` item **records** | 0x80 | `Field(rec+0x38) + 8` | record lookup by id `0x141070810` (compare `0x140F67C10`), `0x1412D3680` interns it (`0x1423BF0C0`) |
| record `+0x44` **parts** | 0x18 | `part + 8` | `0x141070780(I, part+8)` → part record → recursive `0x1412D3680` |
| `I+0x3C` **pouch entries** | 0x40 | `Field(e+0x38) + 8` (`Field(e+0x3C)` = pouch u32) | loop 1: record by id → build/equip; loop 2: `0x1412F80A0(mgr, id)` → pouch add |

Other record fields (`+0x3C` item type, `+0x48/+0x4C/+0x50/+0x54/+0x58/+0x5C/+0x60/+0x78`) are types,
counts or flags as far as read; `+0x54` and `+0x60` hold further GUIDs whose meaning was not traced.
`I+0x44` = `myHasDefaultCustomizationItems` (bool), `I+0x48` = `myConsumedItemTypeCount`
(field registration `0x140FAE1B0`, names at `0x145A86738..0x145A86788`).

Because the same transform applied to **all three** places keeps the data self-consistent, a pure data
pass on the clone's copy gives it its own ids; `LoadSavedInventory` then interns ids nobody else has
and builds new item objects (`0x1412D3680`: no existing id object → new item; no revive) **[code]**.

## 6. Recommended recipe: private copy of the player's account + re-keyed items

Server thread, `MakeAgent`, after `BuildClient` and **before** `RegisterConnection`, replacing both
branches of `LinkToReal` (never write `fpc+0x210`):

```cpp
using AddCharacterCopy_t = int (__fastcall *)(uintptr_t L, uintptr_t C);           // 0x14103B6D0 (returns index, -1 if 16 chars)
using AccountCopy_t      = void(__fastcall *)(uintptr_t dst, uintptr_t src, char, char); // 0x1410CD370
uintptr_t Field(uintptr_t h) { return FieldAt(h - *(uint16_t *)h, *(uint16_t *)(h + 2)); } // 0x141075CC0

uintptr_t fpc = *(uintptr_t *)(fc + 0x08), Rpc = *(uintptr_t *)(R + 0x08);
SilencePersistence(fpc);              // session_guard: state 4 + never ticked → never reads the save into L'
                                      // (or *(int*)fpc = 0xC as before; IsLoaded's only caller is the close path 0x14092AFB8)
uintptr_t Lp = *(uintptr_t *)(fpc + 0x210), L = *(uintptr_t *)(Rpc + 0x210);
uintptr_t C  = *(uintptr_t *)(L + 0x3E0);
memcpy((void *)(Lp + 0x3F8), (void *)(L + 0x3F8), 16);             // gpid (= the copy's P.myGpid)
*(uint64_t *)(Lp + 0x408) = *(uint64_t *)(L + 0x408);              // process-wide, as state 3 does
*(uint64_t *)(Lp + 0x410) = *(uint64_t *)(L + 0x410);
int idx = AddCharacterCopy(Lp, C);                                  // deep copy + SelectCurrent
uintptr_t Cp = *(uintptr_t *)(Lp + 0x3E0);
if (idx != 0 || !Cp || Cp == C) abort_clone();
AccountCopy(Field(Lp + 0x3D0), Field(L + 0x3D0), 0, 1);            // exactly as 0x143CBAC10
// re-key every item instance id of the copy (§5); K = per-clone 16-byte xor, e.g. {kGuidTag, index+1}
uintptr_t Ip = Field(Cp + 0x3D8), I = Field(C + 0x3D8);
auto lst = [](uintptr_t h, uint32_t *n) { auto p = (uintptr_t *)Field(h); *n = p ? *(uint32_t *)(p + 1) : 0; return p ? p[0] : 0; };
uint32_t nr, nrReal; uintptr_t rec = lst(Ip + 0x70, &nr), recReal = lst(I + 0x70, &nrReal);
if (nr && rec == recReal) abort_clone();                            // must be a deep copy: never touch the real C
auto rekey = [&](uint8_t *g) { uint64_t *q = (uint64_t *)g; if (q[0] | q[1]) { q[0] ^= K0; q[1] ^= K1; } };
for (uint32_t i = 0; i < nr; ++i) {
    uintptr_t r = rec + i * 0x80;
    rekey((uint8_t *)Field(r + 0x38) + 8);
    uint32_t np; uintptr_t parts = lst(r + 0x44, &np);
    for (uint32_t j = 0; j < np; ++j) rekey((uint8_t *)(parts + j * 0x18 + 8));
}
uint32_t ne; uintptr_t ent = lst(Ip + 0x3C, &ne);
for (uint32_t i = 0; i < ne; ++i) rekey((uint8_t *)Field(ent + i * 0x40 + 0x38) + 8);
// then RegisterConnection, CreateClientAgent, InitClientAgent, AddToWorld as today.
// No LoadSavedInventory hook (kOwnInventory stays off). QuietInventory after creation as today.
```

What this buys **[code for each mechanism; overall effect inferred until tested]**:
- The clone's agent takes the **existing-character** branch: full `LoadSavedInventory` (its own item
  objects, new ids), `C+0x378` customization pass, default features only for empty slots,
  `0x140A8A250`, and `0x140D161B0` loads gender/pronoun/facial/overrides/unlocks from `P'` and
  `L'+0x3D0`. It is built exactly like the real player → same skin, hair, clothes, gear.
- Client REG and server registry are keyed by instance id: with new ids the replica's items never alias
  the local player's (the old freeze/corruption cause, clone_items.md / remote_gear.md §0).
- Every profile/inventory write lands in `L'` (private, never ticked/stored). The server request
  handlers (gender `0x140D0A280`, facial `0x140D0CFB0`, feature slot `0x140D0A010`, outfit, overrides)
  become safe to call on the clone; profile-write suppression is no longer needed.
- Look changes afterwards: body via the handlers or `SetIsMale`/`SetFacialValue`; items added with
  reason `0x0B`, worn gear swapped with the crafting-modify sequence (`0x3D`), never `0x17`
  (remote_gear.md §5.2/§5.3).

Residual risks: GUIDs elsewhere in `C'` that might name item **instances** (record `+0x54/+0x60`,
`P.myCurrentWeaponInfo` `+0x7C`, quick-wheel/holster data) keep the old ids; a lookup by them would hit
the local player's items. The weapon path worked with fully shared ids before, so this is expected to
be benign; the test below checks it. If needed, extend `rekey` to any 16-byte value equal to an old
record id (collect them first).

Patterns (unique in the executable sections of both `afop.exe` and `afop_dump.exe`, same VA):

| Function | VA | Pattern |
|---|---|---|
| `AddCharacterCopy(L, C)` → idx | `0x14103B6D0` | `40 55 56 48 83 EC 28 48 8B EA 48 8B F1 E8` |
| account-data copy `(dst, src, 0, 1)` | `0x1410CD370` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 20 44 88 44 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 0F` |
| field accessor `(base, index)` | `0x141075CC0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA` |
| record by id `(I, guid*)` → index | `0x141070810` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 41 70` |
| `LoadSavedInventory(inv, I)` (no hook needed) | `0x140B74D10` | `40 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 88 00 00 00 4C 8B F1` |

`player_clone.cpp` note: `AddCharacterCopy_t` is declared `void`; it returns the index (`int`).

Rejected alternatives:
- **New character + filling it ourselves**: would need to reproduce the character creator's writes
  (C+0x378 details, feature items, facial map, account unlocks); the agent still takes the
  never-otherwise-used new-character branch. Kept only as a last resort.
- **Serialize/deserialize the whole `L`** (`0x14114BF50` → `0x14105E740`, the client does it in
  `0x143CBAC10`): equivalent result, copies every character of the account; still needs the re-key.
- **Hooking the id intern `0x1423BF0C0`** during the load: `0x140B6FB10` looks ids up again after the
  load (`0x1412F80A0` on already-transformed ids) → a second transform would land on the local
  player's items. The data pass has no such window.

## 7. First in-game test

1. Build with §6 (kOwnCharacter path replaced). Log: `idx`, `Cp`, `C`, record/entry/part counts, the
   first record id of `C'` before/after the re-key and of `C` after (must be unchanged), `rec != recReal`.
2. Right after creation, the overlap check of clone_items.md §5 step 1: for slots `0..0x1F` the local
   and clone equipped id objects must differ, and no id pointer is in both pouches 9/13.
3. Stand next to the clone 60 s, no look change: it must look like the player (skin, hair, clothes,
   gear), no crash. Then a body change (gender + one facial value through the handlers), then one
   feature (add 0x0B + equip), then one worn-gear swap (0x3D sequence), each followed by 30 s.
4. With the clone present: local Wear/TakeBack and a weapon switch on both; local look unchanged.
5. If step 1–3 crash at creation: bisect by turning off the account copy first, then the re-key
   (without the re-key expect the old shared-id behaviour, which is a known-good baseline for looks).
