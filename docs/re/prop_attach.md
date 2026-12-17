# Attaching a spawned prop to a character's bone (static RE, 2026-12-17)

Goal: `World.attachProp(prop, player, bone, offset)` without respawning the prop (the respawn version was
removed in 11dbd3a). Addresses are for the **current build** (6afc9cd7, `_external/re/new/afop_dump.exe`);
old-build (Ghidra) addresses in brackets where the code was read there. Tags: [code] read in decompiled
code or disassembly, [inferred] deduced, not checked live. Nothing here was run in the game.

## 1. Summary

- **The engine has no scene-graph "attach entity to bone".** Every rigid thing that follows a character
  (held weapon, held tool, moving platforms) is placed **every frame by code that writes the render
  entity's world matrix** through `SetEntityMatrix 0x142E021C0` (registry `Entity_SetMatrix`). [code]
- The prop the player sees is the **client prop** (made by the client's network handler from the game
  server's spawn event). Its drawn object is its **render entity at `prop+0x130`**, the same class as the
  weapon's render component. [code]
- The game's own way to move a client prop every frame is the movable-platform job `0x143BA7440`:
  write `prop+0x40..+0x7F`, call `Entity_SetWorldMatrix 0x142E07520(prop, M)`, then
  `SetEntityMatrix(*(prop+0x130), M)`. [code] That is the recipe to use for a carried prop (section 4).
- The held tool update `0x143B9F370` shows the two details a moving render entity needs: set
  **`rc+0x86 |= 1`** before `SetEntityMatrix` (else the culling cell is never updated), and write the
  **sector-local translation and the sector shorts** (`rc+0x1A0..+0x1B0`) from the same frame as the
  matrix. [code]
- The bone matrix: as `Game::AgentBoneWorld` does now (`Pose_BoneModelTransform 0x14180A660` x
  `AnimInstance_World 0x141859AF0`). [code]

## 2. What exists in the engine

### 2.1 Client prop (what is drawn) [code]

- Spawn: `RClient_InGameNetworkEventHandler::HandlePropSpawnEvent` = `0x14394C860` [`0x14394C880`]. It
  checks the event's uid is not known yet, finds the client prop info by the event's key (`+0x6C`, client
  realm `0x1498ADBB8`, `0x141D57800`), allocates **0x1A0 bytes**, constructs with `0x14349F0E0`
  [`0x14349F100`] (base ctor `0x141AC2960` [`0x141AC2940`], the same base as the server prop), then loads the
  graph object asynchronously (job named "HandlePropSpawnEvent Loading"). The load callback builds the matrix
  from the event's euler and scale and calls `prop->vf+0x120(prop, path, matrix, 1)` (virtualized, unreadable).
- Client prop vtable **`0x1460E61F8`** (server prop: `0x1458E29F8`; same bases).
- Fields (base entity; same offsets as agents):

  | Offset | What |
  |---|---|
  | `+0x28` | refcounted handle, `+0x18` u64[2] = prop uid |
  | `+0x40..+0x7F` | world matrix, 4 rows of float4, row 3 = **absolute** translation, w = 1 |
  | `+0x80..+0x92` | sector-local position (3 floats) and the sector (3 int16) |
  | `+0x94..+0x9C` | absolute position |
  | `+0xA0..+0xA8` | euler angles, `+0xAC..+0xB4` scale per axis |
  | `+0xC8` | spatial grid of game entities (or 0) |
  | `+0xF8` | entity id |
  | `+0x130` | **render entity** (`rc`), made on activation |

- `vf+0x100` = "transform changed" = **`0x1436714F0`** [`0x143671510`]: if `*(prop+0x130)`, copy
  `prop+0x40..+0x7F` to `rc+0x160..+0x19F` with the same body as `SetEntityMatrix` (dirty bits, bounding
  scale, culling cell, sector-local translation). So moving the client prop's entity moves what is drawn.
- `vf+0xA0` = activate `0x1435EA7F0`: makes `rc` if missing (`0x142D11F90`), `SetEntityMatrix(rc, prop+0x40)`,
  `rc+0x2D0 = prop` (`0x142E017F0`), adds it to the scene (`0x14051C450`, `0x142CF3B80`), shows or hides it
  (`RenderComponent_SetVisible 0x142D23890`). `vf+0xB0` = deactivate `0x1435EB930` (hide `0x142D20D70`,
  unlink).
- `vf+0x108` = current world (`0x1409630F0`, the TLS world, `world_control.md` 2d).

### 2.2 Server prop (collision) [code]

- `vf+0x100` of the server prop = `0x1409DE0C0` [`0x1409DE0A0`]: for each physics body `*(prop+0x130)[i]`
  (count from `*(prop+0x110)+0x20`), its local transform from `*(prop+0x110)+0x18` (0x90 bytes each, rows at
  `+0x20..+0x50`) times the entity matrix, set with `body->vf+0x20(body, matrix)`.
- So the **collision lives in the game server's prop**, at the spawn place, and only moves if the server
  prop's entity is moved. Moving only the client prop leaves an invisible collider where it was spawned.
  [code + inferred]

### 2.3 Entity transform setters [code]

| Function | New | Old | What |
|---|---|---|---|
| `Entity_SetPosition(e, pos[3])` | `0x142E02550` | `0x142E02530` | `+0x94`, sector `+0x80`, rebuild matrix `0x142E177A0`, grid update |
| `Entity_SetRotation(e, euler[3])` | `0x142E023F0` | `0x142E023D0` | `+0xA0`, rebuild rows, `vf+0x100` if changed |
| **`Entity_SetWorldMatrix(e, M[16])`** | **`0x142E07520`** | `0x142E07500` | absolute 4x4 -> sector (`0x14093F1B0`) -> `0x142E00550` |
| `Entity_SetWorldMatrixSector(e, rowsLocal[16], short sector[3])` | `0x142E00550` | `0x142E00530` | writes `+0x40..+0xB4`; `vf+0x100` if anything changed; then grid `0x142E13D30(*(e+0xC8), e)` |
| **`SetEntityMatrix(rc, M[16])`** | **`0x142E021C0`** | `0x142E021A0` | render entity: see 2.4 |

### 2.4 `SetEntityMatrix(rc, M)` on a render entity [code]

1. Returns at once if `M` equals `rc+0x160..+0x19F`.
2. Copies `M` to `rc+0x160..+0x19F` (row 3 = absolute translation), sets `rc+0x85 |= 1` (and `|= 0x81`
   when `rc+0x11 & 1`), bounding scale `rc+0x2BC = sqrt(max row length^2)`.
3. **Culling cell**: only if `rc+0x280` (the cell's x/z bounds, 4 floats) and **`rc+0x86 & 1`**: when the
   new x/z leave the cell, `0x142C68210(*(rc+0x278), rc)` moves it to another cell, else
   `0x142CAC0D0(*(rc+0x278), rc)` updates it in place. Without bit 0 of `+0x86` the spatial structure is not
   told that the object moved.
4. `rc+0x1A0..+0x1A8 = abs - sector(rc+0x1AC..+0x1B0) * k` (k = float at `0x1460C1C8C`). The sector shorts
   themselves are not changed.

### 2.5 Who moves render entities every frame [code]

- **Held weapon** `Weapon_Update 0x14401D400`: `weapon_bone_attach.md`.
- **Held tool** `0x143B9F370` [`0x143B9F390`], called from the tool update `0x143B95790` [`0x143B957B0`]:
  gets the tool's render entity (`0x143598EA0`, cached at `+0x10`), clears `rc+0x88` bit 3 (no own animation
  evaluation), `rc+0x2D0 = owner`; each frame when `rc+0x84 & 2` (shown): `inst = 0x143AA1970(this, &slot)`
  (owner's render instance 0 or 4), `M = Mat(inst+0x14C0) x Mat(inst+0x2860..)` (the weapon attach transform,
  as for weapons), `rc+0x86 |= 1`, `SetEntityMatrix(rc, M)`, then `rc+0x1A0..+0x1A8` and the sectors
  `rc+0x1AC..+0x1B0` written from the owner instance's sector (`inst+0x2890..+0x2894`). Then
  `0x143B9D9E0(this, rc, slot)` (a render parameter).
- The same tool update places a **second render entity (`+0x20`) on a bone found by name**:
  `bone = 0x143DF0500(skeleton, name)`, `0x143E12C40(skeleton, out, bone)` (a bone matrix), `rc2+0x86 |= 1`,
  `SetEntityMatrix(rc2, out)`. The skeleton comes from `0x143DF0AB0(0x14377A380(agent))`, the name from
  `0x143E06B20(...) + 0x288` (engine string). [code; what `0x143E12C40` returns (world or model space) is
  still to read]
- **Movable platforms** (client job `0x143BA7440` [`0x143BA7460`]): per platform, its game entity
  `e = *(item+0x10)+0x28` gets `e+0x40..+0x7F = M`, `Entity_SetWorldMatrix(e, M)`, then
  `SetEntityMatrix(*(e+0x130), M)`. It runs as a node of the frame's job graph (callback `0x14395EDA0`,
  set up in `0x1434B5570` with dependencies on jobs 0x31, 0x1A, 0x5E), on worker threads, one item per
  worker (atomic counter `+0xB8`).

### 2.6 What is not a fit

- Animation-level bone children (owner instance `+0x2D0` map, `0x1417723E0(parent, key, child, bone)`;
  sub-instances `0x143D88100`): they drive a **child skeleton's root bones** from a parent bone. A static prop
  mesh has no skeleton instance there. (`weapon_render_attach.md` 5)
- Mounts: the rider's char state is put on the saddle bone (`AttachRiderToMount 0x143CFDF00`): agents only.
- Interaction "carry prop" node `0x140935A40` and mimetic props (`blue:ShouldPropInHandBeVisible`,
  `mimetic_prop_attach_event`): the interaction graph switches a prop between an in-world and an in-hand
  visual inside its own graph object; not a generic attach (not followed further).

## 3. Implementation plan (client, per frame)

1. **Find the client prop** of a spawned prop: the server spawn returns the uid (`prop+0x28 -> +0x18`,
   already read in `SpawnPropRows`). On the client, the client prop with the same uid: keep a map by hooking
   the client prop ctor `0x14349F0E0` (or `vf+0xA0` activate `0x1435EA7F0`) and reading `+0x28 -> +0x18` once
   the uid is set; or search the client world's entity registry by uid (`Registry::Find`, `world.md` 4).
   Check the vtable is `0x1460E61F8` before use.
2. **Turn its collision off on the game server** (the server prop's bodies stay at the spawn place, 2.2):
   either despawn the server prop and keep the client one (not possible: the despawn event removes the
   client prop too), or move the server prop's entity far below the world once
   (`Entity_SetWorldMatrix(serverProp, M)` on the server thread, which moves its bodies through `vf+0x100`).
   [inferred; a body disable call is not found yet]
3. **Each frame, after the carrier's animation was evaluated** (the hook point the weapon uses: a post-hook of
   `Weapon_Update`, or the main thread right after the character update; see section 5):
   1. `B = AgentBoneWorld(carrier, bone)` (row vectors, absolute translation).
   2. `M = O x B`, O = the script's offset (rotation, translation in the bone's axes, scale on rows 0-2).
   3. `prop+0x40..+0x7F = M`; `Entity_SetWorldMatrix 0x142E07520(prop, M)` (moves the entity, its sector and
      its grid cell; calls `vf+0x100`, which sets the render entity).
   4. `rc = *(prop+0x130)`: `rc+0x86 |= 1` (once), then `SetEntityMatrix(rc, M)` (no-op if `vf+0x100` already
      did it) and write the sectors as the tool update does: `rc+0x1AC..+0x1B0 = prop+0x8C..+0x90`,
      `rc+0x1A0..+0x1A8 = M.t - sector * k`.
4. **Visibility** follows the carrier: hide the prop with `RenderComponent_SetVisible(rc, 0)` when the carrier
   is not drawn (as the weapon update does with the owner's `rc+0x84 & 2`).
5. **Detach**: stop the per-frame placement and set the prop where it is dropped (`Entity_SetWorldMatrix`),
   and move the server prop back there (collision back).

## 4. Checks to do live (main session)

1. `chars`; spawn a prop (`s prop <name>`); find its client prop: vtable `0x1460E61F8`, uid at
   `*(prop+0x28)+0x18` equals the server uid; read `*(prop+0x130)` (rc), `rc+0x160..+0x19F` equals
   `prop+0x40..+0x7F`, `rc+0x2D0 == prop`, `rc+0x86`.
2. Call `Entity_SetWorldMatrix(clientProp, M)` with M = the prop's matrix 1 m higher: the prop is drawn 1 m
   higher; `rc+0x190` moved; walk around it (no collision at the new place, collision at the old one).
3. Same with `rc+0x86` bit 0 clear, then set, moving the prop 200 m away from its spawn: with the bit clear it
   should disappear when its original cell leaves the view (culling); with it set it stays drawn.
4. Per frame from a bone (step 3 of the plan) while running: measure on video/sampler the distance between
   `rc+0x190..+0x198` and the bone's world translation in the same frame (target < 1 cm), and the frame lag.
