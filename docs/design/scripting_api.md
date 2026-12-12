# Scripting API for gamemodes (2026-12-10)

Goal: a server creator writes deathmatch, capture-the-flag or roleplay as a resource (`resources/<name>/`,
JavaScript), without C++. The model is FiveM's: **the server decides**, each player's game carries it out.
Names follow the existing globals (`World`, `Security`, `Character`, `Hud`...): one global per domain,
camelCase methods, plain objects and arrays as values, positions as `[x, y, z]` or `{x, y, z}`, headings
in radians (yaw, 0 = +z).

Status of each entry:

- **exists**: in the build now (this document's commit adds the ones marked *new*).
- **easy**: wraps C++ the mod already has; not written yet.
- **RE**: needs reverse engineering of the game first.

Examples: `resources/examples/deathmatch-lite` and `resources/examples/ctf` (capture the flag, the flags carried
with `World.attachProp`); neither is started by default, see their headers.

## 0. Rules

- **Authority.** Every state change of the world or of a player is a server call. A client script only
  acts on its own game (its UI, its camera, its own look); it never changes another player. A server
  call to a player's game goes as an RPC to that game alone (`PlayerAction`, `Damage`, `ScriptCommand`),
  and the security module is told to expect what it causes (teleport and heal grants,
  `features/security`), so the movement checks do not flag it.
- Client events up (`Events.emitServer`) are requests: the server script checks them (admin,
  ownership, distance) before acting, as `resources/enemies` and `resources/inventory` do.
- A player argument is a `Player` object (what events hand out) or its id. Calls on a player who left
  answer `false` / `null`, they do not throw; bad arguments throw a `TypeError`.
- Scripts run on the script thread; the natives that change entities post the change to the server's
  tick (`Server::PostToTick`): an id returned (npc, prop) is valid at once, its entity comes a tick later.

## 1. Already there (Framework builtins and the mod's first globals)

| Server | Status |
|---|---|
| `Events.on/once/off/emit`, `Events.onClient(name, (player, payload))`, reserved `resourceStart/Stop`, `consoleCommand`, `playerVoiceStart/Stop` | exists (Framework) |
| `playerConnect`, `playerReady`, `playerDisconnect` (player) | exists (mod) |
| `player.id`, `.accountId`, `.position`, `.emit(event, json)`, `.kick(reason)`, ping, nametag setters (`setNametagText`, `setNametagColor`, ...) | exists (Framework `Player`) |
| `Chat.sendToPlayer(player, text, opts?)`, `Chat.sendToAll(text, opts?)` | exists (Framework) |
| `Voice`, `Exports`, `Messages`, `Vector3`, `Quaternion`, `Color` | exists (Framework) |
| `World.spawnNpc(config, pos, heading?, {respawn}?)`, `World.removeNpc(npc)`, event `npcDied(npc)` | exists |
| `Security.isAdmin(accountId)` | exists |

| Client | Status |
|---|---|
| `Events.emitServer`, `Events.on(...)` (server's `player.emit`), `chatSend` | exists (Framework) |
| `Web.createView/...` (CEF pages), `Key.bind(key, "down"/"up", fn)`, `Chat`, `Nametags`, `Fonts` | exists (Framework) |
| `Character` (look, catalog, item colours, `setForm(name \| null, {flying, scale}?)` / `getForm()`: play an NPC config, docs/design/forms.md), `Human` (play as a human), `Camera.portrait`, `Hud.setVisible/setPiece`, `Inventory` (harvest capture, sync), `WorldMap.teleportToMarker()`, `Native.call` | exists |

## 2. Players (server: `Players`)

| Call | Status | Notes |
|---|---|---|
| `Players.all()` -> `[Player]` | exists, *new* | every PlayerEntity (the test bot and replays included) |
| `Players.get(id)`, `Players.byAccount(accountId)`, `Players.byName(prefix)` | exists, *new* | `null` when none |
| `Players.getName(p)`, `getPosition(p)` -> `{x,y,z}`, `getHeading(p)` | exists, *new* | the replicated state |
| `Players.getHealth(p)` -> `{health, max}`, `isAlive(p)` | exists, *new* | the server's health under `health_check: enforce`, else as the player's game reports it (negative: not known yet); docs/design/health.md |
| `Players.teleport(p, pos, heading?)` | exists, *new* | `PlayerAction::Teleport` + teleport grant |
| `Players.heal(p)` | exists, *new* | `PlayerAction::Heal` + heal grant |
| `Players.revive(p, pos?, heading?)` | exists, *new* | `PlayerAction::Revive`: back to life there (healed when alive) |
| `Players.respawn(p, pos, heading?)` | exists, *new* | revive there when dead, teleport + heal when alive |
| `Players.kill(p)` | exists, *new* | the server's health to 0 first (enforce), then a `Damage` RPC larger than any health: the game's own death |
| `Players.damage(p, amount, attacker?)` | exists, *new* | `attacker` is credited with the death it causes |
| `Players.setHealth(p, value)` | exists, *new* | the server's value set at once (enforce; the game is corrected to it); the game's: damage down to it, or heal fully then damage (0.5 s later outside enforce). A real set needs a `PlayerAction::SetHealth` and `Game::SetAgentHealth` on the game's server thread: easy |
| `Players.giveWeapon(p, item)`, `giveAmmo(p, item, n)`, `giveItems(p, [[item, n], ...])` | exists, *new* | `ScriptCommand "give"`: item instance names (armory, catalog) -> `Game::GiveToMe` |
| `Players.setTeam(p, team \| null)`, `getTeam(p)`, `inTeam(team)` | exists, *new* | kept by the server per connection; C++ reads it with `ScriptApi::TeamOf` (for a friendly-fire rule) |
| `Players.removeWeapon(p, item)`, `setAmmo(p, item, n)`, `clearInventory(p)` | easy | `RemoveItemsOfType` on the game's server thread (appearance.h); must not fight the `inventory` resource's sync |
| `Players.setLoadout(p, items)` (per player) | easy | GameRules' loadout is per server today (features/rules) |
| `player.kick(reason)` | exists | Framework |
| nickname shown: `player.setNametagText(text)` | exists | the replicated `nickname` itself is construction-only: a rename needs a field (easy) |
| `Players.freeze(p, on)` | RE | no input or movement lock known; candidates: the player's controller state, a "cinematic" lock the game uses in cutscenes |
| `Players.setInvincible(p, on)` | easy | refuse the `Damage` forwarding server-side for that victim (features/combat) |
| `Players.getWeapon(p)` | easy | the replicated `PlayerWeapon` (type GUID; a name needs the catalog on the server) |
| `Players.setForm(p, name \| null, {flying, scale}?)`, `Players.getForm(p)` | exists, *new* | `ScriptCommand "form"`: the player's game plays that NPC config (creature, AMP suit, aircraft, human; short names `amp`, `hexapede`, `banshee`, `samson`...) instead of the Na'vi; the form comes back replicated (`PlayerEntity::form`) and every game shows it. docs/design/forms.md |
| `Players.setModel/look` | exists in part | the `roleplay` resource's looks (`SetLook` RPC); server-side setter: easy |

## 3. Entities (server: `World`)

| Call | Status | Notes |
|---|---|---|
| `World.spawnNpc / removeNpc`, `npcDied` | exists | |
| `World.getNpc(npc)` -> `{position, heading, health}` | exists, *new* | |
| `World.moveNpc(npc, pos, heading)`, `World.setNpcHealth` | easy | the editor's `MoveNpc` path (revision + `ForceState`) |
| `World.spawnProp(name, pos, heading?, {scale}?)` -> prop | exists, *new* | a `WorldPropEntity` not saved to world.json; name = a prop spawn info (`AvatarMP/props.txt`, or `AMP_<ID>` for ours) |
| `World.removeProp(prop)`, `World.moveProp(prop, pos, heading?)`, `World.getProp(prop)` | exists, *new* | a move is a new revision: each client spawns it again there (not a slide) |
| `World.setPropRotation(prop, quat)` | easy | `WorldPropEntity::rotation` is replicated already |
| `World.attachProp(prop, player, bone?, offset?)`, `World.detachProp(prop, pos?, heading?)` | exists, *new* | the prop carried by a player: `bone` a skeleton bone name (`"C_spine_04"`, `"R_handWeapon"`; the character's root when empty or unknown), `offset` `[x, y, z]` or `{position, rotation: [x, y, z, w]}` in the bone's axes. Replicated as `WorldPropEntity::attach` (a new revision on attach and detach); the server keeps the entity on the carrier for streaming and puts the prop down where the carrier was when they die or leave (before `playerDeath`), or at `pos` on `detachProp`. `getProp` answers `attachedTo` (player or `null`). Each game places its copy on the carrier's bone (`Game::AgentBoneWorld`, the bone of the animation instance times its world) and, as no move of a spawned prop is known, **spawns it again there** when it moved 0.15 m or turned, at most 10 times a second: steps and a possible blink, not a smooth follow. Smooth path, not made: set the client prop's render entity matrix every frame (`0x142E021C0`, as the held weapon, `docs/re/weapon_bone_attach.md`); the client prop is built by `HandlePropSpawnEvent` `0x14394C860` whose graph object spawn goes through virtualized code, so its render entity is not reached yet (lead: match its first matrix in the `SetEntityMatrix` hook) |
| `World.spawnMount(config, pos)`, mounts as entities | RE | mounts are the players' own (`PlayerMount`); a server-owned mount is a WorldNpc of a creature config with no rider path yet |
| Entity events: `npcDied` | exists | `propRemoved`, `npcDamaged(npc, player, amount)`: easy (`NpcDamage` RPC is seen by the server) |

## 4. World

| Call | Status | Notes |
|---|---|---|
| `World.setTime(hour \| null)` | exists, *new* | the console's `/time` (features/rules): one clock for everyone |
| `World.setWeather("good"\|"overcast"\|"clearing"\|"rain"\|"storm"\|"free")` | exists, *new* | `/weather` |
| `World.setPopulation("all"\|"none"\|"config"\|"<kind> on\|off")` | exists, *new* | `/population` |
| `World.getTime()`, `World.getWeather()` | easy | RulesModule state, needs a getter there |
| `World.setSpawn(pos, heading)` | easy | `/setspawn` |
| **Zones** `Zones.sphere(center, r)`, `Zones.box(cornerA, cornerB)` -> zone | exists, *new* | server-side, from the replicated positions, 5 checks a second |
| `Zones.remove(zone)`, `Zones.contains(zone, pos \| player)`, `Zones.players(zone)` | exists, *new* | |
| events `zoneEnter(zone, player)`, `zoneLeave(zone, player)` | exists, *new* | no leave on disconnect (`playerDisconnect` says it) |
| `Zones.forNpcs` (NPC enter/leave) | easy | same loop over WorldNpc entities |
| `Raycast` (client: `World.raycast(from, to)` -> hit) | RE | the game's physics query is not known yet (`docs/re/collision.md` has the shapes, not the query); `Game::GroundHeight(x, z)` exists for the vertical case: easy as `World.groundHeight(x, z)` |

## 5. UI (client: `UI`; server: `UI.<call>(target, ...)`)

The client calls draw on the overlay (ImGui, `features/script_ui`), above the game, while the player is in
the world. The server's `UI` has the same calls with a first `target` argument (a player, an id, an
array of them, or `null` for everyone); they go to each player's game as `ScriptCommand` and answer how
many games were told.

| Call | Status |
|---|---|
| `UI.notify(text, {duration=4, color})` toast, top right | exists, *new* |
| `UI.centerMessage(text, {duration=3, subtitle, color})` big centred message | exists, *new* |
| `UI.showText(id, text, {x, y, size, color, align})`, `UI.hideText(id)` on-screen text (x, y: 0..1) | exists, *new* |
| `UI.timer(seconds \| null, {label})` countdown, top centre | exists, *new* |
| `UI.marker(id, pos, {text, color, range})`, `UI.removeMarker(id)` 3D world marker with distance | exists, *new* |
| `UI.scoreboard({title, columns, rows} \| null)`, `UI.showScoreboard(on)` | exists, *new* (overlay table; a styled one is a `Web` view of the resource) |
| `UI.clear()` | exists, *new* |
| Web pages (menus, styled scoreboards, creators) | exists (`Web`, see `resources/roleplay`, `resources/inventory`) |
| `Hud.setVisible`, `Hud.setPiece` (the game's own HUD) | exists |
| Map blips `WorldMap.addBlip(id, pos, {icon, label})` | RE | the custom marker store is known (`docs/re/map_marker.md` §1, `mc+0x38`, 50 at most) but adding one the game's way (and an icon of ours) is not |
| `WorldMap.getWaypoint()` | easy | `Game::ReadMapTarget` |
| Game's own notifications (`Hud.notify` with the game's look) | RE |

Colours: `"#rrggbb"`, `"#rrggbbaa"`, `[r, g, b, a?]` (0..255) or `0xrrggbb`.

## 6. Audio / FX

| Call | Status |
|---|---|
| `Audio.play(sound, pos?)`, `Fx.play(effect, pos)` | RE: no sound or particle call of the game is known. A resource can play audio in a `Web` view today (exists). |

## 7. Events (server)

| Event | Status | Notes |
|---|---|---|
| `playerDamage(victim, attacker, amount, weapon)` | exists, *new* | every PvP hit the server forwards (features/combat); `weapon` = the attacker's held weapon type GUID (hex) or `null` |
| `playerDeath(victim, killer, weapon)` | exists, *new* | from the victim's replicated health reaching 0 (the server's decision under `health_check: enforce`); `killer` = the last attacker within 15 s (PvP hit or `Players.damage(..., attacker)`), else `null` (fall, NPC, `kill`) |
| `playerSpawn(player)` | exists, *new* | health known and above 0 for the first time, and after each death |
| `npcDied(npc)` | exists | scripts' NPCs |
| `zoneEnter`, `zoneLeave` | exists, *new* | |
| `playerKilledNpc(player, npc)` | easy | `NpcDamage` carries the shooter |
| `playerEnterMount / LeaveMount` | easy | `PlayerMount` changes in the replicated state |
| Cancellable damage (`return false` vetoes) | easy | `EmitReservedSync` before the forward (the packet thread would wait on scripts: measure first) |

## 8. Implementation map

- Server: `code/server/src/features/script_api/script_api.{h,cpp}` (Players, Zones, UI, World props/time/
  weather/population, the events), `core/script_world.cpp` (World NPCs, `getNpc`, Security),
  `features/world/world_module.cpp` (`SpawnScriptedProp`, `RemoveScriptedProp`, `MoveScriptedProp`,
  `AttachScriptedProp`, `DetachScriptedProp`, `FollowScriptedProp`),
  `features/combat/combat_module.cpp` (one call: `ScriptApi::NotifyDamage`).
- Shared: `code/shared/rpc/script_command.h` (server -> one client: op + JSON array),
  `code/shared/features/world/world_prop_entity.h` (`PropAttachment`).
- Client: `code/client/src/features/script_ui/script_ui.{h,cpp}` (the `UI` global, the `ScriptCommand`
  handler, the overlay drawing), hooked in `core/application.cpp` (RPC, `ModuleRegister`, the overlay frame);
  `features/world/world_service.cpp` (carried props placed on their carrier), `game/retarget.cpp`
  (`AgentBoneWorld`).
- Not yet: TypeScript declarations for the new globals (the Framework's `scripting-api` tool builds them
  from its catalog; ours are plain globals outside it).
