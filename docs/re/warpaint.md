# Warpaint (face and body paint) (2026-12-08) [code + file]

Goal (user): a player paints their own warpaint with a brush (a web page with a canvas over the body/face UV
layout) and every player sees it on that character. This doc covers how the game draws warpaint and how to
put a texture of ours there for each player.

Addresses are from the dump `_external/re/afop_dump.exe` (VAs as in the other docs). Tags: [code] read in
the decompiler, [file] read from game or exported files, [inferred] deduced but not tested, [live] not done yet.

## 1. Slots and items [code + file]

Equipment slot enum (string in the exe: `ArmRight, Head, ... Knife, CustomizationHeadMesh, ...`), customization
part, and its data kind (`0x1428CFA70(type)` switches on `type+0x130`):

| Slot | Name | Kind | Items (item_catalog.txt) |
|---|---|---|---|
| 0x14 (20) | CustomizationSkinPatternTexture | 1 texture | |
| **0x16 (22)** | **CustomizationWarpaintPatternFaceTexture** | **1 texture** | 55 (`item_customization_player_warpaint_face_001..022`, `_mtx_pack*`, `bodypaint_face_*`, dlc3, 9 `npc_`) |
| **0x17 (23)** | **CustomizationWarpaintPatternBodyTexture** | **1 texture** | 72 (`..._warpaint_body_001..`, 9 `npc_`) |
| 0x18 (24) | CustomizationWarpaintColor | 2 colour | 67 (4 colours, docs/re/customization_colors.md) |
| 0x19 (25) | CustomizationWarpaintMask | **3 flag** (1 byte, not a texture) | 49 (`rnf_cus_27_body_warpaintmask`...: NPC outfits) |
| 0x1A (26) | CustomizationBioluminescencePatternTexture | 1 texture | 15 |
| 0x1B, 0x1C | HairCapTexture, FaceBaseNormalTexture | 1 texture | |
| 0x1F (31) | CustomizationMaximusWarpaintTexture | 5 texture + colour | 13 |

Kinds: 0 mesh (0x10, 0x12), 2 colour (0x11, 0x13, 0x15, 0x18, 0x1D), 3 flag (0x19), 4 audio (0x1E), 6 other.

## 2. What a warpaint item holds [code]

`itemType+0x1A8` customization data (0x60, vtable `0x146456EC0`, serializer `0x144459F90` → `0x1440DBBE0`):

| Offset | Field | Kind |
|---|---|---|
| +0x30 | `myTextureData` (0x50, serializer `0x14411BE10`, ctor in `0x14403EC70`) | 1, 5 |
| +0x38 | `myExtraTextureData` (0x90, `0x142950750`) | 1, 5 |
| +0x40 | `myColorData2`, +0x48 `myColorRoughness` | 2, 5 |
| +0x50 | `myFlagData` (u8) | 3 |
| +0x58 | `myAudioSwitchData` | 4 |

`myTextureData`, **texture paths as engine strings** (16 bytes; heap `char*` when byte 15 is set, else inline):

| Offset | Field | Default |
|---|---|---|
| +0x00 | `myBodyTexture` (string) | empty |
| +0x10 | `myHeadTexture` (string) | empty |
| +0x20 | `myFPSArmsTexture` (string) (first-person arms mesh) | empty |
| +0x30 | `myScale` float2 | 1, 1 |
| +0x38 | `myUVOffset` float2 | 0, 0 |
| +0x40 | `myOpacity1` float | 1 |
| +0x44 | `myOpacity2` float | 1 |
| +0x48 | `myBioluminescence` float | 0 |

`myExtraTextureData` = `myBodyTexture`, `myHeadTexture`, `myFPArmsTexture` (+0x00, +0x30, +0x60), each
`{myColorTexture, myNormalTexture, myMaterialTexture}` (`0x142949680`): 9 path strings.

## 3. The game's textures [file]

The Hunter asset list (`_external/hunter/assetlist.txt`, paths without extension; in game `.dds` = STF) has:

- `blue/baked/characterart/player/body/shared/paint/p_<set>_body_paint_<nn>_m`, `..._arms_paint_<nn>_m`
  (sets `res rnf tmp vlt sar`, `mtx_*`; nn `01..03`, `04a..05d`), and a few `p_tmp_head_paint_0x_m`.
- `blue/baked/characterart/player/head/shared/paint/p_<set>_head_paint_<nn>_m` (19).
- Close by: `.../body/shared/pattern/p_*_{body,arms}_pattern_0x`, `.../head/shared/pattern/`,
  `.../bioluminescence/`; the bodies `.../body/{male,female}/p_body_01_{m,f}/textures/p_body_01_{m,fp_m}_{d,n,m,e}`.
- NPC paint: `blue/baked/characterart/npc/custom/cus_NN/textures/cus_NN_body_paint_m`.

So a warpaint is a `*_paint_*_m` **mask**, one per mesh: body, first-person arms and head [file]. A body item
is probably body + arms paths and a face item a head path [inferred]. The game folder's archives are
encrypted (docs/tools/model_viewer.md), so **no paint mask was decoded**: format, size and channels must come
from a live `assets save` (section 7). Reading those paths only gives the folder layout, not the mapping from
items to textures.

What the mask probably holds [inferred]: the slot 24 item has 4 colours plus 4 roughness values
(`myColorData2`, `myColorRoughness`, `myRoughness1..4`, `myMainColorIndex`), and the paint is a separate
`_m` texture. So each mask channel is probably the coverage of one of the 4 colours: RGBA, or RGB plus a
fourth colour some other way. Gear `_m` textures are BC1 (format 285), but that does not say what a paint
mask uses.

## 4. UV layouts [file]

From the Hunter Cast exports (`_external/viewer-out/models/blue/baked/characterart/player/...`):

| Mesh | Model | Verts / tris | UV |
|---|---|---|---|
| `Body` | `p_body_01_m` | 10573 / 18952 | 0..1, atlas: torso front/back, arms, legs, hands, feet |
| `Body` | `p_body_01_f` | same | **same layout as male** (filled-area IoU 1.000 at 1024²) |
| `head` | `p_head_01_m` | 12682 / 23860 | 0..1, one front-facing unwrap (face in the middle, ears at the sides) |
| `head` | `p_head_02..10_m`, `p_head_01..10_f` | 12680-12682 | **same layout for every head** (IoU 1.000) |
| `Body_FP` | `p_body_01_fp_m` | 7236 / 12176 | its own layout (first-person arms) |

So one body canvas and one head canvas cover every character. **The face is a separate texture from the body.**
V runs top-down as stored (DirectX; `tools/viewer/web/cast.js` flips it for three.js).

Templates for the page (scratchpad, 1024²): `uv_body_m.png`, `uv_head_m.png`, `uv_body_fp_m.png` (wireframes),
`mask_body.png`, `mask_head.png`, `mask_body_fp.png` (filled areas; 75.7 % / 95.3 % / 81.4 % of the
canvas), from `castuv.py` / `uvmask.py`.

## 5. How a character applies it [code]

Dresser = `clientAgent+0xA88` (vtable `0x146193A68`, docs/re/human_looks.md):

| Offset | What |
|---|---|
| +0x30 / +0x40 | colour / roughness maps, by slot |
| **+0x50** | **texture map**: `{entries*, u32 count, u32 capacity}`, entry 0x40 = `u32 slot`, value at +0x08 |
| +0x60 | extra texture map (9 handles per slot) |
| +0x70 | flag map (u8 per slot) |
| +0xC0 + slot·0x28 | worn slot record: +0x00 graph name string, **+0x10 item type**, +0x20 u8 active |
| +0x5F0..+0x67F | 9 default paths used when an extra texture path is empty |
| +0x680 | lock (`0x1432DDA70` lock, `0x1433083A0` unlock) |

Texture map value (0x38 bytes, written by `0x1437ABBE0`):

| +0x00 | +0x08 | +0x10 | +0x18 | +0x20 | +0x28 | +0x2C | +0x30 |
|---|---|---|---|---|---|---|---|
| head texture | body texture | FP arms texture | scale f2 | UV offset f2 | opacity1 | opacity2 | bioluminescence |

These are **texture resource handles** (refcount u32 at +0x08; release `0x143261190(obj)`), not paths.

The steps:

1. **Rebuild** `0x14381B6E0(dresser)` (`40 55 53 41 55 48 8D 6C 24 B9 48 81 EC D0 00 00 00 48`), under the lock:
   - `0x1437ABBE0(dresser)` (`48 89 4C 24 08 55 53 41 56 48 8D 6C 24 B9 48 81 EC F0`): for every worn item type
     in slots 0x10..0x1F (`0x14377FC50`: the records' +0x10) of kind 1 or 5 with `myTextureData`, the entry for
     its slot (find-or-insert `0x1436C4B20(dresser+0x50, &slot)`) gets head/body/arms =
     **`LoadTexture(path)`** of +0x10/+0x00/+0x20, then scale, offset, opacities and bioluminescence are copied.
   - The colour, flag and extra-texture maps are rebuilt next (`0x1437A97B0`).
2. **Copy into the character graph**: `0x1436F4A70(dresser, graphInstance)`
   (`48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 20 48 8D 99 80 06 00 00 48 8B F1`). graphInstance =
   `*(*(clientAgent+0x9D8)+0x18)`. Its variables are at **graphInstance+0x108** `{entries*, u32 count, u32 cap}`,
   0x20 bytes each, with the type descriptor at +0x18. The texture map is the variable with descriptor
   **`0x148E220A0`** (copy `0x143698270` → `0x1436C1270`), colours `0x148E220E0`, extra textures
   `0x148E220C0`, roughness `0x148E22100`, flags `0x148E22120`. **These are the per-wearer copies.**
3. **Graph node** `Blue/Customization/Get Customization Slot Texture Data` (node vtable `0x146484420`,
   instance vtable `0x146484198`, exec **`0x1441D0D80`**): it looks the slot up in the graph's texture map
   variable (hash `slot·0x9E3779B97F4A7C19`, high half xor low half, modulo `2·cap-1`) and outputs head/body/arms
   texture, scale, offset, opacity1/2 and bioluminescence. The node graph (in the character's
   `.mgraphobject`, data) then binds them to the skin material. Which material parameter they feed is not
   visible in code [inferred: the skin shader].

Callers of the rebuild: `0x144219990` (inside the visual build `0x1437A6D60`: rebuild, then copy),
`0x15292BDE0` (graph setup `0x143707820`), `0x15129B6E0`, `0x152939B20`. Taking an item off:
`0x1442269D0` → `0x1438021C0` drops the slot from the maps and the graph copy (not for slots 0x11 and 0x15).
Equip goes through the dresser (`0x143737D40`) and then a rebuild [inferred from the colour features: wearing
the item again refreshes them, docs/re/customization_colors.md].

`LoadTexture` = **`0x143076E80(out*, const char* path, flags, 0)`** (`44 88 4C 24 20 55 56 41 54 41 55 41`).
It looks the path up in the texture cache (map `0x148E0CA38`, lock `0x148E0CA08`): **a path already loaded
returns the same texture** (refcount +1); otherwise it loads the path. An empty path gives null. Flags: 0 from
script contexts; `0x1437ABBE0` passes 2 when TLS+0x561 is set; bit 3 skips the cache. The texture comes in
through the IO pick and disk open hooked by asset_override, so a path served by us loads [inferred from props
and gear textures, asset_streaming.md 2c].

So **the item is read when the maps are rebuilt (equip, visual build, respawn), and the texture is cached by
path**. Changing the item type later does nothing until a rebuild, and a rebuild with the same path gets the
cached texture back.

Side note for `game/customization.cpp`: its colour "array vtable `0x148E220A0`" is the descriptor at +0x18 of
the graph's **texture** variable, which sits just before the colour variable in the list. The colour copies are
reachable without a memory scan: `*(*(agent+0x9D8)+0x18)+0x108`, the variable with descriptor `0x148E220E0`
[code; not tested].

Also seen: `myPreviouslyAppliedBodyWarpaint / HeadWarpaint / Color / Mask / MaxWarpaint` in a character state
block (ctor `0x140FB1170`, +0xF0..+0x100): probably the warpaint kept across Maximus mode switches. Not needed.

## 6. Ways to put our texture on one player

| | Route | How | Limits |
|---|---|---|---|
| a | carrier + its game path served | each painter gets an unused warpaint item; every client maps that item's mask path to the painter's file (`assets map`) | the path is cached: **a repaint is not seen** while anyone wears the item (and for minutes after); items may share mask paths; NPCs wearing the item change too; carriers ≤ ~45 face / ~60 body |
| b | carrier + new path in its item type | every client writes the carrier's `myTextureData` strings (client realm item type, as `setItemColors`) to a path of ours with a **version in it** (`amp/warpaint/<player>_<ver>_body.dds`), served by asset_override, then rebuilds the wearers (re-equip, or `0x14381B6E0` + `0x1436F4A70`) | carriers as in (a); re-equip restarts the idle animation (colours doc), while rebuild + copy does not [inferred]; old versions stay cached until released |
| **c** | **per wearer, no carrier** | load ours with `0x143076E80(&h, ourPath, 0, 0)` and write `h` into the wearer's dresser map (`dresser+0x50`, slot 0x17 value +0x08 body, +0x10 arms; slot 0x16 value +0x00 head), then `0x1436F4A70(dresser, graph)` (or patch the graph's 0x148E220A0 variable). **Hook the return of `0x1437ABBE0`** and patch the registered wearers' entries again, so any rebuild (equip, respawn, visual build) keeps ours | no carrier limit, any number of painters; a repaint is a new versioned path plus a patch (no re-equip); refcounts: our map entry holds one reference, release the old handle; take the dresser lock |

**Recommended: (c).** It is the same pattern as the colour copies, with a clean pointer path and a single
hook point. The wearer should wear some item in the slot, so that the paint path in the graph is used and the
scale, offset and opacity are sane (or write scale 1,1, offset 0,0, opacity 1 into the value). Use (b) as the
fallback if writing handles turns out not to show.

The bytes reach clients as for resources (Framework file transfer). Send the page's compact paint (an
indexed PNG, a few KB) and encode the STF on each client, or send the STF (BC1 1024² with mips ≈ 683 KB, BC7 ≈
1.37 MB per texture).

## 7. What the page must produce

Known [file]: two canvases, **body** (the `Body` layout, male = female) and **head** (one layout for all 20
heads), UV 0..1 with V top-down, painted over `mask_body.png` / `mask_head.png`. First-person arms (`Body_FP`)
are a third layout, seen only by the painter in first person: either leave them empty or project from the
body canvas (same skeleton, nearest vertex) [inferred].

Unknown until a live dump, so keep the page's output **format-neutral**: per pixel, a colour index 0..4 (0 =
skin, 1..4 = the 4 colours of the worn slot 24 item, which our colour carriers can already recolour) plus a
coverage value. Store it at 1024² (or the game's size once known). The client encoder turns it into the game's
mask format:

- size and STF format (bits 0..9) of a real `p_*_body_paint_*_m` / `p_*_head_paint_*_m`;
- channel meaning: which channel picks which of the 4 colours, and whether coverage is soft (0..255) or hard;
- BC1 (`tools/stf/stf.py` writes it with a game template) or BC7 (`bc7` there) or BC4/BC5.

## 8. Live tests still needed

1. `assets save blue/baked/characterart/player/body/shared/paint/p_rnf_body_paint_01_m.dds wp_body01.dds` (and a
   `head/shared/paint/p_rnf_head_paint_01_m.dds`), then `python3 stf2png.py <file> <prefix>` (scratchpad decoder:
   it prints the format, size and entries and writes PNGs as BC1/BC4 or BC3/BC5): format, size, channels.
2. For 3 face and 3 body items, read the 3 path strings of `type+0x1A8 → +0x30` and scale, offset and opacity:
   which item fills which path, and whether body items also set a head path.
3. Channels: serve a mask with only R (then G, B, A) set under a worn paint item's path, and see which slot 24
   colour shows.
4. Route (c): write a handle into the live graph variable only, with no rebuild, to see whether it shows at once
   (it does for colours). Then hook `0x1437ABBE0`, re-equip and respawn, and check the paint survives.
5. A remote replica (observer side): the same patch on the replica's dresser and graph.

## 8. Live results (2026-12-08, game build 6afc9cd7) [live]

- Worn by the test character: body `item_customization_player_warpaint_body_014` -> `myBodyTexture`
  `blue/baked/characterart/Player/body/shared/paint/p_rnf_body_paint_01_m.dds`, `myFPSArmsTexture`
  `.../p_rnf_arms_paint_01_m.dds`, no head path; face `warpaint_face_001` -> head path
  `snowdrop/baked/sd_gn_default_black_d.dds` (the "none" option). Read on the **client realm** item type
  (worn handle `*(*(agent+0x210)+0xA8+slot*8)` +0x28 -> item, +0x08 -> type); `s itemtype` gives the server
  realm's object, whose +0x1A8 is something else.
- The mask (`assets save`): STF **format 327 = BC5**, 1024², 6 entries (1392 bytes of small mips, then
  4096..1048576), 1398223 bytes. **Two channels**: R and G are each the coverage of one paint layer. Decoded:
  the body UV atlas with the brush strokes (G on the arms, R and G on the torso).
- Full G (every BC5 block `00 00..` for R, `FF FF 00..` for G) painted the whole body in one colour of the
  worn slot 24 item; full R in another (darker) one; zero in both = no paint.
- **Route (b) works**: the type's `myBodyTexture` string pointer (`*(*(type+0x1A8)+0x30)+0x00`) set to a
  buffer of ours holding `amp/paint/<name>.dds`, that path mapped (`assets map`) to our STF, `s reequipforce
  23`: the game opened our file whole (small mips, then the 1.4 MB stream) and drew it. Writing back the
  pointer and re-equipping restores the game's paint.
- Serving our file under the game's own path does not work for a repaint: the texture stays cached by path
  (`assets reload` takes only the small mips from us; the big mips stay the cached ones).
- STF template: the game's header (0x4C bytes) and 19-byte tail kept, data replaced block by block.
