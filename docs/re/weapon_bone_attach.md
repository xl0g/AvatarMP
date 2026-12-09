# How the held weapon follows its owner's bone (static RE, 2026-12-09)

Addresses are for the **current build** (`_external/re/new/afop_dump.exe`). The Ghidra address of the older
build is given in brackets where it was decompiled. Tags: [code] read in decompiled code or disassembly,
[inferred] deduced and not checked live. This replaces the sub-pose theory in `weapon_render_attach.md` §1-3.

## 1. Summary

- There is no scene-graph "attach to bone" for the held weapon. Each frame the weapon update
  `0x14401D400` (old `0x14401d420`) **computes the weapon render component's world matrix itself**, from one
  transform stored in the owner's animation instance. The weapon is a rigid render object. Its own 3- or
  5-bone instance plays no part in the placement. [code]
- `weaponWorld = Mat(ownerInst+0x14C0) x ownerWorld(ownerInst)`, using row vectors (`p' = p x M`). [code]
- `ownerInst+0x14C0` (pose `+0x11F0` plus `+0x2D0`) is the **weapon attach transform**. It holds a
  translation at `+0x14C0`, a quaternion at `+0x14D0` and a scale at `+0x14E0`, all in model space. The
  owner's graph evaluation writes it from one bone of the owner. The scale lanes are forced to a constant
  (unit) value. [code]

## 2. The weapon update `0x14401D400(weapon, ...)` [code]

- `rc = 0x143598EA0(*(weapon+0xA0))`: the weapon's render component. `*(weapon+0x00)` is the owner agent.
- Visibility: owner render component `(*(*owner+0x850))()` has `+0x84 & 2` set, and `0x141DAAC00(owner)` passes.
  Otherwise the weapon is hidden with `0x142D23890(rc, 0)` and the update returns.
- Source of the matrix, kept at `weapon+0x10..+0x4F` (4 rows of float4):
  1. `weapon+0x90` (byte) != 0: a fixed matrix copied from `weapon+0x50..+0x8F` (dropped or placed weapon).
  2. else, `weapon+0xC8` (an animation instance) != 0: that instance's world, `0x141859AF0(inst)`.
  3. else, `inst = 0x143F966A0(weapon)`. This is `0x142D5E760(ownerRC, *(int*)(weapon+0xC0))`, the owner
     render component's instance number `weapon+0xC0`.
     - `inst == 0`: the identity matrix (block `0x14401DA1A`).
     - `inst != 0`: `Mat(inst+0x14C0) x 0x141859AF0(inst)` (`0x14401D7F7..`). `0x141859AF0` gives the world
       matrix from `+0x2860` (translation), `+0x2870` (quaternion) and `+0x2880` (scale), with the sector
       shorts at `+0x2890` added as absolute translation. `0x14180E500` converts a
       translation/quaternion/scale to a matrix.
- Then, if the translation is finite and small, `0x14401DB34`: `SetEntityMatrix 0x142E021C0(rc, weapon+0x10)`.
  It returns early if the matrix is unchanged. Otherwise it copies the matrix to `rc+0x160..+0x19F`,
  sets the bounding scale `rc+0x2BC` from the row lengths, and sets the sector-local translation
  `rc+0x1A0 = rc+0x190 - sector(rc+0x1AC) * k`.
- **Right after the call, the caller overwrites `rc+0x1A0..+0x1A8` and the sectors `rc+0x1AC..+0x1B0`
  itself** (xmm6-8 and r15w/r12w/r13w), with values computed from the same owner instance. So a hook that
  only swaps the matrix inside SetEntityMatrix (return `0x14401DB3F`) changes the rotation and scale, but
  the sector-local position snaps back to the Na'vi's. [code] This probably explains the earlier "moved
  away / stayed at the Na'vi's hand" results. [inferred]

## 3. Who writes `inst+0x14C0` [code]

It is written in the graph evaluation `0x1418CDDC0(rig, inst+0x320, pose=inst+0x11F0)` (old `0x1418cdda0`).
That function is called from the instance evaluation `0x1418CDBB0`.

- After the graph output (`0x1418CE0A6`): if the graph's weapon bone `B` (an out-parameter of `0x14177B340`,
  old `0x14177b320`) is >= 0, then `pose+0x2D0 = 0x14180A660(pose, out, B, inst, -1)`. That is bone B in
  model space.
- At `0x1418CE0DF` the scale is set to a constant. Registered callbacks may then edit it: the list at
  `inst+0x28`, 0x50 bytes per entry, with the function at `+0x40` and its context at `+0x48`.
- After IK and post-processing (`0x1418CE4DF..0x1418CE54F`), it is written again from bone B, or from the rig
  node table when `pose+0xB17` is set: `*(rig+0x78) + 0x140 * (*(inst+0x70))[*(rig+0x200)] + 0x138`.
- B is presumably `C_weaponAttachmentWorld` (191). This fits the live results: only that bone moved the
  weapon, and `0x14185D180` seeds each frame's pose from the last final pose, so a written final row
  persists. [inferred]
- The weapon's own skeleton (`+0x2D0` map, bone -1) and the palette builder are not involved. This
  matches the live results.

## 4. Re-targeting to the human's `R_handWeapon` at scale 0.72

The native path would change `weapon+0xC0` / `weapon+0xC8`, or make `0x143F966A0` return the human's
instance. It does not work as is: the human NPC's graph has no weapon bone, so its `+0x14C0` is not its
hand. [inferred, consistent with the live hook test] Recommended instead: a post-hook of `0x14401D400`
on the game thread, after the original returns.

1. `rc = 0x143598EA0(*(weapon+0xA0))`. Act only if `0x143F966A0(weapon)` is the Na'vi's instance.
2. Grip, each frame, from the Na'vi: `A = 0x14180E500(navi+0x14C0)`,
   `Hn = Mat(0x14180A660(navi+0x11F0, out, R_handWeapon_navi, navi, -1))`, and `G = A x inv(Hn)`. G is the
   weapon in the Na'vi's hand space. Keep the last good G if the hidden Na'vi stops evaluating.
3. Human: `Hh = Mat(0x14180A660(human+0x11F0, out, R_handWeapon_human, human, -1))`,
   `Wh = 0x141859AF0(human, out)`.
4. Set `G' = G` with its translation row times 0.72, and `M = S(0.72) x G' x Hh x Wh`, where S scales
   rows 0-2.
5. Call `0x142E021C0(rc, M)`. It recomputes `rc+0x1A0` from `M`'s absolute translation and the
   current sectors. If the sectors can differ, also write `rc+0x1A0..+0x1B0` the way the caller does,
   from `Wh`'s sector shorts (`human+0x2890..+0x2894`).

Scale: render takes the full 3x4 rows, and `rc+0x2BC` follows the row length. [code] A native-only
alternative is to scale `inst+0x14E0` after `0x1418CDDC0`, but that changes the owner's data as well.
[inferred]

## 5. Risks

- `0x14401D400` rewrites `rc+0x160..+0x1B0` every frame, so the post-hook must run after it each frame.
  Its call site sits under the game's agent update (game thread) [inferred]. The renderer reads `rc` later.
- `inst+0x14C0` is rewritten twice by every evaluation of the owner. Do not write it for the Na'vi: aim, IK
  and possibly the camera read the Na'vi's pose (writing `+0x2840` broke the camera).
- The live note says the matrix at `0x14401DB3A` was the identity while the weapon was drawn at the
  hand. In code, the identity is used only when `0x143F966A0` returns 0. Verify this live by tracing
  `weapon+0x10..+0x4F` and `0x143F966A0`'s result in the same frame.
