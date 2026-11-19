# Mounts v4: local mount/dismount broken, remote rider not seated (static analysis + code review)

Same build and conventions as `mounts_v2.md` / `mounts_v3.md` / `riding.md` (image base
`0x140000000`, read in `afop_dump.exe`). **[code]** = read in decompiled/disassembled code or in our
source, **[inferred]** = deduced. Nothing here was run in game. Report of 2026-11-19 (two PCs).

## 0. Summary

- **B (we can't mount/dismount our own mount).** None of our hooks has a wrong signature, and none
  of them is on the game's mount-up or dismount path (the full caller lists are in §2). Two things
  can still change what the player sees:
  1. **`HasPerm` ids 2/3 forced true (and `HasAbility` 0/1).** This turns on the client's "call
     direhorse" / "call ikran" input conditions (`0x143C3AF70` / `0x1442FD670` → `CanCallMount`)
     whenever we are on foot, even for a save that never had them. The call action and the
     "mount up" interaction can then use the same input. It also changes fast travel ("arrive on
     your mount", MC slot 10 `0x140B97450` always gets pending state 6). **[code for the effects;
     that the input is shared is inferred]**
  2. **The game's "mount up" request mounts the slot-0 ikran first.** `0x140B3EFE0`: if not mounted,
     it mounts `*(mc+0x248)` (slot 0, banshee) if one exists, otherwise `*(mc+0x298)` (slot 1,
     direhorse), through `0x140B7C210` → `MountUp(agent, it, &6)` **[code]**. Our "ikran" button
     (`SummonPending` → `SpawnFor` → `SpawnMountForAgent`, **order cancelled**) leaves a banshee in
     slot 0. After that, every mount-up request targets that ikran, wherever its AI or our cancel
     left it, and not the direhorse you stand next to. That ikran's `MountUp(&6)` never enters the
     local flying context (`mounts_v3` §3.4: up types 1/3 wait for `fs+0x2C5`; 6 was not traced).
     **[inferred: the most likely cause of "I can't climb on"]**. Dismounting is not blocked by any
     of our writes. If the rider sits on a mount that our `MountUp(&0)` linked (the summon button),
     the local client never went through the mount-up flow, and the game's dismount input may never
     offer itself **[inferred]**.
- **A/C (remote rider not attached).** This is expected with the defaults: `gToggleRiding = false`.
  The replica never enters the remote riding context, so it is an on-foot character placed by
  `PlaceEntity` on the network pose every frame (`ShowReplica`: `IsRiding()` stays false). The
  copied player vars (`IsMounted`, `MountedStateMode`, …) give a riding pose only while nothing
  moves. Once the mount moves, the remote controller's default (on-foot) context computes on-foot
  locomotion from the position deltas, and its per-frame writers (`0x143E8FBB0`, MotionTypeMode
  `0x143E772B0`) override the copied values, so the graph falls back to on-foot idle/run. Nothing
  attaches the rider to the saddle bone, so it does not follow the horse's idle motion
  **[code for the writers and the gating; the visual chain is inferred]**.

## 1. Code review: what we install and write (verified in source)

| Item | Where | State | Effect on the local player |
|---|---|---|---|
| `HasPerm` 0x142A74DF0 (ids 2,3 → true) | mounts.cpp InitMounts | created, enabled by `MH_EnableHook(MH_ALL_HOOKS)` (main.cpp / application.cpp HookCursor) | see §2.1 |
| `HasAbility` 0x142A74E60 (ids 0,1 → true) | same | enabled | only reached from `CanCallMount` (§2.1) |
| `CallBlockedHere` 0x14244BB50 | same | enabled; changes only the result for return address `0x140A9D394` (placement check `0x140A9D370`) | signature `(agent, float*, char) → byte` matches **[code]**. `0x140A9D370` is also called from MC slot 9 `0x140B894F0`, see §2.2 |
| `CallFailure` 0x140BF97B0 | same | enabled, logs and passes through | real signature `(mc, int*, int*)`; our pass-through of 3 qwords is safe |
| `CanCallMount` 0x14210BC80 hook | function still in the file | **not created** (comment: "dismounting stopped working with it hooked") **[code]** | none |
| `RemotePoseUpdate` 0x143CB5190 | mounts.cpp (`kClientRidingHack = true`) | hooked; returns at once while `gToggleRiding` is false | none |
| per-agent anim hook 0x1437D1930 | player_clone.cpp `AnimUpdate` | kind 2 (local): only reads (`ReadLocal`, `ReadLocalRider`); kind 0 + `IsLocalMount`: `ReadLocalMount`, read only | none: no writes to the local agent or its mount **[code]** |
| `ShowRemoteMount` | mounts.cpp | writes only agents whose GUID is in `gShown` (our puppets) | none |
| `ProcessMounts` / `SeatOnMount` / `SeatRider` / `Teleport` | mounts.cpp | clones only (`riders` built from `gClones`) | none |
| `SummonPending` (F8 ikran/direhorse buttons) | mounts.cpp | `SpawnMountForAgent` on **our** MC, approach order **cancelled** (`slot+0x30 = 0`), then `MountUp(lp, it, &0)` | fills slot 0/1 with a mount whose order is gone, and links without the game's mount-up flow (§2.3) |

## 2. B in detail

### 2.1 Every caller of the hooked readers [code]

`HasPerm` (E8/E9 scan of all executable sections):

| Caller | id | What it is |
|---|---|---|
| `0x14210BD58`, `0x14210BD83` | 2 / 3 | `CanCallMount` (type 1 / type 0, no force) |
| `0x14210C50A`, `0x14210C56A` (jmp) | 2 / 3 | `CanUseMount(agent, int* kind, u8 force)` `0x14210C490`: kind 1 → true; kind 2: force ? (mounted && type 1) : HasPerm(2); kind 3: force ? (mounted && type 0) : HasPerm(3) |
| `0x14101B884` in `0x14101B580` | 3 | fast-travel target list (ikran-only targets) |
| `0x14419AA50` | 1 | not hooked |
| `0x1442581B0` | 0 | not hooked |

`HasAbility` ids 0/1 are passed only by `CanCallMount` (`0x14210BD67` id 0, `0x14210BD95` id 1). All
other callers pass 2..0x1C (`0x143CFD9A1`: 0x1C, `0x144463D78`: 2, the obfuscated `0x152A08DCE`:
`0x80-0x71` = 0xF, …) **[code]**. Indirect calls were not scanned.

`CanCallMount` returns false at once when `IsMounted(mc)` (`0x1428F7CD0`, first test) **[code]**. So
while mounted, the hooks change nothing: **dismount cannot be affected by them**. On foot, their
callers are:

- `0x143C3AF70` (type 1, direhorse) and `0x1442FD670` (type 0, ikran): one-line wrappers stored in
  input/action condition vtables (`0x146225080`, `0x146224630`, next to similar entries). They are
  the "call mount" action conditions, and with the hook they are always true on foot **[code]**.
- `0x1442311F0` (vtable `0x14649D010`): the client's whistle input update, `CanCallMount(…, 0, force
  1)` → `HasAbility(1)` **[code]**.
- `0x140B3D340` `BansheeCallRequest` (server).
- `0x140B894F0`, MC slot 9 (below).

`CanUseMount` (`0x14210C490`) callers: MC slot 10 `0x140B97450` (fast travel with a mount: kind
2/3 now always write `mc+0x2FC..+0x318`, pending state `+0x310 = 6`; it then always calls
`Dismount(mc)` and releases the slots that `0x142214FC0` rejects), the fast-travel request
`0x14114CBA0` (travel type `0x200000005` "arrive on direhorse" when the target flag bit 4 is set and
`CanUseMount(2, 0)`), and the fast-travel target filter `0x1411AAEA0` **[code]**.

### 2.2 Server MC vtable (`0x14590E7A8`), mount/dismount entries [code]

| Slot | VA | Does |
|---|---|---|
| 8 | `0x140B890A0` | Dismount (inlined body of `Dismount` `0x140AD50B0`: link cleared through `0x140AD4F00`, the mount's last pose saved in `+0x330..+0x338`) |
| 9 | `0x140B894F0` | `Dismount`, then `CanCallMount(agent, &t, 0)` and placement `0x140A9D370(mc, agent pos)` (our `CallBlockedHere` forces "not blocked" there), then writes the block of descriptor `0x1499A2130`: "dismount and send the mount away/keep it callable" **[inferred meaning]** |
| 10 | `0x140B97450` | fast travel with a mount (above) |

The mount-up request: `0x140B3EFE0` (not mounted → slot 0 banshee if present, else slot 1
direhorse) → `0x140B7C210(mc, &idx)` → `MountUp(agent, *(*(*(mc+0x248+idx*0x50)+0x28)+8)+0x28, &6)`.
`0x140B7C210` is also used by `0x14140F4B0` (a script/interaction handler, idx from its `+0x1D4`)
**[code]**. Who calls `0x140B3EFE0` was not traced (no direct call found before the session cut).

### 2.3 Most likely culprits, ranked

1. **[inferred, high] A stale ikran in our slot 0.** Any ikran from the F8 button (or from the
   whistle test) stays in `mc+0x238` slot 0 with its order cancelled. The mount-up request
   (`0x140B3EFE0`) always prefers slot 0, so "mount" goes to that ikran, which is far away or
   unreachable, with up type 6. Pressing near the direhorse then does nothing visible, or links us
   to a far ikran without the local flying context.
   **Fix:** never leave a summoned mount with a cancelled order, and free slot 0 when the ikran is
   not in use: drop the `gCancelOrder` in `SpawnFor` for **our own** summons (keep it for clones), or
   release the slot after a dismount with `0x140BD5D80(mc, &type)` (as slot 10 does). For the test,
   don't press the ikran button in the session, or release slot 0 once at start.
2. **[inferred, medium] Our instant `MountUp(lp, it, &0)` from the F8 buttons.** It links without
   the game's mount-up interaction (no catch animation, no local mount-up state), so the local
   dismount input may never be offered. **Fix:** for our own mount, let the game's request do it:
   `0x140B3EFE0(mc)` on the server thread (or the player's own interaction) instead of `MountUp(&0)`.
3. **[inferred, medium] `HasPerm`/`HasAbility` hooks turn on the "call mount" input conditions** on
   foot for every save (`0x143C3AF70`/`0x1442FD670`). If the call action shares the input with
   mount-up, it can take it first. The removed `CanCallMount` hook had the same effect, more broadly
   (it was also true while mounted, which explains the dismount break seen then). **Minimal fix:**
   make the hooks answer true only on the server thread for the request path, i.e. only when the
   return address is `0x14210BD5D`/`0x14210BD88`/`0x14210BD6C`/`0x14210BD9A` **and** the caller is
   `BansheeCallRequest` (or simply only while `SummonPending`/`RequestBanshee` runs, with a
   thread-local flag). Or remove them: our summon path does not need them (`SpawnMountForAgent`,
   `MountUp` and `TriggerBansheeCall` check no unlock, mounts_v2 §4/§5.3).
4. Not the cause **[code]**: `CallBlockedHere` (one call site, correct signature), `CallFailure`
   (pass-through), `RemotePoseUpdate` (no-op with toggle off), the anim hook (read only for the local
   player and its mount), the clone/puppet code (clones only).

**One-test validation (log once per second on our server thread):** `*(mc+0x248)` and
`*(mc+0x298)` (slot 0/1 handles, resolve to agent and print its position and distance to us), slot
order ids `+0x30` of each slot, `IsMounted(mc)` / `mc+0x30`, and hook-hit counters for `HasPerm`
(by return address) and for `0x140B3EFE0` / `0x140B7C210` / `MountUp` / MC slots 8 and 9 (temporary
log hooks). Press mount next to the direhorse. Expected if culprit 1 is right: `0x140B7C210` with
idx 0 and the far ikran. Then repeat with the hooks of §2.3-3 disabled.

## 3. C: how the game seats a co-op partner on an observer's client

### 3.1 Native sequence [code, from mounts_v2/v3 + riding.md; re-checked call targets]

1. **Rider's own client:** local riding transition `0x1440EA5B0` (`GetCurrentMountType == 1`), local
   riding context. Its riding block is sent to the server.
2. **Server (owner of the rider agent):** `MountUp(rider, mount, &up)` `0x140B7C270` →
   `SetMountState` on both MCs (MC block `B+0x30/+0x38` partner GUID, `B+0x90` type, `B+0xA8`
   mountUpType), `rs+0x90` = mount matrix once. The MC block change runs `SelectContext`
   `0x140C1E9C0` → server riding context (vtable `0x145B761E0`). For a client-driven rider, the
   receiver `0x1410849E0` writes `cs+0x28` (rider matrix), `cs+0x30` (yaw/pitch), `rs+0x80/+0x90..`
   (mount pose) and the scalars every tick. The context's `WriteRidingBlock` `0x142968B90` replicates
   them (only when `agent+0x510 != 2`).
3. **Observer client:** `MC_OnReplicated` `0x143E1C5B0` fills the replica's client MC (partner GUID
   `+0x18/+0x20`, type `+0x30`). Each riding block becomes a **mode-2 snapshot**, and
   `RemotePose::Update` `0x143CB5190` → `0x143CFA790` sets `*(cs+0x50)+4 = 1` and interpolates
   `rs+0x90` every frame. The remote riding transition `0x1440EA570` (`GetCurrentMountType(R)==1 &&
   rs+4`) switches the replica's controller (class A, `0x1463401A0`) to the **remote riding
   context** (`0x146438CA8`):
   - Enter `0x1440F7340`: resolves the partner mount (`GetMountPartner` `0x1428DCCA0`, by GUID).
   - Update `0x1440E2760`, every frame: `Entity::SetTransform(mount, rs+0x90)` `0x142E07500`, rider
     helpers `0x144137230`, `0x144140200` (mount NPC vars), `0x144146F50` (**graph link:
     `GraphMergeParentMasks(riderGraph, mountGraph)` `0x14185B590`**, mount bone set
     `0x143BA51F0`, rider vars `+0x3504 +0xEDC …`, the riding state machine `0x143C17260`), then
     **`AttachRiderToMount(R, boneIdx)` `0x143CFDF00`** with `boneIdx = 0x143C72C60(mount)`, which
     puts the rider's CharState transform on the saddle bone.
   - `SetContext` writes `ControllerContextIndex` (`vars+0x15C`) and the per-context component
     flags. The graph's riding branch is then driven by `IsMounted +0x1E4`, `MountedStateMode
     +0x1154`, `ControllerContextIndex +0x15C` plus the merged mount masks.

### 3.2 Why ours fails

- **Default mode (the report):** no riding context on the observer. The clone is on foot on our
  server, so its snapshots are mode 1 and `0x143CF7A80` clears `rs+4` every frame. Our client hack
  that would set it (`RemotePoseUpdate`) is off (`gToggleRiding false`). So: no
  `AttachRiderToMount`, no graph merge with the mount, and `PlaceEntity` from `ShowReplica` puts
  the replica at the network position every frame (it can't follow the saddle bone). The copied
  504 vars carry `IsMounted`/`MountedStateMode`/`ControllerContextIndex = 8`, but the default
  context's per-frame writers and the missing mount graph masks pull the graph back to on-foot
  locomotion as soon as the position changes **[inferred for the graph part]**.
- **Native mode (toggle, off):** the clone is not driven by a client, and the per-tick
  `SeatRider`/`SeatOnMount` wrote the clone's **own** stale matrix (`rider+0x40`, placed by
  `PlaceEntity`), not the sender's. The clone was also placed with `PlaceEntity` every tick
  (player_clone.cpp `IsSeatedCharacter`), so two writers fought. And the puppet is a
  `SpawnNpcAt` NPC with the `wildlife_*` config, linked with `MountUp(&0)` while we also place it
  every tick (`PlaceEntity(it->mount, …)`). Hence the floating mount and no rider **[code for the
  writes; outcome inferred]**.

### 3.3 Recommended approach (ranked)

1. **[high] Client-side remote riding context, no server link** (riding.md §6, already in the code
   behind `gToggleRiding`). Turn it on for the direhorse only and fix two points in the current
   code:
   - In `ShowReplica`, `IsRiding()` must be true as soon as `FlagRiding` succeeded (it is, through
     `gRiding`). Check that `PlaceEntity` stops then: the context sets the rider's transform from
     the saddle bone, and our per-frame `PlaceEntity` must not run after it.
   - `ShowRemoteMount` keeps placing the puppet replica (`!shown.linked`). That is fine: the
     context writes the same matrix from `rs+0x90` (`FlagRiding` copies `mount+0x40`), so the two
     agree.
   - Ikran: same recipe with `cs+0x48` and the remote flying context (`0x146437A58`), afterwards.
2. **[medium] Var-only, no context:** after the var copy in `ShowReplica`, call
   `GraphMergeParentMasks(*(R+0x388)->vfunc[0x158](), *(M+0x388)->vfunc[0x150]())` `0x14185B590` and
   `AttachRiderToMount(R, 0x143C72C60(M))` `0x143CFDF00` every frame, and skip `PlaceEntity` for `R`.
   Cheaper, but it misses the context's state machine `0x143C17260` and the vars it writes.
3. **[low] Native server riding:** only with the sender's own `cs+0x28` matrix, `cs+0x30` yaw/pitch
   and `rs+0x80..+0xCF` / scalars sent over the network (mounts_v3 §1 recipe), no `PlaceEntity` of
   the clone or the puppet while linked. More moving parts, and it already crashed once.

**Trace points for one in-game test (approach 1, direhorse), on the observer, 1 Hz:**
- replica `R`: `*(*(R+0x388)+0x1C0)` vtable (expect `base+0x6438CA8`, type 8), `mcR+0x18/+0x20/+0x30`
  (mount GUID, 1), `*(*(*(R+0x1A8)+0x50)+4)` (expect 1 after our post-hook), snapshot mode
  `*(int*)**(u64**)(*(ctrl+0x5A0)+8)` (1 = on foot, expected: we override it), vars `+0x15C`,
  `+0x1E4`, `+0x1154`;
- hit counters of `0x1440E2760` (context Update) and `0x143CFDF00` (attach) for `R`;
- `R+0x94` vs the puppet replica's saddle (`M+0x94` + about 1.8 m up) and vs the network pose.

Expected: the vtable switches to remote riding, the attach counter rises every frame, and the rider
sits on the saddle and bobs with the horse's idle. If the context enters but the rider still
idles, compare `+0x15C`/`+0x4C` between sender and observer (riding.md §6 risks 3/4).

## 4. Addresses

| What | VA |
|---|---|
| `CanUseMount(agent, int* kind, u8 force)` | `0x14210C490` |
| "call direhorse" / "call ikran" input conditions | `0x143C3AF70` / `0x1442FD670` (in vtables at `0x146225080` / `0x146224630`) |
| whistle input update (client) | `0x1442311F0` |
| server MC vtable (slot 0) | `0x14590E7A8`; slot 8 `0x140B890A0`, 9 `0x140B894F0`, 10 `0x140B97450` |
| mount-up request (slot 0 first, then slot 1) | `0x140B3EFE0` |
| mount owned slot idx (`MountUp(&6)`) | `0x140B7C210` |
| fast travel request / target filter / list | `0x14114CBA0` / `0x1411AAEA0` / `0x14101B580` |
| area "blocked" check `(agent, float*, char) → byte` | `0x14244BB50` (callers `0x140A9D38F`, `0x14130E085`, `0x14150A882/8B0`, `0x14419B9A5`) |
| call failure `(mc, int*, int*)` | `0x140BF97B0` |
| release mount slot | `0x140BD5D80(mc, int* type)` |
