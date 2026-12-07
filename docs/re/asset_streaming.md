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
- The 8 bytes after the small mips in the first entry are always `fa 7f fa 7f fa 7f fa 7f` (a marker: keep it).
  The tail's 4 halfs are the texture's mean colour (05c, a blue shirt: 0.229 0.297 0.363 1.0).
- The pixel data is plain BC1: the 1024² mip decodes to the clean UV atlas (a blue shirt with yellow seams).

## 2c. The multicolour checker is a failed read, not a check of the content [live 2026-12-05]

The red/green/yellow checker shown on every served texture is the engine's texture for a read that failed: a
copy whose first entry is byte-identical to the game's showed it too. Our path went to the IO manager without
flag bit 10, so the archive reader looked for `AvatarMP\asset_dump\...` in the archives and failed.

- Every read by path picks its reader in the IO manager (`*0x149A89B70` vf+0x20 = `0x1432C44A0`): archive
  reader (vtables `0x1460C4F58`/`0x1460C4F98`) unless flags bit 10, else disk reader (`0x1460C4F18`), whose
  vf+0x18 (`0x1432B5B50`) opens the path. Wrapper `0x1432E0A60(path, flags)` = manager vf+0x20.
- Hooked now: the reader pick adds bit 10 for a mapped path, the disk open substitutes our file. With that, a
  BC1 recolour (red: R kept, G and B x0.2, block modes kept) shows clean on the NPC's top and gloves (they
  share the atlas) [live, capture]: **the first runtime texture edit**.
- The big entries (128²..1024²) go through the same pick + disk open (the streamer's path read `0x143063290`,
  opened through `0x1432E0A60`): served from our file too. Test with small mips red and big mips green: the
  NPC's top is green from its spawn distance on [live 2026-12-05, after a restart]: **full-resolution texture
  served at runtime**. (Earlier in the session they never came: DirectStorage was wedged, below.)
- The game uses DirectStorage (its own `dstorage.dll`/`dstoragecore.dll`). `DStorageQueue` vtable at
  dstoragecore+`0x62D38` (RTTI, object offset 0), `EnqueueRequest` = entry 3 = +`0x3D460`; factory vtable
  +`0x62808` (`CreateQueue` +`0x3CC80`). The request here has 16 bytes of options: file `+0x10`, offset `+0x18`,
  size `+0x20`, destination `+0x28`, uncompressed size `+0x50`. The game's memory reads come from
  `0x1432F1C40` (chunks of at most 32 MiB). **Never create a queue to read the vtable**: `CreateQueue` without
  a device crashed inside DirectStorage and left it wedged; the game server thread then waited on a read forever.
- The texture cache keeps a texture while any NPC wears it (and some minutes after): a test needs a texture
  not loaded yet.

## 2d. Meshes [live 2026-12-06]

- `Stream(a1, path, flag)` must keep the **game's** path, with the "no mesh streaming" byte set: it reads
  the mesh through `LoadFile`, whose hook serves our file from disk. Given our path itself it went to the
  archives and the NPC was never built (invisible, not animated).
- With that, the game's own mesh served from our file shows normally (`g_rst_upperbody_05b` on an NPC).
- A **different** mesh in a part's place (04a's in 01b's or 05c's) leaves the NPC unbuilt; one such NPC later
  crashed the game server's tick (`afop.exe+1340896`, a null component, from `0x140D7B440` under
  `WorldOwner::Tick`). Never leave such an NPC in the world.
- `.MMB`: `MMB`, version `0x11`, u32 (size?), **u32 id at +0x08** (differs per mesh: 04a `1c7d1834`, 05b
  `3ce6a3ec`, 01b `f8912fc5`), u32 bone count (286, 252, 230), then the skeleton (`C_pelvis`...). 04a is a
  cloth garment (`g_rst_upperbody_04a_CLOTH_RENDER`, with its `.mcloth`).
- The id alone is not enough (05b with 03b's id in 03b's place: not built). **The mesh's name inside the file
  must be the part's**: `g_rst_upperbody_05b` (u16 length 0x13, then the name, at 22014) renamed
  `g_rst_upperbody_05a`, with 05a's id, served in 05a's place: the NPC is built and wears 05b's shape (rolled
  sleeves, the watch) with 05a's darker texture, next to a real 05b [live, capture]: **the first mesh swap**.
- Next: a mesh of our own (an exported model converted to MMB); cloth garments (`.mcloth`).

## 2e. Every texture kind [live 2026-12-06]

`tools/stf/stf.py` writes all three a prop uses, shown on the teapot with `assets upload`:

| Suffix | STF format (bits 0..9) | GPU | Layout | What |
|---|---|---|---|---|
| `_D` | 284 | BC1 (sRGB) | first entry mips 1..64 + 8-byte marker `fa7f x4`, then 128..1024 | colour |
| `_N` | 331 | BC7 | first entry mips 1..32 (no marker), then 64..1024 (6 entries) | normal: **x in A, y in G** (128 flat; R and B not read, live 2026-12-07), B = 255 |
| `_M` | 285 | BC1 | as `_D` | R 0, **G roughness** (0.2 glossy, 0.9 matte: captures), B 1 |

A flat normal map: BC7 mode 6 constant blocks (129, 129, 255, 129); with A 255 every normal leaned (a glTF duck
shaded in patches). tools/stf `write_normal` encodes any normal map (mode 6, 4-bit indices; DirectX's y).

## 3. Next

1. Done: textures served whole (small and big mips).
4. Serve files from a resource's asset pak (the Framework downloads them) instead of a local path, and
   map them from scripts (`Assets.override(gamePath, file)`): every player of the session sees them.
5. Meshes: the same for `.MMB` through `Stream`.
