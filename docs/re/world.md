# World control: time, weather, teleport, single-player systems (static analysis)

Same build as `player.md` / `spawn.md` / `coop.md` (`afop.exe` SHA-256 `98588da2…`, image base
`0x140000000`). Names are ours. Nothing here has been run in game; "candidate" = unproven.

Patterns: every pattern in this file was checked unique in the code section of **both** `afop.exe`
and `afop_dump.exe` and lands on the same VA (`tools/re/sigmaker.py`, checked with a second
script). `?` masks call/jmp rel32 only; patterns marked *fragile* end in raw call-displacement bytes
or start with a protection stub (`E9`), so they may break on a new build.

Background used throughout:
- **Realm object** `R = *(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8)` (see `spawn.md` "Realm").
- **Realm timer** `T = *(realm == 3 ? 0x1499A1590 : 0x1499A1588)`: `T+0x00` = current time (ms),
  `T+0x08` = frame delta (ms, int64). Server code uses the server one.
- **Server world** `SW = *(*(*(*(0x1496A17A0)+0x90)+0x48)+0x10)` (RServer_Module → WorldOwner →
  RogueServer → world 0x6D0, `spawn.md` §1). **Client world** `CW = *(*(*(0x149ADB058)+0x128)+0x28)`
  (`player.md` §1). Phase worlds (`spawn.md` §1) are further 0x6D0 worlds built by the same init,
  so they probably have their own clock/weather objects (candidate; check in game).
- Graph nodes get "the world" from their context list entry of type `0x148DBCDE8`; the same node
  code runs on client and server worlds, so the objects below exist (in different classes) in both.

---

## 1. Time of day and weather

### 1a. The clock (server: authoritative)

`clock = *(SW + 0x2A0)`: a 0xB0-byte object (ctor `0x14117A0B0(mem, world)`, allocated in the
server world init at `0x14103DACF`), vtable `0x145AA8128` (derived from the shared base vtable
`0x145A99328`, base ctor `0x1427393B0`). **Use it on the server thread only** (realm 3, inside the
`WorldOwner::Tick` hook).

Two time units:
- **real ms**: milliseconds of a 24 h day, `0 … 86 400 000` (`((h*60+m)*60+s)*1000`).
- **raw ms**: the clock's internal value. The day is cut into phases whose lengths come from data
  (built by `0x142831030`, minutes ×60000), so 1 raw ms ≠ 1 real ms. The clock advances 1 raw ms
  per real millisecond of game time.

| Field | Meaning |
|---|---|
| +0x50 | owning world |
| +0x58 | u32 current time, **raw** ms |
| +0x5C | u32 transition target (raw) |
| +0x60 | u32 days passed |
| +0x64 | int time-of-day enum: **0 Dawn, 1 Day, 2 Dusk, 3 Night** (string `"Dawn, Day, Dusk, Night"`) |
| +0x70 | byte **frozen** |
| +0x71 / +0x72 | byte transition running / freeze when the transition ends |
| +0x78 / +0x7C | byte dirty (send to clients) / int change reason (4 = set by script) |

Virtual functions (same slots on the client clock):

| Slot | Server impl | What |
|---|---|---|
| +0x08 | `0x141277D80` | Update (per server tick): advance, recompute TOD, send changes |
| +0x10 | `0x1427AC4F0` | `GetHMS(this, u32 out[3])` → hours, minutes, seconds (real) |
| +0x18 | `0x1427AC710` | real seconds of day |
| +0x28 | `0x1427AC620` | real ms × 1/3600000 = hours as float |
| +0x30 | `0x1427ACAC0` | `GetTOD(this, int* out)` |
| +0x38 | `0x1412098D0` | raw time (`+0x58`) |
| +0x40 | `0x141225480` | `IsFrozen` (`+0x70`) |
| +0x48 | `0x14126D4F0` | `SetFrozen(this, bool frozen, bool silent)` (also writes the replicated "frozen" field) |
| +0x50 | `0x1412794A0` | if not frozen: Advance `0x142839EF0`, then push to replication `0x141278C60` |

Functions:

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`Clock::SetTime(clock, u32 realMs, bool freezeAfter, const int* mode)`** | `0x141269760` | `81 FA 00 5C 26 05 0F 87 EC` | High |
| `Clock::SetTimeOfDay(clock, const int* tod, bool freezeAfter, const int* mode)` (TOD start → SetTime) | `0x141269960` | `48 89 5C 24 08 48 89 6C 24 18 56 57 41 56 48 83 EC 20 65 48 8B 04 25 58 00 00 00 49 8B F9` | High |
| `Clock::Advance(clock)` (base): `+0x58 += T.dt * 1.0` (or × `cfg+0xA0` during a transition), wraps, counts days | `0x142839EF0` | `48 8B C4 48 89 48 08 57 48` | High |
| `Clock::UpdateTOD(clock)` (calls vfunc +0x50, recomputes `+0x64`, fires +0x58 on change) | `0x142836520` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 48 8B F9 FF 50 50` | High |
| `Clock::PushReplicated(clock)` (time, flag, days into the world-state component) | `0x141278C60` | `48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8B 49 50` | High |
| Server clock ctor `(mem, world)`; reads `-gametime <seconds>` | `0x14117A0B0` | `48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 56 41 57 48 8D 6C 24 D0 48 81 EC 30 01 00 00 48 8B F2` | High |
| real→raw `ToRaw(cfg, u32 realMs)` | `0x1427BBF20` | `4C 8D 41 20 49 8D 40 78 4C 3B C0 74 5E 45 8B 48 08` | High |
| raw→real `ToReal(cfg, u32 raw)` | `0x1427B0880` | `4C 8D 41 20 49 8D 40 78 4C 3B C0 74 5E 45 8B 48 10` | High |

`cfg = R->vfunc+0x38()` (time config): five 0x18-byte phase entries at `+0x20…+0x98`
`{?, int tod (+4), realStart (+8), realEnd (+0xC), rawStart (+0x10), rawEnd (+0x14)}`, default start
hour/minute at `+0x98/+0x9C`, transition speed (float) at `+0xA0`.

`SetTime` semantics (`0x141269760`): if `realMs > 86 400 000` it does nothing. It unfreezes
(`vfunc+0x48(clock,0,0)`), converts with `ToRaw`, then
- `*mode == 0` (**instant**): `+0x58 = raw`, `UpdateTOD`, `+0x78 = 1`, `+0x7C = 4`, `PushReplicated`,
  and refreezes if `freezeAfter`;
- `*mode != 0` (**fast-forward**): sets `+0x71 = 1`, `+0x5C = raw`, `+0x72 = freezeAfter` and sends a
  time event; `Advance` then runs at `cfg+0xA0` × speed until the target is reached.

Evidence: graph nodes (Execute = vtable slot 12, descriptor creators at `+0x50`):

| Node | Node vtable | Execute | Pattern | What it does |
|---|---|---|---|---|
| `Environment:SetTime` | `0x145AA87D0` | `0x1411E0A70` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B 82 30 08 00 00 4C` | inputs s/m/h clamped 59/59/23 (24:00 allowed), the instant path of SetTime inline; pin 3 = set and freeze, pin 5 = set |
| `World:SetTimeOfDay` | `0x145AA8DB0` | `0x1411E7560` | `40 55 41 57 48 83 EC 58 4C` | `SetTimeOfDay(clock, &tod, freeze, &mode)` |
| `World:SetTimeFrozen` | `0x145AA8AC0` | `0x1411E80B0` | `48 89 6C 24 18 56 48 83 EC 20 4C 8B 82 30 08 00 00 48 8B F2 48 8B E9 ? ? ? ? 8B 48 08 49 C1 E1 05 4C 03 C8 49 3B C1 74 59` | `clock->vfunc+0x48(clock, frozen, 0)` |
| `World:AdvanceNextTimeOfDay` | `0x145AA90A0` | `0x1411E0660` | – | `tod = (+0x64 + 1) & 3`, SetTimeOfDay, day++ on wrap |
| `World:GetWorldTime` | `0x145F4F3E0` | `0x142798450` | `48 8B C4 53 48 83 EC 60 48 8B 8A` | vfuncs +0x40, +0x30, +0x10 |
| `World:IsWorldTimeFrozen` | `0x145F4F0F0` | `0x1427983C0` | – | vfunc +0x40 |

The clock getter used by every node is `world+0x2A0` (`0x14107DC20`: `mov rax,[rcx+0x2A0]; ret`).

### 1b. Client clock and replication

- `cclock = *(CW + 0x2A0)`: 0xB8-byte client clock, vtable `0x1463A86F0`, ctor `0x143EC19F0`
  (pattern `48 89 5C 24 10 48 89 74 24 18 55 57 41 54 41 56 41 57 48 8D 6C 24 80 48 81 EC 80 01 00 00 48 8B F9 E8 9A`, *fragile*),
  allocated in the client world init `0x1438AAB30` at `0x1438ABB46`. Its `+0x58/+0x70` are filled from
  the server through two replicated-field callbacks registered in the ctor; you should not write them.
- **Local override** (client only): `+0xB0` byte enable, `+0xA8` u32 raw time, `+0xB1` byte frozen.
  While `+0xB0` is set, every getter returns the override and the client update `0x14400CC90`
  (pattern `40 53 55 56 57 41 56 48 81 EC 80 00 00 00 0F`) advances `+0xA8` by the client frame
  delta. The command-line options `-setday` / `-setnight` turn it on at the start of Day/Night
  (`raw = 0x1427BBF90(cfg, &tod)`). Only visuals follow it; NPC schedules, harvest conditions and
  quests read the server clock. Candidate for "freeze the sky locally"; not needed if the server
  clock is driven.
- The server clock sends a time event on change (`0x14125D160`, fields time/days/reason/frozen) and
  writes the replicated world-state fields (`0x141278C60`); the client clock follows.

### 1c. Weather (server)

`wm = *(SW + 0x370)`: weather manager (ctor `0x14145E510(mem, world)`, pattern
`48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 F6 48 8B F9 48 89 71 08 48 8B DA 48 89 31 48`).
Weather is **per area** (region), not global:

| Field | Meaning |
|---|---|
| `wm+0x00`, `+0x08` | array of entries (0x18 B, `+0x10` = `Area*`), count |
| `wm+0x10` | embedded default/global `Area` (ctor `0x1408AFB80`) |
| `wm+0x1C0` | world |
| `wm+0x1C8`, `+0x1D0` | override volumes (`Area*` array, count) |

`Area`: `+0x18`/`+0x20` previous/current **environment preset** (graphics preset resource), `+0x3E`
byte preset locked; `+0x100` **weather state machine**: `area+0x140` weather data (`{entries*, count}`,
entry 0x50 B, `+0x00` = int state id), `area+0x148` current state (`*(int*)` = state id),
`area+0x154` lock mode (0 random/free, 1 target set by script, **2 locked**), `area+0x180` target
id, `area+0x19C` change type.

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| `WeatherMgr::FindArea(wm, const float pos[3])` → `Area*` (volume, then region, else `wm+0x10`) | `0x1414EF110` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B 99 C8` | High |
| **`WeatherState::SetTarget(area+0x100, const int* stateId, int durationMs, const int* changeType, bool, bool randomVariant)`** | `0x140D737D0` | `40 53 56 57 48 83 EC 30 48 8B D9 49` | High (what), medium (args) |
| `Area::SetEnvPreset(area, preset, int blendMs)` (no-op if `+0x3E`) | `0x141F6D5B0` | `E9 ? ? ? ? 1A E4 14` (*fragile*, stub) | High |
| `WeatherMgr::SetEnvPresetAll(wm, preset, blendMs)` (every area) | `0x1415511A0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 8B 79 08 41` | High |

Change type (`*changeType`): **3 = immediate** (apply now through `0x140D76D50`), 1/2 = transition
(2 uses `durationMs`). Enum names candidate: `Invalid, Dynamic, Expedited, Immediate`. State ids come
from data; enumerate `area+0x140`. Weather type enum (data): `Invalid, GoodWeather, OvercastToRain,
RainToOvercast, Rain, Extreme`.

Evidence (nodes, Execute = slot 12):

| Node | Execute | Pattern | Body |
|---|---|---|---|
| `Weather:SetWeatherStateTarget` | `0x140CCC9F0` | `66 83 BA 58 08 00 00 00 0F 84` | `SetTarget(FindArea(wm,pos)+0x100, &id, node+0x30, &type, pin2, 0)` |
| `Weather:SetWeatherStateLocked` | `0x140CCC530` | `48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 82 30 08 00 00 48 8B FA 48` | `area+0x154 = locked ? 2 : 0`, one area or all |
| `Weather:GetWeatherState` | `0x140CC0690` | `40 55 56 41 56 41 57 48 83 EC 38 4C 8B 72 28 4C 8B FA 41 8B 46 1C 0F B7 E8 ? ? ? ? 73 03 4D 8B 36 48 8B 72 20 83 FD 01 75 0C 8B 46 1C 25 FF FF 00 10 3B C5 74 15 8B D5 48 8B CE E8 6F` | `**(int**)(area+0x148)` per position |
| `Weather:RandomizeWeather` | `0x140CCC2E0` | `40 55 57 48 83 EC 48 48 8B 82` | random entry of `area+0x140`, `SetTarget(…, 0, &3, 0, 1)` |
| `Environment:SetPhasedWeather` | `0x1411E72A0` | – | `SetEnvPresetAll(wm, preset, s*1000)` |
| `Script/Weather/Set Preset` (`Script:SetWeatherPreset`) | `0x1414DC1C0` | – | `SetEnvPreset(area, preset, s*1000)` |

In-game checks (time/weather): in the `WorldOwner::Tick` hook read `clock` and log
`vfunc+0x10` (h/m/s) and `+0x64` against the in-game clock; call `SetTime(clock, 12h, 1, &zero)` and
watch noon appear and stay (frozen); flip `SetFrozen(0)`. For weather, log the state id at the
player position (`FindArea(wm, playerPos)+0x148`), dump all ids of `area+0x140`, then
`SetTarget(area+0x100, &id, 0, &three, 0, 0)` and lock (`area+0x154 = 2`). Check the client
replica follows (sky, rain); if not, look for the client environment manager
(`WorldModel_UpdateEnvironmentManager`).

---

## 2. Teleporting / placing the local player

### 2a. Answer to "does +0xC8 apply to the player?"

- The **server** player agent (`RServer_Client+0xA0`, `coop.md` §1) has a different movement
  component: vtable `0x14590DEC8` (built by `0x140A26AA0`), whose slot +0xC8 is the base
  `MoveComp::SetTransform` `0x141F67EB0`, **not** `0x141339370` (that one is the NPC component,
  vtable `0x145AE1430`). It only moves the server agent; the owning client may snap back.
- The game itself never teleports a player that way. `Script:AgentTeleport` (Execute `0x140934EA0`)
  checks `*(int*)(agent+0x514) == 2` (player-controlled agent): players go through the **player
  teleport controller** below; other agents get `vfunc +0xC8` on `agent+0x388`.

### 2b. Player teleport controller (server, recommended)

`tp = *(serverPlayerAgent + 0x6A8)` = sub-object at `+0x1470` of the player component
(`agent+0x688`, set in its ctor `0x140C59DF0` at `0x140C5A77F`), vtable `0x14597B820`.

| What | VA | Pattern | Conf. |
|---|---|---|---|
| **`tp->vfunc+0x28` `Request(tp, const TeleportRequest*)` → bool** | `0x140D646B0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 BB 84` (*fragile*) | High |
| `tp->vfunc+0x30` `Update(tp)` (state machine at `tp+0xC8`) | `0x140D7BA90` | `40 57 48 83 EC 40 8B 81 C8` | High |
| `Script:AgentTeleport` Execute (builds the request) | `0x140934EA0` | `48 89 4C 24 08 55 53 56 57 41 55 41 56 48 8D 6C 24 D1 48 81 EC E8` | High |
| `SetRespawnPoint(agent, const float pos[3], float heading, int reason)` (`mov rcx,[rcx+0xBC8]; jmp 0x14114A0E0`) | `0x140D73620` | `48 8B 89 C8 0B 00 00 E9` | High |

`TeleportRequest` (0x50 B, as `Script:AgentTeleport` fills it):

| Off | Type | Value |
|---|---|---|
| 0x00 | float[3] | destination |
| 0x10, 0x18 | u64 | 0 |
| 0x20 | i64 | delay ms (0 = now) |
| 0x28 | int | kind, node uses 1 (1 and 4 also re-attach the mount at the end) |
| 0x2C | int | node input 0 → 2, 1 → 3, else 0 (transition style, candidate) |
| 0x30 | float | heading (radians) |
| 0x34, 0x38 | float | other angles / node value, 0 |
| 0x3C | byte | override a running teleport (node: 0) |
| 0x3E, 0x3F | byte | node bools (unknown), 0 |
| 0x40 | u64 | node input (unknown), 0 |
| 0x48 | i64 | start time = `*(T+0)` (server timer) |

Behaviour (`Update`): state 1 waits the delay; state 2 waits until `*(world+0x1F8)` has no pending
loads (`0x1413071C0`: counters `+0xD8`/`+0xE8`, candidate = streaming/nav loads), then sets the
respawn point (`0x14114A0E0(agent+0xBC8, pos, heading, 4 /*Teleport*/)`) and resets the movement
component; state 3 calls the movement component `+0xC8`, notifies the client side
(`0x14295D560(*(agent+0x1A8)+0x28, pos)`), optionally snaps the mount; state 5 waits for an
acknowledgement byte (`tp+0xD4`, candidate: client confirmation), then done. `Request` returns 0 if a
teleport is running and `+0x3C == 0`. This is the path quests use, so it should handle streaming and
the owning client; **ground placement is not done for you** (pass a ground height, e.g. from the
spawn/landmark data, or add a few metres and let the character fall).

Thread: server thread (realm 3). Get the server player agent from the client manager
(`*(*(*(WorldOwner+0x60)+0x10)+0xA0)`, `coop.md`, candidate) or from `RogueServer+0x3F0`
(agents by GUID; the client entity's handle `+0x18` is the GUID).

### 2c. Respawn point

`SetRespawnPoint` writes `respawn = *(agent+0xBC8)`: `+0x38` pos (y + constant), `+0x50` heading,
`+0x5C` valid, `+0x58` reason; with reason 0 or 4 it also stores the "last valid" copy
(`+0x44/+0x54/+0x5D`). Reason enum (string, order = value, candidate):
`EnterWorldWithExistingPhase, EnterWorldWithNewPhase, EnterWorldAfterZoneTransfer, Respawn,
Teleport, TeleportToLastValidPosition, RollbackFromCheckpoint`. For server-imposed spawn points: call
`SetRespawnPoint(agent, pos, heading, 3)` whenever the player's spawn should change; the game's own
respawn then uses it (candidate). Respawn trigger: `Script:AgentRespawnNode` Execute `0x140934520`
(checks `0x140D68490(agent)`, then queues through `0x142BD96E0`), not analysed further.

Client side: `BClient:BClient_LocalPlayerTeleportOrRespawn` (Execute `0x1438BF4C0`) only sends a
request to respawn/teleport to a landmark or respawn entity (kinds 4/5); the debug
"teleport to position" request `RClient_UIDebugFastTravelToPositionRequest` has a virtualized
creator. Neither is needed if the server controller is used.

In-game checks: on the server thread, `agent = client+0xA0`; check `*(int*)(agent+0x514) == 2` and
`*(void**)*(agent+0x6A8) == 0x14597B820`; send a request 50 m away, then 3 km away; log `tp+0xC8`
each tick (expect 2 → 3 → 5 → 6 → 0) and the client entity's `+0x94`. Check for a loading screen /
fade and whether `tp+0xD4` gets set.

---

## 3. Single-player systems

### 3a. Saving

Save path (server): persistence component state machine `0x1409E7A50` (pattern
`40 56 48 83 EC 30 48 63`), "serialize for local store" `0x140999400` (pattern
`48 89 5C 24 18 55 56 57 48 81 EC 00 02`, strings `failed to serialize save game for local store`,
`RServer_PersistenceComponent2.cpp`), which hands the blob to the platform store
`0x1416B5BD0(storage, &task, blob)` (pattern `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B FA 48 8B D9 48 8B D1 49 8B F0 48 8D 4C 24 50 E8 0B`, *fragile*).
The file I/O is done through **Ubisoft Connect's storage API** (`UPC_StorageFileOpen/Write/Read/Delete`,
imported from `upc_r2_loader64.dll`; writer `0x1416B5370`, pattern
`48 89 5C 24 18 48 89 74 24 20 48 89 54 24 10 57 48 83 EC 30`, file name `platform_save_game_win64.%s`).

Neutralising (candidates, in order of safety):
1. Hook the **exports** `UPC_StorageFileWrite` / `UPC_StorageFileDelete` in `upc_r2_loader64.dll`
   (outside the game image, no integrity check) and return success without writing. Reads stay
   intact, so the player keeps loading their own save.
2. Or back up/restore the save folder around a session (zero risk, no hook).
3. Hooking `0x1416B5BD0` or the state machine is possible but the task object's contract is not
   known; avoid.
Other names: `WorldOwnerSave.sgcloud` (WorldOwner ctor), `savegame_sync.*` (cloud sync),
`-wipe_database`, `-nosavestate` (string present, no reader found).

### 3b. Pause (menus, focus)

- Client pause manager: `pm = *(CW + 0x2B0)` (ctor `0x14399ACF0`, vtable `0x14629B790`).
  `BClient_PauseManagerNodes_RequestPause` (Execute `0x143A72B60`, pattern
  `48 8B 8A 30 08 00 00 48 8B 01 8B 51 08 48 C1 E2 05 48 03 D0 48 3B C2 74 2A`) sets `pm+0x50 = 1`.
  The applied state arrives by event (`pm+0x10`, handler `0x143ACD4C0` → `0x143B80680`, *fragile*
  `E9 ? ? ? ? A8 52 B0 8C`), which mutes audio, freezes the local player and its effects.
- **`pm->vfunc+0x08` = `CanPause` `0x14276D5D0`** (pattern `48 83 EC 28 48 8B 49 08 E8 D3 8F 2F`,
  *fragile*): returns 1 only when the world has **exactly one player** and that player's profile
  (`agent+0x6E0`) `vfunc+0x28` is false. This is why co-op never pauses. Candidate: hook it to return
  0 (keeps the world running with menus open). Our remote players are NPCs, so the game still counts
  one player.
- Focus loss: only `myMuteOnFocusLostEvent` (audio) was found; check in game whether alt-tab pauses.

### 3c. Online / co-op / Ubisoft connection

Never pass these command-line options: `-online`, `-connect_dev`, `-connect_gameslab`,
`-connect_local`, `-dw_connect`, `-dw_server`, `-dw_port`, `-proxylist`, `-proxy_id`,
`-fake_account_linking`. Keep the frontend on the local path (`StartingLocalServer`…, `coop.md` §2).
`-nocloudplayersettings` (read in `0x143678A40`) and `-no_dw` (`0x142DB3810`) look like extra
switches to keep things local (candidate). Ubisoft Connect itself must still run for the account /
Denuvo; the saves also go through it (§3a).

### 3d. Useful command-line options (all parsed by `0x1431A1F90(*(0x1499E3588), name)`)

Found by scanning every caller of the parser (`0x1431A1F90`, and `0x143187C10` for options with a
value) for the string passed in `rdx`. Relevant ones and where they are read:

| Option | Read at | Effect |
|---|---|---|
| `-gametime <s>` | server clock ctor `0x14117A0B0` | start time = s × 1000 real ms |
| `-setday` / `-setnight` | client clock ctor `0x143EC19F0` | client time override (§1b) |
| `-noaispawning` | `0x140C54C60` | global byte `0x148DCE1D9 = 0`; gates world-update step `0x1409E82D0` |
| `-noai` | `0x140C54C60` | global byte `0x148DCE1D8 = 0`; gates AI update `0x140D7AD90` |
| `-noambientnpcspawning` | `0x140A2BE50` | ambient system `+0x1D6 = 0` (§5) |
| `-disable_dynamiccampaign` | server world init `0x14103E1A0` | skips `world+0x3E0` (dynamic campaign) |
| `-nointro`, `-force_intro`, `-autologin`, `-unattended` | `0x1434985A0`, `0x14356B570` … | frontend flow |
| `-nosequencecamera` | – | sequences/cinematics camera (not traced) |
| `-loadingwaitsforstreaming` | client world init | loading waits for streaming |
| `-serverfpslimit` | WorldOwner ctor | server tick rate |

### 3e. Not traced (leads only)

- Quests/cinematics that move or freeze the player: `Script:AgentTeleport` (§2), `Blue:TeleportToPosition`,
  `Script:Quest:TeleportToCurrentObjective`, `SendStartCinematicEvent`, `SuspendCAPsAndNPCOrders`
  (CAP scripts), `IntroCinematicRespawnSettings::ShouldPlayIntroCinematic`, `Rogue.FreezePlayerInputToggle`.
  A filter in the player teleport controller `Request` (`0x140D646B0`) can veto any teleport the mod
  did not issue.
- Fast travel: client requests `RClient_UIFastTravelToLandmarkRequest` / `…DebugFastTravelToPositionRequest`
  (virtualized creators); the server side very likely ends in the same teleport controller.
- Death / checkpoints: `PlayerAgentSpecificState::AliveOrDowned`, `Script:Set/Restore/RemoveAgentCheckpoint`,
  `LocalQuestManager:RestartFromCheckpoint`, `RollbackFromCheckpoint` (respawn reason 6).

---

## 4. World entities: identity and state

- **Entity UID = u32**, resolved per world through the registry `reg = *(world + 0x178)` (object built
  by `0x14145DD60` in the server world init): `Registry::Find(reg, u32 uid)` `0x1428BE330` (pattern
  `40 55 57 48 83 EC 28 8B C2`); bits 14–15 of the uid select one of two maps (`reg+0x50` / `+0x68`).
  The same registry holds `+0xA0` ambient NPC system (§5) and `+0xE0` the **entity-state manager**.
- **Entity states** are a 32-bit flag mask per UID:
  `EntityStates::SetBit(esm, u32* outMask, u32 uid, const int* bit, bool on)` `0x14295B880`
  (pattern `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8D 69`), which
  notifies listeners/replication (`0x14291C940`); read with `esm->vfunc+0x20(esm, u32* out, uid)`.
  Nodes: `Script:SetEntityState` Execute `0x140E97BC0` (pattern `40 53 55 56 41 56 48 83 EC 38 48 8B F2`),
  `Script:GetEntityStates` `0x140E927C0`, `Script:SyncEntityStateGlobally` `0x140E99530` (writes the
  state into the persistence object `world+0xB8`, i.e. the save).
- **Harvest**: not pinned down. Leads: `EntityTriggerReaction:ForceSetFullyHarvested` (server reaction
  data class, descriptor `0x145B8CDD8`; client `0x146462A28`), `blue:GenericHarvestableComponentNode`,
  `blue:ObjectSpawnerPointNode`, `HarvestWorld` reward reason, `WorldModel_Blue_Late_UpdateObjectSpawnerSystem`.
  Most likely plan: a harvestable is an entity with a u32 UID and its "harvested/regrowing" state is
  either an entity-state bit (above) or a harvestable component field; find it by logging
  `SetBit` calls (uid, bit) while harvesting a plant in game.
- `SnowdropID` is only read by a data/XML loader (`0x140D14070`), not a runtime id.

In-game check: hook `0x14295B880` and log `(uid, bit, on)` while harvesting, opening a crate and
killing an animal; then call it with the same arguments on another client.

---

## 5. Ambient wildlife / NPC spawning

- `-noaispawning`: byte `0x148DCE1D9` (default 1); the server world update `0x141158220`
  (pattern `48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 70 4C 8B F9`) calls
  `0x1409E82D0(*(world+0x360))`, which returns at once while it is 0. Writable at runtime (candidate).
- `-noai`: byte `0x148DCE1D8`, gates `0x140D7AD90(*(world+0x418))`.
- Ambient NPC system: `amb = *(*(world+0x178)+0xA0)` (0x1D8 B, ctor `0x140A2BE50`, pattern
  `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 81 EC D0 00 00 00 48 8B F1`); `amb+0x1D6`
  byte = enabled (`-noambientnpcspawning` clears it; a replicated message handler `0x140AD67C0` sets it
  back to 1, so re-clear it each tick).
- Area-based: `VolumeModifier_SpawnZone`, `VolumeModifier_ObjectSpawnerOverrideArea` (data volumes).

---

## Recommended approach

1. **Everything world-related runs in the `WorldOwner::Tick` hook** (server thread, realm 3), from a
   command queue filled by the network thread, as for NPCs.
2. **Time**: at session start `SetFrozen(clock, 1, 0)`; whenever the MP server sends a time (e.g.
   every 10 s or on change), call `SetTime(clock, realMs, /*freezeAfter*/1, &zero)`. The server then
   owns the clock; between updates the sky stays still, so either send often (1 s) or leave it
   unfrozen and only correct drift > 1 min. To change speed, hook `Clock::Advance` `0x142839EF0` and
   scale `T.dt` (or skip it to pause). Do it for `SW` and, if the player is in a phase, for that
   phase world too.
3. **Weather**: the MP server picks a state id (from the ids in `area+0x140`); each client calls
   `SetTarget(area+0x100, &id, 0, &three /*immediate*/ or &one, 0, 0)` on the area at the player's
   position (or all areas) and sets `area+0x154 = 2` so the random weather stays off. Report the
   current id (`area+0x148`) for the host/authority.
4. **Teleport/spawn**: use the player teleport controller `Request` with a filled 0x50-byte request;
   for spawn points call `SetRespawnPoint(agent, pos, heading, 3)`. Keep `+0xC8` for NPC puppets.
5. **Single-player systems**: hook `UPC_StorageFileWrite/Delete` (or back up saves); hook
   `PauseManager::CanPause` to return 0; never use the online options; optionally veto foreign
   teleports in the controller's `Request`.
6. **World objects**: identify by u32 entity UID; first log entity-state changes in game to find the
   harvest bit, then replay them with `SetBit`.
