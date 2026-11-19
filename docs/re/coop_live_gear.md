# Live gear, outfit and feature changes on a remote player's replica (native co-op path)

Static analysis of `afop_dump.exe` (image base `0x140000000`), same names and conventions as
`remote_gear.md`, `remote_gear_v2.md` and `remote_appearance.md`. **[code]** = read in decompiled or
disassembled code. **[inferred]** = deduced, not read. Nothing here was run in game.

```
A    server agent (partner / clone)      inv  = *(A+0x210)  (server inventory, vtable 0x14590B070)
R    observer's replica of A             rinv = *(R+0x210)  (replica inventory, vtable 0x14633FE08)
rep  = *(A+0x7A8)  the agent's replicator     REG = client item registry (0x1438DC890(0x141D76250()))
```

## 0. Summary

- **Native co-op has no "live appearance" protocol of its own.** A partner's gear and feature
  changes reach observers as the **equip-state message** (meta `0x1499A2248`), one per equip or
  unequip, built by `0x140B8DF50`. The partner's server always sends the pair **unequip(old) +
  equip(new)** from one call of the equip core `0x1428AB9C0`. Outfit (vanity) and transmog reach
  observers as replicated **state blocks** `*(S+0x60)` / `*(S+0x68)`. Hair and tattoo changes at a
  mirror (`0x140D0A010`) are plain equips of items **already in the partner's pouch 9**. No item is
  created or added when the change happens **[code]**.
- **The equip message carries the full item description** (instance GUID, type GUID, parts
  recursively, stats), built by `0x142BBCBC0` → `0x142030B00`. The observer builds the item it has
  not seen yet with `FindOrCreateItem` `0x1444270E0` **[code]**.
- **New finding: "item added" never reaches an observer.** Each message meta has an audience mask
  at `meta+0xBC`. The equip-state meta is created with `+0xBC = 1` (`0x142B00600`). The "item added"
  meta is created with `+0xBC = 4` (`0x142AFD200`). Each server tick, `0x142A91FD0` sorts every
  agent's queued messages into three buckets: mask 3 → `rep+0x170` (broadcast to the agent's cell),
  0x100 → `rep+0x1D8` (a second cell list), 4 → `rep+0x240`. The mask-4 bucket is sent **only to the
  client whose own agent it is** (`0x14101A030`: `client+0xA0`'s replicator → `0x142A0BD80` → that
  client's packet queue). For a clone that client is our fake `RServer_Client`, so "item added"
  goes to the clone's own unticked packet list, never to the observer **[code for the masks and
  buckets; that the fake client's packets are never sent is inferred]**. So the diagnosis in
  `remote_gear.md` §8 ("item added on a role-2 replica") cannot be right: with reason `0x17` the
  observer got exactly the same messages as with `0x0B`.
- **Consequence for Q2:** with `0x0B` (and with `0x17`) a `Wear` on a shown clone sends the observer
  **the same unequip(old) + equip(new) pair a real co-op partner sends**. The crash is therefore not
  caused by a message type, reason code, notification flag or by routing. It comes from the state of
  the replica, or from something sent in the same window. §3 ranks the candidates. The one that
  fits all three symptoms (crash, sometimes "no visible change", fine before AddToWorld) is the
  **role-2 unequip handler's unconditional hard delete** (`0x143E17120`). It runs whether or not the
  unequip succeeded. Nothing undresses the slot on unequip. So when the following equip is refused
  or does not happen, the replica's dresser is left drawing a deleted item **[code for the handler;
  that our sequence trips it is inferred]**.
- **Recommendation (§4):** keep changes to the forms co-op uses: (1) outfit and transmog only
  through `S+0x60` / `S+0x68`, over gear the clone already wears; (2) features and gear through one
  equip-core call per slot of an item **already in the clone's pouch**, with no body change in the
  same window, and only after a slot-consistency check; (3) body and gender, and anything that fails
  the check, through the re-stream fallback. §5 gives one test with trace points that tells the
  candidates apart.

## 1. What the partner's server does, and what observers receive [code]

### 1.1 Gear or feature equip (`inv` vtable `+0x58` = `0x140AD7E80`)

```
0x140AD7E80(inv, item, send=1)
  0x1428AB9C0(inv, item)                        // equip core
     slot = type+0x130; pouch = (role==2 || item+0x158==0xD) ? type+0x12C : 0x1428C37D0 lookup
     old  = *(inv[slot]+0x28)  ->  0x142892040 check (must give {4,3}) else refuse
     0x142890BB0 check (pouch capacity, vt +0x78 / +0x60)  -> codes 0..3,5 refuse
     inv vt+0x60(inv, old, 1)                   // = 0x140C13B70: core 0x142964420 + 0x140B8DF50(inv, old, 0, 1)  -> UNEQUIP message
     0x1428648D0(&inv[slot], item+0x10)         // slot handle = id ref
     pouch vt+0x48(pouch, item, 1); agent vt+0x368 (first item); 0x142966D50; ...
  0x140B8DF50(inv, item, 1, send)               // EQUIP message
  0x140A89EF0(inv, item)                        // stat effects (server only)
```

`0x140B8DF50(inv, item, equipped, send)`:
- If `send`: `msg = 0x142A7BD90(rep, meta 0x1499A2248)`. `0x142BBCBC0(msg+0x20, item)` writes the full
  description at `msg+0x30` (`0x142030B00`: vtable `0x1458DCEC0`, `+0x80` instance GUID, `+0x90` type
  GUID, `+0x38/+0x40` parts list of 0xF0-byte descriptions built recursively, `+0xB0..+0xC4` counts
  and flags, `+0xD8` stats). `msg+0x130` = instance GUID, `msg+0x170` = equipped, `msg+0x188` = 1.
  Queued with `0x142A7C5D0(rep, {rep+0x2F8, rep+0x300}, msg)`.
- **No reason gate, and the notification flag does not gate it.** `inv+0x221` (set by
  `0x140C06100`) only gates the server-side part after it: agent `vt+0x108` → `0x14098C3D0`
  (character data sync) and the listeners at `inv+0x218`. Nothing the observer needs is behind
  that flag.

### 1.2 How it travels (server tick `0x1409EFD70` → `0x140905C80`)

For every agent: `0x142A91FD0(net, rep)` calls the collector `0x142A5F990` three times with
audience masks 3, 0x100 and 4. A message enters a bucket if `meta+0xBC & mask`.
- `rep+0x170` (mask 3) → `0x142A0BDA0` → cell list `cell+0x4600[i]`. This is the broadcast to every
  client that observes the agent's cell, owner included.
- `rep+0x1D8` (mask 0x100) → `0x142A0BDC0` → `cell+0x4610[i]`.
- `rep+0x240` (mask 4) → `0x142A0BD80`, called **only** from `0x14101A030`. That function loops over
  the world's clients (`world+0x8B40`). For each client it takes **its own agent**
  (`client+0xA0`) and sends that agent's mask-4 bucket into that client's packet
  (`0x1408FD4C0` → map `world+0x8B30`). This is the owner-only channel.

Packets go per client into `client+0x668` (`0x1409D2810`). The offline manager ticks and
flushes only `mgr+0x10` (coop.md §1). So the packet list of a fake client most likely grows and is
never sent **[inferred; check `*(u32*)(fakeClient+0x670)` over time]**.

| meta | created in | `+0xBC` | bucket | reaches observers |
|---|---|---|---|---|
| `0x1499A2248` equip state | `0x142B00600` | 1 | `+0x170` (and `+0x1D8`) | **yes** |
| `0x1499A2018` item added | `0x142AFD200` | 4 | `+0x240` | **no, owner only** |

The masks of "removed" (`0x1499A20D8`) and "replaced" (`0x1499A23E8`) were not read. Read
`+0xBC` in their creator functions (the same pattern as `0x142B00600`) if they matter.

### 1.3 Observer side (replica, role `*(R+0x510) == 2`)

Handler of `0x1499A2248` = `0x143E17120` (VMProtect stub → `0x152225D40`):

```
item = FindOrCreateItem(REG, msg+0x30)        // 0x1444270E0: by instance GUID; builds item + parts if unknown;
                                              // if the known item is pending deletion (item+0x18) it RETURNS THAT item
if (msg+0x170) { rinv->vt+0x58(rinv, item); rinv+0x220 = 0; }      // equip   = 0x143DC2A00 -> 0x1521E40A0
else             rinv->vt+0x60(rinv, item, 1);                       // unequip = 0x143E83200 -> 0x15230B810   (RESULT IGNORED)
0x14446AFC0(item, 0)
if (role == 2 && !msg+0x170 && (no mount comp || kind != 4 || mount+0x34 == -1)) {
    if (gear or tool) { queue each part (0x1422057B0); 0x14210E520(item) }   // parts released
    if (!0x142444CF0(type)) queue item for deletion (0x1422057B0)           // true only for some kind-3 types:
}                                                                          // gear AND features are deleted
```

Replica equip `0x1521E40A0(rinv, item)`:
1. Core `0x1428AB9C0(rinv, item)`. For role 2 the pouch comes from `type+0x12C`, and nothing is
   looked up in a pouch. If the slot is occupied, the previous item is unequipped through
   `vt+0x60`. This is a client-side unequip with **no delete**.
2. **Realm `+0x448` link (hair-like pairs):** if the item's type GUID is in
   `*(realm+0x448)+0x58`, the linked type is looked up in the **observer's own local player**
   inventory (`0x1435A16B0()` → `0x14377A6A0` → pouch 9, `0x1428D5740`). That local client item is
   then equipped **into the replica's inventory** (`rinv->vt+0x58(rinv, localItem, 0)`).
3. `0x1436F4C20(cc, 0)`: clears and re-dresses dresser slots `0x12` and `0x1B`. Slot `0x1B` gets the
   local player's linked item.
4. `0x1437C1EE0` for role 2 and some types, then the listeners `0x143E4D440`.

Replica unequip `0x15230B810` = core `0x142964420(rinv, item)` + listeners. The core clears the slot
only if the slot's id equals `item+0x10`. Otherwise it returns 0, which the handler ignores. The
pouch callback `vt+0x48` goes to the dresser listener `0x1437BEFE0`. That listener
**undresses/dresses only on equip** (`param_3 != 0`) and does nothing on unequip.

So the observer redraws a slot only when an **equip** reaches it. An unequip on its own leaves the
old graphs drawn, while the item and its parts are deleted at the next client item-manager tick
(`0x14441A980` → `0x142367EA0`, `vfunc0(item,1)` with no refcount check).

### 1.4 Outfit (vanity), transmog, hair, tattoos, warpaint, body

| change | server (native) | replicated as | observer callback |
|---|---|---|---|
| gear piece | equip core, §1.1 | unequip(old) + equip(new), full description | `0x143E17120` |
| crafting modify of a worn piece | `0x14290EE50`: unequip, ReplaceItem reason `0x3D` (not replicated), equip | same pair | same |
| hair / tattoos / other features (pouch 9, slots `0x10..0x1F`) | `0x140D0A010`: picks an item **already in pouch 9** (`0x141D59D70`), `inv vt+0x58(inv,item,1)`; slot `0x20` = randomize all | same pair | same, plus `+0x448` link and `0x1436F4C20` for hair |
| outfit / vanity piece | `0x140D0AED0`: find-or-create `0x140C66CA0(S+0x60+0x20, key)`, write `+0x30/+0x38`, `+0x28 = 1`, `MarkDirty(+0x20)`, then profile `0x1411451B0` | `S+0x60` state delta | `0x143799CB0` |
| outfit parts / transmog | `0x140D0A970` / `0x140D0A7D0` | `S+0x68` state delta | `0x143797A30` |
| gender | `0x140D0A280`: `S+0x58` `+0x60` (isMale) **and `+0x48`**, agent `+0x204/+0x208`, **`0x140D23E20`**, profile `0x14103E670` | `S+0x58` state | `0x143798AC0` (rebuilds the body) |
| facial values | `0x140D710C0` (type `0x12` skipped), profile `0x1410E1410` | `S+0x50` map | `0x143798E00` |

Warpaint was not looked at separately. If it is listed in the catalog as a kind-11 item in a slot
`0x10..0x1F`, it follows the feature row **[inferred]**.

- Our `SetOverride` does **exactly** what `0x140D0AED0` does to the state block. Only the profile
  write is skipped **[code]**. The native key for a kind-4 vanity item comes from the item type's
  `+0x238` data, checked against the unlock map `*(S+0xF8)+0x80`. For other override items it is
  computed from `type+0x130` (`0x14239EC10`). Make sure the catalog's `overrideKey` gives the same
  number.
- **Why `S+0x60` changes showed nothing:** `0x143799CB0` looks, for each changed key, for an item
  **worn on the replica** whose `type+0x134 == key` (`0x1428D9D10`, fallback `0x143DFEA60`). With no
  such item it does nothing **[code]**. The clone's copied inventory was emptied, so a clone that
  was not given gear in that visual slot before AddToWorld has nothing to re-skin.
- Our `SetBody` calls `SetIsMale` `0x140D71D30`. It writes only `+0x60` and agent `+0x204`. It never
  writes `+0x48` / agent `+0x208` and never calls `0x140D23E20` (agent `vt+0x108` notify + agent
  `vt+0x318`). The native gender handler does both. So our body change is **not** the native one
  **[code]**. Whether that is what froze the observer on the 2nd–3rd rebuild is not known.

## 2. Q1 in short

- Messages: equip state `0x1499A2248` (builder `0x140B8DF50`, sender `0x142A7C5D0`, broadcast bucket
  mask 3). State deltas of `S+0x60`, `S+0x68`, `S+0x58`, `S+0x50`.
- Client handlers: `0x143E17120` (→ `0x152225D40`); rinv vt `+0x58` `0x143DC2A00` (→ `0x1521E40A0`),
  `+0x60` `0x143E83200` (→ `0x15230B810`), `+0xC8` `0x143E16E00` (snapshot); callbacks
  `0x143799CB0`, `0x143797A30`, `0x143798AC0`, `0x143798E00`.
- **Full description, not just an id:** the equip message carries everything `FindOrCreateItem`
  needs, parts included **[code]**. For unequip, the observer needs nothing beyond the GUID, but the
  message still carries the full description.
- The partner's server never creates or adds an item for a hair, tattoo or outfit change. Features
  are owned beforehand (pouch 9). Outfits are state. Only crafting and loot create items, and their
  "added" messages are owner-only.

## 3. Q2: why add+equip on a shown clone crashes (ranked)

Ruled out by code:
- **Reason code / "item added":** owner-only (mask 4), so it never reaches the observer with either
  `0x0B` or `0x17` (§1.2).
- **Notifications off (`0x140C06100`):** they do not gate the equip message (§1.1).
- **Order add → equip:** the add is invisible to observers, so the order does not matter to them.
- **Routing through the fake client:** the equip message is a cell broadcast, independent of the
  owner connection (§1.2). The fake client only affects owner-only messages, which pile up unsent.

Candidates, most likely first:

1. **Unequip without a matching equip on the replica, then the hard delete [code for the
   mechanism; trigger inferred].** The handler deletes the unequipped item whether or not its
   unequip worked, and nothing undresses the slot on unequip (§1.3). If the observer then does not
   run a successful equip for that slot before the next item-manager tick, the dresser draws freed
   parts. That is an immediate crash. Ways our sequence gets there that a real partner does not:
   - the client-side equip is **refused** (`0x142892040` / `0x142890BB0` on the replica, e.g. the
     slot still holds another item, as in 2b). Nothing visible on the observer; old item deleted
     anyway. This explains "crashed, or no visible change";
   - **(2b) slot state differs between server clone and replica.** The `+0x448` hair branch puts the
     **observer's own local item** into the replica's slot `0x1B` (§1.3 step 2). The server clone
     has its own default feature there. From then on the server's unequip/equip for that slot names
     items the replica does not hold in it. A real partner has the same branch, but has a matching
     pouch-9 set of their own;
   - **the same item GUID unequipped and re-equipped before the client's item-manager tick.**
     `Wear` reuses an item of that type from the pouch (`findInPouch`), and `dressed.made` keeps
     them. `FindOrCreateItem` then returns the item that is **pending deletion**, and the tick
     frees it while it is worn.
2. **Body change in the same window.** `ApplyLook` runs `SetBody` before the items when the body
   differs and the toggle is on. The gender callback rebuilds the replica body and re-dresses all
   slots, while the items unequipped in the same packet are queued for deletion. Our gender write
   is also not the native one (§1.4). That fits "froze on the 2nd–3rd rebuild" too **[inferred]**.
3. **Something server-side that only runs once the agent is in the world** (equip side effects
   `agent vt+0x368`, `0x142966D50`, stats `0x140A89EF0`, `0x140D23E20`), crashing the observer's
   own process, since it hosts the clone's server. Low: the same calls run before AddToWorld, which
   works **[inferred]**.

Not resolved: the in-process link `rep+0x2D0` → `0x142A86510`. It is enabled (`byte 0x148DFC6CD = 1`
in the dump). It **synchronously** runs the handlers of another replicator (`link[4]+0xA0`) for
registered message types. What that link connects for a player agent was not found. If it ever
connected a server agent to a client replica, client handlers would run on the server thread. Check
`*(rep+0x2D0)` for the clone in the test (§5, T2).

## 4. Q3: recommended sequences (native forms), most confident first

**R1. Outfit and transmog live: state only (confident, native).**
Before AddToWorld, give the clone one gear piece in each visual slot the looks use (`WearGearBase`
pre-dress, as now). Later outfit changes use only `SetOverride` on `S+0x60`: the same writes as
`0x140D0AED0`. Transmog uses per-part entries on `S+0x68` (key = worn part's `type+0xE8`; target
needs `type+0x220`). No item lifecycle, no delete branch. Check the key against `0x140D0AED0`'s
rule (§1.4).

**R2. Features (hair, tattoos) and gear live: the co-op pattern (medium; validate with §5).**
1. Server, any time (including while shown): make the item and add it with reason `0x0B`. It stays
   in the pouch, not worn. Observers get nothing (§1.2). Better still, own every item of the
   current look from the start, before AddToWorld, and keep them.
2. Next server tick or later, never in the same tick as a body change: one `inv vt+0x58(inv, item,
   1)` per slot. The core unequips the old item itself. This is `0x140D0A010`'s call.
   - Do **not** call `vt+0x60` yourself first for features (that splits the pair). For gear keep
     the crafting order (unequip, ReplaceItem `0x3D`, equip) in one call as now.
   - Do not re-equip an item that was unequipped less than ~1 s earlier (pending-deletion
     window). Make a new item instead, or wait.
3. Before step 2, client thread: compare the replica's `*(*(rinv+0xA8+slot*8)+0x28)` instance GUID
   (`*(item+0x10)+0x18`) with the server clone's for that slot. If they differ, or the slot is `0x12`
   or `0x1B` (the `+0x448` pair) and the test shows that branch fired, use R4 for that change.
4. Change items one at a time, or at most one item per slot per tick.

**R3. Gear piece swap (existing `WearGearBase` clone path):** keep it. It already matches crafting
modify. Same rules as R2 steps 2–4.

**R4. Body, gender, and anything R2 refuses: re-stream (confident; already working).** If body
changes must stay live, mirror `0x140D0A280` exactly: write `S+0x58 +0x60` and `+0x48`, agent
`+0x204/+0x208`, then `0x140D23E20(S)`, with the profile write `0x14103E670` suppressed. Then send
no item change for ≥ 1 s **[inferred]**.

## 5. One test that separates the candidates

Clone shown on the observer, items toggle on, body toggle **off**. Change one feature (a tattoo
slot, not `0x12`/`0x1B`), then hair (`0x12`), then one gear piece, ~5 s apart.

| # | where | hook / read | log | expect if native-equal |
|---|---|---|---|---|
| T1 | server | `0x140B8DF50` (normal prologue `40 53 55 56 57 41 55`) | `*(inv+8)` agent, slot `type+0x130`, instance GUID `*(*(item+0x10)+0x18)`, type GUID `type+0xC8`, `equipped`, `send` | per change exactly unequip(old), equip(new), same tick |
| T2 | server | `0x142A7C5D0` (`rep, tgt, msg`) | `*(msg+0x18)` (meta), `*(int*)(rep+0x308)`, `*(rep+0x2D0)` for the clone's rep | only meta `*(0x1499A2248)`; `rep+0x2D0` null |
| T3 | server | read `*(u32*)(fakeClient+0x670)` every 10 s | packet count | grows → owner packets never sent (leak) |
| T4 | client | patch rinv vtable `0x14633FE08` `+0x58` and `+0x60` with logging wrappers | `R+0x510`, item GUID, 3rd arg, **return value**, slot handle before/after | every unequip returns 1 and is followed by an equip returning 1 for the same slot; a 3rd-arg-0 `+0x58` call = the `+0x448` link fired |
| T5 | client | `0x142205810` (`REG, idobj`) and `0x142367EA0` (`REG`) | queued item pointers. Before the original delete pass, walk `REG+0x38` (count `+0x40`) and check each against every replica slot `*(*(rinv+0xA8+s*8)+0x28)` and the local inventory | **"deleting a worn item"** = candidate 1 confirmed |
| T6 | client | `0x143799CB0` entry | `*(u32*)(param2+0x58)` keys; for each, worn item with `type+0x134 == key` | an override changes nothing exactly when no such item is worn |
| T7 | both | the crash address | | compare with T4/T5 just before it |

Reading the outcome:
- T5 hit → candidate 1. T4 shows which branch: a refused equip (return 0), the `+0x448` link, or
  re-use within the deletion window. Apply the matching rule of R2.
- No T5 hit, crash only when the body changes → candidate 2. Use R4 for the body.
- Crash with the stack in server code (realm TLS 3) → candidate 3.

## 6. Addresses

| what | VA | notes |
|---|---|---|
| equip-state message builder `(inv, item, u8 equipped, u8 send)` | `0x140B8DF50` | `40 53 55 56 57 41 55 48 83 EC 30 41 0F B6 F0` |
| server equip (inv vt `+0x58`) / unequip (`+0x60`) | `0x140AD7E80` / `0x140C13B70` | |
| equip core / unequip core | `0x1428AB9C0` / `0x142964420` | shared server and client |
| equip checks | `0x142892040`, `0x142890BB0` | VMP stubs → `0x14F0523B0`, `0x14F051A80` |
| item description `(desc, item)` / into message | `0x142030B00` / `0x142BBCBC0` | |
| message alloc `(rep, meta)` / queue `(rep, tgt*, msg)` | `0x142A7BD90` / `0x142A7C5D0` | |
| in-process link delivery | `0x142A86510` | flag byte `0x148DFC6CD` = 1 in the dump |
| meta creators: equip state / item added | `0x142B00600` / `0x142AFD200` | `+0xBC` = 1 / 4 |
| bucket collector `(net, dir, ?, mask, rep, out)` | `0x142A5F990` | masks 3 / 0x100 / 4 from `0x142A91FD0` |
| buckets → cell lists / owner | `0x142A0BDA0`, `0x142A0BDC0` / `0x142A0BD80` | |
| owner-bucket sender (per client's own agent) | `0x14101A030` | |
| per-agent replication pass / server net tick | `0x140905C80` / `0x1409EFD70` | |
| per-client packet queue `(client, packet)` | `0x1409D2810` | `client+0x668`, count `+0x670` |
| replica equip-state handler | `0x143E17120` → `0x152225D40` | |
| rinv `+0x58` / `+0x60` | `0x143DC2A00` → `0x1521E40A0` / `0x143E83200` → `0x15230B810` | |
| FindOrCreateItem `(REG, desc)` | `0x1444270E0` | |
| "kept on unequip" type test | `0x142444CF0` | true only for kind 3 with sub-kind 1..3/6 |
| dresser pouch listener | `0x1437BEFE0` | redraws on equip only |
| hair re-dress (slots `0x12`/`0x1B`) | `0x1436F4C20` | |
| REG delete queue / delete pass | `0x142205810` / `0x142367EA0` | |
| native feature request | `0x140D0A010` | equips pouch-9 items; ends with `0x140D23E20` |
| native gender request | `0x140D0A280` | `+0x60`, `+0x48`, `0x140D23E20` |
| native override request | `0x140D0AED0` | same block writes as our `SetOverride` |
| SetIsMale (ours) | `0x140D71D30` | `+0x60` only |
| override / transmog callbacks | `0x143799CB0` / `0x143797A30` | |
