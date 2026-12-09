# World load progress: what the game's loading screen reads (static analysis)

Build: the current dump `_external/re/new/afop_dump.exe` (image base `0x140000000`). Ghidra (old build)
was used for decompiling; in this area old = new + `0x20`. **[code]** = read in the disassembly or
decompiler, **[inferred]** = deduced. Nothing here was run in game. Objects `mod`, `game`, `fe`,
`flags`, `stage` are those of `session_start.md` §1.

Goal: a value our loading screen can show between "profile selected" and "player in the world".

## 0. Summary

- **The game computes a loading fraction 0..1 itself**: UI node `Client/Frontend/Get Loading Progress`
  (`RClient_FrontendNodeGetLoadingProgress`, Execute `0x143569A30`) **[code]**. Its inputs are two plain
  fields, both readable per frame without calling anything:
  - `T = *(fe + 0xC40)`: the **world-start loading tracker** (0x18 bytes): `+0x00` u8 **phase 0..14**
    (named enum, §2), `+0x04` float **progress**, `+0x08` i64 phase start time, `+0x10` u8 loading
    screen active, `+0x11` u8 "initial world start" mode.
  - `W = *(game + 0x240)`: the client world's streaming loader: `+0x1B4C` float smoothed progress,
    `+0x1B48` float raw target, `+0x1A68` u8 loading, **`+0x1A50` engine string = the current blocking
    step** ("Loading terrain", "Loading cells", "Loading navmesh", …, "OK").
- **Recipe**: `p = T.progress < 0.99 ? T.progress : W[+0x1B4C]` (exactly the node), label =
  phase name (§2), detail = `W+0x1A50` during phase 4. Done = phase 14, then UI flag `0x2`
  LoadingComplete, then stage InGame (27).
- None of the requested strings `StreamingDone`, `WaitForStreaming`, `IsWorldLoaded`, `SpawnReady`,
  `LoadingScreen`, `loading_screen` exist. Found instead: `Get Loading Progress`,
  `RClient_FrontendNodeGetIsLoading`, UI flags `LoadingComplete`/`IsLoadingRequested`, the phase
  enum names (§2), the `W+0x1A50` step strings (§3) and the `-loadingwaitsforstreaming` switch.

## 1. Get Loading Progress node [code]

Execute `0x143569A30` (vtable `0x1460FF2A0`, slot `+0x60`), output float:

```
p = 0
if (mod && game) {
    X = *(0x149AD7078)                                   // a frontend task owner (see below)
    if (X && TaskPending(X+0x58))   p = *(float*)(*(X+0x58) + 0x1B8) * 100
    else if (fe) {
        p = *(float*)(*(fe+0xC40) + 4)                   // tracker progress
        if (p >= 0.99f) p = *(float*)(*(game+0x240) + 0x1B4C)   // world streaming progress
    }
}
```

`TaskPending(h)` = `0x1432D89E0`: `*h && !((*(u32*)(*h+0xC) >> 1) & 1)`. `X` is also used by the
main-menu job (`0x14437BC38`, prints "FAILED" on its state 7) **[inferred: a content/patch download
task, idle during a normal Continue; ignore it]**. GetIsLoading (`0x14356A620`) is `W+0x1A68`.

## 2. World-start tracker `T = *(fe+0xC40)` [code]

Allocated in the `fe` ctor (`0x143852881`, 0x18 bytes). Updated each frame by `0x143677210(T)`,
called from the `fe` update (`0x1439557DF`), main thread:

```
if (phase in 1..12 && PhaseDone(T, phase) /*0x1435CB420*/) phase++     // logs the phase time
if (phase == 13) phase = 14                                              // GoingIntoGame -> FinishedLoading
if (phase in 2..12) progress += ((phase-2)*0.09 - progress) * (1 - powf(0.01, dt))
else if (phase >= 13) progress = 1.0
```

So progress = 0 at phase 2, 0.09 per phase, 0.90 at phase 12, 1.0 from phase 13.

Phase names: enum table `0x148E16B40` (15 string pointers; [code] for the list, mapping to `T+0`
[inferred] from the count, the terminal value 14 tested by `0x1435CB0C0`, and the cases below):

| `T+0` | Name | `PhaseDone` case (decompiled old `0x1435CB440`) |
|---|---|---|
| 0 | Idle | – (tracker off) |
| 1 | WaitForInitialMapData | `T+0x11` → done at once |
| 2 | LoadingInitialMapData | `T+0x11` ? `0x14379C870(game)` : `0x14379C8C0(game)` |
| 3 | LoadingTerrain | done |
| 4 | **LoadingObjects (around player)** | `IsLoadCenterReady(W, pos)` `0x14367BCB0` (§3) |
| 5 | LoadingEnvironment | `W+0x1B18` empty and a level check |
| 6 | LoadingSky | level `+0x6278` object ready |
| 7 | LoadingCharacter | (`T+0x11`: done) |
| 8 | FinishLoadingPathData | `W+0x1260` task state 3/4 |
| 9 | FlushingPendingAdds | `!0x142D82300(*(game+0x28)+0x108)` |
| 10 | CheckFullyLoaded | `0x1434F0160(W)` and a queue empty |
| 11 | WaitForScatterStreaming | `0x143C9BC10(...)` |
| 12 | WaitForGameplayAndUI | gameplay/UI ready checks |
| 13 | GoingIntoGame | → 14 |
| 14 | FinishedLoading | `IsFinished` `0x1435CB0C0` (`*T == 14`) |

Who drives it [code]:
- World-start owner `O = *(game+0xA8)` (the intro owner of `boot_flow.md` §3), update `0x14367C4C0`
  from `0x143673540`: `O+0x170` state 1 waits for `*(*(game+0x18)+0x62C)`, then → 2; in state 2, if
  `*T == 0`: `T = {phase 1, progress 0, start now, +0x11 = 1}` and `SetActive(T, 1)` (`0x14353A4A0`,
  protector stub: sets `T+0x10` and calls `W` SetLoading(1) `0x143665F10`); when `*T == 14` and
  the game is ready: `T = {phase 0, progress 1.0}`, `SetActive(T, 0)`, `O+0x170 = 3`.
- Local stage job `0x1464C9B78` (frontend state 14), Update `0x14437CB50`: done when
  `0x1437A3C10(game)`, `*T == 14` **and UI flag `0x2` LoadingComplete** is set; i.e. the game's
  loading screen closes only after phase 14.
- Other starters (protected, not traced): `0x14366BFF0(T)` from jobs `0x1464C9998`/`0x1464C99C0`
  and `0x14394D0C0`; `0x14366C570(T)` from StartingLocalServer's neighbour job `0x1464C94D0` Start
  and the local job End `0x1443177A0` [inferred: reset/begin with `+0x11 = 0`, the respawn / fast
  travel path].

Before phase 1 (server starting, initial replication) `T` is idle and its progress is stale (1.0 from
the last load, or the ctor value): gate on `*T != 0` or `T+0x10`.

## 3. World streaming loader `W = *(game+0x240)` [code]

- SetLoading(W, on) `0x150D07FA0` (call via stub `0x143665F10`): on → `+0x1A68 = 1`, `+0x1B40` =
  start time, `+0x1B48 = +0x1B4C = 0`, `+0x1A60 = 0`; off → `+0x1B44` = end time, `+0x1B4C = 1.0`,
  `+0x1B48` = 1.0 [obfuscated constant, inferred].
- W update `0x1435FB940` (vtable `0x1460F1270`): `+0x1B4C` follows `+0x1B48` exponentially
  (`= 1.0` when the target is 1.0); `+0x1A69` = `W+0xC8 == 0 && W+0xA8 == 0` (no pending cells).
- `IsLoadCenterReady(W, pos)` `0x14367BCB0` writes the **blocking step into the string at
  `W+0x1A50`** (assign `0x143299580`) and returns true only at "OK":

| Order | `W+0x1A50` | Waiting for |
|---|---|---|
| 1 | `Loading Cells` | `W+0x1A69 == 0` (cell requests pending) |
| 2 | `Loading pathfinding` | `W+0x1260` task exists |
| 3 | `No load center set` | no load center |
| 4 | `Loading terrain` | terrain query at the position fails |
| 5 | `Loading cells` / `Waiting for indoor/outdoor update` | `IsAreaLoaded` `0x1434F4950` false (the second when < 60 ticks since SetLoading) |
| 6 | `Loading navmesh` | navmesh around the position |
| 7 | `Loading GI sectors` | GI (when enabled) |
| 8 | `Force Unloading Tags` | `W+0x1B88 != 0` |
| 9 | `Additional load time` | extra time (setting `0x149AD7084`; 0 if the player is within 20 m) |
| 10 | `OK` | – |

- Raw target `W+0x1B48` [code]: `IsAreaLoaded` sets it to **`loaded / total * 0.9`** of the streaming
  requests around the position (1.0 when there are none); "Additional load time" sets it to
  `0.9 + 0.1 * elapsed / extra`. So `W+0x1B4C` is the real "objects around the player" fraction.
- String layout (16 bytes): `+0x0F` u8 non-zero → heap, `char* = *(char**)(s)`; else inline chars
  at `s`. Read it on the main thread only (it is reassigned each frame while loading).

## 4. How to read it (main thread, `RClient_Module::Update` hook, no calls)

```cpp
uintptr_t game = *(uintptr_t *)(*(uintptr_t *)(base + 0x9ADB058) + 0x128);
uintptr_t fe = *(uintptr_t *)(game + 0xD0), T = fe ? *(uintptr_t *)(fe + 0xC40) : 0;
uintptr_t W = *(uintptr_t *)(game + 0x240);
uint8_t phase = T ? *(uint8_t *)T : 0;
float p = T ? *(float *)(T + 4) : 0.f;
if (p >= 0.99f && W) p = *(float *)(W + 0x1B4C);           // = the game's own bar
const char *step = nullptr;                                  // only meaningful in phase 4
if (W && phase == 4) { auto s = W + 0x1A50; step = *(uint8_t *)(s + 0xF) ? *(const char **)s : (const char *)s; }
int feState = *(int *)(stage + 0x38);                        // 13 StartingLocalServer, 14, 15, 19, 27 InGame
```

Suggested screen: feState 13 → "Starting server"; 14 with `phase == 0` → "Receiving world";
`phase 1..14` → enum name and `p`; phase 4 → also `step`; phase 14 → "Entering world" until stage 27.
Wrap the reads in `__try` like `ReadFrontend` (`T` may be null at boot).

## 5. Addresses and patterns (unique in the new and old dumps)

| What | VA (new) | Pattern / offsets |
|---|---|---|
| GetLoadingProgress node Execute | `0x143569A30` | `48 83 EC 38 4C 8B 05 ? ? ? ? 0F 29 74 24 20 0F 57 F6`; disp32 at `+0x8D` = `0xC40` (fe→T), `+0xB2` = `0x240` (game→W), `+0xBA` = `0x1B4C`; `+0x95` disp8 = 4 (T progress) |
| Tracker update `(T)` | `0x143677210` | `40 53 48 83 EC 20 0F B6 11` |
| PhaseDone `(T, phase)` | `0x1435CB420` | `40 53 55 57 41 54 48 83 EC 38 48 8B 1D` |
| Owner world-start update `(O)` | `0x14367C4C0` | `40 53 48 83 EC 20 0F B6 81 70` |
| IsLoadCenterReady `(W, pos)` | `0x14367BCB0` | `40 55 53 57 48 8D AC 24 00 FF FF FF 48 81 EC 00 02 00 00 80` |
| IsAreaLoaded `(W, pos, b)` | `0x1434F4950` | `48 89 5C 24 10 55 56 57 48 8D 6C 24 90 48 81 EC 70 01 00 00 8B` |
| W update | `0x1435FB940` | `48 8B C4 55 56 41 54 41 56 48 8D 68 B8 48 81 EC 28 01 00 00 F3` |
| Local job (state 14) Update | `0x14437CB50` | `40 53 48 83 EC 30 48 8B D9 48 8B 49 08 E8 ? ? ? ? 48 8B 4B 10 84 C0 75 3C` |
| SetActive `(T, on)` / SetLoading `(W, on)` | `0x14353A4A0` / `0x143665F10` | protector stubs: never hook |
| IsFinished `(T)` | `0x1435CB0C0` | `80 39 0E 0F 94 C0 C3` (not unique; read `*T == 14`) |

Data (build-specific): phase name table `0x148E16B40`, node vtable `0x1460FF2A0`, W vtable
`0x1460F1270`, extra load time setting `0x149AD7084`.

## 6. Open

- Not run in game: confirm the phase sequence and timing with a per-frame log of `*T`, `T+4`,
  `W+0x1B4C`, `W+0x1B48`, the `W+0x1A50` string and the stage state, over one Continue.
- Mapping of enum names to `T+0` values is inferred (consistent at 0, 4, 8, 13, 14).
- How long the pre-tracker part (server start, `*(game+0x18)+0x62C`) takes is not known; it has no
  fraction, only the frontend state.
