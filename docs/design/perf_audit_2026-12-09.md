# Performance and dead-code audit, 2026-12-09

Read-only review of main-work at f341e1a plus the uncommitted working tree (retarget.cpp +844 lines,
session_guard.cpp +116). Line numbers are from the working tree. Paths are relative to `code/client/src`
unless they start with `code/server`. Nothing below changes the user-verified human retarget defaults
(minimal retarget, arm-only IK, spread 0.10, roottrans).

## What the 5 s profile measures

`core/profile.h` (ProfileSlot) and `core/hooks/swap_chain.cpp:279` measure these scopes:

| Slot | Scope |
|---|---|
| update, render, overlay | the present hook (swap_chain.cpp:341-354) |
| anim hook | `player_clone.cpp:1303,1325`; only PlayerKind, CountReplicas, NoteAnimated and the kind==2 capture |
| server tick | `server_world.cpp:1661` |
| module tick | `session_start.cpp:384` |
| npc hook | `puppet_animation.cpp:248` |
| frame | the whole frame |

The latest trace (21:04) shows about 10 fps. Per frame:

| Part | Time |
|---|---|
| update | 0.5-1 ms |
| server tick | 0.15 ms |
| overlay | 0.06 ms |
| anim hook | about 3 calls |

**Not measured:**
- Every retarget hook: EvalHook, GraphEvalHook/ApplyAfterGraph, PaletteBuildHook, the Weapon* hooks, SetEntityMatrixHook, SimUpdateHook. They run on the game's animation and render job threads.
- RetargetBefore/AfterUpdate (outside the AnimHook scopes).
- The camera update, SetVisible, the ExecuteCommandLists hook, the VEH handlers.

The costliest code (job-thread lock contention) is invisible to the profile.

**Fix (low risk):** add slots `eval hook`, `graph hook` and `palette hook`, plus `retarget after`. Use a per-thread accumulator flushed every 5 s rather than an atomic RMW per call: two QPC calls cost about 40 ns.

## Ranked findings

### 1. Core::Trace opens and closes trace.log on every line, under a global mutex (high)

`core/trace.cpp:146-180` runs `fopen_s("a")` + `fprintf` + `fclose` per line. Under Proton each open goes through path translation and the wineserver, roughly 0.1-1 ms. The log is now 139 MB.

Measured over the last 36 min: 18 lines/s on average, with bursts of 250-550 lines/s:
- 543/s: `entity state: uid` (entity_states.cpp:69, inside gMutex, the first 2000 per module load).
- About 250/s: `retarget: source jump` / `jump on target bone` / `sign flip` (retarget.cpp:960,981,978). These run inside ApplyAfterGraph, so **gEvalMutex is held**, and every animation job thread that enters EvalHook or GraphEvalHook waits on file I/O. Up to 650 lines per module load or follow start.
- 2/s: `retarget pelvis` (retarget.cpp:4187), also under gEvalMutex on the main thread.

**Fix:** keep one `FILE*` open, with `setvbuf` and an `fflush` per line. That keeps crash safety and is about 100x cheaper. Better still: format into a thread-local buffer and append to a lock-free ring that a writer thread drains. Also never call Trace while holding gEvalMutex: copy the values and trace after unlocking.

**Gain:** high (hitches at load and follow start; job-thread stalls). **Risk:** low.

### 2. EvalHook and ApplyAfterGraph take gEvalMutex on every animation evaluation in the world (high)

- `game/retarget.cpp:1231`: EvalHook. Every instance on every job thread, every frame.
- `game/retarget.cpp:1545`: ApplyAfterGraph, through GraphEvalHook (1362). Every graph evaluation.

That covers NPCs, wildlife, weapons and outfits; the human outfit alone has 900 bones. All of it is serialised on one mutex, which the main thread also holds in RetargetAfterUpdate (4117, 4171) for each updated agent. Work done under the lock in EvalHook:
- 5-8 atomic loads.
- `GetTickCount64`.
- A linear scan of `gSeen` (up to 511 entries).
- A `push_back`.

Only the source, target and outfit instances need any of it.

**Fix:**
- Make `gSourceInstance`, `gTargetInstance` and `gOutfitInstance` atomics.
- Return before locking when `instance` matches none of them and the test switches (`gWeaponGrip`, `gWeaponLiftTest`) are off.
- In ApplyAfterGraph, check `gOutfitFollow` and the instance first. FindOutfit only needs the lock when outfit follow is on.

**Gain:** high (removes a global lock from every animation job; the main thread no longer blocks job threads). **Risk:** low. The retarget path itself is unchanged; the source and target pointers change only in SetRetargetTest and SetRetargetInstances, both under the lock, with the atomics stored there.

### 3. gSeen is a diagnostic that costs on every evaluation and is also broken (medium)

- Cost: `retarget.cpp:1296-1309` scans up to 511 entries per evaluation.
- Broken: it is never pruned. After 512 distinct instances it stops recording, so the FindInstance fallback (1822-1874) misses instances that are new after streaming.
- Its timestamp (`.second`) is never read.
- FindInstance uses it only when `InstanceOf` (the controller getter) fails.

**Fix:** collect only while an atomic `gCollectSeen` is set. FindInstance sets it and waits a frame, or it falls back to the getter only. Or use a fixed hashed array with atomic slots.

**Gain:** medium. **Risk:** low.

### 4. RetargetBefore/AfterUpdate lock per updated agent, and most of what they do is dead (medium)

- `retarget.cpp:4073` and `4197` take `gMutex` for every agent through AnimUpdate.
- `gTarget` is always reset to 0 by SetRetargetTest (4027), so everything after these locks is dead: the matrix copy `Apply` (144/263), `gDrawnCopy`, and the gKept/gChanged/gChangedByUpdate probe.
- `4117` takes `gEvalMutex` for every agent, even when the agent is neither snapshot agent.

**Fix:**
- Compare the agent against atomic copies of `gEvalTargetAgent`, `gEvalSourceAgent` and `gTarget` before locking.
- Delete the matrix-copy path and the `drawncopy` switch.

**Gain:** medium (removes main-thread contention with finding 2). **Risk:** low.

### 5. Retarget diagnostics that run every frame while following (medium)

| Where | What | Fix |
|---|---|---|
| 4169-4191 | The pelvis diagnostic: a Trace every 30 frames under gEvalMutex. | Delete it, or put it behind a switch. |
| 4132-4160 | The "replica's own update moved it" Trace every 60 frames. | Put it behind a switch. |
| 4061-4065 | The height diagnostic. | Put it behind a switch. |
| 951-986 | Source and target jump detectors loop over all bones per evaluation, even after their caps (300/300/50) are spent. They also copy `lastSource = gSourceWorld` (192 quats) and `gLastTargetWorld = gTargetWorld` (411 quats) per evaluation. | Skip the loops once capped, or switch them. |
| 899-914 | The swing-jump diagnostic. It keeps a static vector. | Same as above. |
| 1000-1007 | CaptureSource runs a memcmp of all source rotations each evaluation, for a trace every 600. | Drop it. |
| 827 | `gSourceDrawn = gSourceSnapshot`: a 12 KB vector copy per evaluation. Both are under gEvalMutex, so the copy is not needed. | Read `gSourceSnapshot` directly. |

**Gain:** medium in total. **Risk:** none to low.

### 6. Weapon hooks: per-call diagnostics that run with every switch off (low-medium)

- `WeaponAttachHook` (2886-2911): every weapon per frame updates a 6-entry seen list and calls GetTickCount64. It traces every 5 s **even with no follow active**.
- `WeaponOwnerInstanceHook` (2501-2514): the same; it traces every 5 s always.
- `WeaponUpdateHook` (2826-2850): the 5 s traces.
- `PaletteBuildHook` (2200): it returns early unless `weaponhand` and a follow are active. When they are, every palette build (each skinned mesh per frame) runs the "small instance" diagnostic (2205-2227): a SEH read of the bone count, `gPalMutex` for every skeleton of 16 bones or fewer (until 12 are listed per 5 s), and GetTickCount64. The 3 s traces at 2333-2339, 2352-2359 and 2368-2375 add `ReadPaletteBone` and the lock.
- `SetEntityMatrixHook` (2407) is cheap when idle: thread-local flags first, GetModuleHandleW only behind them, and the probe behind a relaxed load. Its hook is needed only by `weaponprobe`, `wupdlift` and the WeaponUpdate swap, so it could be installed only when those are used.

**Fix:** remove the always-on 5 s traces and the small-instance scan. Put the rest behind `gWeaponProbe`.

**Gain:** low-medium. **Risk:** none.

### 7. Other per-frame client costs (from the per-frame hook sweep)

**High:**
- **`game/customization.cpp:437-511`.** While any colour is customised (`gWanted` not empty), a full VirtualQuery/FindArrays sweep of the private RW heap restarts every 10 s (458), plus on RefreshWorn (431). The sweep is time-sliced at 3 ms per frame, so it is close to a constant 3 ms/frame while custom colours are active. **Fix:** rescan only on a local entity change or when PatchAll finds an array gone.
- **`player_clone.cpp:971-973` (PlayerOfReplica).** `lastTraced.exchange(agent) != agent` traces on every switch between replicas. With 2+ remote players the order is A,A,B,B, which gives about 2 Trace calls (file opens) per frame. The same pattern is at `player_clone.cpp:1252` and `mounts.cpp:1211`. **Fix:** a per-agent traced set. Risk: none.
- **`core/application.cpp:512`, PollKeyboard.** It makes about 235 `GetAsyncKeyState` calls per frame, which is expensive under older Wine. **Fix:** one `GetKeyboardState` snapshot per frame.
- **`application.cpp:2180,2245` (world editor open).** `NpcConfigNames()` and `PropNames()` (about 1770 SEH reads, string allocations and a sort) run every frame. **Fix:** cache them.

**Medium:**
- **`player_clone.cpp:1284-1296` NoteAnimated, plus `puppet_animation.cpp:251`.** Global mutex plus an unordered_map write for every animated agent, twice per NPC. Only the census and the follow test read it. **Fix:** gate it on an atomic set by the census and follow commands.
- **`mounts.cpp:1188` ShowRemoteMount.** While any remote mount is shown, every non-player agent takes `gRemoteMutex` and does two `find_if` passes. **Fix:** publish to a small lock-free array.
- **`server_world.cpp:1585-1611` DumpPropNames.** It builds the full name vector on every server tick until the count is stable for 10 s. **Fix:** read the count only, and build once.
- **`application.cpp:868-878` SyncPlayers.** `fmt::format` and GetPuppetStats per player every frame, with the overlay hidden. `749-759` traces every replicated entity in one frame every 5 s. **Fix:** format only when the panel is visible.
- **`features/world/world_service.cpp:36-106`.** New `std::map`s, string copies and dynamic_casts per entity every frame, plus copies on the server thread. **Fix:** persistent maps updated in place.
- **`application.cpp:867` and `player_clone.cpp:1977-2011`.** The weapon, mount and health maps are cleared and refilled every frame (a 1.1 KB PlayerWeapon copy per player). **Fix:** update in place on change.

**Low:**
- **File polling** (each Win32 call goes through the wineserver):
  - live_console.cpp:2340 makes 2 CreateDirectoryA calls and a FindFirstFileA every 100 ms.
  - game_module.cpp:228 calls GetFileAttributesA every 250 ms.
  - test_switches.cpp:25 and call_trace.cpp:270 each open a file every 1 s.
- **ShowReplica** (`player_clone.cpp:1081-1215`) takes 10-20 mutexes per replica per frame. Its maps `gFirstSteps`, `gReplicaFirstSeen` and `gDeathShown` are never pruned.
- **ExecuteCommandLists** (swap_chain.cpp:151) calls GetDesc and takes a lock per submission. Compare against the cached queue first.
- **camera.cpp:142,216** takes the portrait mutex twice per frame while the portrait is off.
- **HookSetVisible** (server_world.cpp:2826) takes a mutex per call and is called from both HumanPlayerFrame and SyncPlayers.
- **web_guard.cpp:48** calls GetModuleHandleW("libcef.dll") on every exception when CEF is not loaded.

### 8. Networking and sync (from the networking sweep)

- **High: `code/server/src/features/player/player_module.cpp:45`.** It broadcasts every AnimationState to all clients regardless of stream range: O(P^2) at 4 parts and 20 Hz. Clients copy every payload even for players they do not show. **Fix:** send only to peers that stream the sender (check that the pinned SDK has a ForEachStreamingPeer equivalent). Risk: medium.
- **High: `application.cpp:703-705`, `player_clone.cpp:1941`, `mounts.cpp:1263`.** A full animation snapshot (up to about 18.7 KB a part) goes out every 500 ms, about 37 KB/s upstream per rider, UnreliableSequenced and split into many packets. **Fix:** a rotating slice per send, or a full snapshot every 2-3 s plus one on stream-in. Risk: medium (slower heal after a lost delta).
- **High, cheap: `player_module.cpp:48` and `bot_module.cpp:276,303-314,63`.** For every AnimationState, a `std::function` holding a full payload copy is posted to the tick thread for the bot, even when the bot is off. For the anchor player the record blob is rebuilt with `make_shared` per message. **Fix:** check bot mode, anchor and part before posting, and move the data instead of copying it. Risk: low.
- **High, cheap: `code/server/src/features/recording/recording_service.cpp:309-417`.** Every player is always recorded to disk, with 2 payload copies per message, up to 1 GB per player per session (about 130 MB/h). It also runs a 100 Hz per-player state copy (338-363). **Fix:** a `record_players` config flag, off by default. Risk: low.
- **Low:**
  - `guest_movement.cpp:977` allocates a string per extra block per frame; memcmp first.
  - The `world_module.cpp:79` EntityStates handler copies config JSON per message.
  - The `_turns` map in application.cpp:844 is never pruned.

Fine as is: client sends are throttled to 20 Hz and diffed; movement and extra blocks are sent on change only; rules, time and weather go out at 1 Hz or less; PublishAnimationPoses is a lock-free double buffer.

### 9. Save probe (working tree, session_guard.cpp:180-195, low-medium)

`FromBuffer` hashes every storage read byte by byte with FNV (up to 64 MB). It does this even after its 200-trace cap, on every save or blob load. **Fix:** skip `DescribeRead` once the cap is reached, or remove the probe when step 1 of save_load_deterministic is done.

## Dead and test-only code (retarget.cpp switches, 2026-12-09)

All of these default off. "Cost when off" is what still runs per call.

| Switch / code | Where | Cost when off |
|---|---|---|
| `weaponprobe` + ProbeWeaponHand/Entity | SetEntityMatrixHook, RetargetAfterUpdate | 1 relaxed load per SetEntityMatrix call; ProbeWeaponEntity now traces only with `weaponprobe` |
| `wbone`, `hidetail`, `keepweapon`, `npcweapon`, `thighroll`, `lift`, `outfit` | ApplyAfterGraph | a load each per target evaluation; `keptWeapon` is an empty std::vector, no allocation |
| `simprobe` / `simskip` | SimUpdateHook | hooked only on first use |
| `rebuild`, `bendfix` | RebuildDrawn, RetargetAfterUpdate | 1 load per frame for the target |
| Retarget modes 0-4 and `gDebugBone` | WorldRetarget, EvalHook | only the user-verified mode 5 is in use; the mode branches cost a compare per bone |

### Removed 2026-12-10 (after the weaponattach path was verified, b5f6aab)

retarget.cpp went from 4257 to about 3200 lines. Nothing removed ran with the default switches.

- `weaponfinal` (PlaceWeaponFinal, UnscaledRows, gWeaponWritten*), `wlift` (LiftWeaponRoot), `weapongrip`/`gripwrite`
  (CollectGripChildren, NearNaviHand, GripOnHuman, the GripRigid helpers, the small-instance list). EvalHook no
  longer locks for every instance: only the source and the target pass its early return.
- `weaponpal`, `wpal<k>`, `wpalin<k>`: PaletteBuildHook and its hook (0x142C2CB80) are gone, with MoveRootRow,
  SwapRootRow, RecordPaletteHand, MoveNaviWeaponBones, Read/WritePaletteBones, gPal*, gWeaponPalInstance. MatMul and
  MatInverseAffine stay (WeaponOnHumanHand). The weapon owner-instance redirect and AttachOnHuman still run with
  `weaponhand` on, as they did with `weaponpal` off.
- `wupdlift`; `weaponbyhand` (PlaceWeaponMain always takes the hands, the chests only when a hand bone is missing).
- The measure/correct path of SetEntityMatrixHook: tWeaponOnHuman (never set), CorrectWeaponMatrix,
  MeasureWeaponMatrix (wrote gWeaponK, never read), the `gWeaponTest` override matrix, WeaponPlaceFromDrawn,
  WeaponHandWorld, ReadEntity. Side by side, the shown Na'vi's weapon update runs untouched as before.
- `drawncopy`, the matrix-copy `Apply` and gTarget/gSource/gFrames/gWritten/gKept/gChanged/gBeforeUpdate (gMutex
  stays: it guards gScale and the follow agents).
- The `[[maybe_unused]]` PlaceWeaponOnHuman, PlaceCarriers, HideBodyOnly, MoveWeaponCarriers and gEvalWeaponCarriers;
  the unused CopyBone; write-only state (gWrotePelvis/gWroteCount, gSourceMarkerLocal, gEvalCorrectionsReady,
  gEvalTargetRestTranslations, gEvalWeaponScale).
- Bug fixed: `retarget only <n>` dropped bones from 1024 up, so `only 2000` became an empty filter (all bones). It
  now covers the retarget's 2048-bone table, and a filter that selects nothing stays "none".

## Suggested order

1. Trace: keep the file open, and never trace under gEvalMutex. Small change, removes the hitches.
2. Lock-free fast path in EvalHook, ApplyAfterGraph and RetargetBefore/AfterUpdate. Gate gSeen.
3. Remove the retarget per-frame diagnostics (pelvis, replica, jumps, swing, weapon 5 s traces, small-instance scan).
4. PlayerOfReplica/ShowRemoteMount trace fix; customization rescan; gate NoteAnimated.
5. Server: the bot post guard and the recording flag (trivial). Then stream-range relay and snapshot slicing (needs testing).
6. Profile slots for the job-thread hooks, so the gains can be measured.

## Applied (2026-12-09, working tree)

- 1: `Core::Trace` keeps `trace.log` open (`_fsopen`, shared), one formatted `fwrite` and an `fflush` per line.
- 2, 3: `gSourceInstance`, `gTargetInstance`, `gOutfitInstance` are atomics. EvalHook and ApplyAfterGraph leave
  before `gEvalMutex` for every other instance (EvalHook still locks for all while the `weapongrip` test runs).
  `gSeen` is a fixed lock-free table of 1024 hashed slots (newer instances take slots over), read by FindInstance.
- 4: the dead `gMutex` matrix-copy/probe sections of RetargetBefore/AfterUpdate are removed (the `drawncopy`
  switch now does nothing). `gEvalSourceAgent`/`gEvalTargetAgent` are atomics; AfterUpdate locks only for them.
- 5: removed the height, replica-moved, pelvis, swing-jump, source/target jump and sign-flip diagnostics, the
  CaptureSource memcmp, and the 12 KB `gSourceDrawn` copy (read in place).
- 6: the small-instance palette scan is removed; the 5 s weapon owner/attach/update traces run only with
  `weaponprobe`.
- 7: PlayerOfReplica, the kind!=1 trace and ShowRemoteMount trace once per agent (`Core::FirstSeen`).
  NoteAnimated writes a lock-free 4096-slot table (no mutex, no map). The colour rescan is every 60 s, not 10 s.
- 8: the server posts an animation state to the bot's tick thread only for its anchor, parts 0-1, while a bot
  runs or records (`BotModule::WantsAnimation`).
- 9: the save probe hashes reads only while it still traces.
- Bug: `wpalin<k>` is parsed before `wpal<k>`.

Not applied: PollKeyboard (`GetKeyboardState` reads the thread's queue, not the async state the game window
needs), the world editor caches, the per-frame map rebuilds in SyncPlayers/world_service, the stream-range relay
and snapshot slicing (need testing with 2 players), the recording flag (recordings are used for tests:
`rec play`), profile slots for the job-thread hooks, and deleting the weapon experiments (wait for weaponattach).
