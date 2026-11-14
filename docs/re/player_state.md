# Player state and puppet control (static analysis)

Same build and conventions as `player.md` / `locomotion.md` (`afop.exe` SHA-256 `98588da2…`, VA with
image base `0x140000000`). Patterns: `?` masks rel32 / RIP disp32; every pattern below was checked
to have exactly one hit in the code section of **both** `afop.exe` and `afop_dump.exe`
(`sig.py`, longest-unique-prefix). Patterns starting with `E9` are protection stubs (body moved to
`.sbss`): unique, callable, but fragile across builds. Names are ours. Nothing here was run in game.

Pointers used throughout:

```
agent  = server agent entity (spawn.md) or client entity (player.md)
mc     = *(agent+0x388)            movement component (vtable 0x145AE1430 for NPCs)
hc     = *(agent+0x6F0)            health component (server vtable 0x1458E8000)
cs     = *(agent+0x1A8)            character/locomotion state object
cso    = *(cs+0x28)                character state + anim transform (transform at +0x20..+0x5C)
gv     = *(*(cs+0xD8)+0x10)        player gameplay variables (client, players only)
```

---

## 0. TOP PRIORITY – moving a puppet at our speed without killing its locomotion

### 0.1 What Teleport actually does (why it kills the walk)

`MoveComp::Teleport(mc, const float pos[3], float heading)` = vtable `+0xC8`, `0x141339370`
(decompiled):

```cpp
if (*(int*)(mc+0x52C) != 0) MoveComp_Cancel(mc, ...);   // 0x1413010C0: aborts the active request
MoveComp_SetTransform(mc, pos, heading);                 // 0x141F67EB0
*(u8*)(mc+0x528) = 1;                                    // "teleported" flag
MoveComp_SetMode(mc, *(void**)(mc+0x4E8));               // 0x141F63A10: resets to the default movement mode
if (auto p = *(void***)(mc+0x28)) (*(void(**)(void*,void*))(*p+8))(p, *(void**)(mc+0x18)); // physics proxy notify
```

Three of the four steps are what break locomotion: **Cancel** (drops request `mc+0x52C`, so the
walk/run/stop animation state ends), **SetMode** (`mc+0x1C0` = active movement-mode object; the old
one gets exit vfunc `+0xA0`, the default `mc+0x4E8` gets enter vfunc `+0x58`, then `mc` vfunc `+0x108`)
and the `+0x528` flag. Only `SetTransform` actually moves the agent.

### 0.2 Lower-level setters that do not touch the move request (candidates, high confidence on what they do)

| Function | VA | Pattern | Notes |
|---|---|---|---|
| `Entity::SetPosition(ent, const float pos[3])` | `0x142E02530` | `40 53 48 83 EC 40 8B 02 48 8B` | Writes `+0x94..+0x9C`, the sector short coords `+0x80..+0x90`, calls `0x142E17780(ent)` (matrix/notify), updates the spatial grid cell. |
| `Entity::SetHeading(ent, float yaw)` | `0x1409D7A40` | `48 83 EC 38 F3 0F 10 81` | `SetRotation(ent, {yaw, ent+0xA4, ent+0xA8})` (`0x142E023D0`), rebuilds rows 0–2, vfunc `+0x100` on change. |
| `CharState::SetTransform(cso, const float m[16])` (anim-side copy of the entity matrix, sets dirty bit `cso+0x189 |= 0x80`) | `0x14295D5D0` | `48 89 5C 24 08 57 48 83 EC 40 0F 10 02 48 8B F9` | Called with `(*(*(agent+0x1A8)+0x28), agent+0x40)`. |
| `MoveComp::SetTransform(mc, pos, heading)` (yaw matrix → `Entity::SetWorldMatrix` `0x142E07500` + `SetRotation`) | `0x141F67EB0` | `E9 ? ? ? ? 0F 87 ? ? ? ? E9 ? ? ? ? 7A` (stub, from `player.md`) | The only part of Teleport that moves the agent. |
| `MoveComp::SetMode(mc, mode)` (what Teleport uses to reset) | `0x141F63A10` | `E9 ? ? ? ? D8 E1 9F` (stub) | Don't call. |
| `MoveComp::Update(mc)` = vtable `+0x78` | `0x14130DE30` | `48 89 5C 24 18 57 48 83 EC 20 48 8B F9 E8 ? ? ? ? 48 8B 8F` | Picks mode (`0x141333680`), ticks the path follower `mc+0x238`. |
| `PathFollower::Tick(pf = mc+0x238)` | `0x14130E190` | `40 56 48 83 EC 40 8B 05` | See below. |
| `MoveComp::SelectMode(mc, &out, flags)` = vtable `+0x100` | `0x141333680` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B FA 48 8B D9 41 F6` | Dead → mode type 0; downed → type `0x22`; `*(*(agent+0x788)+0xA4)==2` → type `0x21`; otherwise `mc+0x4F0/+0x4F8/+0x500/+0x508` by nav/flying state, default `mc+0x4E8`. |

**Evidence that SetPosition/SetHeading are the "in-locomotion" setters:** the path follower tick
`0x14130E190` itself, while a request is active and its direct-drive flags are set
(`pf+0x38` and `pf+0x268`, i.e. `mc+0x270`, `mc+0x4A0`), moves the agent each tick with exactly
`Entity::SetPosition(agent, pf+0x10)`, `Entity::SetHeading(agent, *(float*)(pf+0x1C))`, then
`CharState::SetTransform(*(*(agent+0x1A8)+0x28), agent+0x40)`. Nothing in that sequence touches
`mc+0x52C` or the mode. (`pf+0x10` = `mc+0x248` path position, `pf+0x1C` = `mc+0x254` path heading.)

### 0.3 Recommended per-tick recipe (server thread, after the original `WorldOwner::Tick`)

1. Keep **one running move request** (locked MoveTo action as now) whose target is the remote position
   led by ~0.3–0.5 s of velocity, with the speed cap lifted (§0.4). Retarget it in place
   (`target+0x20`, `+0x6C=1` on the action) at most every ~0.2 s. Its only job is now to make the
   NPC play the right locomotion (walk/run/stop/turn).
2. Every tick, **snap** the agent to the replicated pose without Teleport:
   ```cpp
   EntitySetPosition(agent, pos);                                 // 0x142E02530
   EntitySetHeading(agent, heading);                              // 0x1409D7A40
   CharStateSetTransform(*(void**)(*(char**)(agent+0x1A8)+0x28), agent+0x40);   // 0x14295D5D0
   ```
   Variant B (if A is pulled back by the controller): `MoveComp_SetTransform(mc, pos, heading)`
   (`0x141F67EB0`) + the physics-proxy notify Teleport does (`p=*(mc+0x28); p->vfunc[+8](p, agent)`),
   **without** Cancel / SetMode / `+0x528`. Variant C: also write `mc+0x248..+0x250` and `mc+0x254`
   (path follower's own pose) so the follower continues from the snapped point.
3. Only fall back to Teleport (vfunc `+0xC8`) when the error is > ~10 m (respawn, lag).

Confidence: high that A/B do not cancel the request (read in code); medium that the physics/character
controller (`mc+0x28`, `cso`) doesn't drag the agent back next tick; whether the client replica then
interpolates smoothly is unknown.

In-game checks: (1) with a running request, call A each tick with `pos = agent+0x94 + (1,0,0)*t`;
log `*(u32*)(mc+0x52C)` (must stay the same id) and the `GetStatus` of the request (`{3,0}` while
moving); (2) watch whether `agent+0x94` after the next tick equals what we wrote (if it jumps back,
use variant B, then C); (3) observe the NPC on screen: it should keep its walk animation while
being placed.

### 0.4 Why the NPC caps at ~2.6 m/s: the cap is `req+0x23C0`, not `+0x23CC`

Request prep `MoveComp::PrepareRequest(mc, req)` `0x14131CAC0`
(pattern `40 53 55 56 57 41 56 48 83 EC 40 65`, decompiled):

```cpp
pattern = (req+0x2398 holder) ? its pattern resource : default;        // resource = *(handle+0x28)
*(float*)(req+0x23C0) = *(float*)(pattern+0x78);                       // speed CAP
if (target->byte[0x48] && target->float[0x44] > 0) *(float*)(req+0x23C0) = target->float[0x44];
if (target->byte[0x50]) { *(float*)(req+0x23CC) = max(target->float[0x4C],0); req[0x23D0]=1; }  // desired speed
if (target->type == 4 && desired > *(float*)0x148DD5A3C) req[0x23A9] = 1;   // overwritten each prep
```

The movement code clamps against `req+0x23C0`: in `0x141584370` (`movss xmm7,[req+0x23C0]`, then
`if (patternSpeed > xmm7) …`) and in `0x141586C40`, `0x1415873A0`, `0x141319E2C` (copy of the
component's request, slot base `+0x2400`, stride `0x4980`). Setting only `+0x4C/+0x50` (desired) and
`req+0x23A9` leaves the cap at the relaxed pattern's `+0x78` (= the 2.6 m/s seen in game).

**Fix (candidate, medium-high confidence):** on the `PositionMoveTarget` also set
`*(float*)(t+0x44) = speed; *(u8*)(t+0x48) = 1;` (in addition to `+0x4C`/`+0x50`), before
`MoveComp_Request` / before setting the action's `+0x6C`. The prep runs on every (re)submit, so set it
on the live target the locked action holds (`action+0x50` → target). In-game check: log
`*(float*)(pattern+0x78)` (`*(*(*(mc+0x520)+0x28)+0x78)`) and the agent's measured speed with 4/6/9 m/s.

Start latency (1–2 s) is the path query + start animation; with §0.3 the position no longer waits
for it.

### 0.5 Animation speed variables (lead, client side)

The NPC locomotion animation variables are **client-side**: the client NPC extension registers them in
`0x143DF3120` (strings "The NPC locomotion ideal speed", "The entry speed for some actions like stops,
jumps", "The exit speed…", "The world space movement direction", "Is the NPC crouching." …). Offsets
inside the registered variable block: `+0x22F8` entry speed, `+0x2318` exit speed, **`+0x2338` ideal
speed**, `+0x2378` time to anim-driven move, `+0x2398` anim displacement, `+0x2810` world move
direction, `+0x2838` look-ahead direction, `+0x2860` facing, `+0x28B0` angular speed, `+0x28D0`
ground/flying, `+0x2910` crouching. Copy-constructors that touch these: `0x143D42F00`,
`0x143D457D0`, `0x143D483C0`, `0x143D4E080`; the per-frame writer was not found. Each variable
seems to be a 0x20-byte record (value slot not pinned). These are recomputed on every client from the
replicated movement, so overriding them would have to be done on each viewing client (our client
DLL runs on every client, so that's possible). Low confidence; only worth following if §0.3+§0.4
still look wrong.

### 0.6 Motion patterns (gait presets)

- `SetMotionPatternGroup` BT node `0x1409E4390`: `map = *(cfg+0x1F0)` (or `+0x208` if
  `agent+0x52C ∈ {2,3}`); `lookup(map, &handle, key)` `0x141D3EEF0`; `SetMotionPattern(mc, &handle)`
  `0x14133A6C0` (null → default `mc+0x510`; current `mc+0x520`).
- Lookup layout (decompiled): `key` is an engine string-id object (vtable `0x1458DCD98`, built with
  `0x1431C4F40(key, const char*)`); its dword at `key+8` is the string id, and the entry is
  `*(map+0x20) + id*0x18`, handle at entry `+0x10` (id `== *(u32*)0x1460991D4` = empty → global
  default `*(0x14981EC00)`). So the map is a table **indexed by string id**; enumerate by walking
  `*(map+0x20)` entries with a non-null `+0x10` (count: try `*(u32*)(map+0x28)`, unverified) and
  print each `handle+0x28` resource's `+0x78/+0x80/+0x84/+0x88` floats and bytes `+0x9C/+0x9D`.
  Names are data (enum `Agent:NPCMotionPatternGroup` / `RShared_NPCMotionPatternGroup`, values not in
  the exe); pick the entry with the highest `+0x78` as "sprint".
- The cap is the resource's `+0x78` (§0.4), so a faster pattern also raises it, but the target
  `+0x44/+0x48` override is simpler.
- Unrelated but seen: an area speed override struct `{myAreaType, myDesiredSpeed (+4),
  myIgnoreMotionPatternSpeedCap (+8)}` (serializer `0x142949310`).

---

## 1. Locomotion state (read on the local player)

### 1.1 Player gameplay variables (client, local and remote players)

`gv = *(*(*(agent+0x1A8)+0xD8)+0x10)`; getter `0x14377A3B0` (`mov rax,[rcx+0x1A8]; ret`, pattern
`48 8B 81 A8 01 00 00 C3 CC CC CC CC CC CC CC CC 48 8B 81 88`). The nodes return "invalid" when
`*(int*)(agent+0x514) == 1` (NPC); `== 2` is the player. Offsets read from each node's Execute
(`Script:ClientAgent:GetAgentPlayerGameplayVariableScriptNode_*`, node vtable slot 12), high
confidence for the offsets, meaning from the name:

| Var | Off | Type | | Var | Off | Type |
|---|---|---|---|---|---|---|
| MovementVector | +0x118 | float2 | | TargetLocomotionType | +0x13C | int (enum, see below) |
| PhysicalMovementVector | +0x124 | float(s) | | TraversalType | +0x15C | int |
| LastMovementSpeed | +0x108 | float | | AirType | +0x98 | int |
| LastMovementAngle | +0x104 | float | | IsInJump | +0xE2 | u8 |
| LookTurnVelocity | +0x10C | float | | InAirTime | +0xD0 | float |
| PassiveSlideSpeed | +0x120 | float | | IsInAirBoost | +0xE1 | u8 |
| IsInSprintFadeOut | +0xE4 | u8 | | IsForceLanding | +0xE0 | u8 |
| IsInPassiveSlide | +0xE3 | u8 | | JumpCharge / JumpHeight | +0xEC / +0xF0 | float |
| IsInStaticTurn / StaticTurnAngle | +0xE5 / +0x138 | u8 / float | | ChargedJumpCount | +0xA0 | int |
| IsInZoom / IsZoomingIn | +0xE9 / +0xE7 | u8 | | TimePlayerLanded | +0x140 | float |
| IsAgentInFiringAnimation | +0x230 | u8 | | MountIsInAir | +0x114 | u8 |
| InLiftTraversal / GoingUp | +0xD4 / +0xD5 | u8 | | MountedHarvestActive | +0x115 | u8 |
| IsCannedInteraction | +0x1D4 | u8 | | CanLandBanshee | +0x9C | u8 |
| IsIndoors | +0xE8 | u8 | | MantleHeaviness | +0x160 | float |
| CrouchStopFailureRatio | +0x168 | float | | MovablePlatformVelocity | +0x234 | float3 |

Enum candidates (strings in `.udata`, not tied to a field statically): `NotSet, Idle, Walk, Run,
Sprint` / `Invalid, Idle, Walk, Run, Sprint` (TargetLocomotionType), `NotSet, NotTraversing, StepUp,
Kong, Catch, Climb` (TraversalType), `Default, InAir, Flying, Sprinting` (AirType, candidate),
`Undefine, NotSwimming, SwimmingAboveWater, SwimmingUnderWater`.

### 1.2 Agent state nodes (shared code, work on any agent)

| What | Read | Node / Execute | Helper (pattern) |
|---|---|---|---|
| Crouching | `*(int*)(cs+0xF8) == 2` (`==3` second state, probably crouch-slide; `==0` other) | `Agent:IsCrouching` `0x141C72260` | `0x1428F6D60` `83 B9 F8 00 00 00 02 0F` |
| Sprinting | `*(u8*)(cso+0x189) & 1` | `Agent:IsSprinting` `0x141C722C0` | `0x1428F8F10` `0F B6 81 89 01 00 00 24` |
| Swimming | `*(int*)(cso+0x124) != 0` (`==2` probably underwater) | `Agent:AgentNodeIsSwimming` `0x141C0EDE0` | `0x1428F6E80` `83 B9 24 01 00 00 00 0F` |
| Flying (Ikran) | `*(u8*)(*(agent+0x1A0)+2)` | `Agent:AgentNodeGetAgentFlyingState` `0x141C0EB40` | – (also drives `SelectMode` → `mc+0x500`) |
| Speed incl. mount | `0x1428E51C0(agent)` | `Agent:Speed Including Mount` `0x141C77310` | not followed |
| Player/NPC kind | `*(int*)(agent+0x514)`: 2 = player, 1 = NPC (candidate) | many | |

Node Executes (all vtable slot 12) found with the type-getter method in §6.

### 1.3 Applying state to a puppet

- Walk/run/sprint: §0.3 + §0.4 (speed); jump/fall/swim/climb on a puppet: not found as a direct
  call. Leads: `BT:PlayAnim` (Execute slot 80 `0x140C88490`), `BT:PlayAnimationState` (`0x14139CA40`),
  `Script:SetAnimationStateOrderNode` (`0x1411F5BA0`), `BT:HoldAnimPose` (`0x141399D80`),
  `BT:VAHandlePlayCustomAnimationOrder` (`0x14119D270`), client `Agent:RClient_AgentPlayAnimStateNode`
  (`0x143758B40`); emotes: `Blue/Emotes/Play Emote` (not resolved). Mount: `Script:BlueAgentMountAssignGroundMount`
  (`0x140E6F900`), `BT:GetMountOwner` (`0x1413D4B00`), `BT:HasRider` (`0x1413D8A00`). Not decompiled.
- Crouch: candidate is writing `cs+0xF8 = 2` on the server agent (unverified whether it replicates or
  is recomputed).

---

## 2. Health and death

### 2.1 Reading (high confidence)

Health component `hc = *(agent+0x6F0)` (same offset on client and server agents; server hc is
embedded at `block+0xB10`, ctor `0x1408B4BA0(hc, agent)`, pattern
`48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B DA 4C`,
vtable `0x1458E8000`, `hc+8` = agent, `hc+0x68` = replicated health record).

| Field | Meaning |
|---|---|
| `int hc+0x78` + `float hc+0x130` | current health = int + fraction (game always adds them) |
| `int hc+0x7C` | max health |
| `int hc+0x118` + `float hc+0x13C` | downed ("second wind") health |
| `hc+0x148` (int array), `+0x150` count | health segments |

| Function | VA | Pattern |
|---|---|---|
| `GetHealthState(agent, int* out)` → 0 alive, 1 downed, 2 dead | `0x141D2FEF0` | `48 8B 81 F0 06 00 00 0F 57 C9 66 0F 6E 40 78 0F 5B C0 F3 0F 58 80 30 01 00 00 0F 2F C1 76 0A` |
| `HealthPercent(hc)` = cur/max | `0x141D2FED0` | `8B 41 7C 85 C0 75 04 0F` |
| `DownedHealth(hc)` | `0x141D26E20` | `66 0F 6E 81 18 01 00 00 0F 5B C0 C3` |

Evidence: `Entity:Health` Execute `0x141C75830` returns `(float)hc+0x78 + hc+0x130`;
`Entity:Max Health` `0x141C768C0` returns `hc+0x7C`; `Entity:Is Dead` `0x141C75F30`, `Is Downed`
`0x141C76050` use the same test; `Agent:Get Agent Downed State` `0x1437542E0` calls `0x141D2FEF0`.

### 2.2 Setting health / killing (server agent)

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| `Agent::Kill(agent)` = `hc->vf[+0x38](hc, 0.0f, 0); hc->vf[+0x80](hc, 0.0f)` | `0x140D13CB0` | `40 53 48 83 EC 20 48 8B D9 45 33 C0 48 8B 89` | High (Execute of `Script:AgentKill` `0x1409341A0` calls only this) |
| `Health::SetHealth(hc, float value, bool force)` = hc vtable `+0x38` | `0x1409D7A80` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 4C 8B 51` | High (call), medium (args): clamps to the segment floor for players unless `force`, writes via `0x141F64940`, fires state-change (`0x14090AA90`) and replicates into `hc+0x68` |
| `Health::SetDownedHealth(hc, float)` = vtable `+0x80`; on transition to dead calls `agent->vf[+0x210]` (on-death) | `0x1409D76C0` | `40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 08 48 8D` | High |

For a puppet: `SetHealth(hc, remoteHealth, true)` when it changes; `Agent::Kill(agent)` when the
remote player dies. Respawn = despawn + spawn (spawn.md). `Script:AgentRespawnNode` Execute
`0x140934520` (calls `0x140928F00`, `0x142B9BFC0`) and `Script:VirtualAgentSetImmortalityStatus`
`0x1411F68D0` (→ `0x14116F3D0`) exist; not followed.

### 2.3 Damage

Damage is queued as an event object on the world: `ev = AllocDamageEvent(*(world+0x358))`
(`0x1409146F0`, stub pattern `E9 ? ? ? ? CC CC CC CC CC CC CC CC CC CC CC 48 89 5C 24 08 57 48 83 EC 20 83`,
0x140-byte pooled object, appended to `pool+0x28`), then `DamageEvent::Init(ev, …28 args)`
`0x14095C370` (pattern `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 8B 02 48 8B D9 89 01 49`).
Arguments as used by `Blue:AgentHealthModifierNode` (`0x140A7DA60`) and `BT:ModifyAttachedAgentHealth`
(`0x140A847B0`): `(ev, &kind /*0 damage, 1 health modifier*/, &targetHandle, &sourceHandle,
float amount, &damageType, EngineString* name, float, const float pos[3], &handle2, …, &nullGuid
(0x149A832E8), …, 0x14981ED08, 0, 1)`; layout: `ev+0x00` kind, `+0x10` source, `+0x18` target,
`+0x34` damage type, `+0x38` amount, `+0x100..+0x114` position. Medium confidence; for sync,
SetHealth on the puppet is simpler than replaying damage.

Local player death/respawn: watch `GetHealthState(localAgent)` (client agent, chain of `player.md`)
going to 2; respawn request is the `BClient:BClient_LocalPlayerTeleportOrRespawn` node (`player.md`).

---

## 3. Combat (partial)

Reads on the local player (client agent), from node Executes (slot 12):

| What | Read | Node |
|---|---|---|
| Is shooting (player) | `*(u8*)(*(agent+0x250)+0x3F60)` when `agent+0x514 == 2` (else `0x142A7E010(*(agent+0x740))` = `*(x+0x4058) != 0`) | `Agent:IsShooting` `0x141C76580` |
| Player weapon archetype | `w=*(agent+0x250)`: `byte w+0x3F64 ? *(int*)(*(w+0x3E58)+0x3A8) : 0` | `Agent:PlayerWeaponArchetype` `0x141C75540` (`0x1427A91A0`) |
| Current weapon group | `h=*(agent+0x258)`: if `h && byte h+0x10` → `*(int*)(0x1428C75F0(h)+0x18)`; else `*(int*)(*(*(agent+0x740)+0x3E50)+0x150)` | `Agent:CurrentWeaponGroup` `0x141C75420` |
| Is aiming | `*(u8*)(*(*(agent+0x690)+0x30)+0x3AD)` | `Entity:IsAiming` `0x141C75C10` |
| In weapon switch | – | `Entity:IsInWeaponSwitch` `0x141C76450` |
| Aim position | – | `Agent:RClient_GetAgentAimAtPosition` `0x14375B950` |
| In firing anim | `gv+0x230` | §1.1 |

Puppet side (server, Execute slot 12 unless noted; not decompiled):
`Script:NPCAimAt` `0x14104E3A0`, `Script:NPCShootAt` `0x141054680`, `Script:EquipWeapon` `0x1411E0DE0`,
`Script:HolsterWeapon` `0x1411E1D60`, `Script:LockWeapon` `0x1411E21D0`, `Script:GetCurrentWeaponAndAmmo`
`0x1411E1380`, `Script:GetWeaponsOnAgent` `0x1411E1770`; BT (slot 80): `BT:Shoot` `0x1408F1010`,
`BT:ShootSequence` `0x1408F12C0`, `BT:AimAtPosition` `0x140C861F0`, `BT:LockAimNode` `0x140C878F0`,
`BT:SwitchToWeapon` `0x1413A16E0`, `BT:EquipPrimaryWeapon` `0x140C86BC0`, `BT:Blue:MeleeAttack`
`0x14139A5B0`. Note the action enum (`locomotion.md`) has `AimOn, AimOff, Shoot` action types; the
`+0x37` lock on our MoveTo blocks them, so an aim/shoot action must be pushed while the lock is
cleared, or the lock moved to the new action. Projectile spawn not found
(`EntityTriggerReaction:FireProjectile` exists).

## 4. Appearance / 5. Equipment

Not investigated in this pass. Leads: the player agent loads its character save at
`0x1410DF4A0(agent+0x708, client+0x3C0, …)` (coop.md), and `Blue/Character/Display/Add Gear Override
Item`, `Blue:Customization:SetEquipmentSlotVisibility`, `Blue Equipment Slot Enum` strings.

---

## 6. Method: resolving node Execute functions whose creator is protected

Many `Entity:`/`Agent:` node creators are moved into `.sbss`. The node vtable can still be found:
registration code does `mov [rip+X], rdi` (per-node type global X) right next to the descriptor
setup; the node vtable's slot 2 is `mov rax,[rip+X]; ret`. So: string → registration xref → X →
getter → vtable containing the getter → slot 12 (simple nodes) / slot 80 (flow, BT). Script:
`scratchpad/ps/nx.py "<node name>"…` (works on the dump).

## 7. Recommended approach

**Client, each frame (local player), send at 10–20 Hz:** position `+0x94`, heading `+0xA0`,
velocity (from deltas or `gv+0x118`/`+0x108`), `TargetLocomotionType gv+0x13C`, crouch `cs+0xF8`,
sprint `cso+0x189&1`, airborne `gv+0xE2`/`+0x98`/`+0xD0`, swim `cso+0x124`, flying `*(agent+0x1A0)+2`,
traversal `gv+0x15C`, health `hc+0x78/+0x130/+0x7C` + state `0x141D2FEF0`, shooting/aiming/weapon
(§3).

**Server, per puppet per tick:** keep a locked MoveTo request with target `+0x44/+0x48` and
`+0x4C/+0x50` = remote speed (§0.4), retargeted to the led position; snap with
`Entity::SetPosition` + `SetHeading` + `CharState::SetTransform` (§0.3); Teleport only on large
errors. On health change `Health::SetHealth(hc, v, true)`; on death `Agent::Kill(agent)`; respawn =
respawn the puppet.
