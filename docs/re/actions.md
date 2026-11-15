# Crouch, jump, fall, climb and arbitrary animations on an NPC puppet (static analysis, PARTIAL)

Same build and conventions as `animation.md` / `player_state.md` (`afop.exe`, image base
`0x140000000`). Every pattern below has exactly one hit in the code section of **both** `afop.exe`
and `afop_dump.exe` (`tools/re/sigmaker.py`). *(rel)* = pattern ends in raw call-displacement bytes;
*(stub)* = protection stub starting with `E9`, callable but fragile. Nothing was run in game.
This is a partial write-up (requested early); open points are listed in §6.

Pointers (client replica, as in `animation.md`):

```
X    = *(agent + 0x1A8)     // anim/character object
A    = *(X + 0x508)         // anim variable set manager (0x1F0 B, ctor 0x143D37900, no vtable)
vars = *(A + 0x18)          // NPC variable object (vtable 0x14633CB88); value of a variable = record + 0x1C
```

---

## 1. Crouch

### 1.1 NPC graph variables (high confidence on offsets and enum strings)

Enum strings read from the enum descriptors that the debug registration `0x143DF3120` passes for
each mode variable (descriptor → `{const char* values, …, count at +0x14}` in the dump):

| Variable (graph name) | Value off in `vars` | Type | Values (index = value) |
|---|---|---|---|
| **NPC Position** (Mode_NPCPosition) | **+0x112C** | int | `0 NotSet, 1 Stand, 2 Kneel` |
| **NPCIsCrouching** | **+0x292C** | u8 | 0/1 ("Is the NPC crouching.") |
| NPC Style (Mode_NPCStyle) | +0x117C | int | `0 NotSet, 1 Combat, 2 Casual, 3 Cautious, 4 Low, 5 Suppressed, 6 Strafe, 7 Flee, 8 Investigation, 9 Injured, 10 UnderFire` |
| NPC Speed (Mode_NPCSpeed) | +0x1154 | int | `0 NotSet, 1 Idle, 2 Walk, 3 Run, 4 Sprint` (pins the enum `animation.md` had as candidate) |
| NPC AimDirection | +0x1104 | int | `NotSet, Forward, Backward, Left, Right` |
| NPC Weapon | +0x11A4 | int | `NotSet, Pistol, AssaultRifle, SubMachineGun, LightMachineGun, Shotgun, SniperRifle, Unarmed, FlameThrower, RPG, Melee, Bow, Turret, DoorGunner` |
| IsPlayerInCrouch | +0x2A8C | u8 | (about the local player, for NPC reactions) |
| NPCState / PreviousNPCState | +0x1DC4 / +0x1E1C | int | `Passive, Alert, Aggressive, Panicked, Inactive, NotSet, Tracking, Injured, Angry, Nervous, Hunkered` |
| NPCAnimVariation | +0x290C | int | `Default, CasualAuthoritative, WorkerOld, AsymmetricalCasual, AuthoritativeStiff, Injured` |

Writers of `NPC Position +0x112C` besides the setter callback `0x143D21E00`/copies:
`0x143828020` (client, pattern `40 53 48 83 EC 20 48 8B 51 18 48 8B D9 83`): for an NPC
(`agent+0x514 == 1`) it sets `+0x112C = 1 (Stand)` while `*(u8*)(*(agent+0x1A0)+0x13C) & 1`, and
resets it to 0 when the bit clears and the value was 1. So **Kneel (2) only arrives through anim
commands / SetVariable**, and our write of 2 should not be overwritten by that function (it only
touches the value when it is 1 or when the bit is set — keep the bit in mind if crouch flickers back).

NPCIsCrouching `+0x292C` has no per-frame client writer (only setter `0x143D24C10`, ctor/copies), so a
value we write stays.

### 1.2 Server side

The NPC action enum (`0x14981FA20` descriptor) is
`0 NotSet, 1 AimOn, 2 AimOff, 3 Shoot, 4 ShootSequence, 5 AimAndShoot, 6 AimAndShootSequence, 7 MoveTo,
8 RushTo, 9 StopMove, 10 Turn, 11 RotateToTarget, 12 UseSkill, 13 UseSkillDeprecated, 14 EquipWeapon,
15 EquipTool, 16 Anim, 17 AnimLayer, 18 AnimPose, 19 AnimDamage, 20 AnimatedTurn, 21 CoverPoseSwitch,
22 Kneel, 23 Melee, 24 CAPAction, 25 LeaveCover, 26 CancelKneel, 27 KneelAndEquipWeapon, 28 AILifeInteract,
29 Dialogue, 30 Cooldown, 31 Master, 32 Puppet`.

| Function | VA | Pattern |
|---|---|---|
| `ActionCtl::PushKneel(act)` (0x40-byte action type 22, vtable `0x1458F4410`, `+0x34 = 1`, `Enqueue(act, a, 0)`) | `0x1409C34F0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B F9 B9 40 00 00 00 E8 69 8D` *(rel)* |

`act = *(*(agent+0x690)+0x2890)` (locomotion.md). BT nodes `BT:Kneel` ("Behavior/Move/Kneel") and
`BT:IsKneeling` exist. CancelKneel (26) creator not located yet (search the type-26 store near
`0x1408B20D0` calls; candidate list of action creators in §3.3). Our MoveTo lock (`+0x37`) blocks
new actions, so a Kneel push needs the lock moved/cleared — the client-variable route (§5) is simpler.

### 1.3 Player-side crouch on an NPC agent

`Agent:IsCrouching` reads `*(int*)(*(agent+0x1A8)+0xF8) == 2` through shared helper
`0x1428F6D60`; the field exists on every agent's `X` (same class), but for NPCs it is the player
crouch controller's state and nothing indicates the NPC graph reads it. The player gameplay variables
`gv = *(*(X+0xD8)+0x10)` are **player-only**: the `GetAgentPlayerGameplayVariable` nodes return
"invalid" for `agent+0x514 == 1`, and the NPC `A` has no player variable object (`A+0x10 == 0`
when `agent+0x514 != 2`, ctor `0x143D37900`). So on the puppet use the NPC variables above.

---

## 2. Jump / in air / fall / land

### 2.1 What the NPC variable object offers (high confidence on offsets, meaning from names)

There is **no NPC "in air / jump" mode variable**. Relevant ones:

| Variable | Value off | Type | Note |
|---|---|---|---|
| IsGrounded | +0x28EC | u8 | In the game's own walking NPCs the in-game trace logged 0 here while walking, so it is not a simple "on ground" flag for ground NPCs (or is never written for them). Do not rely on it. |
| ApexHeight | +0x27CC | float | jump apex (navlink/traversal jumps) |
| NavlinkEntryOffset / NavlinkExitOffset | +0x27EC / +0x280C | float | navlink traversal |
| MotionWarpTargetPosition / Heading | +0x2784 / +0x27AC | float3 / float | motion-warped actions (jumps, climbs) |
| DisplacementVertical / DisplacementVerticalTotal | +0x2414 / +0x2454 | float | |
| EntrySpeed / ExitSpeed | +0x2314 / +0x2334 | float | "entry speed for some actions like stops, jumps" |
| AnimationDuration | +0x2374 | float | |
| FlyingState (base) | +0x74 | int | descriptor candidates `NotSet, Grounded, Flying` (`0x14981FF20`) — flyers |
| NPCLandingState | +0x12E4 | int | `NotSet, Landing, Grounded, Hovering, TakeOff` — flyers (banshee) |
| GroundState | +0x1254 | int | `NotSet, Terrain, Root, Cliff` (surface kind, not air) |

These are inputs of navlink-traversal anim states (jump gap, jump down, climb up) that the NPC
graph enters on an **anim command**; writing them alone will not start a jump.

### 2.2 Client "play animation state by name" (high confidence on the call, medium on semantics)

`Agent:RClient_AgentPlayAnimStateNode` ("Entity/Agent/Agent Play Animation State", Execute
`0x143758B40`) does, on the client:

```cpp
agent = node input 0;  name = (const char*) node input 2;
EnterCriticalSection(0x149AFAD28);                // only this node uses that lock
RequestAnimState(*(void**)(*(char**)(agent+0x1A8)+0x508) /*A*/, name);   // 0x143D85E20
LeaveCriticalSection(0x149AFAD28);
```

| Function | VA | Pattern |
|---|---|---|
| `RequestAnimState(A, const char* stateName)` | `0x143D85E20` | `E9 ? ? ? ? 7B C2 EA` *(stub)* |
| `ClearAnimStateRequests(A)` | `0x143DA0170` | `48 89 74 24 10 57 48 83 EC 20 48 8B F1 48 8B 89 38` |
| `PlayAnimStateNode::Execute` (reference use) | `0x143758B40` | `48 89 5C 24 08 57 48 83 EC 20 48 8B CA 48 8B DA E8 CB 1C` *(rel)* |

`RequestAnimState` keeps a list at `A+0x138` (count `A+0x140`, capacity `A+0x144`) of 0x38-byte
entries `{string name, string (empty), u64 0, float -1, float -1, u8 flags}`; a requested name goes
to the **front** (moved there if already present, nothing happens if already first). Entries are
only cleared by `0x143DA0170` (called on reset paths `0x1436EE6D0`, `0x1437D1AE1`). The graph-side
consumer of the list was not found statically (likely virtualized), so "front entry = active
state" is inferred from usage.

Names the game itself requests through it (read from the dump at each call site) — these are state
names in the respective client graphs:

- NPC / generic agent code: `Ready` (default/return), `Locomotion`, `Puppet`, `Flying`, `Riding`,
  `MeleeFinisher`, `ThirdPersonFinisher`, `Petting`, `StaticTurn`, `Death`.
- Ground mount (direhorse) code `0x143C169D0…0x143C17230`: `Falling`, `DirectFalling`, `JumpDown`,
  `DirectJumpDown`, `Landing`, `Flat Falling`, `Sudden Stop`, `Rear`, `RearUp`, `GroundMountUp`,
  `Ground_Dismount`.
- Banshee code `0x1442DDxxx`: `TakeOff`, `AirMount`, `AirDismount`, `LandingWithRider`,
  `MountCatchGround`, `DivingTakeOff`, `EvasiveRoll`, `Collision`, `Screech`, `ReadyClinging`, …

So the mechanism to put an NPC graph into a named state on the client exists and is used per frame
from client code (e.g. `0x143B98320`, a client action that re-requests its stored name `+0xF0` on
`A` `+0x138`). **Whether the Na'vi NPC graph has `Falling`/`JumpDown`/`Landing` states is
unknown** (state names live in graph data, not in the exe) — §4 has the in-game check.

### 2.3 Server "play anim" = move request kind 1 (high confidence)

| Function | VA | Pattern |
|---|---|---|
| `ActionCtl::PushAnim(act, const String* name, …)` (action type 16, 0xA8 B, vtable `0x1458DE260`) | `0x1409C2130` | `48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 20 48 8B F1` |
| `AnimAction::AnimAction(a, agent, name, …)` | `0x1408B2290` | `48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 49 8B D8 C7` |
| `AnimAction::Update` (slot 2) | `0x1409E62C0` | `48 89 74 24 18 57 B8 00` |
| `HashName(u32* out, const char*)` (0xFFFFFFFF for empty; hash `0x1431A92F0(s, len, 0)`) | `0x143301640` | `40 53 48 83 EC 20 4C 8B CA 48 8B D9 48 85 D2 74 2D` |
| `NPCAnimSet::Find(set, name)` (hash table `set+0x180`, count `+0x188`, 0x120-byte entries, key = hash at +0) | `0x141D55A10` | `40 53 48 83 EC 20 48 8B D9 48 8D 4C 24 30 E8 1D` *(rel)* |

`AnimAction` ctor resolves the name in the NPC's anim set `*(*(agent+0x690)+0x28)` with
`NPCAnimSet::Find`; not found → the action fails at once (vfunc `+0x40`). On start `Update` builds a
`MoveRequest` with **kind 1** (`MoveRequest::MoveRequest(req, 1)` `0x1408A8490`), `req+0x04 =
HashName(name)`, heading/displacement from the anim entry (`+0xD0`, `+0xDC`, `+0xE4`) and submits it
with `MoveComp::Request(mc, req, &heading)` `0x14132E9B0` (mc = `*(npc+0x27F8)`); it polls
`0x1412F96A0` and stops with `0x14133AF50` (kind-3 request). `BT:PlayAnim` (`0x140C88490` →
`0x140D648D0`) and `BT:PlayAnimationState` (`0x14139CA40`) build the same kind-1 request (the latter
with input 1 = state name, optional position → motion warp) and push it through
`0x1409C1FD0(act, req, b, b)` (0x2600-byte action, ctor `0x14129A5E0`). This is the "anim command"
that `animation.md` saw being replicated: a move request of kind 1, sent to clients like any move
request. Same lock caveat as Kneel (our MoveTo holds `+0x37`).

---

## 3. Other findings

### 3.1 Action creators (type → function), for later
`0x1409C2130` Anim(16), `0x1408B23F0`/`0x1408B2290` Anim(16) ctors, `0x1408B27C0` Dialogue(29)/AnimLayer(17),
`0x1409C24D0` AnimLayer(17), `0x1409C2590` AnimPose(18, 0x25A0 B, embeds a MoveRequest), `0x1409C34F0`
Kneel(22), `0x14129B220` Melee(23), `0x14129BE30` Master(31), `0x14129BEF0` Puppet(32), `0x14129BD90`
StopMove(9), `0x14129C0B0` Turn(10).

### 3.2 Not the anim command path
`0x14160C7A0…0x14161A9D0` increment a counter at `+0x16A4` (same offset as `AnimCommandID`) but belong to
an unrelated command buffer (render side); ignore.

---

## 4. In-game checks (cheapest first)

1. **Crouch, client:** in the `0x143AEA670` post-hook, on the puppet write `*(int*)(vars+0x112C) = 2`
   and `*(u8*)(vars+0x292C) = 1`; expect kneel/crouch pose. Back: `1`/`0`. If only one works keep
   that one. Also try `NPC Style +0x117C = 4 (Low)`.
2. **Named states, client:** on the puppet call `RequestAnimState(A, "Falling")`, then `"Landing"`,
   `"JumpDown"`, then `"Ready"` (should return to locomotion). Log `*(int*)(A+0x140)` and the first
   entry name before/after. If nothing plays, the state does not exist in the Na'vi graph.
3. **List what a Na'vi NPC can play:** on the server, `set = *(*(agent+0x690)+0x28)`; for
   `i < *(u32*)(set+0x188)`: `e = *(char**)(set+0x180) + i*0x120`, log `*(u32*)e` (hash) and dump the
   first 0x100 bytes of `*(void**)(e+8)` looking for a name string. Compare with
   `HashName("jump…")` candidates; look for jump/climb/fall/land/vault names.
4. **Server play anim:** with the MoveTo lock cleared for one test, `ActionCtl::PushAnim(act, &name, …)`
   (or the `BT:PlayAnimationState` recipe: kind-1 MoveRequest, `+4 = hash`, `MoveComp::Request`) with
   a name from check 3; watch the client replica.

## 5. Recommended approach (current best guess)

Client thread, `0x143AEA670` post-hook, per puppet, from the replicated remote state:

- **Crouch** (`cs+0xF8 == 2` on the sender): `vars+0x112C = 2`, `vars+0x292C = 1`; stand: `1` / `0`.
  Lowest risk, no server work.
- **Jump / fall / land**: try `RequestAnimState(A, name)` on transitions (in air → `"Falling"` or a
  name found in check 3; landed → `"Landing"` then `"Ready"`), and keep writing the locomotion vars
  of `animation.md`. If the Na'vi graph has no such states, fall back to server kind-1 move requests
  (anim command) with names from the NPC anim set (§2.3), which also replicate to every client.
- **Climb** (TraversalType Catch/Climb/Kong/StepUp): no NPC variable for it; only possible through a
  named state or an anim-set entry (check 3). If neither exists in the Na'vi data, climbing needs a
  graph that has it, i.e. the native remote-player agent (coop.md §5 options 2–3).

## 6. Open

- Consumer of `A+0x138` (how the graph picks the requested state) — not found, probably virtualized.
- Whether Na'vi NPC graph/anim set contains traversal/jump/climb states (data, check 2/3).
- CancelKneel (26) creator; `PushAnim` full argument list (args 3–6 are `+0x7D`, `+0x35`, `+0x36`,
  `+0x94` bytes/ints; name passed as engine string, set at `+0x50`).
