# Arrows / thrown weapons for remote players (static analysis)

Same build and conventions as `weapons.md` (`afop.exe`, image base `0x140000000`). **[code]** = read
in decompiled/disassembled code, **[inferred]** = deduced. Nothing here was run in game.
Pointers: `W = *(serverAgent+0x250)`, `RW = *(replica+0x250)` (weapons.md §1).

## 0. Summary (read first)

- **Projectiles are not replicated entities.** The server's projectile manager
  `AddProjectile(mgr, &p)` `0x140B0EB60` (= `mgr vfunc +0x20`, `mgr = *(world+0x1A0)`) creates the
  server projectile (0x3B0 object, `0x1428568C0`) **and appends a 0xD0-byte "launch record" to a
  pending broadcast list** (`0x14287C970(mgr+0x10, proj)` → `BuildLaunchRecord 0x1429575C0`). Every
  client receives these records in one message and **simulates its own copy** of each arrow in the
  client handler `0x1435B83F0` (registered in `0x14447D5B0`) **[code]**.
- The client handler skips shooters whose client agent has `+0xCE9` set (the local player, who
  already predicted his own arrow). For any other shooter (the clone's replica) it builds the visual
  projectile from **the shooter's client weapon slot `RW+0x3E40`**: `RW+0x3E40` must be valid
  (`0x1427D2560`) and the weapon in it compatible with the record's weapon type (`0x14244AFF0`),
  otherwise the arrow is silently not drawn **[code]**. ⇒ Arrow visuals of the clone need Recipe A
  (weapons.md §3) to have put the bow **in the replica's hands**, not only in its loadout.
- **The weapon slot is a 0x38-byte struct at `W+0x3E40`, filled by a pure setter**
  `SetWeaponSlot(slot, &weaponHandle, &ammoHandle)` `0x1428283B0` — no inventory, no W
  **[code]**. `CreateProjectile 0x142856F30` reads only `slot+0x10/+0x18/+0x20/+0x34` (never the
  item or handle). So the server projectile can be built for the clone **without any server weapon
  state on the clone**, from item **types** alone (Recipe S below).
- Fastest visual path (**Recipe V**, client only, no server state): call the client handler
  `0x1435B83F0` ourselves with a fabricated message holding the sender's launch record(s) and the
  clone's id as shooter. Same requirement on `RW+0x3E40`. No damage.
- Damage path (**Recipe S**): on the receiver's server thread build `p` with our own slot struct and
  call `AddProjectile`; the native broadcast then draws it on the receiver's client (same
  `RW+0x3E40` requirement) and the server projectile does native hit/damage **[inferred: hit/damage
  code inside the 0x3B0 projectile not traced]**.

## 1. Launch message `0x1499A1080` (client → server, handler `0x140EC09F0(W, msg)`) [code]

`msg+0x30` = array of entry **pointers**, `msg+0x38` = int count (must be ≤ `*(W+0x3E58)+0x3E8`).
Each entry = 0x30-byte header + a **0xD0-byte launch record `L` at `entry+0x30`** (the same struct the
server broadcasts and `BuildLaunchRecord 0x1429575C0(proj, L)` fills). So `entry+0x58 = L+0x28` etc.

| `L` off | entry off | Meaning (source in `0x1429575C0`, consumer `0x142903380` / client handler) |
|---|---|---|
| `+0x08` | `+0x38` | shooter reference (struct; client resolves the shooter agent with `0x1428E33A0(L+8)` → `0x143686C90(client, id)`, id via `0x1428CCB50(L+8)`) |
| `+0x10/+0x18`, `+0x20` | | shooter GUID (projectile owner handle `+0x18/+0x20`), or when no owner: u32 id at `+0x10` and byte `+0x20 = 1` |
| `+0x28` | `+0x58` | target GUID (lock-on / homing), null GUID `0x149A832E8` if none |
| `+0x38` | `+0x68` | **weapon item-type GUID** |
| `+0x48` | `+0x78` | **ammo item-type GUID** (type `+0x128 == 3`, stackable `type+0x1A8` with `+0x28 == 1`) |
| `+0x58` | `+0x88` | "relative to" entity GUID (+ offset `+0x98..+0xA0`), null if not attached |
| `+0x68..+0x7C` | `+0x98..` | 6 floats: launch position + direction/velocity (→ `p+0x90..+0xA4`) |
| `+0x80..+0x88` | | optional vec3 (sentinel `0x148DB4E58` = unset; → `p+0xB4`, flag `p+0xC0`) |
| `+0x8C..+0x94` | | vec3 (→ `p+0xA8..+0xB0`) |
| `+0x98..+0xA0` | | offset to the `+0x58` entity |
| `+0xA4` | | float (→ `p+0xC4`, ≤ FLT_MAX else 1.0) |
| `+0xA8` | `+0xD8` | **charge** (→ `CreateProjectile` arg 7, `p+0x1F4`) |
| `+0xB0` | | u64 launch time (server clock); used when `0x142903380(…, param_4=1)` |
| `+0xB8` | `+0xE8` | has target; `+0xB9`, `+0xBB`, `+0xBC` bytes |
| `+0xBA` | `+0xEA` | **has weapon** (projectile `+0x229` = `p+0x209`, set to 1 by `CreateProjectile`); 0 → client uses the per-type table path |
| `+0xC0`, `+0xC4` | | u32 / u32 |
| `+0xC8` | `+0xF8` | char (→ `p+0x17C`) |
| `+0xCC` | `+0xFC` | **fire-profile id** (selects the projectile spec, `0x141D18AD0`) |

**Minimum to send**: the whole 0xD0 record `L` from each entry minus pointers (it is plain data
except `L+0x00` / `L+0x08` header bits): the three GUIDs `+0x38/+0x48`, `+0x28/+0xB8` (or clear the
target), the floats `+0x68..+0xA8`, bytes `+0xB9..+0xBC`, `+0xC0/+0xC4/+0xC8/+0xCC`. Replace the
shooter (`+0x08..+0x20`) on the receiver.

## 2. The weapon slot `W+0x3E40` (0x38 B, same layout on server/client) [code]

Filled only by `SetWeaponSlot(slot, &weapon, &ammo)` `0x1428283B0`:

| Off | Field |
|---|---|
| `+0x00` | weapon handle (refcounted, `+0x28` item) |
| `+0x08` | ammo handle |
| `+0x10` | **WeaponData** = `0x1423F44C0(item)`: first part's type → `0x1423F2C30(partType)`, else `type+0x1A8` (when `type vf+0x30` or `0x14244C2F0(type)` and `type+0x128 ∈ {6,8}`) |
| `+0x18` | **fire profile** = `*(WeaponData+0x38)[i]`, `i = *(WeaponData+0x60)[ammoSlot*0x80+0x48]` (if ≥0) else `item+0x148 → +0x3C`; `i < WeaponData+0x40` |
| `+0x20` | weapon item **type** (`item+8`; `+0xC8/+0xD0` type GUID) |
| `+0x28` | 0 |
| `+0x30` | profile index `i` |
| `+0x34` | ammo slot (`*(item+0x148)+0x3D`, set by `0x14269E430(item+0x148, &ammo)` = index of the ammo currency key in `WeaponData+0x60` entries, key `entry+0x10` vs `ammoType+0x1A8 +0x18`) |

Who calls it on the server: `PutWeaponInHands(W, &weapon, &ammo)` `0x14EE88B00` (via stub `jmp`
at `0x142830AC0`; sets `item+0x148` ammo, slot, `W+0x3F64 = ok`, `W vf+0x138`), called from
`EquipToHands(W, &weapon, &ammo)` `0x14EDCA470` = **W vfunc +0x80** (stub `0x1427F40B0`), which also
calls the **inventory** `vf+0x58` on both items and stats `0x141F88F20`. Holster: `0x14EDAD290`
(stub `0x1427EB3E0`) sets the slot to the empty handle `0x14981ED70`. Ammo switch: `0x1427F43C0`.

## 3. Server projectile construction [code]

In `0x140EC09F0` per entry (after the checks of weapons.md §5):

```
target  = default 0x60-byte target block copied from 0x148DFB3A0 (or resolved from L+0x28 when L+0xB8)
profile = 0x141D18AD0(slot+0x18 /*fire profile*/, &L.id)   // profile+0xD0 map by id, else profile+0xB8
CreateProjectile(&p, slot /*W+0x3E40*/, ammoData /*ammoType+0x1A8*/, profile, agent, &L.id, L.charge)   // 0x142856F30
ApplyLaunch(&p, &L, &target, 1)                                                                        // 0x142903380
p+0x88 (u64) = 0x140EA9360(W, p+0x88, agent)      // latency compensation
p+0x1A6 (byte) = 0 / 1 (W vf+0x108, timing)
p+0x88 = 0x14288E130(0x1427BBBC0(W) /*stat 0x2F*/, p+0x9C, p+0xC4, p+0x200)    // flight time
0x14288E1B0(&p, profile)                           // spread
AddProjectile(mgr = *(world+0x1A0), &p)            // 0x140B0EB60 = mgr vf+0x20
then destruct p (refs at p+0, p+8, p+0x1D8, p+0x1E0, two 0x20 blocks)
```

`CreateProjectile` reads from the **agent**: `+0x28` handle (instigator, `p+0`), `+0x510`, `+0x514`
(2 = player: damage range from `0x1428CFF20/0x1428CFCD0` scaled by charge curve `profile+0x100`),
`+0x6C8` stats (0x66, 0x67, 0x30, 0x2F, 0x31), `+0x1A8`. From the slot: `+0x10` (`0x1427A8EF0`:
`WeaponData+0x60[slot+0x34]+0x70`), `+0x18` (`+0x388/+0x38C`), `+0x20` (type GUID), `+0x34`.
**It never dereferences `slot+0x00/+0x08`.** `ammoData+0x401` → `p+0x208`.

`AddProjectile 0x140B0EB60(mgr, p)`: if the instigator is a player (`+0x514 == 2`) it **returns 0
when `agent+0x250` is null** (clones have a W — fine), `0x140E0CCA0`, an event `0x14098CDC0` with
the instigator handle; `new 0x3B0` → `0x1428568C0(obj, p)`; list `mgr+0x80` (non-player) or
`mgr+0x90` (player); **`0x14287C970(mgr+0x10, obj)` appends the 0xD0 launch record for the
broadcast**; `0x14289B3E0`, `0x1429631C0`, `0x142882650`.

## 4. Client side: how others see arrows [code]

`0x1435B83F0(ctx, msg)`: `msg+0x28/+0x30` launch records (0xD0), `+0x38/+0x40` (0xA0, `0x143E50870`),
`+0x48/+0x50` (0x38, `0x143E506B0`), `+0x58/+0x60` (0x40, `0x143E50910`) — the last three are
presumably impacts/removals **[inferred]**. Per launch record:

1. `a = 0x143686C90(ctx, 0x1428E33A0(L+8))` (shooter client agent); skip if `a+0xCE9`.
2. ammo type (`L+0x48`) kind 3, stackable `+0x28 == 1`.
3. `L+0xBA == 0`: table `*(*(ctx+0x18)+0x360)` keyed by weapon-type GUID → `new 0x210`,
   `0x1428577B0(obj, id, ammoData, entry, 0, 0)` (no shooter weapon needed).
4. `L+0xBA != 0`: weapon type kind 2: needs `a` and `RW = *(a+0x250)` with `0x1427D2560(RW+0x3E40)`
   and `0x14244AFF0(*(RW+0x3E40)+0x28 item, &L.weaponType)`; then `CreateProjectile(new 0x210,
   RW+0x3E40, ammoData, 0x141D18AD0(*(RW+0x3E58), &L.id), a, &id, L.charge)`, `0x142903380(obj,
   L, &target, 0)`, `client mgr = *(*(ctx+0x28)+0x1A0)` vf `+0x20`, `0x1434D7390(obj, 1)`.
   Kind 5 (throwable) → `0x142857440(new 0x210, type+0x1A8, ammoData, a)`.

So the arrow the receiver sees is the **receiver client's own simulation**, drawn only if the
clone's replica holds a compatible weapon in hands.

Launch record ctor `0x142852DB0(L)`: `+0x00` vtable `0x145F6C800`, `+0x08` vtable `0x145F6C7E8`
(shooter ref), `+0x10/+0x18` null GUID, `+0x20` 0, `+0x28..+0x67` null GUIDs (`0x149A832E8`),
`+0xB8` u32 `0x10000` (i.e. `+0xBA = 1`), `+0xC8 = 0xFF`, `+0xCC = -1`. Shooter lookup
`0x1428E33A0(L+8)` returns `L+0x10` (the GUID) unless `L+0x20` is set; `0x143686C90(ctx, &guid)`
finds the client agent by **entity GUID** in `*(*(ctx+0x28)+0x100)` / `+0xD0`.

The server projectile manager vtable is `0x145914BD0` (slot `+0x20` = `0x145914BF0` →
`0x140B0EB60`) **[code: the only reference to 0x140B0EB60 is that slot]**.

## 5. Recipes

### Sender (both recipes) — in the existing `LaunchRequest` hook (server thread, own `W`)

Before calling the original, per entry `e = ((uintptr_t*)*(msg+0x30))[i]`, `i < *(int*)(msg+0x38)`:
copy the 0xD0 bytes at `e+0x30` (`L`). Also send once per shot (from the real player's `W`):
`profIdx = *(u32*)(W+0x3E70)`, `ammoSlot = *(u32*)(W+0x3E74)`, and the **data type GUID**: the
item type whose `+0x1A8 == *(W+0x3E50)` — the weapon type `T = *(W+0x3E60)` if
`*(T+0x1A8) == *(W+0x3E50)`, else the first part's type
(`item = *(*(W+0x3E40)+0x28)`, `part = **(item+0x40)`, `*(*(part+0x28)+8)`); the GUID is at type
`+0xC8/+0xD0`. ~0xF0 bytes per arrow.

### Recipe V — visuals only, receiver client, no server state (do this first)

1. MinHook `0x1435B83F0(ctx, msg)` (client thread). Remember `ctx` on the first call (the local
   player's own arrow comes back through it, as does any NPC arrow) and call the original.
2. On the same thread, for each queued remote arrow: replica `R` of the sender, `RW = *(R+0x250)`.
   Require `0x1427D2560(RW+0x3E40)` (weapon slot valid) — if not, see step 3.
   Build `alignas(16) uint8_t L[0xD0]` = received record; then `L+0x00 = base+0x5F6C800`,
   `L+0x08 = base+0x5F6C7E8`; shooter `L+0x10/+0x18` = the replica's entity GUID
   (`*(*(R+0x28)+0x18/+0x20)`), `L+0x20 = 0`; clear the target (`L+0x28` null GUID, `L+0xB8 = 0`);
   keep `L+0xBA = 1`. Message: `uint8_t m[0x70] = {}`; `*(void**)(m+0x28) = L; *(u32*)(m+0x30) = 1;`
   (other arrays zero). Call the original `0x1435B83F0(ctx, m)` in `__try`.
3. If the replica's slot is empty (Recipe A put the bow only in the loadout): fill it with the pure
   setter `SetWeaponSlot(RW+0x3E40, &loadout[+0x10], &loadout[+0x18])` `0x1428283B0`
   (`loadout = *(RW+0x3E88)`) **[inferred: no client caller seen; it only writes the 0x38-byte slot
   and the item's `+0x148 → +0x3C` byte, and the client items share the item base layout]**. It also
   makes Recipe B's tracers work. Check the weapon type matches `L+0x38` (`0x14244AFF0(item, L+0x38)`).

Result: the receiver's client simulates the arrow from the clone's bow (flight, impact FX). No damage.

### Recipe S — real server projectile fired by the clone (receiver server thread)

No inventory, no clone `W` state; everything comes from item **types**:

```cpp
ctx  = 0x14094F460();                          // server context (global)
reg  = *(*(ctx + 0x38) + 0x218);               // = 0x1409403C0(*(ctx+0x38))
wT   = 0x1423C0630(reg, &L[0x38]);             // weapon type   (kind +0x128 == 2)
aT   = 0x1423C0630(reg, &L[0x48]);             // ammo type     (kind 3)
dT   = 0x1423C0630(reg, &dataTypeGuid);        // data type
WD   = *(dT + 0x1A8);  ammoData = *(aT + 0x1A8);              // ammoData+0x28 must be 1
if (profIdx >= *(int*)(WD+0x40)) stop;
prof = (*(uintptr_t**)(WD + 0x38))[profIdx];
alignas(16) uint8_t slot[0x38] = {};
*(void**)(slot+0x00) = *(void**)(base+0x981ED70);   // empty handles (never read by CreateProjectile)
*(void**)(slot+0x08) = *(void**)(base+0x981ED70);
*(uintptr_t*)(slot+0x10) = WD; *(uintptr_t*)(slot+0x18) = prof; *(uintptr_t*)(slot+0x20) = wT;
*(u32*)(slot+0x30) = profIdx;  *(u32*)(slot+0x34) = ammoSlot;
int id = *(int*)(L+0xCC);
spec = 0x141D18AD0(prof, &id);
alignas(16) uint8_t p[0x210];
CreateProjectile(p, slot, ammoData, spec, cloneAgent, &id, *(float*)(L+0xA8));   // 0x142856F30
uint8_t target[0x60]; memcpy(target, base+0x8DFB3A0, 0x60);   // + addref *(target) if non-null
ApplyLaunch(p, L, target, 0);                    // 0x142903380; 0 = launch time "now"
uintptr_t fakeW[2] = {0, cloneAgent};
*(u64*)(p+0x88) = 0x14288E130(0x1427BBBC0(fakeW) /*float*/, p+0x9C, *(float*)(p+0xC4), *(float*)(p+0x200));
0x14288E1B0(p, spec);
mgr = *(world + 0x1A0);  (*(fn**)(*mgr + 0x20))(mgr, p);     // AddProjectile 0x140B0EB60
// cleanup as the handler: release (0x143261190) p+0x150 if byte p+0x168, p+0xF0, p+0xE8, p+0x08, p+0x00
```

`world = (*(vf**)cloneAgent)[0x108/8](cloneAgent)`. The handler's own refcount/target handling is in
§3. `L+0x68..+0xA4` are world positions/velocities from the sender: if the clone's position lags,
the arrow starts where the sender was — that is correct for an arrow.

What follows **[code for the broadcast, inferred for hits]**: the 0x3B0 server projectile flies and
hits on the receiver's server (NPCs/animals/world, with the clone as instigator, charge-scaled damage
from the clone's player stats); the manager broadcasts the 0xD0 record with shooter = clone GUID and
`+0xBA = 1`, and the receiver's client draws it **only if the clone's replica slot is valid** (Recipe V
step 3). Damage to the local player: both are players → probably blocked by the friendly rules
(weapons.md §6); not traced for projectiles.

Pick: **V first** (visual, zero server risk). Switch to S when hits on NPCs should be real; never use
both for the same arrow (S already makes the receiver's client draw it).

## 6. Addresses and patterns (each unique in `afop.exe` and `afop_dump.exe`, same VA)

| Function | VA | Pattern |
|---|---|---|
| CreateProjectile(p, slot, ammoData, spec, agent, &id, charge) | `0x142856F30` | `48 8B C4 53 48 83 EC 60 48 89 68 08 48 8B D9` |
| ApplyLaunch(p, L, target, useLTime) | `0x142903380` | `48 8B C4 48 83 EC 78 48 89 58 10 48 8B DA` |
| server AddProjectile (mgr vf+0x20) | `0x140B0EB60` | `40 55 53 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 60` |
| SetWeaponSlot(slot, &w, &a) (protected stub) | `0x1428283B0` | `E9 ? ? ? ? 08 07 CC` |
| FireSpec(profile, &id) (stub) | `0x141D18AD0` | `E9 ? ? ? ? 80 E9 EB` |
| **client OnProjectilesLaunched(ctx, msg)** | `0x1435B83F0` | `48 8B C4 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 56 48 8D A8 98` |
| LaunchRecord ctor | `0x142852DB0` | `48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 41 08 48 8B 05 ? ? ? ? 48 89 41 10 48 8B 05 ? ? ? ? 48 89 41 18 C6 41 20 00` (+ more, see sig) |
| BuildLaunchRecord(proj, L) | `0x1429575C0` | `48 83 EC 18 48 8B 41 20` |
| FindItemType(reg, &guid) (stub) | `0x1423C0630` | `E9 ? ? ? ? CC CC CC CC CC CC CC CC CC CC CC 48 83 EC 08 44 8B 49 50` |
| server context getter | `0x14094F460` | `48 8B 05 ? ? ? ? 48 85 C0 74 08 48 8B 80 90 00` |
| registry getter (`+0x218`) | `0x1409403C0` | `48 8B 81 18 02 00 00 C3` |
| flight time | `0x14288E130` | `0F 57 E4 0F 28 E8 F3 0F` |
| spread | `0x14288E1B0` | `48 89 5C 24 08 57 48 83 EC 50 48 8B FA 0F 29 74 24 40 8B` |
| W stat 0x2F (`(W)`, uses `W+8`) | `0x1427BBBC0` | `48 83 EC 28 48 8B 41 08 48 8D 54 24 30 45 33 C0 48 8B 88 C8 06 00 00 C7 44 24 30 2F` |
| WeaponData(item) | `0x1423F44C0` | `40 53 48 83 EC 20 48 8B D9 48 8B 49 08 48 8B 01 FF 50 30 84 C0 74 29` |
| handle release | `0x143261190` | `40 53 48 83 EC 20 8B 41 08 48 8D` |
| PutWeaponInHands(W, &w, &a) | `0x14EE88B00` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 48 89 CB 4C` |
| EquipToHands (W vf+0x80) | `0x14EDCA470` | `48 89 5C 24 08 48 89 74 24 18 57 41 56` |
| slot valid | `0x1427D2560` | `48 83 79 18 00 74 19 48` |
| weapon-type compatible(item, &guid) | `0x14244AFF0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 59 40 48 8B F2 8B 41 48` … (long; unique) |

Data: launch-record vtables `0x145F6C800` / `0x145F6C7E8`; server projectile manager vtable
`0x145914BD0`; default target block `0x148DFB3A0` (0x60 B); empty handle `*(0x14981ED70)`; null GUID
`0x149A832E8`. Stub patterns (`E9 …`) belong to the protector: valid for this build only.

## 7. Risks / open points

1. Whether the replica's slot `RW+0x3E40` is filled after Recipe A is still unproven (weapons.md §9.1);
   the "shots dropped: no weapon in hands" trace in `weapons.cpp` answers it in game. The client
   fills it in code not found (no client caller of `0x1428283B0`); step 3 of Recipe V is the fallback.
2. `L+0x10/+0x18` must be the GUID under which the receiver's client knows the clone's replica
   (`0x1409467B0` on `*(clientWorld+0x100)`) — assumed equal to the server clone's entity GUID.
3. Recipe S: the bow's data type (first part vs weapon type) must be right, else `prof` is wrong
   (wrong arrow model/speed) — check `*(dT+0x1A8)` non-null and `profIdx < WD+0x40`.
4. Recipe S on the server thread only; the 0x3B0 projectile's hit/damage path (friendly checks,
   damage to the local player) was not traced.
5. `CreateProjectile` for players reads damage range stats on the clone (`0x1428CFF20/CFCD0`), so
   the clone's level/stats shape the damage.

## 8. First in-game test

Log only, then Recipe V:
1. Hook `0x1435B83F0` (log + original): print `ctx`, `*(u32*)(msg+0x30)`, and per record the
   shooter GUID `L+0x10`, `L+0xBA`, weapon/ammo GUIDs, `L+0xCC`. Fire your own bow, watch an NPC
   archer: confirms the record layout and that the handler sees all arrows.
2. On the receiver, each frame for the remote replica print `0x1427D2560(RW+0x3E40)` and
   `*(*(RW+0x3E40)+0x28)` while the sender holds the bow.
3. Recipe V with one received record. Expected: an arrow flying from the remote character toward
   where the sender aimed. If step 2 said "slot empty", do Recipe V step 3 first.
