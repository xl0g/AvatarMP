# Guest requests: mounts, riding movement and on-foot movement (static analysis)

Same build and conventions as `mounts_v4.md` / `mounts_v3.md` / `riding.md` (image base
`0x140000000`, read in `afop_dump.exe`; RVA = VA − `0x140000000`). **[code]** = read in
decompiled/disassembled code, **[inferred]** = deduced. Nothing here was run in game. Report of
2026-11-19.

Goal: treat each remote player as a co-op **guest** of our in-process server, i.e. give our fake
`RServer_Client` clones the same inputs a real guest's game sends, and let the host code do the rest.

## 0. Summary

1. **A guest's movement is not a "net event". It is replicated state: the guest's own client writes
   the movement block of its agent, and the server runs a registered receiver for it.** Each client
   agent context's slot 32 writes "its" block into the agent's replication container
   (`*(agent+0x7A8)`) every frame: on-foot `0x1499A12B0`, riding `0x1499A13C8`, flying
   `0x1499A13A0`, swimming `0x1499A13E8`. The **same writer functions run on the client (local
   player) and on the server** (server-driven players such as our clones), and the server has one
   receiver per block **[code]**:

   | Block (desc global) | Writer (ctx slot 32, client and server) | Server receiver `(recv, hdr, block)` |
   |---|---|---|
   | on foot `0x1499A12B0` | `0x141F87C00` | `0x141082D00` |
   | ground riding `0x1499A13C8` | `0x142968B90` | `0x1410849E0` |
   | flying (ikran) `0x1499A13A0` | `0x142968040` | `0x1410825B0` |
   | swimming `0x1499A13E8` | (not read) | `0x141081170` |

   `recv = *(agent+0xBC8)` (= player component `+0xB7B0`, `*(recv+8) == agent`) **[code]**. The
   receivers write the server agent's character state (`cs = *(agent+0x1A8)`): rider transform
   `*(cs+0x28)`, look filter `*(cs+0x30)`, stance, and the riding/flying state `rs = *(cs+0x50)` /
   `fs = *(cs+0x48)`, including the **mount's world matrix** `rs+0x90..+0xCF`.
2. **The server moves the guest and its mount from that state, natively** **[code]**:
   - on foot: server default context Update `0x14150B260` puts the agent entity at `*(cs+0x28)+0x50`
     with the look yaw;
   - riding: server riding context Update `0x14150B510` puts the rider entity at `*(cs+0x28)+0x50`;
   - **mount**: the mount NPC has its own *ridden* context (built in `CreateNpcAgent` `0x140CB66D0`
     when `cfg+0x7A8` is 0/1). Ground: vtable `0x145AF5170`, Update `0x14130E0D0` =
     `CharState_SetTransform(mountCs28, riderRs+0x90)` + `Entity::SetTransform(mount, riderRs+0x90)`
     every tick. Flying: vtable `0x145AF5058`, Update `0x14130DFE0`, same from `fs+0x90` (skipped in a
     blocked area).

   That explains the earlier tests: after `MountUp` the mount "froze where it was linked" (`rs+0x90`
   was written once by `MountUp` and never again), and the native-mode clone "stayed at its creation
   point" (nobody wrote `*(cs+0x28)`). Our `PlaceEntity`/`SeatOnMount` fought the game's own writers.
3. **Mount requests from a guest are replicated "event" types on the player's MC**, registered by
   `0x140AA8680(mc)` (`mc = *(agent+0x278)` = player component `+0xB820`) **[code]**:
   - **mount up**: event `0x1499A0D10` → `MountUpRequest(mc)` `0x140B3EFE0`: not mounted → slot 0
     (banshee) if it holds a live agent, else slot 1 (direhorse) → `0x140B7C210` →
     `MountUp(agent, mount, &6)`. The client sends it from `0x1440E29F0` (vtable `0x14633F858`).
   - **dismount**: event `0x1499A0CD0` → `DismountRequest(mc)` `0x140B3E530` (inlined `Dismount`).
     The client sends it from the local flying context (`0x1440DC7B0`, Exit `0x1440F22C0`,
     `0x14420D870`). No client sender of it exists for the direhorse. The ground dismount is most
     likely driven by the riding state carried in the riding block (`rs+0x188`/`+0x1A5`), whose
     server state objects end in `Dismount` (`0x140C122E0`) **[inferred]**.
   - **call ikran (whistle)**: a request net event (handler table `0x14095DD60`, id
     `*(u16*)0x148DCB250`) → `0x140954670` → `BansheeCallRequest(mc, req)` `0x140B3D340`
     (mounts_v3 §3.3).
4. **What the host does at mount-up and what observers get** **[code]**: `MountUp` `0x140B7C270` sets
   the replicated MC block on both sides (partner GUID, type, mountUpType). It copies the mount matrix
   into the rider's `rs`/`fs + 0x90`. **For a direhorse it also hands the mount's controller to the
   rider**: it saves `mount+0x488` into `riderMC+0x260+type*0x50`, then calls `mount->vfunc[0x250]
   (mount, *(rider+0x488))` (`0x140D706F0` → `0x141F63AE0`: `mount+0x488 = h`, listeners at
   `mount+0x160`; the replicated header `*(mount+0x1A0)+0x28` gets `+0x10` = controller GUID and
   flag `|2`). Dismount restores it. Observers get the MC block (`MC_OnReplicated` `0x143E1C5B0`),
   mode-2/3 snapshots from the riding/flying block, and run the remote riding/flying context
   (riding.md).
5. **Injection design (§5)**, in order of confidence:
   - **[high]** direhorse: owned mount + `MountUp` (or `MountUpRequest`) once. Then on **every
     server tick** call `RidingRecv(*(clone+0xBC8), &hdr, blk)` with the sender's riding block
     values. No `PlaceEntity`/`Teleport` of the clone or of the mount, no client hack. Dismount:
     `DismountRequest(cloneMC)`.
   - **[medium-high]** on foot: `OnFootRecv(*(clone+0xBC8), &hdr, blk)` every tick instead of the
     5 Hz `Teleport`, and no per-frame `PlaceEntity` of the replica on observers.
   - **[medium]** ikran: same with `FlyingRecv` and slot 0; the server flying context is more
     complex (blocked areas dismount, §4.3).

## 1. Guest → host messages

### 1.1 Two transports [code]

- **Request net events** (`CreateNetEvent(id)`, per-message vtables): the client's event queue on
  `RServer_Client+0x718` (coop.md §1). Server handlers are registered by `0x14095DD60` in the realm
  table (`0x1498B0510` server / `0x1498B0500` client, indexed by `*(u16*)msgIdGlobal`). Each entry
  is a 0x30-byte object with `[3]` = handler `(ctx, msg, agent) → u8`. 71 handlers are registered
  (list: §6.3). The only one that is about mounts is the banshee call
  (`*(u16*)0x148DCB250` → `0x140954670` → `BansheeCallRequest(*(agent+0x278), msg)`).
- **Replicated types on the agent's container** `C = *(agent+0x7A8)`:
  - the client creates a message of a type with `0x142A7BD90(C, desc)` (factory table
    `*(0x1499A25E0) + id*0x50`, slot `+0x40`) and sends it with `0x142A7C5D0(C, &C[0x2F8..0x307],
    msg)` (sequence `C+0x330`, outgoing queue `C+0x60`, local loopback `C+0x2D0` → `0x142A86510`);
  - **state blocks** (`GetBlock(C, id)` `0x14094D4E0`, value V / dirty byte V−8 / listener V−0x10,
    `0x14090A9B0` marks dirty) carry movement;
  - server listeners are registered with `0x142A7BB40(C, &desc->+0xD4, listener, list, …)`. List
    `C+0xC0/+0xD0` holds state-block listeners, `C+0xA0/+0xB0` event listeners.
  - Dispatch (seen in the loopback `0x142A86510`): `listener->vfunc[0](listener, &hdr, msgOrBlock)`.
    `hdr` is 0x50 bytes: `+0x00`/`+0x10` = `C+0x2F8` 16-byte id (twice), `+0x20`/`+0x28` = time
    (`(*(C+0x50))(*(C+0x58), C+0x10, …)`), `+0x44` = 1, the rest 0. The bound functor is then
    called as `fn(boundObj, &hdr, msg)`. **The receivers read only `hdr+0x20` (time)**.

### 1.2 Player movement receivers (`0x14101EF50(recv)`, `recv = pc+0xB7B0`) [code]

Registration order (desc → receiver): `12B0`→`0x141082D00`, `13A0`→`0x1410825B0`,
`13C8`→`0x1410849E0`, `13E8`→`0x141081170` (all on list `+0xC0`); `1410`→`0x141083350`,
`1430`→`0x141083370`, `1450`→`0x141080F80`, `1470`→`0x141085BE0`, `1488`→`0x141080FF0`,
`1498`→`0x141080FC0`, `14C0`→`0x141085050`, `14E8`→`0x1410842B0`, `16B8`→`0x141083390` (list `+0xA0`,
events: meanings not read; candidates for jump/land/traversal events). Further event functors are
registered through `0x140FA2900…0x140FA3CB0` (`0x141081020`, `0x141083380`, `0x141081060`,
`0x1410819A0`, `0x141081760`, `0x1410817F0`, `0x141081810`, `0x141081930`, `0x1410819C0`).

Pointers **[code]**: player component `pc = *(agent+0x688)`; in its init
(`0x140C5A8EC`): `agent+0xBC8 = pc+0xB7B0` (receiver object, ctor `0x140FAC310(obj, agent)`),
`agent+0x278 = pc+0xB820` (server MC, ctor `0x140A29440`), `agent+0xBC0 = pc+0xBB80`,
`agent+0x280 = pc+0xBB90`. `0x140C98E90` calls `0x140AA8680(pc+0xB820)` and `0x14101EF50(pc+0xB7B0)`.
`PlacePlayerAgent(agent,…)` `0x140D73620` is `jmp 0x14114A0E0` on that same receiver object.

### 1.3 On-foot block (`0x1499A12B0`) — writer `0x141F87C00`, receiver `0x141082D00` [code]

Writer (slot 32 of the default context, vtable `0x145B75E70` on the server; runs only when
`agent+0x510 != 2 && agent+0x514 == 2`). `s28 = *(cs+0x28)`, `look = *(cs+0x30)`,
`plat = *(cs+0x38)`:

| Block value | Type | Source (writer) | Receiver use |
|---|---|---|---|
| `+0x48` | v3 | entity pos `agent+0x94` (or `*(cs+0x40)+0x18` if `+0x14`) | builds `s28` matrix with yaw `+0x190` → `CharState_SetTransform(s28, m)` `0x14295D5D0` |
| `+0x68` | f2 | look yaw/pitch `look+0x34/+0x38` | `Filter_Reset(look+8, {yaw,pitch,0})` `0x14114A2E0` |
| `+0x80` | i32 | stance `cs+0xF8` | `CharState_SetStance(cs, &v)` `0x142957EA0` |
| `+0x98` | u8 | `0x1428F8F10(s28)` | `0x142957000(s28, v)` |
| `+0xB0` | u8 | `0x1428F7E40(s28)` | `0x142956FC0`; also in the history ring |
| `+0xC8` | u8 | `0x1428F6E20(s28)` | `0x142956F50` |
| `+0xE0` | u8 | `0x1428F6CF0(s28)` | `0x142956EC0` |
| `+0xF8` | i32 | `0x1428D7D50(s28)` | `0x142956D50` |
| `+0x110` | i32 | `0x1428CED20(s28)` | `s28->vfunc[0x18]` |
| `+0x128` | i32 | `0x1428E7890(s28)` | `0x142956D60`; when its sign changes: world event `0x14098C080(…, 2)` |
| `+0x160` | f2 | `0x1428E2B60(s28)` | `0x1429580B0` |
| `+0x178` | i32 | `0x142888AE0(agent)` | not read |
| `+0x190` | f | heading (atan2 of the transform) | yaw of the rebuilt matrix |
| `+0x1A8` | i32 | `s28+0x120` | `s28+0x120` |
| `+0x220` | i32 | `0x1428DAF00(s28)` | `0x1429571B0` |
| `+0x238` | u8 | `0x1428F5950(s28)` | `0x142956EA0` |
| `+0x250/+0x268/+0x280` | u8 | `0x1428F6FA0/0x1428F6E50/0x1428F9060(look)` | `+0x268`→`0x142956F80`, `+0x280`→`0x142957060` |
| `+0x2E0` | struct | (writer not read past `+0x280`) | `0x14295F450(look, blk+0x2E0)` |
| `+0x390` | u8 | `s28+0x189` bit 6 | `s28+0x189` bit 6 |
| `+0x3A8/+0x3B0` | GUID | platform (`plat+8/+0x10`) | `plat+8/+0x10`; null → `plat+0x24 = 0` |
| `+0x3C8` | v3 | platform-local pos | `plat+0x18..` |
| `+0x3E8` | f | platform heading | `plat+0x34` |

Receiver guards: returns at once if the teleport controller is active (`*(agent+0x6A8)` and
`0x141DACB80`) or **if `IsMounted(mc)`** (`0x1428F7CD0`). At the end: history ring
`0x140BC0C90(recv+0x18, hdr+0x20, pos, blk)`, gameplay copy of the look into `*(cs+0xD8)`
(`0x1428E2010`), and the fall tracker `0x140EC24F0(*(agent+0x7E8), blk)`.

Server default context Update `0x14150B260`: `pos = *(cs+0x28)+0x50` (moving-platform transform
`0x1414F8830`), `yaw = look+0x34`, `Entity::SetPosition` `0x142E02530`, `Entity::SetRotation`
`0x142E023D0`; plus a ground snap for crouch states (`0x140D73620`). **So on the server the
character state, not the entity, is the source of truth.**

### 1.4 Ground riding block (`0x1499A13C8`) — writer `0x142968B90`, receiver `0x1410849E0` [code]

Writer layout: mounts_v2 §1.1. Receiver (no guard at all):

| Block | → server state |
|---|---|
| `+0x80` v3 rider pos, `+0xA0` v3 rider euler | rebuilt 4×4 → `CharState_SetTransform(*(cs+0x28), m)` |
| `+0x60` v3 look | `Filter_Reset(*(cs+0x30)+8, blk+0x60)` |
| `+0xC0` v3 mount pos, `+0x100` v3 mount euler (= sender `rs+0x80`) | `SetRidingMountPose(rs, +0xC0, +0x100)` `0x141147490` (→ `rs+0x90..+0xCF`), `rs+0x80 = +0x100` |
| `+0x48` i32 stance | `CharState_SetStance(cs, …)` |
| `+0x1D0/+0x1A0/+0x1B8/+0x1E8` f | `rs+0x10/+0x08/+0x0C/+0x14` (speeds) |
| `+0x140/+0x158` i32 | `rs+0x188` (riding state id) / `rs+0x18C` |
| `+0x170` f, `+0x188` u8, `+0x200` f | `rs+0x1A0`, **`rs+0x1A5` (state counter)**, `rs+0x19C` |

Then the history ring `0x140BC0D30(recv+0x18, hdr+0x20, pos)`, `0x142956D60(s28, 0)` and the
gameplay look copy. Not read: `+0xE0` (mount euler from the matrix), `+0x120…`, `+0x218/+0x230/+0x248`.

Server riding context Update `0x14150B510` (mounts_v3 §1): rider entity ← `*(cs+0x28)+0x50`, heading
← look; `Locomotion_SetState(ctx+0x50, rs+0x188)` when `rs+0x1A5` changed; `Locomotion_Update`;
`PlacePlayerAgent(agent, rs+0xC0, atan2(rs+0xB0, rs+0xB8), 3)`. It leaves the context
(`0x140B95060`) when `!IsRidingGroundMount(agent)` or when the partner doesn't resolve.

### 1.5 Flying block (`0x1499A13A0`) — writer `0x142968040`, receiver `0x1410825B0` [code]

| Block | Source (writer) / receiver target in `fs = *(cs+0x48)` |
|---|---|
| `+0x30` i32 | stance `cs+0xF8` |
| `+0x48` i32 | `fs+0x250` |
| `+0x60` v3 | look (`*(cs+0x30)+0x34…`) → `Filter_Reset` |
| `+0x80` v3, `+0xA0` v3 | rider pos / rider euler → `CharState_SetTransform(*(cs+0x28))` |
| `+0xC0` v3, `+0xE0` v3 | mount pos / mount euler → `SetRidingMountPose(fs, +0xC0, +0xE0)`; `+0xC0` also to `0x1427F5E80(*(fs+0x1B8))` |
| `+0x100` v3 | `fs+0x80` |
| `+0x120/+0x138/+0x150` f | `fs+0x1E8/+0x1EC/+0x1F0` |
| `+0x168` | `0x14204AE50(fs+0x120, …)` |
| `+0x1E0..+0x1F7` | `fs+0x188/+0x18C/+0x190/+0x194/+0x198(8)` |
| `+0x208/+0x220/+0x238` f | `fs+0x08/+0x0C/+0x10` |
| `+0x250/+0x268/+0x280/+0x298/+0x2B0` f | `fs+0x1F4/+0x1F8/+0x1FC/+0x14/+0x200` |
| `+0x2C8` i32 | `fs+0x22C` (bit 0 change → stat event 0x23) |
| `+0x2E0/+0x2F8/+0x310/+0x328` u8 | `fs+0x228/+0x229/+0x2D8/+0x2D9` |
| `+0x340` u8 | writer only |

### 1.6 MC request events (`0x140AA8680(mc)`) [code]

| Desc | Server handler `(mc, ev)` | What it is |
|---|---|---|
| `0x1499A0D10` | `0x140B3EFE0` | **mount up**: own mount, slot 0 first, `MountUp(&6)` |
| `0x1499A0CD0` | `0x140B3E530` | **dismount** (inlined `Dismount`, saves the mount pose in `mountMC+0x330..`, restores the direhorse controller, `0x140BF9FF0(riderMC, &type)`) |
| `0x1499A1838` | `0x140B3FA20` | `ev+0x68` state (2/3), `ev+0x30` GUID vs `mc+0x2E8`; stores `mc+0x2F8` (mount interaction progress, **[inferred]**) |
| `0x1499A2210` | `0x140B41700` | uses `*(mc+0x228)+0x168` flag (pending call/accept, **[inferred]**) |
| `0x1499A2228` | `0x140B3B6A0` | `ev+0x30` u8 × setting → stat/damage call `*(agent+0x6F0)` vfunc `+0x78` |
| `0x1499A0D58` | `0x140B3B590` | id → `0x141E1AA80` / `0x140EF2EC0` |
| `0x1499A0D90` | `0x140B3B400` | list of ids → `0x141E1ABC0` |

Event payloads start at `+0x30` (`+0x18`/`+0x20` = event header). Mount up and dismount carry
**no payload**.

## 2. How the host spawns and owns a guest's mount

### 2.1 Slots [code]

`S_t = mc + 0x238 + t*0x50` (t: 0 banshee, 1 direhorse):

| Off in `S_t` | Absolute | Meaning |
|---|---|---|
| `+0x10` | `mc+0x248+t*0x50` | spawn-record handle (`rec = *(h+0x28)`, `agent = *(*(rec+8)+0x28)`) |
| `+0x18` | | GUID |
| `+0x28` | `mc+0x260+t*0x50` | the mount's own controller handle, **saved by `MountUp` while a player rides it (ground)** |
| `+0x30` | `mc+0x268+t*0x50` | running AI order id (approach); cancelled `0x1411CE3C0` before a mount-up |
| `+0x38` | `mc+0x270+t*0x50` | when set at arrival: `0x140A4CC70(*(mountMC+0x228)+0x200)` |

- Spawn (whistle / script / fast travel): `SpawnMountForAgent` `0x140C0B420` → `SpawnPlayerMount`
  `0x140AD5270` (spawn manager `*(mc+0x210)`, record callback `mc+0x1E0`, createMode 3) →
  `AssignOwnedMount(mc, rec)` `0x140A8F810` (mount MC replicated owner `*(mountMC+0x228)+0x40` ←
  rider GUID, `mountMC+0x358` ← rider, slot fill, owned list `*(mc+0x230)` replicated through
  `0x140C262B0`) → approach order → arrival callback `0x140B93C00(mc, &h, &t, …, &arrival)`:
  for t = 1 and arrival 5/6 → `MountUp(…, &arrival)`; for t = 0 and arrival 1..4 (not 3) writes
  `B+0xE0` (mount pos) / `B+0x100` then `MountUp(…, &arrival)`.
  mounts.md §1, mounts_v3 §3.
- Per tick: MC vtable slot 1 `0x140B8C250` (server MC vtable `0x14590E7A8`) runs pending
  fast-travel spawns (`mc+0x2FC..+0x318` → `0x140AFD0D0` → `SpawnMountForAgent`) and per-slot flags
  (`0x140BF9C40`).
- `MountUpOnAgent(riderMC, mount)` `0x140B90850` = `AssignOwnedMount(riderMC,
  AgentToRecord(mount))` + `B+0xE0/+0x120/+0x138` + `MountUp(&0)`. It is called from the script
  nodes `0x1412DB230` / `0x14133CFE0` (not a client request).
- Release: `0x140BD5D80(mc, &t)`.

### 2.2 `MountUp(rider, mount, int* up)` `0x140B7C270` — exact effects [code]

1. `SetMountState(riderMC, mountGUID, &mountMC+0x34, up)` and `SetMountState(mountMC, riderGUID, &-1,
   up)` (`0x140C06DC0`: `mc+0x18/+0x20`, `mc+0x30` via `SetMountType`, replicated `B+0x30/+0x38`,
   `B+0x90`, `B+0xA8`) → the rider's server controller re-selects its context (`SelectContext`
   `0x140C1E9C0`: type 1 → riding idx 8, type 0 → flying idx 7).
2. Mount matrix `mount+0x40..+0x7F` → `rs+0x90..` (t = 1) or `fs+0x90..` (t = 0). t = 0:
   `riderMC+0x328 = 0`; `up == 0` → stat 7.
3. t = 1: `AgentToRecord(mount)` vs `riderMC+0x2F0` (stat 5, store).
4. `0x14093D530(*(*(mount+0x690)+0x2890))` (mount NPC brain).
5. **t = 1 only: controller hand-over** `riderMC+0x260+idx*0x50 = *(mount+0x488)`;
   `mount->vfunc[0x250](mount, *(rider+0x488))` (agent vtable `0x145975C38`, slot → `0x140D706F0`:
   `0x141F63AE0` sets `mount+0x488`, runs the listeners at `mount+0x160`; `0x141F64500` writes the
   replicated header `*(*(mount+0x1A0)+0x28)`: `+0x10..+0x1F` ← GUID at `*(rider+0x488)`, `+8 |= 2`).
   In co-op this makes the guest's client the controller of the direhorse **[inferred from the
   header write; the client-side test of that GUID was not traced]**.
6. `0x141F705C0(*(mount+0x6C8), 0x24)`, "mounted" world events `0x14097AA10` / `0x14098ACB0`.

### 2.3 What replicates to observers

- Rider MC block (`0x1499A1FF8`, `*(mc+0x228)`): partner GUID `+0x30/+0x38`, owner `+0x40` (mount
  side), `+0x50/+0x58` (set by MC slot 1 for non-players), type `+0x90`, mountUpType `+0xA8`,
  `+0xE0`/`+0x100` mount pose at arrival, `+0x120`/`+0x138`, `+0x150`, `+0x168`, call-disabled
  `+0x1C8`. Client `MC_OnReplicated` `0x143E1C5B0` **[code]**.
- Rider movement block of the active server context, **written by the server only when
  `agent+0x510 != 2`** (our clones: 1, logged in mounts_v3). Each received block is a RemotePose
  snapshot of mode 1 (on foot), 2 (riding), 3 (flying) or 4 (swimming) (RemotePose ctor
  `0x143BCA490`). Mode 2 sets `rs+4` and interpolates `rs+0x90`, which triggers the remote riding
  transition `0x1440EA570` → remote riding context (`0x146438CA8`) with
  `Entity::SetTransform(mountReplica, rs+0x90)` and `AttachRiderToMount`. Mode 3 does the same
  for flying (`0x1440E9F80`, `0x146437A58`) **[code, riding.md]**.
- Mount: ordinary NPC replication, plus the replicated header controller GUID (ground).
- For the guest's own movement the server is the relay. For a client-driven player
  (`+0x510 == 2` **[inferred]**) the server does not write the blocks; it forwards what the client
  wrote. For our clone (`+0x510 = 1`, default from the agent ctor `0x140C55380`) the server writes
  them **from the state the receivers fill**. That is exactly the chain we want.

## 3. On foot: native vs. what our clones do

| | Native guest | Our clone today |
|---|---|---|
| Server input | on-foot block from the guest each frame → `0x141082D00` writes `*(cs+0x28)`, look, stance, flags | `Teleport` = movement comp vfunc `+0xC8` `0x141F67EB0`, 5 Hz: `Entity::SetTransform` + `SetRotation` of the entity only, **`cs` untouched** |
| Server move | default ctx `0x14150B260`: entity ← `*(cs+0x28)` | same function, so it reads a `cs` nobody writes; that the clone still moves means the entity transform reaches `cs+0x28` through listeners, or that the clone's default ctx doesn't run **[inferred, verify §7]** |
| Replication | `WriteOnFootBlock` (relay) → mode-1 snapshots at tick rate | `WriteOnFootBlock` from the teleported entity, 5 steps/s |
| Observer | `RemotePose::Update` interpolates, remote controller animates | we `PlaceEntity` the replica every frame to the network pose and copy 504 vars |

**Replace**: the 5 Hz `Teleport` with a per-tick `OnFootRecv` call (§5.3), and drop the replica's
per-frame `PlaceEntity` in `ShowReplica` (the snapshots then interpolate natively). Keep
`PlacePlayerAgent`/`Teleport` only for jumps > ~20 m and respawns. Keep the var copy at first and
A/B it (the blocks carry stance/flags/look but the locomotion graph inputs of remote players were not
traced, remote_player.md §3).

## 4. Riding: native vs. ours, and the ikran

### 4.1 Direhorse, native chain [code]

guest presses mount → event `0D10` → `MountUpRequest(mc)` → `MountUp(&6)` → server riding ctx
(idx 8), mount ridden ctx (`0x145AF5170`) → guest local riding ctx (`0x146438B90`, Update
`0x1440E1AE0`: it simulates the horse from input) writes the riding block (`0x142968B90`) every frame
→ server `RidingRecv` writes rider `cs+0x28`, `rs` (incl. mount matrix) → server: rider entity ←
`cs+0x28` (`0x14150B510`), **mount ← `rs+0x90` (`0x14130E0D0`)**, riding block replicated → observers:
remote riding ctx seats the rider on the saddle bone, mount replica ← `rs+0x90`.

### 4.2 Why our native mode failed [code + earlier logs]

`ProcessMounts` (native toggle) did `MountUp`, then each tick `PlaceEntity(mount, netPose)`,
`SeatOnMount` (copies **the server mount's own** `+0x40` matrix into `rs+0x90`) and `SeatRider`
(the clone's own stale `+0x40` into `cs+0x28`), and `player_clone.cpp` `PlaceEntity`d the clone. So
`rs+0x90` followed our `PlaceEntity` of the mount while the ridden ctx put the mount back to
`rs+0x90`, and `cs+0x28` was the clone's own matrix fed back into itself. No input ever came from
the sender's riding state.

### 4.3 Ikran differences [code]

- `MountUp` t = 0: no controller hand-over, `fs+0x90` gets the matrix, `riderMC+0x328 = 0`.
- Server flying ctx Update `0x14150A7C0` checks `0x14244BB50(agent, riderPos, 0)` and
  `(agent, fs+0xC0, 0)` (blocked area). In a blocked area it doesn't run its body, and the function
  also calls `0x140C122E0` (dismount) **[code for the call; that it is the blocked branch is
  inferred]**. Otherwise it runs a timed state machine (`0x142832B70`, `0x1426A9ED0`), sets the
  rider entity/CharState from a mount attach matrix (`0x1414EF370`) or the look yaw, and calls
  `PlacePlayerAgent(agent, fs+0xC0, …, 2)`.
- Mount: ridden flying ctx `0x14130DFE0` → banshee ← `fs+0x90` unless `fs+0xC0` is blocked.
- Our `CallBlockedHere` hook only changes the result for return address `0x140A9D394`, so these
  calls are unaffected.

## 5. Injection design for the fake client

All on **our server thread**, inside the `WorldOwner::Tick` hook. Calling **before** the original
lets the contexts and slot-32 writers use the input in the same tick; today the hook runs after the
original, which costs one tick. Constants are RVAs (add `gBase`).

### 5.1 Common

```cpp
uintptr_t recv = *(uintptr_t*)(clone + 0xBC8);           // check *(recv+8) == clone
uintptr_t mc   = *(uintptr_t*)(clone + 0x278);           // check *(mc+8) == clone
alignas(16) uint8_t hdr[0x50] = {};
*(int64_t*)(hdr + 0x20) = *(int64_t*)(hdr + 0x28) = **(int64_t**)(gBase + 0x99A1590); // server clock
                                                         // [inferred: receivers only store it in a
                                                         //  history ring; 0x99A1588 is the client one]
alignas(16) uint8_t blk[0x400] = {};                     // our own buffer, NEVER the server's block
// copy the sender's value fields to the same offsets (tables §1.3-1.5), then:
using Recv_t = void(__fastcall*)(uintptr_t recv, const void* hdr, const void* blk);
```

Never pass the clone's own server block (`GetBlock`). The slot-32 writer compares `cs` with that
block to set the dirty bits. If we pre-fill it, nothing is flagged and nothing replicates.

Sender (client thread, our `AnimUpdate` post-hook for the local player): `C = *(lp+0x7A8)`, active
kind from `ctx = *(*(lp+0x388)+0x1C0)`, `ctx->vfunc[0x10]()` (2 on foot, 8 riding, 7 flying,
9 swimming), `blk = GetBlock(C, *(u16*)(*(u64*)(gBase+0x99A12B0/13C8/13A0)+0xD4))` `0x14094D4E0`
(takes a lock, so call it on that thread), then send the value fields only. Sizes: about 150 B on
foot, 120 B riding, 200 B flying. **Zero the platform GUID** (`+0x3A8/+0x3B0`, and its
`+0x3C8/+0x3E8`): entity GUIDs differ between games. The local writer runs only for the active
context, so send the matching kind.

### 5.2 Direhorse (rank: high)

(a) **Give the mount.** Most robust: our `SpawnNpcAt("wildlife_direhorse_friendly_mounted", …)` puppet
(its config must have `cfg+0x7A8 == 1`, which also creates the NPC ridden ctx; check
`*(*(M+0x278)+0x34) == 1`). Wait until its GUID is non-zero, then
`AssignOwnedMount(mc, AgentToRecord(M))` `0x140A8F810` / `0x140D7A400`, so slot 1 owns it. From then
on the record belongs to the clone's MC: release it with `0x140BD5D80(mc, &1)` before
`DespawnNpc`. Alternative: `SpawnMountForAgent(mc, …)`. It is native, but `*(mc+0x210)` must be the
world's spawn manager (riding.md §5: unverified for clones).
(b) **Mount up.** `MountUpRequest(mc)` `0x140B3EFE0` (the guest's exact request: up type 6). It
mounts slot 0 first, so **slot 0 must be empty** (release `0x140BD5D80(mc,&0)`). Or
`MountUp(clone, M, &6)` `0x140B7C270` directly. Validation in the handler: `!IsMounted(mc)`, the slot
agent resolves.
(c) **Every tick while mounted:** `((Recv_t)(gBase+0x10849E0))(recv, hdr, blkRiding)` with the sender's
`+0x48, +0x60, +0x80, +0xA0, +0xC0, +0x100, +0x140, +0x158, +0x170, +0x188, +0x1A0, +0x1B8, +0x1D0,
+0x1E8, +0x200`. Copy `+0x188` (state counter) **as sent**: a change makes the server riding ctx
re-enter the locomotion state. **Remove** `PlaceEntity(it->mount)`, `SeatOnMount`, `SeatRider`, the
clone's `PlaceEntity`/`Teleport` while seated, the 1 s far-teleport of the puppet, the client
`RemotePoseUpdate` hack and `ShowRemoteMount`'s placement while `linked`. Keep copying the mount's
NPC vars for now.
(d) **Dismount:** `DismountRequest(mc)` `0x140B3E530` (needs `IsMounted(mc)`; restores the mount's
controller and saves its pose). Then send on-foot input again: `OnFootRecv` ignores everything while
mounted, so start it after the dismount.

Costs: one receiver call per clone per tick (matrix build, `CharState_SetTransform`, a filter reset
that frees its node list, a few setters): microseconds. No allocations on our side.

### 5.3 On foot (rank: medium-high)

Every tick, not mounted: `((Recv_t)(gBase+0x1082D00))(recv, hdr, blkOnFoot)`. The receiver ignores it
while the teleport controller is busy (`agent+0x6A8`) or while mounted. Stop the 5 Hz `Teleport`
(keep `PlacePlayerAgent` for > 20 m jumps/respawn) and the replica `PlaceEntity` in `ShowReplica`.

### 5.4 Ikran (rank: medium)

(a) banshee puppet with `cfg+0x7A8 == 0` (`GetPlayerBansheeConfig(mc, realm)` `0x1428DCB60` is the
player's), `AssignOwnedMount` → slot 0; (b) `MountUpRequest(mc)` (slot 0 first) or
`MountUp(clone, M, &0)`. On a clone there is no local client, so the up-type/`fs+0x2C5` gate of the
local flying transition (mounts_v3 §3.4) does not apply. (c) every tick
`((Recv_t)(gBase+0x10825B0))(recv, hdr, blkFlying)` with all fields of §1.5. (d)
`DismountRequest(mc)`. Expect forced dismounts over blocked areas (§4.3).

### 5.5 Whistle / call (optional)

A clone doesn't need it. If wanted: `BansheeCallRequest(mc, req{+0x28 kind, +0x2C pos, +0x38
heading})` `0x140B3D340` (mounts_v3 §3.3; kind 4 = spawn at the player). The direhorse call's request
handler was not found (`SpawnMountForAgent` callers: `0x140AFD0D0` fast travel, `0x140E70BB0`
script node, `0x140F4BDE0`, `0x14155F890`).

## 6. Addresses

### 6.1 Functions

| What | VA |
|---|---|
| on-foot receiver `(recv, hdr, blk)` | `0x141082D00` |
| riding receiver | `0x1410849E0` |
| flying receiver | `0x1410825B0` |
| swimming receiver | `0x141081170` |
| receiver registration `(recv)` / MC event registration `(mc)` | `0x14101EF50` / `0x140AA8680` |
| player comp init (stores `agent+0xBC8/+0x278/+0x280/+0xBC0`) | around `0x140C5A8EC` |
| WriteOnFootBlock / WriteRidingBlock / WriteFlyingBlock | `0x141F87C00` / `0x142968B90` / `0x142968040` |
| server default ctx (vtable `0x145B75E70`) Update | `0x14150B260` |
| server riding ctx Update / flying ctx Update | `0x14150B510` / `0x14150A7C0` |
| mount ridden ctx ground (vtable `0x145AF5170`) / flying (`0x145AF5058`) Update | `0x14130E0D0` / `0x14130DFE0` |
| ridden ctx creation (in `CreateNpcAgent` `0x140CB66D0`) | `0x14129AF70` (ground) / `0x14129AEF0` (flying) |
| MountUpRequest `(mc)` / `MountSlotIdx(mc,&idx)` | `0x140B3EFE0` / `0x140B7C210` |
| DismountRequest `(mc)` | `0x140B3E530` |
| `MountUp(rider, mount, int*)` | `0x140B7C270` |
| set controller (agent vfunc `0x250`) / `SetController` / header write | `0x140D706F0` / `0x141F63AE0` / `0x141F64500` |
| order arrival → MountUp | `0x140B93C00` |
| MC per-tick (vtable slot 1) | `0x140B8C250` |
| movement comp `Teleport` (vfunc `+0xC8`) | `0x141F67EB0` |
| PlacePlayerAgent body | `0x14114A0E0` |
| client: send event `Create(C, desc)` / `Send(C, &id, msg)` | `0x142A7BD90` / `0x142A7C5D0` |
| client: mount-up sender / dismount senders | `0x1440E29F0` / `0x1440DC7B0`, `0x1440F22C0`, `0x14420D870` |
| local riding ctx (vtable `0x146438B90`) Enter / Update / Exit | `0x1440F6960` / `0x1440E1AE0` / `0x1440ED920` |
| listener registration / local loopback dispatch | `0x142A7BB40` / `0x142A86510` |
| request net-event table setup | `0x14095DD60` |

### 6.2 Data

Block descriptors (pointer globals, id = `*(u16*)(desc+0xD4)`): on foot `0x1499A12B0`, flying
`0x1499A13A0`, riding `0x1499A13C8`, swimming `0x1499A13E8`, MC `0x1499A1FF8`, mount-up event
`0x1499A0D10`, dismount event `0x1499A0CD0`, other MC events `0x1499A1838`, `0x1499A2210`,
`0x1499A2228`, `0x1499A0D58`, `0x1499A0D90`. Clocks: `0x1499A1588` (client), `0x1499A1590`
(server). Agent vtable `0x145975C38`.

### 6.3 Request net-event handlers (`0x14095DD60`: id global → handler)

`148DCB310 954690, 148DCB240 954050, 148DCB2E8 954550, 148DCB248 954580, 148DCB250 954670 (banshee
call), 148DCB288 954D00, 148DCB28C 954D40, 148DCB280 954E10, 148DCB308 95A2E0, 148DCB26C 958920,
148DCB2A8 9578F0, 148DCB300 95A1A0, 148DCB264 959640, 148DCB21C 9537E0, 148DCB220 9596B0,
148DCB224 9597A0, 148DCB08C 953980, 148DCB0DC 954E20, 148DCB210 95A340, 148DCB1C0 959820,
148DCB1C4 957ED0, 148DCB190 957FD0, 148DCB1BC 958910, 148DCB184 9582F0, 148DCB0B4 9582D0,
148DCB16C 954DE0, 148DCB188 957A00, 148DCB18C 957E70, 148DCB1CC 958E00, 148DCB1F4 95A010,
148DCB200 95A0C0, 148DCB148 953B90, 148DCB144 953B60, 148DCB198 958280, 148DCB1A0 9582B0,
148DCB2D4 958550, 148DCB2D0 958320, 148DCB194 958080, 148DCB208 95A170, 148DCB13C 953990,
148DCB09C 959B10, 148DCB218 95B110, 148DCB1E0 959F60, 148DCB14C 953CE0, 148DCB138 9538B0,
148DCB124 959FC0, 148DCB0B0 959C70, 148DCB254 958D90, 148DCB238 9538D0, 148DCB0D4 959F90,
148DCB0D0 959FE0, 148DCB2EC 953B30, 148DCB0C8 9581D0, 148DCB284 954770, 148DCB2FC 954E60,
148DCB180 954860, 148DCB120 958200, 148DCB2B4 958230, 148DCB1B8 958830, 148DCB228 953870,
148DCB230 953840, 148DCB22C 959770, 148DCB234 959740, 148DCB268 953F10, 148DCB098 954990,
148DCB0A4 954960, 148DCB0B8 954CE0, 148DCB0BC 954CC0, 148DCB1D4 959E30, 148DCB1D8 959F00`
(handlers are `0x140…`). Handler signature `(ctx, msg, agent) → u8`. Component getters used by them:
`agent+0x230`, `+0x280`, `+0x298`, `+0x7A0`, `+0xC08`. None besides the banshee call touches
`+0x278`.

## 7. One in-game test (direhorse first, log at 1 Hz per clone on the server thread)

1. `recv = *(clone+0xBC8)`, `*(recv+8) == clone`; `mc = *(clone+0x278)`, `*(mc+8) == clone`;
   `*(int*)(clone+0x510)` (expect 1), `*(int*)(clone+0x514)` (2).
2. Context RVA `*(*(*(clone+0x388)+0x1C0))−base`: on foot `0x5B75E70`, riding `0x5B761E0`.
3. On foot, `Teleport` off, `OnFootRecv` on: `clone+0x94` vs `*(*(cs+0x28)+0x50)` vs the network
   position (expect all equal within one tick). Observer: remove `PlaceEntity` and check that the
   replica follows smoothly.
4. Mount up: after `MountUpRequest(mc)`, `IsMounted(mc)`, `mc+0x30 == 1`,
   `*(mc+0x260+0x50)` (saved controller) non-zero, `*(M+0x488) == *(clone+0x488)`.
5. Riding, `RidingRecv` each tick: hit counters (log-only MinHooks) on `0x14130E0D0` (expect one per
   tick for our mount), `0x142968B90` and `0x14150B510` for the clone. `M+0x94` vs block `+0xC0`;
   `clone+0x94` vs block `+0x80`.
6. Observer client: replica ctx vtable `base+0x6438CA8`, snapshot mode
   `*(int*)**(u64**)(*(ctrl+0x5A0)+8) == 2`, `AttachRiderToMount` `0x143CFDF00` hits per frame.
   Expect the rider seated on the saddle and the horse moving with the sender's horse.
7. `DismountRequest(mc)`: `IsMounted == 0`, `*(M+0x488)` restored, context back to `0x5B75E70`.

If step 5 shows the mount not following: check `*(*(M+0x278)+0x34) == 1` (mount config) and that the
NPC's ridden ctx exists (the puppet config may lack `cfg+0x7A8`). Then use `SpawnMountForAgent`.
