# Map and compass markers: the MapReference system (static analysis)

Goal: show each remote player on the world map and the compass (FiveM-style blips), and let server
scripts add and remove their own markers (a shop, a meeting point).

Build 6afc9cd7 (`_external/re/new/afop_dump.exe`). **Every code address here is for that build.**
Data addresses (vtables, type descriptors, tables, globals) are the same in both builds. The old build
in Ghidra was read at `new + 0x20` for the code from `0x14345..` to `0x1444..`, and at `new - 0x20` for
`0x141..` and `0x1432..`; `0x14007C270` did not move. Each address used was mapped by matching its
masked bytes. Tags: **[code]** means read in
decompiled or disassembled code, **[inferred]** means deduced. Nothing was run live.

Older notes: `map_marker.md` covers the custom-marker list `mc+0x38`, the waypoint and the ground raycast.
Its old-build addresses are `new + 0x20`.

## 0. Summary

- Everything drawn on the world map and the compass is a **MapReference** (`RClient:MapReference`).
  Each client world has one manager that holds them all: `mgr = *(clientWorld + 0x200)` [code]. The
  game creates an object with its allocator and registers it. `Register` returns a ref-counted handle,
  and the object is removed through that handle. The manager owns the object and deletes it after
  `Remove` [code].
- Each MapReference has a **type**, from an enum of 22 values (Player, Custom Marker, Ping, ...). The map
  and compass are script graphs. They read the manager's per-type lists through the
  `Blue/Map Ref/...` nodes [code]. Which types the compass draws is decided in those graph assets, which
  could not be read statically.
- **Moving markers do not follow their entity on their own.** An "attached" reference keeps its entity's
  handle, but its position is a plain `float[3]` at `ref+0x60`. The game calls `SetPosition(ref, pos, 1)`
  every frame for each moving marker [code]: the local player's marker (`ClientAgent::Update`), the
  co-op partners' markers (group member update) and marked targets (Mark manager).
- **The game already has a co-op partner path, and it is the best fit.** For each member of the online
  group, the game creates two references [code] (§5.2):
  - a **"Player"** reference (`AttachedMapReference`, vtable `0x146266888`, type 3);
  - a **"Player Waypoint"** reference (type 10).

  Every frame it moves the "Player" reference to the member's agent (`agent+0x94`). When that agent is
  not streamed, it uses the member's replicated position instead. Offline there is no group, so nothing
  creates these references for our remote players. We can create the same objects ourselves.
- For fixed script markers, use a **Custom Marker** reference (type 17, with an icon index and a color
  index; the same pins the player places). Create it **directly** with `persist = 0`. Do not use
  `AddCustomMarker` [code] (§6):
  - it writes the marker into the player's replicated block, which ends up in the savegame;
  - it refuses past 50 markers.
- Threading: every caller found runs on the client main thread (the client world's frame and the agent
  updates). `Register`, `Remove` and `Update` take the manager's locks (`+0x178`, `+0x180`);
  `SetPosition` takes none. Call everything from the module's main-thread frame (`Game::PollFrame`,
  where `MapTeleportFrame` runs) [inferred].

## 1. Getting the manager

```
clientWorld = *(*(*(void**)0x149ADB058 + 0x128) + 0x28)    // the chain map_teleport.cpp uses (kClientModule)
            // or agent->vf[0x108/8]() on a client agent; the game uses both [code]
mgr         = *(clientWorld + 0x200)                        // getter 0x1438E3440: mov rax,[rcx+200h]; ret [code]
```

The client world's frame function `0x14395FAF0` calls two updates [code]:

- `MarkManager::Update(*(w+0x538))` (`0x143B93340`);
- `MapRefManager::Update(*(w+0x200), 0)` (`0x143B92B60`).

Its direct caller was not found (it is reached through a pointer). It is assumed to run on the main
thread [inferred].

## 2. Types and classes

The type enum is registered in `.data` as 0x38-byte entries `{ptr, u64 value, 0, char *name, flags, ptr,
u32 hash}`, from Fast travel (0, `0x1498EE6A8`) to Area (21, `0x149B31220`) [code]. Vtable slot 5 of
each class returns its entry (`*global - 0x28`), and `GetTypeIndex(ref, &out)` `0x141D27A20` reads
`entry+8` [code]. Each class below was matched to its type through that global, read in the dump [code].

| Type | Name | Class vtable | Size | Constructor (new) | Created by (new) |
|---|---|---|---|---|---|
| 0 | Fast travel | `0x145C548F0` | | `0x141C027B0` | shared code |
| 1 | Dummy | `0x145C54978` | | `0x141C02750` | |
| 2 | Crafting Station | `0x145C54A10` | | `0x141AB2790`, `0x141C026E0` | |
| **3** | **Player** | **`0x146266888`** (AttachedMapReference) | **0xB8** | **`0x1439952B0(ref, &agentHandle)`**, **`0x143995210(ref, idBlock)`** | `ClientAgent::OnActivate` `0x1437BBE40` (local player), group member `0x1436717F0` |
| 4 | Player Death | `0x146196550` (derives from Player) | 0xB8 | `0x1439952B0`, then its vtable | client agent slot 66 `0x1437BAA90` (local player) |
| 5 | Landmark | `0x1462669A8` | | `0x143994880(ref, landmark)`, `0x143994E90()` | |
| 6 | Skill Tree | `0x146266A40` (derives from Landmark) | | | `0x144390090` |
| 7 | Dynamic Campaign | `0x146266AD8` (derives from Landmark) | | | `0x144390090` |
| 8 | Encounter | `0x146266B70` (derives from Landmark) | | | `0x144390090` |
| 9 | Vendor | `0x146266C08` | | `0x143995580(ref, &entityHandle)` | protected code `0x151401C50` |
| 10 | Player Waypoint | `0x14610A298` (derives from Player) | 0xC8 | Player constructor, then vtable, `+0xC0 = 0`, `+0xB8 = 0` | `0x1437BBE40`, `0x1436717F0` |
| 11 | Quest Marker | `0x146266C90` | | `0x1439953A0`, `0x143995490` | `0x143C33C90` |
| 12 | Quest Clue | `0x146266D18` | | | |
| 13 | Harvest | `0x146266DA0` | | `0x1439947C0(ref, &entityHandle, data)`, which copies `entity+0x94` once | `0x143DBCF50` |
| 14 | Ping | `0x146266EB0` (derives from Mark) | 0xD0 | `0x143994F20`, then its vtable | per player record, social `0x143B253B0` |
| 15 | Mark | `0x146266E28` (derives from Player) | 0xD0 | built inline in `0x143B93340` | Mark manager `*(w+0x538)` |
| 16 | Player Spawn | `0x146266F38` | | | |
| **17** | **Custom Marker** | **`0x146266FC0`** | **0x98** | **`0x143994730(ref, pos, icon, color, persist)`** | `AddCustomMarker` `0x143D839A0`, preview nodes `0x1443C53C0`/`0x144401810` |
| 18 | Photo Waypoint | `0x146267048` | | `0x143995140(ref, pos, string, &handle)` | protected code `0x151E159D0` |
| 19 | Open World Activity | `0x146267158` | | | |
| 20 | Group (map clusters) | `0x1462670D0` | | | manager grouping `0x143A3E4C0` |
| 21 | Area | `0x146266910` | | `0x143994410` | |

Other classes and casts:

- Abstract attached base: vtable `0x1462667D8` (slot 5 is pure).
- Base class: vtable `0x145C4C1B0`, constructor `0x141ABF130`.
- Every class derives from the base type descriptor `0x1490AEAC8`. This was found from the RTTI
  complete-object locators; the class names are stripped [code].
- Script nodes test the class with `__RTDynamicCast` `0x1453430AC(obj, 0, 0x1490AEAC8, dstTD, 0)`
  [code]. The destination type descriptors:

  | Class | Type descriptor |
  |---|---|
  | Player | `0x1493AB468` |
  | Custom Marker | `0x148EB9E38` |
  | Mark | `0x148EB9D30` |
  | Quest Marker | `0x148EB9CD0` |
  | Landmark | `0x148EB9C38` |

## 3. The MapReference object

### Base layout (constructor `0x141ABF130`, size 0x90) [code]

| Off | Type | Meaning |
|---|---|---|
| 0x00 | vtable | |
| 0x08 | u8[16] | UID, made in each constructor (`0x1432BEA10`). Custom markers persist it |
| 0x18 | handle | **the reference's own handle**, set by `Register` (`handle+0x28 = ref`) |
| 0x20 | handle | entity handle (ref-counted, `*(h+0x28)` = the entity or agent), or 0 |
| 0x28 | 0x30 B | name: `{u8[16] id; string at +0x10; u32 at +0x20; u8 at +0x28}`. Getter `0x141D26E30` = `lea rax,[rcx+28h]` |
| 0x58 | ptr | client world, set by slot 3 at registration |
| 0x60 | float[3] | **position** (absolute world, the space of `ent+0x94`) |
| 0x78 | u32 | default `*(0x149A83134)`. Setter `0x141F63A20`; the Player Death code calls it right after creating |
| 0x88 | u32 | 0 |

### Base vtable `0x145C4C1B0`, 16 slots [code]

| Slot | Base (new) | Meaning |
|---|---|---|
| 0 | | destructor. The manager calls `vf0(ref, 1)`, which deletes |
| 1 | `0x141DB30A0` | deserialize (position, UID) |
| 2 | `0x141F2EDF0` | serialize |
| 3 | `0x141E0E800` | on registered: `ref+0x58 = world`. Player overrides it with `0x143B067C0`, which also resolves `+0xB0` |
| 4 | `0x141DA6930` | on removed (no-op) |
| 5, 6 | pure | type entry, reflection info |
| 7 | `0x141DAA4B0` (returns 1) | is active. Player Waypoint: `+0xC0`. Mark and Ping: `+0xC9`. Group: count ≥ 2. Landmark: computed |
| 8 | `0x141DAB4C0` (returns 0) | returns 1 for the Player family |
| 9 | `0x141DADF40` (returns 0) | returns 1 for the Player family, landmarks and quest clues; computed for quest markers |
| 10 | `0x141B5FE70` | filter match (bits 2 and 4 of a filter, tested against slot 7 and `+0x70`) |
| 11 | `0x141D36140` (returns 0) | landmark, vendor or activity data |
| 12 | `0x141D56B50` | **GetPosition**: `ref+0x60`. Player Waypoint overrides it (`0x143ABB010`): the linked reference's position when `+0xB8` is set |
| 13 | `0x141D2DEE0` | offset (the zero vector `0x148DB4E58`) |
| 14 | `0x141D65DC0` | transform or extent |
| 15 | `0x141D2E080` (returns 0) | a category byte (see below) |

Slot 15 returns [code]:

- 1 for Player Waypoint;
- 2 for Player, Mark, Ping, Player Death, Custom Marker, Photo Waypoint, Player Spawn and Quest Marker;
- 3 for the landmarks.

What the byte means is [inferred]: probably a display layer.

### `SetPosition(ref, const float pos[3], bool notify)` `0x141F67E50` [code]

- It writes `ref+0x60` only if the squared distance moved is at least `*(0x1457C3F84)`.
- With `notify` set and `ref+0x58` non-null, it then calls `mgr->vf[0x10/8](mgr, ref+0x18)`, which tells
  the manager that this handle moved.
- It takes no lock. Pattern: `F3 0F 10 51 60 4C 8B CA`.

### AttachedMapReference = "Player" (vtable `0x146266888`, 0xB8 bytes) [code]

| Off | Meaning |
|---|---|
| 0x90 | u8[16] player id (`agent+0x548`, or `block+0`) |
| 0xA0 | u8[16] second id (`agent+0x598`, or `block+0xF8`) |
| 0xB0 | handle of the attached agent, resolved at registration by slot 3 (`0x143B067C0`), always through the world's registry `*(w+0x4C8)`: by the id at `+0xA0` if it is valid (`0x143C826E0`), else by the key of the entity held in `+0x20` |

The two constructors:

- `0x1439952B0(ref, handle *agentHandle)`:
  - runs the base constructor and stores `ref+0x20 = *agentHandle` (with an addref);
  - copies `+0x90` from `agent+0x548` and `+0xA0` from `agent+0x598`, and makes a new UID.

  **It dereferences the agent unconditionally: never pass an empty handle** (it would read address
  0x548). Pattern: `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B FA 48 8B D9 E8`.
- `0x143995210(ref, const u8 *block)`: the same, with the ids taken from `block+0` and `block+0xF8`.
  It leaves `+0x20` empty. This is the group member constructor. Pattern:
  `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 48 8B F2 4C 8B F1 E8`.

The ids are plain 16-byte GUIDs [code]:

| Helper | Address |
|---|---|
| copy | `0x14345C6D0` |
| compare (exact 16 bytes; **zero equals zero**) | `0x14345C7C0` |
| valid (any byte non-zero) | `0x143462860` |

Player Waypoint adds `+0xB8`, the handle of a linked map reference (a waypoint placed on a marker), and
`+0xC0`, the u8 "active" flag [code].

The registry `*(w+0x4C8)`: the only direct caller of its add function `0x143BF9310` is the group
member code (`0x1436717F0`) [code]. The Mark manager also resolves its targets there, so other code
may fill it without calling that function [inferred]. If our remote players are not in that registry,
`+0xB0` of our blips stays empty [inferred]. The script nodes that read `+0xB0` (§7) would then see
no agent. Check `ref+0xB0` live after the first `Update`.

## 4. The manager (`*(world+0x200)`)

### Functions [code]

| What | VA (new) | Pattern |
|---|---|---|
| `Register(mgr, handle *out, ref)` (details below) | `0x1439E2CC0` | `48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 20 49 8B F0 48 8B DA 48` |
| `Remove(mgr, handle *h)` (details below). It is a jump into protected code: callable, unreadable | `0x143B53D80` | `E9 ? ? ? ? EF 32 C7` (fragile) |
| `Update(mgr, force)`: commits the queued adds and removals, deletes removed references, re-groups, links the waypoint | `0x143B92B60` | `40 53 57 41 57 48 83 EC 60` |
| `FindByIdAndType(mgr, outArray, const u8 id[16], const char *typeName)`: under the read lock, every reference of that type whose `ref+0x90 == id` | `0x143AA1270` | `48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 80` |
| `GetListByType(mgr, outArray, const char *typeName)` | `0x143AA14F0` | `48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 80 B9 BC 01 00 00` |
| Handle release (ref count at `h+8`) | `0x1432611B0` | `40 53 48 83 EC 20 8B 41 08 48 8D` |
| Game allocator `operator new(size)` (`xor edx,edx; jmp`) | `0x14007C270` | `33 D2 E9 ? ? ? ? CC CC` |

`Register(mgr, handle *out, ref)`:

1. takes the write lock on `mgr+0x178` (`0x1432A4FF0`);
2. inserts the reference (`0x1439E5F80`);
3. unlocks.

With `ref == 0` it returns the null handle `*(0x149B11FC8)`.

`FindByIdAndType` and `GetListByType` both start with `cmp byte [mgr+0x1BC], 0` and return nothing
while the manager is not ready [code].

`Remove(mgr, handle *h)`:

1. calls `ref->vf[4]()`;
2. clears the waypoint target if the waypoint was on this reference;
3. takes the lock on `+0x180` and queues the removal;
4. sets `mgr+0x1B8 |= 4`.

### Layout [code]

| Off | Meaning |
|---|---|
| +0x08/+0x10 | all handles, sorted |
| +0x18 | per-type lists: `*(mgr+0x18) + type * 0x10` = `{handle *items; u32 count}` |
| +0x28 | UID → handle hash (0x18-byte entries) |
| +0x58 | handle registry (UID → handle, `0x143AA7F20`) |
| +0x60/+0x68, +0x80..0x88 | UID and position of the map reference the waypoint is on |
| +0x90/+0x98 | adds waiting for `Update` |
| +0xB0, +0xC0/+0xC8, +0xD0/+0xD8 | removals waiting, objects to delete |
| +0x128.. | grouping settings (types bitmask, distance). `Group` references are built by `0x143A3E4C0` |
| +0x170 | the client world |
| +0x178 | read/write lock (Register, Find, GetList) |
| +0x180 | lock (Update, Remove, insert) |
| +0x1B0 | time of the last update ("Get Last Update Time") |
| +0x1B8 | dirty flags: 1 added, 4 removed, 8 grouping changed |
| +0x1BC | u8 ready |

How `Update` behaves:

- It runs only when one of these holds [code]:
  - `force` is set;
  - all of: the world's state stack top is 12 or 13, `+0x1BC` is set, and `+0x1B8 != 0`.

  States 12 and 13 are "in world" [inferred]. So **a reference added during loading appears once the
  world is up**.
- When it commits a reference, it calls slot 3, `ref->vf[3](ref, world)`. For "Player", that slot
  resolves `+0xB0` [code].
- **It deletes removed references with `vf0(ref, 1)`** [code]. Therefore:
  - allocate references with `0x14007C270`, never with our own heap;
  - after `Remove`, release our handle (`0x1432611B0`) and never touch the object again.

## 5. How the game makes moving markers

### 5.1 The local player (client agent, vtable `0x146193A80`) [code]

| Slot | VA (new) | What it does with map references |
|---|---|---|
| 20 OnActivate | `0x1437BBE40` | Local agent (`agent+0xCE9` set): creates "Player" (`0x1439952B0` with the handle at `agent+0x28`) into `agent+0xB68`, and "Player Waypoint" into `agent+0xB78`. Remote player agent (`agent+0x514 == 2`): looks them up with `FindByIdAndType(mgr, list, agent+0x548, "Player")` and `"Player Waypoint"`, and stores the first hit into `+0xB68` / `+0xB78` |
| 38 Update | `0x1437CC170` | `if (agent+0xB68 valid) SetPosition(ref, agent+0x94, 1)`, every frame, for **any** agent that holds that handle |
| 22 OnDeactivate | `0x1437BD3F0` | removes "Player Death" (`*(agent+0xB70)`, through `ref+0x18`); removes `+0xB68`/`+0xB78` **only for the local agent**; always releases those two handles |
| 66 | `0x1437BAA90` | local agent only: creates "Player Death" (0xB8, attached) at `agent+0xB70` and calls `SetPosition(ref, agent+0x94, 1)`. Probably the death handler [inferred] |

Client agent fields used [code]:

| Off | Meaning |
|---|---|
| +0x28 | the agent's own handle |
| +0x94 | position |
| +0x514 | kind: 2 = player, 1 = NPC (`actions.md`) |
| +0x548 | player id (16 B) |
| +0x598 | second id (16 B) |
| +0xB68 / +0xB70 / +0xB78 | map references: Player, Player Death, Player Waypoint |
| +0xCE9 | is local (`coop.md`) |

Our remote players' client replicas are player agents (`+0x514 == 2`, `+0xCE9 == 0`;
`clone_context_tick.md`). On activation they look for an existing "Player" reference keyed by their
`agent+0x548`. They find none, because offline only the group creates those.

### 5.2 Co-op group members (the partner's blip) [code]

The group update `0x1436746A0` is called from `0x143B94BE0`. It walks the group's members:
`group = *(owner+0x68)`, an array of member pointers at `*(group+0x20)`, count at `+0x28`. A member
object is 0x400 bytes.

`GroupMember::Update` `0x143675270`:

- Its replicated data is double-buffered: `+0x170..` is copied into `+0x00..` when `+0x2D8` is set.
- It finds the member's agent by the GUID at `+0x48` (in `world+0x100`, then `world+0xD0`) and keeps
  the agent's handle at `+0x3F8`.
- "Player" reference (`+0x3E8`):
  - when the agent exists: `SetPosition(ref, agent+0x94, 1)` and `ref+0x20 = agent handle`;
  - **otherwise: `SetPosition(ref, member+0x10, 1)`**, the replicated position. This is how the
    partner stays on the map out of streaming range.
- "Player Waypoint" reference (`+0x3F0`), updated by `0x143B7D8B0`. If `member+0xF1` (waypoint on) is
  set:
  - `ref+0x60 = member+0x1C..0x24` and `+0xC0 = 1`;
  - `+0xB8` is linked to the map reference whose UID is `member+0x58`.

`GroupMember::CreateMapRefs` `0x1436717F0` runs when `+0x32D == 0 && +0x32E != 0`. It requires
`+0x332 == 0`, `+0x48` set and the agent resolved (`+0x3F8`). It then:

1. registers the member into the world's registry `*(world+0x4C8)` (`0x143BF9310`) and sets
   `+0x332 = 1`;
2. stops there if the agent is local (`agent+0xCE9`);
3. removes any older references (`Remove`);
4. creates "Player" with `0x143995210(ref, member)` (ids from `member+0` and `member+0xF8`), and
   "Player Waypoint".

The destructors `0x1434DF1E0` (member) and `0x1434A3260` (group) call `Remove` on both references and
release the handles.

The "group member index" node Exec `0x143A4C160` [code]:

- casts the reference to Player and needs `+0xB0` (the attached agent);
- returns the index of that player's profile id in the local player's group, or -1. The lookup is
  `0x14359CB60(*(localEntity+0x6E0)+0x1C0, id)`; the group's members are 0x188 B each, with the profile
  id at `+0xF8`.

**For our remote players that index is -1**, because they are not in the local group. Whether the UI
still draws the icon (uncolored) could not be checked statically.

### 5.3 Mark (type 15) and Ping (type 14) [code]

Mark manager `*(world+0x538)`, update `0x143B93340`:

- It keeps a pool of Mark references (0xD0 B), keyed by target GUID. Fields:

  | Off | Meaning |
  |---|---|
  | +0xB0 | the target agent (from the registry `*(w+0x4C8)`) |
  | +0xC0 | time |
  | +0xC8 | kind: `'('` lasts while the target lives; other kinds time out after settings `+0x194` |
  | +0xC9 | active |

- For each mark, `0x143BA32F0` places it on the target's **head bone** through `SetPosition`. The bone
  comes from `Pose_BoneIndex` `0x143DF0500`, with the bone name at settings `+0x250`. Without a bone it
  uses `agent+0x850 -> vf[3]`.
- This is the "marked creature" icon. Related settings strings: `myMarkerMaxDistance`,
  `myMarkerMaxPlayerDistance`, `myMarkerOutOfRangeTimeoutSeconds`, `myPingHeadBoneName`.

Ping: `0x143B253B0` (called from `0x144440B00`), once per player record:

- It subscribes to four replicated blocks (descriptors `*(0x1499A18E0)`, `*(0x1499A18C8)`,
  `*(0x1499A1908)`, `*(0x1499A1920)`).
- It registers one Ping reference (0xD0, vtable `0x146266EB0`) for that player.
- This is the co-op location ping, replicated through the pinging player's agent. Script nodes:
  `BClient_CreateAndSetSocialPing`, `BClient_CreateAndSetSocialMarker`.

## 6. Custom markers (fixed pins with icon and color)

Constructor `0x143994730(ref /*0x98*/, const float pos[3], u8 icon, u8 color, u8 persist)` [code]:

- `+0x60` position, `+0x90` icon, `+0x91` color, `+0x92` persist; makes a new UID.
- Pattern: `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 41 0F B6 F9 41`.

`AddCustomMarker(mc, pos, icon, color)` `0x143D839A0` [code]:

- calls that constructor with `persist = 1`, then `Register`;
- writes the marker into the local agent's replicated custom-marker block. This is the persistent
  `myCustomMarkers`: record `*(agent+0x7A8)`, descriptor `*(0x1499A12A0)`, block fields `+0x38` pos,
  `+0x44` icon, `+0x45` color, `+0x58` UID;
- writes it into `mc+0x38`;
- enforces the limit of 50.

`RemoveCustomMarker(mc, handle*)` `0x143E67E50` updates `mc+0x38` and the block **only if `+0x92` is
set**, then does the generic remove [code]. So when the player deletes, on the map, a marker we created
with `persist = 0`, it is removed cleanly. Our handle then points to a dead object: check
`*(h+0x28) != 0` before each use.

**Risk:** `PersistCustomMarker(mc, handle*)` `0x143E80580` (the "edit marker" path) writes any custom
marker into the block and `mc+0x38` **without checking `+0x92`** [code]. If the map UI lets the player
edit or move one of our markers, it becomes a saved marker. Check this live (§9 step 5). If it happens,
hook `0x143E80580` to skip our UIDs.

The icon and the color are indices into the UI's custom-marker palette. The palette size was not found
statically.

## 7. Script nodes

A node registration in `.data` is `{0x40, flags, name, path, id, 0, descriptor vtable}` (for example
`0x149B30CE0`). Slot 10 of the descriptor vtable is a factory. Slot 12 of the instance vtable is
`Execute(node, ctx)`, with the input handles at `ctx+0x28` and the outputs at `ctx+0x20`.

**The registered names do not always match the factories**: for some nodes the registration list and
the vtable list are offset. The Execs below are therefore described by what they read [code]:

| Exec (new) | Reads |
|---|---|
| `0x143A4C680` | the name struct at `ref+0x28` (Get Name) |
| `0x143A4BFD0` | `ref->vf[13]()` (position offset) |
| `0x143A4BF00` | custom marker icon `+0x90` (-1 if not a custom marker) |
| `0x143A4BE30` | custom marker color `+0x91` |
| `0x143A4C160` | group member index of a Player reference (§5.2) |
| `0x143A4CBF0` | Player `+0xB0` (attached agent) |
| `0x143A4C4C0` | landmark icon `*(+0xA0)+8` |
| `0x143A4CF20`, `0x143A4C5B0` | quest marker `+0x98` (16 B), `+0xD0` |
| `0x143A4D210`, `0x143A4D140`, `0x143A4D010` | Mark `+0xB8`, `+0xC8`, age from `+0xC0` |

## 8. Implementation plan

Everything runs on the client main thread (`Game::PollFrame`). New addresses go into
`sdk/addresses.inl` (CODE entries take their first bytes from `registry_signatures.py`). Typed
`C_MapReference`, `C_AttachedMapReference` and `C_MapReferenceManager` classes go into `sdk/`.

1. **Registry entries:**

   | Kind | Name | RVA |
   |---|---|---|
   | CODE | `MapRefManager_Register` | `0x39E2CC0` |
   | CODE | `MapRefManager_Remove` | `0x3B53D80` |
   | CODE | `MapRef_SetPosition` | `0x1F67E50` |
   | CODE | `AttachedMapRef_CtorFromIds` | `0x3995210` |
   | CODE | `AttachedMapRef_CtorFromAgent` | `0x39952B0` |
   | CODE | `CustomMarkerMapRef_Ctor` | `0x3994730` |
   | CODE | `Game_New` | `0x7C270` |
   | CODE | `Handle_Release` | `0x32611B0` |
   | VTABLE | `AttachedMapRef` | `0x6266888` |
   | VTABLE | `PlayerWaypointMapRef` | `0x610A298` |
   | VTABLE | `CustomMarkerMapRef` | `0x6266FC0` |
   | DATA | `ClientModule` (already used by map_teleport) | `0x9ADB058` |

2. **Remote player blips** (new `game/map_blips.cpp`, one blip per remote player):
   1. `ref = Game_New(0xB8)`.
   2. Build a zeroed id block of 0x108 bytes, with a **unique non-zero GUID** at `+0`. For example
      `"MPRATAVA" + player index`, like our replication GUIDs. Leave `+0xF8` zero. Call
      `AttachedMapRef_CtorFromIds(ref, block)`.
      - The unique `+0x90` stops a replica's `OnActivate` from adopting another player's reference
        (with zero ids, `FindByIdAndType` matches every zero id).
      - A zero `+0xA0` makes slot 3 look `+0xB0` up by the entity in `ref+0x20` (§3: it may still
        stay empty if the registry does not know our replicas).
      - This constructor also works while the replica does not exist yet (far players).
   3. If the replica exists, set `ref+0x20` to its handle (`replica+0x28`, with an addref) **before**
      registering, so that slot 3 can try to resolve `+0xB0` from it [inferred].
   4. `MapRefManager_Register(mgr, &handle, ref)`, and keep `handle`.
   5. Every frame:
      - if the replica exists (`ReplicaOfPlayer`): `MapRef_SetPosition(ref, replica+0x94, 1)`, and
        keep `ref+0x20` on the replica's handle (addref/release, as `0x143675270` does);
      - otherwise: `SetPosition(ref, serverPos, 1)` with the position relayed by our server, so the
        blip stays on the map at any distance.
   6. On despawn or disconnect: `MapRefManager_Remove(mgr, &handle)`, then `Handle_Release(handle)`.
      Do the same for every blip on world unload and before a hot reload of the module (the objects
      outlive the module).
   7. Optional: a "Player Waypoint" for the remote player's waypoint, sent by our server. Size 0xC8:
      the id constructor, then vtable `0x14610A298`, `+0xB8 = 0`, `+0xC0 = 1`.
3. **Fallback, if type 3 is not drawn for players outside the group:** the same plan with a Custom
   Marker (`CustomMarkerMapRef_Ctor(ref /*0x98*/, pos, icon, color, 0)`) moved every frame with
   `SetPosition`. The result is a moving pin with an icon of our choice and no name.
4. **Script markers.** Server → client messages: `{id, pos, icon, color}` and `{remove id}`.
   - Create a Custom Marker with `persist = 0` and `Register` it.
   - `SetPosition` when the marker moves.
   - To remove it: `Remove`, then release the handle.
   - Keep a map from id to handle, and check `*(h+0x28)` before each use (the player may have deleted
     the marker).
   - Add the hook from §6 if editing makes markers persistent.
5. **Names:** the name struct at `ref+0x28` (a 16-byte id plus a string) is the obvious place for a
   label. Whether the map tooltip shows a raw string from it is unknown: try it once steps 2 and 4 work.
6. **Checks** (`core/checks.h`):
   - the number of our live handles equals the number of our references (found by their ids) in
     `GetListByType(mgr, "Player")`;
   - no reference is left after a disconnect.

## 9. Live checks for the main session

Steps 1 to 3 are read-only (console `r`/`rq`). Steps 4 and 5 use `call`.

1. Manager:
   - read `mgr = *(*(*(*(0x149ADB058)+0x128)+0x28)+0x200)` and check `*(mgr+0x1BC) == 1`;
   - read the per-type counts at `*(mgr+0x18) + type*0x10 + 8`. Expected: the type 17 count equals your
     number of custom markers, and the type 3 count is 1 (yourself).
2. Local agent:
   - `rq <agent>+0xB68`: a handle whose `+0x28` is a reference with vtable `0x146266888`;
   - that reference's `+0x60` equals `agent+0x94`, updated every frame.
3. Replica `r0`, expected values:
   - `+0x514` = 2;
   - `+0xCE9` = 0;
   - `+0x548` and `+0x598` (16 B each): zero or not? Zero ids confirm the adoption risk of §8 step 2;
   - `+0xB68` = 0.
4. One test blip, through `call`:
   1. `Game_New(0xB8)`;
   2. `0x143995210(ref, block)` with a unique id at `+0`;
   3. set `+0x20` to r0's handle, then `Register`;
   4. `SetPosition(ref, r0+0x94, 1)`, once or every frame;
   5. one frame later, read `ref+0x58` (the world: set when `Update` committed the reference), `ref+0xB0`
      (the attached agent: empty if the registry `*(w+0x4C8)` does not know r0, §3) and the type 3 count
      (now 2).

   Open the map: is there a co-op partner icon at r0? Look at the compass too. Then `Remove`. If the
   Player icon is not drawn, repeat with a Custom Marker (`0x143994730`, icons 0..7, colors 0..5).
5. Edit or move the test custom marker on the map, then check that `mc+0x40` (the saved count) did not
   grow (the risk of §6).
6. Measure the per-frame cost. `SetPosition` notifies the manager only when the marker moved past the
   threshold.
7. Before the first hot reload with blips in the module: check that the unload path removes them all
   (type 3 count back to 1). A reference left behind keeps being drawn, and nothing moves it.

## 10. Open questions

- Which types the compass draws, and whether a "Player" reference without a group index is drawn. Both
  are decided in the UI graph data.
- The size of the custom-marker palette (icons, colors).
- Whether the name struct accepts a raw string for a tooltip.
- The caller of `0x14395FAF0` (assumed to be the main thread).
