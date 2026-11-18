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
