# Serving the game's assets from our files (2026-12-05) [code + live]

Goal (user): a server ships its own textures, then meshes, and every player of the session sees them,
like FiveM's streamed assets. The Framework already sends files to clients (resource asset paks);
what is needed is the game loading them.

## 1. How the game opens its files [code + live]

Found from the public Snowdrop mod loaders (dtzxporter/avatar-modloader,
patrickmollohan/Universal-Snowdrop-Modloader), checked on this build:

| What | VA | Pattern |
|---|---|---|
| `LoadFile(stream, path, flags)` | `0x1432E7410` | `48 89 5C 24 ?? 55 56 57 41 54 41 55 41 56 41 57 48 81 EC ?? ?? ?? ?? 41 8B F8` |
| `Stream(a1, path, flag)` (meshes `.MMB`...) | `0x14027A800` | `44 88 44 24 18 48 89 54 24 10 48 89 4C 24 08 55 53 57` |
| "no mesh streaming" byte | `0x1496A5389` | anchor `C6 05 ?? ?? ?? ?? ?? 40 38 35` at `0x14B190518` (a section our scan misses) |
| `Read(stream, to, size)` | `0x1432EF730` | `48 89 5C 24 18 55 57 41 57 48 83 EC 20 48 8B D9 45 8B F8 8B 09 48 8B EA 85 C9` |

- `LoadFile` with flag `1 << 10` skips the archive manager (`*0x149A83090` vf+0x10) and opens the path
  with `CreateFileA` [code]. **Any absolute path works** [live]: we pass our file's path, nothing is
  written to the game folder.
- `Stream`: the mod loaders set the "no mesh streaming" byte around the call so a mesh is read from disk.
- After `LoadFile` returns, the stream holds the size (`+0x08`) but no data yet (`+0x48` null) for an
  archive file: the data comes later through `Read` and other paths [live].

Live (`game/asset_override.cpp`, console `assets log|map|unmap|dump`): mapping
`g_rst_upperbody_01b_d.dds` to a file of ours made the game read ours for that NPC's top [live]; the top
then showed the engine's "missing texture" because the file was a plain DDS (below).

## 2. What the files are [live]

`assets log` on a human NPC spawn (paths are case-insensitive):

- Graph objects: `blue/graph objects/gear/<part>.mgraphobject` (`file`).
- Meshes: `BLUE/BAKED/CHARACTERART/GEAR/NPC/RST/UPPERBODY/G_RST_UPPERBODY_04C/G_RST_UPPERBODY_04C.MMB`
  (`stream`); hair `…/HUMAN/HAIR/HMN_HAIR_10/HMN_HAIR_10.MMB`, heads `…/HUMAN/HEAD/MALE/HMN_HEAD_…`.
- Textures: `blue/baked/characterart/gear/npc/rst/upperbody/<folder>/textures/<part>_{d,n,m}.dds`
  (`_d` colour, `_n` normals, `_m` masks; `_ao`, `_e` also seen). The folder is not always the part's:
  `g_rst_upperbody_04c_d.dds` sits under `g_rst_upperbody_04a/`. Cloth: `<part>.mcloth`.
- Also loaded: shaders (`rogue/ShaderCache/dx12/*.mcache`, `rogue/ShaderByteCode/dx12/*/*.mbytecode`),
  quests, dialogue scripts.

**The `.dds` files are not DDS**: they start with `STF\x02` (Snowdrop texture). Reading
`g_rst_upperbody_02c_d.dds` (archive size 699167) through `Read` gave 0x60-byte headers only, three
in a row on one stream (presumably `_d`, `_n`, `_m`). First one:

```
53 54 46 02 1c 01 10 00 08 00 00 d4 ac 00 80 23   STF.............
00 02 80 20 00 08 80 20 00 20 80 20 00 80 80 20   (0x200, 0x800, 0x2000, 0x8000: BC1 32², 64², 128², 256²)
00 … 00
1c 27 36 46 5f 63 5c 61 4d 64 00 7d 38 dc 38 82 39 00 3c   (bytes, then halfs: 0x3c00 = 1.0)
```

- The 32-bit words `0x208002000`-style hold a mip size in their low bits [inferred]; the two largest
  mips (512², 1024²: 0x20000, 0x80000) are not listed: they likely stream separately [inferred].
- 699167 = about 0x60 + the BC1 mips of a 1024² texture (699064) [inferred]: in the archive, header and
  pixel data may be one file.
- The engine's own DDS reader (`0x14307BF00`, magic `DDS `, DX10 header, legacy FourCC DXT1/3/5 →
  `0x14308A9F0`) exists but is not the one gear textures go through.

No public STF converter was found (2026-12-05).

## 2b. STF layout, read whole [live 2026-12-05]

`assets save <game path> <name>` reads a file whole as the texture loader does (stream ctor
`0x1432924F0`, `LoadFile`, size at `+0x08`, `Read`, dtor `0x1432979E0`) to `AvatarMP/asset_dump/<name>`.
`g_rst_upperbody_05a_d.dds` (699167 bytes):

- `+0x00` `STF` (24 bits, checked by `0x1415DD000`), version 2.
- `+0x04` u64: bits 0..9 = 284 (unknown: format?), **width bits 10..24 = 1024, height bits 25..39 =
  1024**, bits 56..59 = 4 and 60..61 = 1: entry count = 4 + 1 = 5 [code `0x1415DCDB0`, `0x1415DCC90`].
- `+0x0C` u32 entries, size = `(x & 0x7FFFFF) << (x >> 27)`, bits 23..26 = mips in the entry:
  `0x238000AC` 2752 bytes (7 mips: 64² .. 1²), then 8192, 32768, 131072, 524288 (128² .. 1024²).
- `+0x4C` the entries' data, in that order (data offset of entry i: `0x1415DCD70`), then a 19-byte tail
  (11 bytes, one per mip level, then 4 halfs), read separately by the loader.
- The loader (`0x14307C640`) reads the header (76 bytes) and the tail (11 + 8) through `Read`, the
  first entry through `0x1432E0BE0` (by path: our hook serves it), and leaves the bigger entries to the
  texture streamer (`0x14306B3B0`), which never goes through a path API we hook: they come from the
  archive. So a served file changes only the far (small) mips today.
- Served copies: the game's own file unchanged shows normally; a copy reduced to 64² (header width,
  height, one entry; the entry's mips in either order) shows garbled colours even without a recolour,
  and so did recoloured BC1 blocks: a detail of the layout or the format is still unknown (the 284 in
  bits 0..9, the tail, BC1 or not).

## 3. Next

1. Read how the loader turns an entry into GPU mips (format from bits 0..9, mip order inside the first
   entry, the tail) in `0x14307C640` and what it calls, until a 64² copy shows clean.
2. The texture streamer `0x14306B3B0`: where it reads the big entries, to serve them from our file too.
3. Then recolour (re-encoded BC blocks, mode kept) and serve: the first custom texture at full size.
4. Serve files from a resource's asset pak (the Framework downloads them) instead of a local path, and
   map them from scripts (`Assets.override(gamePath, file)`): every player of the session sees them.
5. Meshes: the same for `.MMB` through `Stream`.
