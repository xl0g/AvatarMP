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

### What a prop draws comes from the info's +0x00, not from the graph object file [live 2026-12-07]

- `BV2` (the graph object): `ff 'BV2' 10`, a short varint table, a string table (keys and string values:
  `ModelFile` and the mesh path, texture paths, `ExtraDataFile`...), then bit-packed node data. No common
  32/64-bit hash of the mesh path is in it at any bit offset.
- The decisive test: the cooking contest dish's graph object, **unmodified**, served at a path of ours
  (`AMP_DISH2.mgraphobject`) on a copy of the test cube's info (`MimeticInteractionTest_Box`): the **cube** is
  drawn. Our file is read (trace), then not used for what is drawn: the info's +0x00 picks it.
- So every earlier result: the cup, the bowl, the cube copies drew their template (its +0x00); the dish copy on
  the dish's own info drew nothing (the dish was not loaded yet); +0x00 changed: nothing.
- Spawning a game prop opens its graph object, extra data and collision by path, never its meshes (no
  LoadFile, no Stream call): meshes come through another resource path. (`assets log on`, not `1`.)

Next: what the +0x00 u32 indexes (a baked archetype database?), and whether an entry of ours can be added
there. Until then a custom prop draws its template's mesh and textures: the slot way (a template's own files
served, docs/re/mmb_format.md) is the working one.

Open: the collision is still the cup's (`.mphys`, Havok 2020.1 tag file); a registry the server sends to every
client (multiplayer); the infos are lost on a game module reload (register again).

### The +0x00 key [live 2026-12-07]

- The spawn's registration (0x1415561E0) copies the info's +0x00 u32 into a record (0x88 bytes, vtable
  0x145B81010, made by 0x14144A050) at +0x6C, beside the prop's transform: what the drawn prop is built from.
- The game's own spawn node (0x140E90440) fills the request as we do (+0x60 an empty string too).
- Not a hash we know of: CRC32/CRC32C, FNV-1/1a, djb2, sdbm, Jenkins, xxHash32, Murmur3, Adler of the name,
  the graph object path (with and without folders, extension, case, UTF-16) and the 16-byte id: none gives it.
- The database (`[0x1498ADBC0]+0x58`: +0x08 pointer array, +0x10 count, +0x14 capacity, 1904 of 1904) is not
  sorted by it (one duplicate). An info of ours with a new key, appended to that array (`propnew ... #15`,
  the array grown in the game's heap): nothing drawn either.
- `memfind <value> [4]` (live console): the cup's info pointer is only in that array; its key is in our copies,
  two placement records (position, scale, key at +0x1C) and a tree of 0x30-byte nodes (three pointers, the key at
  +0x1C, then 1, 3 and a handle 0x8146xxxx), 0x7EF4045C: maybe what resolves the key.

Next: what that tree maps the key to, and who reads the record's +0x6C (the call tracer on the record's vtable).

### Solved: the client's own database [live 2026-12-07]

There are two realms, each with its prop database (`docs/re/world_control.md` 2c): the server's
`*0x1498ADBC0 + 0x58` and **the client's `*0x1498ADBB8 + 0x58`** (its own copies of every info, same keys; the
cup is #887 in both). The spawn event carries the +0x00 key to the client, which builds the drawn prop from
**its** info of that key: a copy only on the server side drew the template (same key) or nothing (new key).

`RegisterCustomProp` (`s propnew <name> <template> <graph object path>`, fields 31 by default) now:
a new key and id; the info appended to the server database **and** a copy of the template's client info, with
the same key, name and path, appended to the client database (both arrays grown in the game's heap).

Result [captures 2026-12-07]: `AMP_CATK` (the concrete cat, `tools/mmb/custom_prop.py ... cup`) draws **its own
mesh and textures**, streamed from our files by the client (trace: `AMP_CATK000_B.MMB streamed`, its three
textures served), and `AMP_WHALEK` beside it at the same time: **props of our own, many at once, the game's
own props untouched**.

Open: the collision is the template's (renamed copy); a game module reload forgets the registry (register
again); the server sending the files and the registry to every client (multiplayer).
