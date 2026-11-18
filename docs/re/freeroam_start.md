# Freeroam start: open world for every player, whatever their story progress (static analysis)

Same build and conventions as `session_start.md` / `world.md` (`afop_dump.exe`, image base
`0x140000000`). **[code]** = read in the disassembly, **[inferred]** = deduced, check in game. Nothing
here was run in game. Every pattern in §8 has exactly one hit in both `afop.exe` and `afop_dump.exe`,
at the same VA.

Problem (two-PC test, 2026-11-19): a tester with a fresh install is still in the prologue (RDA
facility), so "Continue" puts them there. Goal: every player in the open world at a server-chosen
point, basic abilities available, prologue skipped, nothing saved.

## 0. Summary

- **The start point is chosen on the server, per character, from the character save, when the
  agent is built** (`CreateClientAgent` → `0x1410DF4A0` → `0x1410DC610` → `0x14105FB00`) [code]:
  saved location (`myLocationData`, restored from `myRestorePointLocationData`) if there is one,
  else the **first respawn point of the world's respawn-point list if it is flagged
  `isIntroCinematicRequired` and `IntroCinematicRespawnSettings::ShouldPlayIntroCinematic` says
  yes** — that is the new-game/prologue start. There is no separate prologue zone or map for the base
  game: everything is `default_start_zone`; the prologue is quest state + position [code for the
  selection; that the intro point is the RDA facility is inferred].
- **Position is the cheap part.** Either (a) keep the existing teleport after load (world.md §2b), or
  (b) before the agent exists (persistence `pc` 3 → 4, as in session_start.md §5.3) write the
  character's location data (`X+0xB0` and the restore point `X+0xB4`, §2.2) so the resolver spawns
  the agent at the server's point, or (c) the dev switch **`-startspawnposition "#x,y,z#heading"`**
  (parsed into `WorldOwner+0x170`, consumer not found, §2.4).
- **The prologue is quest state, and the game has a server-side quest skip** used by its own
  "Skip Quests" script node and by the campaign-skip feature: `SkipQuest(questSystem, questUid, -1)`
  `0x140F46540` (runs the quest's own skip path) and `StartQuest` `0x140F551B0`; quest system =
  `*(SW+0x3D8)`, quest DB = `*(SW+0x190)` (§3) [code]. Skipping the prologue quests on the server,
  in the session only (saves are blocked), is the lever for Q2.
- **The game also has a full "Campaign Skip" flow** (`Quest:RequestCampaignSkip` → server
  `0x140F4E540` → data script → `SkipMainCampaign` → quest-system state machine) [code]. Its client
  restriction enum includes **`NoDlcOwnership`**: it is a paid (DLC) feature. **Do not force it for
  players who do not own it** (that would be bypassing an entitlement). Use it only if
  `GetCampaignSkipRestriction` returns 0 for that player (§4).
- **Prologue blockers** (§5): quest-driven playable areas (`Script:SetPlayableAreaNode`, per-agent
  `myActivePlayableAreas`, server teleports back with reason `OutsidePlayableArea` /
  `LeavingQuestProximity`), the intro respawn point / cinematic (`ShouldPlayIntroCinematic`
  `0x14126F990`), and abilities/items that the prologue quests grant (which the quest skip path is
  meant to grant [inferred]). Mount unlocks stay on the existing `HasPerm` hook.
- **No Kinglor / zone identifiers in the exe**: landmark, region and quest names are data. Dump them
  at runtime (§6) and take spawn coordinates from a player already in the open world.
- Recommended first experiment: §7.

## 1. How a profile's start is decided

### 1.1 Character world save `X` [code]

`X = Field(C+0x328)` (`C = *(L+0x3E0)`, `Field(h) = 0x141075CC0(h - *(u16*)h, *(u16*)(h+2))`;
`0x141075B90(&C*)` does exactly this). Reflected fields (ctor chain `0x140FAEFB0` → `0x140FAF2D0` →
`0x140FAF600`):

| handle | field | notes |
|---|---|---|
| `+0x38` | myInstanceName | `"default_instance_name"` |
| `+0x3C` | myInstanceType | `"default_start_zone"`; **rewritten by `0x1410DF4A0` to the server's current instance type** on every load |
| `+0x40` | myHasPosition | (legacy pair, the resolver reads `+0xB0` below) |
| `+0x44` / `+0x48` | myPosition / myLookHeading | |
| `+0x4C` | myLastPartyUID | |
| `+0x50` | myDisconnectedGracefully | |
| `+0x54` / `+0x58` / `+0x5C` | myCurrentLandmark / myDiscoveredLandmarks / myLandmarkTypesVisitCount | |
| `+0x60` | myCurrentQuest | |
| `+0x70…+0x80` | myRestorePointHasPosition, …Position, …LookHeading, …CurrentLandmark, …CurrentQuest | |
| **`+0xB0`** | **myLocationData** `LD` | what the spawn resolver reads |
| **`+0xB4`** | **myRestorePointLocationData** `LDr` | copied into `LD` on a normal load (`0x14114E3D0`) |
| `+0xB8` | string (transfer source instance; non-empty → zone-transfer path) | |

`LD` (nested reflected struct, handles): **`+0x38` valid/has-position (byte, bit 0)**, **`+0x3C`
position (float[3])**, **`+0x40` heading (float)**. Accessors: `HasSavedPos(X)` `0x141086AF0`,
`SavedPos(X)` `0x141075910`, `SavedHeading(X)` `0x141075860` [code].

Other per-character save objects seen: game-mode progression (`myGameModeProgressionData`:
`myStartingQuests`, `myCompletingQuests`, `myMaximusWorldLevels`, reflection `0x140EF9480`);
agent save sub-object with `myDiscoveredSafeSpawns`, **`myActivePlayableAreas`,
`myHasModifiedPlayableArea`, `myActiveOffworldPlayableArea`**, `myIsInOffworldGameplay`
(reflection `0x140A36E50`); quest states `myQuestStates` [code: field names; owners not all traced].

### 1.2 Server path at agent creation [code]

```
CreateClientAgent 0x14092B140  (RServer_Client state 5)
 └─ 0x1410DF4A0(agent+0x708, client+0x3C0 /*party guid*/, owner, client+0x49 /*joined existing phase*/)
     X = Field(C+0x328);  X.myInstanceType := server instance type
     moveType = joinedExistingPhase ? 0 : (transferString ? 2 : 1)
     if (moveType == 1) 0x14114E3D0(X)          // LD := restore-point LD, if valid
     0x1410DC610(agent+0x708, &req{moveType, zone, party…})   // logs "Parameters: Agent [%s] MoveType [%s] HasNewParty [%s] Zone [%s]"
      └─ 0x14105FB00(ctx, &out, &req)            // pick the spawn
         then switch(moveType) places the agent (jump table 0x1410DCA80)
```

`moveType` = respawn-reason enum `0x145A4A740`: 0 EnterWorldWithExistingPhase, 1
EnterWorldWithNewPhase (normal single-player load), 2 EnterWorldAfterZoneTransfer, 3 Respawn, 4
Teleport, 5 TeleportToLastValidPosition, 6 RollbackFromCheckpoint.

`0x14105FB00` (spawn resolver), in order [code]:
1. moveType 0, no party: if `HasSavedPos(X)` → `out = SavedPos/SavedHeading`, type 1.
2. moveType 2: zone-transfer point from the transfer strings.
3. (unless already resolved, `out+0x15`) respawn point found for the agent in
   `*(world->vf+0x108()+0x520)+0x18` (`0x14120E0B0`), types 0→2, 1→3.
4. else **intro start**: `rp = first entry of *(R+0x470)+0x88` (`0x1412187E0`); if
   `rp+0x82` (`isIntroCinematicRequired`, parsed for respawn-point type 1 at `0x1410C75CE`) and
   `ShouldPlayIntroCinematic(*(R+0x478)+0x28, agent->vf+0x108())` (`0x14126F990`, evaluates the BBV
   `myShouldPlayIntroCinematicBBV`) → spawn there, type 0. **This is the new-character prologue
   start** [inferred: a character with no location and the intro BBV true].
5. else moveType 0 with a party → `0x14101B580`; moveType 5 → saved position; otherwise
   fallback `0x14107C860` (reads `X` again; uses the location data [inferred]).

`R = *(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8)` (server: the first). `R+0x470` respawn-point
manager, `R+0x478` respawn settings (`myIntroCinematicSettings`, `myShouldPlayIntroCinematicBBV`,
`myOutsidePlayableArea*`, `myInsideNonPlayableArea*`, `myOutsideOffworldPlayableArea*`, reflection
`0x141226F20`).

### 1.3 New game [code, from session_start.md §5]

`CreateNewProfile` → `0x1453E2AA0`: new `C` with `myIsNewCharacter = 1`, instance type
`"default_start_zone"` (`"dlc3prologue_zone"` for the expansion character, i.e. the DLC start — do
not use), empty location data. So a new character takes branch 4 above. No "start in zone X /
skip prologue" parameter exists on this path; the only other instance types are `dlc1_zone`,
`dlc2_zone`, `dlc3_zone`, `dlc3prologue_zone` (DLC content, entitlement-gated) and `gym_zone` (a test
map) [code: strings and enum `0x1458DC090`].

### 1.4 Strings that do not exist

No `skipprologue`, `skip_intro`, `StartZone`, `DevStart`, `QuickStart`, `freeroam`/`FreeRoam` start
option (the only `FreeRoam` is a telemetry/UI-context enum `0x1460E0890`), `sandbox`, `-startpoint`,
no `kinglor`. Prologue/tutorial quest names are data.

## 2. Position levers

### 2.1 Teleport after load (works today)

world.md §2b: player teleport controller `Request` on the server once the real client is in state
11, plus `SetRespawnPoint(agent, pos, heading, 3)`. Independent of story progress. Note: the campaign
skip code sets `*(agent+0x6A8)+0xD5 = 1` while it runs and back to 0 at the end
(`0x140E3D857`, `0x140F5A156`); `+0xD5` is a teleport-controller byte the game uses during scripted
skips [code; meaning inferred: "suppress/hold"].

### 2.2 Spawn directly at the server point (before the agent exists) [calls: code; effect: inferred]

Server thread, in the existing `PersistenceTick` hook, when the real `pc` goes 3 → 4 (agent not yet
built, saving blocked):

```cpp
uintptr_t L = *(uintptr_t *)(pc + 0x210);
uintptr_t Cpp = L + 0x3E0;                                  // &C*
uintptr_t X = GetWorldSave(&Cpp);                           // 0x141075B90 (= Field(C+0x328))
for (uint32_t h : {0xB0u, 0xB4u}) {                         // location data, restore-point location data
    uintptr_t LD = Field(X + h);
    *(uint8_t *)Field(LD + 0x38) |= 1;                      // valid
    memcpy((void *)Field(LD + 0x3C), pos, 12);              // float[3]
    *(float *)Field(LD + 0x40) = heading;
}
```

On a normal load (moveType 1) `0x14114E3D0` copies `LDr` → `LD`, so set both. The resolver then
skips the intro point only if `ShouldPlayIntroCinematic` is false; for a brand-new character also
hook `0x14126F990` to return 0 (§5.2). Check in game which branch `0x14105FB00` took (log its
`out` at return, `+0x00` pos, `+0x15` resolved).

### 2.3 `ClearSavedSpawnPoints`, `Unstuck`, `TeleportToSector`, `Blue_Agent_FastTravel`…

Server debug command names (table `0x145975130`, 226 entries; dispatcher not found, the table has no
direct code reference — likely behind the protected debug message handler). Not usable as is.

### 2.4 `-startspawnposition` [code: parse; consumer not found]

WorldOwner ctor (`0x140FD8440`) allocates a 0x14-byte struct at **`WorldOwner+0x170`** with
`0x1408AF930`: `+0x01` = `-record_replay`, `+0x02` valid, `+0x04` x, `+0x08` y, `+0x0C` z, `+0x10`
heading, from `-startspawnposition "#%f,%f,%f#%f"` (parsed with `0x143191C80`, value option). No
direct reader of `[x+0x170]` + `byte [+2]` was found by byte scan (the consumer is probably reached
through a getter or protected code). Low priority; §2.2 is a stronger lever.

## 3. Quest system (server) — skipping the prologue [code unless marked]

| Object | Where |
|---|---|
| quest system `QS` (0x178 B, ctor `0x140DBCC60(QS, world, questDb)`) | **`*(SW+0x3D8)`** (server world init `0x14103E286`) |
| quest DB | **`*(SW+0x190)`** (= `QS+0x10`); entries at `+0x10` (stride 0x18, object at `+0x10`), count `+0x18` |
| quest state entry (from `FindQuestState`) | `+0x60` quest UID (16 B), `+0x1D0` quest data, **`+0x1F9` IsBlockingCampaignSkip** |
| quest data | `+0x40/+0x48` UID |
| quest instance (`0x140EB9E90(QS, uid)`) | `+0x60` state (2 = skipping), `+0x68` objective index, `+0xA8`, `+0x100`, `+0x128` |
| campaign-skip object `S` (0x170 B) | `*(QS+0xB0)`: `+0x00` world, `+0x10…+0x58` listener delegate (fn `+0x50`, ctx `+0x58`), `+0xB0` int request state, `+0xB4` int skip state machine, `+0xB8` current quest, `+0xC0` target quest, `+0xD0` completion delegate, `+0x130` 5 s timer, `+0x160` byte |
| quest settings | `*(R+0x278)`: `+0x58/+0x60` UID of the campaign-skip quest; `IsMainCampaignQuest(settings, uid)` `0x1427D06A0` |

Functions:

| Function | VA | Notes |
|---|---|---|
| **`SkipQuest(QS, const u8 uid[16], const int* objective /*-1 = whole quest*/)`** | `0x140F46540` | finds the instance, sets it skipping (`+0x60 = 2`), skips its objectives (`0x140E0CAF0(inst, id, -1)`) or the quest (`0x140E30410(inst, 1, -1)`) — the quest's own data-authored skip path (`Quest:SkipAction` / `Quest:PreSkipCondition` nodes) [code; that the skip actions put the player/world in the post-quest state is inferred] |
| `StartQuest(QS, Handle* out, questData, const int* flags /*0*/)` | `0x140F551B0` | used for quests not yet started; release `*out` with `0x143261190` |
| `FindQuestState(questDb, questData)` → entry or 0 | `0x1427B0460` | |
| `FindCampaignSkipQuest(questDb)` → entry | `0x1427B02C0` | first entry matching the settings UID and not blocking |
| `SkipQuests(scriptCtx, world, {questData** arr; u32 n})` (node `Script:Quest:SkipQuests`, Execute `0x140E88C00`) | `0x140E3D8E0` | for each: not started → `StartQuest`; else unless `+0x1F9` → `SkipQuest(QS, entry+0x60, &-1)`; then waits |
| `QuestSystem::Update` (server world update `0x14115A809`) | `0x140F5A040` | runs the `S+0xB4` skip state machine (1 → start/skip next, 2 → wait, 3 → done, callback) |

Recipe [calls: code; sequence and effect: inferred], server thread (WorldOwner tick), once the real
client is in state 11:

```cpp
uintptr_t SW = /* server world */, QS = *(uintptr_t *)(SW + 0x3D8), qdb = *(uintptr_t *)(SW + 0x190);
// 1. log every quest state: entry ptr, UID (+0x60), data (+0x1D0), +0x1F9, instance state (0x140EB9E90 → +0x60)
// 2. for the prologue chain (UIDs found by step 1 on a prologue save), oldest first:
int all = -1;
SkipQuest(QS, (const uint8_t *)(entry + 0x60), &all);      // 0x140F46540
// 3. wait until the instance is gone / the next main quest is active, repeat (the game's own loop
//    does one quest per QuestSystem::Update tick, §4.2)
```

Saving is blocked, so the skipped state never reaches the save.

## 4. The game's Campaign Skip (DLC-gated, reference only) [code]

### 4.1 Client

- Node `Quest:RequestCampaignSkip` (Execute `0x143C59620`) → `RequestCampaignSkip(cqm, const u8
  uid[16])` `0x143B5ED00` (`cqm = *(localClientAgent+0x270)`): writes the uid into a replicated
  struct of type `*(0x1499A1F48)` (`+0x30/+0x38`, dirty `+0x28`) and sends it with `0x142A7C5D0`;
  telemetry key `campaignSkipped`.
- `Quest:GetCampaignSkipRestriction` (Execute `0x143C464A0`) → `0x143AA1730(cqm, int* out)`. Enum
  `0x146264C60`: **0 None, 1 InCombat, 2 InParty, 3 IsOnFlyingMount, 4 IsUnderwater, 5 IsInAir,
  6 BlockedByQuest, 7 NoActiveMainQuest, 8 FastTravelBlocked, 9 NoDlcOwnership, 10 TrialMode**.
  `NoDlcOwnership` = `*(agent+0x338)->vf+0x28(3)` and `(4)` both false.
- `Quest:IsSkippingCampaign` (Execute `0x143C46500`): `*(cqm+0x50)` in {2, 3}.

### 4.2 Server

- Handler of `*(0x1499A1F48)` (registered in `0x140DBCC60` at `0x140DBD7E8`): `0x140EC51F0(QS, msg)`
  → `obj = 0x1427BB970(QS+0x10 db, msg+0x30)` → `CampaignSkipBegin(S, obj+0x1D0)` `0x140F4E540`.
- `CampaignSkipBegin`: refuses if `S+0xB0 != 0`, if the profile `agent+0x6E0` vf+0x28 (in party),
  if the current main quest has `+0x1F9`, if no campaign-skip quest, or if no script listener
  (`S+0x50 == 0`); else sends `*(0x1499A1F70)` to the client, `S+0xB0 = 2`, calls the listener
  (`Script:Quest:SkipCampaignScriptListener` in quest data).
- The data script then calls `Script:Quest:SkipMainCampaign` (Execute `0x140E88AD0` →
  `SkipMainCampaign(ctx, world, target)` `0x140E3D6A0`: `S+0xC0 = target`, `S+0xB4 = 1`), and
  `QuestSystem::Update` skips quest after quest with `SkipQuest` until the target.

**Do not drive this for players without the DLC** (restriction 9). The generic `SkipQuest` (§3) is the
base-game primitive the same machinery is built on; use it for the base-game prologue only.

## 5. What blocks free play after a move, and neutralisers

### 5.1 Playable area (quest-set) [code: names/nodes; enforcement path inferred]

- Per-agent save state: `myActivePlayableAreas`, `myHasModifiedPlayableArea`,
  `myActiveOffworldPlayableArea` (reflection `0x140A36E50`); set by `Script:SetPlayableAreaNode`
  (node vtable `0x145A95300`, Execute `0x1411EB910`), observed by `Script:PlayableAreaListenerNode`
  (Execute `0x1411E0150`). Volume types: `ActivatablePlayableArea, NonPlayableArea,
  OffworldPlayableArea` (`0x145C479A8`), `VolumeModifier_PlayableArea`.
- When outside, respawn settings `myOutsidePlayableAreaTimer` / `…TimerAction` / UI notification
  apply, and the server teleports the player with a teleport reason from
  `LandmarkGatherPlayers, LandmarkTeleport, OutsidePlayableArea, InsideNonPlayableArea,
  OutsideOffworldPlayableArea, LeavingQuestProximity, RemountDirehorse` (`0x145C41FC0`).
- Neutraliser candidates: (a) skip the prologue quests (§3) so their areas are released by the quest
  data; (b) veto teleports the mod did not issue in the teleport controller `Request` `0x140D646B0`
  (world.md §3e) — find which request field carries this reason by logging requests in game.

### 5.2 Intro cinematic / intro spawn [code]

`ShouldPlayIntroCinematic(settings, worldOrAgent)` `0x14126F990` (single caller, the resolver
`0x14105FD7E`): hook to return 0 → a new character no longer takes the intro respawn point. Also the
boot-flow intro is unrelated (logo sequence, boot_flow.md §3).

### 5.3 Abilities, items, HUD

- Mount unlocks: existing `HasPerm` hook (`0x142A74DF0`).
- Skills/items/recipes that the prologue grants: expected from the quests' skip actions when using
  §3 [inferred]. Debug-command names that hint at the systems (not callable as is): `Buy_All_Talents`,
  `Add_Talent`, `Talent_Reward_All`, `Blue_Unlock_Recipe_All`, `UnlockFastTravel`,
  `Blue_Add_Item_Using_CraftingConfig_And_Equip`, `Blue_Grant_Reward`.
- Quest-side input/mount blocks: `Script:Quest:BlockMountMovement`, `SetPlayerFlyingMountCallBlock`,
  `…DismountBlock`, `…BurstInputBlock`, `Script:LockWeapon`, interaction blockers — all script nodes
  driven by the active quests; they go away with the quests.
- HUD/tutorial overlays: UI pieces `Tutorials`, `QuestTracker` (world_control.md §1b).
- `-disable_dynamiccampaign` only skips `SW+0x3E0` (dynamic campaign), not the main quest line.

## 6. Identifiers (zones, quests, landmarks)

Not in the exe. Runtime dumps, server thread:
- quest DB `*(SW+0x190)`: for each entry, UID `+0x60`, data `+0x1D0`, `+0x1F9`; plus
  `IsMainCampaignQuest(*(R+0x278), uid)` `0x1427D06A0`; the current main quest is profile
  `myCurrentMainQuestUID` / `X+0x60` myCurrentQuest. Run once on the prologue save and once on a
  save past the prologue to get the prologue UIDs and the first open-world main quest.
- open-world spawn coordinates: from a player already in Kinglor (our server has positions), or
  the landmark list (`Blue_Query_Landmarks` exists as a debug command name only).
- Instance type is always `default_start_zone` for the base game, so no zone change is needed.

## 7. Recommended first experiment

1. **Log only** (no behaviour change), on the prologue tester's PC: in the server tick, once the real
   client is in state 11, dump the quest DB (§6) and the active quest instances; hook `0x14105FB00`
   (log `req[0]` moveType and `out` on return) and `0x14126F990` (log result).
2. Same PC: teleport to an open-world point (world.md §2b) and watch for a forced teleport back /
   timer (log teleport-controller `Request` calls with all fields): confirms §5.1.
3. Call `SkipQuest(QS, uid, &-1)` (`0x140F46540`) on the current prologue quest, one at a time, log
   the next main quest; repeat until the main quest is the first open-world one; then teleport. Check
   inventory/bow/abilities and that saving stays blocked (no UPC writes).
4. Later, for every joiner: §2.2 (location data before the agent exists) + `ShouldPlayIntroCinematic`
   → 0 + §3 skip of the prologue UIDs found in step 1. For "new character from scratch" (Q3), combine
   with session_start.md §5.3 (`AddNewCharacter` at `pc` 3 → 4): the new character then has no quest
   progress, so step 3's skip list must start at the first prologue quest (start it with
   `StartQuest` if it is not running yet, as `SkipQuests` does).

## 8. Addresses and patterns (unique in afop.exe and afop_dump.exe, same VA)

| Function | VA | Pattern |
|---|---|---|
| spawn resolver `(ctx, out, req)` | `0x14105FB00` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC 50 4C 8B 61` |
| move-agent resolver `(agent+0x708, req)` | `0x1410DC610` | `48 89 5C 24 20 55 56 57 41 54 41 57 48 8D AC 24 90` |
| load char → agent, pick moveType | `0x1410DF4A0` | `48 89 5C 24 08 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 70 4C` |
| restore point → location data `(X)` | `0x14114E3D0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 81 B4` |
| `GetWorldSave(&C*)` → `X` | `0x141075B90` | `48 89 5C 24 08 57 48 83 EC 20 48 8B 11 0F B7 82 28 03 00 00 48 8D 9A 28 03 00 00 0F B7 BA 2A 03 00 00 48 2B D8 48 8B 43 08 48 85 C0 75 0C 48 8B CB E8 8A` (*fragile*: ends in call disp) |
| `HasSavedPos(X)` | `0x141086AF0` | `48 89 5C 24 08 57 48 83 EC 20 0F B7 81 B0 00 00 00 48 8D 99 B0 00 00 00 0F B7 B9 B2 00 00 00 48 2B D8 48 8B 43 08 48 85 C0 75 0C 48 8B CB E8 2D` (*fragile*) |
| `ShouldPlayIntroCinematic` | `0x14126F990` | `48 89 5C 24 10 57 48 81 EC 80 00 00 00 48 83` |
| `-startspawnposition` parse | `0x1408AF930` | `48 89 5C 24 18 57 48 83 EC 40 C6` |
| quest system ctor `(QS, world, questDb)` | `0x140DBCC60` | `48 89 5C 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 90 48 81 EC 70 01 00 00 45` |
| **`SkipQuest(QS, uid, &objective)`** | `0x140F46540` | `48 89 5C 24 18 57 48 83 EC 20 49 8B D8 E8` |
| `StartQuest(QS, &h, questData, &flags)` | `0x140F551B0` | `48 89 5C 24 08 57 48 83 EC 40 41 8B 01` |
| quest instance by uid `(QS, uid)` | `0x140EB9E90` | `48 89 5C 24 08 48 89 7C 24 10 44 8B 49 38` |
| `FindQuestState(questDb, data)` | `0x1427B0460` | `48 89 5C 24 08 44 8B 59 18 4C 8B D2 48 8B D9 33 C0 41 3B C3 74 35` |
| `FindCampaignSkipQuest(questDb)` | `0x1427B02C0` | `48 89 5C 24 08 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B D9 8B 15 64` |
| `SkipQuests(ctx, world, list)` | `0x140E3D8E0` | `48 8B C4 48 89 50 10 55 53 56 57 41 57` |
| `SkipMainCampaign(ctx, world, quest)` | `0x140E3D6A0` | `48 89 5C 24 10 48 89 74 24 18 55 57 41 54 41 56 41 57 48 8D 6C 24 C9 48 81 EC D0 00 00 00 48 8B D9` |
| `QuestSystem::Update` | `0x140F5A040` | `40 57 48 81 EC B0 00 00 00 80` |
| `CampaignSkipBegin(S, questData)` | `0x140F4E540` | `48 89 54 24 10 53 48 83 EC 50` |
| campaign-skip message handler `(QS, msg)` | `0x140EC51F0` | `40 53 48 83 EC 20 48 8B D9 48 83 C2 30` |
| client `RequestCampaignSkip(cqm, uid)` | `0x143B5ED00` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8B F2 48 8B F9` |
| client `GetCampaignSkipRestriction(cqm, out)` | `0x143AA1730` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F9 48 8B DA 48 8B 49 08 48` |
| `Quest:RequestCampaignSkip` node Execute | `0x143C59620` | `40 57 48 83 EC 20 48 8B FA E8 82 80` (*fragile*) |

Data (build-specific): realm objects `0x1498ADBC0` (server) / `0x1498ADBB8`; replicated message
types `*(0x1499A1F48)` (skip request), `*(0x1499A1F70)` (skip started), `*(0x1499A1F20)` (blocked by
quest); debug command name table `0x145975130`.
