# How the held weapon is placed on its owner's skeleton (static RE, 2026-12-09)

Static reading of the old-build Ghidra project; every address is given as old / new. Tags: [code] read
in the decompiled code, [inferred] deduced, not checked live. Offsets are the same in both builds unless noted.

## 1. Summary

- The weapon is **not** attached in the scene graph. Its render component stays at the identity
  (`SetEntityMatrix` with the weapon instance's world, which is the identity) [code]. Its animation
  instance (5 bones, root `W_Root_JNT`) holds the weapon's **world** placement in the local pose of its
  root bone. That root is written each frame **inside the owner's animation evaluation** [code].
- The writer is `0x1418d1c80` / `0x1418d1ca0` ("apply sub-poses"), called from the per-instance
  evaluation `0x1418cdb90` / `0x1418cdbb0` (call at `0x1418cdd25` / `0x1418cdd45`) right after the graph
  and the bone-attached children [code]:
  `weaponRoot = ownerWorld(+0x2860..+0x2894) x ownerModel(bone B)`, then the pose is copied into the
  weapon instance [code]. Bone B comes from a table in the owner's rig resource (section 3). This is why
  only `C_weaponAttachmentWorld` (191) moved the weapon in the live test, and the IK then pulled the hands
  to it [inferred].
- The owner hidden: its evaluation stops, so nobody rewrites the weapon root and the weapon freezes at
  its last placement [inferred from the code path; the gate is in section 4].

## 2. Call chain

1. Owner instance evaluation `0x142f81070` / `0x142f81090` (or `0x142f89a80` / `0x142f89aa0`) runs only if
   `instance+0x2A28 != 0`. Otherwise it sets `+0x1D04` and skips [code].
2. `0x1418cdb90` / `0x1418cdbb0(instance, ctx, ...)` [code]:
   - graph `0x1418cdda0` / `0x1418cddc0` writes the pose at `instance+0x11F0`.
   - Root motion: `0x1418d11b0` / `0x1418d11d0`.
   - Bone-attached children: `instance+0x2D0` map, 0x18 an entry, count `+0x2D8`. The entry holds the
     child instance at `+0x8`, a key at `+0x10` and an int16 parent bone at `+0x14`. When the bone is >= 0,
     the child's root bones get `0x14180a490` / `0x14180a4b0(parent+0x1410, out, bone, -1)`, the parent
     bone in model space. **The weapon is registered with bone -1, so it skips this loop.**
   - Then `0x1418d1c80` / `0x1418d1ca0` (section 3), then post-processing.
3. Render: `0x142c33dd0` / `0x142c33df0` evaluates the instance (step 1) when `rc+0x88 & 8` is set
   (`rc` = the render component). Then `0x142c38c20` / `0x142c38c40` -> `0x142c2cb60` / `0x142c2cb80`
   builds the palette [code]:
   - the bone matrices chain the final local pose `instance+0x2840` (0x50 a bone: 4x4, then scale) by
     parent;
   - root bones are multiplied by the render component's world (`rc+0x160..+0x19C`, sector shorts
     `rc+0x1AC`).
4. `0x142c525b0` / `0x142c525d0` (in `0x142c38c20`) only converts the per-bone simulated entries
   (translation + quaternion) into matrices. Bones whose flag bit is set in `param_1+0x88` are copied from the
   previous palette instead. It handles cloth and dynamic bones. **It is not what places the weapon**
   [code + inferred].

## 3. The link: sub-poses (`0x1418d1c80` / `0x1418d1ca0`) [code]

- The sub-poses live at `instance+0x1500` (count `+0x1508`), 0x860 bytes each. They are the graph pose's
  `+0x310` list (`pose = instance+0x11F0`). In each entry `S`:
  - `S+0x000/+0x010/+0x020`: translations, rotations and scales, `{vec4*}` per bone.
  - `S+0x030`: a bitmask of the bones that are set.
  - `S+0x0A8`: int16, the sub-skeleton's root bone (W_Root_JNT).
  - `S+0x2D8`: a link `L`. `L+0x8` is the sub-skeleton (`+0x40`: int16 list of the bones to re-express),
    `L+0x10` is **the child (weapon) instance**, and `L+0x18` is a uint16 remap from sub-pose bone to
    child bone.
  - `S+0x2E0`: int, **the attach key**.
- Parent bone B: a binary search of `key` in `*(owner+0x60)+0xD8`, which holds `{int key; int bone}`
  pairs (count at `+0xE0`). That table belongs to the **owner's rig/graph resource**, not to a runtime
  field. B = -1 leaves the root as the graph wrote it.
- Root = parent model-space of B (`0x14180a490`). Then it is composed with the parent world: `+0x2860`
  translation, `+0x2870` quaternion, `+0x2880` scale, and the motion bone `*(+0x60)+0x1BA` unless
  `+0x44C` is set. The sector difference to the child (`+0x2890..+0x2894` int16, times the constant at
  `0x1460c1c8c`) is added.
- The sub-pose is then copied into the child: `0x14185d160` / `0x14185d180`, then `0x14174ca10` /
  `0x14174ca30(child+0x1D10, pose)`, and `child+0x2830 = 1`.
- Registration, run once:
  - `0x14405a7d0` / `0x14405a7b0(attach, ownerInstance, key)` sets `attach+0x10 = key`.
  - It calls `0x1417723c0` / `0x1417723e0(ownerInstance, &attach+0x10, weaponInstance, -1)`, which inserts
    into the owner's `+0x2D0` map. The function is a jump stub into protected code; the new address was
    checked at the call `0x14405a7fd`.
  - It writes the bone index `R_handWeapon` / `L_handWeapon` to `attach+0x8`.
  - It writes the grip offsets taken from the weapon's component `0x148e23a20` (`+0x40`, `+0x80`) into the
    owner's evaluation context `owner+0x3B0..+0x408`, and `owner+0x420` = W_Root_JNT index (string
    `0x146467220` old). These feed the hand IK [inferred].
  - `attach[0]` is the weapon render component. Its instance is `0x142d5e740` / `0x142d5e760(rc, 0)`.
- So `weapon+0x2D0` (owner agent) is not used per frame. The per-frame link is the owner instance's
  `+0x2D0` map entry plus the sub-pose built from it [inferred: the code that creates the sub-pose from the
  map was not located].

## 4. Why it freezes; hiding the body only

- The weapon root is only written by the owner's evaluation (section 3). The render-side driver
  `0x142c33dd0` evaluates only when `rc+0x88 & 8` is set, and instances with `+0x2A28 == 0` are skipped.
  `0x143819850` (hide) clears `rc+0x84` bit 2 through `0x142d23870` / `0x142d23890`. This presumably drops
  the evaluation [inferred].
- `0x142d23870` hides the primitives one by one: `rc+0x210` (count at `[-8]`), entries with `+0x70` and
  `+0x78` set, `0x14057bc80` / `0x14057bca0` to hide, `0x14051c450` / `0x14051c470` to show [code].
  Calling these on the Na'vi's primitives while keeping `rc+0x84` bit 2 set should hide the body and keep
  the skeleton evaluating [inferred]. The weapon update `0x14401d400` would then also keep the weapon
  visible, because it only checks owner `rc+0x84 & 2` [code].

## 5. Native mechanisms

- Agent sub-instances: `0x143d88120` / `0x143d88100(controller, child, parent, key, type, name)` [code]:
  - stores `{child +0x10, parent +0x18, type +0x130}` in the controller's set (`controller+0x128`);
  - calls `0x1417723c0(parent, key, child, -1)`;
  - sets `child+0x2A28 = 1`.
  - The set is evaluated by `0x1436f7bb0` / `0x1436f7b90` and `0x1439f12d0` / `0x1439f12b0` (they call
    `0x14185b590` / `0x14185b5b0(child, parent)` and `0x142f89a80`).
  - This is the generic "child skeleton driven by a parent's rig" mechanism used for gear and props.
- Mounts use the same mask propagation (`0x14185b590` in `0x144146400`, `0x1440de710`).

## 6. Recommended minimal patch

A. **Per-frame root overwrite (robust, no graph dependency).**
   1. Hook the return of `0x1418cdbb0` (new) for the human's instance, so that it runs after
      `0x1418d1ca0` and the post-processing.
   2. Compute the weapon's root transform, with `B_h` = the human's `R_handWeapon`:
      `W = humanWorld(+0x2860/+0x2870/+0x2880) x humanModel(B_h, 0x14180a4b0) x G`.
      `G = naviModel(R_handWeapon)^-1 x naviModel(C_weaponAttachmentWorld)` is captured while the Na'vi
      is evaluated; or derive G from `+0x3B0..+0x408`.
   3. Add the sector difference with the weapon instance (`+0x2890`).
   4. Write W into the weapon instance's root (`navi+0x420` index, or by name): `+0x1410`, `+0x1420`,
      `+0x1430`, and the `+0x2840` row, which the renderer reads.
   5. The Na'vi stays hidden; nothing else writes the root while it does not evaluate. Keep the
      existing "owner counted visible" switch for `0x14401d400`.
B. **Native re-parent (less code, needs a test).**
   - Call `0x1417723e0(naviInst, &key, 0, -1)`, then `0x1417723e0(humanInst, &key, weaponInst, -1)`.
     Or re-run `0x14405a7b0(attach, humanInst, key)`, which also writes the human's grip context.
   - This only works if the human's rig table `*(humanInst+0x60)+0xD8` holds `key`. RDA soldiers carry
     rifles, so it likely does [inferred].
