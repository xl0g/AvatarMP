# Streamed assets: props of our own and mods, from the server to every player

A server resource carries two asset lanes (`code/shared/streamed_assets_policy.h`), which the Framework builds
into paks, publishes on its file server and every client downloads before it enters the world, and again
when the resource changes (development mode reloads a resource whose files change: live):

| Lane | What | On the client |
|---|---|---|
| `props/<id>/` | a prop of our own: graph object, extra data, mesh, collision, textures, `prop.txt` | `prop.txt` run on the live console, `{dir}` the folder it was unpacked to: `assets map` of each file and `s propnew AMP_<ID> ...` (docs/re/custom_props.md) |
| `mods/` | files served in the place of the game's of the same name | `assets map <file name> <file>` for each |

Paths: lowercase letters, digits, `/ _ - .`, no spaces; kinds `.mmb .mphys .mgraphobject .juice .dds` (and
`.txt` in props). Entries are stored, not deflated.

Client (`features/assets/streamed_assets.cpp`): on `OnResourceAssetPaksChanged` every pak's entries are copied
to `AvatarMP/streamed/<resource>/<lane>/` and the registrations submitted; a game module reload submits them
again (`GameModule::SetReloadedListener`). The server needs nothing else than `opts.assetPakPolicy`.

Making a prop: `python3 tools/mmb/custom_prop.py <AvatarMP folder> <id> <model.gltf> [cup|bowl] --resource
resources/models` (the `models` resource; its `props/` and `mods/` are generated, not versioned). Then
`s prop AMP_<ID>` (or the world's props, world.json / F7, by that name) spawns it, the same for every player.

Open: a client that joins learns the props at download time, before the world's props spawn: to check; a mod
file replacing a texture already loaded shows from its next load.
