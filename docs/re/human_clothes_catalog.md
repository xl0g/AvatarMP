# Every human NPC outfit: where the game lists them and how to enumerate them (static, 2026-12-17)

Goal (user, issue #3 follow-up): the played human's creator (`resources/roleplay`, `Human.getParts()`)
must offer **all** the clothes human NPCs wear, not only the 67 names `ScanLookCatalog` finds in memory
(trace 2026-12-16: "human look: catalog scanned (67 names, scan 1)"). Second: change clothes in place
(docs/re/human_clothes_inplace.md).

Static only, nothing below was run. Addresses are for the **current build 6afc9cd7**
(`_external/re/new/afop_dump.exe`); the code was read in Ghidra on the old build (old VA in brackets).
Data addresses did not move between the builds (checked: every string/table below reads the same in
both dumps). **[code]** = read in decompiled code, **[inferred]** = deduced, **[file]** = read in a file
on disk (Hunter asset list, viewer export, trace).

## 0. Summary

- **The game's list of an NPC's clothes is its NPC graph**: the NPC config's `+0x108` string, e.g.
  `blue/graph objects/gear/res_mechanic_1_m_npc.mgraphobject`, is a node-graph document
  (`nodesById` / `connectionsById`). Its "variant" nodes list gear graph objects by `filepath`, each with
  a weight and 5 criteria masks (skin tone, head, hand, persona, NPC class). Every listed file is itself
  a node-graph document, read recursively. **[code]**
- **The game reads that whole tree synchronously, by path, from the archives**, every time it draws a
  look: tree init `0x141AC1B80`, load `0x141E27020(tree, path)` (recursive, through `LoadFile`), draw,
  destroy `0x141AD83B0`. So **we can enumerate every outfit of every NPC config at runtime without
  spawning anything and without the parts being loaded**: run the game's loader on each human config's
  NPC graph and walk the parsed tree (§2). **[code; to verify live]**
- The roots: all NPC configs are in memory (the config database already dumped to `npc_configs.txt`):
  1809 configs, of which ~119 `human_*` plus the `rda_soldier_*`, `rda_human_*`, `rda_character_*`,
  `resistance_soldier_*`, `rda_skelsuit_*` families. Filter on the config's `+0x1A0` metrics name
  (`metrics_human`, read live in play_as_human.md §10.1) and drop ampsuits/vehicles/turrets.
- **Valid together** is in the data: the variant masks (§1.4) say which skin layers go with which skin
  tone (`ethcau ethsas ethafa ethhis etheas ethmie`), which hair goes with which head gear (`headna
  headha headch`), and the tree's nesting says which top goes with which body build. The walker must
  keep the parent→child edges and the masks, not only the names.
- **No display names or icons exist** for human NPC gear: it is not an item (no `g_rst_*`, `hmn_*`,
  `g_rda_tro_*` in the 4716-type item catalog **[file]**). Labels must be generated (§5).
- **Named characters** (Mercer, Harding, Cortez, Deluca...) are `cus_NN` "custom" NPCs whose head, body
  gear and hair are separate graph objects (`cus_09_npc` → `cus_09_gear`, `cus_09_head`, `cus_09_mask`,
  live); 17 custom heads are human-skinned **[file, bone sets]**. They can be reused in a player look like
  any part (§6), as long as they are on the same human rig.

## 1. Where the game lists human clothes [code]

### 1.1 NPC config → look

`0x14370A3B0(config, charEntry, u8 npcClass, desc, seed)` [old `0x14370A3D0`], called from the ghost
loader step `0x1441918B0` [old `0x1441918D0`] (the job that builds an NPC's visual before its client
agent exists):

| config offset | use |
|---|---|
| `+0xF8` | rig string (engine string), copied into the visual descriptor `desc+0x00` |
| `+0x1A8` u8 | fixed visual: only the rig, no NPC graph |
| `+0x1A9` u8 | rig from the character entry (`0x142A68F80` = `charEntry+0x260`, the type's rig, play_as_human.md §10.2) instead of `+0xF8` |
| `+0x290` u8 | keep the descriptor's rig |
| **`+0x108`** | **NPC graph path** (engine string); empty = no draw |
| **`+0x118`** | **criteria distribution**, 16 floats (§1.4) |
| `+0x158` | read by the ghost loader next to the draw (`0x1441E5F10`), not followed |
| `+0x1A0` | metrics set name, `metrics_human` / `metrics_navi` [live, play_as_human.md] |
| `+0x378` | config name (kConfigName in server_world.cpp) |

`charEntry+0x10` and `+0x20` (two strings) are added to the dresser when non-empty (`0x1436F0850`).
Then `0x1437796D0(npcGraph, distribution, npcClass, &desc.parts, &ids, seed)` [old `0x1437796F0`]
draws the parts into `desc+0x18` (an engine-string array: what ends up at `clientAgent+0xAE8`) and a
second list of 16-byte ids (hair caps from the hair-cap map, type-9 picks, §1.3) given to the dresser
(`0x144186B90`), kept at `clientAgent+0xAF8` (count `+0xB00`) and re-applied by `BuildVisual`.

`0x1437795C0(npcGraph, &parts)` [old `0x1437795E0`] is the same draw with the default distribution and
a random seed: one call = one random look of that NPC graph.

### 1.2 The NPC graph is a document read by path

`0x1437796D0`:
```
tree = local object (≥ 0x68 bytes)          0x141AC1B80(tree)       init [old 0x141AC1B60, a VMP thunk]
                                             (also loads myNPCHairCapMappingData / myHairToHairCapMapping
                                              from the settings database into tree+0x00)
0x141E27020(tree, npcGraphPath)              load [old 0x141E27000]
criteria = 0x141D13A00(tree, 0, distribution, &criteria)  [old 0x141D139E0, thunk]: draws 4 criteria
criteria[4] = npcClass
seed ? seed : 0x14324A7D0()                  random seed
0x141D12940(tree, path, &criteria, &rng, parts, ids)  draw [old 0x141D12920] → 0x141D129A0 (recursive)
0x141AD83B0(tree)                            destroy [old 0x141AD8390, thunk]
```

`0x141E27020(tree, path)`: find-or-insert `path` in the map at `tree+0x50` (`0x141AE0C30`; lock
`tree+0x60`); if new, open the file with `0x1432169C0(doc, path)` [old `0x1432169A0`] = stream ctor +
**`LoadFile(stream, path, 1)` `0x1432E7430`** + document parse (`0x143286E10`): a **synchronous read
through the archive manager**, the same API `assets save` uses (asset_streaming.md §2b). The document
has two readers (keyed text-like and indexed binary, chosen by the first byte); which one these files
use is not known **[live check]**. Keys read (strings in the dump):

| key | VA | stored |
|---|---|---|
| `connectionsById` | `0x145C8EB38` | record `+0x00` array of 16-byte connections, count `+0x08` |
| `nodesById` | `0x145C8EB48` | record `+0x10` array of 0x50-byte nodes, count `+0x18` |
| `uid` | `0x1457AE208` | node `+0x00` id; type-9 variant `+0x10` |
| `type` | `0x1457AD098` | node `+0x04` (u8 enum) |
| `selectionprobability` | `0x145BD2EC8` | node `+0x28` float, default 100.0 |
| `usecriteria` | `0x145BD2EE0` | node `+0x2C` u8 |
| `hasnodeentries` | `0x145C8EB58` | node `+0x2D` u8 |
| `percentage` | `0x145C8EB68` | variant `+0x20` float (weight) |
| `filepath` | `0x1457FC200` | variant `+0x00` engine string; **the loader recurses into it** |
| criteria names | `0x148E05418...` | variant `+0x24..+0x28` bit masks (§1.4) |

So after `0x141E27020(tree, root)` the map at `tree+0x50` holds **every graph reachable from the NPC
graph**, each parsed: entries 0x18 bytes `{engine string path, record*}` (count `tree+0x58`, then the
hash chains), record 0x20 bytes `{connections*, u32 n, u32 cap, nodes*, u32 n, u32 cap}`.

Node (0x50): `+0x00` i32 id, `+0x04` u8 type, `+0x08` (type 6: list), **`+0x18` variants\***, `+0x20`
u32 count, `+0x28` float selection probability, `+0x2C` u8 use criteria, `+0x2D` u8 has node entries,
`+0x40` engine string. Variant (0x30): `+0x00` filepath (engine string), `+0x10` uid (type 9), `+0x20`
float weight, `+0x24` ethnicity mask, `+0x25` head mask, `+0x26` hand mask, `+0x27` persona mask,
`+0x28` NPC-class mask.

### 1.3 The draw (`0x141D129A0(tree, path, criteria, rng, parts, ids)`)

Looks the graph up (`0x141D355D0(tree+0x50, path)`), walks its nodes:

| type | what the draw does [code] | meaning [inferred] |
|---|---|---|
| 1 | key += `+root`, emit, stop | body/root graph (`human_character_01...+root+d`) |
| 2 | flag | the graph has drawable content |
| 3 / 4 | node ids without a connection of pin 8 / 0x3EC (`connections`) collected | mesh/material slots left unbound |
| 5 | **variant pick**: fires with probability `+0x28`/100; weighted pick over the variants (`+0x2C` set: only variants whose 5 mask bits match the criteria); the picked `filepath` is drawn recursively as its own part; if `+0x2D`, key += `+o<node id>` | **an outfit slot** (skin layer, top, bottom, mask, hair...) or an optional piece inside a gear graph |
| 6 | collected (id, node) | sub-graph links |
| 7 / 8 | flags | |
| 9 | weighted pick of a **uid** (variant `+0x10`, no file) appended to the id list | material / override choice |

A graph is emitted as one part when it has a type-1 node, or a type-2 node plus unbound 3/4 or a 7/8
node (`0x141E39A80`, not read): the key is `path [+root] [+o<id>...] +d`. That is the exact string format
in `clientAgent+0xAE8` (`gear/g_rst_upperbody_02a.mgraphobject+d`, human_looks.md). **A gear graph with
optional nodes has several keys** (`...+o12+d`, `...+o12+o15+d`): the catalog must list them.

A picked variant whose path is in the hair-cap map (`tree+0x00`, `0x141D37870`) adds its mapped id to
the id list (hair swapped for a cap under head gear **[inferred from the names]**). `WriteLookList`
rewrites only `+0xAE8`: the NPC's own ids at `+0xAF8` stay, which may pair a drawn hair cap with our
hair choice **[inferred; check a masked config]**.

### 1.4 The five criteria [code for names, order and draw; meaning inferred]

Distribution `config+0x118`: 16 floats. `0x142C7F2A0` [old `0x142C7F280`, thunk] draws one index per
group by weight; the 5th criterion is the `npcClass` argument.

| criterion | weights | names (bit = position) | mask |
|---|---|---|---|
| 0 ethnicity | `+0x00..+0x14` (6) | `ethcau ethsas ethafa ethhis etheas ethmie` (`0x145FBD0B0..`) = the gear tones `cau sas afr his eas mid` | `+0x24` |
| 1 head | `+0x18..+0x20` (3) | `headna headha headch` | `+0x25` |
| 2 hand | `+0x24..+0x28` (2) | `handna handch` | `+0x26` |
| 3 persona | `+0x2C..+0x3C` (5) | `persta perbra perdef perfea perhun` | `+0x27` |
| 4 NPC class | argument | `npcsta npclig` | `+0x28` |

The ghost loader passes `npcClass = (loader+0x40 == 0)`. `0x141D13A00(tree, override, ...)` can force a
group to one value (override byte 0 < 5: persona, byte 1 < 7: ethnicity); the game passes no override.

## 2. Enumerating everything at runtime (plan)

### 2.1 Roots

Iterate the config database (`*(ServerRealm)+0x98`, entries 0x18 `{guid, config*}` at `+0x10`, count
`+0x18`; `DumpConfigDatabase` in `game/server_world.cpp` already does it). Keep configs with
`+0x1A0 == "metrics_human"` and a non-empty `+0x108`; drop names with `ampsuit`, `samson`, `scorpion`,
`dragon`, `turret`, `wyvern`, `hellhound`, `camera`, `cart`, `hornet`, `helicopter`, `sentry`,
`targetdummy`. Deduplicate `+0x108` (many configs share an NPC graph). Also keep the config name and
`+0xF8` (rig) per root: a part must go on a body of the same rig.

### 2.2 Walk (game module, one function)

```cpp
alignas(16) uint8_t tree[0x100] = {};
SDK::Call<void(void*)>(TreeInit /*0x141AC1B80*/, tree);
SDK::Call<void(void*, const char*)>(TreeLoad /*0x141E27020*/, tree, rootPath);   // reads every file
auto *map = reinterpret_cast<EngineMap*>(tree + 0x50);   // {entries*, u32 count, u32 cap}
for (i < map->count) {
    const char *graph = EngineStringText(entries + i*0x18);
    Record *r = *(Record**)(entries + i*0x18 + 0x10);     // may be null: file missing/unparsed
    for (node in r->nodes[0 .. r->nodeCount]) {             // 0x50 each
        if (node.type == 5) for (v in node.variants[0 .. node.count])   // 0x30 each
            emit(graph, node.id, node.prob, node.useCriteria, node.hasEntries,
                 EngineStringText(&v), v.weight, v.mask[0..4]);
        if (node.type == 5 && node.hasEntries) emitOption(graph, node.id);
        if (node.type == 1) markRoot(graph);
    }
}
SDK::Call<void(void*)>(TreeDestroy /*0x141AD83B0*/, tree);
```

Output per root a JSON (`AvatarMP/human_catalog.json`): graphs, their slots (type-5 node id → variants
with weight and masks), optional nodes, root flag, and the edge graph→variant. The part list the
creator offers is the set of **leaf** graphs (graphs with type 1/2 content), each with its possible
`+o` keys; the slot they come from gives the category (skin / top / bottom / mask / hair / head /
full outfit). All registry entries: TreeInit, TreeLoad, TreeDestroy (CODE with bytes), §8.

Cheaper first test (no struct walking): call the draw `0x1437795C0(root, &parts)` N times per root and
collect the distinct part keys. It needs only an engine-string array (as `WriteLookList` builds); with
~200 draws per root it finds every variant of weight ≥ 1 % per slot, but not the rarer ones and no
structure.

### 2.3 Threading and cost [inferred]

- The game runs the load+draw in the ghost loader job (a loader thread: our BuildVisual hook ran on one,
  human_looks.md §3) and in `0x1438DB930` (a graph-visual entity component). Nothing in it touches the
  world: safe off the main thread as long as the archive manager is up (world loaded).
- Each file is a synchronous archive read (small documents). A full walk is a few hundred reads: do it
  once per session on a worker thread after the world is in, write the JSON, then `Human.getParts()`
  answers from it. Never during boot (docs: no reload during boot).
- The tree holds only parsed documents, not meshes or textures: nothing is streamed, nothing stays.

### 2.4 Not used

The archive index (`sdf.sdftoc`) is encrypted on disk; decrypting it or reading its in-memory copy is
out of scope (docs/tools/model_viewer.md §5). Not needed: the NPC graphs reach every human outfit an
NPC config can wear.

## 3. What the files on disk already show [file]

`_external/hunter/assetlist.txt` (Hunter's list of the 266,467 assets it reads; meshes, textures,
animations, **not** graph objects) gives the **mesh** side, a cross-check for the walker:

| family | meshes | graph objects seen live |
|---|---|---|
| resistance tops `gear/npc/rst/upperbody` | `g_rst_upperbody_01a 01b 02a 02b 03a 03b 03c 04a 04c 05a 05b 05c`, `res_cus_89/90/99`, `g_res_cus_97` | also `01c 02c 04b` (texture variants of a shared mesh: `04c_d.dds` sits under `04a/`), and the skin layers `g_rst_upperbody_NN_<tone>_m` (no mesh of that name) |
| bottoms `rst/lowerbody` | `g_rst_lowerbody_01 02 03a(_f) 04 05`, `03b 03c 04b 04c` textures, belt `03a`, `res_cus_89/90/97` | `g_rst_lowerbody_01..05, 03a 03c 04c` |
| masks `npc/gen` | `g_hmn_mask_01 02_f 02_m 03_f 03_m 04 05` | also `g_hmn_mask_02_m_forced` |
| hair `npc/human/hair` | `hmn_hair_01..10`, female `npc_human_hair_01_f` | `hmn_hair_08a` |
| heads `npc/human/head` | male `hmn_head_{afr,cau,eas,his,mid,sas}_m_01`, `his_m_02`, `hmn_head_01_m`, `01_pilot_m`, `cus_89_head`; female `hmn_head_{afr,cau,eas,his,mid,sas}_f_01`, `eas_f_02`, `mid_f_02`, `hmn_head_01_f`, `cus_86_head` | none by name: the head comes inside the skin layer or the body graph **[inferred]** |
| body | `npc/human/body/male/hmn_body_01_m`, rig `npc/rda/male/ca_rda_trp_01` | `character/human_character_01` |
| RDA troopers `gear/npc/rda/trooper` | `g_rda_tro_head_01_m`, `upperbody_01_m 02_m 02_f 03_m 03_f 04_m`, `lowerbody_01..04_m`, flashlight | |
| RDA AMP pilots `rda/amppilot` | `g_rda_amp_pilot_fullbody_01_m/_f(_nohead) 02_m`, arms | |
| custom (named) | §6 | `cus_09_gear/head/mask` |
| TAP children, `rnf`, `gen` loincloths | Na'vi | |

`_f` meshes exist for heads, masks, `lowerbody_03a`, trooper tops, pilots: female humans are drawn from
their own graphs (female configs: `human_resistance_cook_female1`, `mechanic_female1/2`,
`medic_female1`, `rda_soldier_grunt_*_female`...). The walker gives their parts and body.

## 4. Valid combinations

- **Skin tone**: skin layers (`g_rst_upperbody_NN_<tone>_m`) are variants with an ethnicity mask; heads
  probably too. A look takes one tone for all of them **[inferred from the masks; check in the walk]**.
- **Build**: a top `g_rst_upperbody_NNx` fits the skin layer `NN` (roleplay `topBuild()`); in the data
  this is either a nested "set" graph per build (the walk shows the edge) or two independent slots with
  the build only in the names. Use the edges when present, the names otherwise.
- **Head gear and hair**: `headna/headha/headch` masks on hair and mask variants, plus the hair-cap map
  (§1.3); a player look with a mask/hat should use the hair variant the masks allow, or the hair cap.
- **Gender**: separate graphs (`_f`), separate body; never mix.
- **Rig**: config `+0xF8`. All the generic human parts sit on `ca_rda_trp_01` **[inferred: the rig of
  `human_resistance_male`, live]**; record the rig per root and offer a part only for its rig.
- `npcClass` (`npcsta`/`npclig`) and persona masks restrict variants per NPC kind; the creator can
  ignore them (any variant is a valid mesh on that body).

## 5. Names and icons for a picker

No localized names (the NPC gear graphs are not item types). Options:
- generated labels from the name grammar: family (`rst` resistance, `rda_tro` trooper, `hmn` generic
  human, `cus_NN` named), slot (upper/lower/mask/hair/head), build `NN`, variant letter, tone;
- a colour swatch: the `_d` texture's mean colour is in the STF tail (4 halfs, asset_streaming.md §2b),
  readable with `assets save` / `LoadFile`;
- thumbnails rendered locally from the Hunter exports (`_external/viewer-out`, never shipped).

## 6. Named characters [file + inferred]

Custom heads classified by their bone sets (`viewer-out/index.json`; the human and Na'vi heads differ
by their `*_upperArm_expand04` bones): **human**: `cus_03, 09, 12, 13, 18, 84, 85, 86, 87, 88, 89, 90,
96, 97, 99, 100, 101`; Na'vi: `cus_01, 02, 04..08, 10, 11, 14..16, 18_avatar, 20, 22..82` (heads only
from 22 up), `92, 98`, `cus_102..108_dlc2`. Their folders hold separate meshes for head, gear, hair, mask
(`cus_03_gear/_hair/_head`, `cus_12_gear/_hair/_head`, `cus_87_head` + `res_cus_87_gear(_gasmask)`,
`cus_101_head` + `cus_101_upperbody`, ...).

Skeleton fit **[file: bone names of the Hunter exports]**: every bone of the generic parts
(`g_rst_upperbody_02a/05b`, `g_rda_tro_upperbody_02_m`) and of `res_cus_86/96/100_gear`, `cus_85_gears`,
`cus_88_body`, `cus_101_upperbody` is in the generic human body+head skeleton (`hmn_body_01_m` +
`hmn_head_cau_m_01`); `cus_03/09/12/13/18_gear` add 10-25 % bones of their own (dangling pieces), and
`cus_09_gear` is known to draw on `human_resistance_male` (live). So the named humans' gear is built for
the same body as the generic parts **[inferred]**.

Named configs to walk: `rda_human_villain(_b)` (Mercer **[inferred from the name]**),
`rda_human_general`, `human_rda_harding`, `human_resistance_albacortez`, `human_resistance_louisdeluca`,
`rda_character_osano`, `rda_character_weisler`, `rda_character_sami_tapteacher`, `rda_human_bukowski`,
`dlc3_resistance_priya`, `human_resistance_boundless_one`, `human_resistance_secondfront_questgiver`,
`human_tap_scientist_male1`. Their `+0x108` NPC graphs will name the `cus_NN_*` graphs; by analogy with
`cus_09_npc` (live: `cus_09_gear`, `cus_09_head`, `cus_09_mask` + `human_character_01` body) each piece
is its own graph object, usable in a player's part list. Playing a named character = the same look list
(`look set`), or the human player spawned from that config if its rig differs.

## 7. In-place change

See docs/re/human_clothes_inplace.md.

## 8. Addresses (build 6afc9cd7)

| what | new | old (read) |
|---|---|---|
| look from config `(config, charEntry, npcClass, desc, seed)` | `0x14370A3B0` | `0x14370A3D0` |
| draw from NPC graph `(path, dist*, npcClass, parts*, ids*, seed)` | `0x1437796D0` | `0x1437796F0` |
| draw with default distribution `(path, parts*)` | `0x1437795C0` | `0x1437795E0` |
| tree init `(tree)` (thunk) | `0x141AC1B80` | `0x141AC1B60` |
| tree load `(tree, path)` recursive | `0x141E27020` | `0x141E27000` |
| tree destroy `(tree)` (thunk) | `0x141AD83B0` | `0x141AD8390` |
| find-or-insert path in `tree+0x50` | `0x141AE0C30` | `0x141AE0C10` |
| find graph record `(map, path)` | `0x141D355D0` | `0x141D355B0` |
| hair-cap map index `(tree, path)` | `0x141D37870` | `0x141D37850` |
| criteria from distribution (thunk) | `0x141D13A00` | `0x141D139E0` |
| criteria draw `(dist*, out*)` (thunk) | `0x142C7F2A0` | `0x142C7F280` |
| draw entry / recursive | `0x141D12940` / `0x141D129A0` | `0x141D12920` / `0x141D12980` |
| random seed | `0x14324A7D0` | `0x14324A7B0` |
| open document by path `(doc, path)` | `0x1432169C0` | `0x1432169A0` |
| `LoadFile(stream, path, flags)` | `0x1432E7430` | `0x1432E7410` |
| ghost loader step (builds an NPC visual) | `0x1441918B0` | `0x1441918D0` |
| graph-visual component build | `0x1438DB930` | `0x1438DB950` |
| apply the id list to the dresser `(dresser, list*)` | `0x144186B90` | `0x144186BB0` |
| dresser add graph string `(dresser, str*)` | `0x1436F0850` | `0x1436F0870` |
| data: criteria name tables | `0x148E05418` (6), `0x148E05448` (3), `0x148E05460` (2), `0x148E05470` (5), `0x148E05498` (2) | same |

Thunks (`E9` into `0x14D`..`0x151` VMP code): register them as CODE with their 5 bytes masked, or
resolve them through the call sites (`0x1437796D0` calls TreeInit at `+0x39`, TreeLoad at `+0x94`,
TreeDestroy at `+0x15D`).

## 9. Live checks (exact)

1. `assets save "blue/graph objects/gear/cus_09_npc.mgraphobject" cus09npc` then the same for
   `res_mechanic_1_m_npc`: is the document text or binary (first bytes), and does it name
   `gear/cus_09_gear.mgraphobject`? Confirms §1.2 without calling new code.
2. Console call of the cheap path: `0x1437795C0("blue/graph objects/gear/res_mechanic_1_m_npc.mgraphobject",
   &list)` ×20 on a worker or the console thread; print the list each time. Expect 6 parts, varying.
3. The walker (§2.2) on the same root: compare its leaf set with the union of 200 draws; then on every
   human root; log counts per root and the total distinct leaves (expect several hundred).
4. For one named config (e.g. `rda_human_villain`): print `+0x108`, `+0xF8`, `+0x1A0`, then walk it.
5. Pick a part found only by the walk (never loaded this session) and `look set` it on a spawned human:
   it must draw (the parts are streamed by the normal build).
