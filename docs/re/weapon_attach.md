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
