# Emotes and roleplay animations on the player (static analysis, in progress)

Build: current game build 6afc9cd7 (`_external/re/new/afop_dump.exe`), image base `0x140000000`.
**All addresses are for that build** unless marked *old* (69bc83b2, the Ghidra project). Code moved
by about ±0x20 between the builds, data did not move. Tags: **[code]** read in the disassembly or
the decompiled code, **[inferred]** deduced, not seen. Nothing here was run in game.

## 0. Summary (first findings)

- **The game has its own emote system for the player** [code: strings, script nodes, asset type]:
  asset type `ASSETTYPE_EMOTE` (folder `memote`), a constant-data database
  (`myEmotesConstantData->LoadThreaded()`), a client emote component on the local player agent, an
  emote wheel (`BClient:EmoteNode:*` script nodes: Play/Stop/IsPlaying/CanPlay/GetOwned/GetPlayable/
  GetWheel/GetName/GetImage/GetInfo/SetWheelSlot), saved owned emotes (`emoteUUId`, `countEmotes`),
  enums `BShared_EmoteCategoryType` / `BShared_EmoteAnimationType`, and a dedicated **emotes
  animation layer** in the player graph driven by two **player animation variables**:
  `EmoteAnimType` ("type of emote animation to be played on the emotes layer") and
  `IsEmotePlaying` ("state of emote animation").
- Both variables are records of the player variable object (0x4950 B) that AnimationState already
  copies from the owner to the replica (player_clone.cpp, 504 records). Whether those two values are
  enough for the replica to play the same clip (or the clip is chosen by something not in the
  variables) is the open point of §3.

## 1. Script nodes (the game's own API) [code]

Descriptor = static object, `+0x00` descriptor vtable, `+0x40` class name, `+0x48` UI path; the
descriptor vtable slot 10 (`+0x50`) allocates and constructs the node; node vtable slot 12 (`+0x60`)
is the node's Execute (same layout as `Agent:RClient_AgentPlayAnimStateNode`, Execute `0x143758B20`).

| Node (UI path `Blue/Emotes/...`) | Descriptor | Node vtable | Execute (slot 12) |
|---|---|---|---|
| Play Emote (`BClient:EmoteNode:PlayEmote`, 0x78 B) | `0x149B6C350` | `0x1463DAC88` | `0x143F67AB0` (a pin-width helper, see §2) |
| Stop Emote | `0x149B6C3B0` | `0x1463DB128` | `0x143F73730` |
| Is Emote Playing | `0x149B6C410` | — | — |
| Play Default Emote | `0x149B6C290` | — | — |
| Can Play Emote | `0x149B6C710` | `0x1463DC5F8` | `0x143F72AC0` |
| Get Emote Name | `0x149B6C650` | `0x1463DC158` | `0x143F73010` |
| Get Emote Info | `0x149B6C770` | `0x1463DCA98` | `0x143F72D50` |
| Get Emote Image | `0x149B6C6B0` | `0x1463DC3A8` | `0x143F72C50` |
| Get Emote Category Type | `0x149B6C5F0` | `0x1463DBF08` | `0x143F72B50` |
| Set Wheel Slot | `0x149B6C470` | `0x1463DB5C8` | `0x143F736C0` |
| Get Owned / Playable / Wheel Emotes List, Is Emote Selection Wheel Active | `0x149B6C4D0` / `0x149B6C530` / `0x149B6C590` / `0x149B6C2F0` | — | — |

Registration of all of them: `0x143F09E10`.

### 1.1 What they do [code, decompiled on the old build]

```cpp
// GetLocalPlayerAgent 0x1435A1690: *(0x149ADB058) -> +0x128 -> +0x28 -> 0x1438E32E0(...) -> +0x10 -> +0x28
// (the local player's client agent [inferred from the EntityHandle +0x28 pattern])
// Stop Emote 0x143F73730:
if (auto a = GetLocalPlayerAgent()) if (auto emotes = *(void**)(a + 0xE68)) StopEmote(emotes, (bool)pin1);  // 0x14445F4C0
// Can Play Emote 0x143F72AC0:
out = a && emotes && CanPlayEmote(emotes, pin1 /*emote ref*/);                                           // 0x143D9CDE0
// Get Emote Name 0x143F73010 / Get Emote Info 0x143F72D50:
R = *(realm == 3 ? 0x1498ADBC0 : 0x1498ADBB8);          // shared constant data (npc_activities.md 2a)
entry = EmoteDB_Find(*(R + 0x368), pin /*emote ref*/);  // 0x140B224A0
```

Emote entry (reflected object) [code: the two getters]: `+0x58` engine string, `+0x68` engine string
(the info node outputs both: likely image / description), `+0x78..+0xA0` the localized name
(`u64[2]` id, engine string at `+0x88`, int `+0x98`, byte `+0xA0`), and a category enum copied whole
by Get Emote Info.

So: **the emote component is `*(localClientAgent + 0xE68)`** and the database is `*(R + 0x368)`.

## 2. Player animation variables of the emotes layer [code]

Player variable binder `0x143E2B5F0` (the 0x4950-byte player variable object, `rdi`):

| Variable | Name string at | Handle (`rec+0x18`) | Value (`rec+0x1C`) | Type |
|---|---|---|---|---|
| `EmoteAnimType` | `vars+0x3718` (record `+0x3710`) | `vars+0x3728` | `vars+0x372C` | int / enum `BShared_EmoteAnimationType` [inferred from the name] |
| `IsEmotePlaying` | record initialised at `vars+0x3748` by the bool-record init `0x143E7B140` | — | `vars+0x3764` [inferred: same record layout] | bool |

Neighbours in the same binder: `MeleeAnimType` (`+0x36E0`), `MeleeElapsedTime`, `IsInMelee`.
Debug descriptions: `0x143DF6710` ("type of emote animation to be played on the emotes layer",
"state of emote animation").

## 3. Open (being worked on)

- The Play Emote path: the component's Play function, what it writes (the two variables, a clip
  resource bound into the layer, a camera `myEmotesThirdPersonCameraSettings`), how it ends and is
  cancelled by movement.
- Whether a remote player's replica plays the emote from the replicated variables alone, or the game
  sends an emote message (co-op: `Remote Player Generic Interactions` debug type).
- Listing the emotes with names (database walk) and which ones a player owns.
