# Movement replication: owner client → server → observer (static analysis)

Build and conventions as `state_blocks.md`, `clone_context_tick.md`, `guest_requests_mounts.md`
(`afop_dump.exe`, image base `0x140000000`). **[code]** = read in decompiled/disassembled code at the
address given, **[inferred]** = deduced, not seen. Static only, 2026-11-22. Nothing was run.
Clock units are milliseconds: frame `dt = *(clock+8)` is scaled by `0.001` to seconds in every
consumer below (`0x1457C3FA0 = 0.001`) **[code]**. Clocks: `*(0x1499A1588)` client,
`*(0x1499A1590)` server (picked by TLS realm byte `+0x3E0 == 3`).

## 0. Answers

1. **Riding block xrefs** (§1). The observer gets a snapshot per *received message*, not per frame:
   listener `0x143C8F180` pushes `{mode 2, hdr+0x20, local now, reset, clone of block}` into the
   RemotePose ring (`0x143C8EDE0`); `RemotePose::Update` plays the ring back at the pace of the
   **header time deltas** (`0x143CF4A70`). The header time is the *sender's send clock*: on an
   observer that is the server's clock when it serialized the relay. The server relays block 11 at
   most every `desc+0xC0 = 100 ms` (`0x142A5F990`). See §2 for what makes this stutter.
2. **Server dismount** (§3). Neither the riding receiver `0x1410849E0` nor the server riding context
   Update `0x14150B510` has a staleness timer or timeout **[code]**. Feeding blocks "only when new"
   cannot by itself dismount. Code that dismounts a server rider: (a) the context Update's
   force-unlink when the partner handle stops resolving or the MC type is no longer 1, (b) the
   riding state machine entering a state with id 1..6 (dismount types; block `+0x140`, triggered by a
   change of block `+0x188`), (c) the water-depth check forcing state 4, (d) MC event handlers and
   the world-change path. Static analysis can't tell which one fires at 8.5 s. One run with the
   hooks in §3.4 can.
3. **Rider height** (§4). On the observer **and** on the owner the rider's CharState transform is
   set every frame to the world matrix of one mount bone (`AttachRiderToMount 0x143CFDF00`, no
   offset). The bone is found by name from the rider's settings (`0x143C72C60`). Any vertical motion
   beyond that comes from the mount replica's animation (the bone) plus the rider's own animation
   graph. On a remote rider these are driven by different inputs than on the local one (list in
   §4.3). The most likely cause of 2× bob: the puppet mount's gait is not phase-locked to the
   rider's [inferred].
4. **Blocks 14 and 82** (§5). Block 14 = **aim target**: world aim point `+0x68`, aimed-at entity
   GUID `+0x88/+0x90`, flag `+0xA8`. Owner writer `0x14445C570`; the server reads it by polling
   (`0x1427A8420` …); the observer uses it for aim (`0x1440043E0`). Block 82 = one float `+0x30` of
   the player's *environment effect* component. The server reads it every tick in `0x140C19D50`;
   the client writer is virtualized.
5. **Generic path** (§6). The received block goes through **one** listener per (container, block
   id). The listener gets the *received copy*, then the fields are copied into the container's
   block, and on the server (`C+0x308 == 0`) that block is marked dirty, which is what relays it.
   Only types with a registered listener need a call. On a player's server container those are
   9/10/11/12 (movement receivers) and the event types. Blocks 14 and 82 have **no** server listener:
   their consumers read the container block directly, so writing it and dirty-marking it is enough.

## 1. Riding block (id 11, global `0x1499A13C8`): every reference [code]

| Ref | Function | Side | What |
|---|---|---|---|
| `0x14101F4E6` | `0x14101EF50` | server | registers receiver `0x1410849E0` on `C+0xC0` (player receiver object `agent+0xBC8`) |
| `0x141A95339` | `0x141A95290` | owner | writer tail, called from `0x142968B90` at `0x142969606`: **reset flag** field `+0x30` (§2.2) |
| `0x1428C4930` | `0x1428C4920` (no `.pdata`) | owner | riding contexts' vf `+0x108` (slot 33): `0x142A65340(C, 11)`, a jump into virtualized code (`0x14F582660`); "send now" (`C+0x130[11] = 0`) is **[inferred]**. Called by `0x14382EE20` after the writer (client only) |
| `0x142914F8D` | `0x142914F20` | both | riding-base Exit (vtable `0x145F7BBD0` slot 20). Called by the server riding Exit `0x141513020` and the local riding Exit `0x1440ED920`. Clears agent flags `0x4A/0x4B/0x1E/0x20` (`agent+0x6C8`) and tail-calls `0x142BD7DD0(C, 11)`, a jump into virtualized code (`0x14F6E6850`) **[code]**; that it sets `C+0x130[11] = INT64_MAX` is **[inferred]** (§6.3) |
| `0x142968BF0` | `0x142968B90` | owner | **WriteRidingBlock** = slot 32 of server `0x145B761E0`, base `0x145F7BBD0`, local `0x146438B90`, remote `0x146438CA8`. Gate `agent+0x510 != 2 && +0x514 == 2`. Only direct caller `0x1440EE1DA` (client) |
| `0x142A38FFC` | `0x142A38F90` | both | block factory (0x298-byte block) |
| `0x142B5528B…554D9` | `0x142B55070` | both | type registration: `+0xB8 = 1`, `+0xBC = 1`, **`+0xC0 = 100`**, `+0xC4 = 0`, `+0xC8 = 1`, `+0xCC = 0`. On-foot (`0x142AFAAE0`) uses the same values except `+0xCC = 1` |
| `0x143BCA9CA`, `0x143BCAC48` | `0x143BCA490` | observer | RemotePose ctor: sets `C+0x2CA = 1` (delayed apply), registers listener (vtable `0x1463390B0`, functor `0x143C8F180`) for block 11 on the remote agent's `C+0xC0`. If the MC block `+0x90 == 1`, applies the current block once (`ApplyRidingSnapshot` at `0x143BCAC67`) |

No server-side consumer reads block 11 other than the receiver. The server never runs the writer
(clone_context_tick.md §2).

### 1.1 Block layout (writer `0x142968B90` → server receiver `0x1410849E0` → observer `0x143CFA790`) [code]

| Off | Type | Owner source | Server receiver | Observer apply |
|---|---|---|---|---|
| `+0x30` | u8 | reset flag (§2.2) | – | snapshot reset (listener) |
| `+0x48` | i32 | stance `cs+0xF8` | SetStance | SetStance |
| `+0x60` | v3 | look `look+0x34..` | look filter reset | look filter (lerp) |
| `+0x80` | v3 | rider pos `s28+0x50` | rider matrix (with `+0xA0`) | rider matrix (lerp), offset `s28+0x244` = pos − entity pos |
| `+0xA0` | v3 | rider euler (from `s28`) | rider matrix | rider matrix (lerp) |
| `+0xC0` | v3 | mount pos | `0x141147490(rs, +0xC0, +0x100)` → `rs+0x90..+0xCF` | `rs+0xC0..` (lerp) |
| `+0xE0` | v3 | angles from `s28` (computed) | – | rotation rows of `rs+0x90` (lerp) |
| `+0x100` | v3 | `rs+0x80` | `rs+0x80` | `rs+0x80` (lerp) |
| `+0x120` | v3 | `rs+0x130` | – | `rs+0x130` |
| `+0x140` | i32 | **`rs+0x188` riding state id** | `rs+0x188` | `rs+0x188` |
| `+0x158` | i32 | `rs+0x18C` | `rs+0x18C` | same |
| `+0x170` | f | `rs+0x1A0` | `rs+0x1A0` | same |
| `+0x188` | u8 | **`rs+0x1A5` state request counter** | `rs+0x1A5` | same |
| `+0x1A0/+0x1B8/+0x1D0/+0x1E8/+0x200` | f | `rs+0x08/0x0C/0x10/0x14/0x19C` | same | same (`+0x08/+0x10` lerp) |
| `+0x218/+0x230/+0x248` | f | `rs+0x198/0x190/0x194` | – | same |
| `+0x260` | u8 | `rs+0x140 == 0` | – | drives the handle at `rs+0x140` |
| `+0x278` | u8 | `look+0x60` | – | `0x142956FA0` |
| `+0x290` | u8 | `s28+0x189 & 1` | – | `0x142957000(s28, v)` |

The server receiver has **no** guard, no time check and no comparison with the container's block
(`0x1410849E0`). Besides `cs`, it writes only the history ring `0x140BC0D30(recv+0x18, hdr+0x20, …)`.

## 2. Observer: how a relayed block becomes interpolated motion

### 2.1 Chain [code]

```
server send 0x142A5F990 (per container, throttled §6.3)
→ observer receive: 0x142A895D0(C, hdr, msg)                (or later via the C+0x2B0 delay queue, 0x142AA3110)
  → 0x142A7BF70: listener(C+0xC0)[id] (hdr, msg+0x40 = received block)   ← BEFORE the fields reach C's block
     = 0x143C8D980 → functor 0x143C8F180(ctx, hdr, blk)
        reset = blk+0x30 || ring.next == null || ring.next.mode != 2
        0x143C8EDE0(ring, 2, &hdr+0x20, reset, blk)
  → fields copied into C's own block (0x142A1BA50 per meta)
RemotePose::Update 0x143CB5190 (each frame, remote ctrl slot 10)
  → 0x143CF4A70 advance;  prev/next same mode 2 → ApplyRidingSnapshot 0x143CFA790(prev, next, t)
  → 0x143CF77F0, 0x143CFBE20 (velocity = s28 offset / dt, below)
```

Snapshot (0x28 bytes, `0x143C8EDE0`): `+0` mode, `+8` **hdr+0x20 (send time)**, `+0x10` local
clock at receipt, `+0x18` reset, `+0x20` clone of the block. Ring (`*(RemotePose+8)`): `[0]` prev,
`[1]` next, `+0x10` t, `+0x14` speed, `[3]`/`+0x20` queue, `[5]` jitter = running mean of
|Δ(recv−send)|/2.

Push rules: when the queue holds **≥ 12** (`0x148E25F74`), everything but the newest is dropped
(the replica jumps).

Advance (`0x143CF4A70`, constants read from the dump) **[code]**:
- `dtLeft = frame_dt · 0.001 · 1.0` (`0x148E25F70`).
- Segment length = `(next.send − prev.send) · 0.001`. Equal send times → the segment is skipped at
  once. `reset` set → jump to the next snapshot (no interpolation).
- Target depth `N = 300 / desc+0xC0 + 1` (`0x148E25F68 = 300`, riding `desc+0xC0 = 100` → **4**).
  `t += dtLeft / segment` (clamped to 1). `dtLeft -= (1 − t_old) · segment / speed`, where speed =
  `0.85 + (depth−1)/N · 0.15` when depth < N, `min(1, (depth − 4 − N) · 0.1)` when depth > N + 4
  (`0x148E25F64 = 0.85`, `0x148E25F6C = 4`, `0x148E25F60 = 1`), else 1.

  So playback runs on the **header time deltas** and local frame time. The receive times only feed
  the jitter estimate.
- `RemotePose::Update` also passes `now − Σ queued intervals` to `0x142AA3110(C, t)`, which applies
  delayed messages of this agent. This happens only while the next snapshot is mode 1
  (`0x148E25F4F = 1`). For mode 2 the delay is 0.

### 2.2 The reset flag `+0x30` (writer tail `0x141A95290`) [code]

On the owner, each frame: if the block is **not** dirty and no stamp is kept, it stores `now` in
`s28` (`0x142957580`). If it **is** dirty: `flag = (now − stamp) > desc+0xC0` (100 ms), then it
clears the stamp. So the first block after a pause of more than 100 ms carries `+0x30 = 1`, and the
observer snaps to it instead of interpolating over the pause. The value stays in the field until
the next dirty frame.

### 2.3 What makes our feed stutter

| Cause | Evidence | Effect |
|---|---|---|
| Server relay throttle: block 11 sent only when dirty **and** `now − C+0x130[11] ≥ 100 ms` | `0x142A5F990` loop (`desc+0xC8 ∈ {1,2}`, compare `+0xC0`) [code] | The observer's snapshot times are the server's send times: ≥ 100 ms apart, quantized to server ticks (e.g. 100/133 ms) [inferred from code] |
| Content age varies: each relay carries the **last block we fed**, whose sender sample time is 0–50 ms (20 Hz) plus network jitter older than the send stamp | §2.1: interpolation uses send-time deltas only [code]; our feed timing [given] | Distance per segment ≠ speed × segment length → speed pulses each segment (stutter) [inferred] |
| `+0x30 = 1` copied from the sender | listener [code] | that snapshot snaps |
| Bursts (≥ 12 queued) | `0x143C8EDE0` [code] | jump |
| Our `hdr+0x20` to `RidingRecv` | read only by the server history ring `recv+0x18` [code] | **not** what observers see; harmless |

**Fix [inferred]:** on our server, once per tick, write into the clone's block **a sample of the
sender's stream at a fixed delay**: interpolate the received 20 Hz blocks at `now − D`, with `D`
about 100 ms. Then every relayed message carries content whose age is constant, and the send-time
deltas match the motion. Send the blocks with the sender's own timestamps so the server can
interpolate. Force `+0x30 = 0` except after a real pause or a teleport.

## 3. Server: what dismounts a rider

### 3.1 Server riding context (vtable `0x145B761E0`) [code]

ctor `0x14145A390` (`+0x40` agent, `+0x48` cs, `+0x50` locomotion state machine, vtable
`0x145A1CDE0`, `+0x80` last counter = −1). Enter slot 11 `0x141523A50`: `+0x78 = now − dt`,
`rs+0x1A5 = 1`, `rs+0x188 = 0`. Exit slot 20 `0x141513020` (§1, `C+0x130[11] = MAX`). Update
slot 16 `0x14150B510`:

1. `IsGroundMounted = IsMounted(mc) && mc+0x30 == 1` (`0x14244BA50`) and the partner handle
   `0x1428DCCA0(mc)` with `h+0x28 != 0`. **Otherwise: `if IsMounted(mc) → 0x140B95060(mc)` (force
   unlink, `jmp 0x140AD4F00`) and return 1 (leave the context).**
2. `dt = now − ctx+0x78`. Entity ← `*(cs+0x28)` position, heading ← look.
3. If the mount resolves (`0x1423CAB30`), no state is active (`sm+0x10 == 0`), and
   `0x14244F800(world, mount+0x94, settings+0x2240)` (water surface above the mount by more than
   the setting): **request state 4** (a dismount type, below).
4. **If `rs+0x1A5 != ctx+0x80`: request state `rs+0x188`. If accepted, `ctx+0x80 = rs+0x1A5`.**
5. `sm.Update(dt)` `0x142835160`. `0x141568FC0`. `PlacePlayerAgent(agent, rs+0xC0, atan2(rs+0xB0,
   rs+0xB8), 3)`.

No time, age or input check anywhere in it.

### 3.2 Riding states (factory `0x140E57EE0`, update = vf `+0x28`) [code]

| Id | Vtable | Enter | Update | Dismounts? |
|---|---|---|---|---|
| 1..6 | `0x145A1CD08` | `0x1427F3DE0`: anim lookup by id, duration = anim `+0x84`·1000 (0 if none) | `0x140F561D0`: at fraction `settings+0x2248` of the duration (or at once, without an anim) fires "DismountStarted/ForceDismountStarted/Dismounted/ForceDismounted" events, then **`Dismount(riderMC)` `0x140C122E0`**, returns −1 | **yes** |
| 7 | `0x145A1CC78` | duration = MC block `+0x120`·1000, `+0x28` = MC `+0x138` (mount-up) | timer `0x142835120` → −1 | no |
| 8 | `0x145A1CC30` | duration = settings `+0x378` | timer | no |
| 16 | `0x145A1CCC0` | duration = settings `+0x229C` | timer | no |
| 17 | `0x145A1CD50` | duration = `rs+0x168` | `0x140F56170`: at the end `0x140C073B0(mc, 0)` (clears MC block `+0x198`), −1 | no |

So **a change of block `+0x188` together with block `+0x140 ∈ 1..6` dismounts.** The guest's
dismount is most likely carried this way (a counter bump with a dismount-type id) [inferred]: no
client sender of the dismount event exists for the direhorse (guest_requests_mounts.md §0.3).

### 3.3 Other dismount and unlink sites [code]

`Dismount` = `0x140C122E0` → body `0x140AD50B0`, unlink `0x140AD4F00`. Callers:
`DismountRequest 0x140B3E530`; MC vtable `0x14590E7A8` slots 8/9/10 (`0x140B890A0`,
`0x140B894F0`, `0x140B97450`: MC events, ground case dismounts when `agent+0x514 == 2`); world/zone
change `0x1409DDFB0` (from `0x140929EB0`/`0x14092A260`: dismount if mounted, then move the agent);
`0x141515570`, `0x14155DA10` (group helpers); the flying context and flying states 7/8/14/15/33
(`0x141523B70`, `0x141523F70`, `0x14150EBE0`: flying only). `0x140B8E970` (MC slot 2) unlinks for
`agent+0xB8 == 3`.

### 3.4 Which one fires at 8.5 s: undetermined statically. One-run test

Server thread, log-only hooks, each logging the return address and the clone flag:
`0x140AD50B0` (Dismount body), `0x140AD4F00` (unlink), `0x140B95060`, `0x1428322F0(sm, &id)` (log
`id` with `rs+0x188`/`rs+0x1A5` when `sm == ctx+0x50` of the clone). Read each tick: partner handle
`h+0x28`, `mc+0x30`. Expected readings:
- caller `0x14150B59B` → the partner stopped resolving (mount agent gone or replaced: check the
  puppet's lifetime and spawn manager) or `mc+0x30` changed;
- caller `0x140F5636F` → we fed a counter change with `+0x140` in 1..6 (check our block
  `+0x140/+0x188` copy; zero-filled or stale counters are suspects);
- request id 4 without a counter change → the water check.

## 4. Observer: rider height on the saddle

### 4.1 Remote riding context Update `0x1440E2760` [code]

1. If `!IsMounted(riderMC)` or the partner doesn't resolve: keep the context only while state
   `rs+0x188` passes `0x14244CBB0` and the blend timer `0x1427BAE30(ctx+0x78)` is below
   `settings+0x2248`. Otherwise return 1 (leave).
2. If the mount is in the world and alive: `CharState_SetTransform(mountCs, rs+0x90)`,
   **`Entity::SetTransform(mount, rs+0x90)`**, `0x144137230(ctx, mount+0x94)` (ground probe below
   the mount: `ctx+0x94/+0x98/+0x9C` air/ground state, settings `+0x29B4/+0x29B8`),
   `0x144140200(ctx, mount)` (large, mount IK/alignment, not read).
   Always `0x144146F50(ctx, mount)` (not read).
3. Blend `0x143C19350(ctx+0x78, &m)`: while a mount-up/dismount blend runs, rider ← blend matrix.
   **Else `AttachRiderToMount(rider, boneIdx)`**, `boneIdx = 0x143C72C60(mount)` cached at
   `ctx+0x38`.

### 4.2 `AttachRiderToMount` `0x143CFDF00` [code]

`rider s28 transform = orthonormalize(mount skeleton bone[boneIdx] world matrix)`
(`0x143E12C60`, `0x1431AAF30`). If the index is < 0, it uses the mount entity matrix `mount+0x40`.
**No offset.** `0x143C72C60`: the bone name is the string at `+0x30` of `riderCs->vf[0x78]()`
(rider settings), looked up in the mount's skeleton (`0x142D5E740`, `0x14181BED0`). The **local**
riding context Update `0x1440E1AE0` calls the same pair (`0x1440E2622`, `0x1440E2630`), so the
attach itself is identical on owner and observer.

### 4.3 Inputs that differ between the local and the remote rider

| Input | Local rider | Remote rider (ours) | Ref |
|---|---|---|---|
| Saddle bone motion | owner's mount, animated by the local riding sim | **our NPC puppet's** own anim graph (ridden ctx + copied NPC vars), moved by `SetTransform(rs+0x90)` at 10 Hz snapshot rate | §4.1 [code]; puppet graph [inferred] |
| Rider anim vars | local writer `0x14427D160` | our 504-var copy plus remote writers `0x143E8FBB0`/`0x143E772B0` | riding.md §2 |
| Rider locomotion velocity | input | `0x143CFBE20`: `(net pos − entity pos)/dt`, **including Y**. The network pos `+0x80` is the sender's *bone-attached* rider pos sampled at ≤ 10 Hz | [code] |
| `rs+0x08..+0x14`, `+0x19C`, `+0x188`, `+0x1A5` | local sim | snapshot | `0x143CFA790` [code] |
| Ground probe `ctx+0x94..+0x9C` | `0x144137230` on the owner's mount | same function on the replica's position | [code] |
| Our own rider placement (if still on) | – | overrides `s28` or the entity between attach calls | [inferred] |

Most likely 2× [inferred]: the rider's graph adds its gait bob relative to the saddle, and the puppet
mount's saddle bone bobs with its own, unsynchronized gait. On the owner the two come from one
simulation. Check first: (1) turn off any rider placement of ours while mounted; (2) compare
`MountedStateMode`/gait vars of rider and puppet on the observer; (3) a vertical component in the
velocity from `0x143CFBE20` (log `s28+0x244`).

## 5. Blocks 14 and 82

### 5.1 Block 14 (global `0x1499A12B8`, 2 fields): aim target [code]

| Ref | Function | Side / what |
|---|---|---|
| `0x142B99FF0` | registration (`+0xC0 = 0`, `+0xC8 = 0`: not throttled) | |
| `0x14EB44090` | aim/target component base ctor (vtable `0x145F30728`, block ptr at `+0x3F20`, plus block `0x1499A1B08` at `+0x3F28`). Built by `0x142730C50` from server `0x140DBB410` and client `0x1439A4480` | |
| `0x14D185D80` | another holder (vtable `0x145C4F9D0`, block at `+0x68`), from `0x141AB5200` ← `0x140C51DD9` (player comp init) | |
| `0x14445C570` | **owner writer** (client derived class; called at `0x14446C934`): `+0x68` v3 aim world point, `+0xA8` u8 = `0x14445D380(this)`, `+0x88/+0x90` aimed entity GUID (zero GUID `0x149A832E8` when none) | |
| `0x1427BB0C0` / `0x1427CF3D0` / `0x1427A8420` / `0x1427D12A0` | base accessors: `&+0x68`, `HasTarget` (GUID ≠ 0), `GetTargetGuid`, `+0xA8` (vtable slots `0x145F307F8/800`, server copy `0x1459E0C58/60`) | server and observer |
| `0x1440043E0`, `0x143E7D620`, `0x1435B83F0` | observer consumers: aim origin/direction from `+0x68` and `+0xA8` | drives the remote aim pose [inferred] |

The server reads it by polling. No listener is registered for it.

### 5.2 Block 82 (global `0x1499A1768`, 2 fields) [code]

Holder ctor `0x14EF087E0` (base vtable `0x145F6ADA8`, "AgentEnvironmentEffect" settings strings
follow; block ptr at `+0x20`) via `0x142855EA0`. Server derived class vtable `0x145911CD8` (ctor
`0x140A2BB80`, from player comp init `0x140C5A1ED`): per-tick `0x140C19D50` reads **block `+0x30`
(float)** for player agents (`agent+0x514 == 2`) and passes it to `0x1429582E0(this, v)` and
`0x142957040(this, v > 0)`, then mixes it with the agent's environment (wet/zone) effect levels.
The client writer is in virtualized code (`0x1520F3170`, which also builds the holder). Meaning
[inferred]: an environment-effect intensity (wetness or similar) that the server needs. The
correlation reading "movement input intensity" in `state_blocks.md` is not confirmed by code.

## 6. Generic client → server path

### 6.1 Receive [code]

`0x142A895D0(C, hdr, msg)` applies one replicated state message:
- drops it if `hdr+0x44 == 1 && desc+0xB8 == 0 && C+0x308 == 0`;
- drops it if `desc+0xB8 == 1 && C+0x308 == 1 && C+0x30C == 0` (an owner ignores echoes of its own
  owner-written blocks [inferred meaning of `+0x308 == 1`]);
- `C+0x320 = hdr+0x20`, `C+0x328 = hdr+0x38`; optional validator `C+0xE0` (`0x142A604E0`);
- `0x142A7BF70(C, hdr, msg, 1)`: **listener `C+0xC0`[id] `(hdr, received block)`**, then copies
  each field into `GetBlock(C, id)` and, if `C+0x308 == 0`, sets the block dirty (`+0x10 = 1`):
  this is the relay.

On observers, data for remote agents whose `C+0x2CA` is set (RemotePose ctor) is queued at
`C+0x2B0` and applied by `0x142AA3110(C, time)`. Rollback/frame variants: `0x142A73ED0` →
`0x142BB18C0` → `0x142A89CC0(C, V)`. That last one calls the same listener with
`hdr+0x20 = (C+0x50)(C+0x58, C+0x10)` (the container clock) and `V` = the container's own block.

### 6.2 Listeners [code]

One listener per (container, id): list `C+0xC0` (state blocks) and `C+0xA0` (events), registered
with `0x142A7BB40`, found with `0x142A6AAB0`. The player's server listeners come from `0x14101EF50`
(blocks 9/10/11/12 + events, guest_requests_mounts §1.2). The MC ones come from `0x140AA8680`.
**Blocks 14 and 82 have no listener**: their server code reads the container block (§5).

So: **call the receiver for 9/10/11/12** (it is what writes `cs`). For any other owner-written block,
writing the container block `V` with per-field dirty marks reproduces what the network layer does.
Blocks 112, 91 and 57 were not checked.

Our current pattern (write `V` first, then call the receiver with `V`) is equivalent for the riding
receiver: it compares nothing with `V` [code `0x1410849E0`]. The native order is receiver first,
then copy.

### 6.3 Send and throttle [code `0x142A5F990`]

**Correction 2026-11-27 (full Ghidra analysis):** `C` is the entity's replication record
(`FUN_142a6ea40(registry, &guid)`), and `C+0x130` is a **tree keyed by block id**, not an array:
node `+0x20` = id (u16, `desc+0xD4`), `+0x28` = last send time; lookup `0x142970900` [code]. That is
why reading `C+0x130 + 8*id` live gave nonsense.

Callers [code]: `0x142A0B510` sends one entity to **one peer** (mode `param_2 = 1`, category mask
`0xF4`, `param_3` = 2 on the first send to that peer, else 0); `0x142A91FD0` builds the full state
(masks `3`, `0x100`, `4`); `0x142A5EF10` (`5`, `0xF4`), `0x142A5EF60` (`3`, `0x103`), `0x142A661A0`
(`6`, `0x103`). In mode 1 two sources are sent:

1. the record's **dirty blocks** (`C+0x80` list, per block `thunk 0x14F6548E0`, virtualized), with
   the throttle below;
2. the record's **forward list `C+0x150`** (0x50-byte entries), filtered by `desc+0xBC & mask`
   (mask `0x100`: `desc+0xB8 == 0` and `desc+0xBC & 3 == 0`; mask `3`: skipped when
   `desc+0xB8 == 0`).


Per container and per block: sent if the block is dirty or `desc+0xC8 == 2`. For `desc+0xC8 ∈
{1, 2}` on normal (non-initial) sends: **skipped while `now − C+0x130[id] < desc+0xC0`**, and
`C+0x130[id] = now` after each send (`0x142A5FC10`). Riding and on-foot: 100 ms, so at most 10 Hz.
Blocks 14 and 82: no throttle.

**Review 2026-11-22: `0x142A65340` and `0x142BD7DD0` are each one `jmp` into virtualized code
(`0x14F582660`, `0x14F6E6850`); their effects below were not read.** `0x142A65340(C, id)` is taken
to set `C+0x130[id] = 0` (send at once) and the riding Exit's `0x142BD7DD0(C, 11)` to set it to
`INT64_MAX` **[inferred]**, which would stop block 11 from being relayed for that agent until reset.
Confirm live (read `C+0x130[11]` after a dismount) before acting on it; if a second mount-up shows
no riding on observers, `0x142A65340(C, 11)` after `MountUp` is the candidate fix.

Header written with each message (`param_6+0x30`): container GUID (`C+0x2F8/+0x300`), send time
twice (`hdr+0x20/+0x28` on the receiver), `C+0x320` [code: layout; that the clock callback
`*(C+0x40)` is the network-synced clock is inferred].

### 6.4 Two relay paths: state (`desc+0xCC == 0`) and forwarded messages (`desc+0xCC == 1`) [code]

Descriptor constructor (on-foot `0x142AFAAE0`, riding `0x142B55070`, 0xE0 bytes): `+0xB8 = 1`,
`+0xBC = 1`, `+0xC0 = 100`, `+0xC4 = 0`, `+0xC8 = 1`, `+0xD0 = 1`, `+0xD4 = id`, `+0xD8 = 0`,
`+0xDC = 0x10000`, `+0xDE = 1`, `+0xDF = 0`. **The only difference between on-foot (9) and riding
(11) is `+0xCC`: 1 for on-foot, 0 for riding.** The per-type declare functions (`0x142994D40`,
`0x1429B27F0`) only declare variables. Whether something later changes `+0xBC` was not read: read it
live.

Server receive `0x142A74850` (`BShared_ReplicationNetworkProcessor.cpp`, payload from a peer): for
each block entry of the payload, `0x142A89930(C, hdr, entry)` applies it (thunk `0x14F5F25B0`, or
queued on `C+0x2A8` when `C+0x2CA` and `desc+0xD8 == 1`). **If `desc+0xCC == 1` and the apply
succeeded, the 0x50-byte entry is copied into `C+0x150`** and `C+0x2C9 = 1`: the forward list of
§6.3. Entry: `+0x00` 16 bytes, `+0x10` 8 bytes, `+0x18..+0x37` header, `+0x38` time (rebased with
`C+0x318`), `+0x40` block data object (`+0x18` = desc; released through its vf0(obj, 1)), `+0x48`
u16, `+0x4A`/`+0x4B` flags.

So a CC=1 block (on-foot) reaches observers **only as the forwarded copy of a message its owner sent
to the server**. Writing it on the server agent and marking it dirty (our `DriveOnFoot`) applies it to
the server agent, but nothing enters `C+0x150`, so nothing is relayed to the client replicas. That
matches what we measured (2026-11-26): server agent `c0` block 9 updates every tick, its replica `r0`
block 9 stays at its first value, on builds back to f23da96. Riding (CC=0) is relayed from the dirty
state, which is why mounts move and on-foot does not.

Live, 2026-11-27 (probe `game/relay_probe.cpp` on the review branch): our own player's on-foot
blocks reach the game's server as peer payloads to `0x142A74850`, one block 9 entry about every
0.3 s while walking; descriptor live `B8 1, BC 1, C0 100, C8 1, CC 1, D4 9`; every other block in
those payloads has `CC 0`. Entry: `+0x40` = a block instance of the block's own class (block 9
vtable `0x145FAB660`, `+0x18` desc, values from `+0x48`, e.g. the position), `+0x48` u32 `0x10568`.
Bot replay (`c0` block 9 holds the moving position): the replica `r0` block 9 stays all zero, and
**setting `desc+0xCC = 0` live did not change that, even for a bot created afterwards**: the dirty
path does not relay block 9 for another reason (the per-block send `0x14F6548E0` is virtualized).
Restored to 1.

**Fixed 2026-11-27 (sync-supervisor cc73986, `game/guest_movement.cpp` ForwardOnFoot):** after each
on-foot drive, a copy of the agent's block 9 (made by the game's own constructor `0x14F4B3830(0)`,
the moved fields copied with their `-8` flags set) is queued per record and pushed into `C+0x150`
(`0x142A90F50` grows it; `C+0x2C9 = 1`) from a hook on the record's full-state collect
`0x142A91FD0`, i.e. right before the collect: the list is emptied earlier in the same tick, so a
copy pushed after the tick was freed unsent. Our characters' records are only collected in mode 0
(`0x142A91FD0`, every ~100 ms), never in mode 1. Measured: replica block 9 follows the server
agent's within 1 m, `replica.place` 5/5 PASS (was 0/5, 7.7 m), ~10 copies/s, no exception; the
user saw the bot run with its animations.

## 7. What our implementation should change (in order)

1. **Find the dismount culprit with §3.4** (one run). Meanwhile check our riding block copy: never
   send `+0x188` (counter) changes we did not get from the sender, and never zero-fill `+0x140` while
   bumping `+0x188`.
2. **Feed riding (and on-foot) blocks on the server from a fixed-delay resample** of the sender's
   stream (§2.3), once per tick, with `+0x30` forced to 0 except on a real teleport. Expect observer
   snapshots every 100–133 ms with consistent content.
3. **After each server-side MountUp, call `0x142A65340(C, 11)`** (§6.3) so remounts relay.
4. **Rider bob:** remove any rider placement of ours while mounted, then compare puppet and rider
   gait vars (§4.3).
5. **Blocks 14 and 82:** write them into the clone's own container block with dirty marks. No
   receiver call is needed (§6.2). Block 14 carries the aimed entity GUID: map it to the clone-side
   GUID or zero it.

## 8. Not determined

- Which dismount path fires at 8.5 s (§3.4).
- Whether the `C+0x40` send clock is synchronized between server and clients (only deltas matter
  for interpolation).
- The full meaning of block 82 and of rider settings `+0x2248` / `+0x4C8C`.
- `0x144140200` / `0x144146F50` (remote riding helpers) and the puppet mount's anim inputs.
- Who resets `C+0x130[11]` on the server (virtualized code).
- The live layout of a `C+0x150` forward entry for block 9 (log our own player's payloads in
  `0x142A74850`), and live `desc+0xB8/+0xBC` for blocks 9 and 11.
