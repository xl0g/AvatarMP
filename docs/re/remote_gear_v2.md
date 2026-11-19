# Gear and features on a remote player's replica, v2: the creation snapshot

Static analysis of `afop.exe` / `afop_dump.exe` (image base `0x140000000`), same conventions as
`remote_gear.md` and `remote_appearance.md`. **[code]** = read in decompiled code, **[inferred]** =
deduced. Nothing here was run in game. Names as in `remote_gear.md` (`A` server agent, `inv =
*(A+0x210)`, `R` client replica, `rinv = *(R+0x210)`, `REG` client item registry).

## 0. Summary

- **A replica gets its worn items from the create message, once.** When an agent enters a client's
  relevance set, the server builds the agent's create message (`0x141D85C50`). That function calls
  `0x1428D43E0(*(A+0x210), msg+0x2A8)`, which writes **one 0x100-byte entry for every equipped item**
  (gear, features, anything whose pouch `type+0x12C < 0x10`), with the full item description and its
  parts. The client builds the replica (`0x143708460`) and hands that list to
  `rinv->vt+0xC8` = `0x143E16E00`. That function makes each client item (`FindOrCreateItem`), applies the
  `S+0x60/S+0x68` overrides to it and its parts, and equips it with `0x1428AB860`. `0x1428AB860`
  sends no message, does no pouch add for a role-2 replica, and calls agent vfunc `+0x240`, which
  dresses the item **[code]**. This is how a coop observer sees a partner's saved gear: the save load
  equips with `0x1428AB860` and replicates nothing.
- **Later changes come only as per-change messages** (equip state `0x1499A2248`, etc.,
  `remote_gear.md` §1). They are queued on the agent's replicator. A message for an agent that has
  no replica on the client is lost. The creation snapshot does not replay it **[inferred, see §2.3]**.
- **Why the 0x0B items made "before the replica exists" do not show:** `MakeAgent` runs
  CreatePlayerAgent → InitClientAgent → **AddClientAgentToWorld** in one call. The look is applied
  ≥ 500 ms later (3 s for later characters, `player_clone.cpp` ~1325). By then the server's relevance
  pass (`0x140929510`, every server tick) has **already built the create message** from an inventory
  that holds only the loadout's default features (the copy's inventory was emptied). The client's
  "no replica yet" check (`gReplicaOfPlayer`) only says that the client has not finished building
  the replica. It does not say that the snapshot has not been taken. The equip messages of our Wear
  fall into the gap between snapshot and replica and are lost **[code for the snapshot and the
  order; loss inferred]**.
- **Recommended (native, no replicated item lifecycle at all):** put the items on the server clone
  **after CreatePlayerAgent/InitClientAgent and before AddClientAgentToWorld** (§3.1). The agent is
  not in the world grid yet, so no client sees it and no message can reach a replica. The next
  relevance pass then snapshots the dressed inventory, and the observer builds the replica through
  the coop path above. Overrides (`S+0x60`) then have gear to re-skin, as on 2026-11-17.
- **For a later change of items:** do not touch a clone whose replica exists. Either **re-stream** it
  (move it out of the observer's relevance radius until the replica is gone, change the items, move it
  back: a new create message, §3.2), or move the player onto a fresh clone dressed before
  AddToWorld (§3.3).
- **Q3 (keep the copy's equipped records):** not safe as such. The copy's records carry the **same
  instance GUIDs** as the local player's items. The snapshot path would then resolve them in the
  client REG (keyed by GUID) to the **local player's own client items** and equip those into the
  replica. That is the shared-item failure seen on 11-17 (§4). The safe equivalent is §3.1: fresh
  items of the same types.

## 1. Server side: what goes into the create message [code]

### 1.1 Relevance pass `0x140929510` (called from `0x1409EFD70`, server tick)

For each client `cl` in `mgr+0x1168*8` (count `+0x1169*8`), with `ca = *(cl+0xA0)` (that client's
own agent):
1. `0x140950720(mgr[2], ca+0x94 /*pos*/, *(int*)(ca+0x8A8) /*radius*/, &found)`: a spatial grid
   query (cells from radius / cell size), plus `0x1408FE0A0` (extra agents of `ca+0x748`'s group).
2. `0x1409A5A60` / `0x1409A6E70` diff `found` against the client's known set: they produce the
   "entered" list (and the "left" list).
3. For every agent that **entered**: insert its GUID into the known set, then
   **`0x1409D1C80(mgr, agent, cl)`**.

An agent that is not in the world grid (before `AddClientAgentToWorld` `0x1408FB510`) cannot be
found, so it gets no create message **[code for the query; grid registration in AddToWorld
inferred from coop.md §1]**.

### 1.2 `0x1409D1C80(mgr, agent, client)`: create message for one client

- Visibility filter: `f = *(agent+0xB48)`. It builds only if `f == 0`, or `*(u8*)(f+0x40) == 0`, or
  (`flag & 1` and `*(f+8) == *(client+0xA0)`). An agent filtered here is **still** put in the known
  set (§1.1 step 3), so it is not retried until it leaves and re-enters. This is not usable as a
  "hold back the replica" switch.
- `msg = 0x14091A6F0(*(mgr[1]+0x70), agent)`, then **`0x141D85C50(msg, agent, 0)`**, then extra
  fields (`agent+0x690` mount data, `agent+0x278`), then the message is serialized and queued for
  that client (`0x143099230`, `0x1409D6A30`, `0x141EED930`).

### 1.3 `0x141D85C50(msg, agent, name)`: the agent snapshot

Fields copied include `msg+0x268 = agent+0x514` (kind), `msg+0x2F8/+0x300` (`agent+0x3D0`),
`msg+0x18..+0x28` transform, `msg+300` template name, `msg+0x298` agent GUID. Then:

```
0x141EF1AC0(msg+0x2A8);                          // clear the list
0x1428D43E0(*(agent+0x210), msg+0x2A8);          // equipped items
msg+0x2B8 = list of ints from *(agent+0x718)+0x60 // (client side: added to plVar11[0xE3] with value 2)
```

### 1.4 `0x1428D43E0(inv, list)`: the equipped-item list

```
for h in inv+0xA8 .. inv+0x1B0:                  // the 0x21 equipment slots
    item = h ? *(h+0x28) : 0;  if (!item) continue;
    pouch = *(u32*)(*(item+8)+0x12C);  if (pouch >= 0x10) continue;
    equipped = (slot handle of type+0x130 has the same id as item+0x10);
    0x14296D300(&tmp, item, &pouch, equipped);    // entry: vt 0x145C4B680, +0x08 description
                                                  // (0x142030B00, item + parts list at desc+0x38),
                                                  // +0xF8 u8 equipped, +0xFC u32 pouch
    list.push(copy of tmp)                        // 0x100 bytes per entry
```

Gear (pouch 13) and features (pouch 9: hair, tattoos, warpaint) both pass the filter. **It does
not matter how the item got into the inventory**: an AddItem with reason `0x0B` (never replicated)
plus an equip is snapshotted like a saved item **[code]**.

## 2. Client side [code]

### 2.1 Replica creation `0x143708460`

After the agent and its remote-player extension are built:
`(*(R+0x210))->vt[0xC8/8](rinv, msg+0x2A8, &emptyMap)`.
In `rinv`'s vtable `0x14633FE08`, `+0xC8` = `0x143E16E00`. That is a VMProtect `E9` stub into
`0x152223B60` (mutated copy, same code). It is also reached through the `.sbss` wrapper
`0x152E48000`, which then sets `*(u16*)(x+0x288) = 0x101`.

### 2.2 `0x143E16E00(rinv, list, map)`: set inventory from snapshot

```
0x142969620(rinv);                               // every pouch vt+8 (clear)
cc = 0x141D1C4C0(*(rinv+8));                     // customization component of the agent
for e in list (0x100 each):
    item = FindOrCreateItem(REG, e+8);           // 0x1444270E0, client item with parts
    if (e+0xF8 || type+0x13C):
        for p in item+0x40 (parts): 0x1436F5360(cc, p);   // S+0x60/S+0x68 applied per part
        0x1436F5360(cc, item);
        if (e+0xF8) 0x1428AB860(rinv, item);     // slot = item id; agent vt+0x240 (dress); pouch vt+8
if (*(R+0x510) == 0)                             // local player only
    for e: AddToPouch 0x14287D170(rinv, item, &e+0xFC, ctx reason 8);
if (map != rinv+0x1B8) copy map → rinv+0x1B8;
```

For a role-2 replica only the equipped entries are kept, and none goes into a pouch. This matches
`remote_gear.md` §2 ("the replica holds equipped items only"). **No message, no delete queue, no HUD
call, no realm `+0x448` cross-inventory branch** (that branch is in the equip-message handler
`0x143E17120`, not in `0x1428AB860`).

### 2.3 Messages after the snapshot

Per-change messages are created on the agent's replicator `*(A+0x7A8)` (`0x142A7BD90`) and queued
with `0x142A7C5D0(rep, …, msg)`. That function **deletes the message at once** when
`*(int*)(rep+0x308) == 0`, `meta+0xB8 == 1` and `(meta+0xBC & 0xE3) == 0`. Otherwise it pushes it on
`rep+0x60` and hands it to the in-process link `rep+0x2D0` (`0x142A86510`). `0x142A86510` returns 0
unless the message type is in that link's registered list. The replica registers its handlers in
`rinv`'s ctor `0x143D3E640` (`0x142A7BB40`), so they exist only once the replica is built **[code]**.
Exactly what `rep+0x308` counts was not traced. The in-game result (items not shown although their
equip messages were sent) fits "lost before the replica exists" **[inferred]**.

## 3. Recipes, safest first

### 3.1 Dress the clone before it enters the world (recommended)

Server thread, in `MakeAgent` (`player_clone.cpp`), between `initAgent` and `AddToWorld`:

```cpp
const bool created     = CallClientFn(gFn.createAgent, client);   // CreatePlayerAgent → InventoryLoad (+ default features)
const bool initialised = created && agent && CallClientFn(gFn.initAgent, client);
QuietInventory(agent);                                            // as today
// NEW: the player's look, all items, now. Not in the world grid yet: no observer, no replica.
SetBody(agent, &look);                                            // S state: replicated as state anyway
for (gear base g : look.gear)   WearGearBase(agent, g, &made, &removed, /*clone*/ true); // 0x0B add / 0x3D replace
for (feature f : look.features) Wear(agent, f, &created, kReasonLoadout);                 // 0x0B add + equip
for (override o : look.outfit)  SetOverride(agent, o.key, o.guid);                        // S+0x60 (state)
AddToWorld(rogueServer, real, client, agent, &world);             // the next relevance pass snapshots all of it
Teleport(agent, position, heading);
```

- The game's own loadout (`0x140B70050`, reason `0x0B` + replicated equip) and the default-feature
  pass (`0x140A8EEE0`) run at exactly this point of CreatePlayerAgent. This sequence adds nothing the
  game does not already do before AddToWorld **[code]**.
- Equip messages sent now have no observer (§2.3). Even if one were delivered, no replica exists.
- What this needs: **the look before the clone is made.** Hold the clone's creation until the
  player's look has arrived (and has held for the 1.5 s settle time), with a timeout (e.g. 10 s) after
  which the clone is made with the default look.
- The feature pass `0x140A8EEE0` has already filled slots `0x10..0x1F` with default features.
  `Wear` of a feature in an occupied slot goes through the equip core (`0x1428AB9C0`), which unequips
  the previous one. That is fine here, since nobody observes yet.
- Expected on the observer: the clone appears already dressed (gear, hair, tattoos), as a coop
  partner does. Then `S+0x60` overrides work, because the replica wears gear in those visual slots
  (`0x143799CB0` re-skins only worn items).

### 3.2 Item change later: re-stream the replica

For an existing clone whose look changes in its items (not just outfit overrides):
1. Server: teleport the clone outside the observer's relevance radius `*(int*)(ca+0x8A8)` around the
   local player's server agent `ca`. Log that value once. A spot far below the map or across it
   will do.
2. Wait until the client's replica is gone. The relevance pass puts the clone in the "left" list.
   The client then destroys the replica: `gReplicaOfPlayer` loses it, and ShowReplica stops seeing
   it. Also stop the per-frame pose placement for that player while this happens.
3. Server: change the items with §3.1's calls (still no observer).
4. Server: teleport it back. The next pass builds a new create message with the new snapshot.

This is the native "agent leaves and re-enters range" path, which every NPC and coop partner goes
through. It is not the in-place body rebuild that crashed on 11-19 **[inferred: the client-side
destruction of a role-2 replica was not read]**. Cost: the clone vanishes for a moment.

### 3.3 Item change later: hand the player a fresh clone

Make a new clone dressed as in §3.1, move the player's id onto it, and park the old one (`spent`,
hidden). This uses no new mechanism, but each change spends one of `kMaxClones`. **Today's reuse of
a parked clone for a new player (`playerId == 0 && !spent`) keeps its replica.** Such a clone can
only take items through 3.2, or must be treated as spent.

### 3.4 Client only: call the snapshot function yourself (untested, advanced)

`rinv->vt+0xC8(rinv, list, rinv+0x1B8)` on the client thread, with a list of 0x100-byte entries. Build
each entry on the server thread with `0x14296D300(&entry, serverItem, &pouch, 1)` from an item that
sits **unequipped** in the clone's server inventory (AddItem with reason `0x0B` sends nothing), then
copy it (`0x140A3AFA0` copies the description). Before the call, run `ClearSlot(*(R+0xA88), &slot)`
(`0x143823300`) for each slot. `0x1428AB860` only drops the old slot handle; it does not undress the
slot. Risks: the client and server views of the slot differ, so any later server equip message for
that slot fights it. The previous client item is never deleted (a leak, not a crash). The pouch
clear at the top of the function is harmless on a role-2 replica (its pouches are empty). Use this
only if 3.1 to 3.3 are not possible.

### 3.5 Not recommended

- Any item add/remove/equip on a clone whose replica exists (crash 11-19, `remote_gear.md` §8).
- The visibility filter `*(agent+0xB48)` as a hold: the agent is still marked known, so no create
  message follows (§1.2).

## 4. Q3: keep the copy's equipped items

- `AddCharacterCopy` copies the save as data, so the copy's records keep the **local player's
  instance GUIDs** (`clone_items.md` Q2a). InventoryLoad (`0x140B74D10` → `0x1412D3680`) interns
  saved ids in the server registry, so the clone's items would share id objects with the local
  player's items.
- On the client, the snapshot path resolves each entry with `FindOrCreateItem(REG, desc)`. REG is one
  map for the whole client, keyed by GUID. Each entry would return the **local player's client
  item**, and `0x1428AB860` would put it into the replica's slot and dress it on the replica. One
  client item would then be held by two inventories and dressed on two dressers. Later equip changes
  on the local player then act on an item the replica also owns (and, through the role-2 unequip
  path, can delete it, `remote_gear.md` §0). This matches "the user's own outfit stopped updating
  while a clone existed" **[code for the lookup; consequence inferred]**.
- Keeping only the equipped records and re-keying them would need fresh GUIDs in the records, the
  equipped references, the pouch entries and `inv+0x1B8`. That was tried and was not enough.
- **Conclusion:** keep the inventory emptied, and give the clone fresh items of the wanted types
  with §3.1. For overrides it is enough to wear any gear in each visual slot, for example the
  local player's gear types or the remote player's real bases.

## 5. Checks in game (first test)

1. Server: log the clone's `inv+0xA8[slot]` (slot, type GUID `type+0xC8`) right before AddToWorld,
   after the §3.1 calls. Expect the look's gear and features.
2. Server: hook `0x141D85C50` (or log at `0x1409D1C80`). For `agent == clone`, log the time and
   `*(u32*)(msg+0x2B0)` (entries in the snapshot list `msg+0x2A8`). Expect it to come after step 1,
   with one entry per worn item. (With today's code it comes before the Wear, which is the
   diagnosis.)
3. Client: after `gReplicaOfPlayer` gets the replica, read `*(*(rinv+0xA8+slot*8)+0x28)` for the
   gear slots and `0x12` (hair). Expect non-null client items whose type GUIDs match step 1.
4. Observer: clone shown dressed, no crash for 60 s. Then one `S+0x60` override on the torso: it
   should change.
5. Re-stream (§3.2): log `*(int*)(ca+0x8A8)`, teleport out, wait for the replica to go, then repeat 1–3.

## 6. Addresses and patterns

Patterns are unique in the first executable section of **both** executables, at the same VA.

| Function | VA | Pattern |
|---|---|---|
| server relevance pass `(mgr)` | `0x140929510` | `4C 8B DC 49 89 4B 08 55 57 41 54 41 55 49 8D AB` |
| create message for one client `(mgr, agent, client)` | `0x1409D1C80` | `4C 89 44 24 18 48 89 4C 24 08 56 41 56` |
| agent snapshot into create message `(msg, agent, name)` | `0x141D85C50` | `40 56 57 41 56 48 83 EC 30 4C` |
| equipped-item list `(inv, list*)` | `0x1428D43E0` | `48 8B C4 55 41 54 41 55 41 56 41 57 48 8D 68 B8` |
| snapshot entry ctor `(entry*, item, u32* pouch, u8 equipped)` | `0x14296D300` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC 10 01 00 00 48 8D` |
| plain equip, no message `(inv, item)` | `0x1428AB860` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 50 48 8B 42` |
| client: set inventory from snapshot (rinv vt `+0xC8`) | `0x143E16E00` | VMProtect `E9` stub → `0x152223B60`. Call through the vtable |
| client: replica creation (calls vt `+0xC8` with `msg+0x2A8`) | `0x143708460` | coop.md §3 |
| spatial query `(grid, pos*, int radius, list*)` | `0x140950720` | (read only) |
| entered/left diff | `0x1409A5A60`, `0x1409A6E70` | (read only) |
| queue a replicated message `(rep, …, msg)` | `0x142A7C5D0` | (read only) |
| in-process delivery `(link, msg)` | `0x142A86510` | (read only) |
| server default features for empty slots `0x10..0x1F` `(inv, u8)` | `0x140A8EEE0` | (read only) |

Related, in other docs: AddClientAgentToWorld `0x1408FB510`, CreatePlayerAgent `0x140CB70D0`,
InventoryLoad `0x140B72530` (coop.md, clone_items.md), equip-message handler `0x143E17120`, ReplaceItem
`0x140BDE570` (remote_gear.md), override callback `0x143799CB0` (remote_appearance.md §12).
