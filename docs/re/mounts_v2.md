# Mounts v2: native server riding for clones, player mounts, the ikran call (static analysis)

Same build and conventions as `mounts.md` / `riding.md` (image base `0x140000000`). Read in
`afop_dump.exe` (the packed `afop.exe` has no code bytes on disk); patterns in §7 are unique in the
dump's code section, `?` masks rel32. **[code]** = read in decompiled/disassembled code,
**[inferred]** = deduced, not seen. Nothing here was run in game.

## 0. Summary

- **Server player agents have a full controller with contexts, like the client.** The server player
  movement component (`*(agent+0x388)`, vtable `0x14590DEC8`, ctor `0x140A26AA0`, 0x220 B) *is* a
  controller: `+0x18` agent, `+0x1C0` active context, `+0x1C8` previous, contexts at `+0x40 + idx*8`
  (riding idx 8 at `+0x80`, flying idx 7 at `+0x78`), created by its slot 13 `0x140B44DB0` **[code]**.
- **Which context is active is chosen from the mounting component, on every replicated change.**
  `SelectContext(ctrl, force)` `0x140C1E9C0`: `GetCurrentMountType(agent)` 0 → flying ctx (7),
  1 → riding ctx (8), else default (2) **[code]**. It is registered in the ctor as a change listener on
  the agent's replication container `*(agent+0x7A8)` (thunk `0x140B40990`), so `SetMountState`
  (which dirties MC block `B+0x90`) switches the server rider into the riding context **[code for
  registration and selection; the trigger chain through `0x14090A9B0` is inferred]**.
- **The active context writes the replicated movement block of the agent.** Every context's slot 32
  writes "its" block; the default one writes the on-foot block (`0x141F87C00`), the riding one the
  riding block (`0x142968B90`, from `rs = *(cs+0x50)`), only when `agent+0x510 != 2 && agent+0x514 == 2`
  (= a player agent not driven by a remote client, which is what our clone is, since its on-foot pose
  already replicates) **[code; the clone's `+0x510` value is inferred]**. On every viewing client the
  RemotePose object turns each block kind into snapshots of mode 1/3/2/4 (on-foot/flying/riding/
  swimming), and mode-2 snapshots set `*(cs+0x50)+4` + `rs+0x90` → the remote riding context
  (riding.md). **So for a clone the whole chain is native once its server MC is linked and its
  server `rs` is filled.**
- **Why the bare link made the mount vanish:** the link switched the clone's server controller into
  the riding context, whose writer replicated `rs` — never filled by `SetMountState`, so the mount
  matrix `rs+0x90..+0xCF` was all zeros. Every client got mode-2 snapshots with a zero matrix and
  its remote riding context did `Entity::SetTransform(mountReplica, zeroMatrix)` every frame. That
  collapses the mount (zero scale at the origin). On top of that the NPC mount replica switches to
  its "ridden" controller path (`0x143AEABF0`, taken when `HasRider`) and stops placing itself
  **[code for each step; that this is what happened in the test is inferred]**. `MountUp` copies the
  mount matrix into `rs+0x90` once, so after `MountUp` the mount freezes where it was linked instead.
- **Fix for Q1:** link with `MountUp` (or the `SetMountState` pair) **and copy the remote player's
  `rs` into the clone's server `rs` every server tick**. Don't patch the client (`rs+4`, client MC,
  `SetMountType`). Riding animation, saddle attach and the mount replica's transform then all come
  from the game's own remote riding context on every client (§3).
- **Q2:** `SpawnMountForAgent` itself checks no unlock (only `agent+0x514 == 2`). The call-ikran
  unlock is a *stat* checked only in the client-request handler (§5). For a remote mount the simplest
  is `MountUpOnAgent(cloneMC, puppet)` `0x140B90850` on the existing `SpawnNpcAt` puppet: it makes the
  clone its owner and mounts it in one call (§4).
- **Q3:** the "has ikran" gate is stat `0xDD` (`call banshee`, `0xDC` alternative; direhorse
  `0xE9`/`0xE8`) on the agent's stat component `*(agent+0x6C8)`, read by `CanCallMount`
  `0x14210BC80`. `TriggerBansheeCall` does **not** check it. Its third argument is a 16-byte struct
  `{float target[3]; u8 hasTarget;}`, not a position (§5). The player's banshee config is global (the
  same for everyone); "bonded" is not a property of the spawned NPC. The local player's flying context
  is not entered through a transition, which explains why our own ikran flies off after a bare
  `MountUp(…, &0)` (§5.4).

## 1. The server controller of player agents [code]

| What | VA | Notes |
|---|---|---|
| server player movement component / controller ctor | `0x140A26AA0` | vtable `0x14590DEC8`, 0x220 B, built by `CreatePlayerAgent` (`0x140CB7637`) into `agent+0x388`; registers `0x140B40990` (= `SelectContext(ctrl, 0)`) on `*(agent+0x7A8)`'s listener array |
| slot 2 `SetContext(ctrl, ctx)` | `0x141F63A10` (stub) | exit old (ctx slot 20), `+0x1C8` = old, `+0x1C0` = new, enter new (slot 11), slot 33 |
| slot 13 create contexts | `0x140B44DB0` | `+0x40` idx 0 (`0x14145A0E0`, 0x38 B), `+0x48` idx 1 (`0x14145A110`), `+0x50` idx 2 default (`0x14145A2B0`, 0x48 B), `+0x78` idx 7 flying (`0x14145A1C0`, 0x3A8 B), `+0x80` idx 8 riding (`0x14145A390`, 0x88 B, vtable `0x145B761E0`), `+0x88` idx 9 swimming (`0x14145A170`, 0x50 B) |
| slot 14 per-frame tick | `0x141F871C0` | active ctx slot 16 (Update); if it returns non-zero → `SetContext(ctrl, 0)`; then slots 36/35 |
| slot 21 `SelectContext(ctrl, 1)` | `0x140B9B020` | `mov dl,1; jmp 0x140C1E9C0` |
| `SelectContext(ctrl, u8 force)` | `0x140C1E9C0` | see below |

```
idx = (0x141D2FEF0(agent) != 0) ? 0                      // first state check (dead/ragdoll?, not named)
    : (0x141D2FEF0(agent) == 1) ? 1
    : (agent+0x514 == 2 && agent+0x200 == 2) ? 9         // swimming
    : GetCurrentMountType(agent) == 0 ? 7                // IsMounted(MC) ? MC+0x30 : -1
    : GetCurrentMountType(agent) == 1 ? 8
    : (cs+0x108 != 0x31 ? cs+0x108 : 2);                 // cs = *(agent+0x1A8)
if (idx != active type) SetContext(ctrl, *(ctrl+0x40+idx*8) ?: *(ctrl+0x50));
*(u8*)(*(ctrl+0x218)+0x109) = idx;
```

### 1.1 Server riding context (idx 8, vtable `0x145B761E0`) [code]

`ctx+0x40` agent, `+0x48` cs, `+0x50` riding locomotion sub-object, `+0x78` last time, `+0x80`
command counter. Slots: 11 Enter `0x141523A50`, 16 Update `0x14150B510`, 20 Exit `0x141513020`,
32 write block `0x142968B90`, 33 `0x1428C4920` (clears the riding block's entry in
`*(agent+0x7A8)+0x130`), type (slot 2) `0x1414F5E00` returns 8.

- Enter: `rs+0x188 = 0`, `rs+0x1A5 += 1`, `rs+5` from the locomotion object, stat event 0x24.
- Update: `IsRidingGroundMount(agent)` (`0x14244BA50`: `IsMounted(MC) && MC+0x30 == 1`) and the
  partner must resolve (`GetMountPartner` `0x1428DCCA0`), else `0x140B95060(MC)` (clear rider state)
  and return 1 (leave). Then it sets the rider entity position from `cs+0x28`'s position
  (`0x142E02530`), its heading, runs the locomotion object (`0x1428322F0`, `0x142835160`), and calls
  **`SetRespawnPoint(agent, rs+0xC0, atan2(rs+0xB0, rs+0xB8), 3)`** every tick. It never writes
  `rs+0x90..+0xCF` itself (for a client-owned rider that comes from the received block).
- Slot 32 `WriteRidingBlock` `0x142968B90` (only if `agent+0x510 != 2 && agent+0x514 == 2`):
  block = `0x14094D4E0(*(agent+0x7A8), *(u16*)(*(u64*)0x1499A13C8 + 0xD4))`, each value written with
  the replicated pattern (value V, dirty V−8, listener V−0x10, `0x14090A9B0`):

| block | ← source | block | ← source |
|---|---|---|---|
| +0x48 i32 | `cs+0xF8` | +0x1A0 f | `rs+0x08` |
| +0x60 v3 | `*(cs+0x30)+0x34` | +0x1B8 f | `rs+0x0C` |
| +0x80 v3 | `*(cs+0x28)+0x50` | +0x1D0 f | `rs+0x10` |
| +0xA0 v3 | euler of `*(cs+0x28)+0x20..+0x3C` (rider rot) | +0x1E8 f | `rs+0x14` |
| **+0xC0 v3** | **`rs+0xC0`** (mount translation) | +0x200 f | `rs+0x19C` |
| **+0xE0 v3** | **euler of `rs+0x90..+0xAC`** (mount rot) | +0x140 / +0x158 i32 | `rs+0x188` / `+0x18C` |
| +0x100 v3 | `rs+0x80` | +0x170 f, +0x188 u8 | `rs+0x1A0`, `rs+0x1A5` |
| +0x120 … | `rs+0x130…` (not all read) | +0x218 / +0x230 / +0x248 f | `rs+0x198` / `+0x190` / `+0x194` |

The server *receiver* for a client-owned rider is the inverse (`0x1410849E0`, registered for the
riding block by `0x14101EF50` = player component `+0xB7B0`): block+0x60 → position, `+0xC0`/`+0x100`
→ `0x141147490(rs, …)` (rebuilds `rs+0x90` matrix), then the scalar copies above.

### 1.2 Server flying context (idx 7)

Ctor `0x14145A1C0` (0x3A8 B), Update `0x14150A7C0` (`IsRidingFlyingMount` `0x14244BA10`, partner
resolve, then a flight simulation on `fs = *(cs+0x48)`, writes `fs+0x90..+0xCF` itself in at least
one branch and the flying block `0x1499A13A0` directly) **[code]**. Unlike the riding context, it
**simulates** on the server, so our values may be overwritten per tick **[inferred]**: start with the
direhorse.

## 2. Replicated movement blocks of a player agent [code]

Descriptor globals (pointer to a descriptor, block id = `*(u16*)(desc+0xD4)`, block =
`GetBlock(*(agent+0x7A8), id)` `0x14094D4E0`):

| Desc global | Block | Client snapshot mode (RemotePose ctor `0x143BCA490`) | Server writer (ctx slot 32) |
|---|---|---|---|
| `0x1499A12B0` | on-foot | 1 → `0x143CF7A80` | default `0x141F87C00` |
| `0x1499A13A0` | flying | 3 → `0x143CF9A30` | flying ctx |
| `0x1499A13C8` | riding | 2 → `0x143CFA790` | riding `0x142968B90` |
| `0x1499A13E8` | swimming | 4 → `0x143CF5990` | swimming ctx |
| `0x1499A1FF8` | mounting component (`MC+0x228`, `B+0x90` type) | read once in the RemotePose ctor | `SetMountState` |
| `0x1499A2260` | banshee-call failure (`+0x30` code, `+0x48` extra) | client `GetLastBansheeCallFailure` | `0x140BF97B0` |

The client registers one listener per block kind. Each received block pushes a snapshot of that mode,
and `RemotePose::Update` applies only when the two snapshots around render time have the same mode
**[code: ctor + Update; that a listener pushes one snapshot per update is inferred]**.

## 3. Q1: linking a clone to a mount so every client shows rider-on-mount

### 3.1 What replicates [code]

- Rider: MC block (partner GUID `B+0x30/+0x38`, type `B+0x90`, mountUpType `B+0xA8`) → client MC
  (`MC_OnReplicated` `0x143E1C5B0`) → `GetCurrentMountType` on the client; **riding block** (§1.1) →
  mode-2 snapshots → `*(cs+0x50)+4 = 1`, `rs+0x90` matrix → remote riding transition
  (`0x1440EA570`) → remote riding context: it moves the mount replica to `rs+0x90` and attaches the
  rider to the saddle bone (riding.md §1).
- Mount: MC block (partner = rider, `+0x34` own type), owner `B+0x40` (if assigned). The NPC replica
  of a mount with `HasRider` takes the ridden path `0x143AEABF0` (writes `MountedStateMode` `+0x1154`
  = 3/0 from the rider's speed and the like).
- Riding animation: the 504 player vars we already copy, plus the context-driven
  `MountedStateMode`, which needs the context and is native once it is entered.

### 3.2 Sequence (server thread, in the `WorldOwner::Tick` hook)

```cpp
// once, when the remote player mounts (puppet mount M already spawned with SpawnNpcAt, GUID != 0):
uintptr_t mcC = *(uintptr_t*)(clone + 0x278);
int up = 0; MountUp(clone, M, &up);                 // 0x140B7C270: both MCs + rs+0x90 = M's matrix once
// (or MountUpOnAgent(mcC, M) 0x140B90850 = AssignOwnedMount + MountUp(&0), see §4)
// -> SetMountState dirties B+0x90 -> SelectContext -> clone's server ctx = riding (idx 8)

// every tick while mounted, BEFORE the original WorldOwner::Tick (so slot 32 replicates it this tick):
uintptr_t cs = *(uintptr_t*)(clone + 0x1A8);
uintptr_t rs = *(uintptr_t*)(cs + 0x50);           // ground; flying: cs+0x48
memcpy(rs + 0x80, net.rs80, 0x50);                 // +0x80 vec, +0x90..+0xCF mount world matrix (rows, w)
// optional, as sent: rs+0x08..+0x17, rs+0x188, +0x18C, +0x190..+0x1A0, +0x1A5
// keep the server puppet M near rs+0xC0 (teleport it as today, every tick or when > a few m off)
// do NOT teleport the clone through its movement component while riding: the riding context
//   places it (its own Update) and SetRespawnPoint(…, rs+0xC0, …, 3) runs every tick

// dismount: Dismount(mcC) 0x140AD50B0 (or the SetMountState pair with null/-1)
//   -> SelectContext -> default ctx -> on-foot block writes resume
```

Sender (client, local player): read its own `rs = *(*(lp+0x1A8)+0x50)` (`+0x48` flying) and send
`rs+0x80..+0xCF` (0x50 B) at the pose rate, or the scalar riding-block values listed in §1.1.

Client side: remove the `RemotePose::Update` post-hook writes (`rs+4`, `rs+0x90`), the client MC
link and `SetMountType`, and stop placing the mount replica while it is ridden: the remote riding
context does `Entity::SetTransform(M, rs+0x90)` every frame. Keep copying the 504 rider vars and the
mount's NPC vars.

### 3.3 Checks for the first run

1. Server, after `MountUp`: `ctx = *(*(clone+0x388)+0x1C0)`, `*(void**)ctx == base+0x5B761E0`
   (riding), `*(int*)(clone+0x510)` (must not be 2), `*(int*)(clone+0x514) == 2`.
2. Server, each tick: the clone's riding block `+0xC0` equals what we wrote to `rs+0xC0`.
3. Client: clone replica `*(*(R+0x388)+0x1C0)` vtable `base+0x6438CA8` (remote riding), mode of the
   snapshots `*(int*)**(u64**)(*(ctrl+0x5A0)+8) == 2`.

If `clone+0x510 == 2`, the server writers are skipped (the server expects a remote client to send the
blocks). Then write the riding block directly instead (block via `0x14094D4E0`, value + dirty
byte at V−8, `0x14090A9B0` if `*(V−0x10)`) **[inferred fallback]**.

## 4. Q2: the remote player's mount as a player mount of the clone

- `SpawnMountForAgent` (`0x140C0B420`) only checks `*(int*)(agent+0x514) == 2`. `SpawnPlayerMount`
  checks the position and the slot. Neither checks an unlock or the character data **[code]**. The
  unlock checks live in the client-request handler only (§5.1). So no unlock grant is needed for
  the clone on this path.
- The problem riding.md §5 saw is the clone MC's spawn manager `*(mc+0x210)`. It is not set in the
  server MC ctor `0x140A29440` (set later by the protected base) **[code: not in the ctor;
  writer not found]**. Compare it with `*(realPlayerMC+0x210)` and `*(world+0x328)` before using
  this path.
- **Recommended instead: keep `SpawnNpcAt` for the mount, then `MountUpOnAgent(cloneMC, M)`
  `0x140B90850`.** It does `AssignOwnedMount(cloneMC, AgentToRecord(M))` (owner = clone: replicated
  owner `B+0x40`, look from the clone's customization, record moved under the clone's callback
  `mc+0x1E0`, slot `mc+0x238+t*0x50`), writes `B+0xE0/+0x120/+0x138`, then `MountUp(clone, M, &0)`
  **[code, mounts.md §2.3]**. Then do §3.2's per-tick `rs` copy. The config must be a mount config
  (`cfg+0x7A8` = 0/1, which sets `mountMC+0x34`). `wildlife_direhorse_friendly_mounted` /
  `GetPlayerBansheeConfig(cloneMC, realmObj)` `0x1428DCB60` qualify. Avoid the `*_donothing` wild
  configs for an owned mount **[inferred]**.
- Release on dismount/disconnect: `0x140BD5D80(mc, &type)` (release slot), or `Dismount` and keep it
  parked.

## 5. Q3: the player's ikran

### 5.1 The real call (server) [code]

Client input → request → `BansheeCallRequest(mc, req)` `0x140B3D340` (`req+0x28` kind):

1. `CanCallBanshee(mc, &err)` `0x140C0E750`: err 1 already mounted, 10 (state 1/2 or
   `agent+0x250` state 0xE), 0x10 if `*(MC+0x228)+0x1C8` (replicated "call disabled" flag).
2. Cooldown per kind class (`mc+0x2D8 + (kind∈{2,4})*8`, settings `+0xB60/+0xB68`) → err 0xF.
3. `fs+0x220 != 0` (`fs = *(cs+0x48)`) → err 12.
4. **`CanCallMount(agent, &type 0, force 0)` `0x14210BC80`** → else err 2 (or 0xD).
5. kinds 2/4: `0x142444FD0(*(agent+0x6C8))` → else err 10; `fs+0x210` → err 12.
6. `0x140C12710(mc, &0, kind != 1)` (call event / VO), `cfg = GetPlayerBansheeConfig` (null → err 10),
   placement check `0x140A9D370`, then by kind: 2 → `0x140B3F100` (spawn near/along the path);
   3 → `0x140B3F0B0(mc, cfg, req+0x38 heading, req+0x2C pos)`; 4 → `SpawnPlayerMount(…, arrival 3)`
   at the player; **5 → `MountUp(agent, slot-0 banshee, &9)`** (re-mount the existing one);
   default → reuse a live slot-0 banshee or `SpawnPlayerMount(…, 1, 1, &arrival, …)` on a computed
   flight path.
7. Failures go to the replicated block `0x1499A2260` (`0x140BF97B0`, client
   `BClient:MountingNode:GetLastBansheeCallFailure`).

### 5.2 The unlock ("has ikran") [code]

`CanCallMount(agent, int* type, u8 force)` `0x14210BC80`: if not mounted and the agent is not in a
special mode (`agent+0x238`, `0x1427D0C20`) or a global override is set (`*(settings+0x30)` vfunc
`+0x188`), and `0x1428F6E90(cs+0x28)` is false:
`perm = *(agent+0x718)`; type 0: `!force && !override ? HasPerm(perm, 3) : HasAbility(perm, 1)`;
type 1: `HasPerm(perm, 2)` / `HasAbility(perm, 0)`. Both read a **stat** of `*(agent+0x6C8)`:
`HasPerm` `0x142A74DF0` maps 0→0xD2, 1→0xD3, **2→0xE9 (direhorse), 3→0xDD (banshee)**;
`HasAbility` `0x142A74E60` maps 0→0xE8, **1→0xDC**, …; true when
`GetStat(*(agent+0x6C8), &id, 0)` `0x141D182D0` > 0.

So "the save has reached the ikran" = stat `0xDD` (and `0xDC`) > 0 on the player agent's stat
component. They are built from the character's progression and live in the session agent, not in the
saved profile **[inferred: the stat setter / modifier API was not traced; `myTalentStatModifiers`,
`myCoreStatModifierList` strings suggest stat modifiers from talents]**. Granting it is only needed
for the request path (input). Our server calls (`TriggerBansheeCall`, `SpawnMountForAgent`,
`MountUp`) don't check it.

The banshee **config** does not depend on the player (`GetPlayerBansheeConfig`: override
`mc+0x1B8` if `mc+0x1C8`, else the name in global settings `+0x2910`, DLC `+0x5A8`). No "bonded" flag
is involved in spawning it. The bond is the stats above plus story state (`Script:Blue…
HasPlayerNamedBanshee` exists; its Execute was not found).

### 5.3 `TriggerBansheeCall(mc, const float spawnPos[3], const CallTarget* t)` `0x140C11830` [code]

```cpp
struct CallTarget { float x, y, z; uint8_t hasTarget; uint8_t pad[3]; };   // 16 B, read at +0x0C
// hasTarget == 0 -> target = rider position (agent+0x94); the node passes input 2 only if connected
CallTarget t {};                              // all zero: fly to the rider
bool ok = TriggerBansheeCall(mc, spawnPos, &t);
```

It runs `CanCallBanshee` (no unlock check), `0x140C122F0(mc, &0, 1)` (publishes call state,
block `0x1499A2068`), `cfg = GetPlayerBansheeConfig`, heading from spawn to target,
`SpawnPlayerMount(mc, cfg, heading, spawnPos, 1, 0, &-1, &{0,0,0,0})`, then on success
`0x140C12710(mc,&0,0)` and stores the target in `mc+0x31C..+0x328`. The earlier crash was the read of
`t->hasTarget` (byte +0x0C) through a null pointer. Passing `position` for both reads one byte past
the float[3] (garbage `hasTarget`).

### 5.4 Why our own ikran flies off after `MountUp(…, &0)` [code + inferred]

- The local controller has **no transition into the flying context (7)**: the common list
  (`0x143E343D0`, 23 transitions) and the local list (`0x143E36110`: riding only) were enumerated, and
  the only "→7" transition object (`0x1463403E0`) is the *remote* one **[code]**. The direhorse works
  because the local riding transition `0x1440EA5B0` only needs `GetCurrentMountType == 1`.
- So after a bare server `MountUp` the local client stays in its on-foot context and keeps sending
  on-foot blocks. The server on-foot receiver `0x141082D00` ignores them while `IsMounted`, and the
  banshee NPC (approach order cancelled, wild AI) is ridden by nobody flying **[inferred]**. The local
  flying context is entered by the client's own mount-up flow, probably driven by the replicated
  `mountUpType` (`B+0xA8`) / the catch animation (`IsInMountUp`) **[inferred, not traced]**.
- Use the game's own mount-up types: the request's kind 5 uses `MountUp(agent, banshee, &9)`, and the
  order completion `0x140B93C00` uses arrival types 1..6. Or let `TriggerBansheeCall` (or
  `SpawnPlayerMount` with arrival 3) bring the banshee, without cancelling the order, so the
  completion does the mount-up.

## 6. Recommended first experiments

1. **Q1 (direhorse first, log only, then write).** Server: after linking the clone with `MountUp`
   (puppet direhorse, GUID ready), log once per second `*(clone+0x510)`, `*(clone+0x514)`, the vtable
   of `*(*(clone+0x388)+0x1C0)` (expect `base+0x5B761E0`), `rs+0x90..+0xCF` and the riding block
   `+0xC0/+0xE0`. Then turn on the per-tick `rs+0x80..+0xCF` copy from the network (sender reads its
   own `rs`). Disable the client `RemotePose` hack and the client mount placement for that player.
   Expect: on the other client the clone sits on the saddle, plays riding animations, and the
   puppet follows the rider.
2. **Q2.** Same test with `MountUpOnAgent(cloneMC, puppet)` instead of `MountUp`: check the mount's
   `*(*(M+0x278)+0x358) == clone` (owner) and that nothing despawns the puppet. Log
   `*(cloneMC+0x210)` vs `*(realMC+0x210)` before trying `SpawnMountForAgent` for a clone.
3. **Q3 (own ikran).** `CallTarget t{}`; `TriggerBansheeCall(*(lp+0x278), lp pos + (0, 30, 0) behind,
   &t)` on the server, no order cancel, no `MountUp`. Log `GetLastBansheeCall…` block `0x1499A2260`
   `+0x30`, the slot `mc+0x248`, and the local client's `*(ctrl+0x1C0)` type when the banshee arrives
   and when the player mounts it with the interaction. In a second run call `MountUp(lp, banshee,
   &9)` and compare the local ctx type (expect 7 if the up-type drives the local flying context).
   Also log `GetStat(*(agent+0x6C8), 0xDD)` on the server agent to see whether the save has the
   unlock.

## 7. Addresses and patterns (unique in the code section of `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `SelectContext(ctrl, u8 force)` (server) | `0x140C1E9C0` | `40 55 56 57 41 56 48 83 EC 28 44` |
| `SetContext(ctrl, ctx)` (stub) | `0x141F63A10` | `E9 ? ? ? ? D8 E1 9F` |
| server ctrl create contexts (slot 13) | `0x140B44DB0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B D9 E8 EE 96` (ends in rel32 bytes, fragile) |
| server riding ctx ctor | `0x14145A390` | `48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 AB F9 3F` (fragile tail) |
| server riding ctx Enter / Update | `0x141523A50` / `0x14150B510` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 48 8B F9 E8 43` / `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 50 48 8B F9 33 DB` |
| server flying ctx ctor / Update | `0x14145A1C0` / `0x14150A7C0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B FA 48 8B F1 E8 26 FA` / `40 55 53 56 57 41 56 41 57 48 8D 6C 24 E8` |
| `WriteRidingBlock(ctx)` (ctx slot 32) | `0x142968B90` | `48 8B C4 41 56 48 81 EC E0 00 00 00 4C` |
| `WriteOnFootBlock(ctx)` (default slot 32) | `0x141F87C00` | `48 8B C4 41 55 48 83 EC 60 4C` |
| server riding-block receiver | `0x1410849E0` | `48 8B C4 48 89 58 18 48 89 68 20 56 57 41 55 41 56 41 57 48 81 EC 10` |
| server block-receiver registration (`pc+0xB7B0`) | `0x14101EF50` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57 48 8D 6C 24 80 48 81 EC 80 01 00 00 48 8B 15` |
| `IsRidingGroundMount(agent)` | `0x14244BA50` | `40 53 48 83 EC 20 48 8B 99 78 02 00 00 48 8B CB E8 6B` |
| `BansheeCallRequest(mc, req)` | `0x140B3D340` | `48 89 54 24 10 48 89 4C 24 08 55 56 57 41 55 48 8D AC` |
| `CanCallBanshee(mc, int* err)` | `0x140C0E750` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F9 48 8B DA 48 8B 49 08 83` |
| `CanCallMount(agent, int* type, u8 force)` | `0x14210BC80` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B E9 45 0F` |
| `HasPerm(perm, id)` (stat 0xD2/0xD3/0xE9/0xDD) | `0x142A74DF0` | `48 83 EC 38 48 8B 41 08 0F 57` |
| `GetStat(statComp, int* id, ?)` → float | `0x141D182D0` | `4C 8B 0D B1 94 98 07 4D` (RIP disp unmasked, fragile) |
| `TriggerBansheeCall(mc, pos, CallTarget*)` | `0x140C11830` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 50 48 8B EA 49` |

Data: server ctrl vtable `0x14590DEC8` (slot 2 `0x141F63A10`, 13 `0x140B44DB0`, 14 `0x141F871C0`,
21 `0x140B9B020`); server riding ctx vtable `0x145B761E0`; block descriptors `0x1499A12B0` (on-foot),
`0x1499A13A0` (flying), `0x1499A13C8` (riding), `0x1499A13E8` (swimming), `0x1499A1FF8` (MC),
`0x1499A2260` (call failure), `0x1499A2068` (call state); `GetBlock(container, u16 id)` `0x14094D4E0`;
`SelectContext(ctrl,0)` thunk `0x140B40990`; local flying-less transition lists `0x143E343D0`,
`0x143E36110`; mount NPC ridden path `0x143AEABF0`.
