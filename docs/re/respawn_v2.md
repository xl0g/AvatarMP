# Player death and respawn, v2: the local player, natively and repeatably

Static analysis, 2026-12-17. Game build **6afc9cd7** (`_external/re/new/afop_dump.exe`); every address
below is for that build unless marked *old* (build 69bc83b2, `_external/re/afop_dump.exe`, the Ghidra
project). Code moved +0x20 between the two builds for everything here, except the client nodes near
`0x1438…`/`0x143C…`/`0x1435…` (−0x20); data did not move. Ported with `tools/re/port.py`.
**[code]** = read in the disassembly or decompiled C, **[inferred]** = deduced, not seen,
**[trace]** = read in the live game's `trace.log` / crash reports (read only). Nothing was run.

Follows `respawn.md` (2026-11-18, old build), whose §2 chain and §5 table stay valid with +0x20.

---

## 1. Where the project stands (code, history, crash reports)

### 1.1 The local player: never a new character [code]

Our own agent is the game's real player agent; nothing in the client ever replaces it.

- **Dying.** Damage from another player or from the server (`Damage` RPC, `Players.kill/damage/setHealth`)
  is queued by `QueueDamageTaken` and applied on the server thread by `ProcessPvp`
  (`game/pvp.cpp`): `SetHealth(local, left)`, or `Agent_Kill(local)` (`0x140D13CD0`) when it reaches
  zero. Any other death (fall, NPC, drowning) is the game's own. Both end in the game's
  `PlayerAgent::OnDeath` (§2.1).
- **Coming back**, two ways today:
  1. the game's own respawn: the death UI's request, handled on our in-process server (§2.2) — the
     health authority (`docs/design/health.md`) accepts it as "the game's respawn" 2 s after a
     reported death;
  2. the server's `PlayerAction` (`/revive`, `Players.revive/respawn`): `Revive` on a dead agent and
     `Teleport` on any agent both call `StartRespawn` → **`RespawnAt(agent, pos, heading, &style=0)`**
     (`0x140D68380`, `player_clone.cpp`), allowed only for our own agent (`gLocalForRespawn`); our
     real game client answers the controller's "teleport done", so the chain completes.
- **Side effect [code + inferred]:** `RespawnAt` is a kind-6 request; its finish runs
  `PlayerAgent::OnRespawned` (health to max, on-respawn modifiers, inventory refill stat `0x3E`,
  world event 4, colours from the profile). So **every `/tp`, `Players.teleport` and the spawn-point
  placement at world entry is a full respawn**, not a teleport. That is why 9d2dc0c had to wear the
  colours again "after a respawn". A plain teleport is kind 1 (`Script:AgentTeleport`), §4.4.

### 1.2 Other players' characters: no death, no new character per death [code]

Since cc80dd0…6857d43 (2026-11-29): a remote player's character (server agent) keeps a 100 000-point
pool, `SkipDowned` (`0x141F6E430`, hooked) lets it go down instead of dying; while its player is dead
it is held down (`HoldDown`, bleed-out timer `hc+0x1D8` pushed back) and revived with
`PlayerAgent::Revive` (vf `+0x238`) when the player lives again; the replica is killed/revived on the
client side (`KillReplica`/`ReviveReplica`). `RespawnAt` is refused for characters
(`kGameRespawn = false`: it crashed at old `0x140E059A3`, "it notifies a client we do not have").

A character that still reaches state 2 on our server (§3.2, §3.3: ways it can) is **replaced**: `HasDied` →
despawn job → the game's own client close (enter 13, `0x14092AE40`) → a new character once its player
lives again (`player_service.cpp`). Dead characters are no longer parked under the map, which is what
`respawn.md` §4.2 suspected for the 11-18 pool crash. A replacement still creates a character (the
creation path was the other suspect).

### 1.3 Crash reports and trace [trace]

- The crashes folder keeps only 6 reports (2026-12-06 … 12-10); the 11-18 pool-allocator crash
  (old `0x1433172C0`) is not among them, and none is in the allocator.
- `20261210-235919`: the only one with a respawn crumb (`respawn <our agent>` 1.3 s before) is a
  `c06d007f` (delay-load failure in `AvatarMPClient.dll`, the core/game ABI after a hot reload),
  right after a server prop spawn. Not the respawn.
- `20261206-221315` (old build): `PlayerAgent::Update` (old `0x140D7B440`+0x2D5) calls old
  `0x141340890` on `*(agent+0xC48)` = `0xbf800000c885f740` (float data): a **player agent whose memory
  was reused is still ticked**. Crumbs show no death or respawn; it fits a clone lifetime bug, not
  this topic **[inferred]**.
- In the whole 158 MB trace there is **no `native: revived to …` line**: the server's respawn of a
  *dead* local player (`PlayerAction::Revive` → `RespawnAt`) was never exercised in the traced
  sessions. Every server respawn there was an alive `Players.respawn` (teleport + heal). Remote
  characters went down and were revived many times (`pvp: player N died: their character goes down`,
  `… lives: their character revived (ok)`), and the "died here: replaced" fallback never fired.

**Answer to "is a new character still made per death, is the double-respawn crash reachable":** no
for the local player (never was; its respawn is the game's). For remote players, no in the normal
case; only the rare state-2 fallback makes one, through the native leave instead of parking. The
11-18 crash path (parked dead clones ticking) no longer exists in the code.

---

## 2. The game's own death → respawn of the same player agent

### 2.1 Death [code]

```
Agent_Kill(agent) 0x140D13CD0            hc->vf[+0x38](hc, 0, 0) SetHealth; hc->vf[+0x80](hc, 0) SetDownedHealth
 └ HealthStateChanged 0x14090AAB0 (new state 2) → agent->vf[+0x210] PlayerAgent::OnDeath 0x140D24380
    ├ death report 0x140D246C0(agent, 1)   once (guard agent+0x9E0): world death event 0x14098A570,
    │                                       spawn-manager death delegates 0x140EFE9B0(*(world+0x328), agent, 1),
    │                                       death listeners (agent+0xAC0 list)
    ├ base Agent::OnDeath 0x141E0ACA0       components off (respawn.md §1 table)
    └ attacker credit, *(agent+0xBB0)/+0xC28 notifications, world GUID refs 0x14150F2C0, agent+0xCD0 reset
```

The client shows the death from the replicated health. `Agent:DeathTime` (client node, Execute
`0x143756E40`) = `now − *(int64*)(agent+0x468)`: the death time stamp. The UI screens enum
(`0x1460E2710`) has `Downed, Respawn, RespawnMap`: the death screen and the respawn-point map.

### 2.2 The respawn request: client UI → our server [code]

**Client.** The UI graph node "UI/Spawning/Request Spawn" = `BClient:BClient_LocalPlayerTeleportOrRespawn`
(Execute `0x1438BF4A0`, vtable old/new `0x14623FFC8`): local agent from `0x1435A1690`, `pd = *(agent+0x708)`
(client side), resolves a target (1 = none/default, 2 = landmark, 3 = entity), and for a respawn:

- default: `0x142A6EBC0(pd, &err, &mode=0)` (allowed?) then sends the replicated message of type
  **`*0x1499A1030`** with `{mode 0}` (`0x143940310`, `BShared_ReplicationComponent` send);
- landmark / entity: validation `0x142A71B80` / `0x142A71C00`, then the same message with `{mode 2,
  target GUID}`.

The send `0x143940310(pd, &mode, &target)` returns at once if `pd+0x19` is set (one request at a
time), fills the message, hands it to the request helper `0x143847FE0(agent, msg, pd, callback,
2000 ms)` and sets **`pd+0x19 = 1`**; the callback `0x1438EF7F0` is only `mov byte [rcx+0x19], 0`.
So the flag is cleared by the server's reply whatever its status (or, presumably, after the 2 s
timeout the helper is given), and the status is not looked at there **[code for the send and the
callback, inferred for the timeout]**. `BClient_UIIsRespawnRequestInProgress` (Execute
`0x1438B5D60`) returns that byte. Whether the UI requests by itself (timer) or waits for the player
is in the UI graph data, not in the executable: **check live** (§6, E1).

**Server (our in-process game server).** Handlers registered per player agent on its replication
record (`*(agent+0x7A8)`) by `0x1410E0230` (`0x142A7BB40(record, handler, record+0xA0, record+0xB0)`):

| Message type (global) | Handler | Does |
|---|---|---|
| `*0x1499A1030` | `0x141084580(h, msg, payload)` | `payload+0x30` mode 0: `0x142A6EBC0` check, then **`QueueRespawn(agent, {0}, 0)`**; mode 2: the respawn entity by GUID (`payload+0x48`) or `+0x2C/+0x90`, its transform → `QueueRespawn(agent, {2, pos, heading}, entity)`. |
| `*0x1499A1060` | `0x141084300` | **`RequestRespawn(agent)`** `0x140D684B0` at once (game spawn point), plus a world-area fix-up. Sent by **`LocalQuestManager:RequestRestartOfQuestFromMenu`** ("Quest/Local Quest Manager/Request Restart of Quest (from menu)", Execute `0x143C57CC0`, vtable `0x1462FB038`): the failed-quest restart, not the death screen. |

Both handlers answer with a reply message of type `*0x1499A0FD8`: a status object set to **2 on entry
and to 1 only when `QueueRespawn` / `RequestRespawn` returned true**, then sent on the record
(`*(agent+0x7A8)`, GUID `+0x2F8/+0x300`) **[code for the status, inferred that 2 = refused for the
client]**. So a refused `QueueRespawn` already produces the game's own "refused" answer.

The checks `0x142A6EBC0(pd, &err, &mode)` and `0x142A71B80` both end in `0x1427BED40(ctx, &err,
&mode, flag)` (old `0x1427BED20`): the game's "may respawn here" rules, shared by client and server
**[code for the calls, contents not read]**.

### 2.3 QueueRespawn and its executor in `PlayerAgent::Update` [code]

```cpp
// 0x140D65840 (no .pdata: a leaf; first bytes 80 B9 AC 09 00 00 00 74 03 32 C0 C3)
bool QueueRespawn(Agent* a, const RespawnOrder* o /*{int mode; float pos[3]; float heading}*/, Entity* point) {
    if (a+0x9AC) return false;                         // one pending at a time
    a+0x998 = o->mode; a+0x99C..0x9A8 = pos, heading; a+0x9AC = 1;
    if (point && *(a+0x7E8)) *(*(a+0x7E8)+0x78) = point;   // mount component: where to bring the mount
    return true;
}
// 0x140D804B0, called from PlayerAgent::Update 0x140D7B460 (call at 0x140D7B582), every server tick:
void ExecutePending(Agent* a) {
    if (!a+0x9AC) {                                   // no respawn: a queued revive?
        if (a+0x990) { take ReviveInfo from a+0x978..0x98A; a->vf[0x238](a, &info); }   // Revive
        return;
    }
    if (a+0x998 == 0 && *(a+0x708)) PlayerData::Respawn(pd, &reason=3);   // 0x1410DC540: game spawn point
    else if (a+0x998 == 2) {                          // at the stored point, = RespawnAt with style 0
        TeleportRequest r = {pos a+0x99C, delay 0, kind 6, style 0, heading a+0x9A8, override(+0x3C) 1, now};
        if (tp->vf[0x28](tp, &r)) { mount 0x140EE8EB0(*(a+0x7E8), pos, heading); *(a+0xC78) 0x140B96A50;
                                    ClearPending 0x140D66370(a); a+0x9E1 = 0; }
    }
    a+0x9AC = 0; a+0x998 = 0; a+0x9A8 = 0;
}
```

`QueueRevive` `0x140D65880(agent, info)`: refused if a revive is pending (`+0x990`) or the agent is
alive; `info+0x10` set → `vf[0x238]` at once, else stored for `ExecutePending`.

From there the chain is `respawn.md` §2.1 (+0x20): `PlayerData::Respawn` `0x1410DC540` →
`DoRespawn` `0x1410DC630` → spawn point `0x14105FB20` → reason 3 → `RespawnAt` `0x140D68380` →
controller states 2 → 3 → 5 (our real client acknowledges) → 4 → 6 → `PlayerAgent::OnRespawned`
`0x140D29DF0` (health to max, modifiers, base `Agent::OnRespawned` `0x141E13C80`: world event 4,
components back on) → idle.

Spawn point for reason 3 (`0x14105FB20`) **[code]**: a respawn point registered for this agent in
`*(world+0x520)+0x18` (`0x14120E0D0`), else the world's default one (`+0x470` data, flag `+0x82`, area
test), else the fallback `0x14107C880` (nearest respawn point, `save_load_deterministic.md`). It
needs an entity: coordinates of our own cannot be given there.

---

## 3. Other native paths that respawn, revive or kill a player

### 3.1 Revive helpers [code]
- `0x141083FA0(pd)` (flag `pd+0x11`): if the agent is not alive, `QueueRevive` immediate with
  on-respawn modifiers (`info+0x12`), then a spawn point and a controller request of kind 2. Caller
  not found yet (candidate: checkpoint restart, `RollbackFromCheckpoint`) **[inferred]**.
- Other `QueueRevive` callers (old): `0x140EC4BA0` (second-wind self revive, `0x14276D8C0`), and
  `0x140F01A70`, `0x140F580E0`, `0x14110FF10`, `0x1414F7320`, `0x14155D460`, `0x14155DAA0` (not read).

### 3.2 Out of the world [code]
`0x140F57A80` (per-player component, `*(c+8)` = agent) / `0x140F5FAB0`: below a height
(`c+0x58` vs `agent+0x98`) or on a timer, by a config value (`*(G+0x478)+0x78` or per slot): **0 →
`PlayerData::Respawn(pd, 4)` (teleport back), 1 → `Agent_Kill`**. On our server this can kill a remote
character outright (no pool, no down) **[inferred]**: one way to reach the §1.2 fallback.

### 3.3 Group respawn [code for the loop, inferred for the effect]
Respawn begin (agent vf `+0x178`, `0x140D29F00`; the loop is also the stand-alone `0x141315910`)
walks `*(world+0x380)`: in one mode (`*(x+8) == 1`) it releases the entries whose volume holds the
new position; otherwise, for each entry flagged `+0x44`, it clears the flag, releases the entry from
the area manager (`0x14132F5F0(*(world+0x1F8), entity, 0)`: the same manager whose pending lists stall
controller state 2, `teleport_controller.md` §5) and gives **every other member agent `RequestRespawn`**
(`0x140D684B0`), which moves it to the game's spawn point, alive or not. If our characters of other
players are members of such an entry (pvp.cpp: they share our party), a local respawn may respawn
them too. Check live (E6).

---

## 4. The cleanest server-driven die / respawn-at-X for the local player

### 4.1 Die
Keep `Agent_Kill(agent)` (`0x140D13CD0`) on the game's server thread: it is all `Script:AgentKill`
(`0x1409341C0`) does, and the death report, listeners and client death screen follow natively.

### 4.2 Respawn at X
Use the game's own queue: **`QueueRespawn(agent, {2, X, heading}, nullptr)`** (`0x140D65840`) on the
server thread. The next `PlayerAgent::Update` runs exactly the game's "respawn at a point" (kind-6
request, style 0, override, mount brought along, pending state cleared, `+0x9E1 = 0`), and it
refuses a second order while one is pending (its return says so). `RespawnAt` (what `StartRespawn`
does now) is the same request without that guard; both are fine for our own agent because our real
client acknowledges the controller.

### 4.3 Owning the decision (FiveM-like)
The death UI's own request still reaches our server and would respawn the player at the game's point
(or queue a second teleport after ours, override = 1). Two options, prefer (a):

- **(a) Rewrite, don't refuse.** Hook `QueueRespawn` `0x140D65840` (MinHook; leaf with 18 unique bytes,
  `80 B9 AC 09 00 00 00 74 03 32 C0 C3 8B 02 0F 10 42 04`): when the server has given a respawn point
  for this life (new `PlayerAction` kind, sent at death or by `Players.setSpawn`), turn a mode-0
  order into `{2, X, heading}` with `point = nullptr`. The UI's request completes the normal way, so
  the client's "request in progress" (`pd+0x19`) and the death screen behave as in solo.
- **(b) Refuse and wait.** Return false from the hook while the server holds the player dead; the
  handler then answers the game's own "refused" status (§2.2), and the client's reply callback clears
  `pd+0x19` whatever the status, so nothing is left "in progress" **[code]**. Whether the death
  screen then asks again (a loop of refused requests every few seconds, harmless) or waits for the
  player is E7.
  Send "respawn requested" to the server (a script event, e.g. `playerRequestRespawn`); respawn later
  with §4.2. The quest-restart message (`*0x1499A1060`) goes through `RequestRespawn`, not
  `QueueRespawn`: leave it alone (story menus are not used in our sessions) or hook `RequestRespawn`
  `0x140D684B0` too.

Our own call goes to the hook's trampoline (`QueueRespawn_original`), so it is never rewritten.
`QueueRespawn` has exactly two callers, both in the request handler `0x141084580` (call sites
`0x1410847E3`, `0x1410849C5`) **[code]**: the hook sees the death screen's requests and nothing else.

### 4.4 Teleports that are not respawns
`PlayerAction::Teleport` and the world-entry spawn point (`player_clone.cpp`, the `gActions` loop)
should call the existing `Game::RequestTeleport(agent, pos, heading, false)` (`game/teleport.cpp`:
kind 1, override, as `Script:AgentTeleport`), already used by the map teleport, instead of
`StartRespawn`. Then a `/tp` no longer heals, refills, re-colours or posts the "respawned" event
**[inferred from OnRespawned, check E5]**; `StartRespawn`/`QueueRespawn` stay for `Revive` and
`Players.respawn` only.

### 4.5 SDK notes
- Add to `sdk/addresses.inl`: `Agent_QueueRespawn` (PATTERN `80 B9 AC 09 00 00 00 74 03 32 C0 C3 8B 02
  0F 10 42 04`, RVA `0xD65840`; `sigmaker` finds `80 B9 AC 09 00 00 00 74` unique) and `Agent_RespawnAt`
  (`4C 8B DC 49 89 5B 08 49 89 73 10 57 48 81 EC 80 00 00 00 F3`, RVA `0xD68380`), which
  `player_clone.cpp` still resolves with its own `FindPattern` and `gBase + 0xD68380` check.
- The pending fields `+0x978..+0x9AC`, `+0x9E0` (death-report guard, a byte) and `+0x9E1` belong to the
  **server** player agent (vtable `0x145975C38`). `C_Agent` declares `m_pRenderHolder` at `0x9E0`
  ("server and client agents share the layout"): that holds for the client agent only. Model the
  respawn fields in a server player-agent class (or mark them server-only) rather than in `C_Agent`.

### 4.6 Implementation plan
1. Registry: `Agent_QueueRespawn`, `Agent_RespawnAt` (§4.5); `StartRespawn` through `SDK::Call`.
2. Teleports: `PlayerAction::Teleport` and the world-entry spawn point → `Game::RequestTeleport`
   (kind 1). `Revive` (dead) and `Players.respawn` (dead) keep the respawn.
3. Respawn order on our own agent, server thread: `QueueRespawn_original(agent, {2, X, h}, nullptr)`;
   if it returns false (one already pending), log it and retry next tick (never stack a `RespawnAt`
   behind it: the controller would replay a second teleport).
4. Respawn ownership, server rule `respawn: "game" | "server"` (server.json `mod`, sent in
   `GameRules`). `"server"`: hook `QueueRespawn`; with a respawn point given by the server for this
   life (new `PlayerAction` kind `SetRespawnPoint`), rewrite the death screen's mode-0 order into mode
   2 at that point (§4.3 a); without one, refuse it and send a new client → server RPC
   `RespawnRequested`, raised to scripts as `playerRequestRespawn(player)`; the default handler
   respawns at the server spawn point (`/setspawn`).
5. Script API: `Players.setRespawnPoint(p, [x, y, z], heading?)`; `Players.respawn` unchanged for
   scripts (it becomes "server" ownership's answer).
6. Health authority (`docs/design/health.md`): under `"server"`, a rise after a death only through a
   server heal/revive: drop the "game's respawn after 2 s" acceptance, which closes the fake-death hole
   that document lists.
7. Regression: a `respawn.repeat` check and test-session phase (must-pass): kill + respawn at X ten
   times; observer side, the bot's game sees our replica fall and stand at X each time; health = max;
   no exception. The existing remote down/revive cycle keeps its own phase.
8. Remote characters stay as they are (down, never dead). After E6, if group respawn touches them,
   skip `RequestRespawn` for our characters (hook `0x140D684B0`, return false for `IsOurCharacter`).

---

## 5. Addresses (build 6afc9cd7)

| Function | VA | Notes |
|---|---|---|
| `Agent_Kill` | `0x140D13CD0` | registry `Agent_Kill` |
| `HealthStateChanged` | `0x14090AAB0` | |
| `PlayerAgent::OnDeath` (vf `+0x210`) | `0x140D24380` | |
| death report | `0x140D246C0` | guard `agent+0x9E0` |
| base `Agent::OnDeath` | `0x141E0ACA0` | |
| **`QueueRespawn(agent, order, point)`** | **`0x140D65840`** | no `.pdata`; pending `+0x9AC`, mode `+0x998`, pos `+0x99C`, heading `+0x9A8` |
| `QueueRevive(agent, info)` | `0x140D65880` | pending `+0x990`, info `+0x978..+0x98A` |
| `ExecutePending(agent)` | `0x140D804B0` | from `PlayerAgent::Update` `0x140D7B460` |
| respawn request handler (mode 0/2) | `0x141084580` | message `*0x1499A1030` |
| immediate respawn handler | `0x141084300` | message `*0x1499A1060` |
| handler registration | `0x1410E0230` | on `*(agent+0x7A8)` |
| `RequestRespawn(agent)` (reason 3) | `0x140D684B0` | |
| `PlayerData::Respawn(pd, int* reason)` | `0x1410DC540` | |
| `PlayerData::DoRespawn` | `0x1410DC630` | |
| spawn point pick | `0x14105FB20` | |
| **`RespawnAt(agent, pos, heading, int* style)`** | **`0x140D68380`** | used by `StartRespawn` |
| clear pending respawn | `0x140D66370` | |
| `PlayerAgent::OnRespawned` (vf `+0x180`) | `0x140D29DF0` | |
| base `Agent::OnRespawned` | `0x141E13C80` | world event 4 |
| `PlayerAgent::Revive` (vf `+0x238`) | `0x140D68EF0` | |
| `SkipDowned` | `0x141F6E430` | registry `Agent_SkipDowned` (hooked) |
| out-of-world respawn/kill | `0x140F57A80`, `0x140F5FAB0` | |
| group respawn | `0x141315910` | |
| revive + respawn (pd) | `0x141083FA0` | caller unknown |
| client "Request Spawn" node Execute | `0x1438BF4A0` | sends `*0x1499A1030` |
| `LocalQuestManager:RequestRestartOfQuestFromMenu` Execute | `0x143C57CC0` | vtable `0x1462FB038`, sends `*0x1499A1060` |
| client "respawn request in progress" | `0x1438B5D60` | `clientPd+0x19` |
| client local player agent | `0x1435A1690` | |
| `Agent:DeathTime` Execute | `0x143756E40` | `agent+0x468` |

---

## 6. Live checks (for the main session; none was run)

All on the running game, server thread (`s …`), our agent from `chars` (`p0`).

- **E1 — the native flow as it is.** Kill ourselves (`s call Agent_Kill p0` or a `Players.kill`).
  Every 100 ms for 30 s log: health state, `agent+0x9AC`, `+0x998`, `+0x99C..+0x9A8`, `+0x990`,
  `tp+0xC8/+0xD0/+0xD4`, and on the client `clientPd+0x19`. Note whether the respawn comes without
  input, after how long, with which mode, and where (game point).
- **E2 — QueueRespawn at X.** Dead, call `QueueRespawn(p0, {2, x, y, z, h}, 0)`; expect true, then
  `+0x9AC` 1 → 0 on the next tick, `tp+0xC8` 2 → 3 → 5 → 4 → 6 → 0, health = max, the death screen
  gone, standing at X. Call it twice in a row: the second returns false.
- **E3 — repeatability.** Kill + E2 ten times in a row with the bot connected; the bot's view of us
  (replica on its game) falls and stands each time; no crash; checks clean.
- **E4 — the race.** Dead, call today's `/revive` (`RespawnAt`) just before the UI's request (E1
  timing): the player is expected to be teleported twice (the UI's order queued in the controller,
  `tp+0x70` set, replayed after ours). Then the same with E2 (`QueueRespawn`) first: the UI's order is
  expected to be refused (`+0x9AC` already set) and only one teleport to happen.
- **E5 — teleport side effects.** Alive with less than max health, `/tp` somewhere: health after
  (kind 6 heals) and colours; then the same with a kind-1 request.
- **E6 — group respawn.** With the bot's character present, respawn ourselves; watch the
  character's `tp+0xC8` and position for a jump.
- **E7 — refusing.** Hook test: make `QueueRespawn` return false while dead; expect `clientPd+0x19`
  back to 0 within a frame or two of the reply; note whether the death screen asks again (how often)
  or waits, before choosing §4.3 (b).
