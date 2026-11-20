# Guest disconnect: how the game removes a co-op client, and how to remove a clone the same way

Static analysis of `afop_dump.exe` (image base `0x140000000`), same build as `fake_client_v2.md`.
**[code]** = read in decompiled or disassembled code. **[inferred]** = deduced, not read. Nothing
here was run in game. Names: `fc` our fake `RServer_Client`, `R` the real one (`mgr+0x10`), `pc =
*(client+0x08)` the client's persistence component (the "connection", `session_isolation.md`),
`rs = *(*(client+0x88)+0x48)` the RogueServer, `X = *(rs+0xE0)` the phase helper, `agent =
*(client+0xA0)`.

## 0. Summary

- The game has **one removal path** for a server client: its state machine `12 → 13 → 14 → 15 → 16
  → 17`, driven by `OfflineClientManager::Update` `0x1409E8F80` for `mgr+0x10` only [code]. The
  agent is taken out in **enter 13** `0x14092AE20`. The client is unregistered and freed only in
  **state 17**, **at least 4 ticks later**: `0x140F314D0(*(rs+0x1D0), pc)` (NetManager
  RemoveConnection, the inverse of `0x140E163E0`), then `0x1408C2950(client)` (dtor body, which
  also frees `pc` and its login data), then `operator delete 0x14007C2A0(client)` [code].
- Every step that matters is safe for `fc`: enter 13 does not write progress back when `pc` is
  parked at 0xC (`IsLoaded(pc)` = states 4..9 only) [code]. RemoveConnection only erases the
  0x28-byte map entry [code]. The dtor frees `pc`, and `pc` **owns** the login data at
  `pc+0x210` (`0x140FDD250`: dtor + `delete(L, 0x418)`) [code]. So a clone that fell back to
  **sharing the real player's `L`** would free the real player's character data. Restore its own
  `L`, or null `pc+0x210`, before the dtor.
- The steps tied to the real transport (manager pipe, `mgr+0x10/+0x20`, closing counter
  `rs+0x14B8`, final-save request `pc+0x10`) do nothing useful for `fc`. Do not run them.
- What the remaining clients get: nothing is sent by name. The world removal takes the agent out of
  the global cell, and the next relevance pass puts its GUID in each client's left set
  (`0x140968630` → `client+0x920`). The next flush sends the normal destroy event, so our client
  destroys the replica as for any NPC that leaves [code for each piece, chain inferred]. Enter 13
  also queues net event `0x2C` "agent removed" (counterpart of `0x2A` "agent added") and dismounts
  the agent if it rides [code].
- **Recommended:** tick N: client-side forget, then `*(fc+0x80) = 13; 0x14092AE20(fc)`. Keep
  draining `fc`. When the clone's GUID is gone from `rs+0x3F0` (processed by `RogueServer::Update`)
  and ≥ 1 s has passed: RemoveConnection, then the dtor, then delete. Never reuse a clone GUID/index.

## 1. The native path

### 1.1 Trigger and state machine [code]

Enter table `0x1458E2C50`, update table `0x1458E2CE0` (index = state):

| state | enter | update (→ next) |
|---|---|---|
| 9 | `0x14092B520` (nothing) | `0x1409EB920` → 10 once the world is loaded |
| 10 | `0x14092B2A0` (pushes the agent handle into `world+0x428 → +0x8D20`, sends an event) | `0x1409EAD90` → 11 when `client+0x617` |
| 11 (in game) | `0x14092B510` (nothing) | `0x1409EB910` → 11 |
| **12** | **`0x14092B530`** party leave (below) | `0x1409EC730`: stay 12 while (`+0x613` and no world for `+0x650`) or (agent alive and `profile->vf[+0x28]()`), else → 13 |
| **13** | **`0x14092AE20`** remove the agent (§1.2) | `0x1409EA5C0` → 14 |
| 14 | `0x14092B100`: release `client+0x10` (the object enter 3 made), and if `*pc != 0xC`: `pc+0x10 = 1` (final save request) | `0x1409EA5F0` → 15 when `*pc == 0xC` |
| 15 | `0x14092B0F0` (nothing); the manager calls pipe `vf+0x28` every tick | `0x1409EA5D0` → 16 when `client+0x738` |
| 16 | `0x14092AE00`: `*(int*)(rs+0x14B8) += 1` | `0x1409EA5B0` → 17 |
| 17 | – | the manager deletes the client (§1.4) |

How a client gets to 12 (in `0x1409E8F80`, for `mgr+0x10`):

- a "disconnect" message (id `*(u16*)0x148DCB088`) sets **`client+0x610 = 1`** (closing);
- the next drain `0x1409D2250` then sees `+0x610`, sets **`+0x739 = 1`**, the reason string `+0x740`
  and `+0x4A = 0`, and drains nothing;
- also `pc+0x80` (connection closed) sets `+0x739` and copies the reason from `pc+0x88`;
- if `+0x739` and the state is not 12..17: `state = 12` and **enter 12 is called directly**
  (`0x14092B530`), then the update/enter tables run as usual;
- when the pipe reports closed (vf `+0x38`): `+0x739 = 1`, `+0x738 = 1` (lets 15 → 16).

Profile `vf+0x28` (profile = `*(agent+0x6E0)`, vtable `0x1458DCCB0`, slot `0x140967350`) is
`*(*(profile+0x58)+8) > 0`, a pending count [code]. Its meaning is not known **[inferred: pending
profile operations]**. Health state `0x141D2FEF0(agent, &out)`: 0 alive, 1 downed, 2 dead (from
`*(agent+0x6F0)` `+0x78/+0x130` and `+0x118/+0x13C`) [code].

### 1.2 Enter 12 `0x14092B530(client)`: party leave [code]

If `agent`: builds a 0x98-byte record `{u8 join = 0, u8 0, agent GUID, group id = client+0x3AC,
…, kind 7}` and appends it under the benaphore `{R108+0x58, +0x60}` to `R108+0x48`, where `R108 =
*(rs+0x108)` (the object `CreateClientAgent` handed the agent to with `0x1409BE410`). The
synchronous form of the same handler is `0x140984250` (join → `0x140999860`; leave → looks the
group up by id `0x140949C80` and re-files the other members with kind 7 through `0x1409BE0E0`).
For `fc` the group id `+0x3AC` is the empty id the ctor made (`0x1418DF6C0`), so the lookup fails
and nothing happens **[inferred]**. Optional; skip it.

### 1.3 Enter 13 `0x14092AE20(client)`: the agent removal [code]

```
X = *(rs+0xE0)
if agent && health == downed: TLS[+0x18] = agent->vf[0x108]() /*world*/; *(agent+0x6F0)->vf[0x80](hc, 0) /*kill*/; TLS[+0x18] = 0
if client+0x613: 0x140977CF0(X, client+0x650, client+0x90, -1, tag); client+0x613 = 0        // phase hold count
if !client+0x615 && client+0x654 != -2: 0x1409BF1D0(X, &client+0x654, client+0x90, …)        // never added to a world
if agent:
    C = *(*(*(*(agent+0xB48)+0x38)+8)+0x210)+0x3E0         // 0x140CEFF40(agent): the client's current character
    C.field(+0x328).field(+0x50) = client+0x4A             // one byte
    if pc && IsLoaded(pc) /*0x140967430: *pc in 4..9*/ && agent+0x780:
        0x140BF38D0(agent+0x780, C)                        // progress write-back: SKIPPED for pc parked at 0xC
    if 0x141DAB8A0(*(agent+0x6A8)) /*tp busy*/: agent->vf[0x180]()  // finish a pending respawn
    if !client+0x4A: C.field(+0x328).field(+0x4C) = 16 B at profile->vf[0x40]()+0x158; 0x140B97680(*(agent+0x388))
    else:            same field = zero GUID
    0x140985440(X, agent, client+0x4A)     // phase membership out (below)
    0x1409BD0E0(client, agent)             // world out (below)
    client+0xA0 = 0; release(agent)        // 0x143261190, the client's reference
```

`0x140985440(X, agent, flag)`: for the entries of `*(agent+0xB40)+0x38` (type 2 → `0x1409BF520`, type
1 → `0x1409BEEA0`; `AddClientAgentToWorld` writes type 3, so nothing); removes the agent from
`X+0x3F0` (32-byte entries, `+8` agent) and its GUID from `X+0x50` (0x38-byte entries); for every
phase in `*(agent+0xB40)+0x10` calls `0x1409377A0(X, agent, phase, …)` (world/phase lists out:
`0x1409F4140`, `0x1409F3FC0`, `0x1410E3220`, phase-release check `0x1409BF1D0`, agent `vf+0x128`,
`0x140983F50`); then `0x1410E3AD0(*(X+0x18), agent)` (the agent's per-phase spawn references). This
is the inverse of the two `0x14092B560` calls in `AddClientAgentToWorld`.

`0x1409BD0E0(client, agent)`:

```
log; push the agent's handle (agent+0x28, +1 ref) into owner+0x18   // owner = client+0x88 (0x1408FA640, append)
if client+0x615 (added to a world — our case):
    world = agent->vf[0x108](); Q = *(world+0xC0)              // 0x14107B7E0
    0x14098EF00(Q, &handle, 1)    // net event 0x2C (vtable 0x1458E4E60), counterpart of 0x2A in AddClientAgentToWorld
    0x140D28BF0(agent)            // if agent+0x278 (riding link): dismount, 0x140AD4F00(mount, rider)
    0x14104B170(world, agent, 0)  // *(world+0x108)->vf[0x10](obj, agent, 1): the world removes the entity
else:
    (event 0x2C to a group member's world) and 0x1409BF4A0(client, agent): erase rs+0x3F0[GUID]
    (0x1409BC6A0) and the GUID from *(rs+0x118) +0x28 / +0x18
```

For an agent that was in a world, `rs+0x3F0[GUID]` and the phase member sets are cleaned up one step
later. The player agent's vtable `0x145975C20` slot `+0xC8` is `0x140D26EB0`, which for kind 2 calls
`0x1410E3310(world, agent)` and `0x140983DF0(*(world+0xD0), agent)`. That second call pushes the GUID
into `rs+0x408` under the lock `rs+0x418`. `RogueServer::Update` `0x1409EF0A0` runs **after** the
world ticks of that update, and for each GUID in `rs+0x408` it erases `rs+0x3F0[GUID]`
(`0x1409BC6A0`) and `*(rs+0x118)` `+0x28` / `+0x18`, then rebuilds the phase member lists
(`0x140938960`, `0x140938710`) [code]. That slot `+0xC8` is what the world calls on removal is
**[inferred]**. Trace T3 checks it.

### 1.4 State 17: unregister and free [code]

In `0x1409E8F80`, once the state is 17:

```
0x140F314D0(*(rs+0x1D0) /*net*/, pc)   // → 0x140F2E450(map, &pc): erase the entry keyed by pc, delete it (0x28 B); returns 1
mgr+0x20 = 0                           // the manager's client list (not ours)
0x1408C2950(client)                    // dtor body
0x14007C2A0(client)                    // operator delete (the sibling of operator new 0x14007C270)
mgr+0x10 = 0; pipe->vf[0x30](); mgr+0x45D8 = 0
```

`0x140F314D0` is RemoveConnection, the inverse of `0x140E163E0` (AddConnection, which `new(0x28)`s
`{GUID, pc, -2, …}`). `0x140E3E210` (ownership, from `CreateClientAgent`) only writes the owned agent
GUID into that same entry, so erasing the entry undoes both [code].

Dtor body `0x1408C2950(client)` [code]: releases the incoming event queues `+0x708/+0x718`;
`*(client+0x10)+0x10 = 0`; **`0x1408EBDF0(pc, 1)`** (pc dtor + `delete(pc, 0x230)`, which runs
`0x140FDD250(pc+0x210)`: `if (L) { 0x140FDD2A0(L); delete(L, 0x418) }; release(pc+0x218)`); frees
`client+0x78`, `+0x938`, `+0x920`, `+0x910`, benaphores `+0x900/+0x8F0/+0x620`, log `+0x7D0`, reason
`+0x740`, `+0x718`, the packet list `+0x668` (all blocks released), the GUID dictionary `+0x630`,
strings `+0x600/+0x128/+0x140`, save data `+0x3C0` (`0x143107CB0`), `+0x3AC`, `+0x218`; releases
`+0xA0` if still set and `+0x10`. It does not free the client memory itself.

### 1.5 Threads and timing

Everything above runs inside `OfflineClientManager::Update`, i.e. inside the server objects' update
called from `WorldOwner::Tick` `0x141153B20` (server thread, TLS realm 3) [code for the call chain
up to the manager; that our hook after the original sits between two ticks is inferred, as in
`fake_client_v2.md`]. Natively the `RServer_Client` object lives on for **at least four ticks after
enter 13** (13→14→15→16→17, plus the pipe wait in 15), so the world's client list and the GUID
tables have been refreshed (§1.3: `rs+0x408` is processed in the next `RogueServer::Update`)
before anyone frees the client [code for the states, inferred for why].

### 1.6 What the game does not do on close

- No save while `pc` is at 0xC: no progress write-back (13), no final-save request (14) [code].
- No despawn of an owned mount or companion in this path. Only the riding link is broken
  (`0x140D28BF0`). Owned-mount slots are not released here (`0x140BD5D80(mc, &type)`,
  `mounts_v4.md`) **[code: not in the functions read; other listeners not searched]**.

### 1.7 Side finding: the phase hold count of our clones

`UpdateAssignPhase` `0x1409E8D40` (state 3) does `0x140977CF0(X, phase, client+0x90, +1, …)` and
sets `client+0x613 = 1`. `AddClientAgentToWorld` always does the matching `-1` and clears `+0x613`
[code]. `fc` skips state 3, so **every clone made so far took one hold off the phase without adding
one**. The count `+0x54` of that phase's record goes negative (`0x140977CF0` logs it) [code]. The
phase is not unloaded while agents are in it (`0x1409BF1D0` returns while `+8 > 0`), so nothing
visible happens **[inferred]**. Fix at creation: before `AddToWorld` call `0x140977CF0(*(rs+0xE0),
*(int*)(fc+0x650), fc+0x90, 1, tag)` and set `*(u8*)(fc+0x613) = 1`. `tag` is a log string; any
static `const char*` works.

## 2. What is safe for our fake client

| step | for `fc` | why |
|---|---|---|
| enter 12 `0x14092B530` | harmless, skip | empty group id [inferred] |
| update-12 wait | check it ourselves | wait while alive and `*(*(*(agent+0x6E0)+0x58)+8) > 0` (`0x140967350`), as the game does |
| **enter 13 `0x14092AE20`** | **safe, needed** | no write-back at `*pc == 0xC` [code]; writes one byte + one GUID into the clone's **own** current character `C` (`+0x328` sub-object) [code]; for a clone that **shares** the real `L`, that write lands in the real player's character (memory only, saves blocked) |
| enter 14 / 15 / 16 | skip | `client+0x10` is 0 (state 3 never ran), `*pc == 0xC`, pipe and `rs+0x14B8` belong to the real session |
| **RemoveConnection `0x140F314D0(net, pc)`** | **safe, needed** | erases only our entry (keyed by our `pc`); the map is ticked by `0x140F5D9D0` / `0x140F5ED30` / `0x140F5FC80`, so call it between ticks (our hook) |
| **dtor `0x1408C2950` + delete `0x14007C2A0`** | **safe, needed** for own-data clones | frees `pc` and its `L`. **Shared clone: `pc+0x210` is the real `L` → would free the real character data.** Keep the clone's own `L` (the one the ctor made) in the `Clone` struct at `LinkToReal` time and put it back into `pc+0x210` before the dtor, or write 0 there and leak it |
| manager bookkeeping (`mgr+0x10/+0x18/+0x20`) | never | `fc` is in none of them |

### 2.1 What our side must forget first (before enter 13, same tick)

The agent is released by enter 13 and freed when its last reference goes. Its replica on our
client is freed when the destroy event arrives. Clear every pointer before calling enter 13:

- server side, keyed by agent: `gOwnData`; pvp.cpp `gCharacterAgents`, `gDiedAgents`, `gMirrored`,
  `gHitOn`, `gRevivedAt` (and the faction/IsFriendly hooks' clone list); appearance.cpp `gDressed`;
  guest_requests.cpp `gMade`; mounts.cpp `gRidden` (rider agent / owned mount); the guest-movement
  receivers (`ForgetRemoteMovement`); respawn state (`clone.respawnAt` must be 0, or let enter 13
  finish it through `vf+0x180`).
- client side, keyed by replica / player: `gReplicaOfPlayer`, `gReplicaSeenAt`, `gRemoteHealth`,
  weapons.cpp `gReplicaOf` (`ForgetReplicaOf`), mounts.cpp `gRiderPlayer`, `gMountReplica`,
  `gLinkedType`, puppet_animation thread_local maps (keyed by replica: erase or tolerate reuse),
  `ForgetDeath`. The parked path already does part of this. Also drop `hiddenReplica`: do not
  un-hide it.
- session_guard.cpp `gSilenced`: remove `pc` when the client is deleted. Otherwise a later object
  allocated at the same address would be silenced.
- Keep `clone.client` until the delete, so `DrainFakeClients` keeps draining it (the world still
  pushes packets into `fc+0x668` until it leaves the client list). Set it to 0 right before
  RemoveConnection.
- **Never reuse a clone index.** `index = gClones.size() + 1` gives a new clone the GUID
  `{kGuidTag, index}` (and gpid) of a removed one while the old GUID may still be in `rs+0x3F0`,
  in known sets, or in our client's replica table. Use a monotonic counter.

## 3. Recommended sequence (server thread, our `WorldOwner::Tick` hook, after the original)

### R1 (high confidence): native close now, free later

```
tick N  (player gone)
  a. forget everything in §2.1 (client and server side); stop receivers/requests/placement for it
  b. gates: *(int*)pc == 0xC; agent = *(fc+0xA0) != 0; *(u8*)(fc+0x615) == 1;
     health = 0x141D2FEF0(agent); if health == 0 && *(*(*(agent+0x6E0)+0x58)+8) > 0: retry next tick
     shared clone: remember to fix pc+0x210 before the dtor (§2)
     log T1
  c. *(int*)(fc+0x80) = 13;  __try { 0x14092AE20(fc); }     // T2: fc+0xA0 == 0 afterwards
  d. clone.state = Closing; closingSince = now
ticks N+1 …  (keep draining fc with 0x1409D2250 every tick, as today)
  e. wait until: now - closingSince >= 1000 ms (≥ 4 ticks, like 13→17)
                 and the GUID is no longer in rs+0x3F0 (0x140949530(rs+0x3F0, &guid) == -1)
     (cap at e.g. 10 s; if still present, leave fc leaked and log — see R2)
tick N+k
  f. clone.client = 0 (drain stops); erase pc from gSilenced
  g. ok = 0x140F314D0(*(rs+0x1D0), pc)                       // T7: returns 1
  h. if shared: *(uintptr_t*)(pc+0x210) = clone.ownLogin (or 0)
  i. __try { 0x1408C2950(fc); 0x14007C2A0(fc); }
  j. erase the Clone entry
```

- `0x140949530(map, GUID*)` → index or -1 has no unique pattern. Resolve it from the call at
  `0x1409EF162` in `RogueServer::Update` (`E8` rel32), or use the `rs+0x3F0` lookup the code already
  uses for agents. Without it, wait 2 s and use T6 as a log only.
- Why it is safe: every call is the game's own, in the game's order, and the client object outlives
  the agent's removal by as many ticks as natively.
- Collision: the world removal takes the entity out of the world **[inferred: physics proxy
  removed with the entity; verify T8]**.

### R2 (medium): R1 without the free

Do steps a–d only, and keep `fc` (and its `pc`, `L`) for good: still drained, never ticked. This
removes the agent, the replica, the collision and the per-agent ticking. The leftover is about 0x950
+ 0x230 + 0x418 bytes plus the character data per departed player, plus one net-map entry ticked
with `pc` at 0xC (does nothing). Use it if step i ever crashes. After step c, `fc` is also no
longer in the world's client list (no agent), so its packet stream should stop **[inferred]**.

### R3 (low): manual pieces instead of enter 13

Only if `0x14092AE20` itself crashes: `0x140985440(X, agent, 0)`, `0x1409BD0E0(fc, agent)`, `fc+0xA0
= 0`, release the agent (`if (InterlockedDecrement(agent+8) == 0) agent->vf[0](agent, 1)`
**[inferred: refcount at +8 as CreateClientAgent's `lock inc [agent+8]`; release `0x143261190`
was not read]**). That is enter 13 minus the downed/respawn handling and the character-data writes.

### Not recommended

- Teleporting the clone away / under the map before or instead of removal (the 2026-11-19 crash).
  Removal does not need it.
- Running the manager states 14–17 on `fc` (they touch `mgr` and the real pipe).
- Deleting `fc` in the same tick as enter 13: the world client list and `rs+0x3F0` still hold it
  until the next `RogueServer::Update` (§1.3, §1.5).

## 4. One in-game test

One bot joins, plays 20 s, leaves (`/bot off`). Then a second bot joins. Watch for 60 s.

| # | thread | where | log | expect |
|---|---|---|---|---|
| T1 | server | before step c | `fc`, `agent`, `*(int*)(agent+8)` (refs), `*(int*)pc`, `pc+0x210` vs real `L`, health, profile count, `+0x613`, `+0x615`, `+0x80` | `*pc == 0xC`, `+0x615 == 1`, own `L` |
| T2 | server | after `0x14092AE20` | `fc+0xA0`, exception caught? | 0, no exception |
| T3 | server | MinHook `0x140983DF0(rs, agent)` (pattern §5) | agent == the clone? | one call during step c (confirms world removal → `rs+0x408`) |
| T4 | server | MinHook `0x140968630(client, list)` | `client == R`, GUIDs | the clone's GUID within 1–2 ticks after c (destroy queued to our client) |
| T5 | client | existing `ShowReplica` / replica-seen trace | last time the old replica pointer is seen | stops within ~0.5 s; no new replica for that GUID |
| T6 | server | each tick in step e | `0x140949530(rs+0x3F0, &guid)`, `*(u32*)(fc+0x670)` before the drain | -1 after one tick; packet count falls to 0 |
| T7 | server | step g | return value | 1 |
| T8 | client | walk through the spot | – | no collision; no crash for 60 s (the old crash came at about 0.5 s) |
| T9 | server | creation of the next bot | index, GUID, `MakeAgent` result | new index (not reused), clone made, replica shows |
| T10 | both | process private bytes every 10 s | – | flat after the leave (R1) |

Reading it: no T3 → the slot `+0xC8` assumption is wrong. Check `rs+0x3F0` with T6 anyway, and
fall back to R2 if the GUID stays. T4 present but the replica stays → the client did not apply
the destroy (see `fake_client_v2.md` T3 notes). A crash in step i → R2.

## 5. Addresses and patterns

Patterns are unique in the code of both `afop.exe` and `afop_dump.exe` at the same VA.

| what | VA | pattern / how |
|---|---|---|
| client close, enter 13 | `0x14092AE20` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B 81` |
| party leave, enter 12 | `0x14092B530` | `48 8B 91 A0 00 00 00 48 85 D2 74 21` |
| enter 14 / 16 | `0x14092B100` / `0x14092AE00` | read only |
| update 12 | `0x1409EC730` | read only |
| enter / update tables | `0x1458E2C50` / `0x1458E2CE0` | |
| NetManager RemoveConnection `(net, pc)` | `0x140F314D0` | `48 83 EC 28 48 89 54 24 30 48 8D` |
| map erase `(map, &pc)` | `0x140F2E450` | read only |
| client dtor body | `0x1408C2950` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 4C 8D B9 08` |
| operator delete | `0x14007C2A0` | `33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 48 89 5C 24 20` |
| pc deleting dtor `(pc, 1)` | `0x1408EBDF0` | read only (called by the client dtor) |
| login-data holder release `(pc+0x210)` | `0x140FDD250` | read only |
| phase membership out `(X, agent, flag)` | `0x140985440` | respawn.md §5 |
| world out `(client, agent)` | `0x1409BD0E0` | respawn.md §5 |
| world remove entity `(world, agent, keep)` | `0x14104B170` | read only |
| dismount on removal `(agent)` | `0x140D28BF0` | read only |
| "agent removed" event (0x2C) `(Q, &handle, inWorld)` | `0x14098EF00` | read only |
| queue GUID for RogueServer cleanup `(rs, agent)` | `0x140983DF0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 99 18 04` |
| player agent vtable / slot `+0xC8` | `0x145975C20` / `0x140D26EB0` | |
| RogueServer::Update | `0x1409EF0A0` | read only |
| GUID map find `(map, GUID*)` → index / -1 | `0x140949530` | no unique pattern: `E8` rel32 at `0x1409EF15D` (call ending at `0x1409EF162`) |
| health state `(agent, int* out)` | `0x141D2FEF0` | read only |
| IsLoaded(pc) | `0x140967430` | read only |
| phase hold count `(X, phase, GUID*, delta, tag)` | `0x140977CF0` | read only |
| UpdateAssignPhase (state 3) | `0x1409E8D40` | coop.md |
| OfflineClientManager::Update | `0x1409E8F80` | coop.md |
| OfflineClientManager dtor | `0x1408EBCE0` | read only |

Offsets: client `+0x10` enter-3 object, `+0x4A` close flag, `+0x610` closing (disconnect message),
`+0x613` holds a phase count, `+0x615` agent added to a world, `+0x617` → state 11, `+0x738` pipe
closed, `+0x739` closing seen, `+0x740` reason. pc `+0x00` state, `+0x10` final-save request,
`+0x80` closed, `+0x88` reason, `+0x210` owned login data (0x418 B). rs `+0x3F0` GUID → agent,
`+0x408/+0x410` GUIDs to clean up (lock `+0x418`), `+0x14B8` closed-clients counter.
