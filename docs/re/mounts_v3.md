# Mounts v3: rider idle on its mount, native seating, the ikran (static analysis)

Same build and conventions as `mounts_v2.md` / `riding.md` (image base `0x140000000`, read in
`afop_dump.exe`). **[code]** = read in decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game. Work in progress: written incrementally.

## 0. Corrections to earlier docs

- **Player var object: `*(set+0x08) == *(set+0x10)`** (same pointer), `set = *(ctrl+0x590) =
  *(cs+0x508)`. The set ctor `0x143D37900` allocates one 0x4950-byte player var object (ctor
  `0x143D4E080`, vtable `0x14633D270`) when `agent+0x514 == 2` and stores it at both `+0x08` and
  `+0x10`; NPCs get a 0x2B90-byte object at `+0x08` and `+0x18` (`+0x10` = 0) **[code]**. So
  riding.md's "+0x10 player vars" and player_clone.cpp's "+0x08" are the same object; the copy of
  the 504 records does reach every var the game writes (`MotionTypeMode +0x4C`,
  `ControllerContextIndex +0x15C`, `IsMounted +0x1E4`, `MountedStateMode +0x1154`, ...).
- Client `SetContext` (remote/local ctrl slot 2 `0x143817860`) writes `ControllerContextIndex`
  (`vars+0x15C`) = new context type, once per switch **[code]**.
- The receiver block offsets: `rs+0x80` is the **mount euler (3 floats)**, not a velocity;
  `rs+0x90..+0xBF` the rotation rows built from it, `rs+0xC0` the mount translation. The server
  receiver rebuilds the matrix with `SetRidingMountPose(rs, pos, euler)` `0x141147490` (writes
  `rs+0xC0`, rows `+0x90/+0xA0/+0xB0`, w = 0) and then copies `rs+0x80 = euler` **[code]**.

## 1. A(2): why the native-mode clone stayed at its creation point [code]

Server riding context Update `0x14150B510` (ctx `+0x40` agent, `+0x48` cs, `+0x50` locomotion):

```
if (!IsRidingGroundMount(agent) || !GetMountPartner(mc)->agent) { clear; return 1; }
pos     = *(cs+0x28) + 0x50;              // 0x140B165B0 = cs+0x28, 0x1428E8020 = +0x50
Entity::SetPosition(agent, pos);          // 0x142E02530 (agent+0x94..)
heading = *(float*)(*(cs+0x30) + 0x34);   // 0x1428CF070
Entity::SetRotation(agent, {heading, agent+0xA4, agent+0xA8});   // 0x142E023D0
(ground probe on the mount -> locomotion state 4)
if (rs+0x1A5 != ctx+0x80) Locomotion_SetState(ctx+0x50, rs+0x188);   // 0x1428322F0
Locomotion_Update(ctx+0x50, dt);          // 0x142835160
0x141568FC0 (rs+5 riding flag, stat event 0x24)
SetRespawnPoint(agent, rs+0xC0, atan2(rs+0xB0, rs+0xB8), 3);     // 0x140D73620
```

**The rider's position and heading come from its own char-state objects `cs+0x28` (transform:
3 rows at `+0x20/+0x30/+0x40`, translation `+0x50`) and `cs+0x30` (`+0x34` yaw, `+0x38` pitch).**
On a server whose player is driven by a client, those are written by the riding-block receiver
`0x1410849E0`; for our clone nobody writes them, so the context pins the clone where `cs+0x28`
last was, and `WriteRidingBlock` replicates that stale point as the rider position (block `+0x80`)
and rotation (`+0xA0`). Each client's remote riding context then attaches the rider to the mount
bone but the replica's entity/snapshot position stays at that point: rider invisible on the mount,
nametag (our own) following the network pose **[code for the chain; the visual outcome inferred]**.

What the receiver does (and what we must imitate each server tick) **[code, `0x1410849E0`]**:

| Write | How the game does it |
|---|---|
| rider matrix | `CharState_SetTransform(*(cs+0x28), float m[16])` `0x14295D5D0`: rows → `+0x20..+0x4F`, translation → `+0x50`, sets dirty bit `+0x189 |= 0x80` |
| look yaw/pitch | `Filter_Reset(*(cs+0x30)+8, float v[3])` `0x14114A2E0` (filter output lands at `*(cs+0x30)+0x34/+0x38`); block `+0x60` = (yaw, pitch, ?) |
| mount pose | `SetRidingMountPose(rs, &pos, &euler)` `0x141147490`, then `rs+0x80 = euler` |
| stance int | `CharState_SetStance(cs, &v)` `0x142957EA0` (`cs+0xF8`; block `+0x48`) |
| scalars | `rs+0x10/+0x08/+0x0C/+0x188/+0x18C/+0x1A0/+0x1A5/+0x14/+0x19C` ← block `+0x1D0/+0x1A0/+0x1B8/+0x140/+0x158/+0x170/+0x188/+0x1E8/+0x200` |

### Recipe (server thread, before the original `WorldOwner::Tick`, every tick while linked)

```cpp
uintptr_t cs = *(uintptr_t*)(clone + 0x1A8);
uintptr_t rs = *(uintptr_t*)(cs + 0x50);
// 1. rider: the sender's own *(cs+0x28)+0x20..+0x5F (64 B, world matrix), or one built from the
//    network pose (rows right/up/forward with w=0, position with w=1, same layout as entity +0x40)
CharState_SetTransform(*(uintptr_t*)(cs + 0x28), riderMatrix);        // 0x14295D5D0
// 2. heading/pitch: the sender's *(cs+0x30)+0x34/+0x38
float yp[3] = {yaw, pitch, 0}; Filter_Reset(*(uintptr_t*)(cs + 0x30) + 8, yp);  // 0x14114A2E0
//    (cheaper, inferred equivalent: *(float*)(*(cs+0x30)+0x34)=yaw; +0x38=pitch)
// 3. mount: the puppet's matrix as today (SeatOnMount copies entity +0x40..+0x7F into rs+0x90),
//    plus rs+0x80 = the sender's rs+0x80 (euler) so the replicated block +0x100 is right
// 4. animation drivers for every client's remote riding context (copy from the sender's rs):
//    +0x08, +0x0C, +0x10, +0x14 (speeds), +0x19C, +0x1A0, +0x188 (riding state id),
//    +0x1A5 (state counter: copy last, it triggers Locomotion_SetState on server and clients)
```

The riding context then moves the clone (`Entity::SetPosition` from `cs+0x28`), and
`WriteRidingBlock` (slot 32, `clone+0x510 != 2`, logged 1: OK) replicates rider pose, mount pose
and scalars. Keep the clone's on-foot teleports off while linked.

### Does the remote client need the mount replica GUID? [code]

Yes, but it resolves it itself. The client transition `0x1440EA570` needs `GetCurrentMountType(R)
== 1` (client MC `+0x18/+0x20` partner GUID set by `MC_OnReplicated` from the clone's server MC
block `B+0x30/+0x38`, `+0x30` type) and `rs+4` (mode-2 snapshots). `GetMountPartner`
`0x1428DCCA0` resolves `+0x28` lazily: if the cached handle is null or dead it looks the GUID up
in the client's world (`0x1409FCAE0(world, &h, mc+0x18)`). So the puppet replica must exist on
that client (in range) with the GUID the server MC names; nothing to write on the client. While the
partner is unresolved the remote context's Update returns 1 (leaves) and the transition re-enters
when it resolves.

## 2. A(1): rider idle in default mode

State of the code: `kClientRidingHack = false` in `mounts.cpp`, so in default mode the replica is
never put into a riding context; only the 504 vars are copied.

What the remote riding context does every frame that a var copy does not **[code]**:

- `AttachRiderToMount(R, boneIdx)` `0x143CFDF00`: rider CharState transform = mount bone matrix
  (saddle), bone index from `0x143C72C60(mount)`.
- `0x144146F50(ctx, mount)`: `GraphMergeParentMasks(riderGraph, mountGraph)` `0x14185B590`
  (`riderGraph = (*(R+0x388))->vfunc[0x158]`, `mountGraph = (*(M+0x388))->vfunc[0x150]`; ORs the
  mount graph's masks `+0x2B0/+0x2B8`, filtered by the rider graph resource `*(g+0x60)+0x3A0/+0x3A8`,
  into the rider graph and recursively into its sub-graphs); `0x143BA51F0(mount, rider)` (mount-type
  bone set from settings `*(0x1498ADBB8)+0x6A0` `+0x428..` / `+0x4B8..` for type 1, rider IK);
  rider vars `+0x3504, +0xEDC, +0xEFC, +0x38DC, +0x2F4, +0x314, +0x334, +0xE3C, +0x7A4, +0x2F04,
  +0xE5C`, clears `+0xEBC/+0xE9C`; the riding state machine `0x143C17260(ctx+0x78, set)`.
- `0x144140200(ctx, mount)`: writes the **mount's** NPC vars (`+0x2474.., +0x24E4.., +0x250C..,
  +0x2074, +0xE5C, +0x2094, +0x2F4, +0x314, +0x334, +0x1F04..`).
- Client SetContext: `ControllerContextIndex` + per-context component flags
  (`0x14381FD50(ctrl, flagsOff)`, listeners `ctrl+0x460` slot 0x60, `0x142960BF0`).

The vars are all in the copied object, so the missing pieces for a var-only replica are the graph
link to the mount (`0x14185B590`, the mount's graph masks) and the context switch itself
**[inferred: which of them the graph's riding branch actually tests lives in graph data, not code]**.
Cheapest route that is entirely native: re-enable the riding.md §6 client hack (client MC link with
`SetMountType`, `rs+4 = 1`, `rs+0x90` after `RemotePose::Update`) so the replica enters the remote
riding context; it then does all of the above every frame. Cheapest var-level experiment (no
context): every frame after the var copy call `0x14185B590(riderGraph, mountGraph)` and
`AttachRiderToMount(R, 0x143C72C60(M))` for the clone replica.

## 3. B: the ikran

### 3.1 How a stat is computed, and how to grant 0xDD / 0xDC for the session

`GetStat(statComp, const u32* id, ctx)` `0x141D182D0` **[code]**:

- `def = (*(void***)(*(u64*)0x1496A1788 + 0x98))[id]` (global stat-definition table); null → 0.
- `container = *(statComp+0x28)`. If `*(u8*)(statComp+0x50)` and the global `*(u8*)0x1499A6762 == 0`
  (caching on), the cached value is returned: `StatCache_Get(container, *(u32*)(def+0x50), -1,
  &out)` `0x142C49AC0` (hash map at `container+0x20`, key `idx<<32 | sub`, lock `container+0xD0`).
- Else the value is **evaluated**: the definition holds a list of (condition, expression) pairs
  (`def+0x68`, count `def+0x70`, picked by `0x142D670F0`), each expression an RPN program
  (`0x142D24DD0`: op 2 constant, 0 binary op, 3 another stat (`0x142C5AEF0`), 4 an **input
  variable** read through the container's callback `container+0x70/+0x78`, cached in
  `*(container+0x10)[var]`), then the stat's modifier object (`0x142D7A880(expr)`, vfunc `+0x18`)
  is applied, the result written to the cache (`StatCache_Set(container, idx, -1, v)`
  `0x142C96410`, returns "changed") and the container's listeners (`*container`, stride 0x50,
  callback `+0x40`) are told.

So there is no plain "SetStat": 0xDD is derived from progression inputs (skill tree / story state,
read through the input callback) **[code for the mechanism; what 0xDD's formula reads is in data]**.
Session-only grants, cheapest first:

1. **Hook the two readers** (same process runs client and server, so one hook covers both):
   `HasPerm(perm, id)` `0x142A74DF0` (id 3 → 0xDD banshee, 2 → 0xE9 direhorse, 0 → 0xD2,
   1 → 0xD3) and `HasAbility(perm, id)` `0x142A74E60` (1 → 0xDC, 0 → 0xE8, ...). Return true for
   ids 2/3 (HasPerm) and 0/1 (HasAbility) for player agents, call the original otherwise. That is
   exactly what `CanCallMount` `0x14210BC80` tests (type 0: `HasPerm(3)` or with force
   `HasAbility(1)`; type 1: `HasPerm(2)` / `HasAbility(0)`). Nothing is written anywhere.
   Kinds 2 and 4 of the request also test `HasStat(0xDE)` `0x142444FD0` (else error 10).
2. Poke the cache (no hook): `StatCache_Set(*(statComp+0x28), *(u32*)(def+0x50), 0xFFFFFFFF,
   1.0f)` with `def = table[0xDD]`, only valid while caching is on (`statComp+0x50`, global
   `0x1499A6762`) and until the cache is rebuilt (invalidation not traced: re-poke right before
   each call) **[inferred]**.

### 3.2 Why `TriggerBansheeCall` produced nothing

`TriggerBansheeCall(mc, spawnPos, CallTarget*)` `0x140C11830` **returns a bool** (al); our
`BansheeCall_t` is declared `void`, so "logs fine" means only "did not crash" **[code]**. It returns
false when:

1. `CanCallBanshee(mc, &err)` `0x140C0E750` gives err ≠ 0: 10 when `agent+0x514 != 2` or the
   agent state `0x141D2FEF0` is 1/2 or (`*(agent+0x250)` state 0xE and `+0x3F60`); 1 when already
   mounted (`IsMounted(mc)`); **0x10 when `*(*(mc+0x228)+0x1C8)` (replicated "call disabled")**.
2. `GetPlayerBansheeConfig(mc, settings)` `0x1428DCB60` is null (override `mc+0x1B8` if
   `mc+0x1C8`; else name at `GetSettings()+0x2910`, or `*(settings+0x5A8)+8` when a global mode flag
   (vfunc `+0x178` of `0x14239F130()`) is set; looked up in `*(settings+0x98)+0x20`).
3. `SpawnPlayerMount(mc, cfg, heading, pos, 1, 0, &-1, &{0})` `0x140AD5270` returns 0: config
   `cfg+0x7A8 == -1`, position outside `[-16384,16384]` (y ≥ −3000), or `SpawnNPC`
   (`0x140E56720`) / `AssignOwnedMount` (`0x140A8F810`) fail.

It never checks the unlock and never writes the failure block (`0x1499A2260`), so an unlocked
state is not the cause. Notable: if **slot 0** (`mc+0x238`, handle `+0x10`) still holds a banshee the
spawn manager knows (`0x140EBE9B0(*(mc+0x210), h+0x18)`, e.g. the one spawned earlier by
`SpawnMountForAgent` and left flying), it is **not** respawned: that record is re-placed at
`spawnPos` (`0x140F51220`), its old order cancelled and a new approach order given, return true —
"no ikran" can then be the old one, wherever its AI took it after the re-place. `arrival = -1`
(param 7) means the order brings it to the target without an automatic mount-up; the player
mounts it with the interaction **[code for the branches; the in-game cause is not determined]**.

### 3.3 The real call: `BansheeCallRequest(mc, req)` `0x140B3D340`

Called by the server request handler `0x140954670` (`(this, req, agent)` →
`BansheeCallRequest(*(agent+0x278), req)`, returns 1), registered in `0x14095DD60` in a handler
table indexed by the message-class id `*(u16*)0x148DCB250` **[code]**. The script-node path is
`0x140E71510` (→ `TriggerBansheeCall`, the `ScriptBanshee…` node).

Request fields read **[code]**: `+0x28` int kind, `+0x2C` float[3] position (kind 3), `+0x38`
float heading (kind 3). Nothing else. So a zeroed 0x40-byte buffer with `+0x28` set is a valid
request for kinds 0/1/2/4/5.

Order of checks: `CanCallBanshee` → cooldown per class (`mc+0x2D8 + (kind∈{2,4})*8`, length
`*(settings+0xB60)`, err 0xF) → `*(fs+0x220)` (err 12, `fs = *(cs+0x48)`) → `CanCallMount(agent,
&0, 0)` (err 2, or 0xD in a special mode) → `agent->vfunc[0x358]` check (err 0xE) → kinds 2/4:
`HasStat(0xDE)` (err 10), `fs+0x210` (err 12) → call event `0x140C12710` → config (err 10) →
placement `0x140A9D370(mc, playerPos, &err)` (7 no room `0x14244BB50`, 6 `0x1428F73F0`, 5
`0x14244BB10`) → by kind: 2 `0x140B3F100`; 3 `0x140B3F0B0(mc, cfg, heading, pos)`; 4 landing-spot
search `0x140B03E40` then `SpawnPlayerMount(…, arrival 3)` (err 8 if no spot); 5 re-mount the
slot-0 banshee with `MountUp(agent, it, &9)`; else (0/1) reuse a live slot-0 banshee if close
(err 9 if too close) or path search and `SpawnPlayerMount` on a flight path. Errors go to the
replicated failure block (`0x140BF97B0`: `+0x30` code, `+0x48` extra).

### 3.4 Arrival and the local flying context (correction to mounts_v2 §5.4)

The local flying context **does exist**: the player has a third controller class (vtable
`0x14633FC00`, ctor `0x143D3D310`, 0x638 B, created in `0x14372CDC0` next to class B
`0x143D3D480`). Its slot 13 (`0x143E358E0` → `0x152247E60`, in an obfuscated section, which is why
it was missed) creates the local flying context at `ctrl+0x78` (ctor `0x144031090`, 0xD60 B,
vtable `0x1464375B0`: Enter `0x1440F2F20`, Update `0x1440DC7B0`, Exit `0x1440EB5A0`) and the
transition vtable `0x14633F4E0` **[code]**:

```
LocalFlyingTransition 0x1440E9FC0:  CanFly(agent) && GetCurrentMountType(agent) == 0 -> 7
CanFly 0x143B83820:  MountedIdle(agent) 0x1426A8400            // IsMounted(mc), mc+0x30 != -1,
                                                               // state 0x141D2FEF0 == 0 (not 1),
                                                               // *(*(cs+0xB0)+8) == 0
                     && !(type == 0 && mountUpType in {1,3} && *(u8*)(fs+0x2C5) == 0)
mountUpType = *(*(mc+0x1E0)+0xA8)   (client MC replicated block, B+0xA8)    // 0x143E071A0
allowed from: any context type > 1 (0x1440721A0)
```

So after a server `MountUp(lp, banshee, &up)`: with `up` 0 (or anything but 1/3) the local
controller enters the flying context on the next transition pass; with `up` 1 or 3 it waits for
`fs+0x2C5` (set by the catch/mount-up sequence) **[code; who sets `fs+0x2C5` not traced]**. Our
`Link` uses `up = 3` for the ikran, which can block the switch forever; `SummonPending` uses 0.
The earlier "flew off at once" fits the GUID-0 link (riding.md §5) better than a missing context.

## 4. Recommended first experiments

**A(1) default mode.** Re-enable the client recipe of riding.md §6 (`kClientRidingHack = true`,
direhorse only, no server link). Log on the receiver once per second: ctx vtable
`*(*(R+0x388)+0x1C0)` (expect `base+0x6438CA8`), vars `+0x15C/+0x1E4/+0x1154`. If the context
enters, the rider is seated and animated by the game. If a var-only path is wanted instead, call
every frame after the var copy `0x14185B590(riderGraph, mountGraph)` and `AttachRiderToMount(R,
0x143C72C60(M))` and compare.

**A(2) native mode.** Keep `MountUp` (direhorse, `up = 0`). Each server tick before the original
tick: `CharState_SetTransform(*(cs+0x28), senderRiderMatrix)`, `Filter_Reset(*(cs+0x30)+8,
{yaw,pitch,0})`, `SeatOnMount` (puppet matrix into `rs+0x90`), `rs+0x80` = sender euler, scalars
from §1. Stop teleporting the clone. Log: clone position (`agent+0x94`) vs the remote pose, the
riding block `+0x80` (rider) and `+0xC0` (mount). Sender: add `*(cs+0x28)+0x20..+0x5F`,
`*(cs+0x30)+0x34/+0x38`, and `rs+0x08..+0x17, +0x188, +0x18C, +0x19C, +0x1A0, +0x1A5` to the riding
message. Expect on the other client: clone ctx type 8, rider on the saddle.

**B.** (1) Declare `TriggerBansheeCall` as returning `bool` and log it, plus `CanCallBanshee`'s
err and `*(*(mc+0x228)+0x1C8)`, and slot 0 (`*(mc+0x248)`, its record's agent pose) before and
after. (2) Install the `HasPerm`/`HasAbility` hook (§3.1). (3) Call the real request on the server
thread: `uint8_t req[0x40]{}; *(int*)(req+0x28) = 1; BansheeCallRequest(*(lp+0x278), req);` then
read the failure block (`GetBlock(*(agent+0x7A8), *(u16*)(*(u64*)0x1499A2260+0xD4))+0x30`; 0 = ok).
When it lands, mount with the game's interaction, or `MountUp(lp, it, &0)` once its GUID is
non-zero. Log the local ctrl vtable (`*(lp+0x388)`: `base+0x633FC00` expected) and its
`*(ctrl+0x1C0)` vtable (`base+0x64375B0` = local flying).

## 5. Addresses and patterns (unique in the code section of `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `CharState_SetTransform(obj, float m[16])` | `0x14295D5D0` | `48 89 5C 24 08 57 48 83 EC 40 0F 10 02 48 8B F9` |
| `Filter_Reset(filter, const float v[3])` | `0x14114A2E0` | `48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 20 8B 41` |
| `SetRidingMountPose(rs, pos, euler)` | `0x141147490` | `4C 8B DC 48 81 EC A8 00 00 00 8B 02` |
| `CharState_SetStance(cs, int*)` (stub) | `0x142957EA0` | `E9 ? ? ? ? 16 AA 93` |
| server riding-block receiver | `0x1410849E0` | see mounts_v2 §7 |
| `GraphMergeParentMasks(child, parent)` | `0x14185B590` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 41 60 48 8B` |
| `HasAbility(perm, id)` (0xE8/0xDC/…) | `0x142A74E60` | `40 55 48 8B EC 48 83 EC 30 48 8B` |
| `HasPerm(perm, id)` | `0x142A74DF0` | mounts_v2 §7 |
| `StatCache_Set(container, idx, sub, float)` | `0x142C96410` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8D A9` |
| `StatCache_Get(container, idx, sub, out)` | `0x142C49AC0` | (not made) |
| banshee request handler `(this, req, agent)` | `0x140954670` | `48 83 EC 28 49 8B 88 78` |
| script-node banshee call | `0x140E71510` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B FA 48 8B F1 48 8B CF 33 D2 E8 81` (ends in rel32, fragile) |
| local flying transition condition | `0x1440E9FC0` | `40 53 48 83 EC 20 48 8B D9 48 8B 49 10 E8 4E 98` (rel32 tail, fragile) |
| `CanFly(agent)` | `0x143B83820` | `40 53 48 83 EC 20 48 8B D9 E8 D2 4B` (rel32 tail, fragile) |
| `MountedIdle(agent)` | `0x1426A8400` | `48 89 5C 24 10 57 48 83 EC 20 48 8B D9 48 8B 89 78` |

Data: stat table `*(u64*)0x1496A1788 + 0x98`, cache-off global `0x1499A6762` (u8), banshee
request message id `*(u16*)0x148DCB250`; controller class C vtable `0x14633FC00`, local flying
ctx vtable `0x1464375B0`, local flying transition vtable `0x14633F4E0`; player var set ctor
`0x143D37900`.
