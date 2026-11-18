# Boot flow: from launch to the main menu, and the autosave indicator (static analysis)

Same build and conventions as `session_start.md` (`afop.exe`, image base `0x140000000`).
**[code]** = read in the disassembly, **[inferred]** = deduced. Nothing here was run in game. Every
pattern in §6 has exactly one hit in the code sections of both `afop.exe` and `afop_dump.exe`.
Objects (`mod`, `game`, `fe`, `flags`, `stage`) are the ones defined in `session_start.md` §1.

Goal: launch → world with none of the game's boot screens shown or waiting for input.

## 0. Summary

| Screen | What it is | Ends when | Skip from our DLL |
|---|---|---|---|
| Photosensitivity warning | Boot-stage job "splash" (vtable `0x1464C9868`), UI state **1 `SplashScreen`** | UI flag **`0x1` SplashScreenDone** set (the screen's own "continue" node `0x14355BFF0` does `*flags \|= 1`) | `*flags \|= 1` (§2.2) |
| Intro "cinematic" | **Logo sequence**: an in-engine cinematic (`myLogoSequence`), played by an intro object at `*(game+0xA8)+0x198`, UI state **13 `Cinematic`**; logo videos `baked/ui/videos/{Ubisoft,LEI,20th,Massive,ProjectBlue,Snowdrop}_logo.bk2` | hold-to-skip (`CinematicRequestSkip`) or the cinematic ending → intro state 2 → 3 | state 0: set intro state 5; state 1: the skip path (§3.3) |
| Main menu | already handled (`session_start.md` §2) | | |
| Autosave HUD | **not pinned down** — see §4; the save-related signals and the fix for the one our guard causes | | §4.3 |

- No `-skipintro`/`-nologo`/`-novideo`/`Epilepsy`/`Photosensitiv` strings exist. The only switches are
  `-nointro`, `-autologin` (both skip the logo sequence; `-autologin` also skips the warning but
  auto-selects/creates a profile) and `-force_intro`. The game is started by `uplay://launch/…`, so
  command-line switches are not an option for us; do it at runtime.
- Everything below runs on the **main thread from the `RClient_Module::Update` hook (`0x1435FC1F0`)**,
  which already runs during the boot stage. Install that hook from `InitClient` (at
  `DirectInput8Create`, before the first `Present`, see §5) instead of from the deferred Framework
  start (~3 s later), or the warning will already be up.

## 1. The boot stage [code]

The boot stage is **`0x1464C9D08`** (vtable `{dtor 0x1442C0260, Update 0x14437DBC0, Exit 0x144317E50
(ret), Enter 0x144335550}`); its Enter builds the job list and sets the next stage to the main menu
(`0x1464C9EE8`). A job is `{dtor, Start → done?, Update → done?, End}` (vtables at `0x1464C92E0…`);
Start returning 1 skips the job. `PushUIState(job, &state)` = `0x144369370` (protector stub; real code
`0x152C928D0`), sets the current UI screen state.

UI state enum (`0x1460E3000`, index = value): 0 Startup, **1 SplashScreen**, 2 LanguageSelect,
3 BrightnessSetup, 4 GameplaySetup, 5 GeneralError, 6 Login, 7 Logout, 8 AccountLinking, 9 MainMenu,
10 Loading, 11 InstallLaunchChunk, 12 Normal, **13 Cinematic**, 14 ScreenShotMode, 15 Spectator,
16 CharacterCustomization, 17 Benchmark, 18 Maintenance. (Values match the pushes seen: splash 1,
logo cinematic 13, logo wait 10, in-game 12.)

Jobs added by Enter `0x144335550`, in order (some are conditional on `0x1434F5330` / `0x1438F8C20`):

| # | Job vtable | Start / Update | Does |
|---|---|---|---|
| 1 | `0x1464C9440` | `0x1443324A0` (stub) / done | `benchmark_record` check, possible popup |
| 2 | `0x1464C98E0` | `0x144333510` / done | UI state 6, "Allow Callbacks for Cloud Account Settings" |
| 3 | `0x1464C9668` | stub / done | |
| 4 | `0x1464C93D0` | stub / `0x14437AD00` | UI state 6, waits `0x1438F8990(fe)` |
| **5** | **`0x1464C9868`** | **`0x144333860` (stub → `0x152C33F70`) / `0x14437C160`** | **photosensitivity / notice screen (§2)** |
| 6 | `0x1464C9890` | returns 1 / waits flag `0x10` | start screen; Start returns done at once on PC |
| 7… | `0x1464C9A50`, `0x1464C9960`, `0x1464C9C48`, `0x1464C9AA0` (cloud settings), `0x1464C96B8` ("Request Friends"), `0x1464C9BF0` (login token), `0x1464C94F0` (LiveContentPatching), `0x1464C9CA0` (`wipe_database`, save backup restore), `0x1464C9578` (profiles), `0x1464C93F8` ("Force Refresh Online Profiles"), `0x1464C98B8` (flags `0x100`), `0x1464C9690` | | online/profile plumbing, no input |
| 19 | `0x1464C97C0` | VM-protected / waits flag `0x40` GameplaySetupDone | first-launch setup (language/brightness/gameplay) [inferred: only on first launch] |
| **20** | **`0x1464C97E8`** | **`0x144333440` / `0x14437BAA0`** | **logo sequence (§3)** |
| 21 | `0x1464C92E0` | / `0x14437AA00` | profile manager wait |
| 22 | `0x1464C9308` | `0x144331CE0` / `0x14437A560` | AutoselectProfiles (`-autologin`) |
| 23 | `0x1464C96F0` | | |

UI flag bits at `*flags` (`*(fe+0xC50)`), from the UI-graph nodes (registration `0x1436124F0`, node
Execute = node vtable `+0x60`): `0x1` SplashScreenDone, `0x2` LoadingComplete (`IntroMovieDone` is a
legacy alias of it), `0x10` StartScreenDone, `0x20` LoginScreenDone, `0x40` GameplaySetupDone,
`0x80` BetaScreenDone, `0x100` IsFirstTimeLaunch, `0x200` CancelConnection, `0x800`
NewGameRequested, `0x1000` ChangingInstance, `0x2000` RequestDownloadDLC, `0x4000`
CancelDownloadDLC, `0x20000` IsLoadingCinematic, `0x40000` LoadingMovieDone, `0x80000`
CharacterCustomizationDone, `0x100000` AccountLinkingDenied, `0x200000` LoadingRequested,
`0x800000` RetryNoncriticalErrors, `0x1000000` LanguageSelectDone, `0x2000000` BrightnessSelectDone,
`0x8000000` CriticalError, `0x10000000` ForceAccountLinking. Test = `0x1435CC570(flags, mask)`, set =
`0x143662430(flags, mask)` (`*flags |= mask`).

## 2. Photosensitivity warning (splash / notice screen)

### 2.1 Code [code]

Splash job Start (`0x152C33F70`, reached through the stub `0x144333860`):

```
done = TestFlag(flags, 0x1)                       // already acknowledged
skipNotices = platform->vfunc[0x128]()            // ShouldSkipNoticeScreens, platform = *(0x149AC0AC0)
if (done || fe+0xC7C (autologin mode) != 0 || fe+0xC80 == <runtime constant> || skipNotices) {
    SetFlag(flags, 0x1); return 1;                // job skipped, nothing shown
}
PushUIState(job, 1 /*SplashScreen*/); return 0;
```

Update `0x14437C160`: `return TestFlag(flags, 0x1)`. The flag is set by the UI-graph node
`Client/Frontend/UI Flags/Splash Screen Done` (Execute `0x14355BFF0`: `*flags |= 1`), i.e. when the
player confirms the warning. Its only other reader is the node `Is Splash Screen Done`
(`0x14355BBB0`). That this splash/notice screen is the photosensitivity warning is **[inferred]** (the
text is in data; it is the only boot job before the logos that waits for input, and it is skipped by
`ShouldSkipNoticeScreens`).

`ShouldSkipNoticeScreens` = `(*(0x149AC0AC0))->vtable[+0x128]` has three callers only: this Start, the
intro creation (§3.1) and the UI node `RClient_FrontendNodeShouldSkipNoticeScreens` (`0x14356B110`).

### 2.2 Recommended skip

From the `RClient_Module::Update` hook, every frame while the stage vtable is `base+0x64C9D08` (or
simply once `fe` and `flags` exist):

```cpp
uint32_t *flags = *(uint32_t **)(fe + 0xC50);
if (flags) *flags |= 0x1;          // SplashScreenDone
```

- Set before the job starts → Start takes the skip path, nothing is drawn.
- Set while it is showing → Update returns done, the next job pushes the next UI state (replacing
  SplashScreen) [inferred that the warning UI then closes; it is the same flag the warning's own
  button sets].
- Bit `0x1` is only cleared by the `ResetAll` node (`0x14356B530`, `*flags = 0`); leaving it set has no
  other effect.

Alternative (not recommended): swap the platform vtable slot `+0x128` to return true. Skips the
warning and (if done before §3.1 runs) the logo sequence, but it also changes the UI graph's
"Should Skip Notice Screens" answer for any other notice screen. Prefer the flag.

## 3. Intro cinematic = logo sequence

### 3.1 Creation [code]

`owner = *(game+0xA8)` (its `+0x168` is `game`). In the owner ctor part `0x1434985A0`:

```
if (!ShouldSkipNoticeScreens() || HasArg("force_intro")) {
    if (HasArg("force_intro") || (byte[0x149AC0AC8] && !HasArg("nointro") && !HasArg("autologin")))
        owner+0x198 = new Intro(0x78) /*ctor 0x14384EAD0*/;
}
```

Intro object (0x78 B): `+0x00` owner, `+0x08` saved float, `+0x10` cinematic, **`+0x18` int state**,
`+0x20` timer (300 ms), `+0x48` timer (5000 ms), `+0x70` u8. The cinematic is the client setting
`myLogoSequence` (reflection `0x14365D7B0`); the logo `.bk2` list is preloaded by `0x1436A7910`.

### 3.2 States [code]

- Logo job (`0x1464C97E8`) Start `0x144333440`: if intro exists and not finished → UI state 10
  (Loading). Update `0x14437BAA0`: `TryStart` `0x143671E90` (intro state 0, cinematic loaded, owner
  `+0x170` not 1/2, a setting `+0x662D` == 0) → `Play` `0x143911F80` (adds the cinematic to the
  cinematic manager, state **1**), then `fe` call `0x143949D30(fe,1)` and UI state 13 (Cinematic).
  The job is done when the intro is gone or `0x143672070` sees state 3 (it runs the post-logo work
  `0x143942D10`, `0x143669850`, sets owner `+0x1A0` = 1).
- Owner Update `0x143673560` calls intro Update `0x143953950` each frame, and deletes the intro
  (dtor `0x14385E900` → Stop `0x1438AEE10` → cinematic vfunc `+0x18`, then deletes it), sets
  owner`+0x198` = 0, when state == **5**.
- Intro Update:
  - 1 (playing): when the cinematic progress > 0 and (it ended `0x142A7DCE0` or `0x142A7E100`) →
    restart timer `+0x20`, state 2; **or when the input action `CinematicRequestSkip` is triggered**
    (`input = 0x143598E60()`, `*(u8*)(*(input+0x48) + idx*0x18 + 0x10)`, `idx = *(int*)0x1498B0140`,
    action object `0x1498B0138` registered at `0x14AA02BA0`) → `0x1433049D0(intro+0x20)` (timer start),
    state 2. This is the hold-to-skip path.
  - 2: timer `+0x20` expired → Stop `0x1438AEE10`, start `+0x48`, state 3.
  - 3: `+0x48` (5 s) expired → state 4. 4: `+0x20` expired → state 5 (deleted by the owner).
- UI node `Client:Cinematic:CanSkipLogoSequence` (`0x1441C0400` → `0x1434F45B0`): true when not first
  launch (flag `0x100`) and intro state == 1. `RClient_FrontendNodeCanShowIntroMovie` = `fe+0xD98`.
  `RClient_FrontendUI_ShouldSkipIntro` (`0x14356B570`): `!force_intro && (!byte[0x149AC0AC8] ||
  nointro || autologin)`.

### 3.3 Recommended skip

In the `RClient_Module::Update` hook:

```cpp
uintptr_t owner = *(uintptr_t *)(game + 0xA8);
uintptr_t intro = owner ? *(uintptr_t *)(owner + 0x198) : 0;
if (intro) {
    int &state = *(int *)(intro + 0x18);
    if (state == 0) state = 5;                   // not started: owner deletes it this frame (= -nointro)
    else if (state == 1) {                       // playing: exactly the hold-to-skip path
        TimerStart(intro + 0x20);                // 0x1433049D0 (protector stub: call, never hook)
        state = 2;
    }
}
```

- State 0 → 5: owner Update deletes it (intro Update is a no-op for 5; Stop handles a cinematic that
  was never added); the logo job then sees no intro and finishes without pushing a UI state. The
  post-logo work of `0x143672070` is skipped, exactly as with `-nointro` [code for the paths;
  harmlessness inferred from `-nointro` being a supported path].
- State 1 → 2: the game's own skip; the job finishes when the intro reaches 3 (≈300 ms), the
  object lingers ~5.3 s more and deletes itself.
- Resolve `TimerStart` from the `call` at intro Update `+0xF7` (`0x143953A47`, `E8 rel32`; same target
  at `+0x94`). Do not hook the intro functions; reading/writing `+0x18` is enough.

## 4. Autosave HUD notification

### 4.1 What our guard causes [code]

`session_guard.cpp` lets `PersistenceTick` (`0x1409E7A50`) run state 4 and fakes the store
(`Enqueue` hook completes the result with `+0x1C=1`, `+0x08=1`). So every `local_store_seconds`
(60 s, armed on state 3 → 4, i.e. ~1 min after spawning): state 4 → local store `0x140999400` → our
fake → state 8 sees the task done (`lock cmpxchg [task+8]`) and **sends a "store done" message to the
client** (`0x1409E7DA1…0x1409E7E7A`: message type id = word `0x148DCB2A4`, factory from the message
registry `0x1498B0500`/`0x1498B0510`, `0x1409D6880(net, client, msg, 1)`) → state 4. The client
handler for that id (registered at `0x144481C98`) is `0x1435BA600`, which only returns
`IsLocalMode(fe)`; no UI code references the id elsewhere.

### 4.2 Save signals the UI can read [code]

| UI node | Execute | Value |
|---|---|---|
| `Client/Frontend/Is Save In Progress` (`BClient_FrontendNodeIsSaveInProgress`) | `0x14355D6E0` | out0 = `0x1416B5650(storage)` = `storage+0x9C > 0` (writes running in the storage worker `0x1416B59B0`) or backend `(storage+0x90)->vfunc[+0x38]()`; out1 = `storage+0xA0` (time the last write started). Storage = `0x140948FC0()` / global `0x14981FC60`. `0x1416B5650` has this node as its **only caller**. |
| `Client/Frontend/Is Saving or Loading Global Variables` (`RClient_FrontendNodeIsSavingOrLoading`) | `0x14356A770` | `*(int *)(*(game+0x248) + 0x30) > 0` |

All save writes go through the queue push `0x1416B4B70`, called only by read `0x1416B4DB0`, write
`0x1416B5BD0` (our hook) and `0x1416B64B0`. With our hook the worker never writes, so `+0x9C` stays
0. No string like `SaveIcon`/`Autosave`/`Saving` exists in the exe; the HUD indicator is in UI-graph
data. **Which signal drives it is not proven statically** [inferred: "Is Save In Progress", possibly
via the backend busy flag, or the global-variables one].

### 4.3 Recommendation

1. Gate `PersistenceTick` the way `session_isolation.md` §3 describes: while blocking and `*pc == 4`,
   do not call the original (set `0xC` on a close request `pc+0x10`). No 60 s store attempts, no fake
   completions, no state-8 message. Keep the `Enqueue` hook as the backstop for the profile-manager
   paths.
2. Hook **`0x1416B5650`** (pattern §6) to return `false` while blocking: the save indicator node
   becomes false whatever the backend does; nothing else calls it.
3. Log in game, once per frame change: `0x1416B5650(storage)` (original), `*(int*)(*(game+0x248)+0x30)`,
   persistence transitions, with timestamps. If the icon coincides with the global-variables counter,
   hook the node Execute `0x14356A770` (call the original, then write 0 to the output byte
   `**(u8**)(node_ctx+0x20)` — same output convention as the other nodes) while blocking.

## 5. Timing [from logs, not code]

`avatarmp_proxy.log` / `AvatarMP/trace.log` (last session): `DirectInput8Create` + `InitClient` at
+0 s (hooks can be created there, MinHook is ready), first `Present` +1.0 s, Framework client start
(our current hook installation) +3.2 s. Install the `RClient_Module::Update` hook and the boot-flow
logic in `InitClient`; the module global and `fe` may still be null then, so poll in the hook.

## 6. Addresses and patterns

| Function | VA | Pattern (unique in afop.exe and afop_dump.exe) |
|---|---|---|
| Splash job Update (TestFlag 1) | `0x14437C160` | `48 83 EC 28 48 8B 41 10 BA 01` |
| Logo job Update | `0x14437BAA0` | `48 89 5C 24 10 57 48 83 EC 20 48 8B 41 08 48 8B D9 48 8B B8 A8 00 00 00 48 8B CF E8 ? ? ? ? 84 C0 74 4D` |
| Logo job Start | `0x144333440` | `48 89 5C 24 10 57 48 83 EC 20 48 8B 41 08 48 8B D9 48 8B B8 A8 00 00 00 48 8B CF E8 ? ? ? ? 84 C0 74 2E` |
| Intro owner Update | `0x143673560` | `40 53 55 57 48 81 EC 30 01 00` |
| Intro Update (state machine; `TimerStart` call at `+0xF7`) | `0x143953950` | `40 53 48 83 EC 20 48 8B D9 8B 49 18 83` |
| Intro TryStart | `0x143671E90` | `40 53 48 83 EC 20 48 8B D9 48 8B 89 98 01 00 00 48 85 C9 74 4A` |
| Intro Play | `0x143911F80` | `40 53 48 81 EC 80 00 00 00 48 8B D9 48 8B 49 10` |
| Intro Stop | `0x1438AEE10` | `40 53 48 83 EC 20 48 83 79 10 00 48 8B D9 74 5A` |
| Intro ctor | `0x14384EAD0` | `40 53 48 83 EC 20 48 89 11 33 C0 F3` |
| CanSkipLogoSequence | `0x1434F45B0` | `48 8B 81 68 01 00 00 48 8B 90` |
| ShouldSkipIntro node | `0x14356B570` | `40 53 48 83 EC 20 48 8B 0D ? ? ? ? 48 89 7C 24 30 48 8B FA 48 8D` |
| SplashScreenDone node (`*flags \|= 1`) | `0x14355BFF0` | `48 8B 05 ? ? ? ? 48 85 C0 74 27 48 8B 80 28 01 00 00 48 85 C0 74 1B 48 8B 80 D0 00 00 00 48 85 C0 74 0F 48 8B 80 50 0C 00 00 48 85 C0 74 03 83 08 01` |
| IsSaveInProgress (storage) | `0x1416B5650` | `48 83 EC 28 83 B9 9C 00 00 00` |
| IsSaveInProgress node | `0x14355D6E0` | `48 89 5C 24 08 55 56 57 48 83 EC 30 8B` |
| IsSavingOrLoading node | `0x14356A770` | `40 53 48 83 EC 20 48 8B 05 ? ? ? ? 32 DB 48 85 C0 74 1A 48 8B 80 28 01 00 00 48 85 C0 74 0E 48 8B 80 48` |
| PersistenceTick | `0x1409E7A50` | `40 56 48 83 EC 30 48 63 01 48 8B F1` (session_isolation.md) |

Protector stubs (call only, never hook/patch): `PushUIState 0x144369370`, splash Start `0x144333860`,
`TimerStart 0x1433049D0`. Data (build-specific): boot stage vtable `0x1464C9D08`, platform object
`0x149AC0AC0`, intro-enable byte `0x149AC0AC8`, `CinematicRequestSkip` action `0x1498B0138`
(index `+8`), "store done" message id word `0x148DCB2A4`.
