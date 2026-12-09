# Human-sized capsule and traversal for the local player (static analysis)

Addresses are of the **current build** (`kGameVersion 6afc9cd7`, `_external/re/new/afop_dump.exe`), ported
from the Ghidra project (older build, `_external/re/afop_dump.exe`) with `tools/re/port.py`; the old
address is given in brackets where it differs. **[code]** = read in decompiled/disassembled code,
**[inferred]** = deduced. Nothing here was run in game. Note: `remote_collision.md` uses old-build
addresses, and its "`0x143430710(pc, 0)` (disable?)" is in fact `PhysChar::SetShapeIndex(pc, 0)` (§2).

## 1. Where the capsule comes from

### 1.1 Settings (one data object for the player, no per-race variant) [code]

Reflection loader `0x142919F60` [`0x142919F40`] (base part of the player controller settings; derived loader
`0x14421F1C0` adds camera fields such as `myStandCameraHeight`). Field order: read value, then store.

| Offset | Field |
|---|---|
| `+0xC8` / `+0xCC` | `myFlySpeed` / `myFlySprintSpeed` |
| **`+0xD0`** | **`myStandHeight`** (on foot) |
| **`+0xD4`** | **`myCrouchHeight`** (on foot) |
| **`+0xD8`** | **`myCharacterRadius`** (on foot) |
| `+0xDC` .. `+0xF0` | `myMaxLinearVelocity`, `myPlayerGravity`, `myPlayerAirFrictionCoefficient`, `myPlayerAirMaxLinearAcceleration`, `myAirFrictionStartedFallingSpeed`, `myMaxFallingVerticalSpeed` |
| `+0xF8` .. `+0x110` | sub-node `myControllerRidingSettings`: StandHeight, CrouchHeight, CharacterRadius, CharacterMass, PencilHeight, Gravity, `myCharacterShapeType` (0 `Capsule`, 1 `Pencil`) |
| `+0x118` / `+0x120` | `myCharacterControllerExtraShapes` (array, count) — Sphere/Box extra shapes, used by the riding controller |
| `+0x1F4` | `myHumanInteriorSprintSpeedMultiplier` |
| `+0x7E8` | unnamed (not in this loader) — "pad" subtracted from the on-foot dims, also passed to the proxy cinfo `+0xD8` [code], probably a skin/keep distance [inferred] |

No "human" variant exists: the player is always the Na'vi, and human NPCs have no character proxy
(remote_collision.md §2). NPC configs (loader `0x141DB3360` [`0x141DB3340`]) carry their own AI dims:
`myCollisionDetectionCapsule` `cfg+0xF1C` segment start (vec3), `+0xF28` segment end, `+0xF34` radius,
`myAgentHeight` `cfg+0x9FC` [code]. A human NPC's config (`*(agent+0x690)` path, play_as_human.md) is
the only in-game source of "human" numbers [inferred]. Values were not read (runtime data).

### 1.2 Creation [code]

- On-foot controllers: vtables `0x1462A04F0` and `0x146488348` (slot 2 = update `0x144271660`
  [`0x144271680`]); riding controller vtable `0x146300BB0`. `cfg = (*(ctl+0x10))->vf[+0x20]()`
  (thunk `0x143DF1B20`).
- On-foot Init (vtable `0x1462A04F0` slot 1, `0x143AE1C10`, protected stub): calls slot 4 `Create(ctl,
  radius = cfg+0xD8 - pad, standH = cfg+0xD0 - 2*pad, crouchH = cfg+0xD4 - 2*pad, mass = 100)`, `pad = cfg+0x7E8`.
- `Create` = `0x1441FB660` [`0x1441FB680`] (riding: `0x143C94790`, Init `0x143C9E1E0`): fills a 0xE8 cinfo
  (`+0x8C` radius, `+0x90` stand height, `+0x94` crouch height, `+0x98` pencil param (0.32 on foot),
  `+0xB0` layer 0x1D, `+0xC0` shape type (0 on foot), `+0xD8`/`+0xDC` `cfg+0x7E8`/`+0x7EC`), takes the world
  lock (`0x14329EFD0(L,1)`, `L = 0x141D1AFC0(*(ctl+0x40)) + 0x530`), `pc = PhysChar::ctor(new 0x370, cinfo)`
  `0x1433D7830`, `SetPosition`, stores `pc` at `*(ctl+0x28)+0xA8` (`0x1441FB9B4`), then `PhysComp::SetHasProxy` `0x143DC1540` (`+0xCC = 1`).

**Pointer chain (corrected 2026-12-09, current build):** `ctl+0x28` is a PhysComp, the object
`EnablePhantoms` `0x143DC1410` takes [code]. The game reaches an agent's PhysComp as
`PhysComp = *(*(agent+0x1A8)+0x40)` (getters `0x14377A380` = `+0x1A8`, `0x143DEDD90` = `+0x40`, used by the
EnablePhantom node `0x1441D23EF`) [code]; that it is the same object as `ctl+0x28` is [inferred, strong]. So **`pc = *(*(*(agent+0x1A8)+0x40)+0xA8)`**, vtable RVA `0x60DBB48`
(ctor `0x1433D787C` writes it; unchanged from the old build). `*(agent+0x230)` is NOT this object: live its
`+0xA8` holds `0x0000000800000006` (the remote_collision.md §2.1 identification was [inferred] and is wrong).

### 1.3 PhysChar shape set (runtime layout) [code]

`set = pc + 0x90` (its `+0x00` points back to `pc`). The ctor adds the stand shape (index 0) and the crouch
shape (index 1) with `ShapeSet::AddCapsule(set, _, height, radius, x)` `0x1433E98D0`, and a pencil-type
shape whose index it keeps at `pc+0x360`.

| `pc+` | |
|---|---|
| `+0x98` | entries (stride 0x38), `+0xA0` u32 count |
| `+0x120` | ref to the shape currently on the proxy |
| **`+0x198`** | u32 current entry index (0 stand, 1 crouch) |
| `+0x19C` | shape type given to new entries (`cinfo+0xC0`) |
| `+0x2B8` | `hknpCharacterProxy` |

Entry (0x38): `+0x00` ShapeRef* (refcounted at `+0x08`, `hknpShape*` at `+0x20`; capsule ref vtable
`0x1460DB658`), `+0x08` extra-shape refs `{ptr, u32 n, u32 cap}`, `+0x18` compound ShapeRef* (only with
extra shapes), **`+0x20` f32 full height**, **`+0x24` f32 radius**, `+0x28` f32, `+0x2C` f32 (pencil param),
`+0x30` i32 type (0 capsule, 1 pencil).

- Shape build `0x1433FCDA0(entry)`: type 0 → `MakeCapsule(height, radius)` `0x1433FAB00`: segment
  `±(height*0.5 - radius)` on Y, `hknpCapsuleShape` create `0x144ABD8B0(a, b, radius)`. So `height` is the full
  capsule height, centred on the proxy position.
- `PhysChar::SetPosition` `0x143436280` puts the proxy centre at `feet + entry[+0x198].height*0.5`;
  `GetPosition` (vtable slot 3) reads the same entry. Both follow the **current** entry every call.

## 2. Changing the shape at runtime [code]

- `ShapeSet::AddShape(set, desc)` `0x1433EA7B0`: returns the index of an entry with the same
  type/height/radius/`+0x2C`, else appends one (array may reallocate) and builds its shape.
  Only called at creation by the game.
- `PhysChar::SetShapeIndex(pc, idx)` `0x1434306F0` (`add rcx,0x90; jmp`) → `ShapeSet::SetIndex`
  `0x1507190D0` [`0x150AD1680`]: no-op if equal; else sets `set+0x108` (= `pc+0x198`) and calls
  `ShapeSet::Apply(set)` `0x14341E050` → `0x1506DC3B0`, which computes the new shape's support, **shifts the
  proxy position Y so the feet stay put**, calls `hknpCharacterProxy::setShape(proxy, hknpShape*)`
  `0x143453940` and updates `pc+0x120`.
- The on-foot update `0x144271660` re-imposes the stance every frame: stance `*( *(ctl+0x10) + 0xF8)` (0..5)
  maps to index 0 or 1; if `pc+0x198` differs it calls `SetShapeIndex(pc, 0|1)` (`0x144271CE3`). So a
  third entry selected by us would be reset next frame; **the entries 0/1 themselves must change**.

## 3. Traversal thresholds

- Not tied to the capsule [inferred: none of the loaders below reads the controller settings, and they use
  their own fixed numbers/curves]; not per race (the player has one set).
- Traversal settings, loader `0x143FCC700` [`0x143FCC720`] [code]: `+0xA40` `myMaxHeightToCancelTraversal`,
  **`+0xC78` `myCrouchMaxAttachHeight`** (the only scalar max attach height), `+0xC7C..+0xC84` abort angles,
  `+0x2408` look-ahead time, `+0x2414` `mySteppingTriggerLimitUpTraversal`, `+0x2418/+0x241C` step
  slope limits, scoring profiles Kong `+0x1058` / Catch `+0x12D8` / Climb `+0x1558` (curves
  `myExpectedHeightAtBlockTSCurve`, `myPathHeightCurve`, `myDistanceToGroundCurve`…, loader `0x143FBE3F0`
  [`0x143FBE410`]), mantle data Kong `+0x17D8` / Catch `+0x1BE8` / Climb `+0x1FF8` (loader `0x143FBE370` [`0x143FBE390`]),
  `+0x2580..` jump/swim limits. Heights live mostly in 0x50-byte curve objects (loader `0x1431CB470` [`0x1431CB450`]).
- `myTraversalSettingsData` (loader `0x14E9535E0` [`0x14EDC1030`], protected) [code]: `+0x10`
  `myVerticalAttachDistanceCurveGround`, `+0x60` horizontal ground, **`+0xB0`
  `myVerticalAttachDistanceCurveGroundHumanInterior`**, `+0x100` horizontal human interior, `+0x150/+0x1A0`
  swimming, `+0x1F0/+0x240` high, `+0x290/+0x294` `myFromSwimTraversalHeight{Regular,Jumping}`,
  `+0x298` `myTargetMaxAttachSlope`.
- **Human-interior mode** (the game's own reduced profile for the Na'vi in human buildings): a volume
  modifier `VolumeModifier_HumanInteriorTraversal` (vtable `0x1463FD2E8`, registers callbacks in
  `0x143FCA590`) does on enter `0x143FC9810` / exit `0x143FCB800`:
  `++/-- *(int*)(*(*(agent+0x1A8)+0x70) + 0x40)` [code]. A reader `0x1428CC43A` uses the counter (`> 0`) to
  pick `cfg+0x1F4` HumanInteriorSprintSpeedMultiplier [code]. That the traversal code picks the
  `...HumanInterior` attach curves on the same counter is **[inferred]** (the curve reader is in protected
  code, not found); the anim names `ClimbIndoor`, `VaultIndoor`, `ClimbSprintIndoor` support it.
- Instances of the traversal settings objects were not located (runtime data).

## 4. Plan: human dimensions on, and back

Main thread, before `UpdateLocalAgentController` steps the proxy (coop.md frame order); hold the world lock
if the owner `L` is known (§1.2), else try without (as remote_collision.md §4).

```cpp
uint8_t* pc  = *(uint8_t**)(*(uint8_t**)(*(uint8_t**)(lp + 0x1A8) + 0x40) + 0xA8);   // check *(void**)pc == base+0x60DBB48
uint8_t* set = pc + 0x90;
auto E = [&](uint32_t i){ return *(uint8_t**)(pc + 0x98) + i * 0x38; };
// on: once
//  1. save Na'vi h/r of E(0), E(1) (expect E(i)+0x10 == 0: no extra shapes; else abort)
//  2. add two human entries with the same type/+0x2C as E(0):
//     AddCapsule(set, 0, hStand, r, *(float*)(E(0)+0x2C))  0x1433E98D0 (xmm2 h, xmm3 r, stack x)
//     AddCapsule(set, 0, hCrouch, r, ...)  -> indices = count-2, count-1 (or search by h/r: dedup)
//  3. swap the 0x38-byte records E(0)<->E(hs), E(1)<->E(hc)   (raw swap keeps refcounts balanced)
//  4. ShapeSet::Apply(set)  0x14341E050  -> proxy gets the human shape, feet kept
// off: swap the same records back, Apply(set) again (keep the human entries for the next switch).
```

- Sizes: the stored values are already shrunk by `pad` (`h = H - 2*pad`, `r = R - pad`). Without the
  settings pointer, scale from the live Na'vi entry: `h_human = h_navi * 1.8/2.7` [inferred], radius ~0.75x,
  crouch the same ratio; or take a human NPC's `cfg+0xF28/+0xF34` / `+0x9FC` live.
- Traversal: increment the human-interior counter once on switch-on, decrement on switch-off
  (never leave it below the game's own count). Expected: human-interior attach curves and sprint
  multiplier [first code, rest inferred]. For a hard cap, the remaining scalar is `myCrouchMaxAttachHeight`
  (`+0xC78` of the traversal settings, instance not found).

Risks: the shape is swapped under the stance logic; Havok may need the proxy to be out of contact for
`setShape` (Apply is what the game itself uses for crouch, so it is the safe path); a stand-up clearance test
(if any, not found) may still use Na'vi numbers; the swap must be redone if the controller re-creates the proxy
(mount/dismount, death, the `pc` pointer changes) — check the pointer every frame; the riding controller
builds its own proxy from `cfg+0xF8..`, untouched; camera heights are separate (`myStandCameraHeight`,
derived loader `0x14421F1C0`); the counter also affects anything else gated on "human interior" (unknown set).

## 5. In-game checks

1. Log `pc`, count `*(u32*)(pc+0xA0)`, for entries 0/1: h, r, `+0x2C`, `+0x30`, `+0x10`; `pc+0x198` while
   crouching (0→1). Expect stand h ≈ 2.7 - 2*pad.
2. Switch on: `pc+0x198` keeps toggling 0/1 with crouch; `GetPosition` feet unchanged across Apply;
   walk under a ~2 m overhang (Na'vi blocked, human passes).
3. Counter: log `*(int*)(*(*(lp+0x1A8)+0x70)+0x40)` in and out of an RDA base (expect 1/0); force 1 and compare
   the reachable ledge heights against 0.
