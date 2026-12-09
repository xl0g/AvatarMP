# The player's weapon on the human (live notes, 2026-12-08, partial)

Goal: the player's own weapon (with its mods) shown in the human NPC's hands while playing as a human.

## Found

- `0x14414dd60` (new `0x14414dd40`): sets the attach struct's hand (`+0xC` left flag) and bone index (`+0x8`,
  `R_handWeapon` / `L_handWeapon` looked up by name with `0x14181bed0`). Only caller: `0x1435fada0`. [code]
- `0x14405a7d0` (new `0x14405a7b0`): the attach set-up, run once: bone index, then the weapon's offset
  from the hand, written to `param_2+0x3B0..0x3DC`, `+0x420`. Only caller `0x152771bb9` (protected code). [code]
- The weapon's render instances (stride 0x130) carry a world matrix (3 rows + translation at `+0x30`, 1.0 at
  `+0x3C`, sector frame), next to the hand bone. Found with `findnear` + `findnear and` (console). [live]
- **A human NPC's client agent has no weapon component at `+0x250` (null).** So `ShowWeapon` (the remote
  replica's weapon block, `docs/re/weapons.md` §3) cannot be pointed at it as is. [live]

## Tried, failed

- A guard page on the render instance with a single step to re-arm (`watch`, first version) crashed the
  game under Wine (access violation in a reader, `afop.exe+1ad208`). The console `watch` now arms once per
  frame, without single step; untested.

## Next

1. `watch` (one-shot version) on a weapon render instance's matrix: the per-frame writer and its caller,
   so the hand transform it reads can be found and replaced by the human's `R_handWeapon`.
2. Or give the human NPC a weapon component the way the remote-player extension does (`ext+0x3640`,
   ctor `0x143BCAFB0`) and feed it the player's weapon block.

## Live test 2026-12-08 (evening): the carrier bones do not carry the weapon

- `PlaceWeaponOnHuman` (retarget.cpp, switch `retarget switch weaponhand on`, off by default) sets the
  Na'vi's seven weapon carrier bones in its graph output so their drawn matrices land on the human's. The
  drawn `R_handWeapon` did move to the human's hand (1.14 m above the ground). [live]
- With the Na'vi shown (`retarget side on`) its rifle stayed in **the Na'vi's own hands**. So the weapon
  entity is not placed from these bones as written after the graph (graph output nor drawn). [live]
- `ShowAttached` (the body render component's attached children `*(rc+0x2D8)`, 6 of them, shown again
  after `HideAgent`) did not bring the weapon back: the weapon is not among them. [live]
- The render writer of skinned matrices is `0x142C525D0` (new build): quaternion+translation per bone
  into the frame's matrix pool, for every skinned object (the console `watch`, one-shot version, ran
  without a crash). [live]

Next: which bone the attach struct really uses (the name ids at `0x148e29ab8` / `0x148e29ac0`, old build,
read by `0x14414dd60`), and where the weapon entity's visibility comes from when the owner is hidden.

## Live, 2026-12-08 late: the held weapon's update

- The per-frame update of a held weapon is `0x14401D400` (new build) `(weapon, ...)`: `*weapon` = owner agent;
  owner render component visible (`rc+0x84` bit 2) or the weapon is hidden and the update stops; then the
  weapon render component's matrix is set at `0x14401DB3A` (`SetEntityMatrix 0x142E021C0`, return `0x14401DB3F`).
  Found with the SetEntityMatrix probe (`retarget switch weaponprobe on`). [live]
- The matrix set there is the **identity** even while the weapon is drawn in the Na'vi's hands: the weapon is
  placed by something else (attached to the owner's skeleton). Any other matrix (even a 0.3 m translation)
  sent the weapon out of sight and the Na'vi's hands let go of it. [live]
- Counting the hidden Na'vi's body as shown during that update (`retarget switch weaponhand on`, off by
  default) shows the weapon while playing the human — at the Na'vi's hand (above the human's head).
- Open: what attaches the weapon to the Na'vi's skeleton (not its drawn `R_handWeapon`, not the graph
  output's carrier bones, not `instance+0x14C0` via `0x14413EAE0`, which is never called for it).

## Live, 2026-12-09 evening

- `weaponhand` with the root placed from the hands (`weaponbyhand`): the weapon root moves (graph output, before
  post-processing), but while aiming the weapon stays where the Na'vi holds it, high above the human: the
  aim/IK post-processing places it after the graph. Still too large (the root's scale lanes are not inherited).
- The weapon's own animation instance (from its render entity, `0x142D5E760(entity, 0)`) has 3 bones, root at
  the identity, local and final: the placement is not in the weapon's pose. The owner's sub-pose list
  (`instance+0x1500`, a small vector: data `+0x1510`, size `+0x1518`) is empty even while aiming.
- Moving the Na'vi's `C_weaponAttachmentWorld` final row (`+0x2840`) after its whole evaluation does move the
  weapon, but writing it every frame (`weaponfinal`, now off by default) tilted the camera ~60 degrees, then the
  game hung with a black screen (no crash report). Do not rewrite that row again: the camera or aim reads it.
- Render side (2026-12-09, late): the skinning palette builder `0x142C2CB80` (palette, ?, instance, root world[16];
  palette matrices at `*(palette+0x20)`, 0x40 each) is hooked (`weaponpal`, off). The Na'vi and the human go
  through it; **the weapon's instance never does**. Lifting any of the Na'vi's 7 weapon bones by 1 m, in its
  palette output or in its final rows during the build only (`wpal<k>`, `wpalin<bone>`), did not move the
  weapon. So the weapon is not skinned to the Na'vi's palette; it is a rigid render object placed elsewhere.
- Weapon bones in the Na'vi: C_weaponMain 73 and C_weaponAttachmentChest 72 under C_spine_04 (11);
  C_weaponAttachmentWorld 191 a root; R_handWeapon 98, L_handWeapon 60/62 side bones.
- The Na'vi's weapon entity's instance (`0x142D5E760(entity, 0)`) has 3 or 5 bones depending on the weapon,
  root at the identity, and is not evaluated through `0x1418CDBB0`.
