# Native co-op and the remote-player character (static analysis)

Same build as `player.md` / `spawn.md` (`afop.exe` SHA-256 `98588da2…`, image base `0x140000000`).
Patterns were checked unique in the code section of both `afop.exe` and `afop_dump.exe` (`?` masks
rel32 / RIP-relative displacements; patterns that still contain raw displacement bytes are marked
"build-fragile"). Names are ours. Nothing here has been run in game; "candidate" = unproven.

## 0. Summary (read first)

- **Native co-op does not run on the player's in-process server.** The frontend has two paths:
  *local* (`StartingLocalServer`, `LoadingLocalData`, `FinishingLocalWorld`) and *online*
  (`SwitchingGameServer`, `ConnectingToGameServer`, `LoadingOnlineData`, `FinishingOnlineWorld`,
  `LoadingDataFromInitialReplication`, `GroupSetup`). Co-op is the online path: both players connect
  to a Ubisoft-hosted Rogue game server (host chosen in `0x1435D4230`: `ns_host`/`ns_port`,
  `proxylist`, dev hosts `rogue-dev-core.ubisoft.org`, `rogue-gameslab-core.ubisoft.org`,
  `blue-dev-core02.ubisoft.org`), authenticated with a Ubiservices token
  (`auth_client.priv_ubiservices_token_login_rsp`, `game_server.handle_token_data.*`). The
  partner's character reaches each client by ordinary **server→client replication**.
- **The in-process server is the same Rogue server code in "offline mode"**, fed by an in-process
  message pipe. Its client manager creates **exactly one** `RServer_Client` (the local player, address
  `"127.0.0.1"`); the `RServer_Client` constructor has no other caller in the exe. There is no
  "host a friend" path in the shipped binary.
- **But the server code is multi-client and supports bot clients.** `RServer_Client` has an
  `isServerBot` flag (+0x48); its player agent is then built from the template `"server_bot"`
  instead of `"player"` (`CreatePlayerAgent` `0x140CB70D0`). The server agent of a player is the
  **same agent class as an NPC** (same ctor `0x140C54FC0`, same agent factory = spawn manager+0x30),
  plus a player component at agent+0x688.
- **Client side, a remote player is a normal replicated agent with a "remote player" extension**
  (0x8BD0-byte object, vtable `0x14619A688`) instead of the local-player one (0x103C0 bytes, vtable
  `0x14619A6B0`) or the NPC one (0x5FE0 bytes, vtable `0x14619A6D8`). Which one is built is decided
  by the replicated create message (kind 2 = player, `isLocal` byte). The functions that build them
  are only called from VMProtect'ed code (the replication dispatcher), see §3.
- **What drives a remote player each frame was not pinned down statically** (net events are
  anonymous, replication metadata is heap-only). Leads are in §4.

## 1. Server: client manager and `RServer_Client`

| What | VA | Pattern | Confidence |
|---|---|---|---|
| Offline client manager factory (allocs 0x45E0, stores at `owner+0x60`) | `0x1410DD970` | `40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 4C 8D 05 ? ? ? ? 48 8B C8 48 8D 15 ? ? ? ? E8 ? ? ? ? B9 E0 45 00 00` | High |
| Client manager ctor `(this, owner)`, vtable `0x1458E2468` | `0x1408B3E30` | `48 89 5C 24 08 57 48 83 EC 20 48 8D 05 ? ? ? ? 48 89 51 08 48 89 01 33 FF 48 8D 41 30` | High |
| `OfflineClientManager::Update(this)` (vtable slot 1) | `0x1409E8F80` | `40 55 41 54 41 57 48 8D AC 24 00` | High |
| `RServer_Client` ctor `(this /*0x950*/, ClientCreateInfo*)` | `0x1408ACE00` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 81 EC 60` | High |
| Client connection ctor (0x230 B, timeouts 300/60/600) | `0x1408B40F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00 45` | High |
| Net-event factory `CreateNetEvent(u16 id)` (realm table `0x1498B0500` client / `0x1498B0510` server) | `0x141D2D120` | `48 89 5C 24 08 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 8B 15` | High |

Evidence / behaviour of `0x1409E8F80` (strings `game_server.on_msg_waiting_offline_mode.*`,
`game_server.on_msg_active.*`, `127.0.0.1`, `RServer_ClientManager.cpp`):
- `mgr+0x45D8` is the transport (in-process pipe). vtable: `+0x08` send, `+0x18` receive(msg)→bool,
  `+0x28` flush, `+0x30` close, `+0x38` is-closed.
- While `mgr+0x10 == 0` ("waiting offline mode") the first message is the login; it builds a
  `ClientCreateInfo` on the stack (owner = `mgr+0x08`, account GUID, strings, region data, address
  `"127.0.0.1"`, …), calls `new RServer_Client` (`0x1408ACE00`), stores it at `mgr+0x10` and appends it
  to the array `mgr+0x18` (count `+0x20`), then registers its connection with the server's net
  manager `0x140E163E0(*(owner+0x48)+0x1D0, client->conn)`.
- Afterwards: ping (id at `0x148DCB080`), "unload from game server" (`0x148DCB088`), and every other
  id → `CreateNetEvent(id)` → deserialize (`0x141E37610`) → pushed (under the lock at `client+0x708`)
  into the client's double-buffered event queue `client+0x718…`. The server-side handler of each
  event is in the event's own vtable (anonymous classes).
- **Only `mgr+0x10` gets its state machine ticked** (`update[state]` from `0x1458E2CE0`, `enter[state]`
  from `0x1458E2C50`). A second client would have to be ticked by us.
- Owner: `0x1410DD970` is a functor registered by `RServer_Server` init `0x141087450` (strings
  `offline_server`, `server_id`, `instance_name`, `proxy_id`). `owner+0x48` is the RogueServer (it
  has `+0x1D0` net manager, `+0xE0` phase helper, `+0x3F0` agents-by-GUID map,
  `GetWorldForPhase = 0x141D76260(rs, &phaseKey)`), so `owner` is most likely the **WorldOwner**
  (`*(RServer_Module+0x90)`, see `spawn.md`) and the manager is `*(WorldOwner+0x60)` (candidate; the
  WorldOwner ctor `0x140FD8440` zeroes `+0x60`).

`RServer_Client` layout (from the ctor and the state functions):

| Off | Meaning |
|---|---|
| +0x04 | u32 id |
| +0x08 | connection (0x230 B). `conn+0x00` int state (4..9 = connected), `+0x80` byte closed, `+0x210` login/character data (`+0x3E0` used to build the agent) |
| +0x48 | byte **isServerBot** (`createInfo+0x451`) |
| +0x49 | byte "existing phase world" |
| +0x80 | int state (1..17) |
| +0x88 | owner (WorldOwner, candidate) |
| +0x90 | 16 B account/player GUID |
| +0xA0 | **server player agent** (ref-counted) |
| +0x348, +0x358..+0x398, +0x39C | profile/region data copied to the agent (`agent+0x558..0x5B7`) |
| +0x3C0 | character save data (0x240 B) |
| +0x613 / +0x616 / +0x617 | in-world / leave flags |
| +0x650 / +0x654 | phase key / assigned phase |
| +0x708 / +0x718 | lock / incoming net-event queues |
| +0x739, +0x740 | closing flag, reason string |

State machine (update table `0x1458E2CE0`, enter table `0x1458E2C50`):

| State | Update (→ next) | Enter |
|---|---|---|
| 1 | `0x1409EE910`: conn state 4..9 → 2 | – |
| 2 | `0x1409EE980`: server ready → 3 | – |
| 3 | `RServer_Client::UpdateAssignPhase` `0x1409E8D40` → 4 | `0x14092AD80` |
| 4 | `0x1409EE890` → 5 | – |
| 5 | `0x1409EA620`: agent ready → 6/7 | **`0x14092B140` = create the player agent** |
| 6 | `0x1409EE8D0` → 7 | `0x14092BA50` |
| 7 | **`0x1409E8990` → `AddClientAgentToWorld`** → 8 | `0x14092AA10` (copy profile data to agent, notify movement comp `+0x388` vfunc `+0x18`) |
| 8 | `0x1409EE870`: active, → 9 when `+0x616` | – |
| 12..16 | closing (`RServer_Client::UpdateClosing` = enter 13 `0x14092AE20`) | |

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| Enter state 5 `CreateClientAgent(client)` | `0x14092B140` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 88` | High |
| **`CreatePlayerAgent(factory, RServer_Client*, int* phaseKey, charData, void* profile /*client+0x348*/, bool isBot)`** → agent | `0x140CB70D0` | `48 8B C4 48 89 58 18 48 89 50 10 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 38` | High |
| Server agent ctor (0xCE0 B), shared with NPCs (`0x140CB66D0`) | `0x140C54FC0` | `48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 49 8B E8` | High |
| Enter state 7 `InitClientAgent(client)` | `0x14092AA10` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC F0 00 00 00 48` | Medium |
| State 7 update (→ AddClientAgentToWorld) | `0x1409E8990` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 81 88 00` | High |
| `RServer_Client::AddClientAgentToWorld(client, agent /*client+0xA0*/, world)` | `0x1408FB510` | `48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B 9A` | High |
| `UpdateAssignPhase` | `0x1409E8D40` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 40 48 8B 81` | High |
| Agent template by name `(realmObj, const char*)` (map at `realmObj+0x38`, default `+0x28`) | `0x141D19970` | `48 89 5C 24 10 48 89 6C 24 18 57 48 83 EC 60 48 8B 69` | High |

What `0x14092B140` does: `world = GetWorldForPhase(rs, client+0x650)`;
`agent = CreatePlayerAgent(*(world+0x328)+0x30 /*spawn manager's agent factory*/, client, world+0xD8,
*(conn+0x210)+0x3E0, client+0x348, client+0x48)`; `client+0xA0 = agent`; then
`0x140E3E210(rs+0x1D0 /*net*/, agentGUID, conn)` (binds the agent to that connection = ownership for
replication), `0x1409BE410(rs+0x108, agent)`, `rs+0x3F0[agentGUID] = agent`,
`0x1410DF4A0(agent+0x708, client+0x3C0, owner, client+0x49)` (load the character save into the agent).

What `CreatePlayerAgent` does: template name = `isBot ? "server_bot" (0x14597C358) : "player"
(0x14597C364)`, resolved with `0x141D19970(realmObj, name)` (realm object as in `spawn.md`:
`0x1498ADBC0` server / `0x1498ADBB8` client); template `+0x380/+0x388` go into the create info, `+0x34`
float is used for stats. Allocates the 0xCE0 agent with `0x140C54FC0`, a 0x11750-byte player
component (ctor `0x140C59DF0`, vtable `0x14597C130`) at **`agent+0x688`**, a 0x120 object
(`0x1408B1710`, profile) at `agent+0x6E0`, 0x220 object (`0x140A26AA0`) at `agent+0x388`
(candidate: movement component, replaces the NPC 0x678 one).

`AddClientAgentToWorld` (`0x1408FB510`): registers the agent in the world's player list
(`world+0xB40` → `+0x38`), calls agent vfunc `+0x08` (AddToWorld), sends a "agent added" event (id
`0x2A`, vtable `0x1458E4E20`, carries the agent handle), sets `client+0x615`, calls
`0x140D73620(agent, agent+0x94, heading, 6)` (place at saved position, reason 6), phase bookkeeping
`0x140977CF0`, and `0x1409D2600`.

In-game checks:
1. Log `0x1408ACE00` once per session: expect exactly one call (local player). Dump the
   `ClientCreateInfo` (~0x500 bytes) — byte `+0x451` should be 0.
2. `mgr = *(WorldOwner+0x60)`: vtable `0x1458E2468`; `client = *(mgr+0x10)`; `*(client+0x80) == 8`
   in game; `agent = *(client+0xA0)`; `agent+0x94` should follow the local player's position.
3. Log `0x140CB70D0` args: `isBot == 0`; walk the template map at `*(realmObj+0x38)` (entries 0x18 B:
   16-byte engine string + template ptr, count at `+0x10`) and print every template name (is there
   anything besides `player`/`server_bot`?).

## 2. Ubisoft coupling

- **Single player (offline mode) needs nothing from Ubisoft for the server side**: the local
  `RServer` instance is `offline_server`, the transport is in-process, the login is the local client.
  (The account itself is still a Ubisoft Connect login at the launcher/RClient level:
  `using_uplay_creds`, `login_unsecure` options in the RClient ctor `0x1436A9A80`.)
- **Co-op = online mode**, which needs Ubisoft at every step: party/group (`Group*` notifications,
  `GroupFailureNotConnectedToUbiservices`, `UbisoftConcurrentSessionDetected`), server selection
  (`0x1435D4230`), token login on the game server, `Online*` profile data. **The mod must never enter
  that path**: do not call or trigger `0x1435D4230`, the frontend states `SwitchingGameServer` /
  `ConnectingToGameServer` / `GroupSetup`, anything under the Ubiservices SDK
  (`…\Ubiservices\src\ubiservices_cpp-2022.Release.54\…`), `connect_dev` / `connect_gameslab` /
  `connect_local_resolver_host` command-line options (they point at Ubisoft dev hosts).
- **The remote-player creation path itself is server code and is reachable offline**: a second
  `RServer_Client` (bot or not) on the local server, or a direct `CreatePlayerAgent`, involves no
  Ubisoft call that we found. Its agent is then replicated to our own client by the in-process
  replication, exactly like the partner's agent in online co-op.

## 3. Client: how a remote player is created

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| `RClient` agent ctor `(this /*0x1000*/, AgentCreateInfo*, ctx)`, vtable `0x146193A80` | `0x1436A3D70` | `48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 4D` | High |
| **Create replicated agent** `(world?, CreateMsg*, ctx)`: player (kind 2) or NPC | `0x143708460` | `48 89 5C 24 18 48 89 54 24 10 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 00` | High (what), medium (args) |
| Create local player agent (candidate) | `0x14372DF40` | `48 8B C4 48 89 58 20 4C 89 40 18 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 08` | Medium |
| Local-player extension ctor (0x103C0 B, vtable `0x14619A6B0`) | `0x1436B19C0` | `48 89 5C 24 18 48 89 54 24 10 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 20 48` | Medium |
| Player-extension base ctor (shared local/remote) | `0x1436B3260` | `E9 ? ? ? ? E9 7A 56 9D` (protection stub, build-fragile) | Medium |

- In `0x1436A3D70`: `agent+0xCE9 = createInfo+0x2F8` (**isLocal**, the byte `player.md` reads) and
  `agent+0x510 = isLocal ? 0 : 2` (candidate: control mode, 2 = driven by the network).
- In `0x143708460`, `msg+0x268 == 2` → player: template by name `msg+300` (or by id `msg+0x230`)
  through the same `realmObj+0x38` map, then the **remote-player extension**: 0x8BD0 B, vtable
  `0x14619A688`, stored at `agent+0x688` and wired into many agent slots (`agent+0x1B7*8`, `+0xDC*8`,
  `+0x52*8`, `+0x42*8`, `+0x4A*8`, `+0x5F*8`, `+0x1CD*8`, `+0xF7*8`, `+0x68*8`, `+0x1C5*8`, `+0x1E0*8`…).
  Its sub-objects are the candidates for the remote locomotion/animation receivers:
  `0x14349A1F0`, `0x143D3E640`, `0x143BCAFB0`, `0x143BCAD60`, `0x143BCA460`, `0x143D56670`,
  `0x143BC9F80`, `0x143BCA1D0`, `0x143BCA420`, `0x143D40C30`, `0x143D3AF80`.
  Otherwise (NPC): 0x5FE0 B extension, vtable `0x14619A6D8`, NPC config from the message.
- Both `0x143708460` and `0x14372DF40` are called **only from `.sbss` (VMProtect) code**
  (`0x1512BC857`, `0x1512BD13E`): the replication message dispatcher is virtualized. Hook these two
  (they are in clear) rather than the dispatcher.

In-game checks: hook `0x143708460` and log `msg+0x268`, `msg+0x2F8`, the string at `msg+300` for
every replicated agent (expect kind≠2 for NPCs; the local player should go through `0x14372DF40`).
Check that the local player's `agent+0x688` vtable is `0x14619A6B0`.

## 4. What drives a remote player (open)

Not found statically. What is known:
- Rogue's replication is bidirectional: debug categories `Client.Replication.Stats.Write` /
  `Server.Replication.Stats.Read` exist, so the owning client writes replicated data for its own
  agent and the server forwards it. Replicated message types are reflected (`MessageType::ourMeta`)
  but their metadata lives on the heap (not in the dump), so names are not recoverable statically.
- Debug types `Blue.RemotePlayer.Animation.Variables(All)`, `Blue.RemotePlayer.Client.Basic`,
  `Blue.RemotePlayer.Server.Basic`, `Blue.Mounts.Replication` show that a remote player is animated
  from replicated **animation/gameplay variables**, not from input. The client-side "player gameplay
  variables" (the `Script:ClientAgent:GetAgentPlayerGameplayVariableScriptNode_*` family:
  MovementVector, TargetLocomotionType, TraversalType, IsInJump, AirType, MountIsInAir…) live at
  `*(*(*(agent+0x1A8)+0xD8)+0x10)` (e.g. MovementVector = `+0x118`, from node Execute `0x143DCD790`).
- The client frame order (`WorldModel_UpdateLocalAgentController`, `…UpdateLocalAgentAndAnimation`,
  `…UpdateAgentsAndAnimations`, `Client_Late_Network_Send`, `WorldModel_Blue_Early/Late_UpdateReplicationSystem`)
  separates the local agent (input-driven) from the others (replication-driven).

Next steps (in game, cheapest first): (a) hardware-breakpoint/log writes to `vars+0x118` on a
remote-player replica — needs a real remote player, so first make one (option B/C below); (b) log
`CreateNetEvent` ids sent by the local client per frame (hook the client-side send, transport vfunc
`+0x08` on the server pipe receives them): the per-tick event sent while walking is the movement
event; its server handler is in its vtable.

## 5. Feasibility (showing remote players with the native character, no Ubisoft)

Ranked by effort/risk:

1. **NPC puppet + locomotion orders** (current approach + `locomotion.md`). Lowest risk, NPC
   animation set, no flying/climbing/mount fidelity.
2. **Server player agent without a client** (option C). Call `CreatePlayerAgent` (`0x140CB70D0`) on
   the server thread with a fake `RServer_Client` block (needs at least `+0x48`, `+0x49`, `+0x88`,
   `+0x90` GUID, `+0xA8`, `+0x348` profile, `+0x3C0` save data, a fake conn with `+0x210`), then
   replay the rest of states 5–7 by hand (agents map, `AddToWorld` vfunc, `0x140D73620` placement).
   The agent should replicate to our client as a remote player (0x8BD0 extension) because the
   server builds it with the player template. Risk: the fake client is dereferenced later
   (net-manager binding `0x140E3E210`, phase code, save/progression), and we still need the
   movement feed (§4). Medium–high effort. **Test first**: does a `"player"`/`"server_bot"` agent
   created this way appear on the client through `0x143708460` with kind 2?
3. **Bot `RServer_Client`** (option B). Construct a real second `RServer_Client` via `0x1408ACE00`
   with a copied `ClientCreateInfo` (`+0x451 = 1`) and our own connection object, register it
   (`mgr+0x18` array, `0x140E163E0`), and tick its state table ourselves (the manager only ticks
   `mgr+0x10`). Most faithful (it is exactly how Massive spawns server bots), but needs a valid
   connection/login blob and character data; the pipe/transport is per manager, so incoming events
   for it must be injected into `client+0x708` directly. High effort.
4. **Client-only replica** (option D): call `0x143708460` with a fabricated create message and feed
   replication updates ourselves. Needs the replication formats, whose dispatcher is virtualized.
   Highest effort.

Whatever the path, the movement/animation feed (§4) is the real unknown; options 2–3 at least give
a character that the client animates with the player graph if the right variables are replicated.

## 6. Goal B: playing as another character (leads)

- **Player template.** The player's server agent is built from the template named `"player"`
  (string `0x14597C364`, used only in `CreatePlayerAgent` at `0x140CB71B3`/`0x140CB71C3`; the bot one
  is `"server_bot"` `0x14597C358`), looked up by name in `*(realmObj+0x38)` (`0x141D19970`). The client
  resolves the same template by the name it receives (`msg+300`), so a different name should
  replicate. Candidate: hook `0x141D19970` (or the `CreatePlayerAgent` call) and return another
  template — **only works if a human template exists in that map**; enumerate it first (check §1.3).
  The body itself may come from the character save (`conn+0x210`, `+0x3E0`, customization) rather
  than from the template. Confidence: low–medium.
- **NPC configs.** `human_resistance*`/`human_rda_*` are NPC configs (`npc_configs.txt`), a different
  DB (`realmObj+0x98`). The player agent path does not take an NPC config.
- **Possession.** Local control is three things: server ownership (`client+0xA0` = agent and
  `0x140E3E210(net, agentGUID, conn)`), client `isLocal` (`agent+0xCE9`, `agent+0x510 = 0`, chosen at
  creation from the replicated create message), and the local-player extension at `agent+0x688`
  (0x103C0 B, `0x1436B19C0`, which holds input/camera control). The client chain
  `world+0x3E8 → lp+0x10` (`player.md`) only points at the agent. Cheapest experiment: point
  `lp+0x10` at a spawned human NPC's handle and see whether the camera follows (expect: camera yes,
  input no). Real possession of an NPC would need its client replica rebuilt as local — high effort.
