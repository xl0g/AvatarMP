# Modular human looks (2026-11-29) [code + live]

Goal (user): a human character who picks a skin, then clothes. Human NPCs are already modular in
the game: we only choose the parts.

## 1. What a human NPC is made of [live]

The client agent's visual is built from a list of gear graph objects at **`clientAgent+0xAE8`**
(`{engine string* data; u32 count; u32 capacity}`, 0x10-byte engine strings: heap pointer when the
byte at `+0xF` is set, inline characters otherwise). Examples, read live:

| config | parts |
|---|---|
| `human_resistance_male` (`cus_09_npc`) | `character/human_character_01+root+d`, `gear/cus_09_gear+d`, `gear/cus_09_head+d`, `gear/cus_09_mask+d` |
| `human_resistance_mechanic_male1` (`res_mechanic_1_m_npc`) | body, `g_hmn_mask_02_m`, `g_rst_lowerbody_02`, `g_rst_upperbody_02_sas_m`, `g_rst_upperbody_02a`, `hmn_hair_01` |
| `human_resistance_medic_male1` (`res_medic_3_m_npc`) | body, `g_hmn_mask_03_m`, `g_rst_lowerbody_05`, `g_rst_upperbody_04_his_m`, `g_rst_upperbody_04c`, `hmn_hair_01` |
| `human_resistance_cook_male1` (`res_cook_2_m_npc`) | body, `g_hmn_mask_02_m`, `g_rst_lowerbody_03b`, `g_rst_upperbody_01_sas_m`, `g_rst_upperbody_03b`, `hmn_hair_08` |

Paths are `blue/graph objects/gear/<name>.mgraphobject+d`; the body is
`blue/graph objects/character/human_character_01.mgraphobject+root+d`.

- **Skin**: `g_rst_upperbody_NN_<tone>_m` exists in six tones, `afr cau eas his mid sas` (arms and neck
  skin under the clothes), for each upper body `NN`.
- **Clothes**: `g_rst_upperbody_NNx` (top over the skin layer), `g_rst_lowerbody_NNx`.
- **Head gear / hair**: `g_hmn_mask_NN[_m]`, `hmn_hair_NN[x]`. "Custom" NPCs (`cus_NN`, `res_cus_NN`) have
  their own `_gear` / `_head` graphs.
- The loaded variant tables (all the names above and more) sit in memory as 0x40-byte path entries
  (live: the area around `0x1ACACE400`); the NPC config's `+0x108` is the "NPC graph" they belong to.

## 2. How the game picks and builds them [code]

- `0x14370A3D0(config, charEntry, gender, desc, seed)` resolves `config+0x108` (the NPC graph) with the
  distribution at `config+0x118` into the part list of a visual descriptor, through
  `0x1437796F0(npcGraph, distribution, gender, &list, &key, seed)`; **seed 0 = a random one**
  (`0x14324A7B0`), so every client draws its own look for an ambient NPC.
- `0x141D12980` is the draw: per slot, a weighted pick (`+0x20` weight) among the variants that pass a
  5-criterion filter (`+0x24..+0x28` bit masks against the 5 values from `0x141D139E0`); it also builds
  the composite key (`" + "`, `+root`, `+d`).
- **`0x1437A6D60(clientAgent)`** (client agent virtual) builds the visual **once**: rig `agent+0x980`,
  dresser `agent+0xA88`, list `agent+0xAE8` → `0x143707BB0`; the result lands in
  `*(agent+0x9E0)+0x10` (pending), is swapped in, then released. It needs `agent+0xE8` (the prefab),
  which is cleared after creation: **calling it again on a built agent faults** (null `+0xE8`).
- Visual cache key: the entity GUID (`*(agent+0x28)+0x18`, 16 bytes), same on the server and the client.
- The dresser (`agent+0xA88`, vtable `0x146193A68`) of an NPC is empty: NPCs are not dressed by
  items. Adding a graph name to it (`0x1436F0B50(D, &slot, name)`) queues it and nothing loads.
- Hiding the 17 children of the render component (`0x142E011A0`) changes nothing visible on a human
  NPC: they are not the outfit parts.

## 3. What we do

`code/client/src/game/human_look.cpp`: a table entity GUID → part list; a hook at the entry of
`0x1437A6D60` rewrites `agent+0xAE8` (the game's string assignment `0x143299560` in place, entries past
ours freed with `0x143296FB0`, the count lowered; the list is never grown) for a registered GUID, then
the game builds that visual itself.

Live console: `look <client agent>` (its list), `look set <agent> <part...>` (server or client agent;
short names expand, the body is added first), `look clear <agent>`.

Live, 2026-11-29: two `human_resistance_mechanic_male1` spawned with
`look set npca g_hmn_mask_03_m g_rst_lowerbody_05 g_rst_upperbody_02_afr_m g_rst_upperbody_02a hmn_hair_10`
and `look set npca g_rst_lowerbody_03c g_rst_upperbody_01_cau_m g_rst_upperbody_03c hmn_hair_06`: both
drawn with exactly those parts (dark skin, tank top, visor mask; light skin, blue T-shirt, jeans, no
mask, long hair), nothing of the mechanic's default outfit. The hook ran on a loader thread ~3 ms
after `s npc`: the look must be registered before the client builds the replica.

## 4. Open

- Growing the list (a config with fewer slots than the look, e.g. `cus_09`: 4): not done; spawn the
  puppet from a 6-slot config (mechanic) meanwhile.
- Remote players: done for the Human.play human (docs/design/forms.md 13): the look rides
  `PlayerEntity::humanLook` and each game registers it right when it spawns that player's human, before
  the replica is built; a look change spawns it again.
- Female bodies (`_f` configs) and which parts fit which body: not checked.
- Catalogue: dump every NPC graph's variant table (§1) into a list for the creator.
