# Where new item instance ids come from (static analysis)

Same build and conventions as `clone_items.md` (`afop.exe`, image base `0x140000000`).
**[code]** = read in disassembly, **[inferred]** = deduced. Nothing run in game.

Question: do new items get instance ids from a per-character / per-profile / per-account counter
or from the gpid, so that a clone's character copy (same gpid) and the real character make
colliding ids? **No.** The generator is process-global and reads nothing from `L`, `C`, `P`, the
account block or the gpid.

## 1. The id generator `0x1432B0310(out16)` [code]

Every new-item path ends in it:

- `CreateItemForAgent 0x1414B1610(agent, info)`: no recipe → `0x1412D35D0(factory, info)`; with a
  recipe → `0x141570350`, which builds its pieces with `0x1412D35D0` too (`0x141570409`,
  `0x14157063C`).
- `0x1412D35D0` (plain item create): `0x1432B0310(&id)` → intern `0x1423BF0C0(mgr, &obj, &id)` →
  `new(0x170)` → item ctor `0x1420307C0`. `MakeItemInfo 0x1412976E0` only fills
  `{+0 type, +8 src, +0xC 1.0f, rest 0}`. It has no id field, so nothing from the caller reaches the id.
- Other fresh-id users: `0x1412D3572`, `0x1412D39A3` (extra parts in the saved-item loader
  `0x1412D3680`), `0x1412D5030`, about 200 more call sites across the game.

```
0x1432B0310(uint32 id[4]):
  id[0] = _time32(0)                      // call 0x1453659A4(0)
  id[1] = *(u32*)0x149A832BC               // process constant, written once at start-up (0x1400305C7, from 0x1431A92C0)
  id[2] = xorshift128()                    // 0x14324A7B0: per-thread state (TLS slot, +0x518, via 0x1432863E0)
  id[3] = InterlockedIncrement(0x149A831C0) // process-wide counter (lock xadd at 0x1432B0341)
```

The counter `0x149A831C0` is shared by the 4 GUID generators of the game (`0x1432B0310`,
`0x1432BEA1C`, `0x1433003FE`, `0x14330EF9A`). Nothing in it is per character, per profile, per
account or per gpid.

The logged high qword matches this layout. `0001104c29b281f3` = bytes 8..15 =
`{id[2] = 0x29B281F3 (random), id[3] = 0x0001104C (counter, about 69.7k ids made so far)}`.

**Consequence [code]:** two items made in the same process never get the same id (the counter is
atomic and only goes up). That holds whatever character data their agents use. Items made for
the real player and for clones cannot collide. The clone's XOR re-key
(`k0 = 0x415641544152504D`, `k1 = client|1`) only touches ids loaded from the save. A re-keyed id
could only equal a fresh one by a 1-in-2^128 chance.

## 2. Is there a counter to bump in C / L / account? [code]

No. `0x1432B0310` takes only its output pointer and reads only globals and TLS. There is no field
in `C` (`0x438` B), `L` (`0x418` B), `P` or `Field(L+0x3D0)` to bump, and no prefix to change.

## 3. gpid on the server player path

- The gpid value on the clone is **not new**. `FillCreateInfo` already copies the real client's
  `+0x348` gpid into the clone's create info (`ci+0x38` → `client+0x348`). `CreatePlayerAgent
  0x140CB70D0` takes the gpid only through that argument (`[rbp+0x3F0]`). It passes it to the 0xCE0
  component ctor `0x140C54FC0` (`agent+?`), to the 0x120 ctor `0x1408B1710` (stored at
  `agent+0x6E0`) and stores it at `+0x30` of a 0x50-byte object. It reads character data from
  `*(conn+0x210)+0x3E0` directly, not by gpid. **[code]**
- Net routing does not use the gpid. `RegisterConnection 0x140E163E0` keys the entry by the
  persistence component pointer. Ownership `0x140E3E210(net, &agentGuid, conn)` keys it by the agent
  GUID. **[code]**
- `FindByGpid 0x141060410` has 12 callers (`0x14099B324` persistence state 3, `0x140E7F8A4`,
  `0x141035232`, `0x141035D88`, `0x14105F442`, `0x141078A1D`, `0x14108026E`/`0x14108038C`,
  `0x14108C5E3` SelectCurrent, `0x1412FF5C1`/`5CB`/`62F`, `0x14154621A`, `0x14154E13D`,
  `0x1453E581A`). Every one that was read looks up `L+0x3F8` or a `P+0x38` **inside the same `L`**.
  **[code for 0x140E7F8A4, 0x1412FF5C1.., 0x14154E13D; others inferred]**
- So a distinct gpid in the copy (`L'+0x3F8` **and** `P'+0x38` changed together, before
  `AddCharacterCopy`'s SelectCurrent, or followed by `SelectCurrent(L')`) would stay
  self-consistent. The only cross-object reader, persistence state 3 (`pc+0x14` from
  `client+0x348`), is parked at 0xC. It is **safe but pointless** for the item ids
  **[inferred]**. Do not change `client+0x348`: that is the agent's own gpid (components above),
  and the clones always had the real one.

## 4. So what makes the real player's new items vanish? (not settled statically)

- **Not ids.** The outfit pieces our `ApplyLook` gives the local player go through `SetOverride`
  (`S+0x60` entries hold item **type** GUIDs). They use no instance ids at all. If outfits fail too,
  the cause is on the display side and is not a collision. **[code for SetOverride; that outfits fail
  is from the report]**
- The override callback `0x143799CB0` and the feature display both draw from the client's view of
  the **local inventory** (equipped item per visual slot, `0x1428D9D10`). Whatever breaks both
  breaks that view, or the local client agent itself. The next candidates come from what is new in
  this build: the clone now runs the **existing-character** load on a full copy (saved inventory,
  `C+0x378` pass, `0x140D161B0` with the copied account block, `0x140A8A250`).
  1. GUIDs in `C'` that were **not** re-keyed but name item instances: saved-record `+0x54`/`+0x60`,
     `P.myCurrentWeaponInfo` (`+0x7C`), quick-wheel/holster data (clone_character.md §6 residual
     risks). The server registry still holds those ids for the **real** player's items. Any lookup by
     them on the clone's load or replication resolves the real player's item objects. This is the
     old shared-object bug, smaller. **[inferred]**
  2. The client item registry REG (`0x1438DC890(0x141D76250())`) is one map keyed by instance id,
     and FindOrCreate `0x1444270E0` interns through the same `0x1423BF0C0` as the server. Whether
     server and client share the registry object in this in-process session is still open
     (clone_items.md §3) **[open]**.
- Test to tell these apart, from the log alone: after the real player's `Wear`, on the server thread
  log the new item's id (`*(item+0x10)+0x18`). Check that it sits only in the real inventory
  (`inv+0xA8+slot*8` → `+0x18`). Run the clone_items.md §5 step 1 overlap check (local vs. clone
  slots and pouches 9/13). Also log every 16-byte value in `C'` that equals a record id of `C`
  **before** the re-key: for that, walk `I+0x70` records `+0x54`/`+0x60` and `P'+0x7C`.
  - Any shared id object → candidate 1: extend the re-key to those fields, using the same
    old→new map.
  - No overlap → the cause is client-side: log the local client agent `0x1435A16B0()` before and
    after the clone is made.
