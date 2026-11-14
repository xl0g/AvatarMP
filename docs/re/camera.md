# Active camera, view-projection, WorldToScreen (static analysis)

Same build and conventions as `player.md` (VA, image base `0x140000000`; patterns use `?` for
rel32/disp32; every pattern below is unique in the code section of **both** `afop.exe` and
`afop_dump.exe`; the two-hit pattern noted in §1 was rejected).

## 0. Summary

The client keeps one global **view object** at `0x149AD9910` (static storage, not a pointer). Each
frame a client task copies the active game camera (matrix, FOV, near/far) into it; a lazy getter
then builds view, projection and **view-projection** matrices from it. The game's own frustum test
(`RClient_LocalPlayerCameraPointInFrustum`) uses the matrix at `GetMatrices(&g_view) + 0xC0` with
absolute world positions, so that matrix is the world→clip transform we need.

## 1. Findings

| What | VA | Pattern | Confidence |
|---|---|---|---|
| `g_ClientView` (static object, ~0x8A8 bytes) | `0x149AD9910` | via `0x143686D50` below: `lea rcx,[rip+disp]` at fn+0x1E, disp at fn+0x21 | High |
| `View::GetMatrices(view)` → `float*` (= `view+0x3A0`) | `0x143073370` | `40 55 56 48 8D AC 24 88 FA` | High |
| Camera→view task `UpdateClientView(RClient_Module*)` | `0x143680CC0` | `48 8B C4 55 53 56 57 48 8D A8 D8` | High |
| Task thunk `mov rcx,[RClient_Module]; jmp 0x143680CC0` (registered as a task in `0x1434B3240`) | `0x1436FD080` | `48 8B 0D ? ? ? ? E9 ? ? ? ? CC CC CC CC 40 56` | High |
| Render pull: copy `g_ClientView` into a render view (`FUN(mod, dstView)`) | `0x1436811D0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 30` | Medium (role) |
| its caller, vtable method (vtables `0x146244930`, `0x1463E1760` point at it) | `0x14395E120` | `48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? BA` | Medium (role) |
| `World::GetActiveCamera(world)` = `*(*(world+0x418)+0x48)` | `0x1438DEC50` | `48 8B 89 18 04 00 00 E9 ? ? ? ? CC CC CC CC 48 8B 81 70` | High |
| Frustum planes from a 4x4 (Gribb–Hartmann on columns) | `0x143142A80` | `48 83 EC 38 F3 0F 10 6A 0C 0F` | High |
| `RClient_LocalPlayerCameraPointInFrustum` Execute | `0x143546060` | `40 55 56 41 56 41 57 48 81 EC C8` | High |
| `RClient_LocalPlayerCameraFov` Execute (camera vf +0x48) | `0x143571670` | `40 53 48 83 EC 30 48 8B 05 ? ? ? ? 48 8B DA 0F 29 74 24 20 0F 57 F6 48 85 C0 74 26` | High |
| `RClient_LocalPlayerCameraPosition` Execute (camera vf +0x30, row 3) | `0x1435716F0` | `40 53 48 81 EC 90 00 00 00 48 8B 05 ? ? ? ? 48 8B` | High |
| `RClient_LocalPlayerCameraTransform` Execute | `0x143571B20` | (see player.md) | High |
| Game's own crude world→screen helper (uses `GetMatrices(&g_ClientView)+0xC0`) | `0x143686D50` | `48 8B C4 48 89 58 08 48 89 70 10 57 48 81 EC A0 00 00 00 0F 29 70 E8 48 8B F1 0F 29 78 D8 48 8D` | High (matrix use) |

Resolve `g_ClientView`: `fn = scan(0x143686D50 pattern); g = fn + 0x25 + *(int32*)(fn + 0x21)`.
(`48 8D 0D ? ? ? ? E8 ? ? ? ? 48 8D 4C 24 20 48 8D 90 C0 00 00 00 E8` from the frustum node has 2
hits — both reference the same global, but prefer the unique one.)

### Evidence

- `RClient_LocalPlayerCameraPointInFrustum` (`0x143546060`): `m = GetMatrices(0x149AD9910)`;
  `planes = FUN_143142A80(m + 0xC0)`; tests `dot(p, plane.xyz) + plane.w < 0` for 6 planes where `p` =
  graph position + sector origin (`int16 * 1024.0`), i.e. **absolute world** coordinates.
- `FUN_143142A80` builds planes as `col3 ± col0`, `col3 ± col1`, `col3 − col2`, `col2` →
  **row-vector convention** (`clip = [x y z 1] · M`), D3D clip space with `0 ≤ z ≤ w`.
- `GetMatrices` (`0x143073370`): guarded by an atomic dirty flag at `view+0x270` (1 = dirty,
  2 = computing, 0 = clean; returns immediately when 0). It copies the camera descriptor at
  `view+0x00` to `view+0x280`, sets its aspect = viewport width/height, computes the projection
  (`0x14306C160`), copies the camera matrix to `view+0x3A0` and inverts it in place (affine
  transpose/negate path), stores the projection at `view+0x420`, then `view+0x460 = View × Proj`
  (rows of View times P), frustum planes at `view+0x720`. Returns `view+0x3A0`.
- `UpdateClientView` (`0x143680CC0`): `cam = World::GetActiveCamera(RClient->world)`; builds a camera
  descriptor from `cam` vf+0x30 (4x4, rows 0–2 normalised), vf+0x48 (FOV), vf+0x68/vf+0x78 (near,
  far), vf+0x110 (sector position), vf+0x98 + `0x14064FB20` (2D projection offset, probably TAA/DLSS
  jitter), then `FUN_143082440(&g_ClientView, desc)` copies it to `view+0x00` and `view+0x120` and
  sets the dirty flag.

### Layouts

Camera descriptor (0x120 bytes, at `view+0x00`; computed copy at `view+0x280`):

| Off | Type | Meaning |
|---|---|---|
| +0x00 | float[16] | camera→world matrix, row 0 = right, row 1 = up, row 2 = **forward**, row 3 = position (absolute world, y up) |
| +0x40 | float[16] | projection (filled by `0x14306C160`): `P00 = 1/tan(fov/2)`, `P11 = P00·aspect`, `P22 = a/(a−b)`, `P23 = 1`, `P32 = −a·b/(a−b)`, `P20/P21 += offset` (a=+0xF8, b=+0xFC) |
| +0xE0 | int | projection dirty flag |
| +0xE4 | float[3] + int16[3] | position split into local + sector (sector × 1024) |
| +0xF8, +0xFC | float | camera vf+0x68 and vf+0x78 (near/far, order unproven; if +0xF8 = near → reverse-Z) |
| +0x100 | float | **horizontal FOV, radians** (the 0x732 branch converts degrees with ×0.0174533) |
| +0x104 | float | aspect = width/height (set by `GetMatrices` from the viewport) |
| +0x108 | float[2] | projection offset (jitter) |
| +0x11C | byte | orthographic flag |

View object (`g_ClientView = 0x149AD9910`):

| Off | Meaning |
|---|---|
| +0x000 | main camera descriptor (written by the task) |
| +0x120 | secondary descriptor (same, or a culling/LOD variant) |
| +0x240 | int written from camera vf+0x58 (unknown) |
| +0x244..+0x250 | int rect (candidate: full output rect) |
| +0x254..+0x260 | int rect x0,y0,x1,y1 = viewport used for aspect (candidate: render resolution) |
| +0x270 | atomic dirty flag (see above) |
| **+0x3A0** | View (world→view), 4x4 row-major/row-vector — `GetMatrices` return value |
| +0x3E0 | View of the secondary descriptor |
| +0x420 | Projection |
| **+0x460** | **ViewProj = View × Proj (world→clip)** — `GetMatrices(...) + 0xC0` |
| +0x620/+0x6A0/+0x6E0 | copies of ViewProj / View / Proj made at the end of `GetMatrices` |
| +0x720 | 6 frustum planes (float4 each) |

Active camera object: `cam = *(*(world + 0x418) + 0x48)` (`world` = `RClient+0x28` as in player.md;
`*(world+0x418)+0x40` is another camera, used by the audio listener). Virtuals: +0x30 → `float*`
4x4 world matrix (row 3 = position), +0x48 → FOV (radians, horizontal), +0x68/+0x78 → near/far,
+0x98 → float2 screen offset, +0x110 → sector position.

## 2. Matrix conventions (answers)

- Row-major storage, **row-vector** math: `clip_j = x·M[0][j] + y·M[1][j] + z·M[2][j] + M[3][j]`.
- It is `View × Proj` (world→view first).
- **Absolute world** coordinates, not camera-relative (the game feeds absolute positions to the
  planes built from it; float precision at ~7000 units is fine). The sector split exists only in
  the descriptor (+0xE4) for shaders.
- `clip.w` = view-space depth along the camera forward (P23 = 1). Depth range is D3D `[0, w]`;
  reverse-Z is likely but unproven — not needed for x/y.
- NDC y is up (`P11 > 0`); the game's own helper maps `y_screen = 0.5 − 0.5·ndc.y`.
- Includes the per-frame projection offset (jitter, subpixel) — harmless for nametags.

## 3. Threading

- `g_ClientView` is the **game-side** copy, rewritten each frame by the task `0x1436FD080 →
  0x143680CC0` (runs from the engine task graph, thread not proven). The renderer takes its own copy
  through `0x14395E120 → 0x1436811D0` (copies `g_ClientView+0x00/+0x120` into the render view and
  marks it dirty). That render copy is the one matching the frame being built, but its owner was not
  traced.
- `GetMatrices` is thread-aware for the compute step (atomic flag), but the writer (`FUN_143082440`)
  copies 0x120 bytes without a lock, so a read from the Present thread can tear for one frame and
  may be one frame ahead of what is presented.
- Recommended: snapshot on the game side (below). A 1-frame mismatch is invisible for nametags.

## 4. Head position

Not resolved. Leads: `Agent:RClient_EntityNodeBonePosition` (descriptor in .bss `0x149B04F90`, set
up at `0x1437D5448`), `BT:GetHeadPosition` (ref `0x140D3867F`). The game itself uses
`entity+0x94 + (0, 2.5, 0)` as the listener fallback in `0x1436811D0` (constant `2.5` at
`0x1457DBFC8`). Use a fixed offset: ~2.5 m for the label anchor on humans, ~3.2 m above a Na'vi's
feet (`ent+0x94` is the feet/root position).

## 5. Recommended approach

1. Resolve `GetMatrices = 0x143073370`, `g_ClientView = 0x149AD9910` and `UpdateClientView =
   0x143680CC0` by pattern.
2. MinHook `UpdateClientView`. Detour: call the original, then
   `const float* m = GetMatrices(g_ClientView) + 0x30; /* +0xC0 bytes */`, copy the 16 floats into a
   mod-owned seqlock/double buffer (plus a frame counter). Do this only when
   `GetLocalPlayerEntity()` is non-null.
   (Fallback without a hook: on the Present thread read `g_ClientView+0x460` directly if
   `*(int*)(g_ClientView+0x270) == 0`, else skip the frame — no call into the game.)
3. On the Present thread, per player:

```cpp
// M: float[16] snapshot, row-major, world->clip, row-vector
bool WorldToScreen(const float M[16], float x, float y, float z, float W, float H, float& sx, float& sy) {
    float cx = x*M[0] + y*M[4] + z*M[8]  + M[12];
    float cy = x*M[1] + y*M[5] + z*M[9]  + M[13];
    float cw = x*M[3] + y*M[7] + z*M[11] + M[15];
    if (cw < 0.1f) return false;            // behind the camera / too close
    float nx = cx / cw, ny = cy / cw;       // NDC [-1, 1], y up
    sx = (nx * 0.5f + 0.5f) * W;            // W, H = back-buffer (ImGui DisplaySize)
    sy = (0.5f - ny * 0.5f) * H;
    return nx > -1.2f && nx < 1.2f && ny > -1.2f && ny < 1.2f;
}
// head anchor: (pos.x, pos.y + 2.5f..3.2f, pos.z), pos = ent+0x94; scale label by 1/cw
```

If the game renders into a sub-rect (letterbox), map NDC into the rect at `g_ClientView+0x254`
(x0,y0,x1,y1) scaled to the back buffer; with DLSS the NDC mapping stays the same.

## 6. In-game checks

1. Print `g_ClientView+0x460` (16 floats) and `*(int*)(g_ClientView+0x270)`: non-zero matrix in game,
   the flag mostly 0 when read after the hook.
2. Project the local player (`ent+0x94` + 1.5 up): in third person it must land near the screen
   centre, lower half; `cw` ≈ camera distance (a few metres). Rotate the camera: the point stays on
   the character.
3. Camera position: `cam vf+0x30` row 3 must be a few metres from `ent+0x94`; it must equal
   `-(T · R^T)` of the View at `+0x3A0`.
4. FOV: `cam vf+0x48` ≈ 1.2–1.8 rad; `Proj[0][0]` (`+0x420`) = `1/tan(fov/2)`; `Proj[1][1]/Proj[0][0]`
   = width/height of the viewport. Read `Proj[2][2]`, `Proj[3][2]` to settle reverse-Z
   (reverse-Z ⇔ point at near maps to z/w = 1).
5. Log `GetCurrentThreadId()` in the `UpdateClientView` detour to learn which thread runs it.
