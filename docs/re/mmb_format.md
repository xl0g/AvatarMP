# Snowdrop meshes (.MMB), version 0x10/0x11 [code + live 2026-12-06]

Read off the game's parser: `Stream` `0x14027A800` (file, bones), `0x140281810` (each mesh's header),
`0x14027E350` (each mesh's data, after all headers), `0x14020ED30` (a LOD's buffer size), `0x140291B90`
(classic GPU buffers), `0x140296D40` (meshlet buffers, uploaded raw). Tools: `tools/mmb/mmb.py` (reader,
byte-exact on every file tried), `tools/mmb/write_mmb.py` (writer), `tools/mmb/teapot.py`.

## File

| What | Type |
|---|---|
| `MMB` + version byte | 4 |
| size read at first (the rest is read on demand) | u32 |
| id (version > 0xE) | u32 |
| bones: count, then name (u16 length + chars), 16 floats, parent (u16, 0xFFFF none) | u32 + ... |
| meshes: count, then every header, then every mesh's data | u32 + ... |

## Mesh header

name; bbox min, max (3 f32 each); radius; center (3 f32); two f32 radii; flags u8 (v > 9);
attributes: u16 count, each (u16 format, u8 semantic, u8 flags: bit 7 = stream 1, low bits = set);
bind bones: u16 count, each 64 bytes + u16 (+ u16 when v > 0xC and any); `packed` u8 (v > 0xD, meshlets);
LODs: u8 count, u32, then per LOD u32[8] (+1 when v > 10) and 7 more when packed;
u8 count + u32s (one per uv set); u8 count + u32s (v > 0xF); u32; u8 count + u32s (f32 32767 per uv set);
u16 stride 0, u16 stride 1; u32 (non-zero: 32-bit indices); u32 vertices, u32 indices, u32 buffer bytes
(all LODs); u32 (v > 0x10).

LOD fields: [0] vertices, [1] indices, [2] first index ([5] over the index size: the LOD's start in the
mesh's buffer seen as an index buffer; 167 LODs of the game's files), [3] buffer offset, [4] stream 1 offset, [5] index offset,
[6] file offset, [7] bytes (aligned to stride 0), [8] f32 switch distance; packed: [9] meshlet buffer
offset, [10] meshlets, [11..13] its sections, [14] file offset, [15] bytes.

A classic LOD: stream 0, stream 1 aligned to its stride, u16 (or u32) triangle list, aligned to stride 0;
LODs stacked smallest first.

Formats (table `0x145BC4E30`, 0x38 bytes each, bits at +0xE): `0x0B` 4 x int16 position, xyz / 32768 times
the 4th (a power of two, 2 x the largest coordinate, 1 at least; the game keeps the first vertex's);
`0x06` 3 x f32 (no scale); `0x3D` 4 x int8 (semantic 4 normal, 5 tangent, w = sign); `0x13` 2 x int16
uv / 32767; `0x0E`/`0x0F` skinning (semantics 2, 3).

## Meshlets (packed LODs) [code + live 2026-12-06]

Checked against each LOD's classic copy (same vertices by their attributes): exact to 6 um, every triangle.

- A LOD's meshlet bytes: table (`[11]-[9]` = 32 bytes per meshlet: 16 bytes each, then 16 more each),
  vertices (8 bytes), attributes (as stream 1), triangles (4 bytes); LODs contiguous, smallest first.
- Entry: u32 first vertex (23 bits) | count << 23; u32 first triangle | count << 23; int16 origin x, y, z
  and a half `scale` (top of the 4th word).
- Vertex: int16 q[3], int16 e: position = origin / 32768 * scale + q * 2^(e - 23) * scale. The game's e are
  2..8 (mostly 6..8); smaller ones drew giant geometry up close.
- Triangle: 3 x 10-bit indices into the meshlet's vertices, same winding as the classic list.
- Second 16 bytes: word 0 = bounding sphere centre (3 x signed 10 bits, units scale / 512), word 3 bits 0..9
  its radius (same units; every vertex of 228 meshlets inside, tight); word 3 bits 10..19 the normal cone,
  top bits a kind: 0x15 and 0x7 use words 1 (an error, f32, or a small int) and 2; 0x5 = no cone, words 1
  and 2 zero (used by pr_msv_0369).
- The header's `lod_x` (0x33333210) maps 8 levels to LODs: with one LOD, 0. One LOD is not drawn by the
  main pass (a shadow only); keep the template's LOD count.
- Over 64 KiB of classic data is fine: what went wrong there (giant geometry) was LOD field [2] (a glTF duck
  with 132 KiB shows whole, 2026-12-07).
- The game reads a mesh's first `size` bytes, then reopens the file by its path (flags 0x801) for the
  rest: our own file's path must take the disk reader too (asset_override's LoadFile hook).

## What shows [live]

- **The Utah teapot, written by tools/mmb, drawn in game** in the place of the Na'vi cup's bowl
  (`NAVI_GEN_Drinking_Cup_B`): whole, textured, steady at 1.5, 2.5 and 6 m (captures with `lookat`, after a
  restart: dozens of broken loads before had left the game's mesh state broken, flickering even the
  game's own cup; test in a fresh session).
- LOD field [2] is the LOD's first index: the game draws from there with [1] indices. A wrong one draws
  other bytes as triangles (black shards, spikes, nothing at all); `22 x vertices`, written before, came close
  for the teapot only by chance. With it right, any geometry shows (a 247-vertex sphere in the cup's
  1139-vertex place, a house with a scale of 16) [captures 2026-12-07].
- A mesh served from our file shows if it is the game's own; another mesh in a part's place shows once its
  name inside is the part's (`docs/re/asset_streaming.md` 2d).
- Opaque props are drawn from their meshlets (`packed`): a classic-only version is not drawn.
- Unpacked meshes are drawn for some materials (the cup's liquid, decals).

## Skinned meshes [code + live 2026-12-07]

- Stream 0 of a skinned mesh (clothes): position (8), then 8 bytes of **weights** (u8, summing to 255), then
  8 bytes of **bone indices** (u8, into the file's bone list: each file has its own, `L_hand` 24 in 05b,
  16 in 01b); its meshlet vertices are the same 24 bytes (q, e, then those 16). Unpacked skinned meshes
  exist too (03a: 16-byte vertices).
- The mesh's bind list holds inverse bind matrices (row vectors): a bone's bind position is the inverse's
  last row (hands at x +-0.42, y 0.96: an A pose).
- Meshlet culling words on skinned meshes: kind 0x5 with bits 10..19 = 0 (props: all set).
- **Custom skinned geometry works**: spheres bound 100 % to `L_hand`/`R_hand` and a ring on `C_pelvis`, written
  by tools/mmb (shapes.py) in place of the 01b top, show on the NPC's hands and pelvis, whole, and follow
  it walking (`s walk`) [captures 2026-12-07]; the stretched plane seen before was LOD field [2].

## A house (tent prop rda_gen_tent_02_a) [live 2026-12-07]

- `pr_msv_1650_ba.mmb`: 4 meshes (ColorDecal unpacked; Unique, NormalDecal, Generic packed); the metal frame
  shown in game is `Generic` (stride 1: vertex colour, normal, tangent, f32 uv, two int16 uvs = 28 bytes, in
  declaration order; `Unique` is not drawn by this prop).
- Our house (tools/mmb/house.py, 4 LODs) in `Generic`, the others reduced to a 5 mm triangle underground:
  the house casts its **shadow** (gable roof shape on the ground) but the main pass does not draw it.
- The tent's vertex colours are pure R, G or B (a material layer each), never white; ours were white. With
  (255, 0, 0, 255) the game crashed while loading the file (null call on the loading thread, minidump
  20261207-172036): not verified which change caused it.
- **Our house in the cup's bowl** (`NAVI_GEN_Drinking_Cup_B`, house.py detail 3/2/1/1, 6 x 5 x 4.8 m): drawn
  whole (walls, door, windows, gable roof) at 12 and 30 m, in the cup's wood material [capture 2026-12-07].
  The tent tests above predate LOD field [2].

## Models from glTF [live 2026-12-07]

`tools/mmb/gltf.py <model.gltf> <template.mmb> <out.mmb>`: every triangle primitive (node transforms applied,
tangents from the uvs), LOD 0 whole and the others by vertex clustering. Poly Haven's rubber duck (2489
vertices, its own colour and mask textures made 1024 BC1 STF with tools/stf) in the cup's place: whole and
textured from 0.9 to 6 m; `--textures` writes its colour, mask and normal map too (all three shown on it).
- The cup's liquid is not its mesh file's `pr_bbt_0111_b_liquid` (that copy is not drawn: a marker put there did
  not show) but a mesh of its own in the cup's graph object (`navi_gen_drinking_cup_b.mgraphobject`):
  `pr_msv_2338/PR_MSV_2338_A.mmb`, a 1.1 m water plane drawn with `px_basic_scrolling` ("Liquid Color").
  `write_mmb.empty_mesh` makes it one triangle under the ground. Served in its place it worked once, but other
  props share that plane: once loaded, it is not read again and the disc stays. What holds: our copy of the
  graph object (read at each spawn) with the path changed to `PR_MSV_2338_Z.mmb` (same length), served as
  `navi_gen_drinking_cup_b.mgraphobject`, and the empty mesh served as `pr_msv_2338_z.mmb`: no disc, the other
  props keep their liquid [captures 2026-12-07]. A graph object of ours is read: the way to props of our own.
- A game module reload (deploy) forgets the served files: a mesh then streams its rest from the game's file
  (the cup's own LODs and textures mixed into ours). Map again and respawn after each deploy.

## Reading LOD0 geometry (tools/re/mmb.py) [verified 2026-12-08]

Checked on the player's body and head (`p_body_01_m.mmb`: Body, Tailhair; `p_head_01_m.mmb`: head, teeth,
eyeLeft, eyeRight, eyeshell, eyelashes, eyeEdge) against a third-party Cast export of the same models:
every mesh's LOD0 has the export's vertex and triangle counts, the same vertex order, the same triangles
(winding reversed), UVs bit-equal and positions within 0.009 cm. `python3 -I tools/re/mmb.py <mmb> --check
<cast>` repeats it.

- Needs the whole file: LOD data lies past the first `size` bytes. In these files the last meshlet block ends
  at the file's end. [verified]
- LOD0 is the first LOD in the header (most vertices; its data is stacked last). [verified]
- Its bytes start at field [6] (file offset): stream 0 there, stream 1 at `[6] + [4] - [3]`, indices at
  `[6] + [5] - [3]`, [0] vertices, [1] indices (a triangle list). Both files: stream 0, stream 1 and indices
  fill [7] exactly. [verified]
- An attribute's place in its vertex: the sizes of the attributes declared before it in the same stream
  (flag bit 7 = stream 1). Sizes met: 0x06 12, 0x08 8, 0x0B 8, 0x0E 4, 0x0F 4, 0x13 4, 0x3C 8, 0x3D 4.
  Strides add up on all 9 meshes. [verified for 0x0B, 0x0E, 0x0F, 0x13, 0x3C, 0x3D; 0x06, 0x08 from the
  writer]
- Skinning in stream 0 varies: Body = 2 x 0x0B (semantic 2) + 2 x 0x0F (semantic 3), 32 bytes; head =
  3 x 0x0E + 3 x 0x3C, 44 bytes; Tailhair 2 x 0x0B + 2 x 0x3C, 40 bytes. Decoded in "Skinning" below.
- Position 0x0B: int16 x, y, z, w; position = xyz / 32768 * w (w = 4 on every vertex of these files). The
  export divides by 32767 (0.003 % larger); the game's 32768 is kept. Metres, Y up. [verified]
- UV 0x13: int16 u, v divided by the uv set's f32 in the header's third u8-counted list (`list3`, one per
  uv set): 32767 on all 9 meshes [verified]; 4096 on hair UV0 (`p_res_hair_03`), whose export's UVs reach
  -8 [inferred: no matching file to compare]. V down, as Cast stores it.
- Indices: u16, same vertex numbering as the export. 32-bit when the u32 before the counts (`x3`) is
  non-zero [inferred from the parser, not seen].
- To Cast space: `cast = 100 * (z, -x, y)`, triangle (a, b, c) -> (c, b, a). [verified]

Still unknown: the first u8-counted list (`list1`, one f32 per uv set: 2.52 body, 0.87 / 4.22 hair, maybe a
texel density); `list2` (one u32, not a sensible f32); uv sets other than 0
(read the same way, not compared); formats besides those above (the parser stops with an error on any
other).

## Skinning (tools/re/mmb.py) [verified 2026-12-08]

Same files and Cast exports as above; `--check` compares every vertex's set of (bone name, weight) and the
skeleton. `parse()` returns per mesh `bone_indices` (N, K) into the file skeleton and `weights` (N, K), and
`skeleton` = [{name, parent, matrix, world}].

- Semantic 2 = weights, semantic 3 = bone indices; set n (flags low bits) = influences 4n..4n+3, weight set n
  goes with index set n. K = 4 x sets: Body, Tailhair, eyeshell, eyelashes, eyeEdge 8; head 12; teeth, eyes 4.
  [verified]
- Weights: 0x0B = 4 x int16 / 32767, 0x0E = 4 x u8 / 255. The raw values sum to exactly 32767 / 255 on every
  vertex of all 9 meshes; equal to the export's weights (diff 0). Unused slots: weight 0 (their index is
  often 0, sometimes not: ignore it). [verified]
- Indices: 0x0F = 4 x u8, 0x3C = 4 x u16 (8 bytes: the strides add up only so), both into the **mesh's** bone
  list (header: 64-byte matrix + u16), whose u16 is the file skeleton index: `file = mesh_bones[local][1]`.
  Body: 254 mesh bones, local 0 = file 4 (C_pelvis). [verified: every influence of the u8 meshes, and the first
  4 of the u16 meshes, equal the export by name]
- Influences 5.. of the u16 meshes (Tailhair 126 vertices, head 9605): the export differs, and its index sets
  are exactly what a read of set n at byte 4n (not 8n) gives: its slots 4-5 repeat slots 2-3, the same bone
  twice in a vertex (126 / 9603 vertices; ours: none). Ours is the layout the stride requires; the export is
  taken as wrong there. `--check` counts these vertices apart. [inferred: not confirmed in game]
- Skeleton (file header bones, same names, order and parents as the export): the 16 floats are the bone's
  bind pose **local to its parent**, row vectors (translation in the last row, metres, Y up);
  world = local @ parent's world. Composed worlds equal the export's `wp` (0.0001 cm) and `wr` (2e-5).
  [verified]
- The mesh bone list's matrix is the inverse of that bone's world bind (`inverse_bind @ world = I` within
  4e-5, every bone of every mesh). Skinned vertex (row vectors): `sum_k w_k * (v, 1) @ inverse_bind[local_k]
  @ pose_world[file_k]`. [verified for the bind matrices; posing itself not tried]
- The u16 after the mesh bone list (`bone_x`: Body 3, Tailhair 374, head 18, the others 0): unknown.
- The "Skinned meshes" section's clothes (u8 indices "into the file's bone list") were not rechecked against
  the mesh list remap.
- A JS port, `parseMmbSkin(buf)` (same structure, flat arrays; not in the repository yet), gives the same as the
  Python on both files.

## Next

1. The meshlet kinds 0x15/0x7 (words 1-2); the tent's Generic mesh again with [2] right.
2. A converter from a common format (OBJ/glTF) and a template per use (props, clothes).
