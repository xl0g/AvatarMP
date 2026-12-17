# The played human stutters while the Na'vi is smooth (static analysis, 2026-12-17)

Addresses are of the **current build** (`kGameVersion 6afc9cd7`, `_external/re/new/afop_dump.exe`); the old
build (Ghidra project) in brackets where it differs. **[code]** = read in decompiled/disassembled code,
**[trace]** = read in the game's `trace.log` (sessions named by their first line number), **[inferred]** =
deduced, not proven. Nothing here was run in the game. Scope: the Human.play human (`human_look.cpp`
`AttachScript`: `retarget hum_c local 0.72`, `s rfollow human me`, weaponhand, capsule), after `007f35a`
(the retarget follows the Na'vi's new animation instance). Leg blade: §6.

## 0. Short answer

- **Placement is not the stutter.** The human's client agent is placed on the Na'vi in the right order every
  frame, and the game evaluates its pose and world transform synchronously after our placement, from the
  transform we wrote (§1, [code]). Measured over 3,368 consecutive 60 fps frames while running: the human
  always sits exactly one frame behind the Na'vi, never 0 or 2 (§2, [trace]). The human is evaluated once
  per drawn frame (§2, [trace]).
- **What does change in steps** is what the human's own NPC brain does under our retarget, driven by its
  server agent: one move order re-planned **every server tick** (`CallRetarget` sets the resubmit flag each
  tick, `server_world.cpp` `UpdateHumanPlayer`), teleports at 8 m that cancel the plan, the order dropped and
  pushed again when it stalls, about one teleport a second while running (§2), and its graph told every frame that it stands (`MovementSpeed` held at 0,
  `HoldAimAhead`) while it is carried at 7-13 m/s. Each new plan restarts the replica's motion segments
  (start, turn, stop: `MotionEventType`, named state requests). Our retarget overwrites only the 98 shared
  bones' rotations after the graph; the NPC's **post-processing (IK, look-at, aim), its 27 twist/bend bones,
  its weapon tree (9 bones kept as its own) and the bones it does not share** still come from that churning
  state (§3.1).
- **One writer moves the human after our placement, and it is fed by those plans** [code]: the replica's
  plan-segment applier (`0x143B01540` → `0x151897DF0`, built into the client NPC controller by `0x143999140`)
  copies each segment's `DriveTranslation` / `DriveRotation` into the CharState flags `cso+0x3B8` /
  `cso+0x3B9`; while they are set, slot 16 moves and turns the CharState by the NPC's **own** root motion
  after `RetargetAfterUpdate`, and the game evaluates and draws the human there for that frame; our next
  `RetargetBeforeUpdate` puts it back. Plans restarted every server tick make these frames recur (§3.2).
- **The cleanest fix is to take the NPC brain out of the loop**: the full retarget already gives the human
  the Na'vi's locomotion, so the move orders only add noise. Place the server agent on the drawn Na'vi every
  tick (the existing `retarget switch server on` path, `RetargetServerTick` → `PlaceAgent`), give no move
  order, never teleport except for real jumps, and keep the client placement. Plan in §5; the checks that
  decide it in §4.

## 1. The human's frame, in order [code]

Client NPC controller `P = *(agent+0x388)` (vtable `0x1462952B8`), all on one worker thread per agent
(trace: the same hook runs on a different thread id every frame):

1. **Slot 15** `0x143AEA650` [`0x143AEA670`]: `NPCLocoVars::Update` `0x143B987D0` writes the graph's
   variables (`MovementSpeed` = plan follower speed, else measured speed; `MotionEventType`, directions;
   creature_animation.md 2). The network transform applier (`P+0x8D0`, slot 16 of vtable `0x1462951B8`,
   `0x143B82650`) writes the CharState from the server snapshot, translation unless `cso+0x3B8`, rotation
   unless `cso+0x3B9`, and `P+0xA38` = received y [code]; it runs before our placement (its x/z never showed
   after it, replica_height_snap.md 3) [inferred: its caller was not found].
2. **Slot 16** `0x143AE9EC0` [`0x143AE9EE0`]:
   1. our `RetargetBeforeUpdate` → `PlaceEntity` (Entity::SetPosition `0x142E02550`, SetHeading `0x1409D7A60`,
      CharState::SetTransform `0x14295D5F0`), `HoldAimAhead` (AimVector, LookAtVector ahead, `MovementSpeed = 0`);
   2. `AnimUpdate` `0x1437D1910` (call at `0x143AEA074`): only the graph's input side (layer requests, queued
      states, variable binders `0x143E92E80`); **it does not evaluate** [code: decompiled];
   3. our `RetargetAfterUpdate` → `PlaceEntity` again, `DisablePhantoms`;
   4. **root-motion branch**: if the agent's state (`0x141D2FF10(agent)`, dead/downed) is set or `cso+0x3B8`
      / `cso+0x3B9` is set, and there is no physics character: a synchronous evaluation with root-motion
      extraction `0x142F8CA00` [`0x142F8C9E0`] and a CharState write `0x14295D670` [`0x14295D650`] —
      **after our placement**;
   5. ground stick, slot 45 `0x143B83D70`: skipped for the followed human (`GroundSnapHook`);
   6. pass 0: `0x142F89AA0` [`0x142F89A80`](instance, frame, CharState transform, sector): if the
      instance's frame id `+0x2A40` differs from this frame's, `0x141890430` puts the **CharState transform**
      on the animation instance, then **`Animation_Evaluate` `0x1418CDBB0` runs synchronously** (our
      `GraphEvalHook` → `ApplyAfterGraph` writes the retarget right after `0x1418CDDC0`), then the
      post-steps `0x142F89130`, `0x1418CF170`, `0x1417D28E0`.
3. **Slot 18** `0x143B19590`: TransformSync `0x1437C7690`: entity ← CharState.
4. Later, per agent "visuals" pass: `0x143958F70` [`0x143958F90`] → `0x1436F9A90` [`0x1436F9AB0`] →
   `0x143D99AF0` [`0x143D99B10`] builds the drawn matrices `*(*(agent+0x1A8)+0x4F8)` (bone world =
   final local rows × parent, placed with the entity's matrix). For the local player the same builder is
   called directly by `0x143960A40` [`0x143960A60`], the local agent's frame, between the jobs it
   schedules into its task list `+0x5C8` (`0x1433053C0`).

So the pose and the world transform the human is drawn with are both made in step 2.6, from the CharState
after our step 2.3. The only writer between our placement and the evaluation is step 2.4 (§3.2).

The Na'vi's side: its anim step is the base one, `0x1437AD090` [`0x1437AD0B0`], same structure (AnimUpdate,
root motion, pass-0 evaluation `0x142F89AA0`). Our `RetargetAfterUpdate` copies its drawn matrices
(`gSourceSnapshot`) **after its AnimUpdate and before its own evaluation and matrix build**: the snapshot is
the previous frame's pose [code]. Its marker translation and root translations (`gSourceTranslations`)
are read in its `GraphEvalHook`, i.e. this frame's graph output [code]. The human is placed at this frame's
entity transform. That is a constant one-frame pose lag (and a one-frame mix of root translation and
rotations), not a frame-to-frame step [inferred from the order].

Frame phases (string table `0x1460E0C60`, the engine's task names): `WorldModel_UpdateLocalAgentController`,
`…AvoidancePrebake`, `…UpdateLocalAgentAndAnimation`, `…UpdateLocalAgentVisuals`, …, `…UpdateAgentsAndAnimations`,
`…UpdateAgentVisuals`, `…PostUpdateAgents`; `Client_Network_Receive/Handle` earlier, `…Blue_Late_UpdateReplicationSystem`
late. The order of execution is set by the task graph, not by this list [code: names only].

## 2. What the trace shows

- **Order local agent → human, every frame** [trace, session at line 1306916, 12-10, `retarget switch
  steplog`]: the `steps:` line is written in the Na'vi's `RetargetAfterUpdate` and holds both entities.
  Over 3,368 consecutive frames at 16.7 ms while running 8-10 m/s, the human's entity equals the Na'vi's
  entity of the **previous** frame in 100% of them (ratio of the human's lag to the Na'vi's step: 1.0, no
  0 and no 2). The local agent is updated strictly before the NPC replicas; no race on the position.
  (That session also shows the old ground-snap fault: the human's y held at the server human's height
  while climbing, up to 8 m; fixed by the slot-45 skip on 12-10.)
- **Evaluated every frame** [trace, session at line 1428190, 12-16]: 600 human evaluations every ~10.3 s
  while the game draws ~58 frames/s; when the frame rate falls to 10-25 fps the evaluations fall with it
  (26 windows compared). No animation-LOD skipping of the human.
- **The game's frame rate itself swings** between ~10 and ~60 fps in that session (the `camera: in 5 s`
  counts). At 15 fps everything stutters, the Na'vi too; judge the human only at 50+ fps.
- **The server human never keeps up, and is teleported about once a second while running** [trace, every
  session since line 1400000, 12-11 to 12-17, i.e. the current design]: while the Na'vi runs (> 3 m/s), the
  server human is a median 4.4 m behind (90th percentile 7.9 m, max 51 m; human cap `kHumanMaxSpeed` 6.5 m/s
  against a Na'vi at 7-13 m/s); 715 "m behind: teleported" lines against 238 once-a-second samples taken
  while running; in the last run (00:02:20-00:02:30) 12 teleports in 10 s. Each one cancels the plan
  (`CallTeleport`) and a new order is pushed on the next tick. The order pointer also changes from one
  1-second sample to the next, and the Na'vi stands while the human is still 3.5 m away without an order.

## 3. What makes the drawn human step

### 3.1 The NPC brain under the retarget [code + inferred]

- `UpdateHumanPlayer` calls `CallRetarget` on **every server tick** while the Na'vi moves (unless the goal is
  under 1 m from the human). `CallRetarget` writes the target and sets the action's resubmit byte
  (`+0x6C`): `MoveToAction::Update` → `Resubmit` → `MoveComp::Request` `0x14132E9D0` → a new request id
  and a new plan, replicated to the replica (human_animation.md 1-2) [code]. The forms' drive was already
  limited to 4 re-aims a second because "each new plan may start its gait over" (`DriveForm`); the human's
  path has no such limit.
- On the replica a new plan restarts the follower: new motion events (`MotionEventType`/`CountDown`
  `0x143BA1460`), new segment values and named state requests (`WalkStart`, `Walk_Stop`, `Ready`...,
  creature_animation.md 3b). A teleport (`CallTeleport`, movement comp vfunc `+0xC8`) cancels the plan and
  the replica receives a teleport (client controller slot 25: CharState ← entity, `P+0xA38` = y).
- `HoldAimAhead` holds `MovementSpeed` at 0 after slot 15 wrote it: the graph's locomotion believes it
  stands (an idle with feet planted) while its entity moves 7-13 m/s.
- What of that reaches the screen with the full retarget on: our `ApplyAfterGraph` runs right after the
  graph (`0x1418CDDC0`) and before the instance's post-processing, and writes only the 98 shared bones'
  rotations (minus the 27 twist/bend bones, left to the game) and the root/pelvis translations. Left to the
  NPC: the post-processing (IK, look-at, aim, corrective layers, play_as_human.md 11.3), the twist/bend
  bones, its weapon tree (`retarget: 9 weapon bones kept as the NPC's own`, trace 12-16), fingers and face
  bones it does not share, and the outfit's own pose. Each restart of its gait or a stop/turn segment shows
  there, at server-tick rate, on a body otherwise copied from the smooth Na'vi [inferred].

### 3.2 Writers after our placement [code]

- Slot 16's root-motion branch (§1, 2.4) moves the CharState by the graph's root motion **after**
  `RetargetAfterUpdate`, when `cso+0x3B8` or `cso+0x3B9` is set; the pass-0 evaluation then uses that
  moved transform, so the human is drawn off the Na'vi for that frame, and our next `RetargetBeforeUpdate`
  puts it back: a one-frame jump (and turn).
  - In slot 16 [code]: `cur = CharState transform`; `new = 0x142F8CA00(instance, cur, ...)` (a synchronous
    evaluation that extracts the graph's root motion; our `GraphEvalHook` runs inside it too); rotation rows
    taken from `new` if `cso+0x3B9`, translation if `cso+0x3B8`; `0x14295D670(cso, ...)`; the ground stick then
    runs only if translation is not driven or the instance lacks feature `0x15` (`0x1418057C0` [`0x1418057A0`]). The pass-0 evaluation that follows draws from that transform.
  - **The plan-segment applier sets the flags** [code]: vtable `0x1462951A0` (two slots), installed at
    `0x1439992E0` inside `0x143999140`, the constructor of the client NPC controller's locomotion part
    (`P+0x5A0`). Slot 0 `0x143B01540` (`jmp 0x151897DF0`, protected region, readable in the dump) takes a
    motion record (human_animation.md 1.1): looks its `AnimationHandle` up (`0x141D171F0`), queues the clip's
    name with `RequestAnimState` `0x143D85E00`, writes the record into the NPC variables (`DisplacementH/V`
    `+0x23F4/+0x2414`, `DisplacementAngle` `+0x23D4`, `EntrySpeed/ExitSpeed` `+0x2314/+0x2334`,
    `TurnAngle` `+0x334`, `IdealSpeed` `+0x2354`, `MotionWarpTargetPosition` `+0x2784`,
    `MotionWarpTargetHeading` `+0x27AC`, `AnimationDuration` `+0x2374`, `VariantID` `+0x1344`,
    `IsCrouching` `+0x292C`, ...), then **`cso+0x3B8 = record+0x88` (DriveTranslation) and `cso+0x3B9 =
    record+0x89` (DriveRotation)** (`0x151898000` / `0x151898016`; `cso = *(applier+0x18)`). Slot 1
    `0x143A06100` clears both flags (segment end).
  - Other writers of the flags (not on our path): `0x143AEB7F0` [`0x143AEB810`] (vtable `0x146295C20`
    slot 8, an attach/motion-warp state that also places the entity on a bone of another entity),
    `0x143E51DB0` [`0x143E51DD0`], local-player controller states (`0x1440EE570`, `0x1440F7700`, ...).
  - Which locomotion segments carry the flags (starts, stops, turns, motion-warped moves are the usual ones)
    is data; check 2 of §4 counts the frames live.
- The ground stick (slot 45) is skipped for the followed human; the network applier and slot 15 run before
  our placement; slot 18 only copies the CharState we wrote [code].

### 3.3 The source pose [code + inferred]

- `gSourceSnapshot` is copied from the Na'vi's drawn matrices, which the game rebuilds in its visuals pass
  (`0x1436F9A90`, §1 step 4) without our `gEvalMutex`. The comment in `WorldRetarget` records that reading
  them on the evaluation thread gave half-written matrices; the copy now happens in the Na'vi's
  `RetargetAfterUpdate`, which by the order of §1 runs while no visuals build of the Na'vi is pending
  [inferred]. Low suspicion; §4 check 4 measures it.
- The snapshot is one frame old while the marker/root translations are this frame's (§1). At a turn or a
  start the two disagree by one frame of root motion: a small, systematic offset, not a step [inferred].

### 3.4 Ruled out as the stutter [code + trace]

Placement order and threads (§2), evaluation rate (§2), the ground snap (skipped), the network applier
(before our placement), the hidden Na'vi's drawn matrices as a render source (the render does not read
them, human_leg_defect.md).

## 4. Live checks (read-only, in this order)

1. **Is the stutter the brain?** With the human attached and the player running then stopping, compare by
   eye and by numbers: (a) as now; (b) `retarget switch server on` plus no move orders for the human
   (needs the switch of §5 step 1, or for a first look `s` console: release the human's order and stop
   `UpdateHumanPlayer` from giving new ones). Expect (b) smooth if §3.1 is the cause.
2. **Root-motion branch frames** (the decisive one): every frame log `cso = *(P+0x580)`, bytes `cso+0x3B8`, `cso+0x3B9`, and
   the distance between the human's CharState position (`0x1428E8040(cso)`) at the end of slot 16
   (after `0x142F89AA0`; a hook on slot 18's entry `0x143B19590` filtered on the human sees it) and the
   position we placed. Non-zero flags or a distance > 1 cm in some frames = §3.2 is live; correlate with
   the trace's new-plan moments.
3. **Plan churn**: count new request ids per second on the human's MoveTo action (`+0x68`, as `DriveForm`
   counts `plans`) and the replica's `MotionEventType` (`vars+0x2294`) changes per second while running
   straight. Expect ~ the server tick rate now.
4. **Snapshot integrity**: in `RetargetAfterUpdate` of the Na'vi, copy the drawn matrices twice 50 µs apart
   and count frames where they differ (a concurrent writer).
5. Frame-rate gate: measure only at 50+ fps (`camera: in 5 s` counts).

## 5. Implementation plan (main session)

1. `UpdateHumanPlayer`: a "placed" mode for the Human.play human (the default once check 1 agrees): no
   `CallPushMoveTo`/`CallRetarget`, release any running order (`DropHumanOrder`), and every tick
   `PlaceAgent(agent, drawn Na'vi position, drawn heading)` + `DisablePhantoms` — exactly
   `RetargetServerTick` with `gServerFollow` on (it already reads the drawn Na'vi, not our server agent,
   whose heading was off). Keep `CallTeleport` only for jumps > 40 m (fast travel), as `DriveForm` does.
   `PlaceAgent` = `CallPlace` (SetPosition, SetHeading, movement pose `mc+0x248/+0x254`, matrix sync): it
   keeps the server agent off the nav-mesh snap (play_as_human.md 11.9) and cancels nothing.
2. Client: keep `RetargetBeforeUpdate`/`AfterUpdate` placement; keep the ground-snap skip. With no plan on
   the replica the follower has nothing to drive and slot 15 writes the measured speed (§1).
   Guard, independent of step 1 and cheap: at the end of `RetargetAfterUpdate` for the followed human, clear
   `cso+0x3B8` and `cso+0x3B9` (`cso = *(P+0x580)`, two new fields in `C_CharacterState` with their offset
   asserts), so slot 16's root-motion branch never runs for it. A new segment sets them again on the next
   update; the network applier then writes the server translation in slot 15, before our placement, which
   overrides it. Lost for the human: nothing visible (its root motion is the NPC's, not the Na'vi's).
   Do not call `0x143A06100` for this: it takes the applier object, not the CharState. Risk, not checked
   statically: other readers of the two flags (the follower deciding a segment is done, the replica's
   network smoothing) would see them cleared; check 2 first, then try the guard alone and watch the
   replica's plan progress (`MotionEventType` sequence) for a stuck segment.
3. Decide `MovementSpeed`: keep it at 0 (graph idle, nothing of its locomotion under the retarget) unless
   check 1 shows planted feet or IK artefacts; then hold it at the Na'vi's speed instead (and the
   direction variables to straight ahead), never let it free-run.
4. Add the trace line of check 2 permanently at 1 Hz (`human glue: flags %d/%d, off %.3f m, frames off
   %d/s`) and a check (`core/checks.h`) that the human's drawn position stays within 2 cm of the Na'vi's
   placed one in 99% of frames while followed, plus a test-session phase (run, stop, turn).
5. Remote players: their humans are spawned from the look the same way; drive their server agents the
   same placed way from the received pose (the observer's replica is already placed by us).

## 6. The leg blade (secondary)

Known (human_leg_defect.md): heading-dependent (bad near ±180), appears only after the human has moved,
downstream of our writes, tied to the thigh's roll; the drawn matrices and final rows are sane while it
shows. New angle from this analysis [inferred, to check]: the parts left to the NPC (§3.1: twist/bend
bones, post-processing) follow the NPC's own locomotion state, which is fed angles from world-space
directions (`MovementDirection`, `FacingDirection`, `TargetDirection`, `TurnAngle` written by
`NPCLocoVars::Update` `0x143B987D0`). An angle formed as a difference of two world yaws without wrapping
flips by 360 degrees at ±180, which would turn the NPC's leg blend (strafe/turn) at exactly that heading
and only after it moved (a movement direction exists). Check: read those variables (`NpcVariableAddress`)
on the followed human at headings 170 and -170 after a run, and with the placed mode of §5 (no plan, no
movement direction from the server) see whether the blade still appears.

A second lead with the same signature [code for the writes, inferred for the effect]: the segment applier
(§3.2) writes `MotionWarpTargetHeading` `+0x27AC` (by its name a world yaw [inferred]),
`MotionWarpTargetPosition` `+0x2784`, `TurnAngle` `+0x334`, `DisplacementAngle` `+0x23D4` into the NPC
variables, and no per-frame writer of them is known (`NPCLocoVars::Update` does not write them,
creature_animation.md 2), so they stay after the segment ends [inferred]. They exist only after the human has moved
(a fresh NPC never got a segment: clean, as observed), they are the server human's (not the Na'vi's), and a
graph node comparing a stale world yaw with the entity heading we impose flips at ±180 if it does not wrap.
Check: on the followed human after a run and stop, read those four values at the blade heading (180) and at
90; then write `+0x27AC` = the entity heading (in the unit the value is stored in: compare it with the heading first) and `+0x2784` = the entity position
(console `wf`, re-read the address first) and see whether the blade goes. With §5's placed mode no
segment ever writes them.
