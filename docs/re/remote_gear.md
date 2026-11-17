# Gear on a remote player's character (clone replica): crash analysis and safe recipes

Static analysis of `afop.exe` / `afop_dump.exe` (image base `0x140000000`), same conventions as
`gear_assembly.md` and `remote_appearance.md`. **[code]** = read in decompiled or disassembled code,
**[inferred]** = deduced. Nothing here was run in game. Every pattern in §7 has exactly one hit in the
first executable section of **both** executables, at the same VA.

Names used below:

```
A    = server agent (local player or clone)         inv  = *(A+0x210)  server inventory, vtable 0x14590B070
R    = client agent of the clone (remote replica)   rinv = *(R+0x210)  = remoteExt+0x33D8, vtable 0x14633FE08
role = *(u32*)(clientAgent+0x510): 0 local player, 2 replica of a remote player (coop.md §3)
REG  = client item registry (global, keyed by item instance GUID): 0x1438DC890(0x141D76250())
```

## 0. Summary

- **A remote replica keeps only the items it wears.** When the replica receives "unequipped" for a
  gear or tool item, its handler **queues that client item and every part for hard deletion** and
  empties its part list on the spot. The next tick of the client item manager runs `delete` on them,
  whatever still points at them (§2) **[code]**. The local player's own client agent (role 0) never
  takes this branch. That is the code difference between "works on the local player" and "breaks on
  a clone".
- **The earlier freeze (clone sharing the real player's data) is explained by this [code + inferred].**
  REG is one map for the whole client, keyed by instance GUID. With the same item ids, the clone
  replica's handler looked up the **local player's** client torso. It deleted that torso and its
  parts, which were still in the local client inventory and still dressed.
- **The current crash (own character data, fresh ids) is not proven statically.** What our sequence
  sends that the game never sends to a role-2 replica: `RemoveItem`/`AddItem` with reason `0x17` are
  **replicated** (messages `0x1499A20D8` "removed" and `0x1499A2018` "added"). The replica then runs
  pouch add/remove code on an object whose design keeps no pouch contents: the role-2 branches in
  the equip and unequip cores bypass the pouch lookup. The game's own "modify a worn piece" path
  (crafting, `0x14290EE50`) uses reason `0x3D`, which is **not replicated**. So remote observers only
  get "unequip old" + "equip new" (§3) **[code]**. A null call about 0.8 s later on a worker thread
  fits a use-after-free of a deleted client item or part: a stale pouch entry, or a dressed graph
  that finishes loading after its part was deleted **[inferred]**.
- **Recipes, safest first (§5):**
  1. **Client only, no item lifecycle:** set the replica's worn item's visual override (the base's
     gear graph strings) and re-dress the slot. Nothing goes to the server and nothing is deleted.
     It shows one graph per slot (no parts, no camo).
  2. **Server, using the game's own crafting-modify sequence on the clone:** unequip old, then
     `ReplaceItem(inv, old, new, 1, ctx reason 0x3D)` (inv vfunc `+0x50` = `0x140BDE570`: a pouch
     swap, no capacity check, no message), then equip new. The replica sees exactly what coop
     observers see when a player modifies worn gear. The look includes parts and camo.
  3. Same as today, with reason `0x3D` for both `RemoveItem` and `AddItem` (no "removed"/"added"
     messages to the replica).
  4. The transmog block `S+0x68` re-skins only if the target base type has a graph-object mapping
     (`type+0x220`). A data check decides (§5.4).
- **Update after the feature crash (§8):** adding and equipping a feature (no removal, no unequip)
  on a clone also corrupts the heap. The one inventory step common to both crashes is the
  **replicated "item added" (`0x1499A2018`, reason `0x17`) on a role-2 replica**. The role-2 delete
  of §2 is not involved for features. Rule for clones: **never use a replicated reason**. Add with
  `0x0B` (the new-character loadout reason, which the game itself never replicates), remove or
  replace with `0x3D`, and let the equip message carry the item to the replica.

## 1. The replica inventory (`rinv`, ctor `0x143D3E640`) [code]

The ctor (shared base `0x142854E30`) registers seven replication handlers on `*(R+0x7A8)` with
`0x142A7BB40(repl, meta+0xD4, handler, repl+0xA0, repl+0xB0)`. Six go through VMProtect thunks
`0x143D65D08 + 0xC*k` (`mov rax,[rcx]; jmp [rax+off]`), i.e. through `rinv`'s vtable:

| meta | server sender | replica handler | what it does on the replica |
|---|---|---|---|
| `0x1499A2018` item added | `0x140B86120` (AddItem finalize) | vt `+0x100` = `0x143E14480` | `FindOrCreateItem(REG, msg+0x30)` (`0x1444270E0`), add by route `msg+0x1A8` (vt `+0x30/+0x38/+0x40/+0x48`), `msg+0x1C0` → auto-equip `0x143E6CDE0` |
| `0x1499A2248` equip state | `0x140B8DF50` (equip/unequip), `0x140B3CED0` | **`0x143E17120`** (direct) | see §2 |
| `0x1499A20D8` item removed | `0x140B96110(…, 1, ctx)` from `RemoveItem 0x140ACE640` | vt `+0x108` = `0x143E16C90` | look up id `msg+0x50` in REG, vt `+0x80` = `0x1428C46F0` → pouch remove `0x142939150` |
| `0x1499A21D0` item moved/dropped | `0x140B96110(…, 0, ctx)` | vt `+0x110` = `0x143E1B4F0` | id `msg+0x30`, vt `+0x70` = `0x143E68C60` → `0x1429390C0` |
| `0x1499A22F0` | `0x1409FC7E0`, `0x140A1A8F0` | vt `+0x118` = `0x143E1C210` | id `+0x50`, vt `+0x90`/`+0x88` |
| `0x1499A2360` | `0x140C113B0` (inv vt `+0x88`) | vt `+0x120` = `0x143E1AA90` | id `+0x50`, vt `+0x88` |
| `0x1499A23E8` item replaced | `0x140BDE570` (ReplaceItem, inv vt `+0x50`) | vt `+0x128` = `0x143E1BB20` | old id `+0x130`, `FindOrCreateItem(msg+0x30)`, vt `+0x50` = `0x14293B510` |

All messages are created with `0x142A7BD90(repl, meta)` and queued with `0x142A7C5D0(repl, &repl+0x2F8, msg)`.
**Every one is gated by the context reason**: `0x140C0A8C0(inv, ctx)` (remove/move/replace) and an
inline copy in `0x140B86120` (add). The reasons that are **not replicated** are
`0x00, 0x08, 0x0B, 0x0D, 0x0E, 0x30, 0x36, 0x37, 0x3A, 0x3D, 0x46` (`0x08` inventory load, `0x0B`
new-character loadout, `0x3D` crafting modify). `0x17` (script add, what `WearGearBase` uses) **is**
replicated **[code: jump table at `0x140B86530/0x140B86538` and `0x140C0A8C0`]**. The equip-state
message (`0x140B8DF50`) has no reason gate; it is sent whenever its last argument is 1.

## 2. What the replica does on "unequip" (`0x143E17120`) [code]

```
if (msg+0x188 == 0) { item = REG lookup(msg+0x150); 0x14446B0E0(item,0); return; }
item = FindOrCreateItem(REG, msg+0x30)          // existing client item, or a new 0x1C8 one built from the description
if (msg+0x170) { rinv->vt+0x58(rinv, item) /* equip 0x143DC2A00 */; rinv+0x220 = 0; }
else             rinv->vt+0x60(rinv, item, 1)   // unequip 0x143E83200 -> 0x142964420
0x14446AFC0(item, 0)                             // item+0x170 = 0 (+ parts)
if (R+0x510 == 2 && !msg+0x170 && (no mount comp || kind != 4 || mount+0x34 == -1)) {
    if (type+0x128 == 2 /*tool*/ || type+0x128 == 1 /*gear*/) {
        for p in item+0x40: 0x1422057B0(REG, p)  // queue part for deletion
        0x14210E520(item)                        // release the part refs, count = 0
    }
    if (!0x142444CF0(type)) 0x1422057B0(REG, item+0x10)   // queue the item itself
}
```

- `0x1422057B0(REG, idobj*)` → `0x142205810`: sets `item+0x18 = 1` ("pending deletion"), recurses
  into the parts, and appends the item to `REG+0x38/+0x40`.
- `0x14441A980` (client item manager tick) first calls `0x142367E60` → `0x142367EA0`. That function
  runs **`item->vfunc0(item, 1)` (deleting destructor) on every queued item**, with no refcount check.
  The destructor `0x1443ACFE0` → `0x142044A20` clears `idobj+0x28` and deletes `item+0x148`.
- `FindOrCreateItem` on an id whose item is pending deletion (`0x14244B480` = `item+0x18`) **returns
  that dying item** and defers the description to `REG+0x58`. The tick then recreates the item after
  the delete. A caller that keeps the returned pointer across the tick ends up holding freed memory.
- The equip and unequip cores (`0x1428AB9C0` / `0x142964420`) take the pouch straight from
  `type+0x12C` when `role == 2`; they do not look the item up in a pouch. The game's remote replica
  is built to hold equipped items only.
- Dressing on the replica: agent vfunc `+0x240` = `0x1437383F0` (applies `S+0x60/S+0x68` to each part
  with `0x1436F5360`, then `Dress(*(R+0xA88), item, 0)`), and vfunc `+0x248` = `0x143823380` (undress
  the slot). Pouch listener `0x1437BEFE0` calls `+0x248` then `+0x240` on equip and **does nothing on
  unequip**. A gear slot that is unequipped without a replacement keeps its graphs until something
  re-dresses it, while its parts are deleted at the next tick **[code for the calls; who registers
  `0x1437BEFE0` was not found statically]**.

## 3. What the game sends when a player changes worn gear [code]

- Equip of a different item in the same slot (`0x1428AB9C0`): inv vt `+0x60(inv, old, 1)` (unequip
  message for old), then slot set, then the equip message for new. The old item **stays in the server
  inventory** (no "removed").
- Crafting modify of a worn piece (`0x14290EE50`): unequip old (`+0x60`, 1). Then ReplaceItem
  vt `+0x50(inv, old, new, 1, ctx 0x3D)`: no "replaced" message, since `0x3D` is not replicated. Then
  equip new (`+0x58`, 1). Observers get **unequip old + equip new (full description with parts)**.
- `WearGearBase` today (reason `0x17`): unequip old, **"removed" old**, **"added" new**, equip new.
  The two middle messages are the ones a role-2 replica never gets from the game's own gear changes.

## 4. Diagnosis (Q1)

Most likely, in order:
1. **The extra add/remove messages on a role-2 replica** (§3), together with the role-2 hard
   delete. The replica puts the old and new items in its pouches through code the game never runs
   for a remote player. Then the unequip handler deletes the old item at the next tick while
   something else (pouch entry, dressed graph, the `+0x1C0` auto-equip/HUD path of "item added")
   still uses it **[inferred]**.
2. **The old slot still dressed while its parts are deleted.** If the new item's equip on the replica
   is refused or delayed, the slot is never re-dressed. The deleted parts' graphs then finish
   streaming on a worker thread (around 0.8 s) **[inferred]**.
3. Excluded by reading: a client item built without parts. `FindOrCreateItem` builds the parts
   recursively from `desc+0x38` (count `+0x40`), as for weapons **[code]**. The parts reach the client
   when they are in the description that `0x142BBCBC0` / `0x142030B00` builds from the server item
   **[the server-side description builder was not re-read]**.

## 5. Recipes (Q2), safest first

### 5.1 Client only: visual override on the replica's worn item (no server change)

Client game thread (where the replica's replication handlers and `0x143799CB0` run; e.g. the same tick
that calls `ShowWeapon`). Per slot `eq < 0x10`:

```cpp
uintptr_t rinv = *(uintptr_t*)(R + 0x210), D = *(uintptr_t*)(R + 0xA88);
uintptr_t h = *(uintptr_t*)(rinv + 0xA8 + eq * 8);
uintptr_t item = h ? *(uintptr_t*)(h + 0x28) : 0;          // the clone's worn client item
if (!item || *(uint8_t*)(item + 0x18)) return;              // nothing worn / pending deletion: retry later
uintptr_t base = FindType(*(realm+0x218), baseGuid);        // 0x1423C0630
SSO* male = base + 0x200, *female = base + 0x1F0;           // myGearGraphFilenames; copy the non-empty one into an empty one
ClearSlot(D, &eq);                                          // 0x143823300
SetVisualOverride(item, male, female, (SSO*)0x149A8CC78);   // 0x14445B510: item+0x190 = male (body 1), +0x180 = female (body 0), +0x1A0 = ""
Dress(D, item, 0);                                          // 0x143737D40: both strings set -> draws them, skips the parts
// undo: ResetVisualOverride(item) 0x144452A50; ClearSlot; Dress
```
- Dress draws the override only when **both** `+0x180` and `+0x190` are non-empty (gear_assembly §3).
- **Reverts:** `0x1437383F0` (re-dress after an equip in that slot, a slot-visibility change, or an
  `S+0x60` change) calls `0x1436F5360`. That function resets the override (`0x144452A50`) when
  `S+0x60` has no entry for the slot. Poll every ~250 ms: worn item pointer changed, or
  `*(u8*)(item+0x180+0xF) ... empty` → re-apply. Do not also send `S+0x60` for the same slot.
- Limits: one graph per body (no parts, camo or tint). Bases whose look is only in `type+0x220`
  have empty strings. Check them in the catalog (`item_catalog.md` §3 prints `+0x200/+0x1F0`).
- On the wire: `{u8 eq, guid base}` per slot. Nothing for the server.

### 5.2 Server: crafting-modify sequence on the clone (full look, native message pattern)

Server thread (realm 3), clone only, notifications off as today:

```cpp
auto vt = *(void***)inv;
uintptr_t old = equipped item of eq (as now);  uintptr_t neu = BuildAssembled(...) (as now);
alignas(16) uint8_t ctx[0x80] = {}; int reason = 0x3D;   // CraftingModify: not replicated (§1)
AddCtxInit(ctx, &reason);                                // 0x141B61BF0
((char(*)(uintptr_t,uintptr_t,uint8_t))vt[0x60/8])(inv, old, 1);                        // unequip 0x140C13B70
char ok = ((char(*)(uintptr_t,uintptr_t,uintptr_t,uint8_t,void*))vt[0x50/8])(inv, old, neu, 1, ctx); // ReplaceItem 0x140BDE570
((char(*)(uintptr_t,uintptr_t,uint8_t))vt[0x58/8])(inv, ok ? neu : old, 1);             // equip 0x140AD7E80
```
- `ReplaceItem` → `0x14293B510`: both items must be in the same pouch (`type+0x12C`, true for two
  assembled items of a slot), then `0x1428F8BE0(inv, old, ctx, 1)`, then the pouch vt `+0x38` swap.
  **No capacity check, no AddItem finalize** **[code]**.
- `old` leaves the pouch; nothing frees it (small leak, as in the crafting path, which hands it back
  to its caller). On the replica it is deleted by the native unequip branch (§2).
- Messages to the replica: **unequip(old)** + **equip(new description with parts)**. That is the same
  pair coop observers get when a player modifies a worn piece **[code]**.
- On the wire: `{u8 eq, u8 n, guid parts[n]}` (base first), as in gear_assembly §5.

### 5.3 Server: today's recipe with non-replicated reasons

Same as `WearGearBase`, with `RemoveItem` ctx reason `0x3D` and `AddItem` ctx reason `0x0B` (the
loadout's own AddItem reason, `0x140B70050`). The replica then gets only unequip(old) + equip(new)
**[code for the gate]**. This is less native than 5.2 only in that the game never removes and adds
worn gear in one step.

### 5.4 Transmog block `S+0x68` (per part, server-side state, no item change)

Key = 16-byte part category of the **worn part** (`partType+0xE8`). Value: `+0x30` target type GUID,
`+0x50` material GUID (`R+0x4D8` table), `+0x70` variant. The client applies it per part in
`0x1436F5360`: `0x143784310(*(S+0x230)+0x20, type+0xE8)` → `0x1436F52C0` → `0x14445C450`. That stores
the target in `part+0x178` **only if the target has `type+0x220` or is kind 10**. The part graph
(`0x14442AF60`) uses only that mapping, never the target's `+0x1F0/+0x200` strings **[code]**. So it
works for a base exactly when `baseType+0x220 != 0`. Log that once for the gear bases. Still no new
parts: each worn part is re-skinned in place.

### 5.5 Not recommended

- Calling the replica's equip handler `0x143E17120` with a self-built description (as for weapons):
  it goes through the role-2 equip/unequip cores and the delete branch, and the server's next message
  for that slot fights it.
- Lifting the per-slot capacity and never removing: the old item stays equipped in the server
  inventory's view of other slots and the game never does this.

## 6. First in-game test

1. **5.1 first** (client only, zero server change). Clone wears its default torso. Log `item`,
   `type+0xC8` of the worn item, `base+0x200/+0x1F0` strings, then apply. Expect: the clone's torso
   changes within a frame, no crash for 60 s. Then make the server re-equip something on the clone
   (or toggle a slot-visibility option) and check that the poll re-applies.
2. **5.2** on the clone, one slot (torso), one base. Log the return of `ReplaceItem` and, on the client,
   the replica's worn item pointer before/after (`*(rinv+0xA8+eq*8)+0x28`) and its part count. Expect:
   unequip + equip only (hook-free check: no new entry in the replica's gear pouch
   `*(rinv+0x28+13*8)` count), clone's torso shows the base, no crash for 60 s. Repeat 5 times with
   different bases (each repeat deletes the previous client item through the native branch).
3. If 2 still crashes: 5.3 is pointless (same messages); the native delete branch itself is the
   problem in our setup. Keep 5.1.

## 8. Features (kind 11) on a clone: what the replica does, and a safe recipe

**In game:** `Wear()` on a clone (CreateItemForAgent + AddItem reason `0x17` + equip, no removal)
leads to heap corruption 10–150 ms later (`afop.exe+0x331081F`, free-list write). Weapons through
`OnWeaponState` and `S+0x60` overrides are fine.

### 8.1 Messages the replica gets for one `Wear()` [code]

1. `0x1499A2018` **item added** (reason `0x17` is replicated): `0x143E14480` →
   `FindOrCreateItem(REG, msg+0x30)` (new 0x1C8 client item, registered in REG). Then the add route
   (`msg+0x1A8`; default vt `+0x30` = `0x143D848A0` → shared add `0x14287D0B0` → capacity check
   `0x14287D170` → pouch vt `+0x20`), then the **local HUD's** "new item" counter
   `0x1435EFB10(0x1438DD160(0x1435A4B30()), type, 1)`. Then `msg+0x1C0` auto-equip
   (`0x143E6CDE0`, which returns at once unless `R+0xCE9` isLocal), then signal `rinv+0x210`
   (`0x1404267C0`).
2. `0x1499A2248` **equip** (never gated): `0x143E17120` → `FindOrCreateItem` (finds the item from 1)
   → vt `+0x58` = `0x143DC2A00`:
   - core `0x1428AB9C0`. Role 2 takes the pouch from `type+0x12C` and does no pouch lookup. It
     unequips the replica's previous feature in that slot (vt `+0x60`, no delete: the delete branch
     is in the message handler and runs only on an unequip message), then sets `rinv+0xA8[slot]`
     and calls pouch vt `+0x48`.
   - **Then, if the item's type GUID is in the realm table `*(realm+0x448)+0x58`** (0x20-byte entries
     `{guid key; guid linked}`), it finds the linked feature in the **local player's** client
     inventory (`0x1435A16B0()` = local client agent, `+0x210`, pouch 9, `0x1428D5740`) and
     **equips that local item into the replica's inventory** (`rinv->vt+0x58(rinv, localItem, 0)`).
     One client item then sits in two inventories' slot handles and pouch state **[code]**.
   - `0x1436F4C20(custComp, 0)`: re-dresses slots `0x12` (hair) and `0x1B` on the replica's
     dresser. It dresses the **local player's** pouch-9 item of the linked type into the replica's
     slot `0x1B` **[code]**.
   - Equip listeners `0x143E4D440`: only when isLocal.

The replica's pouches are the plain client classes made by `rinv` vt `+0xB0` = `0x143DBD160`
(0x50-byte objects; pouch 9 vtable `0x14590F3C0`, add `0x1420EC600`). They have **no save-sync**
(the server pouch classes' `0x140A8AA60` path is not there) **[code]**, so that mechanism is ruled out.

### 8.2 Diagnosis

- The game's own feature equips never send step 1 to a replica. Features come from the
  new-character loadout (reason `0x0B`) or the saved inventory load (`0x08`), and neither is
  replicated. Observers learn a remote player's features only from equip messages. Step 1 is the
  one piece of our sequence the game never runs on a role-2 replica, and it is also in the gear
  sequence. **Prime suspect: the "item added" path on a role-2 replica** (pouch add with capacity
  bookkeeping on an inventory the game keeps empty, the local HUD notified with a foreign item,
  signal `rinv+0x210` that the replica ctor leaves zeroed) **[inferred: the corrupting write was not
  located]**.
- Second suspect: the realm `+0x448` branch, which equips a **local player's** client item into
  the replica inventory. It is native code, so a coop observer would run it too. It becomes
  dangerous when the same client item is later unequipped or freed on one side **[code for the
  branch; harm inferred]**. Only feature types listed in that table go through it (hair-like pairs
  with slot `0x1B`).

### 8.3 Safe recipes for features (and the same rule for gear)

**F1. Server, native loadout pattern (recommended first):** exactly today's `Wear()` on the clone,
with the AddItem context reason **`0x0B`** instead of `0x17`:

```cpp
int reason = 0x0B;                      // loadout: not replicated (0x140C0A8C0 table / 0x140B86530)
AddCtxInit(ctx, &reason);               // 0x141B61BF0
if (AddItem(inv, item, ctx))            // 0x140A8A7F0: no "item added" message reaches the replica
    equip(inv, item, 1);                // inv vt +0x58: equip message with the full description
```
The replica then builds the client item from the equip message's description and equips it through
the role-2 core. That is how observers get a remote player's loadout. Keep notifications off. For
gear use §5.2 (ReplaceItem, `0x3D`) or §5.3 (`0x3D` remove, `0x0B` add).

**F2. Client only (no server item at all), when F1 still crashes:** build a client item from a
description, as the weapon path does (`weapons.cpp` `FillDesc`: vtable `0x1458DCEC0`, unique
instance GUID at `+0x80` derived from the player id, type GUID at `+0x90`, no parts for a
feature). Then dress it on the replica:

```cpp
uintptr_t reg  = 0x1438DC890(0x141D76250());          // REG, client thread
uintptr_t item = FindOrCreateItem(reg, desc);         // 0x1444270E0; stays alive in REG (never queued)
uint32_t slot  = *(uint32_t*)(*(uintptr_t*)(item + 8) + 0x130);   // 0x10..0x1F for features
uintptr_t D    = *(uintptr_t*)(R + 0xA88);
ClearSlot(D, &slot);                                  // 0x143823300
Dress(D, item, 0);                                    // 0x143737D40
```
Nothing touches `rinv`, so neither the pouch path nor the `+0x448` branch runs. Re-apply after
anything re-dresses that slot: an equip message for it, or `0x1436F4C20` for slots `0x12/0x1B` after
any replica equip. Poll every ~250 ms and compare the dresser's slot entry type
`*(D + slot*0x28 + 0xC0 + 0x10)` with the item type **[the slot-entry layout is read from
`0x1437C1EE0`; treat it as a hint]**. Gear can use the same path with a description that has parts
(base first). That keeps parts and camo, unlike §5.1.

### 8.4 First test (features)

1. F1 with hair (slot `0x12`) on a clone, reason `0x0B`. Expect: no crash for 60 s and the clone's
   hair changes. Log the AddItem return and, client side, `*(rinv+0xA8+0x12*8)` and the replica's
   pouch-9 count `*(u32*)(*(rinv+0x28+9*8)+0x10)`. Expect the count **unchanged** (no "added"
   reached the replica).
2. If it crashes: repeat with a tattoo slot that is not hair (no `+0x448` pair, no `0x1436F4C20`). If
   that one works, the `+0x448` cross-inventory branch is the culprit. Use F2 for hair.
3. If F1 is clean, switch gear to §5.2 and run §6 step 2.

## 7. Patterns (unique in both `afop.exe` and `afop_dump.exe`, same VA)

| Function | VA | Pattern |
|---|---|---|
| replica inventory ctor | `0x143D3E640` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D 6C 24 80 48 81 EC 80 01 00 00 48 8B F9 E8 ? ? ? ? 45 33 FF 48 8D 05 91` (ends in a RIP displacement: re-make after an update) |
| **server ReplaceItem** `(inv, old, new, u8, ctx)` (inv vt `+0x50`) | `0x140BDE570` | `48 89 6C 24 18 48 89 74 24 20 41 54 41 56 41 57 48 83 EC 40 4C 8B A4 24` |
| replace core `(inv, old, new, u8, ctx)` | `0x14293B510` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 41 57 48 81 EC` |
| replicate gate `(inv, ctx)` | `0x140C0A8C0` | `48 63 42 58 83 F8 46 77 1E 48 8D 15` |
| crafting modify `(…)` | `0x14290EE50` | `4C 89 4C 24 20 4C 89 44 24 18 48 89 54 24 10 48 89 4C 24 08 55 53 57 41 54 41 57 48` |
| client item manager tick `(REG)` | `0x14441A980` | `41 54 41 55 41 56 41 57 48 83 EC 48 4C 8B F9 E8 ? ? ? ? 4D 8B` |
| REG: delete queued items `(REG)` | `0x142367EA0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 59 38 48 8B F1 8B 41` |
| REG: queue item + parts for deletion `(REG, item)` | `0x142205810` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 5A 40 48 8B EA 8B 42 48 48 8B F1 48` |
| REG: queue a list `(REG, list*)` | `0x1422058A0` | `40 57 41 57 48 83 EC 28 83 7A 08 00` |
| client: dress equipped item (agent vt `+0x240`) | `0x1437383F0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 48 8B D3 48 8B CF 48 8B 5C 24 30 48 83 C4 20 5F E9 ? ? ? ? CC CC CC CC CC CC 48 89 6C 24 18 48` |
| client: apply S+0x60/S+0x68 to an item `(custComp, item)` | `0x1436F5360` | `48 89 5C 24 08 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B FA 48 8B E9 ? ? ? ? 48 81` |
| replica inventory: pouch factory (vt `+0xB0`) | `0x143DBD160` | (VMProtect-adjacent, read only; call through the vtable) |
| client: pouch equip listener `(?, item, u8)` | `0x1437BEFE0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 41 0F B6 F0 48 8B CA 48` |

The replica handlers `0x143E17120`, `0x143E14480`, the thunks at `0x143D65D08…`, and `0x1422057B0`
start with a VMProtect `E9` stub. Their addresses are given for reading only, with no pattern
(nothing here needs to call them). The server unequip `0x140C13B70` (inv vt `+0x60`) has no short
unique pattern; call it through the vtable. Already in other docs: `SetVisualOverride 0x14445B510`,
`ResetVisualOverride 0x144452A50`, `ClearSlot 0x143823300`, `Dress 0x143737D40`
(gear_assembly §8), `AddCtxInit 0x141B61BF0`, `RemoveItem 0x140ACE640`, `AddItem 0x140A8A7F0`
(item_catalog §5).
