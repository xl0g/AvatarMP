# Remote players as native player characters (static analysis)

Same build and conventions as `coop.md` / `spawn.md` (`afop.exe` SHA-256 `98588da2…`, image base
`0x140000000`). Every pattern in §6 has exactly one hit in the code section of **both** `afop.exe` and
`afop_dump.exe` (`?` masks rel32 / RIP disp32). **[code]** = read in the decompiled/disassembled code,
**[inferred]** = deduced, not seen. Nothing here was run in game.

Goal: replace the NPC puppet (`navi_rainforest_hunter_male1`) by an agent built from the **`"player"`
template** on the in-process server, so that our client builds it as a *remote player* (0x8BD0
extension, player animation graph with jump/climb/crouch/ikran states).

## 0. Summary

- There is **no lower-level entry** than `CreatePlayerAgent` (`0x140CB70D0`): it has exactly one
  caller (`RServer_Client` enter-state-5 `0x14092B140`), and the player agent keeps a back-pointer to its
  `RServer_Client` that ~70 server functions follow (`*(*(agent+0xB48)+0x38)`). So a remote player
  needs **a second `RServer_Client`** object. The cleanest way is the game's own ctor (`0x1408ACE00`)
  fed with a `ClientCreateInfo` we build from the real client; it creates its own (unregistered)
  connection object. We then replay states 5 → 7 → 8 by calling the clear-text state functions.
- The created agent is kind 2 (`agent+0x514 = 2`, from create-info `+0x2C = 2`) **[code]**, so it
  replicates to our client as kind 2 and, because it is not bound to our connection, as a non-local
  agent → `0x143708460` builds the remote-player extension **[inferred, dispatcher is virtualized]**.
- Animation on the client: the player graph reads the **player anim-variable object** (0x4950 B,
  vtable `0x14633D270`), not the "gameplay variables" `gv`. `gv` is only a per-frame *copy* of the anim
  variables for scripts (`0x143E92EA0`, mapping in §3) **[code]**, which is why writing `gv` had no
  effect. Write the anim variables themselves, in a pre-hook of the per-agent anim update
  `0x1437D1930`, on the remote replica.
- Biggest risks: the fake client shares the real player's login/character blob (`conn+0x210`), and
  the closing path writes progress back into it; and unknown server code may send per-player
  messages through the fake client's connection (it is never connected, so they should be dropped).

## 1. Creating a player agent on the server thread

### 1.1 The game's own sequence (all [code])

`OfflineClientManager::Update` `0x1409E8F80` builds a `ClientCreateInfo` on the stack, `new(0x950)` +
`RServer_Client::ctor` `0x1408ACE00`, stores it at `mgr+0x10`, appends to `mgr+0x18`, and registers its
connection with `0x140E163E0(*(rs+0x1D0), client->conn)`. Then the client state machine does:

| State | Function | What it does with the client |
|---|---|---|
| enter 5 | `0x14092B140 CreateClientAgent(client)` | `world = 0x141D76260(*(client+0x88)->+0x48 /*rs*/, client+0x650)`; `factory = 0x14105F1F0(world)` (= `*(world+0x328)+0x30`); `agent = CreatePlayerAgent(factory, client, world+0xD8, *(conn+0x210)+0x3E0, client+0x348, client[0x48])`; `client+0xA0 = agent` (+ref); `0x140E3E210(rs+0x1D0 net, &agentGuid, conn)` (ownership); `0x1409BE410(rs+0x108, agent)`; `rs+0x3F0[agentGuid] = agent` (`0x1408CF680`); `0x1410DF4A0(*(agent+0x708), client+0x3C0, owner, client[0x49])` (load save); then loadout from the login data (`*(conn+0x210)` reflected fields `+0x3D0`, `+0x3E0→+0x2A8`). |
| update 5 | `0x1409EA620` | waits for the agent; → 7 (or 6 while `world+0x4A8` loads are pending) |
| enter 7 | `0x14092AA10 InitClientAgent(client)` | copies `client+0x358..+0x397` to `agent+0x558..+0x597`, `*(agent+0xB40)+0x34 = client+0x654`, `0x140914780(client, agent)`, `agent+0x9C8 = 1`, `0x1410E4E40(owner?, agent)` if `!client[0x49]`, movement comp `*(agent+0x388)` vfunc `+0x18` |
| update 7 | `0x1409E8990` | `AddClientAgentToWorld(client, client+0xA0, world)` → 8 |
| — | `0x1408FB510 AddClientAgentToWorld(client, agent, world)` | `*(agent+0xB40)+0x38` map entry {world GUID `world+0x5F0`, phase `world+0xD8`, 3}; **world vfunc `+0x08` (add entity)**; phase helper `0x14092B560(rs+0xE0, agent, …)`; queues net event `0x2A` "agent added"; `client+0x615 = 1`; `0x140D73620(agent, agent+0x94, heading, 6)` (placement); phase/stat bookkeeping with `client+0x654`, `+0x90`, `+0x613`, `+0x88`, `+0x3C0`, `+0x348`, `+0x600` |
| 8 | `0x1409EE870` | active; → 9 when `client+0x616` |

### 1.2 `CreatePlayerAgent` `0x140CB70D0` [code]

```cpp
// rcx factory = 0x14105F1F0(world) = *(world+0x328)+0x30 (the spawn manager's agent factory)
// rdx client, r8 int* phaseKey (= world+0xD8), r9 charDataPP (= *(conn+0x210)+0x3E0, it is dereferenced once)
// [rsp+0x20] profile (= client+0x348), [rsp+0x28] u8 isBot (0 → template "player", 1 → "server_bot")
void* CreatePlayerAgent(void* factory, RServer_Client* c, int* phaseKey, void** charData, void* profile, u8 isBot);
```

What it reads of the client: `c+0x90` (16-byte GUID → the agent's entity GUID, create-info `+0x08`),
`c+0xA8` (address of a 0x40-byte inline name buffer → create-info `+0x178`, copied into `agent+0x4E0`
by the agent ctor `0x140C54FC0`), `c+0x348` (via `0x140946750`, 16 B → `agent+0x548`), and it stores
`c` in the player component's link object (`0x1408B49E0`: `link+0x38 = client`, link vtable
`0x1458E7298`) — that object is what `*(agent+0xB48)` points to. It also reads the reflected
character data `*charData` (`+0x430` → sub-object: `+0x54`, `+0x5C`, `+0x70`, `+0xC8`, `+0xD0`, `+0xE0`),
and at the end (non-bot) `*(*(*(agent+0xB48)+0x38)+0x08)+0x210)+0x3E0` (login data through the
client). Other effects: `agent+0x688` = 0x11750 player component (`0x140C59DF0`, vtable `0x14597C130`),
`agent+0x6E0` = profile object (`0x1408B1710`), `agent+0x388` = 0x220 player movement component
(`0x140A26AA0`), vfuncs `+0x120`, `+0xC0`, `+0xC8` (init), `agent+0x514 = 2`.

### 1.3 Reads of the client after creation

- Any code that has only the agent reaches the client with `*(*(agent+0xB48)+0x38)`. Scanning for
  `mov r,[r+0xB48]` followed by `mov r,[r+0x38]` finds **69 functions**, almost all in
  `0x140C8C0D0…0x140D843A0` (server player-agent code: `0x140D0A280…0x140D0C890` is a block of ~25
  small accessors, plus `0x140D15700`, `0x140D161B0`, `0x140D17D00`, `0x140D691C0`, `0x140D6E8B0`,
  `0x140D7B440`, `0x140D843A0`, …). Most then read `client+0x08` (conn) → `+0x210` (login data) or the
  client's profile/region fields. They were not each traced. **Consequence: every field the real
  ctor fills must be valid** — hence the "real ctor + copied create-info" approach of §1.4 rather than
  a zero-filled fake.
- Fields read on the creation path (enter 5/7, AddClientAgentToWorld): `+0x08` conn (→`+0x210`),
  `+0x48` isBot, `+0x49` existing-phase-world, `+0x88` owner (WorldOwner; `→+0x48` RogueServer,
  `→+0x78`, `→+0xC0`), `+0x90` GUID, `+0xA0` agent, `+0xA8` name, `+0x348` profile, `+0x358..+0x398`
  region data, `+0x3C0` save data (0x240 B), `+0x600` string, `+0x613`, `+0x615`, `+0x650` phase key,
  `+0x654` assigned phase.
- Closing (`0x14092AE20`, enter 13) **writes the agent's progress back into `*(conn+0x210)+0x3E0`**
  (`0x140BF38D0`), then removes the agent (`0x140985440(rs+0xE0, agent, …)`, `0x1409BD0E0(client,
  agent)`). With a shared login blob this would overwrite the real player's data: do not run it.

### 1.4 `ClientCreateInfo` (input of `0x1408ACE00`) [code]

Built by `0x1409E8F80`; the ctor copies it field by field. Size ≥ 0x4F8, zero-fill it first (empty
engine strings are all-zero, inline). Fill it **from the real client** `R = *(mgr+0x10)`
(`mgr = *(WorldOwner+0x60)`, coop.md §1):

| CI off | Type | → client | Fill with |
|---|---|---|---|
| +0x000 | ptr | +0x88 owner | `*(R+0x88)` |
| +0x008 | u64[2] | +0x90 GUID | **a new unique GUID** (e.g. `{0x415641544152504D, remotePlayerId}`) |
| +0x018 | engine string (16 B, inline if byte 15 = 0) | +0xA8 name (char[0x40]) | the remote player's name (≤ 14 chars inline) |
| +0x028 | engine string | +0xE8 | empty |
| +0x038 | 16 B | +0x348 profile | `R+0x348` |
| +0x048 | 0x41 B | +0x358..+0x398 | `R+0x358..+0x398` |
| +0x08C | 16 B | +0x39C | `R+0x39C` |
| +0x09C | u8 | +0x612 | `R[0x612]` |
| +0x0A0 | struct | +0x218 (copy `0x141A1E020`) | zero (empty arrays) |
| +0x1D0 | save data 0x240 | +0x3C0 (copy ctor `0x1408AADB0(dst, src)`) | `0x1408AADB0(ci+0x1D0, R+0x3C0)` |
| +0x410 | engine string | +0x600 | empty |
| +0x420 | engine string | +0x128 | empty |
| +0x430 | u16 | +0x61A | `R+0x61A` |
| +0x432 / +0x434 / +0x438 / +0x43C | u8/u32/u32/u32 | +0x658/+0x65C/+0x660/+0x664 | same from R |
| +0x440 | 16 B | +0x640 | `R+0x640` |
| +0x450 / +0x451 | u8 / u8 | +0x8EA / **+0x48 isBot** | `R[0x8EA]` / **0** |
| +0x458..+0x4D7 | 0x80 B | +0x190..+0x20F | `R+0x190..` |
| +0x4D8 | u16 | +0x210 | `R+0x210` |
| +0x4E0 | engine string | +0x140 | empty |
| +0x4F0 | u8 | +0x618 | `R[0x618]` |

The ctor allocates its own 0x230 connection (`0x1408B40F0(conn, client, client+0x358, client+0x398,
client+0x348, 0, 300, 60, 600)`) at `client+0x08` and sets `client+0x80 = 1`. That connection is
**not** registered with the net manager unless we call `0x140E163E0` (we do not), and its login-data
pointer `conn+0x210` is null until we set it.

## 2. Replication to our client

- Kind: `agent+0x514` comes from create-info `+0x2C` in the agent base ctor `0x141AB7DE0`
  (`*(int*)(agent+0x514) = *(int*)(ci+0x2C)`) and `CreatePlayerAgent` sets `ci+0x2C = 2` **[code]**;
  the client's `0x143708460` takes the remote-player branch on `msg+0x268 == 2` and resolves the
  template by the name at `msg+300` (or id `msg+0x230`) in the same client template map
  `0x141D19970` the local player uses **[code]**. That the server copies `agent+0x514` / the template
  name into the create message is **[inferred]** (the writer is virtualized).
- Local vs remote: the local player goes through `0x14372DF40`, remote ones through `0x143708460`;
  both are called only from the virtualized dispatcher **[code]**. The server's
  `0x140E3E210(net, &guid, conn)` maps *connection → owned agent GUID* (`net+0x…` map, `0x140DDC830`)
  **[code]**; the dispatcher's choice is most likely "agent GUID == the GUID owned by this
  connection" **[inferred]**. Our agent is owned by the fake (unregistered) connection, or by none, so
  for our real connection it is not local → remote-player path. No peer id, group or party mapping is
  read on the client creation path (`0x143708460` only uses the message, the template map and the
  world) **[code, for that function]**.
- The replica's position follows the server agent like any NPC replica (the movement teleport we
  already use on the server works on any agent with `+0x388`; the player movement component is the
  0x220 class `0x140A26AA0`, check its vtable slot `+0xC8` in game).

## 3. What animates a remote player on the client

Pointers (client agent): `X = *(agent+0x1A8)`, anim variable set `S` with `S+0x08` = active variable
object; for kind 2 it is the **player variable object** (0x4950 B, ctor `0x143D4E080`, vtable
`0x14633D270`) **[code: `0x143D37900`/`0x143E6E690` pick 0x4950 when `agent+0x514 == 2`]**.
Values sit at `rec+0x1C` of each variable record (animation.md §1).

Per-agent anim update `0x1437D1930(this)` (`this+0x18` = agent, `this+0x590` = variable-set list)
**[code]**: for every graph instance it calls the instance's variable object `vfunc+0x40` (slot 8 =
`CopyFrom(main)` `0x143DA6D00`), `+0x28` (slot 5, push to graph, player `0x143E8CAB0`), `+0x20`; then
pushes the main object, then calls `UpdateGameplayVars(*(X+0xD8), agent, vars)` `0x143E92EA0`, which
**copies the anim variables into `gv`** (`gv = *(*(X+0xD8)+0x10)`, only for `agent+0x514 == 2`):

| gv (scripts) | ← player var value | | gv | ← var |
|---|---|---|---|---|
| AirType +0x98 | **+0x18D4** (int) | | TargetLocomotionType +0x13C | **+0x1B54** (int) |
| IsInJump +0xE2 | **+0x131C** (u8) | | TraversalType +0x15C | **+0x201C** (int) |
| JumpHeight +0xF0 | **+0x13FC** | | MantleHeaviness +0x160 | +0x1FBC |
| JumpCharge +0xEC | +0x13BC | | ChargedJumpCount +0xA0 | +0x141C |
| InAirTime +0xD0 | +0x1854 | | IsInAirBoost +0xE1 | +0x18B4 |
| IsForceLanding +0xE0 | +0x19D4 | | InLiftTraversal +0xD4 | +0x139C |
| MovementVector +0x118/+0x11C | +0x1694/+0x1698 | | PhysicalMovementVector +0x124.. | +0x173C.. |
| LastMovementSpeed +0x108 | +0x1814 | | LastMovementAngle +0x104 | +0x1834 |
| LookTurnVelocity +0x10C | +0x1644 | | IsInSprintFadeOut +0xE4 | +0x2884 |
| IsInPassiveSlide +0xE3 | +0x2944 | | PassiveSlideSpeed +0x120 | +0x29D4 |
| IsInStaticTurn +0xE5 / StaticTurnAngle +0x138 | +0x279C / +0x2804 | | IsZoomingIn +0xE7 | +0x137C |
| MountIsInAir +0x114 | +0x2F04 | | MountedHarvestActive +0x115 | +0x3524 |
| TimePlayerLanded +0x140 | +0x16DC | | IsCannedInteraction +0x1D4 | +0x2F9C |
| CanLandBanshee +0x9C | +0x3CAC | | MovablePlatformVelocity +0x234.. | +0x46E4.. |

So **writing `gv` cannot work** (overwritten from the vars every frame, and the graph never reads it)
**[code]**. On the local player the vars are written by the local-player controllers in the
0x103C0-byte local extension (e.g. jump controller `0x144258B30` sets `vars+0x131C = 1`, `0x1440FBA0A`
clears it, `0x1442DEFB0` copies its own state into it) **[code]**. The remote extension has none of
those controllers (its `Register` slot `0x143702050` only adds the shared components + three
remote-specific ones: `0x143D3E640` combat/hit message handlers, `0x143BCAFB0` weapon state/messages,
`0x143BCAD60`) **[code]**. Who sets a remote replica's vars from the network was **not found**:
the per-variable typed setters (e.g. IsInJump `0x143D2A110`, getter `0x143D10A90`) are referenced only
from the variable descriptor table (`0x143E2EBB1`), i.e. called indirectly by the generic
"set variable" path that the replicated `Blue.RemotePlayer.Animation.Variables` data uses
**[inferred]**. For our agent no client owns it, so nothing should ever send those values and they
stay at their defaults **[inferred]** — which leaves the field to us.

**Plan:** MinHook `0x1437D1930` (client/main thread). Before calling the original, if
`agent = *(this+0x18)` is one of our remote replicas (`*(agent+0x688)` vtable `0x14619A688`), take
`vars = *(*(this+0x590)+0x08)` (check `*(void**)vars == base+0x633D270`) and write the remote state:
`+0x131C` IsInJump, `+0x18D4` AirType, `+0x13FC` JumpHeight, `+0x201C` TraversalType (NotSet,
NotTraversing, StepUp, Kong, Catch, Climb → 0..5, candidate), `+0x1B54` TargetLocomotionType,
`+0x1694/+0x1698` MovementVector, `+0x1814` LastMovementSpeed, `+0x1854` InAirTime, … — i.e. on the
sender, read the same offsets from the **local player's** vars (`*(*(*(lp+0x1A8)…` via the same hook
with `this+0x18 == local player`) and replicate the raw values. Crouch is `*(int*)(X+0xF8)`
(player_state.md §1.2) on the character state, not an anim variable — mirror it into the replica's
`X+0xF8` too and look for the crouch variable by diffing the local player's vars while crouching.
Values at `rec+0x1C` only matter if the record's graph handle (`rec+0x18`) is bound; verify in game.

## 4. Client-only alternative (no server agent)

Calling `0x143708460(world?, msg, ctx)` with a fabricated create message would build a remote-player
replica without a server agent, but: the message is ~0x9A0 B (fields used include `+0x18/+0x28`
transform, `+0x128`, `+0x230` template id, `+0x240`, `+0x250/+0x254`, `+0x260`, `+0x268` kind,
`+300` template name, `+0x280..+0x290`, `+0x298` agent info, `+0x2A8`, `+0x2B8` list, `+0x2F0`,
`+0x2F8` transform, `+0x40C`, `+0x44C..+0x4B0`, `+0x4E0`, `+0x4E8`, `+0x558`, `+0x918`, `+0x980`,
`+0x998`), the replication tables that the virtualized dispatcher fills after the call would be
missing (no server GUID → no updates, unknown lifetime), and the replica would not exist for the
server (collisions, AI, combat). A second *local* player (`0x14372DF40`, 0x103C0 local extension)
would take input/camera. Not recommended before §5 has been tried.

## 5. Recipe to try first

Server thread (inside our `WorldOwner::Tick` hook, after the original), once per remote player:

```cpp
// 0. Real objects
uintptr_t owner = worldOwner;                         // hook arg
uintptr_t rs    = *(uintptr_t*)(owner + 0x48);
uintptr_t mgr   = *(uintptr_t*)(owner + 0x60);        // vtable must be base+0x58E2468 (check!)
uintptr_t R     = *(uintptr_t*)(mgr + 0x10);          // real RServer_Client, *(u32*)(R+0x80) == 8
uintptr_t Rconn = *(uintptr_t*)(R + 0x08);

// 1. ClientCreateInfo (§1.4), zeroed, 0x600 bytes to be safe
uint8_t ci[0x600] = {}; fill as in §1.4; Copy save: CopySave(ci + 0x1D0, R + 0x3C0);   // 0x1408AADB0

// 2. The fake client
void* fc = GameNew(0x950);                             // operator new 0x14007C270 (as the game)
ClientCtor(fc, ci);                                    // 0x1408ACE00
SaveDtor(ci + 0x1D0);                                  // 0x143107CB0, as 0x1409E8F80 does
uintptr_t fconn = *(uintptr_t*)(fc + 0x08);
*(uintptr_t*)(fconn + 0x210) = *(uintptr_t*)(Rconn + 0x210);   // share the login/character blob (read-only use)
*(u8*)(fc + 0x49)   = *(u8*)(R + 0x49);
*(int*)(fc + 0x650) = *(int*)(R + 0x650);
*(int*)(fc + 0x654) = *(int*)(R + 0x654);
// do NOT: 0x140E163E0 (register conn), append to mgr+0x18, set mgr+0x10

// 3. States 5 → 7 → 8, exactly the game's functions
CreateClientAgent(fc);                                 // 0x14092B140 (creates agent, fc+0xA0)
uintptr_t agent = *(uintptr_t*)(fc + 0xA0);            // null → stop, log
InitClientAgent(fc);                                   // 0x14092AA10
uintptr_t world = GetWorldForPhase(rs, (int*)(fc + 0x650));   // 0x141D76260
AddClientAgentToWorld(fc, agent, world);               // 0x1408FB510
*(int*)(fc + 0x80) = 8;                                // "active", like the real one

// 4. Every tick: place it like the puppets (movement comp *(agent+0x388) vfunc +0xC8), or
//    0x140D73620(agent, pos, heading, 6). Never run the closing states on it.
```

If step 3 crashes in `CreateClientAgent`, replace it by the manual path: `factory = 0x14105F1F0(world)`;
`agent = 0x140CB70D0(factory, fc, (int*)(world+0xD8), (void**)(*(fconn+0x210)+0x3E0), fc+0x348, 0)`;
`fc+0xA0 = agent` (`lock inc [agent+8]`); `0x1410DF4A0(*(agent+0x708), fc+0x3C0, owner, fc[0x49])`;
skip `0x140E3E210`, `0x1409BE410` and the `rs+0x3F0` insert; then steps 3b/3c.

Client thread: hook `0x1437D1930` (§3) and write the player vars of the replica.

**First in-game test** (log only, no animation work yet): F9 runs steps 0–3 once, 3 m in front of the
player. Log: `R`, `*(R+0x80)`, `fc`, `fconn`, `agent`, `*(int*)(agent+0x514)` (expect 2),
`*(agent+0xB48)+0x38 == fc`, agent position. On the client hook `0x143708460` (pre) and `0x14372DF40`
and log `msg+0x268`, the name at `msg+300`, and the result's `*(agent+0x688)` vtable — expect one
`0x143708460` call with kind 2 / `"player"` and vtable `base+0x619A688`. Then look at it: does a
second Jake/Na'vi player character stand there (customized like the local player, since it loads
the same save)? Back up the save before the test (§7).

## 6. Addresses and patterns (unique in both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `CreatePlayerAgent` | `0x140CB70D0` | `48 8B C4 48 89 58 18 48 89 50 10 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 38` |
| `CreateClientAgent` (enter 5) | `0x14092B140` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 88` |
| `InitClientAgent` (enter 7) | `0x14092AA10` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC F0 00 00 00 48` |
| `AddClientAgentToWorld` | `0x1408FB510` | `48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B 9A` |
| State 7 update (calls the above) | `0x1409E8990` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 81 88 00` |
| `RServer_Client` ctor | `0x1408ACE00` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 81 EC 60` |
| Client connection ctor | `0x1408B40F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00 45` |
| `World::GetAgentFactory` (`*(w+0x328)+0x30`) | `0x14105F1F0` | `48 8B 81 28 03 00 00 48 83` |
| `GetWorldForPhase(rs, int*)` | `0x141D76260` | `48 83 EC 28 48 8B 41 38 48 83` |
| `PlacePlayerAgent(agent, pos, heading, reason)` | `0x140D73620` | `48 8B 89 C8 0B 00 00 E9` |
| `SetConnectionOwner(net, guid*, conn)` (skip) | `0x140E3E210` | `40 53 48 83 EC 20 48 8B DA 4C 89` |
| register agent (`rs+0x108`) | `0x1409BE410` | `48 8B C4 55 53 41 56 48 8B EC 48 83 EC 60` |
| load save into agent | `0x1410DF4A0` | `48 89 5C 24 08 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 70` |
| player component ctor | `0x140C59DF0` | `48 89 5C 24 18 48 89 54 24 10 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 20 49 8B D8` |
| client per-agent anim update (hook, pre) | `0x1437D1930` | `4C 8B DC 53 48 83 EC 50 48 8B 81` |
| `UpdateGameplayVars(holder, agent, vars)` | `0x143E92EA0` | `40 57 48 83 EC 20 41 8B 80` |
| client remote-player create | `0x143708460` | coop.md §3 |
| save-data copy ctor / dtor | `0x1408AADB0` / `0x143107CB0` | not checked (call by address after checking the ctor pattern) |
| `operator new` | `0x14007C270` | server_world.cpp (`gOperatorNew`) |

Data: player var vtable `0x14633D270`, NPC var vtable `0x14633CB88`, remote extension vtable
`0x14619A688`, local `0x14619A6B0`, NPC `0x14619A6D8`, client-link vtable `0x1458E7298`.

## 7. Risks

1. **Shared login blob.** `fconn+0x210` points at the real player's character/login data. Reads are
   fine; any write (closing path `0x14092AE20` → `0x140BF38D0`, possibly save/progression code that
   walks agent → client → conn) would put the fake's state into the real save. Back up the save; never
   close the fake client; at session end the world frees the agent — watch for crashes there.
2. **Unknown per-client server code** (69 functions use agent → client). Some may send messages
   through `fconn` (unconnected: expected to drop) or expect the client in `mgr+0x18` (it is not).
3. **Ownership / isLocal** is inferred; if the client builds it as local (second local extension),
   skip `CreateClientAgent` and use the manual path without `0x140E3E210`.
4. **Template "player" appearance** comes from the save/login data → it will look like the local
   player. Changing the look needs the customization data (separate topic).
5. **Animation feed**: if something does write the replica's vars each frame (not found), our pre-hook
   writes are overwritten before the push; then move the writes to a post-hook of `CopyFrom`
   `0x143DA6D00` / pre-hook of the player `Push` `0x143E8CAB0` (vtable `0x14633D298`).
