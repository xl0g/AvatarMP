# Server-owned health

Status 2026-12-12: server side done (`health_check`, default `log`). No client change, no wire change:
a server built from this works with the clients already out. Not yet measured in a live session.

Closes the rest of security audit H1 (`security_audit_2026-12-10.md`): a modified client that ignores
damage (god mode) is no longer alive for the server, the other players or the scripts.

## 1. Who owns what

| Value | Owner | Where |
|---|---|---|
| The health the player's game has | the player's game | `PlayerEntity::health` as the owner sends it (its report) |
| The player's health | the server | `HealthAuthority` in `ServerPlayer` (`code/server/src/features/security/`) |
| What everyone else sees | the server | `PlayerEntity::health` as the server sends it: the server's value under `enforce`, the report otherwise |
| Death | the server (`enforce`) | its value at zero |

The wire did not change. `health` stays an owner field: the owner's update carries its game's value,
and the server replaces it with its own before relaying. `ServerPlayer::SerializeFields` reads the
owner's value into a NaN sentinel, so a report equal to what the server holds is still seen as a
report, and keeps it apart; `health` then always holds what the server publishes. A NaN sent by a client
counts as no report.

The server reaches the player's game with what the clients already apply:

- lower: the `Damage` RPC (`sourceId` 0 for a correction), applied by `Game::QueueDamageTaken`; at or
  under zero the game kills its player (`pvp.cpp`, `Kill` `0x140D13CD0`). A kill is sent as 1e6.
- higher: `PlayerAction` `Heal`/`Revive` (`/heal`, `/revive`, `Players.heal/revive/respawn/setHealth`).

Other players' games show the server's value: a player at zero there is held down
(`ProcessPvp`, `HoldDown`), whatever their own game says.

## 2. The server's value (`HealthAuthority`)

Per player, fed under the entity's lock:

- **First report**: taken as is (the game knows its maximum and its state on joining).
- **Reports going down** (environment, NPCs, falls, the game applying a PvP hit): taken at once. A
  client may under-report this damage; it can only lose by it, never gain.
- **Reports going up** (the game's regen, healing items): taken up to a credit that refills at
  `health_regen` a second and holds at most `health_burst`. Beyond it, the rise is refused (logged).
- **Server damage** (a PvP hit `CombatModule` validated, `Players.damage/kill/setHealth`): taken off the
  server's value first. At zero the player is dead; the victim's game is told 1e6 (killed natively).
- **Server heals** (`/heal`, `/revive`, `Players.heal/revive/respawn/setHealth` up): the server's value
  is set to the target (the player's maximum, or setHealth's value) at once. For 5 s, lower reports
  are taken as older than the heal; the heal is over when a report reaches the target.
- **Death and respawn**: dead, a report above zero brings the player back only (a) after a server
  heal, or (b) once their game itself reported the death (0) and 2 s have passed (the game's respawn;
  a teleport grant goes with it). A game that keeps reporting life while the server has it dead stays
  dead: no shots relayed, no hits accepted, shown down to everyone, killed again every 1.5 s.
- **Correction** (`enforce`): a game reporting more than the server's value by more than the tolerance
  (2, or 3% of the maximum) is told the difference as damage, once any damage sent to it had 1.5 s to
  show in its reports and not more often than every 1.5 s.
- **Maximum**: the game's report, capped at `health_max` (5000); the health is capped there too.

## 3. server.json

| Key | Default | Meaning |
|---|---|---|
| `health_check` | `log` | `off`: each game's own (the relay of before). `log`: the server keeps its value beside the reports and warns (`Security` logger) where `enforce` would act: refused rises, "health above the server's", "alive in their game, dead on the server". Deaths stay the games'. `enforce`: the server's value is published, decides deaths, and corrects the games. |
| `health_regen` | 15 | Health a second a player may regain on their own. |
| `health_burst` | 50 | Regained health taken at once (a healing item); refilled at `health_regen`. |
| `health_max` | 5000 | Highest health or maximum a game may report. |

**Default `log`, not `enforce`**: nothing of this was measured in a live session yet, and three of its
numbers are guesses: the game's own regen rate and healing items against `health_regen`/`health_burst`
(too low: honest players pulled down after eating), the 1.5 s grace against real latency (too short:
a PvP hit corrected twice), and the 2 s before a respawn against the game's down/second-wind timing.
Run a session in `log` (PvP, NPC fights, falls, healing items, deaths and respawns), read the
`Security` warnings: none on honest play means `enforce` is safe; then make it the default.

## 4. Scripts

`Players.getHealth` and `Players.isAlive` read `health`: the server's value under `enforce`.
`Players.damage`, `kill` and `setHealth` (down) take the damage off the server's value first and tell
the game what it returned (nothing when the player is already dead on the server). `heal`, `revive`,
`respawn` and `setHealth` (up) set the server's value; under `enforce`, `setHealth` above the health
lets the correction bring the healed game down to the value (no half-second second damage).
`playerDeath`/`playerSpawn` come from `health` as before, so from the server's decisions under
`enforce`. Chat `/heal`/`/revive` likewise.

## 5. Known limits

- A cheater can fake a death (report 0), wait 2 s and report full health: a respawn where they are. It
  counts as a death (`playerDeath`), they are dead for those 2 s, and the respawn teleport grant goes
  with it. A server-decided respawn (scripts only) would close it.
- `health_burst` is a free heal of that size every `burst / regen` seconds for a modified client. Lower
  it once the real healing items are known.
- A healing item beyond the credit is clawed back under `enforce` (the correction).
- The downed state of the local player (second wind) is the game's: at zero the server has the player
  dead; their getting up 2 s or more later is taken as a respawn.
- Damage the victim's own game never sees from other players (PvP is decided on the shooter's game) still
  needs the shooter's claim; the claim checks are `CombatModule`'s (audit H1). The amount is still the
  shooter's, capped by `pvp_max_hit`; a damage table per weapon is the next step.
