# Human NPC replica: what selects idle / walk / run (static analysis)

Same build and conventions as `animation.md` / `locomotion.md` / `player_state.md` (`afop.exe`, image
base `0x140000000`). **[code]** = read in disassembly, **[inferred]** = deduced. Patterns are unique in
the code section of `afop.exe`; *(rel)* = ends in raw displacement bytes (fragile across builds).
Nothing here was run in game.

In-game facts this answers (2026-11-18, play as human): placed exactly + our `WriteVars` on the client
replica → the human idles and slides; walked by server move orders → real walk/run, but behind.

## 0. Short answer

- NPC locomotion animation is **not** selected from free-standing graph variables. It is played from a
  **motion plan** that the server's movement component builds for each move request (the "Behavior
  Planner", `BP_PlanGenerator` / `BP_Node`) and replicates to the clients. The plan is a list of
  segments, typed `CustomAnimation, Turn, Stop, Idle, Walk, Jump, Ladder, MoveTurn, SequenceEntry,
  LocomotionVariation, AnimationLayer`. Each segment has a **motion-parameter record** whose first
  field is an **`AnimationHandle`** (the clip/state to play), followed by the values the graph reads
  for it (`IdealSpeed`, `EntrySpeed`, `ExitSpeed`, `Displacement*`, `TurnAngle`, `MotionWarp*`,
  `StrafeDirection`, `DriveTranslation`, `DriveRotation`, `IsCrouching`…) **[code: §1]**.
- That is why `IdealSpeed` / `EntrySpeed` / `ExitSpeed` / `Displacement*` have no per-frame writer
  (`animation.md` §2.2): the plan's segments write them, by name, when a segment starts. With no move
  request there is no plan, so the graph stays in the Idle segment. Writing the variables ourselves
  changes values that only matter inside a Walk/Stop segment that never starts **[code + inferred]**.
- Our exact mode does not use `SetPosition` on the server: `DrivePuppet` with `gExactPlacement`
  calls **`CallTeleport` (movement component vfunc `+0xC8`)**, which cancels the move request and
  resets the movement mode (`player_state.md` §0.1). So in exact mode no plan can exist at all.
  (`CallPlace` = `SetPosition` + `SetHeading` + path pose + matrix sync is only used in the
  move-order branch.) **[code: server_world.cpp 756–781]**
- Na'vi vs human: the client code path is the same for both (same `ClientNPCController`, same NPC
  variable object, same binder). The difference must be in the graph data: the Na'vi NPC graph seems
  to have a variable-driven locomotion fallback, the human graph plays locomotion only from plan
  segments **[inferred; graph data is not in the exe]**.
- Cheapest fix: **keep the server move request running** (existing locked MoveTo, retargeted, with
  `CallPlace` snapping — `SetPosition` does not cancel it), **place the client replica on our pose
  every frame** (existing `PlaceEntity` in the `0x143AEA670` hook), and **stop writing our animation
  variables** on the human, so the replicated plan's values are not overwritten. §3.

## 1. The motion plan (what the server sends)

### 1.1 Motion-parameter record [code]

Element of a plan's motion array, 0x90 bytes, vtable **`0x145AE1120`**:

| Slot | VA | What |
|---|---|---|
| 0 | `0x1415AFED0` | `ApplyToGraph(rec, sink)`: for each field, `sink->vf[0](name)` (has variable?) then `sink->vf[0x10](&type, &field, 0)` (set) and `sink->vf[8]` — **writes the fields into anim-graph variables by name** |
| 1 | `0x1415B04A0` | network write: dirty mask of non-zero fields, then the fields |
| 2 | `0x1415AA490` | (protection stub) |

Fields (offset, graph-variable name, type id used by the setter: 6 int, 7 handle, 0xC float, 0xD bool,
0x11 vec3):

| Off | Name | Type | | Off | Name | Type |
|---|---|---|---|---|---|---|
| +0x08..+0x10 | time/dist range A (`0x00800000`..`FLT_MAX`) + int | | | +0x4C | TurnAngle | float |
| +0x14..+0x1C | range B + int | | | +0x50 | MotionWarpTargetPosition | vec3 |
| **+0x20** | **AnimationHandle** | handle | | +0x5C | MotionWarpTargetRotation | float |
| +0x24 | Displacement | float | | +0x60 | CanStrafe | bool |
| +0x28 / +0x2C | DisplacementHorizontal / Vertical | float | | +0x64 | StrafeDirection | int |
| +0x30 / +0x34 | Displacement…Total (H / V) | float | | **+0x68** | **IdealSpeed** | float |
| +0x38 | DisplacementAngle | float | | +0x6C | ApexHeight | float |
| **+0x3C / +0x40** | **EntrySpeed / ExitSpeed** | float | | +0x70 / +0x74 | NavlinkEntry/ExitOffset | float |
| +0x78 / +0x7C / +0x80 | VariantID / ContextInfo / PhaseIndex | int | | +0x84 | IsCrouching | bool |
| | | | | +0x88 / +0x89 | DriveTranslation / DriveRotation | bool |

`AnimationHandle` defaults to `-1` (`+0x78 = -1` qword and `+0x80 = -1` in the element ctor
`0x14157DF60`; `+0x20` comes from the planner).

Other plan records with the same reflection scheme (strings next to them, vtables `0x145AE11A0`,
`0x145AE11C0`, `0x145AE1240`):
- plan header: `PlanStartTime` +0x20, `InterruptionDistance` +0x24/+0x28, `AppendPlan` +0x2C,
  `LoopStart` +0x2D (`0x1415B0B40`);
- trajectory segment: `StartSpeed`, `EndSpeed`, `SegmentIndex`, spline/arc/clothoid data,
  `MovementDirection`, `TurnRate`… (`0x1415B0D80`);
- sync point: `Position`, `Heading`, `UseSyncPosition`, `UseSyncHeading` (`0x1415B1B10`).

Planner enums / messages (string table `0x145BAE900`..`0x145BB6400`): motion events `NONE, BEGIN, END,
START_ENTRY, START_EXIT, STOP_ENTRY, STOP_EXIT, CUSTOM_ANIMATION, TURN, FACE_TARGET, JUMP_START,
JUMP_END, LADDER_START, LADDER_END, GO_TO_IDLE, ARC, CLOTHOID, MOVE_TURN_ENTRY, MOVE_TURN_EXIT, …`;
failures `NoPathFind, NoSplineGenerated, NoWaypoints, NoAccelerationProfile, InvalidPlan,
MovementDisabled, CanNotClaimPosition, TargetPositionIsTooClose, TargetDirectionIsTooClose,
UnsolvedCollision, …`; `"Failed to find animation %s for heading %f displacement %.2f, %.2f, %.2f"`,
`"Not enough space for animation '%s' …"` — the planner picks clips from the NPC's anim set by
heading/displacement, so the gait clips are config data (human vs Na'vi anim sets).

### 1.2 Replication to the client [code]

- `0x14158F6E0` reads a motion array from a bit stream (count 1..0x3FFF, element size 0x90, vtable
  `0x145AE1120` stored per element); `0x14158FBE0` reads one plan (motions at `+0x00`, headers
  array at `+0x60`, sync record vtable `0x145AE1240`, `+0x1E0` 0x80-bit block); `0x14158E700` reads a
  list of plans (0x268 bytes each). No direct callers (reached through a stub / table), i.e. the
  read side of a replicated component.
- `0x1412961F0` copies a motion array (copy ctor); `0x14157DF60` appends one element (server plan
  building, caller `0x1415AE650`).

So the client replica receives the plan and plays it; `ClientNPCController::Update` feeds the plan's
progress into the graph: e.g. `0x143BA1480` writes `MotionEventType +0x2294 = L+0x400` and
`+0x224C = L+0x404`, which the controller sets from the client path follower (`L+0x30`, functions
`0x1415A10E0` / `0x1415A1640`: upcoming motion event, time to it, position at `L+0x408..+0x410`), and
`TimeToAnimDrivenMovement +0x2394` from `0x1415A1750` (`animation.md` §2.2). With no request the
follower has no plan: event 0, idle.

The consumer that calls slot 0 (`ApplyToGraph`) and the graph node that plays `AnimationHandle` were
not located (indirect calls; the graph side is data-driven) **[inferred: slot 0 is applied on the
client when a segment becomes current]**.

## 2. Server placement vs. the walk

| Call | Cancels the move request / plan? | Source |
|---|---|---|
| `MoveComp::Teleport` vfunc `+0xC8` `0x141339370` (our `CallTeleport`) | **yes**: `Cancel` if `mc+0x52C`, `SetMode(default)`, `mc+0x528 = 1` | player_state.md §0.1 [code] |
| `Entity::SetPosition` `0x142E02530`, `Entity::SetHeading` `0x1409D7A40`, `CharState::SetTransform` `0x14295D5D0`, writes to `mc+0x248/+0x254` (our `CallPlace`) | **no**: the path follower itself uses exactly this sequence mid-request; nothing touches `mc+0x52C` or the mode | player_state.md §0.2 [code] |

So "placed exactly every tick" only kills the walk because exact mode uses `CallTeleport`. With
`CallPlace` the request (and its replicated plan) survives [code]. What `CallPlace` cannot do is
change the plan already sent: the client plays the plan's segments from where the plan started; a
retarget (action `+0x6C`) makes the server plan again from the snapped position and send a new plan
(`AppendPlan` exists for continuing plans) [inferred].

Why move orders "lagged far behind": in the move-order run (commit `787ce15`) the client replica was
**not** placed by us (`PublishAnimationPoses(nullptr, 0)`), so it showed the plan's own movement
(root motion / client path follower at the plan's speed), which trails a moving goal. The server's
`CallPlace` only moves the server copy; the replica follows the plan, not the server position, while
a plan runs (`DriveTranslation`, `TimeToAnimDrivenMovement`, sync record) [inferred]. In the earlier
run with both client placement and move orders (`3844e0f`/`a6724b4`) our `WriteVars` was still on,
overwriting `IdealSpeed`/`EntrySpeed`/`ExitSpeed`/`MovementSpeed`/directions that the plan sets —
consistent with "leaned in turns and played the wrong moves" [inferred].

## 3. Cheapest way to get walk/run while placed exactly

Options, cheapest first:

1. **Plan from the server, position from us, no variable writes (recommended).** All three pieces
   already exist in the code; only the human-mode switches change. Server: locked MoveTo retargeted
   ~0.4 s ahead with the speed (`CallPushMoveTo` / `CallRetarget`, `SetTargetSpeed` with the cap at
   `+0x44/+0x48` lifted) + `CallPlace` each tick (the `gExactPlacement == false` branch). Client:
   `PlaceEntity` on our pose every frame after `0x143AEA670`, and **no `WriteVars`**.
2. Same, but keep a few of our writes that the plan does not own: `FacingDirection +0x287C` only if
   the upper body faces wrong. Never write `IdealSpeed +0x2354`, `EntrySpeed +0x2314`,
   `ExitSpeed +0x2334`, `Mode_NPCSpeed +0x1154`, `MotionTypeMode +0x4C`, `SpeedMode +0x24` on the human.
3. Client-only plan injection (write `AnimationHandle` + params through the sink, or build plan
   elements with the `0x14157DF60` layout): needs the handle values of the human's walk/run clips
   (anim-set data, only visible in a live plan) and the unknown consumer — not recommended.
4. Writing the server movement component's mode/speed fields (`mc+0x1C0` mode object, `SelectMode`
   `0x141333680`, `mc+0x2D0` speed) does not create a plan; the mode object decides ground/flying/
   downed movement, not the gait clip. Not useful without a request [code for SelectMode, inferred
   for the conclusion].

## 4. First experiment (option 1)

`application.cpp`, human-mode block (where `87da1ca` set the switches):

```cpp
Game::PublishAnimationPoses(&me, 1);   // client: replica placed on our pose every frame (keep)
Game::SetPuppetMotionOnly(true);       // keep: exact client placement, no crouch/jump requests
Game::SetPuppetAnimation(false);       // NEW: no WriteVars/WriteCrouch on the human (PlaceEntity still runs)
Game::SetExactPlacement(false);        // server: locked MoveTo + CallPlace, no Teleport
```

`PlaceEntity` and the phantom switch-off in `ControllerUpdate` run regardless of `gEnabled`; only
`WriteVars`/crouch/state requests are skipped. The once-a-second `"anim puppet before"` trace still
prints the vars.

Checks, in this order:
1. Walk forward: the human plays walk/run under the camera, no sliding, no lag (position is ours).
   In the client trace, while walking, `ideal`, `entry`/`exit` and the event at `+0x2294` should now
   change on their own (the plan writes them); with `WriteVars` off they were constant before.
2. Server trace `puppets: to … : retargeted, action … state 3`: the action stays running (state 3).
   If it finishes/fails each time (state 0/1) the plan restarts with START_ENTRY every retarget →
   "start" stutter; then retarget only when the goal moved > 1 m and lead by ~1 s (the plan then never
   reaches its stop while we keep moving).
3. Stop: the human should play a stop and go idle within ~0.5 s once the goal stops moving (the
   goal lead shrinks to 0 at speed 0). If it walks on the spot after we stop, stop the request when
   our speed is 0 (`MoveComp::Stop` `0x14133AF50`, or release the action as `CallReleaseAction`).
4. Turns: leaning is the planner's MoveTurn/arc segments; reduce the lead (0.2 s) if it looks off.

If the replica still idles with the request running (state 3) and our client placement on: the client
may stop playing a plan whose sync point is far from where we put it. Then place the replica **before**
calling the original `ControllerUpdate` instead of after (the follower then plays from our pose), or
place only every few frames when the error exceeds ~0.3 m.

## 5. Functions and patterns

| What | VA | Pattern |
|---|---|---|
| `MotionParams::ApplyToGraph(rec, sink)` (vtable `0x145AE1120` slot 0) | `0x1415AFED0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 48 8B EC 48 83 EC 30 48 8B 02 48 8B DA 48 8B F9 C7 45 F0 07 00 00 00 33 F6 48 8D 15 B0` *(rel)* |
| `MotionArray::Read(arr, stream)` | `0x14158F6E0` | `40 53 55 56 48 83 EC 30 48 8B F2 33 ED 89 69 08 48 8D 54 24 50 48 8B D9 89 6C 24 50 48 8B CE E8 3C` *(rel)* |
| `MotionPlan::Read(plan, stream, bool)` | `0x14158FBE0` | `40 55 41 55 41 57 48 8B EC 48 83 EC 50` |
| `MotionArray::Append(arr, rangeA, rangeB)` (element ctor inline) | `0x14157DF60` | `40 53 48 83 EC 50 0F 29 74 24 40 BA 01 00 00 00 0F 29 7C 24 30 0F 28 F1 0F 28 FA 48 8B D9 E8 ED` *(rel)* |
| client: MotionEventType → `vars+0x2294` | `0x143BA1480` | `48 8B C4 48 89 58 08 F3 0F 11 48` |

Data: motion record vtable `0x145AE1120`; plan header `0x145AE11A0`; trajectory segment
`0x145AE11C0`; sync point `0x145AE1240`; segment type names / planner messages `0x145BB5B00`..
`0x145BB6000`; motion event enum string `0x145BAEB32`'s list.
