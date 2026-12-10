# The friendly (green) reticle on other players, and `pvp_hostile`

Static analysis, 2026-12-10. Old build = `_external/re/afop_dump.exe` (the Ghidra project), new build =
`_external/re/new/afop_dump.exe` (what the code runs on); addresses below are **new build** unless
marked *old*, ported with `tools/re/port.py`. **[code]** = read in decompiled or disassembled code,
**[inferred]** = deduced, not read. Nothing here was run in game yet.

## 0. Summary

- The reticle colour is chosen by the crosshair **Blue graph** (data: `myCrosshairUIGraph`, not
  available as a file here), from native Blue nodes. The ones that decide friend / enemy read only
  the **faction relation** between our player's client agent and the aimed agent [code]:
  - `Client/Player/Agent Is Hostile To Player` exec `0x143570860` and `Player Is Hostile To Agent`
    `0x143572990`: client `IsHostile` (agent vf `+0x268`, `0x141DABAB0`) between the local client
    agent and the target.
  - `Entity/Agent/Agent Faction Relation` exec `0x141C74DE0`: reads the faction table itself
    (`*(a+0x488)+0x30`, lookup `0x141D359E0`), output enum `RShared:FactionRelation`
    **0 Neutral, 1 Friendly, 2 Hostile**; stored relation 0/1 **or not found → Friendly**, 2 →
    Neutral, ≥3 → Hostile.
- **Cause of the green [code + inferred]:** every other player's character is a player agent of the
  same player faction as ours (native characters are fake-client player agents; the fallback NPC
  puppet `navi_rainforest_hunter_male1` is a Na'vi, allied to the player). Same faction / no entry →
  `Friendly` (and `IsHostile` false), which the graph shows green [inferred: the graph's mapping].
- **Why only sometimes [code for the gates, inferred for which one bites]:** the colour needs the
  aim target to resolve to the character:
  - `SetAimTarget` `0x14445C550` files the aimed agent as "target" (`aim+0x5260`) only when it is
    **alive** (`0x141D2FF10` health state 0) and its character data `*(agent+0x540)+0x1448` is 0;
    else "other" (`aim+0x5268`). Our characters are held **down** while their player is dead
    (pvp.cpp `HoldDown`) → not a target → no colour.
  - A **rider**: the ray hits the mount (puppet `wildlife_*_friendly_mounted` or the native mount),
    a friendly-faction agent of its own → green, and not one of our characters (not changed by
    `pvp_hostile`).
  - Some NPC configs set `myForceDefaultCrosshairColor` (`Entity/Agent/Is NPC Forcing Default
    Crosshair Color`: `*(*(agent+0x690)+0x20)+0x13F0`) → default colour.
  - The aim ray has to hit the replica's shapes at all (distance, the replica's hit shapes;
    pvp_projectiles.md 4).
- **Damage is not decided by the reticle [code].** The aim target (`UpdateAimTarget` `0x14446C740`,
  `SetAimTarget`) has no relation check; shots are not refused client-side. Damage on the game's
  server is gated by the server `IsFriendly` (`0x140D130C0`), which pvp.cpp already answers false
  between us and our characters of others when `pvp` is on; hit resistance then uses the "player"
  stat (pvp_projectiles.md 3h). Server `IsHostile` must stay unhooked (hits did 0, 2026-11-17).

## 1. Aim target [code]

| what | new | old | notes |
|---|---|---|---|
| UpdateAimTarget(aim) | `0x14446C740` | `0x14446C760` | `aim = *(local client agent + 0x250)`; calls SetAimTarget every frame |
| SetAimTarget | `0x14445C550` | `0x14445C570` | agent handle `p5`: alive && `!data[0x1448]` → `aim+0x5260`, else `aim+0x5268`; entity handle → `aim+0x5278` |
| agent health state | `0x141D2FF10` | `0x141D2FEF0` | 0 alive, 1 down, 2 dead (`*(agent+0x6F0)` +0x78/+0x130, +0x118/+0x13C) — not a faction check (level_entities.md 4b said so) |

## 2. Reticle Blue nodes [code]

Found from the node names (`Blue/...`, `Client/...` strings) → registration → descriptor vtable →
create (descriptor vt `+0x50`) → node vtable → exec (node vt `+0x60`).

| node | exec new | exec old | reads |
|---|---|---|---|
| Blue/Should Show Red Reticle For Entity | per item `0x143C0BC60` (exec `0x143A51400`) | `0x143C0BC80` | `aim+0x5278` handle: red unless handle byte `+0x122` bit 7 (meaning not traced) |
| Client/Player/Agent Is Hostile To Player | `0x143570860` | `0x143570880` | target `vf+0x98 == 1`, local client agent (`*(*(G+0x128)+0x28)` → `0x1438E32E0` → `+0x10` → `+0x28`), `local->vf[+0x268](local, target)` |
| Client/Player/Player Is Hostile To Agent | `0x143572990` | `0x1435729B0` | same, `target->vf[+0x268](target, local)` |
| Entity/Agent/Agent Faction Relation | `0x141C74DE0` | `0x141C74DC0` | pins 1, 2 (entity handles, agent at `+0x28`) via pin getter `0x1408A1DD0`; faction table lookup `0x141D359E0`; out int at `*(ctx+0x20)` |
| Entity/Agent/Is NPC Forcing Default Crosshair Color | `0x141C72730` | `0x141C72710` | `*(*(agent+0x690)+0x20)+0x13F0` |
| Entity/Agent/Is Agent Friend | `0x14356F6B0` | `0x14356F6D0` | the Ubisoft friends list (player profile `agent+0x598`), not factions |

Client agent relation vfuncs (client agent vtable *old* `0x146193A80`): `+0x258` `0x141DABB30`
(r == 2), `+0x260` IsFriendly `0x141DABA30`, `+0x268` IsHostile `0x141DABAB0`, `+0x270`
`0x141DAB9E0` (r > 0). All compare `agent+0x488` factions only.

## 3. The fix [code: ours]

- Rule `pvp_hostile` (server.json "mod"): `never` (default, freeroam: the game's own, green) or
  `always` (deathmatch: red). `teams` is reserved (`GameRules::kHostileTeams`), not accepted until
  players have team ids. Sent as `Shared::RPC::GameRules::pvpHostile`; `RulesModule::SetPvpHostile`
  changes it live (for a script or command later) and resends the rules to everyone.
- Client (`game/pvp.cpp`): with `pvpHostile == 1` **and** `pvp` on, inside the two hostility nodes
  (thread-local flag) the client `IsHostile` / `IsFriendly` hooks answer enemy for (our client agent,
  another player's replica); after the faction-relation node its output is set to 2 for that pair.
  Nowhere else: a client relation answered "enemy" everywhere made our arrows hit the replicas on our
  client and crash (`0x1415A1BA5`, 2026-11-17).
- Damage: unchanged, already allowed by `pvp` (server `IsFriendly` hook); `pvp_hostile always` with
  `pvp` off keeps friends (the server warns).
- Live test without the server: console `hostile 1` / `hostile 0`.

## 4. Open

- The crosshair graph's own logic is not read (graph data): which of the nodes above it uses, and
  that Friendly → green, are [inferred]. If `hostile 1` leaves the reticle green, trace the three
  exec hooks (they log once when they turn a relation) and look for another node in the graph.
- Riders: aiming at the mount stays as the mount's faction says.
- Teams: needs a per-player team id on the client (PlayerEntity field or its own RPC); then
  hostile = different team in `IsClientPvpPair`.
