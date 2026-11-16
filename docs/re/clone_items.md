# Items on clones: why add/equip on a clone freezes, and how to give it its own items (static analysis)

Same build and conventions as `remote_player.md` / `item_catalog.md` (`afop.exe`, image base
`0x140000000`). **[code]** = read in the decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game. Patterns in §6 are unique in the code sections of both `afop.exe` and
`afop_dump.exe` at the same VA.

## 0. Summary

- **An inventory does not hold items, it holds instance-id objects.** Pouches (`inv+0x28+p*8`, array
  `+0x08`, count `+0x10`) and equipped slots (`inv+0xA8+slot*8`) store refcounted **id objects**; the
  item is always reached through the id object's back-pointer **`*(id+0x28)`** [code].
- Id objects are **interned per item manager** by their 16-byte instance id (find-or-create
  `0x1423B3110`), and `id+0x28` is set by **every** item constructor (`0x1420307C0`): last item built
  with that id wins [code].
- The clone is created from the same character data `L`, so `CreatePlayerAgent` loads **the real
  player's saved inventory with the same instance ids** (`0x140B74D10` → `0x1412D3680`) into the
  clone, in the same world/item manager [code]. Result: both inventories contain **the same id
  objects**, and every back-pointer now points at the **clone's** item objects. The local player's
  and the clone's pouches/slots resolve to one set of item objects (with N clones: the newest clone's).
- Any equip/unequip/remove on either inventory therefore acts on items that are also "in" the other
  inventory (old-item lookup in equip `0x1428AB9C0` = `*(inv[slot]+0x28)`, unequip `0x142964420`,
  slot walk `0x142966D50`, `FindInPouch` `0x1428D5740`, `WearGearBase`'s `*(handle+0x28)`), with
  refcounts, pouch arrays, the visual component `agent+0x278` and the replicated equip state
  (`0x140B8DF50`) updated for one owner only. That explains all three observations (clone Wear,
  local RemoveItem with a clone around, gear swap with a clone around) and the earlier crash in the
  pool allocator `0x1433172C0` (free-list pop at `0x14331762F`: a freed-twice / used-after-free
  block) **[mechanism code; that this is the exact freeze path inferred]**. The exact spinning loop
  was not pinned down statically; a corrupted free list or pouch array is the most likely hang.
- **Fix (recommended):** never load the saved inventory into a clone. Hook `LoadSavedInventory`
  `0x140B74D10` (one caller, `InventoryLoad` `0x140B72530`, run inside `CreatePlayerAgent`) and skip
  it while making a clone. The clone then only gets items built with **fresh ids** (template,
  character-specific items rebuilt from types, default features) and `Wear` works on it like on the
  local player. No private `L'` needed for this.

## 1. Instance ids [code]

| what | where |
|---|---|
| item manager of an agent's world | `mgr = *(W+0xD0)+0x30` with `W = (*(inv+0x210))->vfunc+0x108()` (`0x14105FFA0`); `CreateItemForAgent` uses `*(*(*(0x1496A17A0)+0x90)+0x48)+0x30` |
| id registry | `*(mgr+0x48)`: `+0x08` refcount, `+0x10` rw-lock, `+0x18` hash (16-byte key → id object), `+0x28` free list, `+0x40` count |
| intern `(registry, &out, guid*)` | `0x1423B3110` (find under shared lock, else exclusive lock + find-or-create); wrapper `0x1423BF0C0(mgr, &out, guid*)`; find only `0x1423BF100` |
| id object (0x38) | vtable `0x145DE8E70`, `+0x08` refcount, `+0x18/+0x20` instance id, **`+0x28` item back-pointer**, `+0x30` registry |
| item ctor | `0x1420307C0(item, &id, type, …)`: `item+0x10 = id` (+ref), **`*(id+0x28) = item`** unconditionally |
| item dtor | `0x1420CF850`: `if (*(id+0x28) == item) *(id+0x28) = 0` |
| id → item | `0x1412F80A0(mgr, guid*)` = `*(intern(guid)+0x28)` |
| new item | `0x1412D35D0` (fresh id from `0x1432B0310`: time/counter based) |
| item from a saved record | `0x1412D3680(mgr, savedItem, savedInv)`: interns the **saved** id; if `*(id+0x28)` is an item with `+0x18` set (manager's orphan list `mgr+0x38`) it **revives that object**, else builds a new item on the same id |

Inventory reads through the id: `FindInPouch` `0x1428D5740` → `0x1423BEF30` (walks the pouch's id array,
`*(id+0x28)`), equip `0x1428AB9C0` (`old = *(inv[slot]+0x28)`, unequips it via vfunc `+0x60`), unequip
`0x142964420` (compares `inv[slot]` and `item+0x10` by id value, then also `*(*(agent+0x210)+0xA8+s*8)+0x28`),
`0x142966D50` (walks slots `+0xA8..+0x1B0`, `+0x28`), `0x1428AB860` (load-time equip: `inv[slot] = item+0x10`).

## 2. Where the clone gets shared ids [code]

`CreateClientAgent` `0x14092B140` → `CreatePlayerAgent` `0x140CB70D0`:
- `0x140CB7583`: new character only (`P.myIsNewCharacter`): loadout `0x140B70050` — sets notifications
  **on**, template items via `0x140C2F950` → `CreateItemForAgent` (fresh ids).
- `0x140CB774A`: `0x140D15700` (agent load from character data) → **`InventoryLoad` `0x140B72530(inv)`**:
  1. template items (`*(agent+0x1B8)+0x78`, reason 8) — fresh ids;
  2. notifications off, `0x140B74690`, `0x140B6FB10(inv, list, 1)` ×2 (lists from `0x140CEF590`);
  3. **only if notifications were off on entry** (existing character): `LoadSavedInventory`
     **`0x140B74D10(inv, C.myInventory)`** — loop 1: each saved item → `0x1412D3680` (saved id) →
     `0x1428AB860` equip if saved equipped; loop 2: pouch members by id (`0x1412F80A0`) → pouch add
     (reason 8). **This is the only place the clone takes the player's ids.**
  4. `0x140B6FB10(inv, C+0x378 list, 0)` ×2: character-specific items rebuilt **from their types**
     (`0x1428D9A00` find by type, else `0x1412D35D0` new = fresh id), equipped per `0x1410C62F0`; then
     default feature items for empty slots `0x10..0x1F` (`0x1412D35D0`, fresh ids, equip
     `0x1428AB9C0` + `0x140B8DF50`).
  5. notifications on (`0x140C06100(inv,1)`), `0x140A8A250(inv)`.

Other `0x1412D3680` users (pending rewards `0x140ACE730` via script node `0x1412EB310`; `0x140BF1910`)
are event/script driven and were not seen on the clone path [inferred low risk].

## 3. Answers

### Q1 — why add/equip on the clone hangs

Most likely path: the two inventories share id objects (§1–2), so the clone's `Wear` (and any local
inventory change) unequips/removes/equips an item object that the other inventory also resolves,
leaving one inventory's pouch/slot/refcount state inconsistent with the other; frees through one owner
leave dangling ids/items for the other → pool allocator corruption (the observed `0x14331762F`
free-list pop of `-1`) or an endless walk of a corrupted list (the hang). **[mechanism code, failing
instruction inferred]**

Candidates checked and ruled down:
- Equip listeners `inv+0x218` and the `vfunc+0x108` save-sync call in `0x140B8DF50` only run with
  `inv+0x221` (notifications) set; `Wear` clears it first → not reached [code].
- Owner-connection message: `0x140B8DF50` writes the replicated equip state (`0x1499A2248`) on the
  agent's replicator `*(agent+0x7A8)` and queues it (`0x142A7C5D0`: lock `rep+0x338`, push `rep+0x60`,
  in-process delivery `0x142A86510` via handlers `rep+0xA0`). Nothing there is specific to the fake
  connection; the lock is taken and released in place [code]. Not the cause by itself [inferred].
- Locks: the registry lock (`0x1423B3110`) and replicator lock are short scoped, no nesting with our
  call found [code]. A client registry shared with the server one is possible (the client item
  manager `0x14441A980` reuses an existing `*(id+0x28)` object instead of building one) but not
  established **[inferred]**; with fresh ids on the clone it does not matter.

### Q2 — giving a clone its own items

(a) **Private `L'` with `AddCharacterCopy` `0x14103B6D0`: does not help here.** It deep-copies `C`
as data, so `C'.myInventory` holds the same saved instance ids and `0x140B74D10` interns them into the
same registry [code for the load; ids being copied as plain fields inferred]. Fresh ids would mean
rewriting every saved item id in `L'` plus the id references (pouch list, equipped flags) — not worth
it. `L'` still matters for keeping writes off the real save, but the inventory writes are already off
while notifications are off.

(b) **New character (`AddNewCharacter` `0x14103B4A0`): works by the code** — `myIsNewCharacter`
makes `CreatePlayerAgent` run the loadout first, which turns notifications on, so `InventoryLoad`
skips the saved inventory [code]. But it needs the private `L'`, which kept the loading screen up in
game, and the loadout then syncs into `L'`. The hook below gets the same result with the shared `L`.

(c) **Client-only draw on the replica:** the dresser `Dress(D=*(agent+0xA88), item, 0)`
`0x143737D40` needs a *client* item (parts resolved through `*(id+0x28)` on the client). Making one
by hand and keeping it alive against replication is unexplored; not recommended.

## 4. Recipe (server thread, `player_clone.cpp`)

```cpp
// 1. Hook LoadSavedInventory (pattern §6), installed at init.
thread_local bool tMakingClone = false;
void __fastcall LoadSavedInventory(uintptr_t inv, uintptr_t savedInv) {
    if (tMakingClone) return;                       // the clone keeps only fresh-id items
    LoadSavedInventory_original(inv, savedInv);
}

// 2. In MakeAgent, around the agent creation only:
tMakingClone = true;
const bool created = CallClientFn(gFn.createAgent, client);   // CreatePlayerAgent → InventoryLoad
tMakingClone = false;
// 3. Right after: the clone's inventory must never mirror into the shared L (InventoryLoad turned
//    notifications back on at its end).
SetNotificationsEnabled(*(uintptr_t *)(agent + 0x210), 0);     // 0x140C06100
```

Alternative to the thread-local (works whenever the load runs): skip when
`*(*(*(inv+0x08)+0xB48)+0x38)` is one of our fake clients (the link is set before `0x140D15700`) [code].

After this, `Wear`/`WearGearBase`/`TakeBack` on clones and on the local player use disjoint items.
The clone starts with template gear, the player's character-specific items (rebuilt) and default
features; the look message then wears the rest. Existing clones made before the change keep the shared
ids: test from a fresh game start.

Still worth doing: make sure no code path builds a second agent from `L` for the **local** player, and
keep `kGearBases`/`kTakeBack` off until the test in §5 passes.

## 5. First in-game test

1. **Confirm the diagnosis (old build, read only):** after a clone exists, on the server thread log for
   `s = 0x10..0x1F` and `s = 0..0x0F`: `a = *(localInv+0xA8+s*8)`, `b = *(cloneInv+0xA8+s*8)`, `a == b`,
   `*(a+0x28)`, `*(b+0x28)`. Also, for pouch 9 and 13, count id pointers present in both pouches' arrays
   (`*(inv+0x28+p*8)` → `+0x08` array, `+0x10` count). Expect `a == b` for every saved slot and a large
   overlap → shared ids confirmed.
2. **With the hook:** spawn one clone; log "LoadSavedInventory skipped for clone". Repeat step 1:
   expect **no** shared id pointer between the two inventories. Check the clone appears (body, default
   features/gear) and the loading screen goes.
3. Clone `Wear` of one unowned hair (notifications off): expect the clone's hair to change, no freeze,
   local player unchanged. Then `TakeBack` on the local player with the clone present (re-enable
   `kTakeBack` for this test): no freeze.
4. Quit without saving; local inventory and look unchanged on reload.

## 6. Patterns (unique in both `afop.exe` and `afop_dump.exe`, same VA)

| Function | VA | Pattern |
|---|---|---|
| **`LoadSavedInventory(inv, savedInv)` (hook)** | `0x140B74D10` | `40 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 88 00 00 00 4C 8B F1` |
| `InventoryLoad(inv)` (its only caller) | `0x140B72530` | `48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 81 EC 80 00 00 00 48 8B D9 E8` |
| agent load from character data | `0x140D15700` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 48 8B 89 68 0C 00 00` |
| character-specific / default features load | `0x140B6FB10` | `48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 81 EC D0 00 00 00 4C 8B F9` |
| item from saved record (interns saved id) | `0x1412D3680` | `4C 89 44 24 18 48 89 54 24 10 48 89 4C 24 08 55 53 57 41 54 41 56` |
| id → item `(mgr, guid*)` | `0x1412F80A0` | `40 53 48 83 EC 20 4C 8B C2 48 8D 54 24 40 E8 ? ? ? ? 48 8B 18 48 85 DB 74 09 48 8B 5B 28 48 85 DB 75 02 33 DB 48 8B 4C 24 40 48 85 C9 74 05 E8 ? ? ? ? 48 8B C3 48 83 C4 20 5B C3 CC CC 40 53` |
| equip core `(inv, item)` | `0x1428AB9C0` | `40 55 53 56 57 41 54 48 8B EC` |
| unequip (inventory vfunc `+0x60`) | `0x140C13B70` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 0F B6 F0 48 8B DA 48 8B F9 E8 ? ? ? ? 84 C0 75 10 48 8B 5C 24 30 48 8B 74 24 38 48 83 C4 20 5F C3 44 0F B6 CE 45 33 C0 48 8B D3 48 8B CF E8 ? ? ? ? 48 8B D3 48 8B CF E8 ? ? ? ? 48 8B 5C 24 30 B0 01 48 8B 74 24 38 48 83 C4 20 5F C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 18` |
| equip state replication / listeners | `0x140B8DF50` | `40 53 55 56 57 41 55 48 83 EC 30 41 0F B6 F0` |
| id intern `(registry, &out, guid*)` | `0x1423B3110` | none unique (call by address after checking a caller) |

Already elsewhere: `SetNotificationsEnabled` `0x140C06100`, `FindInPouch` `0x1428D5740`
(item_catalog.md §5, remote_appearance.md §14). Data: inventory vtable `0x14590B070` (`+0x30` AddItem
`0x140A8A7F0`, `+0x58` equip `0x140AD7E80`, `+0x60` unequip `0x140C13B70`, `+0x78` RemoveItem
`0x140ACE640`), id object vtable `0x145DE8E70`, item vtable `0x145AE5320` (base `0x145D73218`).

## 7. Follow-up after the in-game crash of the §4 recipe (2026-11-16)

**Observed:** with `LoadSavedInventory` skipped for the clone (and `SetNotificationsEnabled(cloneInv,0)`
after), the clone and its replica appeared, then about 0.3 s later, before any Wear: `c0000005` reading
`0xFFFFFFFFFFFFFFFF` at `0x1433105CD`. The local player had been dressed by Wear just before
(local notifications left off).

### 7.1 The crashing function [code]

`0x143310560` drains an allocator's **deferred-free list**. It swaps out the list head
(`xchg [rcx+8]`), then walks it: `next = *(block+0x10)`, block header at `(block|0xFFFF)-0x4D`, pool
`+0x3E`, and so on. It is in the same allocator family as the `0x14331762F` pop. A `next` of `-1` means a
block was **freed twice** (put on a deferred list twice), or written to after it was freed. The
fault shows up at drain time, not where the bad free happened, so the address does not point at
the culprit.

### 7.2 What InventoryLoad `0x140B72530` still does after the skipped call [code]

| step | reads / writes | instance ids? |
|---|---|---|
| `0x140B6FB10(inv, C+0x378 list, 0)` ×2 | **reads the shared `C`** (`+0x378` character-specific data: `0x141070DB0` via `0x1410C6C20`/`0x1410C62F0`). For each saved *type* it finds the item of that type in `inv` (`0x1428D9A00`), else builds a **new** item (`0x1412D35D0`, fresh id), adds it (`0x14287D170`, reason 8) and equips it (`0x1428AB860`). Then **default features** for empty slots `0x10..0x1F`: new item, AddItem, equip `0x1428AB9C0` + replicate `0x140B8DF50` + `0x140A89EF0` | fresh only |
| `0x1408CF1B0(inv+0x1B8, key)` loop | map `inv+0x1B8[key16] = u32` from the saved inventory's `+0x48` list (0x20-byte entries) | keys from `C`; values are plain u32. Not objects |
| `0x140C06100(inv,1)` | notifications **on** for the clone | — |
| `0x140A8A250(inv)` | runs only if the character-specific flag (`C+0x378` → `+0x48`) is 0. Then it fixes up the slot-`0x12` feature in pouch 9 (removes via pouch vfunc `+0x28`, or builds a new item with notifications **on** → mirrored into `C.myInventory`) and **writes the flag = 1 into the shared `C`** | fresh only; writes the shared `C` |

Earlier in InventoryLoad (not gated): template items (`0x140C2F950` → `CreateItemForAgent`, fresh ids)
and `0x140B74690` (character-specific items rebuilt from the `0x140CEF590` data, fresh ids, plus
`0x140A1D390`). **None of these intern a saved instance id.** `0x1412D3680` (the only "item from a saved
id") is reached on the creation path only through `0x140B74D10`. Its other callers are script/event
driven: pending rewards `0x140ACE730` via node `0x1412EB310`, and `0x140BF1910`. The 20 users of id→item
`0x1412F80A0` are request/message handlers (`param+0x30` = item id from a request:
`0x140B3C380`, `0x140B3CA40`, `0x140B3CCC0`, `0x140B3CED0`, `0x140B40D20`, `0x140BDEBC0`, `0x140BDFE20`,
`0x140EC31A0`, `0x140EC4980`, `0x140F61760`, `0x14105CE10`, `0x1414F76C0`, `0x1414F7930`), plus the
NPC-only re-equip `0x140B8A0A0` (inventory vfunc `+0x08`, `agent+0x514 == 1`). None of them is on
the creation path **[code for the list; "not reached at creation" inferred]**.

So, by static reading, the skip leaves no shared item object on the clone. **The double free was
not located statically.** What the half-measure still leaves in place, and could produce it:

1. **The clone still runs on the real player's `C`** for everything except the saved inventory.
   That covers `0x140B6FB10`/`0x140A8A250`, `0x140D15700` (components loaded from `C+0x3DC`, from
   `L+0x3D0` `+0xC8`, …), CreateClientAgent's loadout tables (`L+0x3D0`→`+0x98`→`+0x40`,
   `C+0x2A8`→`+0x40`), `0x1410DF4A0`, and every one of the ~69 agent→client→`L` accessors. It is
   also **written**: the `C+0x378` flag, profile bits, and any pouch sync while the clone's
   notifications are on (on from the end of InventoryLoad until our `SetNotificationsEnabled(…,0)`).
   The live `C.myInventory` now describes items that exist in the local inventory but not in the
   clone's. Code that walks `C` and resolves into the *clone's* inventory finds nothing. Code that
   resolves by id gets the **local** player's items (the id objects are still interned by the local
   player). Previously those lookups landed on the clone's own copies.
2. **The clone's persistence component still runs, on the real `L`.** `player_clone.cpp` lets it
   tick (it is registered). In state 3 it **deserializes the save file into the shared `L`**
   (`0x14105E740` + `SelectCurrent`, session_isolation.md §4), a few hundred ms after creation. That
   timing matches both crashes. Whether the deserialize frees `C` sub-objects that live agents still
   reference was not traced **[inferred risk; check with the log below]**.

Both go away only when the clone has **its own, fresh character data that nothing else reads, and
its persistence never runs**.

### 7.3 Recommended recipe: private fresh `L'` (new character), persistence parked

Option (1), hooking InventoryLoad onto the new-character path: rejected. It would only change
`0x140B72530`. With notifications forced on at entry, the template items would be mirrored into the
real `C.myInventory`, and all the other readers of `C` (7.2 point 1) remain.

Option (2) is the sound one. The two earlier "infinite loading" reports were both about clones made
while the world was still loading (states 8–10). Making clones only at state 11 removes that cause
**[inferred]**.

On the server thread, in `MakeAgent`, after `BuildClient` and **before** `RegisterConnection` (all
functions **[code]**):

```cpp
uintptr_t fpc = *(uintptr_t *)(fc + 0x08), Rpc = *(uintptr_t *)(R + 0x08);
*(int *)fpc = 0xC;                                   // 1. park: never reads/deserializes/stores
uintptr_t Lp = *(uintptr_t *)(fpc + 0x210);          //    fresh L' made by the persistence ctor
uintptr_t L  = *(uintptr_t *)(Rpc + 0x210);
// 2. a new default character in L' (L'+0x408 still 0, so its internal SelectCurrent does nothing)
int idx = AddNewCharacter(Lp);                       // 0x14103B4A0, returns the index (0)
auto Field = [](uintptr_t h) { return FieldAt(h - *(uint16_t *)h, *(uint16_t *)(h + 2)); }; // 0x141075CC0
uintptr_t list = Field(Lp + 0x3D8);                  // {C* data; u32 count}
uintptr_t Cn   = *(uintptr_t *)list + idx * 0x438;
uintptr_t P    = Field(Cn + 0x430);                  // profile
memcpy((void *)Field(P + 0x38), (void *)(L + 0x3F8), 16);   // gpid = the real one (L' is private)
*(uint8_t *)Field(P + 0x5C) = isMale;                // myIsMale (optional, ApplyLook sets the body)
*(uint8_t *)Field(P + 0x58) = 1;                     // myIsCustomized (skip the creator logic)
// P+0x54 myIsNewCharacter stays 1: CreatePlayerAgent clears it and runs the loadout (0x140CB7556..7583)
memcpy((void *)(Lp + 0x3F8), (void *)(L + 0x3F8), 16);
*(uint64_t *)(Lp + 0x408) = *(uint64_t *)(L + 0x408);
*(uint64_t *)(Lp + 0x410) = *(uint64_t *)(L + 0x410);
SelectCurrent(Lp);                                   // 0x14108C5A0 → L'+0x3E0 = Cn
// check: *(uintptr_t *)(Lp + 0x3E0) == Cn, else stop (never create the agent with a wild C)
// 3. do NOT write fpc+0x210 (no LinkToReal sharing); then RegisterConnection, CreateClientAgent,
//    InitClientAgent, AddClientAgentToWorld as today. No LoadSavedInventory hook needed.
```

What the clone then gets **[code]**: CreatePlayerAgent sees `myIsNewCharacter`, clears it and runs
the loadout `0x140B70050`, which turns notifications on. InventoryLoad then **skips the whole saved
block**: no saved inventory, no `C+0x378` pass, no `0x140A8A250`. Only template/loadout items
with fresh ids. Every write the game makes (pouch sync, profile bits, `C` flags, the closing path)
lands in `L'`, which nothing saves (parked component, plus the session no-save gate). Then call
`SetNotificationsEnabled(cloneInv, 0)` once, as before. That keeps events, quest counters and the
codex out of it. `Wear` on the clone needs nothing else.

Still to verify in game: that CreatePlayerAgent and the agent→client→`L` readers are happy with a
default `C'`. Fields not set above (skills, progression, world references) stay at their defaults
**[inferred]**.

### 7.4 Local inventory with notifications left off after Wear

Not a corruption source by the code. The game itself loads the whole inventory in that mode. With
the flag off, these are skipped: the pouch→`C` sync (add/move/equip/remove), the `0x140B86120`
notification block (event queue, quest item counters, codex/discovery, profile category bit), the
equip event (type `0x67`, `0x14098C3D0` into `world+0xC0`'s queue), and the equip listeners at `inv+0x218`.
Nothing is freed or ref-counted differently **[code]**. Consequences:
- Item pickups and equips no longer reach quests, codex or events for the rest of the session
  (gameplay, not memory).
- `C.myInventory` drifts from the live inventory. If the flag is turned on again later, moving or
  equipping an item made while it was off logs "not found" and sets `savedInv+0x32 |= 2` (harmless
  while the save gate is on).

Recommendation: restore the previous value after each local `Wear`, as item_catalog.md §4.3 shows, unless
nothing in the session should reach the save at all.

### 7.5 First in-game test

1. Log the clone's persistence state `*(int*)fpc` every tick (the current build, without the hook).
   If it goes 0→1→3→4 within about 0.5 s of creation, its deserialize into the real `L` happens in the
   crash window. Note that for the record.
2. Build with §7.3 (no `LoadSavedInventory` hook, no `LinkToReal` sharing). Log `idx`, `Cn`,
   `*(Lp+0x3E0)`, and `*(int*)fpc` after a few seconds (must stay `0xC`). Log
   `*(Rpc+0x210) != Lp`. Log the overlap check of §5 step 1: expect 0 shared id pointers.
3. Stand next to the clone for 30 s (no Wear): no crash. The clone shows the default character.
   Then ApplyLook (body + features), then Wear of an unowned hair on the clone.
4. With a clone present, run Wear and then TakeBack on the local player. Quit without saving, reload,
   and check the local inventory is unchanged.

### 7.6 Patterns added (unique in both executables, same VA)

| Function | VA | Pattern |
|---|---|---|
| reflected field accessor `(base, index)` | `0x141075CC0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA` |
| new-character loadout `(inv)` | `0x140B70050` | `4C 8B DC 49 89 5B 18 55 56 57 41 54 41 55 41 56 41 57 48 81 EC F0 00 00 00` |
| `InitClientAgent` (longer, still unique) | `0x14092AA10` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC F0 00 00 00 48 8B 81 88 00 00 00` |

`AddNewCharacter` `0x14103B4A0`, `SelectCurrent` `0x14108C5A0`, `FindByGpid` `0x141060410` and the
persistence functions: session_isolation.md §8.
