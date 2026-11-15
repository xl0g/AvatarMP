# Driving an NPC puppet's locomotion animation (static analysis)

Same build and conventions as `player.md` / `player_state.md` (`afop.exe` SHA-256 `98588da2…`,
image base `0x140000000`). Every pattern below has exactly one hit in the code section (`.xpdata`)
of **both** `afop.exe` and `afop_dump.exe` (`tools/re/sigmaker.py`). Patterns marked *(rel)* end in
raw call-displacement bytes (unique now, fragile across builds). Names are ours. Nothing was run in
game.

Context: the puppet is placed every tick on the server (teleport, no move request), so it slides in
its idle pose. Goal: make the client animation graph play walk/run/sprint/stop/turn ourselves.

---

## 1. Where the NPC animation-graph variables live (high confidence)

```
X     = *(agent + 0x1A8)          // anim/character object (getter 0x14377A3A0 = mov rax,[rcx+1A8h])
A     = *(X + 0x508)              // "anim variable set" manager, 0x1F0 B, ctor 0x143D37900
A+0x00  agent
A+0x08  active variable object (what the graph reads)
A+0x10  player variable object (0x4950 B, ctor 0x143D4E080)  – only if agent+0x514 == 2
A+0x18  NPC variable object    (0x2B90 B, ctor 0x143D457D0, vtable 0x14633CB88) – otherwise
vars  = *(A + 0x18)               // NPC: same pointer as *(A+0x08)
```

Evidence: `0x143D37900` allocates 0x4950 (player) or 0x2B90 (NPC) by `*(agent+0x514)==2` and stores
them at `+0x10/+0x18` (`+0x08` = the chosen one); its caller `0x143D3B090` (ctor of the `X` class,
vtable `0x14633B118`) stores it at `X+0x508`. `GraphFindVariableOwner` `0x143E82710` resolves a
graph to `*(*(*(entity+0x1A8))+0x508)+0x08` the same way. (`*(X+0xD8)+0x10`, the "player
gameplay variables" of `player_state.md`, is a different object.)

### Variable record layout

Every variable is a small record inside `vars`: name (SSO string) at `rec+0x08`, **graph handle
(u32, 0xFFFFFFFF = not in this graph) at `rec+0x18`, value at `rec+0x1C`** (float / int / u8 /
float[3] for vectors). Graph names come from the binder `0x143E25ED0` (vtable slot 3), descriptions
from the debug registration `0x143DF3120` (slot 9).

### Locomotion-related variables (value offsets inside `vars`)

| Graph name | Value off | Type | Description string / notes |
|---|---|---|---|
| SpeedMode | +0x24 | int (mode) | base class; values unknown |
| MotionType | +0x4C | int (mode) | base class; values unknown |
| FlyingState | +0x74 | int (mode) | base class |
| Acceleration | +0xEC | float | written every frame by the client (§2) |
| MovementSpeed | +0x2F4 | float m/s | written every frame by the client (§2) |
| RateOfTurn | +0x314 | float deg/s | written every frame by the client |
| **NPC Speed** (Mode_NPCSpeed) | **+0x1154** | int (mode) | candidate enum `Invalid/NotSet=0, Idle=1, Walk=2, Run=3, Sprint=4` (strings `Invalid, Idle, Walk, Run, Sprint` exist; a mount-rider routine `0x143AEABF0` writes 3 when its carrier moves, 0 when not) |
| NPC Style / NPC Position / NPC AimDirection / NPC Weapon | +0x117C / +0x112C / +0x1104 / +0x11A4 | int (modes) | Weapon written each frame (§2); the others only through anim commands |
| AnimCommandID | +0x16A4 | int | "Counts up by 1 for each executed anim command…" |
| EntrySpeed | +0x2314 | float | "entry speed for some actions like stops, jumps" |
| ExitSpeed | +0x2334 | float | "exit speed for some actions like starts" |
| **IdealSpeed** | **+0x2354** | float | "The NPC locomotion ideal speed" |
| AnimationDuration | +0x2374 | float | |
| TimeToAnimDrivenMovement | +0x2394 | float | "0 when anim driven, FLT_MAX when n/a"; written each frame from the client path follower |
| Displacement / DisplacementAngle | +0x23B4 / +0x23D4 | float | |
| **MovementDirection** | **+0x282C** | float[3] | world space, normalized (Y is up) |
| MovementDirectionLookAhead | +0x2854 | float[3] | |
| **FacingDirection** | **+0x287C** | float[3] | `(sin h, 0, cos h)`, "XZ, no value on Y" |
| TargetDirection | +0x28A4 | float[3] | |
| **AngularSpeed** | **+0x28CC** | float deg/s | heading angular speed |
| IsGrounded | +0x28EC | u8 | |
| NPCIsCrouching | +0x292C | u8 | |
| StrafeAngle / CanStrafe | +0x267C / +0x263C | float / u8 | |
| PathDuration | +0x2AF4 | float | |

The full name→offset list (≈300 variables) is in `0x143E25ED0` and `0x143E21710` (base class); decompile
them if a value you need is missing.

## 2. Who writes them

### 2.1 How the graph reads them: pulled live through callbacks (medium-high confidence)

The binder registers a `{setter, getter}` pair per handle in a table at `vars+0x10D8`
(e.g. IdealSpeed: setter `0x143D228D0` writes `vars+0x2354`, getter `0x143D0D910` reads it). The
anim system's variable-owner interface (vtable entries `0x146381DE0` = `SetVariable`
`0x143E7B250`, `0x146381DE8` = `GetVariable` `0x143E127C0`) looks up the owner `vars` with
`0x143E82710` and calls these callbacks; only when no owner is found does it use the graph's own
slot array (`graph+0x90/+0x98`). So **a value written into `vars` is what the graph sees next time it
evaluates**. (`vars` vtable slot 5 `0x143E8AAF0` also bulk-copies values into the graph slot array;
it is called on setup, its per-frame caller was not found.)

### 2.2 Per-frame client writers (high confidence on what they write)

`ClientNPCController::Update(P)` = `0x143AEA670` (vtable `0x1462952B8` slot 15, entry `0x146295330`;
class size 0xA60; `L = P+0x5A0`, `*(L) = agent`, `*(L+0x28) = A`). It calls
`NPCLocoVars::Update(L)` `0x143B987F0`, which every frame writes into `vars`:

- `MovementSpeed +0x2F4` = `*(float*)(L+0x268)` while the client path follower is active
  (`*(int*)(L+0x38) != 0`), else `*(float*)(*(agent+0x1A0)+0x18)`, the **measured speed** that
  `Agent::PostUpdate` `0x141E1BE80` computes every frame as `|agent+0x94 − agent+0x1C0| / dt`
  (0 when `*(*(agent+0x788)+0xA4) == 2`);
- `MovementDirection +0x282C` = normalized `*(L[2]+0xA4)` (char-state velocity, candidate),
  `FacingDirection +0x287C` from the char-state heading, `TargetDirection +0x28A4`,
  `AngularSpeed +0x28CC = *(float*)(L+0x26C) * 57.29578`, `RateOfTurn +0x314`, `Acceleration +0xEC`,
  look-ahead `+0x2854`, `StrafeAngle +0x267C`;
- then `P` writes `NPC Weapon +0x11A4`, `TimeToAnimDrivenMovement +0x2394` (from the client path
  follower `L+0x30`, `0x1415A1750`), distances to the player, ground alignment (`0x143B85750`).

**Not written by any per-frame code** (only disp references are the setter/getter callbacks,
copy/clone `0x143DA5F00`, init `0x143E1F5F0` and the push): `IdealSpeed`, `EntrySpeed`, `ExitSpeed`,
`NPC Speed/Style/Position`, `Displacement*`, `AnimationDuration`. They are set through
`SetVariable` by **anim commands** – i.e. the server-side move request's motion plan, replicated to
the client (the client NPC also runs its own path follower copy `L+0x30` fed by replication).
That is why the puppet idles with no move request: no anim command ever switches the NPC graph to
locomotion. Values we write into these fields stay until the next anim command for that NPC.

### 2.3 Server side

The server agent has no anim-variable object of its own in this path (the factory runs on the
client `X` class); the server influences the client graph only through replicated movement
(position → measured `MovementSpeed`) and anim commands from move requests. Writing the
server agent's gameplay variables is therefore not expected to animate the client NPC
(low-medium confidence; the anim-command replication is virtualized and was not traced).

## 3. Functions and patterns

| Function | VA | Pattern |
|---|---|---|
| `ClientNPCController::Update(P)` (hook point, post) | `0x143AEA670` | `48 8B C4 53 56 48 81 EC 98 00 00 00 8B` |
| `NPCLocoVars::Update(L)` (per-frame writer) | `0x143B987F0` | `48 8B C4 55 57 48 8D 68 98 48 81 EC 58 01 00 00 83` |
| `Agent::PostUpdate(agent)` (measured speed → `*(agent+0x1A0)+0x18`) | `0x141E1BE80` | `48 83 EC 38 48 89 5C 24 40 48 8B D9 48 8B 89` |
| `AnimVarOwner::GetVariable(owner, out, graph, &handle, …)` | `0x143E127C0` | `48 89 5C 24 08 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 80` |
| `AnimVarOwner::SetVariable(owner, graph, &handle, &value)` | `0x143E7B250` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 49 8B F1 49 8B D8` |
| `NPCVars::Push(vars, graph)` (slot 5) | `0x143E8AAF0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F2 48 8B F9 E8 16 EB` *(rel)* |
| `BaseVars::Push` | `0x143E89620` | `48 89 74 24 10 57 48 83 EC 20 8B 41 20 48 8B F2 48 89` |
| `NPCVars::Bind(vars, graph)` (slot 3, names) | `0x143E25ED0` | `48 89 5C 24 10 55 56 57 48 8D 6C 24 E0` |
| `AnimVarSet::AnimVarSet(A, agent)` | `0x143D37900` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 FF 48 89 11` |
| IdealSpeed setter callback | `0x143D228D0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 6B 7F` *(rel)* |

Data: NPC vars vtable `0x14633CB88` (slot 5 at `0x14633CBB0`), client NPC controller vtable
`0x1462952B8`, debug registration `0x143DF3120`.

## 4. In-game checks (cheapest first)

1. For any NPC replica on the client: `vars = *(*(*(agent+0x1A8)+0x508)+0x18)`; check
   `*(void**)vars == 0x14633CB88` and `*(u32*)(vars+0x2350) != 0xFFFFFFFF` (IdealSpeed is bound).
2. **Diff a real walk against our puppet.** Spawn a second NPC driven by a plain move request
   (locomotion.md, which already walked/ran in game) and log, once per second, for both NPCs:
   `+0x24, +0x4C, +0x1154, +0x117C, +0x112C, +0x16A4, +0x2314, +0x2334, +0x2354, +0x2394, +0x2F4,
   +0x282C..34, +0x287C..84, +0x28CC, +0x28EC`. The fields that change when the real NPC starts
   walking / running / sprinting / stopping are the ones to drive; this also pins the
   `NPC Speed` enum values.
3. On the puppet, write `+0x1154 = 2` and `+0x2354 = 1.5` once: it should start walking in place.
   Then `3`/`4.5`, `4`/`7`.
4. Log the thread id in the `0x143AEA670` hook against the `RClient_Module::Update` hook.

## 5. Recommended approach

**Server thread (per tick, unchanged):** keep the position path that worked (teleport / or
`Entity::SetPosition` + `SetHeading` + `CharState::SetTransform`, `player_state.md` §0.2) with **no
move request**, so the client replica moves exactly. Keep the NPC's action controller locked
(`locomotion.md`: a locked action with `+0x37 = 1`) or its BT stopped so it starts no idle-break /
ambient actions – those are server actions that would send anim commands.

**Client thread, on every client, every frame:** MinHook `0x143AEA670` and, after calling the
original, for each puppet agent (`agent = *(P+0x5A0)`; match it against our puppet table by entity
pointer or replication id):

```cpp
char* X = *(char**)(agent + 0x1A8);  if (!X) return;
char* A = *(char**)(X + 0x508);      if (!A) return;
char* v = *(char**)(A + 0x18);       if (!v || *(void**)v != (void*)0x14633CB88) return;

// s = horizontal speed (m/s), dir = unit world velocity (Y up), h = heading (rad), w = yaw rate (rad/s)
int mode = s < 0.3f ? 1 : s < 2.2f ? 2 : s < 5.0f ? 3 : 4;      // Idle/Walk/Run/Sprint (candidate, pin with check 2)
*(int*)  (v + 0x1154) = mode;                                    // NPC Speed
*(float*)(v + 0x2354) = s;                                       // IdealSpeed
*(float*)(v + 0x2314) = s;                                       // EntrySpeed (stops)
*(float*)(v + 0x2334) = s;                                       // ExitSpeed (starts)
*(float*)(v + 0x2F4)  = s;                                       // MovementSpeed (else measured from the replica)
float* md = (float*)(v + 0x282C); md[0] = dir.x; md[1] = 0; md[2] = dir.z;   // MovementDirection
float* la = (float*)(v + 0x2854); la[0] = dir.x; la[1] = 0; la[2] = dir.z;   // LookAhead
float* fd = (float*)(v + 0x287C); fd[0] = sinf(h); fd[1] = 0; fd[2] = cosf(h); // FacingDirection
*(float*)(v + 0x28CC) = w * 57.29578f;                           // AngularSpeed (deg/s)
*(float*)(v + 0x314)  = w * 57.29578f;                           // RateOfTurn
*(float*)(v + 0x2394) = FLT_MAX;                                 // TimeToAnimDrivenMovement: n/a
*(uint8_t*)(v + 0x28EC) = 1;                                     // IsGrounded
```

Feed `s`, `dir`, `h`, `w` from the remote player's replicated state (our own netcode, the same
values the server uses to place the puppet), smoothed over ~0.1–0.2 s so the mode does not flicker;
add the extra fields that check 2 shows change during a real walk (likely `SpeedMode +0x24` /
`MotionType +0x4C`). Writes into the not-per-frame fields (IdealSpeed, Entry/Exit, NPC Speed) would
survive even from our plain client frame hook; the per-frame ones (MovementSpeed, directions,
angular speed) must be written after `0x143AEA670` or they are recomputed from the replica.

Confidence: high on where the variables are and who writes them; medium that the graph reads
`vars` live (callback path); **unproven that variables alone switch the NPC graph into
locomotion** – the start/stop transitions may also need an anim command. If check 3 shows no
reaction, fall back to: keep a server move request only for the anim commands, and on the client
hook keep overriding these values while the server snaps the position (the fighting seen before was
the server agent's own locomotion moving it; the client graph would still play the commanded gait).
