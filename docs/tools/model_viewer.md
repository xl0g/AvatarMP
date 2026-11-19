# Model and animation viewer: feasibility

Goal: a local developer tool for viewing the game's character models (Na'vi body, outfit/gear
pieces, mounts) and their animations, to understand rigs, riding poses and outfit parts. It runs
only on the user's own installed copy. Assets are never redistributed or committed, no DRM or
licence check is bypassed, and no Ubisoft service is contacted.

Status: research done 2026-11-20. A read-only layout probe is in `tools/viewer/sdf_probe.py`. No
extractor has been written (see §4 for why).

---

## 1. On-disk container format (verified on our install)

All game data is in `<AFOP>/rogue/sdf/pc/data/` (87 GB). `rogue` is the Snowdrop code name for
AFOP.

| File | Count | Notes |
|---|---|---|
| `sdf.sdftoc` | 1 | 60 MB table of contents, magic `WEST`, version `0x29` |
| `sdf.sdfver` | 1 | text, 5 lines `n: <numbers>` (build/patch ids) |
| `sdf-A-NNNN.sdfdata` | 773 | resident and part-A data, ~64 MB each |
| `sdf-B-NNNN.sdfdata` | 567 | part B (streamed world/content) |
| `sdf-C-NNNN-en-US.sdfdata` | 40 | localized audio |
| `<AFOP>/chunkmapping.mchunks` | 1 | install chunk map (not needed) |

This is the standard Snowdrop "SDF" format, as used by The Division 1/2, Mario + Rabbids, Rocksmith+
and Star Wars Outlaws. The TOC layout follows Galanthus' `SdfToc.cs` (version ≥ 0x25 branch) and
accounts for the whole file, down to the byte:

```
0x00  "WEST", u32 version = 0x29
0x08  i32 fileTableDecompressedSize = 117,657,289
0x0C  i32 fileTableCompressedSize   =  59,770,162
0x10  i32 firstDataSliceIndex = 0, i32 dataFileCount = 5000, i32 ddsCount = 1016
0x1C  i32 settingsCount = 15, 4 x u32 unknown
0x30  tag: "massive\0" + 32-byte hash + "ubisoft\0"
0x60  u8 hasSign = 1, u8 isEncrypted = 1
      0x140 signature
      15 x {u32 nameHash, i32 value}   index ranges for parts A/B/C/D/E
      10 x char[6] locales             (en-US fr-FR de-DE es-ES pt-BR)
      5000 x u32 data file size, 5000 x tag, 5000 x u64 hash
      1016 x 0x98 DDS header slots      (texture headers live in the TOC)
0x6F176  file table (59.8 MB)  <- ENCRYPTED: entropy 7.96 bits/byte, no zlib/Oodle header
      end tag
```

The file table is a prefix-compressed trie of asset path → {hash, DDS index, data slices
(file index, offset, sizes, 64 KiB page sizes, per-slice compressed/encrypted flags)}. With
version ≥ 0x29 it is protected by XTEA (fixed key) followed by DES-PCBC with a key and IV that are
not public (Galanthus: "Some games require an aes/des encryption key and iv, I can't provide those
because of legal reasons").

The data files have a `"BERG"` + u32 version (`0x29`) header followed by slices. The first slice
of each file is classified below (`tools/viewer/sdf_probe.py`):

| First block | Files |
|---|---|
| Oodle Kraken (`8C 0A` / `CC 0A`) | 943 |
| RIFF (Wwise audio) | 177 |
| Bink video | 80 |
| zero / padding | 64 |
| other (raw data, zlib-framed chunks, or possibly encrypted slices) | 116 |

Bulk data is therefore Oodle Kraken compressed and, as far as the slice starts show, **not**
encrypted. Only the index is. Oodle is linked statically into `afop.exe` (there is no
`oo2core*.dll` in the game folder). A small number of files contain zlib streams: `sdf-A-0005`
holds about 2,800 zlib chunks, each starting with type id `83 02 BC DA` (shader reflection data:
`MR_ConstantBuffer`, `ourWorldToCamera`, ...).

## 2. Asset types relevant to a viewer

Strings in `afop_dump.exe` give the resource extensions:

- **`.mmb`**: Massive model binary (meshes). Examples: `%s/%s_lastlod.mmb`, `_phys.mmb`,
  `snowdrop/modules/graphics/walls/Plane1x1M_CornerPivot.mmb`. The Division and Mario + Rabbids
  have Noesis `.mmb` scripts (with skinning in the Sparks of Hope variant). Those are per-game
  forks, so AFOP's `.mmb` version is unknown and will almost certainly differ.
- **`.mgraphobject`**: entity/prefab graph, e.g. `%s/graph objects/character/roguecharacter.mgraphobject`.
  Gear graphs reference meshes from here (compare `docs/re/gear_assembly.md`).
- **`.mragdoll`**, `ASSETTYPE_SIMULATEDSKELETON`, `.mphys`: physics/ragdoll skeletons.
- **Animation**: the strings show Havok Animation/Behavior classes (`hkaSkeleton`,
  `hkaSkeletonMapper`, `hkbMirroredSkeletonInfo`, `hkSkeletonAsset`) next to Snowdrop's own
  graph system (`perSkeletonData`, "In anim {file:%s}, bone %s has a parent ... in the skeleton").
  The clip format is most likely a Snowdrop-specific compressed format, possibly Havok
  tagfile-based. No public spec or tool exists for it for any Snowdrop title.
- Textures: DDS headers are in the TOC and the payload is in the data files (standard BCn).

## 3. Existing community tools

| Tool | What | AFOP? | Licence |
|---|---|---|---|
| [Galanthus](https://github.com/CosmicDreamsOfCode/Galanthus) (C#) | SDF TOC/data library, knows `rogue` (= AFOP), v0x29 trie, XTEA+DES decrypt, Oodle via `oo2core` | Parses the layout but **needs the DES key/IV**, which is not supplied. Marked "early development, not usable". | GPL-3.0 |
| [SnowplowCLI](https://github.com/CosmicDreamsOfCode/SnowplowCLI) (C#, archived 2023) | SDF dumper for Mario + Rabbids (zstd/lz4) | No | none stated |
| Switch Toolbox | SDF for Mario + Rabbids (Switch) | No | GPL-3.0 |
| Noesis `.mmb` scripts (Division, Sparks of Hope `fmt_SOH_mmb.py`) | mesh + skin import | Untested; format drift expected | forum scripts, no licence |

Nothing public extracts AFOP, Outlaws or Division 2 PC data without a decryption key, and nothing
converts Snowdrop animations.

## 4. Assessment of the three paths

### (a) Existing extractor + Blender/glTF: **blocked**

The only tool that understands AFOP's TOC version needs a key extracted from the game executable
to decrypt the asset index. Pulling that key out of `afop.exe` to decrypt protected content is
exactly the "bypass content protection" line this project does not cross, so this path is out
unless the user explicitly decides otherwise. Even with the index, the AFOP `.mmb` and animation
formats would still need reverse engineering.

### (b) Own offline extractor → glTF → three.js: **blocked for the same reason, plus large**

- Unpacking without the index means carving Kraken pages blind: no names, no slice boundaries,
  no type info, and the 64 KiB page split makes multi-page assets hard to reassemble. It is
  technically possible to recognise `.mmb` payloads by their header after decompression (Kraken can
  be decoded with the open-source `ooz`, or with an `oo2core_9_win64.dll` the user already owns;
  one is in `~/Games/FIFA 23`), but mapping blobs to "the Na'vi body" or "outfit X" would be
  guesswork.
- Effort even with an index: `.mmb` mesh + skin RE 1–2 weeks, skeleton 3–5 days, animation clips
  2–6 weeks (high risk: compressed curves, possibly Havok), viewer 2–3 days.

### (c) In-game capture: **recommended**

The game has already loaded, decrypted and decompressed everything we want to look at. Capturing
the live state sidesteps the archive question completely, reuses our existing client DLL and RE
(agents, `*(agent+0x1A8)` animation object, `AttachRiderToMount` bone indices, gear assembly), and
naturally answers the questions the tool is for: what the rig looks like while riding, and which
parts an outfit is made of.

Two complementary halves:

1. **Pose/skeleton recorder in the client DLL** (main value, lowest risk)
   - For a chosen agent (local player, a clone, a mount), find the skeleton: bone count, names,
     parent indices and bind pose, and the per-frame bone transform array (model space). Start
     from `docs/re/animation.md` and `riding.md` (`AttachRiderToMount` already reads a mount bone
     matrix by index, so the bone array is one hop away).
   - Debug command `/rig dump <agent>` writes the skeleton JSON. `/rig rec <agent> <seconds>`
     samples every frame's local transforms into a buffer and writes them on stop.
   - Output goes to `~/Documents/AvatarMP/_external/viewer-out/` (outside git, never shipped).
   - A Python converter turns this into glTF 2.0 (skeleton nodes + sampled TRS animation, linear
     interpolation). Any glTF viewer or Blender can show it.
   - Effort: RE of the bone array and names 2–4 days. Recorder + converter 2 days.
     Risk: low to medium.
2. **Mesh capture** (skinned geometry for body, gear and mounts)
   - Preferred: **RenderDoc** on the Vulkan stream that vkd3d-proton produces (Proton
     `ENABLE_VULKAN_RENDERDOC_CAPTURE=1`, launch through RenderDoc or inject the layer). Capture
     one frame with the character on screen. The draws or skinning compute dispatches show bind-pose
     vertex buffers (position, normal, UV, bone indices/weights) and index buffers. A RenderDoc
     Python script exports each draw to glTF/OBJ. Draws map to gear parts, which is what we want to
     see. Bone indices then refer to the skin palette, which can be matched to the recorder's
     skeleton by comparing palette matrices from the constant buffer with the recorded transforms.
   - Alternative: hook the engine's mesh resource after it loads (CPU-side copy of the `.mmb`
     payload) from the DLL and dump the raw bytes. These are named and complete, but the `.mmb`
     layout has to be reverse engineered (start from the Division/SOH Noesis scripts).
   - Effort: RenderDoc path 2–4 days to the first textured, skinned Na'vi in Blender. Risks: the
     engine may skin in compute and draw from transient buffers, so take the inputs of the
     compute pass. Meshlet/compressed vertex formats need decoding (SNORM/half/packed normals,
     possibly quantised positions with a scale in a constant buffer). Capture-file size is
     several GB, so follow the memory rules.
   - **Hook-safety note**: RenderDoc and our DLL both hook the D3D12/Vulkan layer. Test RenderDoc
     alone first, without our client.

3. **Viewer**: three.js page (local file, no server) that loads the glTF files from
   `_external/viewer-out`, with a bone list/hierarchy, a clip scrubber and part toggles. Optionally
   a "rider on mount" view that parents the recorded rider skeleton to the recorded mount saddle
   bone. 2–3 days. Blender plus a stock glTF viewer is enough until then.

Total for (c): about 1.5–2.5 weeks to skeleton + recorded animations + captured meshes in a viewer.
The recorder alone (about a week) already answers the rig and riding-pose questions.

What (c) can't give: the full library of clips that never play while you watch (you record what
you can trigger: idle, locomotion, mount/dismount, riding, emotes), and the authoring-level gear
graph data. For those, the animation graph and gear graph RE we already do is the source.

## 5. Recommended next steps

1. Decide explicitly that the TOC key stays out of scope (default here). If that ever changes,
   it is the user's call and needs to be documented. Galanthus would then cover unpacking.
2. RE spike (2–4 days): find the skeleton object behind `*(agent+0x1A8)` (bone count, name table,
   parent indices, local/model transform arrays). Document it in `docs/re/skeleton.md` with
   patterns, as for the other RE docs.
3. Implement `/rig dump` and `/rig rec` in the client (debug-only, writes to `_external/viewer-out`).
4. `tools/viewer/rig_to_gltf.py`: skeleton + samples → glTF. Verify in Blender.
5. RenderDoc spike: capture the local player standing still, find the body/hair/gear draws, write
   `tools/viewer/rdc_export.py` (RenderDoc Python API → glTF with joints/weights).
6. three.js viewer page in `tools/viewer/web/`.

## 6. Ground rules for the tool

- Game folder is read-only. All output goes to `_external/viewer-out/` (gitignored via `_external`).
- Never commit or share extracted meshes, textures, captures or recordings.
- No key extraction or decryption of protected data. No Ubisoft network access.
- Heavy scripts run under `systemd-run --user --scope -q -p MemoryMax=4G -p MemorySwapMax=0`.
  Large files are mmapped.

## 7. Files

- `tools/viewer/sdf_probe.py`: read-only TOC/data layout probe (produced the numbers in §1).
