# Props of our own [code + live 2026-12-07]

A prop the game does not have, spawned by a name of ours beside the game's own (as FiveM's streamed archetypes),
without replacing any of them.

## The game's side

- The server realm's prop database (`[0x1498ADBC0] + 0x58`): `+0x08` an array of spawn info pointers, `+0x10`
  their count (1,770). A spawn info is 0x60 bytes:

  | Offset | What |
  |---|---|
  | +0x00 | u32 (a hash?) |
  | +0x08 | 16-byte id |
  | +0x18 | engine string: the name (`NAVI_GEN_Drinking_Cup_B`) |
  | +0x28 | engine string: the graph object (`blue/graph objects/prop/NAVI_GEN_Drinking_Cup_B.mgraphobject`) |
  | +0x44 | 3 floats, 1 (a scale) |

  Engine string: 16 bytes, inline characters, or (byte 15 = 1) a char* then a u32 capacity.
- The prop spawn (0x1415550E0, `game/server_world.cpp`) takes the info itself in its request (+0x70): an info
  outside the database spawns. `RegisterCustomProp` copies a game prop's info into the game's heap with our
  name, graph object path and id; `FindPropInfo` looks at ours first, so `s prop <name>` and the world's
  props (world.json, F7) take our names.
- Spawning reads the graph object (`.mgraphobject`, binary), its extra data (`.juice`, the same path with that
  extension) and from them the mesh (`.mmb`), textures, collision (`.mphys`) and the liquid plane, every one by
  path. Paths that are in no archive are served from our files (asset_override): the game takes them.

## Our side

`tools/mmb/custom_prop.py <AvatarMP folder> <id> <model.mmb> [textures base]` (the cup as template):

- the cup's graph object and extra data with `pr_bbt_0111` made `amp_<id>` (padded to the same length: the
  files are binary) and the liquid plane `PR_MSV_2338_Z` (served empty);
- our mesh with the same rename inside (the graph object names its meshes), the cup's collision (renamed) and
  our textures under the new texture paths;
- `AvatarMP/console/prop_<id>.txt`: the `assets map` lines and `s propnew AMP_<ID> NAVI_GEN_Drinking_Cup_B ...`.

`run prop_whale`, `run prop_cat`, then `s prop AMP_WHALE`, `s prop AMP_CAT`: both spawned and drawn, but **both
as the whale** [captures 2026-12-07]:

- The spawn (0x1415550E0) news the prop and loads it by the info's path (vf+0x120(prop, path, transform, 1)):
  our graph object, extra data and collision (`.mphys`, by its renamed path) are read, but **our mesh and
  textures are never asked for**: the graph object names them by something else than the path strings we
  renamed (a key of the cup's mesh). The cup's mesh was mapped to the whale when the first one loaded: the
  cup's mesh resource holds the whale since, and a real cup spawned now shows the whale too.
- Neither the mesh file's id (+0x08) nor the info's id halves change that. The info's +0x00 (u32) changed:
  nothing draws (no 32/64-bit hash of the name or path we tried gives it; not read by the spawn itself).
- No common 32/64-bit hash of the mesh's path is in the graph object's bytes (`BV2`: varint encoded?).

Next: decode the graph object (`BV2`) to find how it names its mesh and textures, then write keys of ours.
Until then a custom prop draws its template's mesh and textures.

Open: the collision is still the cup's (`.mphys`, Havok 2020.1 tag file); a registry the server sends to every
client (multiplayer); the infos are lost on a game module reload (register again).
