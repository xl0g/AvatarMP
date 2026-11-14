# Driving a server NPC with locomotion (static analysis)

Same build as `player.md` / `spawn.md` (`afop.exe` SHA-256 `98588da2…`), image base `0x140000000`.
Patterns are unique in the code section of both `afop.exe` and `afop_dump.exe`; `?` masks rel32 and
RIP-relative displacements. Names are ours. Nothing here has been run in game; "confidence" is
about what the code does.

## 0. Big picture

- **The movement component is the NPC's "move manager".** `agent+0x388` (the component the teleport
  vfunc lives on, 0x678 B) is the same object the AI code reaches as `*(*(agent+0x690)+0x27F8)`.
  Evidence: the move-manager functions below use `mc+0x18` = agent, call `MoveComp::SetTransform`
  `0x141F67EB0(mc, …)`, and use the `+0x528` / `+0x52C` fields that `player.md` saw in Teleport. That
  is why teleporting every tick kills locomotion: Teleport cancels the active move request (`+0x52C`).
- The component takes **move requests** (a 0x2550-byte `MoveRequest` struct) that point at a
  refcounted **move target** (a 0x60-byte `PositionMoveTarget`). Submitting a request makes the NPC
  path-find, play start/loop/stop/turn animations and walk/run there. The anim graph reads the NPC's
  "locomotion ideal speed", so the gait follows the speed.
- AI code issues requests in two ways, both on the server thread:
  - **Directly on the component** (`MoveComp::Request`), as the game's own *follow* behaviour does
    every time its target moves (`0x141342970`, logs `"Target moved (%.1f). Requesting new Move to …"`).
  - **Through the NPC action controller** `*(npc+0x2890)` (`npc = *(agent+0x690)`): a `MoveTo`
    action (action type 7 in the enum `NotSet, AimOn, AimOff, Shoot, …, MoveTo(7), RushTo, StopMove,
    Turn, …, Master, Puppet`) that wraps the same component requests. The behaviour tree node
    `BT:MoveToPosition` ("Behavior/Move/Move to Position") uses this path.
- Everything runs in realm 3 on the server thread, so the `WorldOwner::Tick` hook is the right place.

Pointers used below (agent = the server agent entity from `spawn.md`, `*(*(record+0x08)+0x28)`):

```
npc  = *(void**)(agent + 0x690)    // NPC/AI component (+0x20 = NPCConfig)
mc   = *(void**)(agent + 0x388)    // movement component == *(npc + 0x27F8)
act  = *(void**)(npc   + 0x2890)   // action controller (*(act+0) == agent)
perc = *(void**)(npc   + 0x2848)   // perception component
navq = (char*)npc + 0x370          // nav query object (embedded; vtable at *(npc+0x370))
```

## 1. Building a move request

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `operator new(size)` (game heap) | `0x14007C270` | `33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33` | High |
| `RefCounted::Release(obj)` (`lock dec [obj+8]`, deletes at 0) | `0x143261190` | `40 53 48 83 EC 20 8B 41 08 48 8D` | High |
| `MoveRequest::MoveRequest(req, u8 kind)` (kind 0 = move, 3 = stop) | `0x1408A8490` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 33 ED 48 8B F1 89` | High |
| `MoveRequest::~MoveRequest(req)` | `0x1408C1490` | `48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B 89 08` | High |
| `PositionMoveTarget::PositionMoveTarget(mem60, const NavPos* pos, const float facing[3])` | `0x141AC2800` | `45 33 C9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ? 48 89 01 44 89 49 08 4C 89 49 10 4C 89 49 18 8B 02 89 41 20` | High |

`MoveRequest` (0x2550 B; build it on the stack or heap, the game uses the stack):

| Off | Type | Meaning | Evidence |
|---|---|---|---|
| +0x2388 | float[3] | end facing direction (unit vector) | VA move order copies its facing here; `0x1411479C0` writes the direction to the next waypoint |
| +0x2394 | u8 | 1 = use end facing | same |
| +0x2398 | `Holder<EntityHandle>*` | optional target/look-at entity (holder vtable `0x1458DF930`) | BT `MoveToPosition` input 8, follow action |
| **+0x23A0** | `Holder<MoveTarget>*` | **the move target** (holder vtable `0x1458DF998`, `+0x10` = target) | all callers; `0x1409C3710`, Submit read it; dtor releases it |
| +0x23A8 | u8 | kind (ctor argument): 0 = move, 3 = stop | `0x14133AF50` builds a kind-3 request to stop |
| +0x23A9 | u8 | set to 1 by the VA move order when an explicit speed > 0.5 is given (candidate: "ignore motion-pattern speed cap") | `0x14125DEF0` |
| +0x23CC / +0x23D0 | float / u8 | speed copied from the motion pattern (+flag) | `0x1411479C0` |

`PositionMoveTarget` (0x60 B, refcounted, vtable `0x145C54718`, base `0x145C54698`):

| Off | Type | Meaning |
|---|---|---|
| +0x08 | u32 | refcount |
| +0x20 | float[3] | **target position** (read live through the holder, vfunc `+0x18` = `0x14094D740`) |
| +0x2C, +0x30 | u32, u32 | nav-mesh location of the point (filled by the nav projection; `0xFFFFFFFF` = unknown) |
| +0x34 | float[3] | end facing direction; zero vector = don't care (`IsReached` `0x141DAAC20` ignores it when length² ≈ 0) |
| +0x40 | u32 | target type (1 = position) |
| **+0x4C / +0x50** | float / u8 | **desired speed override (m/s, candidate) + enable flag** |
| +0x54..+0x57 | u8×4 | ctor `00 00 01 01`; VA order sets `+0x54 = 1` (unknown) |
| +0x58 bit0 | | debug flag from a global |

`NavPos` = `{ float x, y, z; u32 navA = 0xFFFFFFFF; u32 navB = 0xFFFFFFFF; }` (20 B, what the nav
projection fills). Facing passed to the ctor: `const float*`; the game passes `0x148DB4E58` (a global
zero vector) for "no facing".

Facing vector from a heading `h` (radians, entity `+0xA0`): `{ sinf(h), 0, cosf(h) }` (medium
confidence: `IsReached` compares `+0x34/+0x3C` with `sincos(entity+0xA0)`; check in game, swap if the
NPC ends up facing 90° off).

**Speed / gait (candidate).** `target+0x4C` with `+0x50 = 1` is the only per-request speed the code
sets. `BT:MoveToPosition` fills it from an optional float input; the waypoint walker fills it from the
active motion pattern (`*(*(mc+0x520)+0x28)+0x78`), and the animation graph exposes "The NPC
locomotion ideal speed". Without the flag the NPC uses its current motion pattern (its normal
walk/run for its alert state). Try 1.5 (walk), 3.5–4 (jog/run), 6+ (sprint). If high speeds are capped,
also set `req+0x23A9 = 1` (what the VA order does for speeds > 0.5).

### Nav projection (optional but what the game does)

`bool NavProject(void* navq, NavPos* out, const float in[3], u64 navType, int 0, int 0, void* 0)` =
`(*(Fn*)(*(uintptr_t*)navq + 0x30))`, with `navq = npc+0x370` (embedded object, not a pointer) and
`navType = agent->vfunc[0x2A0/8](agent)`. Initialise `out` to `{0,0,0,-1,-1}` first. Returns false if
the point is off the nav-mesh (the game then doesn't move). Evidence: `0x1413199F0`,
`0x140D65250`, `0x1410DCBD0` all do exactly this before building the target. Confidence high for the
call shape, medium for argument 4..7 meaning.

## 2. Movement component API (direct path)

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| `MoveComp::Request(mc, int* outId, const MoveRequest* req)` → submit + activate, returns request id; also stores it at `mc+0x52C` | `0x14132E9B0` | `48 89 5C 24 18 56 57 41 56 48 83 EC 20 48 8B F1 49` | High |
| `MoveComp::Stop(mc, const int* id)` (graceful stop request, only if `id` is the current one) | `0x14133AF50` | `48 89 74 24 20 57 B8 70 25` | High |
| `MoveComp::Cancel(mc, const int* id)` (abort, snaps to the last valid transform) | `0x1413010C0` | `40 53 48 83 EC 50 48 8B D9 4C` | Medium |
| `MoveComp::GetStatus(mc, MoveStatus* out, const int* id)` | `0x1412F96A0` | `48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8B EC 48 83 EC 60 48 8D B9` | High |
| `MoveComp::SetMotionPattern(mc, Handle** pattern)` (null → default `mc+0x510`; current at `mc+0x520`) | `0x14133A6C0` | `48 8B 02 4C 8B C1 48 85` | High |
| (internals) `Submit(mc,&id,req,0)` / `Activate(mc,id)` | `0x1412F35C0` / `0x141338E50` | `4C 89 44 24 18 48 89 54 24 10 55 53 56 41 54 41 56` / `85 D2 0F 84 ? ? ? ? 48 89 5C 24 18 56 48 83 EC 40` | High |

`MoveStatus` (0x20 B): `int state; int result; int reason; int pad; EngineString msg (16 B)`. Destroy
`msg` with `0x143296FB0(&status.msg)` after each call. Seen values: `{3,0}` in progress, `{4,1}`
succeeded (arrived), `{4,2}` failed/interrupted (`reason 8` = special case), and `{4,2}` + message when
the id is unknown.

Evidence: `0x14132E9B0` is the whole body the MoveTo action uses to (re)submit; the follow action
`0x14132E390` inlines the same steps (`0x14130E190(mc+0x238)`, `0x14132A410(mc+0x238)`, Submit,
Activate, store id at `+0x52C`). `Submit` looks at the currently active request (`mc+0x3C0`) and
carries its speed (`mc+0x2D0`) into the new one, and reuses the path when the target did not move:
re-requesting is the intended way to retarget a moving NPC.

## 3. Action controller path (what the BT uses)

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| `ActionCtl::PushMoveTo(act, const MoveRequest* req, bool interruptCurrent)` → `MoveToAction*` (0x70 B, vtable `0x1458DF9C0`) | `0x1409C3710` | `40 56 41 56 48 83 EC 28 48 89` | High |
| `ActionCtl::InterruptMovement(act, bool hard)` (cancels running/queued actions that have `+0x34` set and not `+0x37`) | `0x140965D90` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B D9 44 0F` | High |
| `ActionCtl::FindMoveAction(act)` (type 7 or 9) | `0x140940DB0` | `48 89 5C 24 08 44 8B 59 40` | High |
| `ActionCtl::Enqueue(act, action, bool)` (admission rules) | `0x1408FB260` | `48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 20 48 8B 79` | High |
| `MoveToAction::Update` (vtable slot 2) | `0x1409E6D40` | `48 89 5C 24 10 56 48 83 EC 40 80 79` | High |
| `MoveToAction::Resubmit` (called from Update when `+0x6C` is set) | `0x1409C1870` | `40 53 56 57 48 83 EC 30 48 8B 41 10` | High |
| `BT:MoveToPosition` body (reference implementation) | `0x140D65250` | `40 55 48 8D AC 24 C0 D9` | High |

Action layout (base ctor `0x1408B20D0`): `+0x10` agent, `+0x18` action controller, `+0x20` type,
`+0x24` state (2 = just created, 3 = running, 0/1 = finished), `+0x30` interrupted, `+0x31` aborted,
`+0x33..+0x36` channel flags (`+0x34` = movement), **`+0x37` = non-interruptible**, `+0x40` motion
pattern; MoveTo adds `+0x50` target, `+0x58` request array (0x2550 each), `+0x60` count, `+0x68`
component request id, `+0x6C` "submit on next update".

**Locking the AI out (candidate).** `Enqueue` first checks every running action: if one has
`state != 1` and `vfunc+0x48` (`= (byte[+0x37] == 0)`) returns false, the **new** action is failed
immediately, whatever it is. `InterruptMovement` also skips actions with `+0x37`. So a running MoveTo
with `+0x37 = 1` keeps the behaviour tree from starting any new action (move, anim, shoot…). It also
blocks our own `PushMoveTo`, so retarget it in place: write the new position into its target and set
`+0x6C = 1`; its next `Update` resubmits through `MoveComp::Request` (`0x1409C1870`). Clear `+0x37`
before you `InterruptMovement` or push a new action.

## 4. Keeping the AI quiet

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `Script:AgentDisablePerception` Execute: `perc = *(npc+0x2848); *(u8*)(perc+0x58) = 0; 0x140C24A90(perc)` | `0x140AFA5D0` | `48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 30 48 8B 5A 20 48 8B F2 48 8B E9 48 85 DB 74 7D` | High |
| `Perception::OnDisabled(perc)` | `0x140C24A90` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 48 8B F1 E8` | High (call), meaning medium |
| `Script:Quest:OverrideAILOD`: `0x140A8BBE0(*(world+0x468), agent, const int* lod, float duration)`, `world = agent->vfunc[0x108/8](agent)` | `0x1414D9DC0` (node) | – | Medium |
| Behaviour modules: `mgr = *(agent+0xC30)`; disable = `0x140B29570(mgr,&key,&id16)` then `0x140BD7310(mgr,&id16)` | `0x140E8B730` (node) | `40 55 57 41 56 48 81 EC 60` | Medium |

- **Perception off** is the cheapest win: the NPC never detects the player or others, so it doesn't
  enter investigate/combat/flee. Do it once after spawning.
- **Faction:** spawn with the player's faction (request `+0x40`, see `spawn.md`) so other NPCs don't
  attack it.
- **AI LOD:** enum `AI_LOD_0_IMMEDIATE_COMBAT_FOCUS … AI_LOD_5_SUSPENDED_VERY_FAR`. Don't let it go to 5
  (suspended); forcing 1 or 2 with a long duration may give smoother movement. Untested.
- **Behaviour modules:** the module manager is a tree keyed by a hashed module name (node `+0x20`
  key, `+0x90` array of 0x50-byte instances, `+0x98` count; leftmost node at `mgr+0x18`); names come
  from data. Only needed if the NPC still does things with perception off and the `+0x37` lock.
- `Script:Quest:VAEnableBehaviorSuppression` exists (the quest "VA order" system suppresses
  behaviours while an order runs) but needs a VA group object; not followed.

## 5. Motion patterns (gait presets, optional)

- Current pattern: `*(mc+0x520)` (handle; resource at `handle+0x28`); default: `*(mc+0x510)`.
  `BT:Blue:GetMotionPatternInfo` (`0x1413D4400`) outputs the four floats at resource
  `+0x78, +0x80, +0x84, +0x88` (likely speeds; `+0x78` is what gets copied into `target+0x4C`).
- `BT:SetMotionPatternGroup` (`0x1409E4390`) picks a pattern from the NPC config:
  `map = *(cfg+0x1F0)` (or `+0x208` when `agent+0x52C` is 2 or 3), lookup `0x141D3EEF0`, then
  `SetMotionPattern(mc, &handle)` `0x14133A6C0`. `BT:MotionPatternNode` (`0x140D7E4C0`) sets one
  directly. Names come from data; enumerate in game if you need a "run" preset.

## 6. Recommended approach

Keep the spawn of `spawn.md`. Stop calling Teleport every tick.

**Once after spawn** (server thread):

```cpp
void* npc  = *(void**)(agent + 0x690);
void* mc   = *(void**)(agent + 0x388);          // check == *(void**)(npc + 0x27F8)
void* perc = *(void**)(npc + 0x2848);
*(uint8_t*)((char*)perc + 0x58) = 0;  PerceptionOnDisabled(perc);   // 0x140C24A90
```

**Helper: one move request** (direct component path, = the game's follow behaviour):

```cpp
int RequestMove(void* agent, const float pos[3], float headingOrNaN, float speed /*<=0: default*/) {
    void* npc = *(void**)(agent + 0x690); void* mc = *(void**)(agent + 0x388);
    alignas(16) uint8_t req[0x2550];
    MoveRequest_ctor(req, 0);                                        // 0x1408A8490
    NavPos np = { pos[0], pos[1], pos[2], 0xFFFFFFFF, 0xFFFFFFFF };
    // optional: NavProject(npc+0x370, &np, pos, agent->vfunc[0x2A0/8](agent), 0, 0, 0); skip move if false
    float face[3] = {0,0,0};
    if (!isnan(headingOrNaN)) { face[0] = sinf(headingOrNaN); face[2] = cosf(headingOrNaN); }
    void* tgt = PositionMoveTarget_ctor(operator_new(0x60), &np, face);   // 0x14007C270, 0x141AC2800
    if (speed > 0) { *(float*)(tgt + 0x4C) = speed; *(uint8_t*)(tgt + 0x50) = 1; }
    void** h = (void**)operator_new(0x18);                            // Holder<MoveTarget>
    h[0] = (void*)0x1458DF998; *(int*)&h[1] = 1; h[2] = tgt; ++*(int*)(tgt + 8);
    *(void**)(req + 0x23A0) = h;                                      // req owns 1 ref of h
    if (!isnan(headingOrNaN)) { memcpy(req + 0x2388, face, 12); req[0x2394] = 1; }
    int id = 0;
    MoveComp_Request(mc, &id, req);                                   // 0x14132E9B0
    MoveRequest_dtor(req);                                            // 0x1408C1490, releases h
    return id;
}
```

(The target was created with refcount 0 and the holder took the only reference; the component keeps
its own copies.)

**Every remote-pose update (10–20 Hz), per NPC:**

1. `d` = horizontal distance from the agent (`+0x94`) to the remote position.
2. `d > 15 m` (lag, respawn): Teleport as now (vfunc `+0xC8`), then step 3 next update.
3. If the remote target moved more than ~0.3 m since the last request, or the last request finished
   (`GetStatus` state 4): `id = RequestMove(agent, pos, NaN, speed)` with
   `speed = clamp(remoteSpeed, 1.2, 7)` where `remoteSpeed` = distance between the last two remote
   poses / their time delta (or omit to let the NPC choose). Lead the target a little
   (`pos + velocity*0.2 s`) so it doesn't stop between packets.
4. If the remote player stands still (moved < 0.3 m) but turned > ~20°: `RequestMove(agent, pos,
   remoteHeading, 0)` (turn in place to the facing). If that does nothing, fall back to Teleport with
   the same position and the new heading (one-frame snap).
5. Remote player stopped: do nothing; the request finishes with a stop animation. To stop at once:
   `MoveComp_Stop(mc, &id)` (`0x14133AF50`).

**If the behaviour tree still moves it** (wandering, ambient anims): switch to the action path once:
`a = PushMoveTo(*(npc+0x2890), req, true)` (`0x1409C3710`, keep a ref: `lock inc [a+8]`), set
`*(u8*)(a+0x37) = 1`, keep `tgt` (`++refcount`). Per update: write `tgt+0x20..+0x28` (and `+0x2C/+0x30`
= `0xFFFFFFFF` or the projected values), optional `+0x4C` speed, then `*(u8*)(a+0x6C) = 1`. If
`*(u32*)(a+0x24) < 2` (finished), clear `+0x37`, release it and push a new one.

## 7. In-game checks (in this order)

1. On a spawned NPC: `*(agent+0x388) == *(*(agent+0x690)+0x27F8)`; `**(void***)(npc+0x2890) == agent`;
   log `*(u32*)(mc+0x52C)` and `*(u32*)(mc+0x3C0)` while the NPC idles (0 or a stale id).
2. `RequestMove(agent, pos 5 m ahead, NaN, 0)` once. Expect it to walk there with animations and stop.
   Log the returned id and `GetStatus` every tick: `{3,0}` while walking, `{4,1}` on arrival. If it
   fails `{4,2}`, enable the nav projection.
3. Repeat with `speed` 1.5 / 4 / 7 and see whether the gait changes (walk/run/sprint). If not, try
   also `req[0x23A9] = 1`, and print the motion pattern floats `*(*(mc+0x520)+0x28)+0x78..+0x88`.
4. Re-request every 100 ms towards a point moving in a circle; check there is no stop/start stutter.
   If there is, only re-request when the target moved > 1 m, or use the action path with `+0x6C`.
5. Heading: request with a facing and no displacement; check the NPC turns to face that way and that
   `{sin,0,cos}` is the right convention (compare the final `agent+0xA0` with the heading you asked for).
6. AI: disable perception, then walk the local player into the NPC's view and shoot near it; it
   should not react. Watch for idle wandering; if any, try the `+0x37` lock.

## 8. Other leads seen (not followed)

- `Script:NPCMoveTo` (node vtable `0x145A54230`, Execute slot 11 `0x1410E9970`) only builds an order
  object (vtable `0x145A54538`) consumed elsewhere; its waypoint executor is `0x1410DCBD0`
  ("NPCMoveToWaypoint …"), which builds a `0x141ABDA90` waypoint target and calls `PushMoveTo`.
- Quest "VA orders" (`Script:VAMoveOrderNode`, `BT:VAHandleMoveOrder`, executor `0x14125DEF0`) build
  the same request + target, with speed (`+0x4C`), facing (`req+0x2388`) and `req+0x23A9`.
- `BT:RushToTarget` `0x1409E41D0`, `BT:StopMoveNode` `0x1409E49C0`, `BT:InterruptMovement`
  `0x140D7DBD0` (→ `0x140965D90`), `BT:MotionPatternNode` `0x140D7E4C0`, `BT:SetMotionPatternGroup`
  `0x1409E4390`. BT node Execute is vtable slot 82; the BT context's agent is `*(ctx_entity+0x188)`.
- Follow-entity action update `0x141342970` (re-requests when the target entity moved more than a
  threshold; "Target too far … Interrupting", "Target too close … success").
