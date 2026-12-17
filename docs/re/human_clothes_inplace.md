# Changing a human NPC's clothes in place (GitHub issue #3) (static, 2026-12-17)

Today a new look respawns the played human (~3 s): `clientAgent+0xAE8` is read only when the visual is
built (`ClientAgent_BuildVisual`, `game/human_look.cpp`). The Na'vi changes outfit instantly through its
dresser. Question: what rebuilds an existing agent's visual, does the game change an NPC's outfit live,
can gear graphs be added/removed one by one on a live visual.

Static only. Addresses for build 6afc9cd7 (old build in brackets, where Ghidra was read). **[code]** /
**[inferred]** as in the other docs. The catalog of every outfit is docs/re/human_clothes_catalog.md.

## 0. Answer

- **An NPC's clothes are baked into its visual resource.** The visual is `{character resource, graph
  instance}`; the resource is found or built from a **key string** = `rig + dresser graphs + parts +
  tints` (`" + "` separator), cached globally by that key. Nothing in the game adds or removes one part
  on a built NPC visual **[code: every builder below reads the part list only at build time]**.
- **`BuildVisual` builds once**: it only runs its build while the entity's graph instance
  (`*(agent+0x9E0)+0x10`) is empty, and it first takes a **visual cached under the entity GUID** if one
  exists. Calling it again on a live agent also needs `agent+0xE8` (cleared after creation:
  human_looks.md §2).
- **The dresser does not help an NPC**: `Dress` (`0x143737D20`) puts a graph into the dresser's list
  (`dresser+0x10`, 0xF0-byte entries) and slot record (`+0xC0 + slot*0x28`); those names are part of the
  **resource key** read by the next build (`0x143780B20` inside `0x14378FDD0`). On an NPC built earlier
  nothing changes: matches the live test "queued, nothing loads" (human_looks.md §2).
- **The game does have a "build a new visual from a dresser + rig + part list" path outside agent
  creation**: protected function `0x150EA2C10` [old `0x1512BF130`] (VMP; no static caller) builds the
  key and a new visual (`0x14378FDD0` + `0x143707800`) from a holder object and stores it at
  `holder+0x30`. It is the candidate for the player's own re-dress **[inferred]**. Who swaps its result
  into the entity is the missing piece; find it live (§4).
- **Practical way to make the change feel instant now** (no engine surgery): keep the respawn, but
  build the new look's resource **before** the swap and keep the old human visible until the new one is
  built (§3 A). The resource cache is keyed by the look, so the new human then appears as soon as it is
  spawned. True in-place (swapping the graph instance of a live, animated agent) is possible in
  principle (§3 B) but is the kind of change that crashed on 11-19 (remote_gear_v2.md); do it only after
  the live trace of §4.

## 1. How an NPC visual is built [code]

### 1.1 `ClientAgent_BuildVisual(agent)` = `0x1437A6D40` [old `0x1437A6D60`] (client-agent virtual)

```
if (!0x141DAEE20()) return
if (0x141D1C4E0(agent) == 0) { if (agent+0xB00) lock agent+0xA90; 0x144186B90(dresser, agent+0xAF8) }  // id list
else                          { lock agent+0xA90; 0x1436F2BD0(dresser) }
desc = { rig = agent+0x980, dresser = agent+0xA88 (ref), parts = copy of agent+0xAE8, colours (0x1441E6850) }
if (*(agent+0x9E0)+0x10 == 0) {                         // no graph instance yet
    owner = *(0x1438E32E0(agent+0xE8) + 0x90)
    0x143594810(owner, &cached, entityGuid)              // per-GUID visual cache
    if (cached) agent+0x9D8 = cached
    else {
        visual = 0x143707B90(&ok, &desc, graphDef(*(*(agent+0xE8)+0xD0)+0x18), 0, agent, agent+0xE8, &tmp)
        agent+0x9D8 = visual;  0x143671EE0(owner, entityGuid, &agent+0x9D8)   // cache it
    }
    *(agent+0x9E0)+0x10 = *(agent+0x9D8)+0x18           // the entity's graph instance = the visual's
}
if (0x1437A7580(agent+0x9E0 holder, agent+0x9D8)) {     // [old 0x1437A75A0] instance ready
    if (*(agent+0x540)+0x288 || +0x289) 0x144219970(agent, visual, dresser)  // dresser rebuild + copy into the graph
    agent+0xC3C = 1
    for (c : agent+0x390 list) c->vfunc[+0x18]()         // components bind to the instance
    extra graph objects from agent+0x990 / +0x9C0 / +0x9A0 / +0x9B0 → agent+0xAC8 / +0xAE0 / +0xAD0 / +0xAD8
    return 1
}
return 0
```

Consequences:
- **Per-GUID cache**: a human respawned under the same entity GUID gets the cached visual back, our list
  rewrite never runs. Our respawn uses a new GUID (it works); keep it that way **[inferred]**.
- The hook point we use (entry of `0x1437A6D40`) runs on a loader thread (human_looks.md §3).

### 1.2 The visual: `0x143707B90(&ok, desc, graphDef, ...)` [old `0x143707BB0`]

- `0x14378FDD0(&res, &ok, desc)` [old `0x14378FDF0`]: key = `rig` + `" + "` + each dresser graph name
  (`0x143780B20(dresser, &names)`) + `" + "` + each part of `desc+0x18`, then, if `desc+0xC0`, `%i`
  (`desc+0x90`) and the tint colours (`desc+0x50..+0x7C`, lists `desc+0x30` / `+0x40` of 0x70-byte
  entries) packed as `%d`. Lookup in the global cache `0x148E21330` (`0x143779890`); else a new resource
  (0x38 bytes, vtable `0x146195440`).
- Visual object 0x20 bytes, vtable `0x146195458`: `+0x10` resource, `+0x18` graph instance made by
  `0x143707800(visual, graphDef, ...)` [old `0x143707820`] (instance components at `instance+0x108`,
  0x20-byte entries keyed by type descriptor at `+0x18`: `0x148DBCDE8` holds the prefab pointer,
  `0x148DB6830` six refs, `0x148E222A8` the dresser's customization variable). With an id list
  (`desc+0xC1`) it applies it to the instance (`0x144188D70`, old `0x144188D90`).
- `0x1437A7580(holder, visual)`: if `holder+0x10` is empty, makes a graph instance from
  `*(visual+0x18)+0x260` / `+0x298`; then places it (transform from `*holder+0x94`). The holder
  `*(agent+0x9E0)` is `C_RenderHolder` in our SDK.

### 1.3 Who builds visuals (callers of `0x143707B90`) [code]

| caller | what |
|---|---|
| `0x1437A6D40` BuildVisual | client agent creation (above) |
| `0x1441918B0` ghost loader step | builds the NPC visual from the config draw before the agent exists (`loader+0x48`) |
| `0x1438DB930` | an entity component that builds a visual from an NPC graph + seed + distribution (`+0x348`, `+0x358`, `+0x308..`) and stores it at `+0x318`: a "character visual" entity, no agent |
| `0x1434F10E0` | builds a visual from a fresh dresser (`0x1436A80F0`) and empty part list: preview |
| `0x143F241F0` | not read |
| `0x150EA2C10` (VMP) | calls `0x14378FDD0` + `0x143707800` itself: rebuild from `holder+0x70` dresser, `+0x88` rig, `+0x78` parts, `+0x68` graph def, `+0x28` prefab; result at `holder+0x30` |

None of them is an "outfit change on a live NPC". No mission/cutscene outfit swap was found: cutscene
variants are separate graph objects (`cus_01_gear_cin`, `cus_16_gear_mq530_dead_zakru_cin`, `cus_08_hair_mq740_cin`
in the asset list) drawn on separate cutscene characters **[file + inferred]**.

## 2. The dresser (Na'vi gear) [code]

`D = *(clientAgent+0xA88)` (vtable `0x146193A68`):
- `Dress(D, item, 0)` = `0x143737D20`: slot = `type+0x130`; clears the slot's graph (`0x1437FE9A0`);
  `graph = item->vf[+0x10](item, D+0x5EC gender, 0)`; `0x1436F0B30(D, &slot, graph)` adds it to the list
  `D+0x10` (0xF0-byte entries, slot at `+0xA4`); parts path (`0x1438173D0`, `0x1436F0CC0`) unless the
  item has visual overrides; slot record `D+0xC0+slot*0x28` = `{graph name, item type, 0, active 1}`.
- `ClearSlot(D, &slot)` = `0x1438232E0`. Rebuild of the texture/colour maps `0x14381B6C0`, copy into the
  graph instance `0x1436F4A50(D, instance)`; `0x144219970(agent, visual, D)` does both (gated by
  `*(agent+0x540)+0x28A` and `*(agent+0x690)+0x60 → +0x60`).
- The graph names in `D+0x10` enter the **resource key** of the next build (§1.2). So the dresser is the
  input of a rebuild, not a live attachment. For the player, the instant change then means the game
  rebuilds and swaps the player's visual (candidate: `0x150EA2C10`) **[inferred]**.
- An NPC's dresser is empty (human_looks.md); NPCs have the same component class (same vtable), so the
  same rebuild could run on them if we drive it **[inferred]**.

## 3. Ways to an instant swap

### A. Pre-built look, same respawn (recommended first)

1. When the creator previews or confirms a look, build its resource ahead: on a loader/worker thread,
   `desc` = `0x1436A7DF0(desc)` init, rig = the human's rig string, parts = the new list (engine strings
   as `WriteLookList` makes them), dresser = a fresh one (`0x1436A80F0(mem 0x6B0, isMale, &type)`, as the
   preview `0x1434F10E0` does), then `0x143707B90(&ok, desc, 0, 0, 0, 0, &tmp)` like the preview (no
   graph def, no agent). Keep the returned visual (refcount) until the swap: it pins the resource and its
   streamed meshes in the global cache.
2. Spawn the new human (new GUID, as now) **while the old one stays visible**; when the new replica's
   `BuildVisual` has returned 1 (our hook sees it), hand the follow/retarget to it and remove the old one
   in the same frame. The key is identical to the pre-built one, so the build finds the resource loaded.
3. Release the pre-built visual (`0x1432611B0`, the refcount release).

Threads: the pre-build where the game builds visuals (loader thread / worker); spawn and the
follow/retarget switch on the threads they use today (server tick `s ...`, client main thread).

### B. True in-place (research needed)

For the existing agent `A` (client agent):
1. Build `V = 0x143707B90(&ok, desc(new parts, rig A+0x980, dresser A+0xA88), graphDef, 0, A, prefab, &tmp)`.
   `graphDef` and `prefab` must come from the live visual because `A+0xE8` is gone: `prefab` is the value
   of the `0x148DBCDE8` component of `*(A+0x9D8)+0x18`, `graphDef` is `*(instance+0x260)` **[inferred
   from `0x1437A7580`]**.
2. Wait until V's resource is streamed (poll the readiness the game uses; not identified).
3. On the client main thread: `A+0x9D8 = V`, `*(A+0x9E0)+0x10 = *(V+0x18)`, then the tail of
   BuildVisual: `0x1437A7580(holder, V)`, `0x144219970`, `A+0xC3C = 1`, `vf[+0x18]` of each component in
   `A+0x390`. The old instance must be released only after the animation and render systems dropped it.
4. Replace the per-GUID cache entry (`0x143671EE0`) so a re-stream of the agent keeps the new look.

Risks: the animation object (`A+0x1A8`), the retarget and the capsule hold bone data of the old
instance; skeleton sizes can differ between looks; the 11-19 crash was an in-place body rebuild. Only
after §4 shows how the game itself swaps the player's visual.

## 4. Live checks (exact, trace only first)

1. **How the player's own re-dress works**: hook `0x14378FDD0` (resource key/build, CODE `0x14378FDD0`)
   with a trace of the return address and the first 200 chars of the key; change the Na'vi's top in the
   inventory. Expect a new key and a caller inside the VMP region (`0x150EA2C10`). Then trace
   `*(player+0x9D8)` and `*(*(player+0x9E0)+0x10)` each frame for 2 s: if they change, the game swaps the
   visual and the instance; the frame where they change gives the swap code (hardware breakpoint on
   `*(player+0x9E0)+0x10` write, or a per-frame compare with the call stack).
2. **Cache by GUID**: after `human off`, read the cache entry for the old GUID (`0x143594810` with the
   owner of a live human): present or gone.
3. **Pre-build (A)**: on the console thread, build a visual for a part list never worn this session
   (descriptor as in §3 A), keep it, spawn a human with that look: measure spawn-to-visible against an
   unbuilt look (the 3 s today).
4. **NPC dresser**: on a spawned human, `0x1436F0B30(D, &slot, "blue/graph objects/gear/g_hmn_mask_01.mgraphobject")`
   then `0x150EA2C10`-like rebuild is NOT to be tried before 1.; only read `D+0x10` count before/after.

## 5. Addresses (build 6afc9cd7)

| what | new | old |
|---|---|---|
| BuildVisual (client-agent virtual; pointer at `0x146193B40` in the old vtable data) | `0x1437A6D40` | `0x1437A6D60` |
| visual build `(&ok, desc, graphDef, 0, agent, prefab, &tmp)` | `0x143707B90` | `0x143707BB0` |
| graph instance setup | `0x143707800` | `0x143707820` |
| resource key + cache `(&res, &ok, desc)` | `0x14378FDD0` | `0x14378FDF0` |
| resource cache lookup (cache `0x148E21330`) | `0x143779890` | `0x1437798B0` |
| dresser graph names `(dresser, &list)` | `0x143780B20` | `0x143780B40` |
| descriptor init `(desc)` | `0x1436A7DF0` | `0x1436A7E10` |
| new dresser `(mem 0x6B0, isMale, &type)` | `0x1436A80F0` | `0x1436A8110` |
| instance attach `(holder, visual)` (thunk) | `0x1437A7580` | `0x1437A75A0` |
| per-GUID visual cache lookup / store (thunks) | `0x143594810` / `0x143671EE0` | `0x143594830` / `0x143671F00` |
| dresser rebuild + copy `(agent, visual, dresser)` | `0x144219970` | `0x144219990` |
| visual rebuild from a holder (VMP) | `0x150EA2C10` | `0x1512BF130` |
| Dress `(dresser, item, 0)` | `0x143737D20` | `0x143737D40` |
| dresser add graph `(dresser, &slot, name)` | `0x1436F0B30` | `0x1436F0B50` |
| ClearSlot `(dresser, &slot)` | `0x1438232E0` | `0x143823300` |
| dresser texture/colour rebuild / copy into graph | `0x14381B6C0` / `0x1436F4A50` | `0x14381B6E0` / `0x1436F4A70` |
| preview visual | `0x1434F10E0` | `0x1434F1100` |
| client body rebuild (play_as_human.md) | `0x14381B4F0` | `0x14381B510` |
| data: visual vtable / resource vtable / key separator `" + "` | `0x146195458` / `0x146195440` / `0x145BD1AB0` | same |
