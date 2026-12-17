# Emotes and roleplay animations on the player (static analysis)

Build: current game build 6afc9cd7 (`_external/re/new/afop_dump.exe`), image base `0x140000000`.
**All addresses are for that build.** The Ghidra project is the old build 69bc83b2: the functions
here were decompiled there at the address shown as *old* (code moved by ±0x20, data did not move).
Tags: **[code]** read in the disassembly or the decompiled code, **[inferred]** deduced, not seen.
Nothing here was run in game; §8 lists the live checks.

## 0. Summary

- **The game has a complete native emote system for the player, replicated for co-op** [code]:
  emote assets (`ASSETTYPE_EMOTE`, folder `memote`) in a GUID-keyed database, an emote component on
  every player agent (`agent+0xE68`: a local class on our own player, a remote class on remote
  players), an emote wheel (`BClient:EmoteNode:*` script nodes), owned emotes in the save, and an
  **emotes layer** in the player animation graph driven by two player variables
  (`EmoteAnimType`, `IsEmotePlaying`).
- **Playing one** = `EmoteBase::Play(component, &emoteGuid)` `0x143E7F2F0`: pushes a "Player Emotes"
  state on the movement component, sets `EmoteAnimType` (the emote's animation enum) and
  `IsEmotePlaying = 1` in the player variables, plays the emote's sound / extra effect [code].
  The local wrapper `PlayEmote(component, &guid, loop)` `0x144444480` adds queueing, looping, the
  orbit camera and the cancel rules [code].
- **Replication is one 16-byte value**: the emote GUID in a replicated **state block** of the
  agent's replication record (descriptor `*(0x1499A1418)`, relay mode `desc+0xCC = 0`, the same
  family as riding block 11). The owner's component copies its current GUID into the block each
  update; on every observer, the remote component's listener `0x143C8F360` calls
  `EmoteBase::Play` with the new GUID, or `EmoteBase::Stop` when it becomes null [code].
- **Cancel on movement is native** on the owner: the "Player Emotes" state ends on stick input,
  the component stops on damage, jump/crouch changes, some input actions, mounting, water
  [code; which input is which: inferred]. The stop clears the GUID, which stops the replicas.
- **For AvatarMP**: the owner plays emotes with the game's own call (or its own wheel); we send the
  GUID when it changes; each observer's game writes it into the remote character's server agent
  block (or, as a fallback, calls `EmoteBase::Play` on the replica's component). The variable copy
  of AnimationState alone is **not** enough: `EmoteAnimType` is an `EnumValue` record whose value is
  never copied by `FindRecords` (§5).
- Photo mode has **no** pose list (its nodes are camera, filters, visibility only) [code: node
  names]. Other RP pose sources (meditation spots, canned interactions, CAP scripts) are bound to
  world interaction entities: §7.

## 1. Script nodes (the game's own API) [code]

Descriptor: static object, `+0x00` descriptor vtable, `+0x40` class name, `+0x48` UI path. Node
Execute found from the function that resolves the node's pins and calls the component.

| Node (`Blue/Emotes/...`) | Descriptor | Execute | What it does |
|---|---|---|---|
| Play Emote | `0x149B6C350` | `0x143F73620` | pin 1 = emote GUID; null GUID: `if IsPlaying(C) Stop(C, 0)`; else `PlayEmote(C, &guid, (bool)pin3 /*loop*/)` |
| Stop Emote | `0x149B6C3B0` | `0x143F73730` | `StopEmote(C, (bool)pin1)` `0x14445F4C0` |
| Is Emote Playing | `0x149B6C410` | `0x143F73580` | `C->vf+0x38()` |
| Play Default Emote | `0x149B6C290` | `0x143F735F0` | `0x144444460(C)`: plays the first owned emote, no loop |
| Can Play Emote | `0x149B6C710` | `0x143F72AC0` | `CanPlayEmote(C, &guid)` `0x143D9CDE0` |
| Get Playable Emotes List | `0x149B6C530` | `0x143F732E0` | owned list `C+0x60` filtered by CanPlay |
| Get Emote Name / Info / Image / Category | `0x149B6C650` / `0x149B6C770` / `0x149B6C6B0` / `0x149B6C5F0` | `0x143F73010` / `0x143F72D50` / `0x143F72C50` / `0x143F72B50` | database reads (§3) |
| Set Wheel Slot, Get Owned / Wheel lists, Is Wheel Active | `0x149B6C470`, `0x149B6C4D0`, `0x149B6C590`, `0x149B6C2F0` | — | wheel UI |

Registration of all of them: `0x143F09E10`. The Execute column of Play / Is Playing / Play Default was
matched by what the functions do (they sit next to Stop Emote's Execute and call the component), not
through the descriptor's vtable [inferred]; Stop, Can Play and the database getters came from the
node vtables (slot 12) [code]. `C` = `*(GetLocalPlayerAgent() + 0xE68)` with
`GetLocalPlayerAgent` `0x1435A1690` (`*(0x149ADB058) → +0x128 → +0x28 → 0x1438E32E0 → +0x10 →
+0x28`, the same chain as the live console's `local`) [code].

## 2. The emote component (`agent + 0xE68`) [code]

| Class | Where it lives | vtable | Constructor |
|---|---|---|---|
| EmoteBase | base of both | — | `0x143D3E080` (protected stub) |
| Local emotes (our player) | local extension `+0xE440` (0x103C0 ext., ctor `0x1436B19A0`) | `0x1465333B8` | `0x144390D70` → `0x1527FDCC0` |
| Remote emotes (remote players) | remote extension `+0x8938` (0x8BD0 ext., builder `0x143708440`) | `0x146300260` | `0x143BC9F60` |
| (a third class, same slots as remote) | ? | `0x146340AE8` | not found |

Virtual slots (13; local / remote): `+0x28` Update (`0x144463160` / base `0x143E847A0`), `+0x30` late
update (`0x144444850` / no-op), `+0x38` IsPlaying (`0x144434910` / `0x143C9A7F0`: `C+0x18 != 0`),
`+0x40` IsBusy (`0x1444341E0`: playing or 1 s cooldown), `+0x48` Start (`0x14445E450` /
`EmoteBase::Play 0x143E7F2F0`), `+0x50` Stop(C, bool force) (`0x14445F4F0` / `EmoteBase::Stop
0x143E7FF30`), `+0x58` OnStarted(entry) (`0x144441B80`: camera / no-op), `+0x60` (`0x144441F80` /
no-op).

Layout (EmoteBase, plus the local fields):

| Off | Meaning |
|---|---|
| `+0x10` | agent |
| `+0x18` | id of the pushed "Player Emotes" movement state (0 = none) = **playing** |
| `+0x1C..+0x24`, `+0xA8..+0xB0`, `+0x9C..+0xA4` | orbit camera angles / positions (local) |
| `+0x28` | byte |
| `+0x30` / `+0x38` | **current emote GUID** (null = none) |
| `+0x40` | was crouching when it started (stance restored on stop) |
| `+0x48` | cooldown timestamp (base Update clears it when passed; CanPlay needs 0) |
| `+0x50` | local: block of type `*(0x1499A1270)` (wheel / owned data, not read) |
| `+0x58` | local: **the emote state block** (type `*(0x1499A1418)`), `+0x30/+0x38` GUID, `+0x28` dirty byte, `+0x20` dirty node |
| `+0x60` / `+0x68` | local: owned emotes, 16-byte GUIDs / count |
| `+0x80` | local: cooldown end (ms clock `*(0x149A83170)`), now + 1000 after a stop |
| `+0x84` / `+0x88..+0x90` / `+0x98` | local: **pending** emote start time (now + 300) / GUID / loop flag |
| `+0xB4..+0xBB` | local flags; `+0xB8` = "stop at next update" (set by an agent event), `+0xBA` = **loop**, `+0xBB` = state of `0x1428F6CF0(X)` at start |
| `+0xC0` | local: timestamp |

### 2.1 `EmoteBase::Play(C, const u64 guid[2])` `0x143E7F2F0` (old `0x143E7F310`) [code]

```cpp
entry = EmoteDB_Find(*(R + 0x368), guid);                  // 0x140B224A0, R below
if (!entry || !CanPlay(C, entry)) return false;            // 0x143D9CE80
X = *(agent + 0x1A8);
if (IsCrouching(X)) { C+0x40 = 1; SetStance(X, &0); }      // 0x1428F6D80, 0x142957EC0
if (!C+0x18) {                                              // push the "Player Emotes" movement state
    state = new(0x58) PlayerEmotesState(agent);            // 0x144168C20, vtable 0x14649C080
    C+0x18 = PushState(*(agent + 0x388), &out, &state, 0); // 0x1436F3B60 (stub)
}
C+0x30/+0x38 = guid;
pv = *(*(X + 0x508) + 0x10);                               // player variable object (0x4950 B)
EnumValue_Assign(pv + 0x3730, entry + 0x18);               // 0x1431C4F60: EmoteAnimType := entry's anim type
*(u8*)(pv + 0x3764) = 1;                                   // IsEmotePlaying
C->vf+0x58(C, entry);                                      // OnStarted
if (entry+0xE8 valid)   0x1443503A0(agent, entry+0xE0, 0); // an enum-selected extra effect, undone on stop
if (entry+0x100 != 0)   play entry+0xF8 through *(agent+0x850) (0x141683190, mask 0x7F0D)   // sound [inferred]
return true;
```

`EmoteBase::Stop(C)` `0x143E7FF30` (old `0x143E7FF50`): undoes the extra effect (`0x1443504C0`),
pops the state (`0x143803F00(*(agent+0x388), C+0x18)`, stub), restores crouch (`SetStance(X, &2)`)
if `C+0x40`, clears `C+0x30/+0x38` and `C+0x18`, sets `pv+0x3730` to index 0 and `pv+0x3764 = 0`.

`EmoteBase::OnStateEnded(C)` `0x143E494D0`: `C+0x18 = 0; C->Stop(C, false)`. Called by the
"Player Emotes" state's exit (`0x14421AD40`, its slot 17) [code]. So an emote ends when its movement
state ends.

### 2.2 Local wrapper [code]

- `PlayEmote(C, const u64 guid[2], bool loop)` `0x144444480` (old `0x1444444A0`): if another emote
  is playing, stop it (`Stop(C, 1)`) and queue the new one (`C+0x88`, start in 300 ms); else
  `C+0xBA = loop`, `Start(C, guid)` `0x14445E450`.
- `Start` `0x14445E450`: `EmoteBase::Play`, then registers the cancel handlers (§4), switches the
  camera (OnStarted `0x144441B80`: camera mode 6 when `entry+0x30 == 1`, through
  `*(agent->vf+0x108() + 0x418)` [inferred: camera controller]), stores the camera start.
- `Stop(C, bool force)` `0x14445F4F0` (old `0x14445F510`): `EmoteBase::Stop`, unregisters the
  handlers; **if `C+0xBA` (loop) and `!force`, starts the same emote again** (that is how looping
  works: the natural end calls `Stop(C, 0)`); otherwise clears the pending emote and sets the 1 s
  cooldown.
- `StopEmote(C, bool onlyEndLoop)` `0x14445F4C0`: if playing, `C+0xBA = 0`; with `false` also stops
  now (same body as `Stop(C, 1)`).
- `IsPlaying(C)` `0x144434910`: `C+0x18 || C+0x88`.

### 2.3 Update and replication of the local player's emote [code]

Local Update `0x144463160` (old `0x144463180`), every frame:

```cpp
L = C+0x58;                                   // the emote state block
if (L+0x30/+0x38 != C+0x30/+0x38) { copy; L+0x28 = 1; if (L+0x20) MarkDirty(L+0x20); }   // 0x14090A9D0, Replication_MarkDirty
if (C+0x88 && now >= C+0x84) PlayEmote(C, pending, C+0x98);   // queued emote
if (playing && cameraMode not in {6, 0x1C}) Stop(C, 1);
if (C+0xB8) { C+0xB8 = 0; Stop(C, 1); }
if (C+0x18 && input action [*(0x1498B00E0)] pressed) Stop(C, 1);
```

So **the block always carries the GUID of what the owner plays**, null when nothing.

## 3. Emote database [code]

`R = *(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8)` (shared constant data, npc_activities.md 2a),
**`DB = *(R + 0x368)`** (loaded by `myEmotesConstantData->LoadThreaded()`, its vf+8).

`EmoteDB_Find(DB, const u64 guid[2])` `0x140B224A0`: a GUID hash map — `DB+0x20` entries of 0x18 B
`{u64 guid[2]; Entry* entry}`, `DB+0x28` count, `DB+0x2C` bucket count, `DB+0x30` u8 valid. To list:
`for i < *(u32*)(DB+0x28)`: `e = *(DB+0x20) + i*0x18`.

Entry (from the readers):

| Off | Field |
|---|---|
| `+0x00` | `EnumValue` category (`BShared_EmoteCategoryType`, value vtable `0x145C717F8`), index `+0x08` |
| `+0x18` | **`EnumValue` animation type** (`BShared_EmoteAnimationType`, value vtable `0x145C71818`), **index `+0x20`**: what the graph plays |
| `+0x30` | int: 1 = third-person emote camera (local OnStarted) |
| `+0x35..+0x3D` | u8 "allowed while ..." flags: each 0 forbids the emote in one state (crouch, combat-like checks `0x1428F6CF0`, `0x1428F6EA0`, `0x1428F7CF0`, `0x1428F6D90`, a speed > 0, agent state 2, ...) |
| `+0x48` | u32[3]: the `agent+0x200` values the emote is for [inferred: character kind] |
| `+0x58` | engine string: image (Get Emote Image) |
| `+0x68` | engine string (Get Emote Info's last output) |
| `+0x78..+0xA0` | localized name: `u64[2]` id, engine string `+0x88` (pointer when byte `+0x97 != 0`), int `+0x98`, u8 `+0xA0` |
| `+0xC8` / `+0xD8` | server: when `+0xC8 != 0` and `+0xD8 > 0`, an area query of radius `+0xD8` around the player (NPC reactions) |
| `+0xE0` | `EnumValue` (index `+0xE8`), extra effect applied with `0x1443503A0` |
| `+0xF8..+0x108` | sound/asset reference (GUID `+0x100/+0x108`) |

`CanPlay(C, entry)` `0x143D9CE80`: the `+0x35..+0x3D` checks, `agent+0x200` in `entry+0x48[0..2]`,
and `C+0x48 == 0`. **It does not check ownership**: any emote of the database can be played through
`EmoteBase::Play`; the owned list only feeds the wheel [code].

Names: the enums are dynamic (data): `EmoteAnimationType` definition `0x1498E0C10` (getter
`0x141D263E0`), `EmoteCategoryType` `0x1498E0CC0` (getter `0x141D26470`); layout as in
hud_popups.md 4.1 (`+0x08` name tree: node `+0x1C` index, `+0x20` inline name; `+0x18` count).
The emote list itself (which ones exist: wave, sit, dance...) is data: list it live (§8.2).

## 4. Cancel rules on the owner [code; meaning of ids inferred]

- **The movement state** "Player Emotes" (`0x14649C080`, name slot 11 `0x1441E5960`, 0x58 B): its
  slot 6 `0x14420BA40` (interrupt test) returns true, only when `agent+0xCE9` is set (locally
  controlled [inferred]), if the squared length of the move input `*(X+0x30)+0x74..` exceeds the
  constant at `0x1457C3FBC`, or `0x1428F6FC0` / `0x1428F6750` say so. The state then exits →
  `OnStateEnded` → `Stop(C, 0)` (looping emotes restart, others end).
- Handlers registered by Start: agent event `0x56` → `C+0xB8 = 1` (stop at next update), events
  `0x4D` and `0x43` → stop now (`0x1444426B0`, `0x144440520`), registered with `0x141EDAFC0` on
  `0x1438DD140(agent->vf+0x108())`; a listener on `*(agent+0x6F0)+0x10` (`0x14443C530`): stop when
  the new value is below the old one (health drop [inferred]).
- Late update `0x144444850` → `0x14446C9D0`: stop on a fresh press of input action
  `[*(0x1498B0218)]`, when `X+0xF8 == 0 && X+0xFC == 2`, when `0x1428F6CF0(X)` changes, on
  `X+0x58` + `0x1428F54F0`, on `0x143DEDD00(X)+0xD6`, when `agent+0x2D0` state is 2 or 3 (mounting
  [inferred]); also `0x1438231E0` + `0x143ADB920` (old-build addresses, not ported) [code].
- The remote class has none of these: a replica stops only when the GUID turns null, or when its
  own movement state ends (end of the animation) [code].

## 5. What a replica needs, and what AnimationState already gives [code + inferred]

Player variable records (binder `0x143E2B5F0`):

| Variable | Record | Handle | Value |
|---|---|---|---|
| `EmoteAnimType` | `pv+0x3710` (name `+0x3718`) | `pv+0x3728` | **`EnumValue` at `pv+0x3730`: vtable, index u32 at `pv+0x3738`** |
| `IsEmotePlaying` | `pv+0x3748` | `pv+0x3760` | u8 `pv+0x3764` |

`FindRecords` (player_clone.cpp) ends a record's span at the first qword that points into the
module: for `EmoteAnimType` the span is `pv+0x372C..+0x3730` (4 padding bytes), because the
`EnumValue`'s vtable at `+0x3730` ends it, and `+0x3730` itself is not taken as a record (no name at
`+0x3738`). **So the emote's animation index `pv+0x3738` never crosses; `IsEmotePlaying` does**
[inferred from the code of both]. The same holds for every enum-typed variable (`MeleeAnimType` at
`pv+0x36F8`, ...). Copying `pv+0x3738` too might animate the replica's emote layer, but without the
"Player Emotes" state, the sound and the effect: the component path is the native one.

The native replication: block descriptor `*(0x1499A1418)` (registered by `0x142B386F0` with the
block id passed by its caller; `+0xC0..+0xCF = 0` → **no throttle, relay mode `+0xCC = 0`**,
`+0xB8 = 1`, `+0xBC = 1`, `+0xD4` id) [code]. Block id = `*(u16*)(*(0x1499A1418) + 0xD4)` (live).
Value: GUID at block `+0x30/+0x38`.

- Observer side: the remote component subscribes in its ctor (`0x142A7BB60(record, &desc->id,
  functor, record+0xC0, record+0xD0)`, record = `*(agent+0x7A8)`) with **`OnEmoteState(C, block)`
  `0x143C8F360`**: same GUID as `C+0x30` → nothing; null → `EmoteBase::Stop`; else
  `EmoteBase::Play(C, &block->guid)` [code].
- Server side: the server player component (`0x140C59E10`) owns a sub-object (`0x140A27490`) that
  listens to the same block (`0x140B3FBD0` old: NPC reaction query, §3) and to an event type
  `*(0x1499A1400)` [code].

## 6. Threading [inferred, check 8.7]

- Owner: the local component's Update/late update and the script nodes run on the client main
  thread (player extension update, client script VM). Call `PlayEmote` / `StopEmote` there.
- Observer: the remote component's listener runs where the client applies replicated state (client
  main thread, client replication update). A direct `EmoteBase::Play` on a replica belongs there.
- Server: writing the block of our character's server agent `c0`: server thread (WorldOwner tick),
  like the riding block.

## 7. Other sources of RP poses (not followed)

- **Meditation** (`ASSETTYPE_MEDITATION`, `Blue/Interaction/Action/Player Change Pose Meditation
  Action`, `Meditation Spot Component`): sits the player at meditation spots; bound to spot entities.
- **Canned interactions** (`Blue/Interaction/Reaction/Canned Interaction`, `Third Person Canned
  Interaction`, enum `GenericInteractionCannedAnimationType`, player variable `IsCannedInteraction`
  `pv+0x2F9C`, debug types `LocalPlayerCannedInteraction`, `RemotePlayerGenericInteractions`):
  interaction-entity driven, co-op has its own replication for them.
- **Interaction player pose** (`Blue/Interaction/Action/Player Change Pose Action`, `Interaction
  Player Target Pose`).
- Named graph states on the player graph (`RequestAnimState`, actions.md 2.2) and CAP scripts with
  the player as participant (npc_activities.md 2b, EnterRequest kind 1): names unknown.

If the emote database lacks "sit on a log" style poses, these are the next places to look.

## 8. Implementation plan

1. **SDK** (`sdk/addresses.inl` + typed classes): CODE `EmoteBase_Play 0x143E7F2F0`,
   `EmoteBase_Stop 0x143E7FF30`, `Emotes_PlayEmote 0x144444480`, `Emotes_StopEmote 0x14445F4C0`,
   `Emotes_IsPlaying 0x144434910`, `Emote_CanPlay 0x143D9CE80`, `EmoteDB_Find 0x140B224A0`,
   `EnumValue_Assign 0x1431C4F60`; DATA `EmoteBlockDesc 0x1499A1418`, `SharedData 0x1498ADBB8 /
   0x1498ADBC0`, `EmoteAnimTypeEnum 0x1498E0C10`, `EmoteCategoryEnum 0x1498E0CC0`; VTABLE
   `LocalEmotes 0x1465333B8`, `RemoteEmotes 0x146300260`, `PlayerEmotesState 0x14649C080`.
   Classes `C_EmoteComponent` (§2 layout), `C_EmoteEntry` (§3), the block value (`+0x30` GUID).
2. **Catalogue** (client main thread): walk `DB`, build `{guid, category name, animation type name,
   localized name}`; a console command `emotes`, and a table the server/gamemode can use
   (`/e wave` → GUID). Keep only entries whose `+0x48` list holds our `agent+0x200`.
3. **Owner play/stop** (main thread): from a server RPC (`PlayEmote{guid, loop}`, `StopEmote`):
   `Emotes_PlayEmote(*(local+0xE68), &guid, loop)` / `Emotes_StopEmote(C, false)`. The game's own
   wheel keeps working for owned emotes. Cancel on movement, camera, cooldown: native.
4. **Capture**: in the existing local capture (AnimUpdate hook on our own agent), read `C+0x30/+0x38`;
   on change send `EmoteState{guid}` (reliable, ordered after the pose stream); server relays it
   to everyone and keeps the current value for late joiners (PlayerData field).
5. **Observers, native path** (server thread, `ProcessNativePlayers`): for each character, if the
   wanted GUID differs from `c0`'s emote block GUID: write `+0x30/+0x38`, `+0x28 = 1`, MarkDirty on
   `+0x20` (what `0x144463160` does). CC=0 → relayed in our full-state collect → `r0`'s listener plays
   it. Also gives the native NPC reactions.
6. **Observers, fallback** (main thread): `EmoteBase_Play(*(r0+0xE68), &guid)` / `EmoteBase_Stop(C,
   1)`, used when 5 does not show on `r0`, and to restart a looping emote whose replica state ended
   while the owner still loops (the block GUID does not change on a loop restart, §2.2).
7. **Check + test phase**: `emote.replica`: owner GUID == `*(r0+0xE68)+0x30` and owner
   `pv+0x3738` == replica `pv+0x3738` within 500 ms; record the `EmoteState` RPC in recordings so a
   bot replay can drive it; must-pass phase "emote".

## 9. Live checks for the main session (console, new-build literals)

1. Components: `p [local+0xE68]` → `C`; `rq C` == base+`0x65333B8`. `p [r0+0xE68]` vtable ==
   base+`0x6300260`.
2. Database: `let R [0x1498ADBB8]`, `let DB [R+0x368]`, `ri DB+0x28` (count), `rb DB+0x30` (1),
   `let E [DB+0x20]`; per entry `i`: `rq E+i*0x18`, `rq E+i*0x18+8` (GUID), `let X [E+i*0x18+0x10]`,
   `ri X+0x08` (category), `ri X+0x20` (animation type), `rb X+0x97` then `r [X+0x88] 0x40` (or
   `r X+0x88 0x10`), `r [X+0x58] 0x60`. Owned: `ri C+0x68`, `rq [C+0x60]`, `rq [C+0x60]+8`.
3. Play on our player: `call 0x14007C270 0x10` → `G`; `wq G <guid lo>`, `wq G+8 <guid hi>`;
   `call 0x144444480 C G 0`. Then `rq C+0x30` (= GUID), `ri C+0x18` (≠ 0), `let PV
   [[[local+0x1A8]+0x508]+0x10]`, `ri PV+0x3738` (= `ri X+0x20`), `rb PV+0x3764` (1). Move the
   stick: the emote must stop and `rq C+0x30` read 0.
4. Block: `ri [0x1499A1418]+0xD4` (u16 id), `ri [0x1499A1418]+0xCC` (0 expected), `+0xC0`, `+0xC8`;
   `block local <id>` while emoting shows the GUID.
5. Observer (bot or second player): `s blocks c0` lists `<id>`; `s blockw c0 <id> <field> 0 <guid
   16 bytes hex>`; then `rq [r0+0xE68]+0x30` == GUID, `ri [[[r0+0x1A8]+0x508]+0x10]+0x3738` == the
   entry's index, and `r0` plays it (screenshot). Clear with zeros: `r0` stops.
6. Fallback: `call 0x143E7F2F0 [r0+0xE68] G`, then `call 0x143E7FF30 [r0+0xE68] 1`.
7. Threads and order: `trace` on `0x143C8F360`, `0x143E7F2F0`, `0x144463160` while doing 3 and 5:
   thread of each vs. the client main thread; that the listener fires only on change.
8. AnimationState: while the owner emotes, compare owner and replica `PV+0x3738` without 5/6
   (expected: replica stays 0) and `PV+0x3764` (expected: copied).
