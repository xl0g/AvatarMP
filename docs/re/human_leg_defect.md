# The human's broken leg ("blade") — what is checked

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

## Current hypothesis (2026-12-09)

Foot locking / leg IK of the NPC: its MovementSpeed is held at 0 (it believes it stands) while it is
placed on us every frame, so planted feet stay pinned in the world and stretch behind; after a stop one
foot stays pinned. Next: find that IK and turn it off for the followed human.
