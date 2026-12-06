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

LOD fields: [0] vertices, [1] indices, [2] ?, [3] buffer offset, [4] stream 1 offset, [5] index offset,
[6] file offset, [7] bytes (aligned to stride 0), [8] f32 switch distance; packed: [9] meshlet buffer
offset, [10] meshlets, [11..13] its sections, [14] file offset, [15] bytes.

A classic LOD: stream 0, stream 1 aligned to its stride, u16 (or u32) triangle list, aligned to stride 0;
LODs stacked smallest first.

Formats (table `0x145BC4E30`, 0x38 bytes each, bits at +0xE): `0x0B` 4 x int16 position, xyz / 32768 times
the 4th (a power of two, 2 x the largest coordinate, 1 at least; the game keeps the first vertex's);
`0x06` 3 x f32 (no scale); `0x3D` 4 x int8 (semantic 4 normal, 5 tangent, w = sign); `0x13` 2 x int16
uv / 32767; `0x0E`/`0x0F` skinning (semantics 2, 3).

## What shows [live]

- A mesh served from our file shows if it is the game's own; another mesh in a part's place shows once its
  name inside is the part's (`docs/re/asset_streaming.md` 2d).
- Opaque props are drawn from their meshlets (`packed`): a classic-only version of a bowl (its own geometry,
  byte for byte, unpacked, one LOD) is not drawn (float positions neither). Meshlets: a 32-byte table entry
  each, vertices (8 bytes, a per-vertex exponent 6..8, positions relative to something in the entry: not
  the classic ones scaled), attributes (12 bytes), triangles (4 bytes: 3 x 10-bit indices). The decode is in
  the GPU shaders (the CPU uploads the buffer as read).
- Unpacked meshes are drawn for some materials (the cup's liquid, decals).

## Next

1. Meshlets: disassemble the mesh/vertex shader that reads them (the shader cache `rogue/ShaderCache/dx12`)
   for the entry and vertex encoding; then write them (positions, attributes, 10-bit triangles).
2. Or a template whose material draws classic geometry (the cup's liquid: the teapot in its place,
   `write_mmb.replace_mesh_in_place`, still to check in game).
