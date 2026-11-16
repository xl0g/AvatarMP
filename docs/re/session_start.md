# Starting the game world from the mod (static analysis)

Same build and conventions as `remote_player.md` / `session_isolation.md` (`afop.exe` SHA-256
`98588da2…`, image base `0x140000000`). **[code]** = read in the decompiled/disassembled code,
**[inferred]** = deduced. Nothing here was run in game. Patterns in §7 have exactly one hit in the
code of both `afop.exe` and `afop_dump.exe`.

Goal: after our connect screen, the mod (not the player clicking "Continue") starts the world,
ideally with a neutral character, and the server then places the player.

## 0. Summary

- **The frontend is a chain of "stages", each running a list of "jobs"** (Snowdrop job system,
  `frontend_stage` / `frontend_job`). The main menu is one stage; when its job sees that **a profile
  is selected** (`pm+0x6C0`), the stage ends and, in local mode, the **local game stage** starts the
  in-process server (`Rogue.Server` module) and loads the world. "Continue" / "Load" in the UI is
  just the graph node `RClient_ProfileManager_SelectProfile` = `SelectProfileByIndex(pm, idx, 0)`
  plus a "show loading screen" UI flag. **[code]**
- **Recipe:** on the main thread, while the main-menu stage is current and the frontend is in local
  mode, call `SelectProfileByIndex(pm, lastUsedIndex, nullptr)` (`0x143CD9DD0`) and set UI flag
  `0x200000` — exactly what the Continue button does (§2). Loaded = frontend stage "InGame"
  (state 27) on the client and `RServer_Client` state 11 on the server (§3).
- **No dev "start in world" switch that skips our connect screen is needed, but one exists:**
  `-autologin` (no value) auto-selects profile 0 at boot and goes straight into the world, and skips
  the intro movie; with no profile it **creates a new one** (a save write). `-nointro` only skips the
  intro movie (§4).
- **Neutral character:** "New Game" makes a new save slot through the profile manager (a store,
  which our guard now skips, so the server would then fail to find it in the file) and starts the
  prologue. The workable path is server-side: when the real persistence component finishes loading
  (state 3 → 4, before the agent exists), append a fresh character to the in-memory account save `L`
  and give it the selected gpid (§5). It starts as a new character of `default_start_zone`, i.e. the
  main quest from the beginning (prologue) **[inferred]**; the map is the same open-world instance.
- **Spawn:** use the player teleport controller (world.md §2b) on the server thread once the client
  is in game, plus `SetRespawnPoint` (§6).

## 1. Frontend objects [code]

```
mod   = *(uintptr_t*)0x149ADB058          // RClient_Module (player.md §2)
game  = *(mod + 0x128)                     // GetClientGame 0x143594C20
fe    = *(game + 0xD0)                     // frontend / client session object (ctor 0x143852630)
pm    = fe + 0x330                         // profile manager (embedded)
flags = *(uint32_t**)(fe + 0xC50)          // frontend UI flags (test 0x1435CC570, set 0x143662430)
stage = **(uintptr_t**)(game + 0xD8)       // current frontend stage (statemachine info 0x144322980)
```

| Field | Meaning |
|---|---|
| `fe+0xDA0` | int mode: **1 = local** (`IsLocalMode` `0x1438F8C10`), else online path. Never start the world unless it is 1. |
| `fe+0xC7C` | int autologin mode (set from `-autologin`, §4) |
| `fe+0xD9C` | int, set 2 by the InGame stage once entered |
| `pm+0x10`, `pm+0x18` | pending profile tasks; busy if `task+0xF8 != 0` (`0x143C9A160(pm)`) |
| `pm+0x20` / `pm+0x28` | array of profile entries (0x5C8-byte "visual data") / count (= `fe+0x358`) |
| `pm+0xD8` | copy of the **selected** entry (`0x143C85010(pm)` returns it): `+0x04` 16-B gpid, `+0x28` instance-type string |
| **`pm+0x6C0`** | **u8 profile selected** (`0x143C93570`) |
| entry `+0x04` gpid, `+0xE0` last-used time (i64), `+0x538` u8 (checked by select), `+0x28` instance type |
| stage `+0x08` next stage, `+0x10` jobs array, `+0x18` count, `+0x20` current index, **`+0x38` frontend state enum** |

Frontend state enum (`0x1460E3850`): 0 None, 1 Init, 2 Maintenance, 3 FirstPartyUserLoading,
4 FirstPartyUserSignin, 5 FirstPartyUserLinking, 6 ContentPatching, 7 LocalProfiles,
8 OnlineProfiles, 9 LoadingNews, 10 AutoselectProfiles, 11 SwitchingGameServer,
12 SwitchingLocalServer, 13 StartingLocalServer, 14 LoadingLocalData, 15 FinishingLocalWorld,
16 ConnectingToGameServer, 17 LoadingOnlineData, 18 FinishingOnlineWorld,
19 LoadingDataFromInitialReplication, 20 OnlinePermissions, 21 GroupSetup, 22 Quit,
23 ShuttingDownLocalServer, 24 LoggingOut, 25 LeavingSession, 26 Disconnecting, **27 InGame**,
28 Benchmark, 29 CheckForGameUpdates.

UI flag bits seen: `0x8` (main-menu quit-ish), `0x200` (back to a reset stage), `0x800`
NewGameRequested, `0x200000` LoadingRequested (shows the loading screen; also set by respawn /
fast travel), `0x800000` logout, `0x10000000`, `0x20000000`.

### 1.1 Stages and jobs (vtables) [code]

A stage vtable is `{dtor, Update (runs the jobs), Exit (picks the next stage), Enter (builds the job
list)}`; a job vtable is `{dtor, Start, Update → done, End}`.

| Stage vtable | Enter | Update | Exit | What |
|---|---|---|---|---|
| `0x1464C9EE8` | `0x1443353E0` | `0x14437DB10` | `0x144317C00` | **main menu**: one job `show_main_menu` (vtable `0x1464C9810`, Start `0x144333660`, Update `0x14437BBF0`) |
| `0x1464C9F18` | `0x1443350B0` | `0x14437DA60` | `0x144317BF0` | **local game** (below) |
| `0x1464C9DC8` | `0x144334CF0` | `0x14437D4A0` | – | **InGame** (jobs in state 27) |
| `0x1464C9E58` | – | – | – | online path (never) |
| `0x1464C9D08`, `0x1464C9D68` | – | – | – | logout / reset |

- `show_main_menu` Update `0x14437BBF0` returns 1 (job done) when `pm+0x6C0` is set (after its own
  checks of popups/benchmark). The main-menu Exit `0x144317C00` then: flag `0x800000` → logout stage;
  benchmark → `0x1464C9EB8`; **`IsLocalMode(fe)` → local game stage `0x1464C9F18`**; online mode →
  `0x1464C9E58`.
- Local game stage jobs, in order (job vtable → frontend state):
  `0x1464C9640` (1), **`0x1464C9490` StartingLocalServer (13)**, `0x1464C9550` (14 LoadingLocalData),
  `0x1464C9B78` (14), `0x1464C9C78` (15 FinishingLocalWorld), job from `0x1442A8A80` (19
  LoadingDataFromInitialReplication); next stage InGame `0x1464C9DC8`.
- StartingLocalServer (Start `0x1443327F0` queues `0x1442AB9C0` on a task queue): reads the selected
  profile's instance type (`*(pm+0xD8+0x28)`) into the server argument `offlinemode_instance_type`;
  unless `-map` is already on the command line, sets `-map` from `*(mod+0x90)` (a debug map
  override, normally 0) or from the instance type's map; then starts the module **`Rogue.Server`**
  (`0x14332E3C0(*(0x149AC0A90), …, "Rogue.Server", 0, args)`), whose init `0x140980F30` reads `-map`
  and builds the WorldOwner.

## 2. Q1 — Continue from our code

### 2.1 What the buttons do [code]

| UI node (graph) | Execute | Does |
|---|---|---|
| `RClient_ProfileManager_SelectProfile` (Continue / Load) | `0x1435782B0` | `if (SelectProfileByIndex(pm, idx, 0)) { *flags &= ~0x800; *flags \|= 0x200000; }` |
| `RClient_ProfileManager_GetLastUsedProfileData` | `0x14354A010` | index with the largest `entry+0xE0` (overridden by the last-used record `0x143C7CA80`) = the Continue slot |
| `RClient_FrontendNodeStartNewGame` (New Game) | `0x14356B240` | `*flags \|= 0x800 \| 0x200000`; `CreateNewProfile(pm, -showCustomization, in1, in2, gpid)` `0x143C34C10` |
| `RClient_FrontendNodeHasExistingGame` | `0x14356A0C0` | profile count per mode |
| `RClient_FrontendNodeGetIsLoading` | `0x14356A640` | `*(*(game+0x240)+0x1A68)` |

- `SelectProfileByIndex(pm, u32 idx, const char* instanceOverride /*0*/) → bool` `0x143CD9DD0`:
  refuses while busy (`pm+0x10`/`+0x18` task `+0xF8 != 0`); if `idx < pm+0x28` and the entry exists,
  calls `SelectProfile(pm, entry, instanceOverride)` `0x143CB9960`, which copies the entry into
  `pm+0xD8…`, updates last-used and sets `pm+0x6C0 = 1`; returns `pm+0x6C0`.
  **Its first bytes are a protector jump (mutated code): call it, do not hook it.** Resolve it from
  the `call` at `SelectProfile node + 0x43` (`0x1435782F3`, `E8 rel32`), see §7.
- `CreateNewProfile` `0x143C34C10` → `0x143C34870` queues a 0xF0-byte request (vtable `0x1462E6598`,
  reads `-male`/`-female`) on the profile manager; the profile manager then builds the character
  (`0x1453E2AA0`, §5.1) and **stores the save** (`0x1416B5BD0`).

### 2.2 Recipe (main thread) [code for every call; the sequence is inferred]

Thread: the main (window) thread, from a hook of **`RClient_Module::Update` `0x1435FC1F0`**
(player.md §2; it calls the RClient update `0x1438271E0`, which runs the frontend stages, so it runs
in the menus too). Not from the Present/Streamline thread.

```cpp
// after our connect succeeded and BlockSaving() is on
uintptr_t mod = *(uintptr_t *)(base + 0x9ADB058);           if (!mod) return;
uintptr_t game = *(uintptr_t *)(mod + 0x128);               if (!game) return;
uintptr_t fe = *(uintptr_t *)(game + 0xD0);                 if (!fe) return;
uintptr_t holder = *(uintptr_t *)(game + 0xD8);
uintptr_t stage = holder ? *(uintptr_t *)holder : 0;
if (!stage || *(uintptr_t *)stage != base + 0x64C9EE8) return;   // main-menu stage only
if (*(int *)(fe + 0xDA0) != 1) return;                           // local mode only (never online)
uintptr_t pm = fe + 0x330;
if (*(uint8_t *)(pm + 0x6C0)) return;                            // already selected
int n = *(int *)(pm + 0x28);                                     if (n <= 0) return;
int best = -1; int64_t bestT = INT64_MIN;
for (int i = 0; i < n; ++i) {                                    // = GetLastUsedProfileData
    uintptr_t e = ((uintptr_t *)*(uintptr_t *)(pm + 0x20))[i];
    if (e && *(int64_t *)(e + 0xE0) > bestT) { bestT = *(int64_t *)(e + 0xE0); best = i; }
}
if (best < 0) return;
if (SelectProfileByIndex(pm, best, nullptr)) {                   // 0x143CD9DD0
    uint32_t *flags = *(uint32_t **)(fe + 0xC50);
    *flags = (*flags & ~0x800u) | 0x200000u;                     // as the Continue node does
}
```

Retry each frame until `pm+0x6C0` is set (the select refuses while the profile manager is busy).
Then the main-menu job finishes, the local game stage runs StartingLocalServer → … → InGame.

### 2.3 What it needs

The save slot (profile entry; its gpid becomes the server's `client+0x348` / persistence `pc+0x14`,
and the server loads that character from the save file, session_isolation.md §1.1). Nothing else:
the instance type (map) comes from the entry. No Ubisoft call is made by this path beyond what the
local single-player start already does.

## 3. When is it loaded [code]

- Client: `*(int *)(stage + 0x38) == 27` (InGame) or `*(uintptr_t *)stage == base + 0x64C9DC8`;
  the loading flag `*(*(game+0x240)+0x1A68)` (GetIsLoading) back to 0.
- Server: the real `RServer_Client` (`*(*(WorldOwner+0x60)+0x10)`) state `+0x80` == 11 (what
  `player_clone.cpp` already waits for, plus 3 s for the loading screen).
- Persistence component of the real client goes 0 → 1 → 3 → **4** (session_guard logs it); that
  transition happens before the agent is built (client state 1 waits for it).

## 4. Q2 — Command-line switches (all read with `0x1431A1F90(*(0x1499E3588), name)`)

| Option | Read at | Effect |
|---|---|---|
| `-nointro` | `0x1434985A0` (frontend ctor part), `0x14356B570` (`ShouldSkipIntro` node) | no intro movie object (only matters when the platform byte `0x149AC0AC8` is set) |
| `-force_intro` | same | always play it |
| **`-autologin [mode]`** | `0x143852630` (fe ctor, sets `fe+0xC7C`), `0x1434985A0` | skips the intro; mode `""`/other → 2, `new` → 1, `unsupervised` → 3, `once` → 4. **Mode 2: the AutoselectProfiles job `0x14437A560` selects profile index 0 at boot** (`0x143CD9DD0(pm, 0, 0)`), so the main menu ends at once and the world loads: the dev "start in world" path. With no profile it **creates a new one** (`0x143C34C10`, a save write). |
| `-map <path>` | `0x140980F30` (Rogue.Server init), `0x1442AB9C0` | forces the local server's map; without a value on a dedicated server it shows "Start the game server with -map …" |
| `-instance_type <zone>` | new-profile fill `0x1453E2AA0` | instance type written into a **new** character (default `default_start_zone`; others `dlc1_zone`, `dlc2_zone`, `dlc3_zone`, `dlc3prologue_zone`, `gym_zone`) |
| `-male` / `-female` | `0x143C34928` (new-profile request) | gender of a new profile |
| `-showCustomization` | `0x14394C770` | new game opens character customization |
| `-benchmark`, `-benchmark_quit` | `0x1437A2CF0` | benchmark stage instead of the menu |
| `-skipServerLoadingInnerGraph` | `0x140F17530…` (server graph nodes) | skips parts of the server loading graph (not traced) |
| `-loadingwaitsforstreaming`, `-nosequencecamera`, `-disable_dynamiccampaign`, `-noai`, `-noaispawning`, `-noambientnpcspawning` | world.md §3d | – |

Not found as options: `-skip`, `-autoload`, `-level`, `-load`, `-world`, `startmap`, `nosplash`.
Splash/legal/brightness/language screens are UI-graph states (`RClient_FrontendUIFlagsNode_*Done`
nodes `0x14355B…`), not command-line switches. `ShouldSkipNoticeScreens` (`0x14356B110`) is a
platform virtual (`*(0x149AC0AC0)` vtable `+0x128`).

For the FiveM flow: do **not** pass `-autologin` (it would start the world before our connect
screen). `-nointro` is safe to pass. Then §2.2 after connecting.

## 5. Q3 — Neutral character

### 5.1 Facts [code]

- Profile `P` fields (reflection `0x140FB1370`, all relative to `P = field(C+0x430)`): `+0x38`
  myGpid, `+0x3C` myIsTrialAccount, `+0x40` myIsBot, `+0x44` myDeleteTimestamp, `+0x48`
  myIsCloudSynced, `+0x4C` myLastCloudSynced, `+0x50` myCreatedChangelist, **`+0x54`
  myIsNewCharacter**, `+0x58` myIsCustomized, `+0x5C` myIsMale, `+0x60` myIsJoinable, `+0x64`
  myLastUsed, `+0x68` myTimePlayed, `+0x6C` myFacialCustomizationValues, then myPronounType,
  myCurrentOverrides, myCurrentTransmogData, myCurrentWeaponInfo, myCurrentBansheeOverrides,
  myCurrentBansheePattern. (Each is a 4-byte handle; access with
  `0x141075CC0(h - *(u16*)h, *(u16*)(h+2))`.)
- New-profile fill `0x1453E2AA0(req, holder, cloudSynced)`: `AddNewCharacter(L)` (`0x14103B4A0`,
  sets myIsNewCharacter = 1 and myLastUsed), then myGpid = `req+0x5C`, myIsMale = `req+0x49`,
  `+0x3C` = 1, `+0x40` = 0, myIsCustomized = `req+0x48`, myIsCloudSynced = arg, `+0xE0` =
  `req+0x4A`, myLastUsed = now; **`C+0x328` → `+0x3C` instance type = `"default_start_zone"`**
  (`"dlc3prologue_zone"` when `req+0x4A`, or `-instance_type`), `+0x38` = `"default_instance_name"`;
  `C+0x428 → +0x48 → +0x38` = `req+0x4C`; then serializes the holder for the store.
- Instance types (enum `0x1458DC090`): DefaultStartZone, DLC1Zone, DLC2Zone, DLC3Zone,
  DLC3PrologueZone, GymZone. The base game, prologue included, is **one instance,
  `default_start_zone`**; the open world is that same map [inferred: no separate prologue zone for
  the base game, unlike DLC3].

### 5.2 Why not the game's New Game

New Game creates a new save slot in the profile manager and stores it. With `BlockSaving()` on, the
store is skipped and reported done, so the slot exists only in the client profile manager; the
server's persistence component then reads the **file** (state 0–1) and does not find the gpid →
state 0xB (error) [inferred from session_isolation §1.1]. Without blocking it writes a real save slot
(and counts against the save limit). Either way it starts the prologue with customization. Avoid.

### 5.3 Server-side swap at load (recommended experiment) [calls: code; effect: inferred]

In the existing `PersistenceTick` hook (`session_guard.cpp`), after the original call, when a
non-silenced `pc` goes **3 → 4** and the mod wants a neutral character (saving already blocked —
must stay blocked until exit, which `BlockSaving()` does). At that point the character is selected
in `L` but no agent exists (the client waits in state 1 for `pc` state 4):

```cpp
uintptr_t L = *(uintptr_t *)(pc + 0x210);
uint8_t gpid[16]; memcpy(gpid, (void *)(L + 0x3F8), 16);            // = pc+0x14, the selected one
int oldIdx = FindByGpid(L, gpid);                                   // 0x141060410
int idx = AddNewCharacter(L);                                       // 0x14103B4A0; appends a default C
// the list may have moved: re-read it
uintptr_t list = *(uintptr_t *)Field(L + 0x3D8);                    // character array (0x438 B each)
uintptr_t Cold = list + oldIdx * 0x438, Cnew = list + idx * 0x438;
uintptr_t Pold = Field(Cold + 0x430), Pnew = Field(Cnew + 0x430);
((uint8_t *)Field(Pold + 0x38))[15] ^= 0xA5;                        // move the old one out of the way
memcpy((void *)Field(Pnew + 0x38), gpid, 16);                       // the new one takes the gpid
*(uint8_t *)Field(Pnew + 0x5C) = male;                              // myIsMale
*(uint8_t *)Field(Pnew + 0x58) = 1;                                 // myIsCustomized (no editor)
// instance type: copy the engine string Field(Field(Cold+0x328)+0x3C) into Cnew's, or write
// "default_start_zone" as 0x1453E2AA0 does; +0x38 instance name likewise
SelectCurrent(L);                                                   // 0x14108C5A0 → L+0x3E0 = Cnew
```

`Field(h) = 0x141075CC0(h - *(u16*)h, *(u16*)(h + 2))`. Leave `myIsNewCharacter` = 1 at first and
log what happens; clear it (`Field(Pnew+0x54)`) if it triggers new-character flows.

What the new character starts with [inferred]: default inventory/skills, no quest progress, so the
main quest starts at its beginning (the prologue / intro cinematic,
`IntroCinematicRespawnSettings::ShouldPlayIntroCinematic`, `isIntroCinematicRequired`), and its
saved position is empty, so it enters at the zone's default start. Quest scripts may lock the player
in the prologue area or restrict tools until the escape is done. **Not traced:** which data
(C vs `L+0x408/+0x410` vs the client save data `client+0x3C0`) holds the world/quest state and the
position. Hence the order below.

### 5.4 Recommended order

1. First ship with the player's own character (Continue, §2) — players past the prologue get the open
   world; progress is never stored; the server overrides look (already done), position (§6),
   time/weather (world.md).
2. Then try §5.3 and check in game whether the prologue takes over. If it does, the fallback is a
   *copy* of the player's character with only the inventory/skills reset, not traced here.

## 6. Q4 — Spawn position (world.md §2b, unchanged)

Server thread (WorldOwner tick hook), once the real client is in state 11:
`agent = *(client+0xA0)`; check `*(int*)(agent+0x514) == 2`; `tp = *(agent+0x6A8)` (vtable
`0x14597B820`); build a 0x50-byte `TeleportRequest` (pos, heading at `+0x30`, kind `+0x28` = 1,
override `+0x3C` = 1, start time `+0x48` = `*(T+0)`) and call `tp->vfunc[+0x28]` (`0x140D646B0`).
It waits for streaming, sets the respawn point and notifies the client. Also
`SetRespawnPoint(agent, pos, heading, 3)` `0x140D73620` so a death respawns at the server's point.
Lead (not traced): `AddClientAgentToWorld` `0x1408FB510` places the agent with
`0x140D73620(agent, agent+0x94, heading, 6)`; changing the agent's position before state 7 → 8 would
spawn it there directly, without a teleport after the load.

## 7. Addresses and patterns

| Function | VA | Pattern |
|---|---|---|
| `GetClientGame()` (`*(0x149ADB058)+0x128`) | `0x143594C20` | `48 8B 05 ? ? ? ? 48 85 C0 74 08 48 8B 80 28` |
| `SelectProfile` node Execute (call to SelectProfileByIndex at `+0x43`) | `0x1435782B0` | `40 53 48 83 EC 20 48 8B CA BA 01 00 00 00 E8 ? ? ? ? 48 8B 1D ? ? ? ? 48 85 DB 74 47 48` |
| `SelectProfileByIndex(pm, idx, override)` (protector stub, call only) | `0x143CD9DD0` | `E9 ? ? ? ? 5B E9 ? ? ? ? 94` (fragile; prefer the call target above) |
| `SelectProfile(pm, entry, override)` | `0x143CB9960` | `4C 89 44 24 18 55 53 57 41 55 41 56 41 57 48 8D AC 24 48 FD` |
| `GetProfileEntry(pm, idx)` | `0x143C83D60` | `39 51 28 76 0B 48 8B 41 20 8B D2 48` |
| `IsProfileSelected(pm)` (`pm+0x6C0`) | `0x143C93570` | `0F B6 81 C0 06 00 00 C3 CC CC CC CC` |
| `IsLocalMode(fe)` (`fe+0xDA0 == 1`) | `0x1438F8C10` | `83 B9 A0 0D 00 00 01 0F 94 C0 C3 CC` |
| `GetLastUsedProfileData` node Execute | `0x14354A010` | `40 56 48 83 EC 60 48 8B 72 20 8B 46` |
| last-used record `(pm, out)` | `0x143C7CA80` | `48 89 5C 24 08 57 48 83 EC 20 48 8D B9 C8 06 00` |
| `StartNewGame` node Execute | `0x14356B240` | `40 56 48 83 EC 50 48 8B 05 ? ? ?` |
| `CreateNewProfile(pm, showCust, a, b, gpid)` | `0x143C34C10` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 80 B9 C0 06` |
| `show_main_menu` job Update | `0x14437BBF0` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 80 79 2B 00 48` |
| main-menu stage Exit (next stage) | `0x144317C00` | `48 89 5C 24 08 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 48 8B F1 E8` |
| local game stage Enter | `0x1443350B0` | none unique (use the stage vtable `0x1464C9F18`) |
| StartingLocalServer task | `0x1442AB9C0` | `48 8B C4 55 48 8D 68 A8 48 81 EC 50 01 00 00 48 89 58 F0 48 89 70 E8 ?` |
| AutoselectProfiles job Update (`-autologin`) | `0x14437A560` | `48 89 5C 24 18 48 89 74 24 20 55 57 41 54 41 56 41 57 48 8B EC 48 83 EC 60 48 8B 71` |
| frontend ctor part (intro / `-nointro`) | `0x1434985A0` | `48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8D AC 24 D0 D5` |
| `fe` ctor (`-autologin` parse) | `0x143852630` | `48 8B C4 57 48 81 EC 90 00 00 00 48 89 58 10 48` |
| `RClient_Module::Update` (main-thread hook) | `0x1435FC1F0` | player.md §2 |
| `AddNewCharacter`, `SelectCurrent`, `FindByGpid`, field accessor, `PersistenceTick` | | session_isolation.md §8 |

Data (build-specific, re-check after updates): `RClient_Module*` global `0x149ADB058` (read it
through the `GetClientGame` pattern: `rip+7+disp32` at `+3`); stage vtables `0x1464C9EE8` (main
menu), `0x1464C9F18` (local game), `0x1464C9DC8` (InGame).

## 8. Risks

- **Online path.** The main-menu Exit goes online if `fe+0xDA0 != 1`. Only select while it is 1.
- **Thread.** The profile manager and stages are main-thread objects; calling from the Present
  thread races them.
- `SelectProfileByIndex` is protector-mutated: never hook or patch it; calling it is what the game
  itself does from clear code.
- Selecting while a popup/conflict dialog is open (`show_main_menu` `+0x30`, save conflicts,
  `HasExceededSaveGameLimit`) may be ignored or leave the dialog; retry and log.
- `-autologin` writes a new save if the account has no profile.
- §5.3: unknown consumers of `myIsNewCharacter`; the prologue may take over; a wrong gpid order
  leaves `L+0x3E0` wild (`SelectCurrent` has no -1 check). Saving must stay blocked until exit.

## 9. First in-game test

1. Add a main-thread hook (`RClient_Module::Update`) that only **logs**, once per second: `stage`
   vtable RVA, `*(int*)(stage+0x38)`, `fe+0xDA0`, `fe+0xC7C`, `pm+0x28`, `pm+0x6C0`, `*flags`.
   Walk menu → Continue → in game by hand: expect stage `0x64C9EE8` (main menu) → `0x64C9F18`
   (state 13, 14, 15, 19) → `0x64C9DC8` (27), `fe+0xDA0 == 1`.
2. Then from the F8 window after connecting: run §2.2 once. Expect the same stage sequence without
   touching the menu, the loading screen, and the server's real client reaching state 11.
3. Teleport (§6) to a server point 3 s after state 11.
4. Separately, §5.3 with logging of `idx`, `oldIdx`, `L+0x3E0` before/after, then watch whether the
   prologue starts.
