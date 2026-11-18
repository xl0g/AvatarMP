# World control for the MP server: HUD, props, time/weather, population (static analysis)

Same build as `world.md` / `spawn.md` (image base `0x140000000`). Analysed on
`_external/re/afop_dump.exe` with capstone (no Ghidra). Names are ours. Nothing here has been run
in game. Tags: **[code]** = read in the disassembly, **[inferred]** = deduced, check in game.
Thread: **client** = main thread (the `RClient_Module::Update` hook `0x1435FC1F0`), **server** =
in-process server thread (the `WorldOwner::Tick` hook, realm 3).

Patterns: `?` masks rel32 of call/jmp. Patterns were made with `tools/re/sigmaker.py` on the dump;
re-check them on `afop.exe` before relying on them (as `world.md` did).

---

## 1. HUD

### 1a. What the HUD is made of

The HUD is UI-graph data (Snowdrop `muigraph`), not C++ widgets. The code exposes three knobs the
graphs read: **UI pieces** (per-element on/off, the same thing as the HUD options menu), the
**UI stack flags** (a screen pushed on the stack can carry `HideHUD`), and photo mode state.
No "SetHudVisible" function or string exists in this build; the strings `HideHUD`, `Stack Hide HUD`
are the stack flag below.

### 1b. UI pieces (per element) — recommended

`ups = *(void**)0x1496A28B8` (client UI-piece settings object) [code].

Piece ids come from the data enum **`Gfx_MovablePieceID`** (enum object `0x1496A28B8`'s companion
`0x1496F8A60`, created lazily by `0x140646CC0`; 68 entries in the dumped instance, `+0x18`) [code].
Names are data; the ones the game itself looks up by string (so they exist) [code]:

| Name | Used by |
|---|---|
| `Compass`, `Enemies`, `IncomingDamage`, `NearbyDiscoveries`, `Tutorials`, `Healthbar`, `Energy`, `Stamina`, `Max_Healthbar`, `StatusEffects`, `IkranIndicator` | HUD options handler `0x1439ECD70` |
| `QuestTracker` | HUD options handler `0x1439ECFE0` |
| `PhotoMode` | "Is Photo Mode Available" (`0x143549DA0`) |

Other candidates seen next to them in `.rdata` (not checked as piece names): `LookAround`,
`Weapons`, `InteractAlternative`, `Dismount`, `WeaponWheel`, `FoodWheel`.

Name → index: a 0x10-byte value object `{ void* vt = 0x14582CD20; int idx; }`,
`EnumValue::SetByName(&obj, const char* name)` **`0x1431C5280`** (returns false, idx = 0x7FFFFFFF if
unknown) [code]. After use the game calls `0x1431CE330(0x140646CC0(), &obj)` and
`0x14312CD80(&obj)` (release); with a plain stack object it is enough to read `idx`.

Layout of `ups` [code, from the getters]:

| Off | Meaning |
|---|---|
| `+0xE0` | piece descriptors, 0x28 B each; `+0x24` byte = "user-configurable" |
| `+0xF0` | **game override array**, 2 B per piece: `[0]` value, `[1]` override active |
| `+0x108` | current settings profile index (0..2) |
| `*(ups + (profile+0xB)*16)` | user settings, 0x1C B per piece: `+0x14` int enabled, `+0x18` byte set |

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| `UIPieces::IsEnabled(ups, int* out, u32 idx, int profile /*-1 = current*/)`: override → user setting → 1 | `0x14064C830` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 41 8B E9` | High [code] |
| **`UIPieces::SetOverride(ups, u32 idx, const u8 v[2] /*{value, active}*/)`** (VMProtect stub, callable) | `0x14069FB10` | `E9 ? ? ? ? 93 57` (*fragile*, stub) | High [code: callers] |
| `UIPieces::SetUserSetting(ups, u32 idx, const int* enabled)` (options menu) | `0x14069F780` | – | High [code] |
| Client handler of the replicated override (below): `v = enabled ? {1,0} : {0,1}`; `SetOverride` | `0x143FAE760` | `48 83 EC 28 80 7A 48 00 66 C7 44 24 38 01 00` | High [code] |

So **hide a piece**: `u8 v[2] = {0, 1}; SetOverride(ups, idx, v);` **restore**: `{1, 0}` (override
off → user setting applies). Client main thread. The game only ever writes `{0,1}` / `{1,0}`.
`{1,1}` (force on) also works per `IsEnabled` [code].

Server-driven variant (per player, replicated) [code]: script node `UI:Override:SetUIPieceEnabled`
("UI/Set UI Piece Enabled (Game)", descriptor `0x1498694B0`, node vtable `0x145F448B8`, Execute
`0x1427997E0`) takes `(agent, piece, enabled)`, creates a replicated struct of type
`*(0x1499A1530)` (0x50 B, vtable `0x145FAC2B0`, ctor `0x142A40290`) on the agent's replication
component `agent+0x7A8` (`0x142A7BD90(rc, type)`), sets `+0x30` = piece (byte, dirty `+0x28`) and
`+0x48` = enabled (byte, dirty `+0x40`), and sends it with `0x142A7C5D0(rc, &{rc+0x2F8, rc+0x300},
msg)`. The owning client applies it through `0x143FAE760`. Since our client code runs in every
process anyway, the client-side `SetOverride` is simpler; use the replicated path only if a remote
authority must drive it without our client code.

### 1c. Whole HUD: the UI stack `HideHUD` flag

UI stack: `stk = *(void**)0x1499A6730 + 0x90` [code]. `stk+0x10` = entries (0x28 B each),
`stk+0x18` = u32 count; entry `+0x20` = u32 flags. Flag bits (enum string at `0x146210910`, bit =
position) [code]: `0 CursorMode, 1 HideWorld, 2 BForBack, 3 UIExclusive, 4 HideHUD (0x10),
5 BlockTabbing, 6 HideTabs, 7 InvalidateInput`.

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| `UIStack::AnyHasFlags(stk, u32 mask)` (any entry, top→bottom) | `0x142C1B040` | `8B 41 18 83 E8 01 78 1C 4C 8B 49 10` | High [code] |
| `UIStack::TopHasFlags(stk, u32 mask)` | `0x142C746C0` | `83 79 18 00 74 1B 8B 41 18 FF C8 4C 8D 04 80` | High [code] |
| `IsHUDHiddenByStack()` = `AnyHasFlags(stk, 0x10)`; registered as agent-HUD condition 8 "Stack Hide HUD" (nameplates/health bars) | `0x143848810` | `48 83 EC 28 48 8B 0D ? ? ? ? 48 85 C9 74 1B 48 81 C1 90 00 00 00 BA 10 00 00 00` | High [code] |

UI-graph nodes "UI stack has flag" (vtables `0x146213560` → Top, `0x146213850` → Any; shared
Execute `0x1438CD350` calls node vfunc `+0x280` with `1 << flag`) [code]. The HUD graphs use these
to hide themselves when a menu/photo-mode screen with `HideHUD` is on the stack [inferred: the
graphs are data].

**Recommended whole-HUD toggle** [inferred]: MinHook `AnyHasFlags` and `TopHasFlags`; when our
`gHideHud` flag is set and `(mask & 0x10)`, return true; else call the original. Cheap, both are
leaf functions called from the client main thread, safe to flip every frame. It also hides
nameplates/health bars (condition 8). It does not touch pause menus, which keep working.

### 1d. Photo mode

- `Photo Mode/Set Photo Mode` (`RClient_SetPhotoModeNode`, node vtable `0x146139728`): Execute is
  an empty stub (`ret 0`) in this build [code]; photo mode is driven by UI graphs and the BClient
  photo-mode nodes.
- "In photo mode" per agent: `*(u8*)(*(clientAgent+0x1A0) + 0x13E) & 1` (read by
  `Photo Mode/Get Agent Is In Photo Mode`, Execute `0x143545180`) [code]. Set by
  `0x1445FFC50` (virtual, slot of vtable `0x1465720C0` at `0x146572310`), cleared in the ctor of
  that object `0x1445FE730` [code]; this is the camera/render side, not the HUD.
- "Photo mode available" = UI piece `PhotoMode` enabled (`0x143549DA0`) [code] → hiding piece
  `PhotoMode` disables entering photo mode (useful for MP).
- How photo mode hides the HUD: by its UI screen carrying `HideHUD` (§1c) [inferred]; no code
  path writes a dedicated HUD flag.

### 1e. Other leads (not followed)

- Render-pass switches `UI.Pass.Normal.Enable` … `UI.Pass.Blur2.Enable` (table at `0x148DBEA00`,
  0x20 B per pass: name, profile names, ids) — hides *all* UI including menus [inferred].
- `myIsUINotificationDisabled` / `myIsUINotificationForCompletionEnabled` (strings at
  `0x14629A4F0`) for toasts; `myHudSettings`; `IsHiddenOnQuestTracker` (per-objective).

**First experiment (HUD):** on the client main thread, resolve `Compass` and `QuestTracker` with
`SetByName`, log the indices, call `SetOverride(ups, idx, {0,1})` and see them vanish; then hook
`AnyHasFlags`/`TopHasFlags` and force `0x10` → whole HUD gone; open the map/pause menu to check
menus still work.

---
