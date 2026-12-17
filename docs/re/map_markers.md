# Map and compass markers: the MapReference system (static analysis, work in progress)

Goal: show each remote player on the world map and the compass (FiveM-style blips), plus markers
placed by server scripts. Build 6afc9cd7 (`_external/re/new/afop_dump.exe`); **all code addresses are
for that build**. Data addresses (vtables, type descriptors, tables) are the same in both builds.
Ghidra (old build 69bc83b2) was read at `new + 0x20` in this region. Tags: [code] read in decompiled
code, [inferred] deduced, [live] not yet (nothing here was run).

Older notes: `map_marker.md` (custom markers list `mc+0x38`, waypoint, ground raycast; old-build
addresses there are `new + 0x20`).

## 1. Names

- Map component: `BClient_AgentMapComponent` (strings `BClient_AgentMapComponent::UpdateFogOfWarTexture`,
  `::UpdateQuests` at `0x1463749c8`/`0x146374a18`). Local player entity `+0x298` (map_marker.md).
- Map UI: `BClient_UIWorldMap` (`0x1463eb4c0`, shaders `blue/shaders/UIWorldMap/`). Compass widget
  `UICompass` (`0x1462656e0`), HUD piece `Compass` (`0x1462a0880`).
- A marker on map/compass is a **MapReference** (`RClient:MapReference` `0x14626f778`). Script nodes
  receive MapReference *handles*; `*(handle + 0x28)` is the MapReference object [code].

## 2. MapReference types (enum registration `0x149b30e30`, 0x38-byte entries) [code: table; inferred: values]

| Value | Name | Value | Name |
|---|---|---|---|
| 3 | Player | 13 | Harvest |
| 4 | Player Death | 14 | Ping |
| 5 | Landmark | 15 | Mark |
| 6 | Skill Tree | 16 | Player Spawn |
| 7 | Dynamic Campaign | 17 | Custom Marker |
| 8 | Encounter | 18 | Photo Waypoint |
| 9 | Vendor | 19 | Open World Activity |
| 10 | Player Waypoint | 20 | Group |
| 11 | Quest Marker | 21 | Area |
| 12 | Quest Clue | | |

Entry layout read as `{u64 value, 0, char* name, flags, ptr, u32 hash 0x80000F16+i, ptr}`; values 0..2
are not in this table (their names were not found).

## 3. Script nodes on MapReferences (`Blue/Map Ref/...`)

A node registration (`.data`) is `{0x40, flags, char* name, char* path, u32 id, 0, descriptor vtable}`;
descriptor vtable slot 10 = factory; the factory's instance vtable slot 12 = Execute `(node, ctx)`,
inputs at `ctx+0x28` (array of handles, count `& 0xFFFF` at `+0x1C`), outputs at `ctx+0x20` [code].

| Node | Execute (new) | What it reads [code] |
|---|---|---|
| GetName | `0x143A4BDB0` | u32 `ref+0x88` |
| GetPosition | `0x143A4BFD0` | `ref->vf[0x68/8]()` returns `float[3]*`; default `0x148DB4E58` |
| GetGroupMemberIndex (name per registration) | `0x143A4C380` | `ref->vf[0x58/8]()`, then `+0x28 == 2` |
| GetIconImage | `0x143A4C4C0` | cast to TD `0x148EB9C38`, `*(ref+0xA0) + 8` (16 B) |
| GetPlayerProfile | `0x143A4CF20` | cast to TD `0x148EB9CD0`, 16 B at `ref+0x98` |
| GetAttachedTo | `0x143A4CBF0` | cast to TD `0x1493AB468`, ref-counted ptr `ref+0xB0` |
| SocialMarker life time | `0x143A4D010` area | cast to TD `0x148EB9D30`, `now - *(ref+0xC0)` |
| GetUID | `0x143A4D210` | cast to TD `0x148EB9D30`, u32 `ref+0xB8` |
| CustomMarker icon | node at `0x143A4BF00` area | cast to TD `0x148EB9E38`, byte `ref+0x90` |

`0x1453430AC` is `__RTDynamicCast(obj, 0, srcTD, dstTD, 0)`; `0x1490AEAC8` is the MapReference base
type descriptor [code].
