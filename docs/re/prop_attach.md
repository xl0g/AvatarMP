# Attaching a spawned prop to a character's bone (static RE, 2026-12-17)

Goal: `World.attachProp(prop, player, bone, offset)` without respawning the prop (the respawn version was
removed in 11dbd3a). Addresses are for the **current build** (6afc9cd7, `_external/re/new/afop_dump.exe`);
old-build (Ghidra) addresses in brackets where the code was read there. Tags: [code] read in decompiled
code or disassembly, [inferred] deduced, not checked live. Nothing here was run in the game.

## 1. Summary

- **The engine has no scene-graph "attach entity to bone".** Every rigid object that follows a character
  (held weapon, held or holstered tool, moving platforms) is placed **every frame by code that writes the
  render entity's world matrix** with `SetEntityMatrix 0x142E021C0` (registry `Entity_SetMatrix`). [code]
- **The game's own named-bone placement** is in the tool update `0x143B95790`: the holstered tool's render
  entity goes on a bone named in the character's config, with
  `M = 0x143E12C40(pose, out, Pose_BoneIndex(pose, name))`, `rc+0x86 |= 1`, `SetEntityMatrix(rc, M)`, where
  `pose = *(*(agent+0x1A8)+0x4F8)` (our `C_Pose`, the drawn pose). [code] This is the call sequence to copy.
- The prop the player sees is the **client prop** (made by the client's network handler from the game
  server's spawn event). Its drawn object is its **render entity at `prop+0x130`**, the same class as the
  weapon's and the tool's render entities. [code]
- The game moves a client prop entity every frame in the movable-platform job `0x143BA7440`:
  `Entity_SetWorldMatrix 0x142E07520(e, M)` then `SetEntityMatrix(*(e+0x130), M)`. [code]
- For culling the render entity needs **`rc+0x86 |= 1`** before each `SetEntityMatrix`: only then is its cell
  in the visibility structure updated (deferred, under the structure's lock). [code]

## 2. What exists in the engine

### 2.1 Client prop (what is drawn) [code]

- Spawn: `RClient_InGameNetworkEventHandler::HandlePropSpawnEvent` = `0x14394C860` [`0x14394C880`]
  (`this+0x4C0` = client world). It returns early if the uid is known (`0x14379CA20(table, uid)`, then
  `0x1436F39B0`). Else it finds the client prop info by the event's key (`+0x6C`, client realm `0x1498ADBB8`,
  `0x141D57800`), checks that the entity id (`event+0x80`) is not in the client registry
  (`0x1428BE350(*(world+0x178), id)`), allocates **0x1A0 bytes**, constructs with `0x14349F0E0`
  [`0x14349F100`] (base ctor `0x141AC2960` [`0x141AC2940`], the same base as the server prop), sets the entity
  id, starts an asynchronous load ("HandlePropSpawnEvent Loading") whose callback builds a matrix from the
  event's euler and scale and calls `prop->vf+0x120(prop, path, matrix, 1)` (virtualized), and puts
  `{uid, prop, load handle, refcount}` into the **client world's prop table** `*(world+0x480)` with
  `0x1437AB550`.
- **Prop table** `T = *(CW+0x480)` (CW = client world, `world.md`): `T+0x08` array of 0x28-byte entries,
  `T+0x10` count; entry `+0x00/+0x08` uid (the prop's `*(prop+0x28)+0x18`), `+0x10` client prop, `+0x18` load
  handle, `+0x20` refcount. **This is how to find the client prop of a spawned prop by its uid.**
- Client prop vtable **`0x1460E61F8`** (server prop: `0x1458E29F8`, same bases).
- Fields (base game entity; the same offsets as agents):

  | Offset | What |
  |---|---|
  | `+0x28` | refcounted handle, `+0x18` u64[2] = prop uid |
  | `+0x40..+0x7F` | world matrix, 4 rows of float4, row 3 = **absolute** translation, w = 1 |
  | `+0x80..+0x88` | sector-local position (3 floats); `+0x8C..+0x90` the sector (3 int16) |
  | `+0x94..+0x9C` | absolute position |
  | `+0xA0..+0xA8` | euler angles; `+0xAC..+0xB4` scale per axis |
  | `+0xC8` | spatial grid of game entities (or 0) |
  | `+0xF8` | entity id (the server prop's id, from the event) |
  | `+0x130` | **render entity** (`rc`), made on activation |

- `vf+0x100` = "transform changed" = **`0x1436714F0`** [`0x143671510`]: if `*(prop+0x130)`, copies
  `prop+0x40..+0x7F` to `rc+0x160..+0x19F` with the same body as `SetEntityMatrix` (2.4). So moving the client
  prop's entity moves what is drawn.
- `vf+0xA0` = activate `0x1435EA7F0`: makes `rc` if missing (`0x142D11F90`), `SetEntityMatrix(rc, prop+0x40)`,
  `rc+0x2D0 = prop` (`0x142E017F0`), adds it to the scene (`0x14051C450`, `0x142CF3B80`), shows or hides it
  (`RenderComponent_SetVisible 0x142D23890`). `vf+0xB0` = deactivate `0x1435EB930` (hide `0x142D20D70`,
  unlink).

### 2.2 Server prop and collision [code + open]

- The server prop's `vf+0x100` = `0x1409DE0C0` [`0x1409DE0A0`]: for each physics body `*(prop+0x130)[i]`
  (count `*(prop+0x110)+0x20`), its local transform from `*(prop+0x110)+0x18` (0x90 bytes each, rows at
  `+0x20..+0x50`) times the entity matrix, set with `body->vf+0x20(body, matrix)`. [code]
- The client prop's `vf+0x100` moves only the render entity. [code] Whether the local player's physics
  character (client world, `C_PhysicsComponent+0xA8`) collides with the server prop's bodies, or with a body
  of the client prop made by its (virtualized) load, is not known: see 4.5. Props do not replicate their moves
  (only a spawn event exists on the client; platforms are moved on each side by their own job). [inferred]

### 2.3 Entity transform setters [code]

| Function | New | Old | What |
|---|---|---|---|
| `Entity_SetPosition(e, pos[3])` | `0x142E02550` | `0x142E02530` | `+0x94`, sector `+0x80`, rebuild matrix `0x142E177A0`, grid update |
| `Entity_SetRotation(e, euler[3])` | `0x142E023F0` | `0x142E023D0` | `+0xA0`, rebuild rows, `vf+0x100` if changed |
| **`Entity_SetWorldMatrix(e, M[16])`** | **`0x142E07520`** | `0x142E07500` | absolute 4x4 -> local + sector (`0x14093F1B0`) -> `0x142E00550` |
| `Entity_SetWorldMatrixSector(e, rowsLocal[16], short sector[3])` | `0x142E00550` | `0x142E00530` | writes `+0x40..+0xB4`; `vf+0x100` if anything changed; then grid `0x142E13D30(*(e+0xC8), e)` |
| **`SetEntityMatrix(rc, M[16])`** | **`0x142E021C0`** | `0x142E021A0` | render entity: 2.4 |

### 2.4 `SetEntityMatrix(rc, M)` on a render entity [code]

1. Returns at once if `M` equals `rc+0x160..+0x19F`.
2. Copies `M` to `rc+0x160..+0x19F` (row 3 = absolute translation), sets `rc+0x85 |= 1` (`|= 0x81` when
   `rc+0x11 & 1`), bounding scale `rc+0x2BC = sqrt(largest squared row length)`.
3. **Visibility structure**: only if `rc+0x280` (the cell's x/z bounds) and **`rc+0x86 & 1`**: when the new
   x/z leave the cell, `0x142C68210(*(rc+0x278), rc)` (virtualized) moves it to another cell, else
   `0x142CAC0D0(*(rc+0x278), rc)` locks the structure (`+0x50`), sets `rc+0x86 |= 2` and queues `{rc, 5}` on
   `+0x80` (a deferred "moved" update). Without bit 0 the structure is never told.
4. `rc+0x1A0..+0x1A8 = abs - sector(rc+0x1AC..+0x1B0) * k` (k = float at `0x1460C1C8C`, our
   `SectorScale`). The sector shorts are not changed.

### 2.5 Who moves render entities every frame [code]

- **Held weapon** `Weapon_Update 0x14401D400` (`weapon_bone_attach.md`), called through `0x14401DD70` from the
  weapon component update `0x143BA77B0`, a **per-agent job** (lambda `0x14395D7B0`, scheduled in the agent job
  setup `0x14395ACA0`): worker threads.
- **Client agent per-frame update** = client agent vtable `0x146193A80` slot `+0x148` = `0x143824880`: runs
  each component's update; `agent+0xF08` non-null -> **tool update `0x143B95790`** [`0x143B957B0`]:
  - Picks "in hand" or "holstered" from an animation state flag (`0x1418057C0(state, 0x6F)`) and shows the
    in-hand render entity (`+0x10`) or the holstered one (`+0x20`) with `RenderComponent_SetVisible`.
  - In hand: `0x143B9F370` [`0x143B9F390`]: render entity of the tool entity (`0x143598EA0`, cached in
    `+0x10`, `rc+0x88 &= ~8`, `rc+0x2D0 = owner`); when `rc+0x84 & 2`: `inst = 0x143AA1970(this, &slot)`
    (owner's render instance 0 or 4), `M = Mat(inst+0x14C0) x Mat(inst+0x2860..)` (the weapon attach
    transform), `rc+0x86 |= 1`, `SetEntityMatrix(rc, M)`, then `rc+0x1A0..+0x1A8` and the sectors
    `rc+0x1AC..+0x1B0` from the instance's sector (`inst+0x2890..+0x2894`).
  - **Holstered: on a named bone.** `cs = *(agent+0x1A8)` (`0x14377A380`), `pose = *(cs+0x4F8)`
    (`0x143DF0AB0`), `name = cs->vf+0x90()` (`0x143E06B20`) `+0x288` (engine string), `bone =
    Pose_BoneIndex 0x143DF0500(pose, name)` (through the agent's render instance `pose+0x84` and
    `0x14181BEF0`), `0x143E12C40(pose, out, bone)`, `rc2+0x86 |= 1`, `SetEntityMatrix(rc2, out)`.
  - Then `0x143B9D9E0(this, rc, slot)`: a render parameter of type `0x148E18D40` set from the slot and the
    shown bit (`rc+0x84 & 2`), `0x142DA3D40(rc)` when it changes.
- **`0x143E12C40(pose, out, bone)`** [`0x143E12C60`]: `out = *(pose+0x00)[bone]` (0x40 bytes per bone, count
  `pose+0x08`), or the root matrix `pose+0x10..+0x4F` when `bone` is out of range; then adds
  `sector(pose+0x74..+0x78) * k` to the translation. So the drawn pose's matrices are **world matrices
  relative to the pose's sector** and this returns the bone's **absolute** world matrix. (The `C_Pose`
  comment "model space" in `sdk/character.h` should say sector-relative world.) [code]
- **Movable platforms** (client job `0x143BA7440` [`0x143BA7460`]): per platform, its entity
  `e = *(item+0x10)+0x28` gets `e+0x40..+0x7F = M`, `Entity_SetWorldMatrix(e, M)`, then
  `SetEntityMatrix(*(e+0x130), M)`. A node of the frame's job graph (callback `0x14395EDA0`, set up in
  `0x1434B5570` with dependencies on jobs 0x31, 0x1A, 0x5E), worker threads, one item per worker (atomic
  counter `+0xB8`).

### 2.6 What is not a fit

- Animation-level bone children (owner instance `+0x2D0` map, `0x1417723E0(parent, key, child, bone)`;
  sub-instances `0x143D88100`): they drive a **child skeleton's root bones** from a parent bone; a static prop
  has no skeleton instance there (`weapon_render_attach.md` 5).
- Mounts: the rider's char state on the saddle bone (`AttachRiderToMount 0x143CFDF00`): agents only.
- Interaction "carry prop" node `0x140935A40` and mimetic props (`blue:ShouldPropInHandBeVisible`,
  `mimetic_prop_attach_event`): an interaction graph switches visuals inside the prop's own graph object; not
  a generic attach (not followed further).
- `gfx:weaponanimation` (type at `0x1496ADD28`, vtable `0x145826608`, a `parentBone` string at `+0x2D8`): a
  graphics component of weapon graph objects; not used for props (not followed further).

## 3. LOD, culling, lighting (question 3)

- **Culling**: correct only with `rc+0x86 |= 1` before each `SetEntityMatrix` (2.4; the tool update does it
  every call). The cell is updated in place or moved; the bounding radius follows the rows' scale
  (`rc+0x2BC`). [code]
- **Precision**: keep `rc+0x1AC..+0x1B0` (the sector) on the carrier's sector, as the tool update does, so the
  sector-local translation `rc+0x1A0` stays small away from the spawn place. [code]
- **LOD and lighting**: the moved object is drawn by the same render entity path as weapons and tools, which
  change LOD and are lit while carried; the dirty bit `rc+0x85 |= 1` is what `SetEntityMatrix` raises for the
  renderer. Their readers were not followed. [inferred]
- **Visibility with the carrier**: weapons and tools are hidden when the owner's body render entity is hidden
  (`rc+0x84 & 2` clear); do the same. [code for weapons and tools]

## 4. Implementation plan

### 4.1 Find the client prop (client, once per spawn)

The world service already has the server uid of each prop it spawns (`SpawnPropRows` reads
`*(prop+0x28)+0x18/+0x20`). On the client: `CW = *(*(*(0x149ADB058)+0x128)+0x28)`, `T = *(CW+0x480)`, scan
`T+0x08` (`T+0x10` entries of 0x28 bytes) for the uid, take `+0x10`, check its vtable is `0x1460E61F8` and
`*(prop+0x130) != 0` (loaded and activated; the load is asynchronous, so retry for a few frames).
Registry entries to add (first bytes from the current dump), plus a typed `C_ClientProp` / `C_RenderEntity`
in `sdk/` for the offsets above and the client world's prop table offset `0x480`:

| Name | Address | First bytes |
|---|---|---|
| `ClientProp_Vtable` (VTABLE) | `0x1460E61F8` | |
| `Entity_SetWorldMatrix` | `0x142E07520` | `48 89 5C 24 08 48 89 7C 24 18 55 48 8B EC 48 81 EC 80 00 00` |
| `Pose_BoneWorld` | `0x143E12C40` | `F3 0F 10 05 ? ? ? ? 0F BF 41 74 66 0F 6E C8 0F BF 41 76` |
| `ClientAgent_Update` | `0x143824880` | `48 83 EC 28 48 89 5C 24 38 48 8B D9 48 8B 89 C8 06 00 00 48` |
| `ClientProp_TransformChanged` | `0x1436714F0` | `48 8B 81 30 01 00 00 48 85 C0 74 0C 48 8D 51 40 48 8B C8 E9` |
| `Prop_ClientSpawnEvent` | `0x14394C860` | `40 55 53 56 57 41 57 48 8D AC 24 40 FA FF FF 48 81 EC C0 06` |

### 4.2 Each frame (client)

Hook point: the client agent update `0x143824880` (vtable `0x146193A80` `+0x148`), post-hook, for the
carrier agents only: the game places the holstered tool on its named bone in that same call, so the prop
uses the same pose buffer as the body. Fallback: the main thread after the game's update (risk of a
one-frame offset and of writing while the render side reads, 4.4; measured in check 5.5).

1. `pose = *(*(carrier+0x1A8)+0x4F8)`; `bone = Pose_BoneIndex(pose, name)` (cache per carrier); `B =
   Pose_BoneWorld(pose, out, bone)` (absolute; the root when the bone is unknown). For our Na'vi under a
   played human, use the human's agent (as `AgentBoneWorld` does).
2. `M = O x B` with O the script's offset (rotation, translation in the bone's axes, scale on rows 0-2;
   the rows must stay unskewed).
3. `Entity_SetWorldMatrix(prop, M)`: entity matrix, position, sector, grid cell, and through `vf+0x100` the
   render entity. (The platform job writes `prop+0x40..+0x7F = M` first; then a rotation-only change does
   not reach `vf+0x100`, which is why it also calls `SetEntityMatrix`, step 4.) [code]
4. `rc = *(prop+0x130)`: `rc+0x86 |= 1`; `SetEntityMatrix(rc, M)` (a no-op when step 3 already set it);
   then the sector as the tool update: `rc+0x1AC..+0x1B0 = prop+0x8C..+0x90`,
   `rc+0x1A0..+0x1A8 = M.t - sector * k`.
5. `RenderComponent_SetVisible(rc, carrierShown)` with `carrierShown` = the carrier body render entity's
   `+0x84 & 2` (only when it changes).

### 4.3 Server and replication

- `WorldPropEntity` carries the attachment (target, bone name, offset) as state; every client places its own
  copy (4.2). The server keeps the entity on the carrier for streaming only, **without a new revision**
  (a revision makes every client despawn and spawn it, `scripting_api.md`).
- Detach: stop placing; the server gives the drop place as a new revision (one respawn there) or the client
  sets `Entity_SetWorldMatrix` once to the drop place.

### 4.4 Thread safety

The game calls `SetEntityMatrix` from job workers (weapon and platform jobs); the structure update takes the
visibility structure's lock (2.4). Calling it from the agent update hook is the game's own phase. [code +
inferred]

### 4.5 Collision

Unknown (2.2). If the carrier bumps into its carried prop, or an invisible prop stays at the spawn place:
move the game server's prop entity out of the way once with `Entity_SetWorldMatrix(serverProp, M)` on the
server thread (its `vf+0x100` moves its bodies), and back on detach. [inferred]

## 5. Checks to do live (main session)

1. Spawn a prop (`s prop <name>`); in the client world's table `*(CW+0x480)` find the entry with its uid;
   check vtable `0x1460E61F8`, `rc = *(prop+0x130)`, `rc+0x160..+0x19F == prop+0x40..+0x7F`,
   `rc+0x2D0 == prop`, and read `rc+0x86`, `rc+0x1AC`.
2. `call Entity_SetWorldMatrix(clientProp, M)` with the prop's matrix raised 1 m: the prop is drawn 1 m higher;
   `rc+0x190` moved. Walk into the old and the new place: where is the collision (4.5)?
3. Move it 200 m away with `rc+0x86` bit 0 clear, then set: with the bit clear it should vanish when its old
   cell leaves the view; with it set it stays drawn. Same check of the shadow and LOD from far away.
4. `Pose_BoneWorld(pose, out, Pose_BoneIndex(pose, "R_hand"))` on `p0` against `AgentBoneWorld(p0, "R_hand")`
   in the same frame: the same matrix within 1 mm (confirms 2.5's sector-relative reading).
5. Per frame from the agent update hook while running and turning: sample `rc+0x190..+0x198` and the bone's
   translation in the same frame (target < 1 cm), and on video the prop against the hand (no lag frame).
   Then the same from `PostUpdate` (main thread) to measure the difference.
6. On an observer: the carried prop on a remote player's replica (`r0`), visible state following the
   replica's body (hide the body: the prop hides).
