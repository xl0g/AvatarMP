# Creature (wildlife NPC) animation: what the graph reads, who writes it (2026-12-11)

Current build (`_external/re/new/afop_dump.exe`, running game, base `0x140000000`); old-build addresses
(Ghidra project) in parentheses. **[live]** = read in the running game, **[code]** = disassembly or
decompile, **[inferred]**. Goal: play a creature form by driving its animation directly every frame
(docs/design/forms.md 11).

## 1. What a hexapede's graph reads [live]

Variable object: `vars = *(*(*(agent+0x1A8)+0x508)+0x18)` (vtable `0x14633CB88`, 0x2B90 B; animation.md 1).
A record is bound to the graph when its handle (`rec+0x18`) is not `0xFFFFFFFF`. On `wildlife_hexapede`
and `wildlife_hexapede_young` replicas exactly **49** of ~270 records are bound (graph handles run to 119:
the other ~70 graph variables are not in this object). Locomotion-relevant bound ones (value offset, handle):

| Variable | Off | H | | Variable | Off | H |
|---|---|---|---|---|---|---|
| MovementSpeed | 0x2F4 | 12 | | MotionEventType | 0x2294 | 45 |
| RateOfTurn | 0x314 | 25 | | MotionEventCountDown | 0x224C | 43 |
| TurnAngle | 0x334 | 30 | | MotionEventLookAtVector | 0x226C | 44 |
| Acceleration | 0xEC | 115 | | EntrySpeed / ExitSpeed | 0x2314 / 0x2334 | 39 / 38 |
| MovementDirection | 0x282C | 97 | | AnimationDuration | 0x2374 | 95 |
| MovementDirectionLookAhead | 0x2854 | 96 | | DisplacementH / V / Angle | 0x23F4 / 0x2414 / 0x23D4 | 34 / 33 / 54 |
| NPCState / NPCStateDuration | 0x1DC4 / 0x12C4 | 27 / 59 | | MotionWarpTargetPosition / Heading | 0x2784 / 0x27AC | 50 / 49 |
| NPCPoseType | 0x2A2C | 76 | | slope/ground normals, hit, look-at | | |

**Not bound** for the hexapede: `IdealSpeed`, `NPC Speed` (and every `Mode*`/`ModeIndex*` record),
`TimeToAnimDrivenMovement`, `FacingDirection`, `AngularSpeed`, `ControllerContextID` (value 2),
`AnimCommandID`, all `Mount*`. So the human's plan values (IdealSpeed, NPC Speed) mean nothing here: the
2026-12-11 trace's "IdealSpeed 12 / NPC Speed 0" were unread values. No ridden branch (no Mount* bound):
the mount block copy (mounts.cpp) has nothing to drive on a hexapede.

## 2. Who writes them each frame [code]

Client NPC controller `P = *(agent+0x388)` (vtable `0x1462952B8`), slot 15 Update `0x143AEA650`
(`0x143AEA670`) → `NPCLocoVars::Update(L = P+0x5A0)` `0x143B987D0` (`0x143B987F0`), before slot 16 (the
animation step that calls `AnimUpdate 0x1437D1910`, our hook):
- `MovementSpeed` = the client path follower's speed `*(float*)(L+0x268)` while it follows a plan
  (`*(int*)(L+0x38) != 0`, follower = `L+0x30` = `P+0x5D0`), else the **measured speed**
  `*(*(agent+0x1A0)+0x18)` (|pos − last pos| / dt). Our replica is placed on the player every frame,
  so with no plan the game itself writes the player's speed.
- `RateOfTurn` = follower turn rate `0x14159DD40(L+0x30, ...)` × 57.3 (deg/s): **0 without a plan**, and
  ~0 with our straight-ahead move orders (the 12-11 trace).
- `MovementDirection` = char-state velocity normalised; `FacingDirection`; `TargetDirection`;
  `AngularSpeed` = `L+0x26C`; look-ahead from the follower; `Acceleration` = `L+0x2D8`.
- `MotionEventType` / `MotionEventCountDown` ← `L+0x400 / +0x404` (`0x143BA1460`), the follower's next
  plan event (START/STOP/TURN/MOVE_TURN…, human_animation.md 1.1).
- Segment handlers write segment values when a plan segment starts, e.g. `0x143C16AC0`: DisplacementH/V,
  MotionWarpTarget, `MovementSpeed`, `AnimationDuration` from the motion data at `*(*(agent+0x1A8)+0x50)`;
  `0x143C16CD0` "Sudden Stop": `EntrySpeed`, `MovementSpeed`. Some of them also call
  `RequestAnimState(A, name)` `0x143D85E00` with named graph states (mount names table at `0x145D67310`:
  "Sudden Stop", "HuntingStart", "StaticTurn", "Leap 6m Canter", "Falling", "Landing"…).

Live checks: a native hexapede running (brain on) had MovementSpeed 12.7 → 0 and RateOfTurn −2.5 deg/s;
its stop segment set EntrySpeed 8, AnimationDuration 1, DisplacementH 1.56 for ~0.9 s, then all 0
[live]. During 6 s of a test hexapede walking on move orders, `RequestAnimState` was **not** called for
its variable set (other NPCs called it 39 times: "StaticTurnCombat", "Flinch Mid", …), and neither
`MotionParams::ApplyToGraph` `0x1415AFEF0` nor `SetVariable` `0x143E7B230` ran at all [live, call trace].
So the hexapede's locomotion is selected by the graph from the bound variables above (speed, turn,
motion events), not by named state requests [inferred from both].

## 3. Substitution point [code]

Write after the game's writer, before the graph evaluates: our `AnimUpdate` hook (`FormsBeforeUpdate`
in player_clone.cpp) runs inside slot 16, after slot 15 wrote the variables, for that one agent. A value
written there is what the graph reads this frame; next frame slot 15 writes again, so write every frame.

Root motion: none to fight. Slot 16 applies graph root motion only when dead/downed or `cso+0x3B8/0x3B9`
is set (replica_height_snap.md 3); the replica is placed by us before and after its update. Without a
plan (`gFormDirect`), the follower's `DriveTranslation` segments never run either.

## 3b. The gate: named graph states requested by the plan segments [live 2026-12-12]

Variables alone do not start the gait (live 12-12: MovementSpeed 2/5/10, events 1-5, RateOfTurn 90 held
on the idle form: "nothing animates"). Call trace of `RequestAnimState(A, const char *name)`
`0x143D85E00` filtered on a test hexapede's `A` (`*(*(agent+0x1A8)+0x508)`), within 120 m of the player
(farther, its animation is not updated): on a move order the client's plan segments request, in order,
`Ready` (idle), `WalkStart` (start; segment group "Start(-90 - 90)"), `Ready` (~1 s later: the loop,
group "Walk"), `Walk_Stop` (group "Normal Walk Stop"), `Ready` (idle again). At 10 m/s the same names:
walk/trot/run are one loop blended on MovementSpeed. The request only queues the name (`A+0x138`,
0x38-byte entries, count `A+0x140`), consumed by the next graph update whether the name exists or not.
The segment also writes TurnAngle, ExitSpeed, AnimationDuration (start: 0.31 rad, 1.28, 1.13 s).
So the drive must request these states itself on start/stop, and write MovementSpeed every frame.

Probe caveat: neither the drawn matrices (`*(*(agent+0x1A8)+0x4F8)`) nor the animation instance's
`+0x1420` rotations changed measurably on a walking hexapede: `DrawnPoseChange` does not detect a gait;
judge by eye.

## 4. Open [not yet run]

Whether MovementSpeed alone moves the hexapede graph from idle into its gait, or a START event
(`MotionEventType` + countdown) is needed, and the event values for start/stop/turn. The probe in
docs/design/forms.md 11 answers it on an idle player. The ~70 graph variables outside `vars` (graph
resource `*(graph+0x60)+0x220` name map, entries 0x18 B, handle at +0x10; descriptors at `graph+0x98`,
0x20 B, from the binder `0x143E25EB0`) were not listed: the graph instance pointer was not found.

## 5. Addresses (new build)

| What | VA |
|---|---|
| ClientNPCController Update (slot 15) / anim step (slot 16) | `0x143AEA650` / `0x143AE9EC0` |
| NPCLocoVars::Update | `0x143B987D0` |
| MotionEventType writer | `0x143BA1460` |
| Segment handlers (default / "Sudden Stop") | `0x143C16AC0` / `0x143C16CD0` |
| RequestAnimState(A, const char*) | `0x143D85E00` (lock `0x149AFAD28`) |
| MotionParams::ApplyToGraph | `0x1415AFEF0` |
| AnimVarOwner::SetVariable / GetVariable | `0x143E7B230` / `0x143E127A0` |
| NPCVars::Bind | `0x143E25EB0` |

## 6. Native plan kept on the player (2026-12-12, built and deployed, not yet run with movement)

Live 12-12: named-state requests (main thread or the replica's own update thread) with the segment values
did not start the gait either; only a real plan does (DriveForm animated, but lagged). So `form @plan:on`
keeps a native plan and removes the lag on our side:
- server (DriveForm, `gFormPlan`): the agent placed **exactly on the player** every tick (`CallPlace`,
  which keeps the request); the locked MoveTo's goal max(1 s x speed, 4 m) ahead along the player's way,
  at its speed, retargeted when the way turns by > 10 degrees, the speed changes by > 15 % or the goal
  comes within half the lead (the agent never reaches it: the loop never ends);
- stop: `MoveComp::Stop(mc, &requestId)` `0x14133AF70` (old `0x14133AF50`; graceful stop request on the
  running one, id = MoveTo action `+0x68`) the moment the player stops, the order released 1.5 s later
  (it idles natively);
- client (drive): the player's speed, turn rate and way written over the plan's MovementSpeed /
  RateOfTurn / MovementDirection every frame before the replica's update (the loop blends on them), no
  state requests or segment values of ours (the plan's segments make them).
