# Third-person camera for "play as human" (static analysis)

Same build and conventions as `camera.md` / `player.md` (`afop.exe`, image base `0x140000000`, VAs equal
in `afop.exe` and `afop_dump.exe`). **[code]** = read in disassembly, **[inferred]** = deduced.
Every pattern below was checked to have exactly one hit in `.xpdata` of **both** `afop.exe` and
`afop_dump.exe` (`?` = masked rel32/disp32). Nothing here was run in game.

## 0. Summary

- The gameplay third-person camera is one object of class `TPCamera` (camera type 5, 0x380 bytes,
  vtable `0x1463EB548`). Each frame it builds the camera from **the controlled entity's transform**
  (not a bone) plus four per-camera values that it copies from the active **camera preset**:
  `cam+0x170` distance, `cam+0x174` anchor offset (x = shoulder, y = height, z = forward),
  `cam+0x180` collision "safe point" (stand/crouch). **[code]**
- Presets (walk, sprint, zoom/ADS, crouch, mounts…) live in a preset database and are pushed on a
  per-player stack; the camera copies the top preset's values when its dirty flag `cam+0x346` is set.
  Defaults when the stack is empty come from the global "ThirdPersonCameraSettings" constant data.
- **No adaptation to character type** for the TP camera: the only character-type test in camera
  code is `type == 2 (Moth)` which switches to the **Drone** camera (type 30) with
  `myMothThirdPersonCameraSettings` — Moth is a small flying "drone" body, not a small Na'vi.
  SolekYoung (4) is never tested. **[code]** So "switch to a smaller character type's camera" does
  not exist.
- **Cheapest lever: overwrite `cam+0x170/+0x174..+0x17C/+0x180..+0x188` on the live TP camera every
  frame**, right before the camera computes (MinHook `0x14401C530`), scaling the values the game
  put there. That covers exploration, sprint, crouch and ADS, because all of them only change
  these fields through presets; collision keeps working because the safe point moves too.

## 1. Objects and fields

### 1.1 Finding the TP camera [code]

```
camSys = *(world + 0x418)                // world = RClient+0x28 (player.md)
cam    = *(camSys + 0x40)                 // current logical camera (SetCamera stores it here)
out    = *(camSys + 0x48)                 // output/blended camera = camera.md GetActiveCamera
is TP camera: *(u64*)cam == 0x1463EB548  &&  *(u32*)(cam + 0x0C) == 5
```

A new camera object is allocated on every camera switch (`0x1441A6280` jump table, type 5 →
`new 0x380; TPCamera::ctor 0x143EC5C40`), so re-read `camSys+0x40` every frame; never cache `cam`.

Base camera (`0x1441659B0`): `+0x08` refcount, `+0x0C` camera type, `+0x10` `LocalPlayerInfo*`,
`+0x20` 4x4 world matrix (vf+0x30 returns `cam+0x20`), `+0xA8` FOV rad (vf+0x48 / vf+0x50 set),
`+0xAC/+0xB0/+0xB4` vf+0x58..+0x80 (near/far/…).

Camera type enum (string `0x1461916F0`): `0 None, 1 Free, 2 Locked, 3 LockedWithPlayer, 4 FirstPerson,
5 ThirdPerson, 6 SimpleThirdPerson, 7 Flying, 8 Riding, … 11 Sequence, 12 Dead, … 28 Photomode,
30 Drone, 31 Petting, …`.

### 1.2 TPCamera layout (fields used for the human) [code]

| Off | Type | Meaning | Written by | Read by |
|---|---|---|---|---|
| +0x0C0 | float | shoulder side sign (+1 / −1; flipped when `+0x345` is set) | Update | anchor, safe point |
| +0x130..+0x168 | 4 × 16-byte UID | current preset / modifier ids (stack top) | refresh | change detection |
| **+0x170** | float | **camera distance** (preset `myCameraDistance` + distance modifiers) | refresh `0x1441F7680` | compute `0x143F169C0` (+ aim/collision helpers) |
| **+0x174** | float[3] | **anchor offset**: x = shoulder (× `+0xC0`), **y = height along entity up**, z = along yaw | refresh `0x1441F7350` | anchor `0x143F14E70` |
| **+0x180** | float[3] | **collision safe point** offset (same x/y/z meaning), stand or crouch | refresh `0x1441F7240` | safe point `0x143F151A0` |
| +0x190 | ptr | optional per-camera settings override (`SetCamera(..., settings)` → vf+0x120): `+0x10` FoV, `+0x14` distance, `+0x18` vec3 anchor offset | `0x143FFFA10` | lerped in by weight `+0x19C` |
| +0x19C | float | weight of the override above | | |
| +0x300..+0x33F | 4 × float4 | **entity transform** copied each frame: rows from `ent+0x40/+0x50/+0x60`, translation `ent+0x80` | `0x144016040` | anchor, safe point |
| +0x340 | int | bone/attachment index, −1 = follow root (default from ctor) | | `0x144016319` |
| +0x344 | u8 | "use spring/smoother" flag | | |
| +0x345 | u8 | request shoulder swap | | Update |
| **+0x346** | u8 | **preset dirty: re-read +0x130..+0x188 from the preset stack** | `0x143F1ADD0` etc. | Update `0x144010D91` |
| +0x348 | int16[3] | entity sector (`ent+0x8C`) | | |
| +0x350 | float[3] | sector origin = sector × 1024 (not an offset you can use) | | |

### 1.3 Per-frame order in `TPCamera::Update` (vf+0x18, `0x144010BB0`) [code]

1. `0x144016040(cam, ent, …)`: copy entity transform → `+0x300..+0x33F`, sector → `+0x348/+0x350`
   (bone path only when `+0x340 != -1` and global `0x148E28ACD`).
2. `0x14401A450`, `0x143F1ADD0` (state; may set `+0x346`).
3. **`0x14401C530(cam, ent)` → `ComputeDesired 0x143F169C0`**: uses `+0x170/+0x174/+0x180` (see §2).
   Result goes through the smoother at `cam+0x230` into the target matrices `+0x260/+0x2A0`.
4. If `+0x345`: flip `+0xC0`. If `+0x346`: **refresh** `+0x130..+0x188` from the preset stack.
5. `0x144015790` blend, then `cam+0x20..0x5F` = `+0x2A0` rotation + (`+0x2D0` + sector origin).
6. FOV: `fov = Data(0x143DFF040)+0x24`, lerped with `settings+0x10` by `+0x19C`; vf+0x50; plus
   `camSys` FOV modifier (`0x144189670`), clamp ≤ 2.7925 rad.

So values refreshed in step 4 are used by the compute of the **next** frame; anything written to
`+0x170..+0x188` before step 3 is used for the current frame.

## 2. How the camera position is built [code]

`ComputeDesired(cam, out, agent, rot)` `0x143F169C0`:

```
P   = cam+0x330 (entity position), U = cam+0x310 (entity row 1 = up, includes entity scale)
yaw = from the look rotation; side = cam+0xC0
anchor  = P + U * a.y + right(yaw) * (a.x * side) + fwd(yaw) * a.z      // 0x143F14E70, a = cam+0x174 (lerped with override)
safePt  = P + U * s.y + right(yaw) * (s.x * side) + fwd(yaw) * s.z      // 0x143F151A0, s = cam+0x180
dist    = cam+0x170 (lerped with override +0x14), × pitch curve (0x1441F6F00, "myPitchCameraDistanceCurve")
desired = anchor − viewForward * dist
dist'   = collision sweep from safePt (0x143F15CA0 / 0x143F14170), min(dist', dist)
```

- The camera follows the **controlled entity root** (`GetControlledEntity(LocalPlayerInfo)`,
  feet), not a bone, unless `+0x340` is set. So it follows the hidden Na'vi wherever it stands;
  lowering `a.y` works with the Na'vi hidden. **[code]**
- Height is along the entity's row 1, which carries the entity scale: scaling the Na'vi entity would
  also scale the camera height **[inferred]**, but we keep the Na'vi at scale 1.
- Note: this reads the translation at `ent+0x80` (+ `int16[3]` sector at `ent+0x8C`, × 1024), not
  `ent+0x94`; they should describe the same point **[inferred]** — check in game.

## 3. Where the values come from (presets) [code]

Refresh helpers (all start with `GetLocalPlayerEntity()`):

```
stack = *(ent->vf+0x108() + 0x420)           // array {u8* data; u32 count}, entries 0xA8 bytes
top   = stack.data + (count-1)*0xA8          // +0x00 preset UID(16), +0x10/+0x20 modifier UIDs
preset = 0x1428E9680(*(0x1409490D0()) + 0x558, top)      // preset DB lookup, may be null
D     = *(root + 0x790), root = *(u64*)0x1498ADBB8 (0x1498ADBC0 when TLS byte +0x3E0 == 3)
```

| Camera field | Getter | Value |
|---|---|---|
| `+0x170` distance | `0x1441F7680` | `preset+0x90` or `D+0x68`, then each modifier (`DB+0x568`, `0x1428E95A0`) via `0x1428DBDF0` |
| `+0x174` anchor | `0x1441F7350` | `preset+0x30` or `D+0x08`, then modifiers via `0x1428DBD30` |
| `+0x180` safe point | `0x1441F7240` | `D+0x104` if `*(*(ent+0x1A8)+0xF8) == 0` (stand) else `D+0x110` (crouch) |

Preset object (loader `0x142953C50`): `+0x30` = `UnmountedThirdPersonCameraPresetData`
(reflected; fields `myAnchorOffset` +0x00 vec3, `myDynamicAnchorSettings` +0x10, `myCameraDistance`
+0x60, `myFoV` +0x64), `+0xA8/+0xAC` look pitch range (rad), `+0xB8` `TPCameraPresetType`
(`Invalid, Default, FlyingMount, GroundMount, Zoom, ThirdPersonDefault, ThirdPersonZoom,
MaximusMHSZoom`, string `0x145F69280`). `D` (= "myThirdPersonCameraSettings" constant data,
loader `0x143CAC100`): `+0x08` default preset data (same type), `+0x70` start on right shoulder,
`+0xE0..+0xF0` min/max distances, `+0xF8` collision settings (`+0x104`/`+0x110` = its
`myCameraSafePointData`), `+0x2C0` `myMinCameraDistanceLimit`.

ADS/aiming is the `Zoom`/`ThirdPersonZoom` preset pushed on the same stack within the same TP
camera (there is no "aim" camera type) **[inferred from enums + refresh path]**, so the same field
override covers it.

Other camera settings (not used by the TP gameplay camera's position): the 0x288-byte
look-control settings (`ThirdPersonCameraSettings`, vtable `0x1461B6CA0`, loader `0x1437A77F0`:
`+0x10` FoV rad, `+0x14` `myDistance`, `+0x90` `myPivot` vec3, pitch limits…) are used for the UI
presets and as the `Drone`/`SimpleThirdPerson`/`Downed` camera settings via the camera manager
`*(constantData+0x670)` (`0x1437AA850`: `+0x188` Debug, `+0x198` Moth, `+0x1A8` Downed, `+0x1B8`
Emotes, `+0x1C8` Animated; resolved by `0x1440CF2C0`).

## 4. Addresses and patterns

| What | VA | Pattern (unique, both exes) |
|---|---|---|
| `TPCamera::Update` (vf+0x18) | `0x144010BB0` | `40 55 56 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 48 8B F9` |
| **TP compute driver `(cam, ent)`** — hook point | `0x14401C530` | `48 8B C4 48 89 58 10 48 89 78 20 55 48 8D 68 88` |
| `ComputeDesired(cam, out, agent, rot)` | `0x143F169C0` | `48 8B C4 48 89 58 18 48 89 70 20 55 57 41 54 41 56 41 57 48 8D 68 A8 48 81 EC 30 01 00 00 0F` |
| `ComputeAnchor(cam, float3* out, rot)` | `0x143F14E70` | `48 8B C4 48 89 58 08 57 48 81 EC C0 00 00 00 F3 0F 10 A1` |
| `ComputeSafePoint(cam, float3* out, rot, side)` | `0x143F151A0` | `48 89 5C 24 08 48 89 74 24 10 57 48 81 EC C0 00 00 00 48 8B F1 44` |
| copy entity transform to camera | `0x144016040` | `48 8B C4 55 53 56 57 41 56 48 8D 68 C8 48 81 EC 10 01 00 00 F3` |
| refresh: distance getter | `0x1441F7680` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 0F 29 74 24 20 E8` |
| refresh: anchor-offset getter | `0x1441F7350` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B F9 E8 ? ? ? ? 44` |
| refresh: safe-point getter | `0x1441F7240` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B D9 E8 ? ? ? ? 44` |
| `TPCamera::ctor` (vtable at +0x27 `lea rax,[rip+disp]`) | `0x143EC5C40` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 4C 8D` |
| `TPCamera` activate (vf+0x128, also refreshes) | `0x143FB09F0` | `40 55 53 57 48 8D 6C 24 E0 48 81 EC 20 01 00 00 48 8B D9` |
| `TPCamera::SetSettings` (vf+0x120 → `+0x190`) | `0x143FFFA10` | `48 8B C1 48 85 D2 74 20 48 8B` |
| `CameraSystem::SetCamera(sys, &type, b, b, b, settings, &blend)` | `0x144260530` | `48 89 5C 24 08 48 89 6C 24 18 56 57 41 56 48 83 EC 40 48 8B 9C` |
| `CameraSystem::CreateCamera(sys, &type, …)` (type switch, Moth → Drone) | `0x1441A6280` | `44 88 44 24 18 55 53 56 57 41 54 41 55 48` |
| Drone camera enter (Moth/Debug settings choice at +0x3D) | `0x1440F2A90` | `48 89 5C 24 10 48 89 74 24 20 55 57 41 54 41 56 41 57 48 8D AC 24 70` |
| look-control settings loader (`myPivot`…) | `0x1437A77F0` | `48 89 5C 24 18 55 56 57 48 8D AC 24 70 FC` |
| camera manager constant data loader | `0x1437AA850` | `48 89 4C 24 08 55 53 48 8D AC 24 88` |

TP camera vtable `0x1463EB548` (39 slots; resolve it from the ctor: `lea rax,[rip+disp]` at
`ctor+0x27`, disp at `ctor+0x2A`, target = `ctor+0x2E+disp`).

## 5. Levers compared

1. **Per-frame field override on the live TP camera (recommended).** Hook `0x14401C530` (runs right
   before the compute every frame; `rcx` = camera). Scale what the game put in `+0x170/+0x174/+0x180`.
   Covers every preset (walk, sprint, crouch, ADS, modifiers) with no table walking; restore by
   writing the cached originals and setting `+0x346 = 1`. Collision stays consistent.
2. Patch the data: every preset object's `+0x30` anchor / `+0x90` distance in the preset DB
   (`*(0x1409490D0())+0x558`, hash map, not walked here) plus `D+0x08/+0x68/+0x104/+0x110`, then
   `cam+0x346 = 1`. Global, restorable, but needs the DB layout; more work, same result.
3. Post-hooks on `ComputeAnchor` / `ComputeSafePoint` (`out->y -= dy`) — fine for height but distance
   is read inline in `ComputeDesired` from `+0x170`, so it still needs the field write.
4. Character type switch: rejected (no SolekYoung camera; Moth = Drone camera).
5. Adding an offset to the final matrix (`cam+0x20` row 3) after Update: works visually but breaks
   collision, the aim ray origin and the view smoother. Avoid.

## 6. First experiment

Main thread, MinHook `0x14401C530` (pattern above), signature `void(__fastcall*)(void* cam, void* ent)`:

```cpp
struct TpCamOverride { float dist, anchor[3], safe[3]; };
static TpCamOverride gOrig{}, gLast{};  static void* gCam = nullptr;

void __fastcall Hook_TpCompute(uint8_t* cam, void* ent) {
    if (gHumanMode && *(uintptr_t*)cam == kTpCamVtbl /*0x1463EB548*/ ) {
        float* f = (float*)(cam + 0x170);              // [0]=dist [1..3]=anchor [4..6]=safe (0x180)
        float* s = (float*)(cam + 0x180);
        // (re)cache originals when the camera changed or the game refreshed the preset values
        if (cam != gCam || f[0] != gLast.dist || f[2] != gLast.anchor[1] || s[1] != gLast.safe[1]) {
            gCam = cam; gOrig.dist = f[0]; memcpy(gOrig.anchor, f + 1, 12); memcpy(gOrig.safe, s, 12);
            Log("tpcam %p dist %.2f anchor %.2f %.2f %.2f safe %.2f %.2f %.2f", cam, f[0], f[1], f[2], f[3], s[0], s[1], s[2]);
        }
        f[0] = gOrig.dist      * kDist;      // 0.70
        f[1] = gOrig.anchor[0] * kShoulder;  // 0.75
        f[2] = gOrig.anchor[1] * kHeight;    // 0.60  (or anchor.y - 1.1)
        f[3] = gOrig.anchor[2];
        s[0] = gOrig.safe[0] * kShoulder;  s[1] = gOrig.safe[1] * kHeight;  s[2] = gOrig.safe[2];
        gLast.dist = f[0]; memcpy(gLast.anchor, f + 1, 12); memcpy(gLast.safe, s, 12);
    }
    orig_TpCompute(cam, ent);
}
// turning human mode off: write gOrig back into the live camera (if still *(camSys+0x40)) and
// set *(uint8_t*)(cam + 0x346) = 1 so the next Update re-reads the presets.
```

Values to try: height × 0.60 (1.8 m / 3 m), distance × 0.70, shoulder × 0.75; then tune by eye.
Steps: (1) log only, no writes: walk, sprint, crouch, aim bow, aim gun, mount — confirm the log
lines change per state (expect anchor.y ≈ 2.5–3 m, distance ≈ 2–4 m for the Na'vi; unknown
statically); (2) enable the scales; check the human's head sits like the Na'vi's did, ADS crosshair
still lands on the reticle target (the aim ray starts from the camera, so it should), and the
camera does not clip into walls (safe point lowered too); (3) toggle off: camera returns.

If the hook turns out to run on a worker thread, it is still safe: it only touches the camera it is
given. If `0x14401C530` is ever called for a non-TP camera the vtable check skips it.

Open: actual default values (runtime data), whether `GroundMount` riding uses this camera (Riding is
type 8, a different class — not covered), FoV is left alone (lives in player data
`0x143DFF040()+0x24` and the preset `myFoV`).
