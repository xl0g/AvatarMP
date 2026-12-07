# Prop collision (.mphys) [code + live 2026-12-07]

`.mphys`: `PHYS`, u32 version (`0x6010B`), u32 offset of section B, u32 n, u32 absolute offset of each of its n
blocks. Section A, per shape: name `\0`, u16, half extents (3 f32), a 4x4 matrix, ..., a Havok 2020.1 tag
file (`TAG0` with `SDKV 20200100` and `DATA` only: types by the compendium, none inline), its AABB, `ff ff`.
Section B, per shape: `08 00`, u32 size, ..., a tag file, `ff ff`. Names follow the graph object's collision
mesh name (`bowl_low_WoodThin_MCOL` for the cup): a physics shape `..._MCOL`, a query one `..._COL`.

The engine's unit box `snowdrop/baked/snowdrop/dev/assets/meshes/primitives/sd_default_box_1x1x1_center.mphys`
(two shapes): a convex polytope (8 vertices as f32 x3 at +-0.49, 6 axis planes `n, -0.49`, radius 0.01) and
in section B the same box quantized (AABB +-0.5, steps 1/2047, 1/2047, 1/1023 for 11/11/10 bits).

`tools/mmb/collision.py` writes a box around a model: every one of those values moved to its centre and half
extents (found by value at any byte offset; the unit box comes back within 2e-7), the shapes renamed to the
template's names (the header's offsets moved by the length difference) and their half extents set.
`tools/mmb/custom_prop.py` uses it for every prop of ours: `AMP_WHALEC` (0.93 x 1.07 x 1.37 m box) spawned and
drew with it; the game read it without complaint. Whether one bumps into it: to try in game.

Open: a shape closer than a box (a convex hull of the model: more vertices and planes than the unit box's
arrays hold, so a tag file written anew, or several boxes).
