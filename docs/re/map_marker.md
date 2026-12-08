# Map marker, waypoint, ground height (static analysis)

Build of 2026-03-19, dump `_external/re/afop_dump.exe`, image base `0x140000000`. Patterns from
`sigmaker.py`, unique in `afop.exe` and `afop_dump.exe`. Positions are **absolute world floats
`(x, height, z)`**, the same space as the entity position at `ent+0x94` (player.md). Graph nodes add or
subtract the graph sector origin (`int16 * 1024.0`, constant `0x1460C1C8C`) at their pins. The stored
values do not have that offset.

Getter chain shared by everything below:

```
Entity* ent = GetLocalPlayerEntity();         // 0x1435A16B0 (player.md), client side
MapComp* mc = *(MapComp**)(ent + 0x298);      // getter 0x14377A810 = mov rax,[rcx+298h]; ret
```

## 1. Custom markers (the pins placed on the map with an icon)

### Storage (high confidence)

`mc+0x38` is a hash map keyed by marker UID (the client copy of the persistent `myCustomMarkers`):

| Off | Type | Value |
|---|---|---|
| `mc+0x38` | entry* | entry array (dense, insertion order; hash buckets follow it) |
| `mc+0x40` | u32 | count (`0x143D9BF80`: `count + 1 < 0x33`, so 50 markers at most) |
| `mc+0x44` | u32 | capacity |

Entry, 0x28 bytes (insert `0x140B46590`):

| Off | Type | Value |
|---|---|---|
| 0x00 | u64[2] | UID |
| 0x10 | void* | vtable `0x14590AD88` |
| **0x18** | **float[3]** | **position x, height, z (absolute world)** |
| 0x24 | u8 | icon index |
| 0x25 | u8 | color index |

Newest marker = entry `count - 1`. A remove probably swaps the last entry into the hole (not checked),
so with more than one marker "last" is not always "newest". Use the hook below to track the newest.

```
uint32_t n = *(uint32_t*)(mc + 0x40);
if (n) { float* p = (float*)(*(uint8_t**)(mc + 0x38) + (n - 1) * 0x28 + 0x18); }
```

### Functions

| What | VA | Pattern | Conf. |
|---|---|---|---|
| `MapComp::AddCustomMarker(mc, const float pos[3], u8 icon, u8 color)`: called by the submit node (`0x1444034E3`). Builds the MapReference, the persistent element (pos at `+0x38`, icon `+0x44`, color `+0x45`, UID `+0x58`) and inserts it into `mc+0x38` | `0x143D839C0` | `48 89 5C 24 20 55 56 57 48 83 EC 40 8B` | High |
| `CustomMarkerMapRef` ctor `(this, const float pos[3], u8 icon, u8 color, u8 flag=1)`, 0x98 B object, vtable `0x146266FC0`, pos at `+0x60`, icon `+0x90`, color `+0x91`. Callers: `0x143D839C0` (add), `0x1443C53E0` / `0x144401830` (`BClient_CreateCustomMarker` node, a preview MapReference that is not yet in the list) | `0x143994750` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 41 0F B6 F9 41` | High |
| `BClient_GetCustomMarker` node Execute: a stub that outputs default values | `0x1443FD320` | n/a | High |

**Hook route:** hook `0x143D839C0` and copy `rdx[0..2]` (float x, height, z) after calling the original.
It runs only for markers that the player submits. Reading `mc+0x38` needs no hook.

## 2. Waypoint (the GPS target, also set by "Set Waypoint")

| What | Where | Conf. |
|---|---|---|
| Resolved waypoint position | `float[3]` at `mc+0x20`, valid flag `u8` at `mc+0x2C` (`0x1444155E0` = `BClient:MapNode:GetWaypointPosition3D` reads exactly this) | High |
| Waypoint MapReference | `wp = *(*(mc+0x4148) + 0x28)`; pos `float[3]` at `wp+0x60` (setter `0x141F67E30`), active `u8` at `wp+0xC0`. Reset writes `(32767, 32767, 32767)` and clears `+0xC0` (`0x144415750`). Linked map reference (waypoint on a marker) `*(wp+0xB8)` | High |
| `SetWaypointPosition(mc, const float pos[3])` | `0x143E7B450`, `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 99 48` | High |
| `SetWaypointMapReference(mc, ref*)` | `0x143E7B4E0` | High |
| GetWaypointPosition3D Execute | `0x1444155E0`, `40 53 48 81 EC 80 00 00 00 48 83 7A 20` | High |

The code that refreshes `mc+0x20` from the MapReference was not found (candidate: the map
component update). For `/tpm`: use the waypoint when `mc+0x2C != 0`, otherwise the last custom marker.

**Height:** both stores hold a 3D value. The map UI passes a 3D position, but where its height comes
from (map heightmap, 0, or a camera ray) is **unknown**. Do not trust it for ground placement. Use §3.

## 3. Ground height: downward physics raycast (client, main thread)

The `RClient:TargetPointToGround` node ("Client/Path/Target Point to Ground", Execute `0x14357A1A0`,
pattern `48 8B C4 55 48 8D A8 E8 ? ? ? ? 81 EC 10 02 00 00 0F`) shows the call:

```
world = *(*(*(void**)0x149ADB058 + 0x128) + 0x28);   // client world (player.md chain)
query = *(void**)(*(uint8_t**)(world + 0xD0) + 0x18);
bool hit = RayCastDown(query, const float start[3], filter = (void*)0x148E06E30, Result* res);
float* hitPos = (float*)((uint8_t*)res + 8);          // 0x143407FF0 = lea rax,[rcx+8]
```

| What | VA | Pattern | Conf. |
|---|---|---|---|
| `RayCastDown(query, start, filter, res)`: ray from `start` to `(x, y - 4096, z)` (`0x1457DC014` = 4096.0), via `(*(query+8))->vf+0x10(impl, start, end, filter, res)`, then `0x141C78D80(query, *(u32*)(filter+0x18), res)`. 23 callers | `0x141D764F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 F3 0F 10 02` | High (what it does) |
| Static filter used by the node (`0x80100400, 0x2010, …`) | `0x148E06E30` | data | High |

`Result` is 0x1E0 bytes. The node initialises it like this (Medium confidence, copy the node exactly):
all zero, except `+0x40` = `res+0x58` (inline buffer, 224 B), `+0x4C` = `0x80000004`, `+0x50` = `4`,
`+0x140` = `res+0x158` (inline buffer, 136 B), `+0x14C` = `0x80000008`, `+0x150` = `8`. Afterwards the node
frees the arrays if they moved to the heap (`0x14007CB90` when the `+0x4C`/`+0x14C` high bit is clear,
then `0x1401833E0(res+0x40)`) and releases the ref at `+0x20` (`0x143261190`) if it is non-zero.
The node first moves the start by `-0.5 * dir`, where `dir` is the normalised `float[3]` at
`LocalPlayerInfo+0x3C` (`world+0x3E8`). That step can be skipped.

Use for `/tpm` (client main thread, start from about y = 2000):

1. If the target is streamed (close), raycast at `(x, 2000, z)` and teleport to `hit + (0, 0.5, 0)`.
2. If it is far, physics there is not loaded yet, so the raycast misses (candidate, not tested). Teleport to
   `(x, markerY or a safe high value, z)` with the server teleport controller (world.md 2b, it waits for
   streaming). Then raycast on the client and correct the position, or let the player fall.

Not used: "Terrain Height" (`0x1458CEA88`, a spawn condition), `Blue/Tablet/Get Height Map`
(Execute `0x143C469C0`, not decompiled; probably a tablet UI resource) and `HarvestableConfigSpawnScenario_AboveTerrainHeight`.
No CPU terrain-height query was found. On the server thread, the server world's equivalent of
`world+0xD0` was not traced.
