# Local player, frame tick, teleport, spawn (static analysis)

Build of 2026-03-19 (`afop.exe` SHA-256 `98588da2…`). Addresses are VAs with image base `0x140000000`;
code in `.xpdata` has the same VA in `afop.exe` and `afop_dump.exe`. Every pattern below was checked
to be unique in `.xpdata` of **both** files. `?` masks call/jmp rel32 and RIP-relative disp32.
Patterns that start with `E9` are protection stubs (the game function was moved into `.sbss`, the
original entry is a `jmp`); they are unique but less robust across builds.

Engine background: the game runs Massive's "Rogue" layer (the one from The Division) on Snowdrop.
`RClient_*` = client side, `BServer_*` / `BShared_*` = server/shared, `Blue` = Avatar game code.
Graph-script nodes (`RClient:LocalPlayerPosition`, `Entity:Position`, `Blue:TeleportToPosition`…) are
registered with a static type descriptor (name strings at +0x40/+0x48, creator at +0x50); their
`Execute` is at vtable slot 12 (simple nodes) or slot 80 (flow nodes). Reading those Execute
functions gave most of the results below.

## 1. Local player

### Pointer chain (high confidence)

```
RClient_Module* mod   = *(RClient_Module**)0x149ADB058;   // global singleton
RClient*        cl    = *(void**)(mod + 0x128);           // client/session object (0x2F0 bytes)
World*          world = *(void**)(cl + 0x28);             // client world model (0x780 bytes)
LocalPlayerInfo* lp   = *(void**)(world + 0x3E8);         // plain struct, 0x200 bytes
EntityHandle*   h     = *(void**)(lp + 0x10);             // ref-counted handle
Entity*         ent   = *(void**)(h + 0x28);              // the local player's agent entity
```

Each link can be null (menus, loading); the game checks every one. Or just call the game's getter:

| Function | VA | Pattern | Notes |
|---|---|---|---|
| `GetLocalPlayerEntity()` → `Entity*` (no args) | `0x1435A16B0` | `48 83 EC 28 48 8B 05 ? ? ? ? 48 85 C0 74 27` | Exactly the chain above, returns 0 if any link is null. 1,123 call sites. The `mov rax,[rip+disp]` at +4 resolves the `RClient_Module` global. |
| `GetLocalPlayerInfo()` → `lp` | `0x1435A1680` | `48 8B 05 ? ? ? ? 48 85 C0 74 15 48 8B 88 28 01 00 00 48 85 C9 74 09 48 8B 49 28 E9` | Tail-calls `World::GetLocalPlayerInfo`. |
| `World::GetLocalPlayerInfo(world)` | `0x1438E3300` | `48 8B 81 E8 03 00 00 C3 CC CC CC CC CC CC CC CC 48` | `return world+0x3E8`. |
| `LocalPlayerInfo::GetControlledEntity(lp)` | `0x1435ADC10` | `48 8B 41 10 48 85 C0 74 09 48 8B 40 28 48 85 C0 75 02` | `lp->[0x10]->[0x28]`. 259 callers. |
| `IsLocalPlayerFlag()` (next function) | `0x1435A16F0` | – | Same chain, returns `byte [ent+0x204]` (meaning unknown). |

Evidence:
- `RClient:LocalPlayerPosition` node Execute `0x143572A60` (pattern `40 53 48 83 EC 50 48 8B 05 ? ? ? ? 48 8B DA 0F`) reads the chain and outputs `ent+0x94/0x98/0x9C`.
- The client "Session beat" telemetry in `RClient` update (`0x143827523` chunk) calls `World::GetLocalPlayerInfo` → `GetControlledEntity` and formats `[ent+0x94], [ent+0x98], [ent+0x9C]` with `"x:%f y:%f z:%f"` under key `position`.
- `0x149ADB058` is the `RClient_Module` instance: its vtable `0x1460E4798` has `RClient_Module::OnUnload` and `"Rogue.Client"`; it is constructed by `0x14348B5C0` (size 0x780) and set to 0 on unload. `mod+0x128` is set in `RClient_Module` init (`0x1435F11A7`) from the 0x2F0-byte object built by `0x1436A9A80` (login/connect strings: `connect_local`, `login_unsecure`…). `cl+0x28` is `[obj+0x10]` of the 0xB0 object built by `0x143499680`, which allocates the 0x780 world (`0x14385B910`). `world+0x3E8` is allocated (0x200) and set in `0x1438AAD17`.

### Entity layout (high confidence for 0x40–0xB4)

Generic Snowdrop/Rogue entity (all graph "Entity" values are handles whose `+0x28` is this object):

| Offset | Type | Meaning | Evidence |
|---|---|---|---|
| +0x00 | vtable | | vfunc +0x10 returns a type id (3 for the player agent); +0x100 = transform-changed notify |
| +0x40 | float[4] | world matrix row 0 (X axis × scale.x) | `Entity:Transform` node `0x142D25A90` copies 0x40..0x7F as a 4x4 matrix |
| +0x50 | float[4] | row 1 (Y axis / forward × scale.y) | `Entity:Direction` node `0x142D300F0` derives Euler angles from rows 0 and 1 |
| +0x60 | float[4] | row 2 (Z axis × scale.z) | |
| +0x70 | float[4] | row 3 = translation (copy of +0x94), w = 1.0 | `Entity::SetRotation` copies +0x94/+0x98/+0x9C into +0x70/+0x74/+0x78 |
| **+0x94** | float[3] | **world position x, y, z** (authoritative) | `Entity:Position` node `0x142D308F0`, `RClient:LocalPlayerPosition`, session-beat log |
| **+0xA0** | float | **heading / yaw, radians** | `Entity Heading` node multiplies it by −57.2958 (rad→deg, sign flipped); teleport node reads it as default heading |
| +0xA4, +0xA8 | float | the two other Euler angles (pitch/roll, radians) | `Entity::SetRotation(ent, float[3])` `0x142E023D0` writes +0xA0/+0xA4/+0xA8 and rebuilds rows 0–2 |
| +0xAC, +0xB0, +0xB4 | float | scale x/y/z | multiply rows 0–2 in `SetRotation` |
| +0x388 | ptr | movement/locomotion component (see §3) | Teleport callers |
| +0xCE9 | byte | "is local player" (agents only) | `Agent:IsAgentLocalPlayer` Execute `0x14373AEF0` |

Graph nodes subtract `int16 * 1024.0` per axis before outputting positions: that is the graph's
sector origin; the entity values themselves are absolute world floats.

### Verify in game
1. Call `GetLocalPlayerEntity()` (or walk the chain) each frame on the game thread; show the pointer in the overlay. Expect null in menus, stable non-null in game.
2. Show `float[3]` at `ent+0x94`; walk around and compare with the map. Check `ent+0x70..0x78` equals it.
3. Show `ent+0xA0` (radians); turn the character 90° and expect ±1.57 change. Check `byte [ent+0xCE9] == 1`.
4. Check `*(u64*)(ent+0x388)` is non-null and its vtable is `0x145AE1430` (the class found statically; may differ for the player).

## 2. Per-frame tick (main thread)

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| `App::RunFrame` (message pump + frame) | `0x143337850` | `48 8B C4 55 53 41 55 48 8D 68 A1 48 81 EC 90` | High |
| `Engine::UpdateFrame` (module/task frame) | `0x1433366F0` | `48 8B C4 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 68` | High |
| `RClient_Module::Update(this)` | `0x1435FC1F0` | `40 57 48 83 EC 40 80 3D ? ? ? ? 00 48 8B F9` | High |

- `0x143337850` (derived app vtable slot 0 at `0x1460C87E8`) runs `PeekMessageW`/`DispatchMessageW` (handles WM 0x8001–0x8004), `SendMessageA(hwnd, 0x8010)`, … then calls `0x1433366F0` and shows `"%.0f fps"`. Because it pumps the window's messages it runs on the window (main) thread.
- `0x1433366F0` (base app vtable slot 0 at `0x1460C8540`, strings `"Start frame task"`, `"Present flush"`) walks the module manager `*(0x149AC0A90)`: list at +0x70 calls each module's vtable +0x60 (update), list at +0x80 calls +0x68 (post-update).
- `RClient_Module` vtable `0x1460E4798`: slot 12 (`0x1435FC500`, at `0x1460E47F8`) is the wrapper the manager calls; it sets the current module global `0x149AC0A88` and calls slot 18 = `0x1435FC1F0` (at `0x1460E4828`). `0x1435FC1F0` computes the frame delta (stores 1/dt at `this+0x71C`), then calls `RClient` update `0x1438271E0(mod+0x128)`. It reads `mod+0x128` itself, so the local player chain is valid there.

Recommended hook: replace vtable entry `0x1460E4828` (`RClient_Module` slot 18, in read-only `.udata`, so `VirtualProtect` first) or MinHook `0x1435FC1F0`; call the original, then tick the mod. It only runs while the client module exists. For a tick that also runs in the frontend, hook `0x1433366F0` instead.

Verify: log `GetCurrentThreadId()` in the hook and in the window procedure / DXGI Present hook; count calls per second against the fps counter.

## 3. Teleport / set position

| Function | VA | Pattern | Confidence |
|---|---|---|---|
| `Blue:TeleportToPosition` node Execute | `0x1413A1940` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 82 30 08 00 00 48 8B DA 48 8B F1 4C 8B 00 44 8B 48 08 49 C1 E1 05 4D 03 C8 4D 3B C1 74 16 48 8D 05 ? ? ? ? 49 39 40 18 74 0C 49 83 C0 20 4D 3B C1 75 F1 45 33 C0 49 8B 00 BA` | High (what it does) |
| Movement component `Teleport(this, const float pos[3], float heading)` = vtable +0xC8 (slot 25); implementation for vtable `0x145AE1430` | `0x141339370` | `48 89 5C 24 08 57 48 83 EC 30 48 8B FA 0F 29 74 24 20 48 8D` | Candidate (other component classes may override) |
| `MoveComp::SetTransform(this, pos, heading)` builds yaw matrix → entity | `0x141F67EB0` | `E9 ? ? ? ? 0F 87 ? ? ? ? E9 ? ? ? ? 7A` (stub) | Medium |
| `Entity::SetWorldMatrix(ent, const float m[16])` | `0x142E07500` | `48 89 5C 24 08 48 89 7C 24 18 55 48 8B EC 48 81 EC 80 00 00 00 48 8B DA` | Medium |
| `Entity::SetRotation(ent, const float euler[3])` (radians) | `0x142E023D0` | `E9 ? ? ? ? 7D 4D A7` (stub) | High |

How the game teleports (node `0x1413A1940` and two other call sites `0x140B99986`, `0x1410DC7D2`):

```cpp
auto comp = *(void**)(ent + 0x388);
float heading = *(float*)(ent + 0xA0);              // keep current heading
using Fn = void(__fastcall*)(void*, const float*, float);
(*(Fn*)(*(uintptr_t*)comp + 0xC8))(comp, pos, heading);
```

`0x141339370` cancels the current move (if `+0x52C`), calls `0x141F67EB0` (builds the matrix from
heading + position, calls `Entity::SetWorldMatrix(comp+0x18 = entity)` then `SetRotation`), sets a
flag at `+0x528` and notifies the physics proxy at `+0x28`. Writing `ent+0x94` directly will
probably be overwritten by the character controller next frame; use the vfunc.

Verify: on the game thread, read `pos = ent+0x94`, add 0/0/+20, call the vfunc; the player should
appear 20 m higher and fall. Note which axis is "up" (likely z, unconfirmed).

Also present (not analysed): `BClient:BClient_LocalPlayerTeleportOrRespawn` node (Execute
`0x1438BF4C0`) sends a teleport/respawn **request** through the network layer
(`[[x+8]+0x6A8]->vfunc +0x28`); the local game also runs a server side (`BServer_*`), so the
authoritative player position may live on that side too.

## 4. Spawning NPCs (lead only, low confidence)

- `Script:SpawnNPCNode` (string `0x145A6E100`, type descriptor `0x145A6CDB8`, node vtable `0x145A6CB28`) Execute = `0x1411E8800`, pattern `48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 F8 FE`. Errors: `"No transforms provided"`, `"No NPC configs"`, `"No Personality Package"`. For each transform it builds a 0x60-byte spawn request with `0x140DB5660(req, pos, …, heading, …)`, then submits the list with `0x140E56090(spawnMgr, requests, …)` (pattern `4C 89 44 24 18 55 53 56 57 41 54 41 55 48 8D 6C 24 D1`), where `spawnMgr = *(world' + 0x328)` and `world'` comes from `0x142A735D0(graphOwner)`. Most likely a **server-side** path.
- `BClient:BenchmarkRecord_SpawnNPC` (client benchmark node, vtable `0x146308CD0`) should be a simpler client-side example; its Execute was not located (not slot 12/80).
- Agent creation: `0x140CB66D0` (pattern `4C 89 4C 24 20 4C 89 44 24 18 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 28`) allocates the 0x678-byte movement component (`0x14129A390`, vtable `0x145AE1430`) and stores it at `+0x388`; it is probably part of agent/entity setup and a way back to the agent constructor.

Next steps: decompile `0x140E56090` and `0x140DB5660` to get the request layout; find where the
server world's `+0x328` is created; find the benchmark node's Execute (check flow-node vtable slots
32/64/65 vs. the base); look for `BServer_` spawn functions called from it.

## Related addresses

| What | VA |
|---|---|
| `RClient_Module*` global | `0x149ADB058` |
| `RClient_Module` vtable | `0x1460E4798` |
| Module manager global | `0x149AC0A90` |
| Current-module global | `0x149AC0A88` |
| `RClient` constructor (0x2F0) | `0x1436A9A80` |
| World constructor (0x780), vtable `0x146211940` | `0x14385B910` |
| `LocalPlayerInfo` constructor (0x200) | `0x14349B730` |
| `Entity:Position` Execute | `0x142D308F0` |
| `Entity:Transform` Execute | `0x142D25A90` |
| `Entity:Direction` Execute | `0x142D300F0` |
| `RClient:RClient_LocalPlayerCameraTransform` Execute (camera = `0x1438DEC50(world)`, vfunc +0x30 → 4x4) | `0x143571B20` |
