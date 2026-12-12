# Forms: playing an NPC config instead of the Na'vi (2026-12-10)

A player can play any NPC config of the game in place of their Na'vi: creatures (hexapede, viperwolf,
thanator...), the RDA AMP suit, flying ones (wild banshee, samson, scorpion, dragon), humans and other
Na'vi, the way FiveM players pick a "ped model". The server decides (`Players.setForm`), as for looks.

Code: `code/client/src/game/forms.{h,cpp}` (spec table, local form, remote forms), the human player
machinery it reuses (`server_world.cpp` "human player" section, `SetHumanPlayerMotion`), the follow
(`retarget.cpp` `SetFormFollow`, `SetFormFollowLift`), `human_capsule.cpp` (any ratios now),
`human_camera.cpp` (`SetHumanCameraScale`). Wire: `Shared::Entities::PlayerForm` on `PlayerEntity`.

## 1. How a form is played (local player)

The human's path (docs/re/play_as_human.md, user-verified 2026-12-10) generalised:

1. **Spawn.** The config is spawned on the client's in-process game server by the human player code
   (`SetHumanPlayer(true, config)` + `RespawnHumanPlayer`), next to the Na'vi. No human parts are
   written for a form (`SetHumanPlayerLook({})`): a creature has no graph list to rewrite.
2. **Drive (server thread).** Ground forms (non-humanoid): `DriveForm` (section 10): the server agent
   placed `behind` metres behind the Na'vi every tick (blended, `CallPlace`, which keeps the move
   request), its gait from a native move order kept ahead of the Na'vi at its speed; teleported only
   on a 40 m jump. Humanoid forms keep the human's move orders (teleported 8 m behind).
   The form's server agent has its phantom bodies taken out every tick (`DisableFollowerPhantoms`): a
   thanator beside us pushed our character. Every form's NPC is **tamed** every tick (`TameFormNpc`,
   section 7): brain off, DoNothing order, the player's faction. Flying forms: no move orders; the agent is placed on the
   Na'vi (raised by `hover` while the Na'vi is on foot) and `DriveFormFlight` sets its flight state
   (section 3).
3. **Attach (main thread, `FormsFrame`).** Once the form's client replica is animated
   (`AnimatedAgentOfEntity(server agent, our Na'vi)`), `SetFormFollow(replica, our Na'vi, server
   agent)`: the replica is placed on the Na'vi before and after each of its animation updates, the
   Na'vi is hidden (visibility hook, render hook), the ground snap skips the replica, the camera hook
   is on with the form's ratios (then from its measured size, section 8), the capsule is resized. **No bone retarget**: the replica's own
   graph is untouched (no aim, speed or weapon variables held), it plays its own locomotion from the
   move orders' motion plan (section 10). 25 s without a replica: back to the Na'vi.
4. **Humanoid forms** (`human_*` that are not AMP suits or vehicles, `rda_soldier_*`): the human path
   exactly (`retarget <replica> local 0.72`, `s rfollow human me`, `retarget switch weaponhand on`,
   `capsule human on 0.667 0.75`), only the replica found by entity instead of by registered look.
   The Human.play human itself is unchanged (`PlayHumanWithLook`), except that it first takes over
   from a form (`YieldFormToHuman`: the NPC is made again as the human).
5. **Back to the Na'vi** (`form off`, `Character.setForm(null)`): follow off, retarget off, capsule
   back, camera ratios back to the human's, human motion values back, the NPC despawned.

A form replaces a human and a human replaces a form, both directions without a relaunch.

## 2. Playable configs

All 1809 NPC configs of the game are listed in `docs/re/npc_configs.txt` (GUID, address, name; the
client reads the same database at runtime: `NpcConfigNames()`, the console's `form` checks names
against it). Small fauna (butterflies, fish, small birds) are **not NPC configs**: they are ambient
flock systems, nothing to spawn as a form.

Kinds and the values `FormSpecFor` gives them (capsule = ratios of the Na'vi's stand/crouch capsule,
camera = ratios of the game's third-person distance / anchor height / shoulder; clamps: capsule height
0.35-1.3, radius 0.5-2.0, camera distance 0.5-3.0, height 0.3-2.5). `form <config> <scale>` overrides
capsule and camera with one factor.

| Kind | Configs (examples; alias) | Ground / flying | Humanoid | Capsule h / r | Camera d / h / sh | Speed, behind, hover |
|---|---|---|---|---|---|---|
| Human | `human_resistance_male` (`human`), `human_resistance_*`, `rda_soldier_grunt` (`soldier`), `rda_soldier_*`, `human_soldier_amppilot` | ground | yes (retarget) | 0.667 / 0.75 | 1.0 / 0.65 / 0.85 | 6.5 m/s, 1 m |
| AMP suit | `human_ampsuit` (`amp`), `human_ampsuit_light/_rifleman/_grenadier/_shotgun/_flamethrower/_toxic`, `rda_ampsuit_*` (209 configs), `dlc_resistance_ampsuit`, `prototype_amp_light` | ground | no | 1.15 / 1.6 | 1.35 / 1.2 / 1.2 | 8 m/s, 2 m |
| Small ground | `wildlife_hexapede` (`hexapede`), `wildlife_viperwolf` (`viperwolf`), `wildlife_meerdeer`, `wildlife_hyperdeer`, `wildlife_landbat`, `wildlife_hovercheetah`, `wildlife_crawler_chameleon`, any `_young` | ground | no | 0.55 / 0.9 | 0.8 / 0.45 / 0.4 | 12 m/s, 1.2 m |
| Big ground | `wildlife_thanator` (`thanator`), `wildlife_direhorse` (`direhorse`), `wildlife_sturmbeest` (`sturmbeest`), `wildlife_hammerhead`, `wildlife_mastodon`, `wildlife_bully`, `wildlife_armoredprey`, `wildlife_zakru_*`, `wildlife_gentlegiant`, `wildlife_soundcolossus` | ground | no | 1.0 / 1.8 | 1.6 / 1.1 / 0.9 | 15 m/s, 3 m |
| Flying creature | `wildlife_banshee_donothing` (`banshee`, `ikran`), `wildlife_banshee*` (58), `dlc*_wildlife_banshee_*`, `wildlife_aerialpredator*`, `wildlife_tetrapteron_*`, `wildlife_windray*`, `wildlife_chiroptera*`, `wildlife_medusa_*` | flying | no | 1.0 / 1.3 | 1.7 / 1.25 / 0.5 | 20 m/s, 2.5 m, hover 2.5 m |
| Aircraft | `rda_samson` (`samson`), `rda_samson_*`, `dlc_resistance_samson_*`, `rda_scorpion` (`scorpion`), `rda_scorpion_*`, `rda_dragon` (`dragon`), `rda_wyvern_*`, `human_samson`, `human_scorpion`, `human_dragon`, `human_helicopter`, `human_flying_base` | flying | no | 1.0 / 1.6 | 2.6 / 1.8 / 0 | 25 m/s, 4 m, hover 5 m |
| Na'vi NPCs | `navi_rainforest_*`, `avatar_*` (355 with `navi_`) | ground | no (same skeleton, own animation) | 1 / 1 | 1 / 1 / 1 | 12 m/s, 1.5 m |
| Others | `rda_hellhound_*`, `rda_skelsuit_*`, turrets, weak points (`*_weakpoint_npc`), test dummies | ground (defaults) | no | 1 / 1 | 1 / 1 / 1 | not recommended |

Any config's own AI is switched off (section 7), hostile ones included (`*_feral`, combat AMP
suits): they neither wander nor attack. The passive variants (`wildlife_banshee_donothing`,
`*_friendly`, `*_no_aggro`) remain the safer picks for anything section 7 does not cover (a config
whose agent class has another faction setter: traced "faction NOT set").
Avoid `*_weakpoint_npc`, turrets, `*_dead`/`*_dying`, `*_codex` (UI models) and bosses.

## 3. Flying forms

Static RE (2026-12-10, old build decompiled, new-build RVAs spot-checked; nothing run in game yet).

**What puts an NPC in flight [code, high].** One byte, `*(u8*)(*(agent+0x1A0)+2)` (1 flying), set at
spawn by `CreateNpcAgent` from the config, and by take-off/landing; it is replicated to the client
(NPC block receiver, field +0x48). The take-off action's Update (old `0x141344050`) switches to flight
with: the flag 1, `SetNavLayer(npc+0x370, &1)` (`npc = *(agent+0x690)`, new `0x141F658E0`, writes
`+0x2438`: 0 ground, 1 flying), and the spawn record's layer `rec+0xF8 = 1` (`AgentToRecord`, new
`0x140D7A420`). Landing state `*(int*)(*(npc+0x58)+0x160)`: 0 not set, 1 landing, 2 grounded,
3 hovering, 4 take-off (replicated as `NPCLandingState`).

**How it is animated [code, high].** On the client, the NPC controller (vtable `0x1462952B8`) moves a
wild banshee into its `NPCFlyingUnMounted` context (id 0x15, vtable `0x146295E00`, transition
condition new `0x143B010C0`) when the replica's flag is set and it is not ridden. That context's
Update (new `0x143AEABD0`) writes `FlyingStateMode`, `NPC Speed`, the wing flaps (from the speed it
measures), `PitchVelocity` and `MoveDirection` every frame, and the usual locomotion writer adds
`MovementSpeed`/`RateOfTurn`. So the placement we already do every frame is its input: no variable
written by us. Aircraft (config `+0x210 == 0x1A`) get the "Flying Rotary" context (id 0x16), whose
Update does nothing: their rotors are not animation variables (open).

**What the code does.** `DriveFormFlight` (server thread, every tick after `PlaceAgent`) does the
take-off action's three writes whenever the flag is 0. On the client, the form's replica (ours and the
remote ones) gets its flag held at 1 before each animation update (`HoldReplicaFlying`), against a
replication frame writing 0. Move orders are not used for flyers: the VA move order (old `0x14125DEF0`)
flies with the plain `PushMoveTo` once the layer is 1, but it would animate only the server agent;
`PushFlyTakeOff`/`PushFlyLanding` (new `0x1409C3F20`/`0x1409C3580`) exist and are not used.

**Live checks.** (1) the replica's context (`ctrl+0x1C0`) becomes `0x146295E00` and flaps play;
(2) the flag does not flicker; (3) pitch/roll visible by itself, or `RollAngle` (+0xB14) / `MountPitch`
(+0xA94) must be written, e.g. copied from our ridden ikran (its writer new `0x14413EC50`); (4) the
samson/scorpion/dragon `+0x210` values and their rotors; (5) a landing state (4 then 1) for clean
air/ground switches. The variable list is in the RE scratch notes (`NpcVariable` names:
`FlyingStateMode`, `WingFlapProgress/Type`, `PitchVelocity`, `RollAngle`, `MountPitch`, `IsLanding`,
`HeightToGround`, `NPCLandingState`, `AltitudeAboveLandingPoint`, `NPC Speed`, `IsGrounded`).

## 4. Remote players and the wire

`PlayerEntity` gains one owner-written field, `PlayerForm form` (72 bytes: a 64-byte config name, a
flags byte with `kFlying`, a capsule scale), delta-serialized like `weapon` and `mount`: it costs
nothing until it changes. The owner's game writes it every frame from `GetLocalForm()` (a form being
spawned already counts; the Human.play human is sent as its config `human_resistance_male`, its
clothes in `humanLook`, section 13). A build without the field cannot talk to one with it: client and
server move together, as for any `PlayerEntity` change. Recordings (`recording_service`) do not record
it yet.

Each receiving game (`SetNativeForms` from `Application::SyncPlayers`, `_nativePlayers` path):

- `SanitizeForm`: a terminated name of `[a-z0-9_']` naming a config of its own database, else the
  Na'vi (a malicious client cannot make others spawn arbitrary data; it can make them spawn any
  NPC config, which `form` allows anyway).
- Server thread (`FormsServerTick`): the config spawned at the player's shown pose, driven there by
  `DriveFormNpcTo` (section 10, same driver as ours, on the replicated pose and velocity) for ground
  forms; placed (+hover on foot) and `DriveFormFlight` for flying ones; phantoms out; despawned
  when the player leaves or changes form. A config that fails to spawn is retried every 10 s.
- Main thread (`FormsFrame`): the form's replica found by entity, laid over the player's own character
  replica (`ReplicaOfPlayer`) before and after each of its animation updates (`FormsBefore/AfterUpdate`
  from the animation hook), the player's character hidden (`SetReplicaHidden`); the character keeps
  being driven by the existing remote movement (on-foot and flying blocks), so the form goes where it
  goes. Up to 32 forms laid over at once.

## 5. Entry points

- Console: `form <config|alias> [flying|ground] [scale]`, `form off`, `form` (state, ours and the
  others'). Aliases: `amp`, `hexapede`, `viperwolf`, `thanator`, `direhorse`, `sturmbeest`, `banshee`,
  `ikran`, `samson`, `scorpion`, `dragon`, `human`, `soldier`; a bare kind name also tries `wildlife_`,
  `rda_`, `human_` in front.
- Client script: `Character.setForm(name | null, {flying, scale}?)` -> a line saying what happens;
  `Character.getForm()` -> the config or `null`.
- Server script: `Players.setForm(player, name | null, {flying, scale}?)` (`ScriptCommand "form"`, run
  by the player's console on its main thread), `Players.getForm(player)` (the replicated field).

## 6. Test plan (live, no relaunch: deploy the game module and the client, then the console)

Since section 7: run the AMP away from bases first (RDA NPCs will fight it, as they fight the player).

1. `form amp` - an AMP suit spawns beside us, within ~3 s the Na'vi disappears and the suit stands on
   its place; walk, run, stop: the suit walks/runs with its own animation, no T-pose; the camera is
   farther and higher; `capsule` shows the stand entry at ~1.15x. `form off`: the Na'vi is back, the
   capsule entries 0/1 are the game's again (`capsule`), the camera is the game's.
2. `form hexapede` - small capsule (`capsule`: ~0.55x), low close camera; walking under low branches.
3. `form thanator` - nobody pushed (phantoms out); check whether it attacks anything (section 2).
4. `form banshee` on foot - hovers 2.5 m above the Na'vi; then `summon 0` and fly the ikran: the
   banshee is where we fly; does it show its flight animation (section 3)? `form samson`: same.
5. Human after a form and back: `form amp`, then the human creator's "Play as this human" - the
   human comes (made again), arms retargeted as before; `form hexapede` - the human goes, the hexapede
   comes; `form off`.
6. Two clients: client A `form thanator`; client B sees a thanator walking where A walks, A's Na'vi
   hidden; A `form off`: B sees A's Na'vi again and the thanator gone. A on an ikran with
   `form banshee`: B sees the banshee where A flies.
7. Server: a resource calling `Players.setForm(p, "amp")`, `Players.getForm(p)` (-> `human_ampsuit`
   a moment later), `Players.setForm(p, null)`.
8. Human.play clothes (section 13): see the test steps there.
9. Reloads: a form up during a game module reload - the local form's NPC is despawned as the human's
   is (Keep slots); remote forms' NPCs are not (TODO).

## 7. Forms under our control: brain, order, faction (static RE 2026-12-11; old build addresses
ported to the new one with tools/re/port.py)

**Live symptoms (2026-12-10).** `form hexapede`: the replica, laid on the player, played grazing and
wandering; the trace showed the hexapede's server agent getting our move order and then running
*away*, 6-9 m within a second of each 8 m teleport, again and again (it fled the Na'vi it followed).
`form amp` at the Resistance HQ: the player died at once, again and again; shot impacts landed on the
AMP replica (laid over the player), and the AMP's server agent walked off by itself with no order of
ours (`order 0`, 2-6 m in a second).

**Cause [code + trace].** Both NPCs kept their own brain. A spawned NPC is driven by its record's order
(none = its behaviour tree) and its perception (`npc = *(agent+0x690)`, `perc = *(npc+0x2848)`): the
hexapede (prey) perceived the player and fled; the AMP suit (RDA config) perceived a hostile Na'vi at
point blank and fought, its shots hitting its own replica laid over that Na'vi. The faction fix tried
first (`SpawnNpcAt(..., factionOf)`) could not work: **SpawnNPC's "faction" argument is not a faction.**
The record ctor (old `0x14117C2E0`) stores request `+0x40` at `record+0xF8`, which is the nav layer
(0 ground, 1 flying: the take-off action writes 1 there, section 3); the "faction" name in spawn.md and
locomotion.md 4 was a guess. Passing the human's value gave every form the ground layer (and a flying
one too); it is ignored now, each config spawns with its own.

**What the brain is [code].** `Perception::Refresh` (old `0x140C24A90`, new `0xC24AB0`) enables the
NPC's AI modules only when `perc+0x58` is set **and** the record's order does not "control the agent"
(order vf `+0x28`); otherwise it clears the module bits (`perc+0x59`) and takes the agent out of the AI
update list (`0x140C1DAA0(list, agent, 0)`). `SetOrder` (old `0x14126A310`, new `0x126A330`) calls it
whenever that answer changes. The DoNothing order (vtable `0x1459E1D40`, same RVA in the new build,
0x38 B; builders: script node old `0x1411C5CD0`, record ctor reqType 2) answers with its byte `+0x30`,
which both builders set to 1, and never ends (Update returns its status 0).

**Faction [code].** Agents compare `*(agent+0x488)`, a pointer to faction data (GUID at +0, relation
table at +0x30, lookup `0x141D359C0`): server `IsFriendly/IsHostile` (server agent vtable old
`0x145975C38` +0x260/+0x268) = that relation, unless both NPCs share a party (`npc+0x27B0`). The setter
is the server agent vfunc `+0x250` `SetFaction(agent, faction*)` (old `0x140D706F0`, new `0xD70710`):
it sets `+0x488`, notifies, and writes the faction GUID into the replicated agent state, so the client
replica gets it too (play_as_human.md 2.3).

**The fix (`TameFormNpc`, server_world.cpp; server thread, every tick, only acts on a change).** For
our own form (`SetHumanPlayerTame(true)` from `PlayForm`, off for the Human.play human) and every
remote player's form NPC (`FormsServerTick`):
1. brain off: `perc+0x58 = 0` + `Perception::Refresh` (`CallPerceptionOff`, what
   `Script:AgentDisablePerception` does), again whenever the byte is back;
2. the DoNothing order on its record (`SetOrder`, a 0x38-byte order built as the game builds it, `+0x30 = 1`),
   again whenever the record has another order: the brain stays off whatever re-enables perception;
3. the player's faction: `SetFaction(agent, *(player server agent+0x488))` through the vtable slot,
   only when the slot is the setter read above (else traced "faction NOT set"). The Resistance then
   treats it as the player, the RDA fights it, it is the player's friend.
Our locked move orders are then its only actions: walk/run/stop come from its own locomotion as for
the human. Its collision was already out: server agent phantoms every tick, the replica's after each
of its updates (retarget.cpp `RetargetAfterUpdate` / `FormsAfterUpdate`).
Trace: `forms: agent … tamed: brain off, DoNothing order, player's faction` once, then only if the game
undid something.

## 8. Camera from the form's size

Fixed per-kind ratios put the camera inside the AMP and too close to the hexapede. Now, for
non-humanoid forms (no hand-given scale), the replica's drawn height is measured (`DrawnHeight`: its
highest bone over its lowest) for 3 s after it is attached, the largest kept, and the Na'vi's once at
attach (fallback 2.8 m, its standing capsule). The camera hook (`SetHumanCameraFormSize`) then
derives, from the game's own values every frame (so aiming, sprint and the other presets still act):
- anchor height = game's × H/Hn: the game's 2.2-2.3 m is ~0.8 of the Na'vi's 2.8 m, so ~0.8 H;
- shoulder = game's × clamp(H/Hn, 0.3, 1.5);
- distance = game's + 1.6 m per metre the form is taller than the Na'vi, never shorter than the
  game's (a small form keeps the Na'vi's distance, seen from lower) nor than 2.5 m unless the game's is;
- safe point (start of the camera's collision sweep) at least 0.4 m above the form's top: inside the
  form, the sweep hits the replica's own shapes and pulls the camera into it [inferred: the human
  puppet did this when the safe point was lowered]. The ratios of section 2 stay the fallback
  until the height is read. `form` prints the measured heights.

## 9. Open points

- Ground forms placed with the player and animated by the plan (section 10): not yet run.
- Not yet run (2026-12-11): the brain switch on wildlife (idle when stopped is expected from its own
  graph, as for the human whose order is given back), the AMP's faction, the size camera.
- Riding with a flying form, our own ikran is hidden under it (`LocalMountAgent` through the parked
  replicas' visibility hook): to check live that nothing of it shows (rider attachments, saddle).
  Remote riders' ikrans are still drawn under their flying form.
- Remote form NPCs survive a game module reload (no Keep slots for them).
- The Human.play human's clothes are replicated (section 13): not yet run with two games.
- Forms take damage and hits as NPCs on other games? Only the player's hidden character is the
  PvP target (pvp.cpp); hits land on its (hidden) capsule, not on the form's body.

## 10. Ground forms: placed with the player, animated by the plan (2026-12-11)

**Live result before (2026-12-11, `form hexapede`, tamed).** "Not smooth at all, no animation
transitions." Trace: the hexapede's server agent, driven only by move orders, trailed the running Na'vi
by 4-8 m and was teleported ("8.2 m behind: teleported") every 1-2 s; stopping worked.

**Why [code, docs/re/human_animation.md 0-2; inferred for the replans].** An NPC replica's locomotion
(walk/trot/run clips, starts, stops, move-turns and their blends) is played from the **motion plan** the
server's movement component builds for a move request and replicates; with no request the graph stays
in its Idle segment, and variables we write do not start a gait (the human puppet "idled and slid",
2026-11-18). `CallTeleport` (movement vfunc +0xC8) **cancels the request**: each teleport dropped the
plan and the next order planned anew from a standstill, so the replica popped to idle and restarted
its start clip every 1-2 s. The lag itself: the creature's plan accelerates and turns at its own rate
and the old order speed only caught up with a gap. Retargeting every tick (the human's way) also asked
for a new plan every tick. The client replica's *position* was never the problem: it is laid on the
Na'vi every frame (section 1.3).

**Choice.** Of the options (drive the replica's animation variables like the mount copies; raise the
order speed and lead; place the server agent and keep the plan), only the plan gives the native
blending: mounts are animated by copying a block of variables from a game where the mount is ridden
natively, which a form has nowhere. Raising speed/lead alone leaves the lag (the plan's acceleration
and turns) and the teleports. So the server agent is now **placed with its player every tick** with
`CallPlace` (`SetPosition` + `SetHeading` + the path follower's pose `mc+0x248/+0x254` + matrix sync),
which does **not** cancel the request [code], and the order only feeds the plan.

**`DriveForm` (server_world.cpp; ours from `UpdateHumanPlayer`, the others' from `DriveFormNpcTo`).**
Per tick, from the player's position, heading and smoothed velocity:
- moving (> 0.6 m/s, standing again under 0.3 m/s): the agent blended (time constant 0.12 s) towards
  `behind` m behind the player along its way (no heading: the plan turns it); its order's goal
  `max(0.8 s x speed, 3 m)` ahead of the player, speed = the player's (0.8 to the form's top speed, the
  placement makes up the rest), no facing. Re-planned (`CallRetarget`) only when the goal comes within
  `behind + lead/2`, the way turns by > 20 degrees or the speed changes by > 15 % (at most every 0.15 s);
  a new order (`CallPushMoveTo`) only when none runs. A goal off the nav-mesh: a nearer one, else
  placement alone;
- stopping: one order to a point 1-4 m ahead on its way (0.3 s at its last speed), ending facing as the
  player faces (its native stop), given back (unlocked) once there, ended, or after 3 s, so that it
  idles natively. Standing, it is not placed, but blended back when more than `behind` + 4 m off;
- teleported only for a jump of 40 m or 12 m in height (fast travel, respawn).

**Trace (once a second).** Server: `form drive: our form L m from its player (max M), player S m/s
moving|stopped|standing, order O m/s (action A state N), X orders (Y new), P plans, T teleports,
placed C m/s` (C: how much the placement corrects per second; near 0 = the plan moves it by itself;
P: request ids seen, i.e. plans the game made). Client: `form anim: <config> replica R: MovementSpeed,
IdealSpeed, NPC Speed (1 idle, 2 walk, 3 run, 4 sprint), RateOfTurn, MotionEventType`.

**Live checks.** `form hexapede`, then walk, run, sprint, stop, turn while running:
1. `form drive` lag stays about `behind` (1.2 m), `teleports 0`; `plans` a few per second while running,
   not one per tick (30); `placed` well under the speed (the plan moves it).
2. `form anim`: IdealSpeed / NPC Speed follow the gait (walk -> run), MovementSpeed close to the
   player's speed; on stop MotionEventType changes and NPC Speed goes to idle.
3. Visually: start, run, stop clips blend; no pop every 1-2 s. If each retarget restarts the gait
   (`plans` high and the legs reset), raise the retarget thresholds (`kFormLeadSeconds`, the 0.94 cosine);
   if the plan fails (`action ... state 0/1` with `new` counting up every second) the placement is
   fighting the follower: the same with `CallPlace` only every few ticks.
4. `form thanator` (big, 15 m/s), `form amp` (8 m/s): the same lines; a slower top speed shows as a
   larger `placed`.
5. Two clients: the other's form (`player N's form` lines) the same.
Known limits: turning in place is drawn as the Na'vi's heading (the replica is laid with it), not a
turn clip; jumps and climbs are the Na'vi's own (the form is placed on it, no clip).

## 11. Ground forms animated directly (2026-12-11; built and deployed, not yet run)

**Live result of section 10 (2026-12-11, hexapede).** `form anim`: MovementSpeed followed the plan
(0 → 9.8), IdealSpeed 12, NPC Speed 0, RateOfTurn ~0 in turns; the gait ran on for seconds after a stop;
no turn clip; `form drive` showed the server agent 5-37 m behind the player.

**What the hexapede's graph reads** (docs/re/creature_animation.md): 49 bound variables, among them
MovementSpeed, RateOfTurn, TurnAngle, Acceleration, MovementDirection(+LookAhead), MotionEventType /
CountDown, Entry/ExitSpeed, AnimationDuration, Displacement*. IdealSpeed and NPC Speed are **not** in
its graph (the 12-11 trace read dead values). They are written every frame by the client NPC controller
(slot 15) from its client path follower when a plan runs, else from the replica's measured motion; our
animation-update hook runs after that writer, so a write there is what the graph uses that frame.

**Code (forms.cpp, server_world.cpp, retarget.cpp `DrawnPoseChange`).** Test switches through the
console's `form` (one word after `@`, parts split by `:`):
- `form @direct:on` - the form's server agent only placed on its player every tick (`CallPlace`, its
  heading), no move order, so no plan reaches the replica: MovementSpeed is then the replica's measured
  speed = the player's (it is laid on the player). `@direct:off`: DriveForm's orders (section 10).
- `form @drive:on` - every frame before the replica's update: MovementSpeed = the player's smoothed
  horizontal speed, RateOfTurn = its heading rate (deg/s; `@turnsign:-1` flips it), Acceleration,
  MovementDirection and LookAhead = its way. Measured on the Na'vi's client agent (FormsFrame).
- `form @f:<var>:<v>`, `@i:<var>:<n>`, `@v:<var>:<x>:<y>:<z>` - hold any named variable of the target
  every frame; `@clear`; `@target:<agent>` (any client NPC, e.g. `ca` from `pick`; `0` = our form).
- Probe, traced once a second: `form anim probe: replica … pose P m/s | MovementSpeed … RateOfTurn …
  event … countdown … entry … exit … duration … NPCState … | drive on|off: player S m/s, turn T deg/s`.
  P = how fast the bones move in the body (mean over bones, heading-free): idle ~0.0x, a gait several
  times more. `form @probe` prints the last value.

**Tests (live; the first three need nobody to move).** `form hexapede`, wait for "attached", then:
1. `form @direct:on`, `form @probe` twice 2 s apart: idle baseline P0.
2. `form @f:MovementSpeed:2`, wait 2 s, `form @probe`; then 5, then 10. P rising with the speed =
   speed alone drives the gait (then go to 4). Flat = a start event is needed: try
   `form @i:MotionEventType:<n>` with `@f:MotionEventCountDown:0.3` for n = 1..20 (event enum in
   human_animation.md 1.1: 3 START_ENTRY, 5 STOP_ENTRY in that list's order) and watch P.
3. `form @clear`, `form @f:RateOfTurn:90` at MovementSpeed 0: a turn-in-place clip shows as P > P0.
4. `form @clear`, `form @drive:on` (with `@direct:on`). The user walks, runs, sprints, stops, turns in
   place and while running: the hexapede's gait follows the speed with no lag, stops when the player stops,
   leans/turns with the turn rate (else `form @turnsign:-1`). Trace lines `form anim probe` and
   `form drive` (lag 0, 0 orders).
5. `form @drive:off`, `form @direct:off`: back to section 10.
Remote observers are not driven yet: their copy of a form gets DriveForm's direct placement only when
their game has `@direct:on` too (the switch is per game); the per-follower drive is the next step once
test 4 works.

**Live 2026-12-12.** Variables alone: nothing animates (MovementSpeed, events, RateOfTurn held). The gate
is named graph states (creature_animation.md 3b). The drive now also requests them on the target:
`WalkStart` when the player starts (> 0.7 m/s), `Ready` 0.6 s later (the loop), `Walk_Stop` when it
stops (< 0.35 m/s), `Ready` 0.9 s later; traced `form anim: <state> requested`. Change them with
`form @states:<start>:<loop>:<stop>:<idle>[:<loop s>:<idle s>]` ("-" = none); one state by hand:
`form @state:<name>`. The pose probe does not detect a gait (judge by eye).

**Live 2026-12-12 19:05.** State requests from the main thread were taken (`A+0x138` queue, our replica's
`A`, nothing else requests idle meanwhile: call trace) but nothing animated. Now (19:08 build): the drive's
and `@state`'s requests are made inside the replica's own animation update (its job thread), as the plan's
segments make them (`@reqthread:main` for the old way), and the values a native segment writes with its
state are written every frame (`@segvars:off` to stop): start AnimationDuration 1.13 + ExitSpeed, loop
AnimationDuration 2.77, stop AnimationDuration 1 + EntrySpeed + DisplacementHorizontal 1.56, idle 0.

**19:14 build: `form @plan:on`** (docs/re/creature_animation.md 6): native plan kept on the player (agent
placed on it, goal ahead, MoveComp::Stop on stop) + our speed/turn over the plan's values. `@drive:off`
keeps the plan without our values; `@plan:off` back to DriveForm.

## 12. Status (2026-12-12): parked

Forms are set aside. Humanoid forms (AMP suit) are untested since the tame fix. For creatures, none
of the modes gives a native result:
- move orders (DriveForm, `@plan`): the gait plays but lags the player, drifts and slides; the head
  scans the player;
- direct animation variables and named state requests (`@drive`, `@state`): the graph stays idle
  without a native plan;
- `@pilot` (the creature is driven by native orders from the player's movement, the Na'vi follows):
  works under a scripted intent, but the creature's orders end when the Na'vi stands in its way, so
  the Na'vi trails 3 m behind (camera off the creature); not judged by the user.
Next step if resumed: read the raw move input instead of the Na'vi's displacement, and find the NPC
avoidance that cancels the orders, so the Na'vi can sit on the creature (`@pilot`).

## 13. The Human.play human's clothes on other games (2026-12-12; built, not yet run)

Before, other players saw a Human.play human as `human_resistance_male` wearing that config's own
outfit. Now its clothes ride the player entity and every game builds that human with them.

**Wire.** `PlayerEntity::humanLook` (`PlayerHumanLook`, shared/features/player/player_data.h, 388
bytes, owner-written, delta-serialized like `form`): up to 8 short gear names of 47 characters, in
the game's order (mask, trousers, skin layer, top, hair). The owner's core writes it every frame from
`Game::GetLocalHumanLook()` (set by `PlayHumanWithLook`, emptied by `StopHumanPlayer` and when a form
takes over); late joiners get it with the entity's state like any field. Client and server must be
rebuilt together (a `PlayerEntity` change).

**Checks.**
- Server (`ServerPlayer::SanitizeState`, every update): `PlayerHumanLook::Sanitize`: a part must be
  terminated, `[a-z0-9_]`, start with `g_rst_upperbody_`, `g_rst_lowerbody_`, `g_hmn_mask_` or
  `hmn_hair_` (the creator's kinds; no paths, no body), at most 8; bad parts dropped, unused bytes
  zeroed. The form's name is terminated there too.
- Receiver (`SetNativeForms(forms, humanLooks)`, main thread): the same `Sanitize`, then
  `KnownLookParts`: every name must be in this game's gear catalog (`ScanLookCatalog`, the loaded
  variant tables; scanned once on the first replicated look, about a second, then again every 10 s
  while empty and at most 3 more times 30 s apart for unknown names). One unknown name and the whole
  look is refused (the config's own outfit; trace `human look: a replicated look refused`): a look
  missing its skin layer draws a human without torso. A look is used only with a humanoid form.

**Applying it.** `FormsServerTick` (game server thread) spawns the player's form NPC as before; with
a look, in the same tick, `SetEntityLook(guid of the spawned agent, ExpandLookParts(look))`, the hook
on the visual build (docs/re/human_looks.md) then builds the replica with those parts, as for our own
human. New clothes (a different list) or a new config: the NPC is despawned and spawned again with
them (the look is only read when the replica is built). On despawn the entity's look is forgotten.
Trace: `forms: player N shown as human_resistance_male (with its player's clothes)`, then
`look: agent ... N of M parts written over K`.
Also fixed: a form that failed to spawn was retried every tick instead of every 10 s (its state was
dropped as "changed").

**Test.** Two games: A `/character` as a human (or the F8 human creator), B sees A's human with A's
skin, trousers, top, mask and hair; A changes clothes: B's copy is made again (~1-2 s) with the new
ones; B joins after A is a human: B sees the clothes at once. One game: `/bot follow` then
`/bot form`: the bot copies our form and clothes (server `BotModule`, `/bot form off`), so our own
game shows a second human, built by the remote path, wearing our clothes 3 s behind us.

