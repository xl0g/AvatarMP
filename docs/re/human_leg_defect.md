# The human's broken leg ("blade") — what is checked

**Resolved 2026-12-09 (user-verified while playing):** a *fresh* human (`s human on`, its server agent
walked by move orders) with the *minimal* retarget: rotations copied, chain IK on the arms only
(`iklegs` off: the leg IK rolled the right thigh ~31 degrees about itself), hands moved 10 cm out
(`retarget spread`), root translations from the Na'vi (no drift at rest), and outfit follow,
keepweapon, rebuild, weaponaway, drawncopy, thighroll and server follow off. These are now the
defaults; `tools/live/human.txt` starts it. A long-used NPC kept showing the blade with the same
settings (state accumulated in the NPC), so always use a fresh one.

Symptom (user, video 2026-12-09): the retargeted human's leg drawn bent with the foot raised behind, or
stretched into a dark flat "blade" from the hip to the ground; legs and torso off while walking. It shows
when the human **stops after moving**. A fresh human that never moved is clean.

## How to reproduce and see it

- Fresh human: `s npc human_resistance_male`, `pick human_resistance_male`, `visible local off`,
  `retarget ca local 0.72`, `s rfollow <npca> me`.
- The player must **walk/run, then stop**. Standing-only tests never show it (2 days lost on that).
- Record the window: `grim -g "<x>,<y> <w>x<h>" -t jpeg -q 70` in a loop (PPM filled the tmp quota).

## Ruled out (do not test again)

| Checked | Result |
|---|---|
| Hidden Na'vi parts (tail, braid, outfit children) | not it; hiding them changes nothing |
| Na'vi weapon (bow), weaponaway, weaponhand | not it (weaponhand is off by default) |
| NPC weapon bones: sent 100 m down, scale 0, kept own pose | not it |
| Outfit (gear, 900-bone child) follow on/off, its roots moved 1 m | not it |
| A second agent drawn over (ghost replica, wrong `pick`) | fixed (GUID check, e192abb), not the blade |
| Quaternion hemisphere of written rotations | 0 flips; not it |
| Local pose arrays +0x1410/+0x1420/+0x1430 | sane, scales 1, no polluted values |
| Final rows +0x2840 (local, composed with rig+0x80 parents) | sane, orthonormal |
| Drawn matrices `[[agent+0x1A8]+0x4F8]` (one buffer) | sane **while the blade shows**: both legs straight, feet down |
| Twist/bend/expand/driver/pilot helper bones | sane, same as retarget off |
| Physics pose export 0x142C2CB80 (flag 0x148E056B4 = 0) | no change |
| Per-entity sim update 0x142C38C40 skipped for the human | blade still there (cloth ruled out) |
| Animation LOD / camera distance | not it |
| Module reload, retarget off/on | not triggers |
| Jitter of the pose (force refresh) | no change |
| Writing the drawn matrices directly | no visible effect: the render does not read them |

## Known facts

- The render follows the human instance's local translations (+0x1410): lifting a bone there moves the mesh.
- Scale 0 in +0x1430 does not hide anything on screen.
- So something after our write, not in the final rows nor the drawn matrices we read, changes the legs.

## Bisect with the portrait camera (2026-12-09, angles 3.2 and 5.6)

| Test | Blade |
|---|---|
| `retarget off` | no |
| Retarget on, `only 2000`, outfit/keepweapon/rebuild/weaponaway/roottrans/drawncopy off | **yes**: the chain IK (`SolveLimbs`) ignored `only` and still wrote 12 limb bones |
| Same, `switch ik off` (nothing written at all) | no |
| Everything on, `ik off` | yes |
| Hiding each of the 17 objects attached to the human's render component (`attached`) | not it |
| `only !248..312` (all but the legs) | no |
| `only 248..312`, `248 277`, `277 278`, `248..250 277..279` | yes |
| `only 249 250 278 279` (shins, feet) | no |

Measured (`retarget: heading … thigh/shin roll`): our write turns the **right thigh (277) about its own axis by
about 31 degrees** (almost all of its change), the left by 4. `retarget switch thighroll on` (keep the graph's
roll on the thighs, the shin takes it back) removed the blade at both angles in one sample set.

**Caution:** the bisect above was partly run with `s rfollow` sent *before* `retarget` after each reload,
which records "client 0": the drawn human was then not placed on the Na'vi (it stayed at -160 degrees,
0.6 m away). Re-run any row before trusting it. Re-attach order: `retarget <ca> local 0.72`, then
`s rfollow <npc> me`, and check `retarget: follow on (... client <non-zero> ...)` in the trace.

## Heading (2026-12-09, correct attach order)

- The thigh roll does not depend on the heading (26-31 degrees at every `retarget yaw`).
- `retarget yaw` turning only the human, the Na'vi still at 128: absolute heading **180 broken**, 0, 90, 270, -90 clean.
- Our written local pose jumps no more at 180 than at 90: the heading dependence is downstream of our writes.
- Movement component (agent+0x388) +0x254 reads 0 on both agents. **Writing it crashes the game** (twice,
  2026-12-09): never write there.
- A fresh human (just spawned, never moved) at absolute -162 and 0: **clean**. The heading alone is not
  enough; the human must have moved first. Something accumulated while moving shows near ±180.


## Older hypothesis (2026-12-09, not supported)


Foot locking / leg IK of the NPC: its MovementSpeed is held at 0 (it believes it stands) while it is
placed on us every frame, so planted feet stay pinned in the world and stretch behind; after a stop one
foot stays pinned. Next: find that IK and turn it off for the followed human.
