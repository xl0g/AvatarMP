# Replicated state blocks of a player agent (observed live, 2026-11-22)

Read from the running game with `tools/live/blocks.py` (read-only, `/proc/<pid>/mem` under Wine).
**[observed]** = seen in memory; **[code]** = read in the dump.

## Layout [code + observed]

- Type descriptors: table `*(0x1499A2520)` by type id, count `*(0x1499A25E8)` (763). A descriptor
  has its id at `+0xD4` (u16), its field count at `+0xA0`, its field metas at `*(+0x98)` (0xC0 each);
  a meta's word at `+0xB0` is `offset | slot size << 16`. Type names are not kept ("Unknown").
- An agent's container `C = *(agent+0x7A8)`; its blocks at `*(C+0x80)[index]` (index = id, or
  id - `*(0x1499A2600)` when the descriptor's `+0xDF` is set; all player blocks seen use the id).
  `GetBlock` `0x14094D4E0` creates a missing one.
- Block: `+0x00` vtable, `+0x08` parent (`C+0x2E0`), `+0x10` dirty, `+0x18` descriptor. A field's
  slot is `[block+0x18+offset, +slot size)`: node pointer, dirty byte, then the value (the riding
  block's writer puts values at 0x48, 0x60, 0x80: consistent).
- Local player agent: `0x1435A16B0` = `*(*(*(*(*(0x149ADB058)+0x128)+0x28)+0x3E8)+0x10)+0x28`.
  Our own server agent: `*(*(*(worldOwner+0x60)+0x10)+0xA0)`.

## Known types [code]

| Index | Descriptor global | Fields | What |
|---|---|---|---|
| 9 | `0x1499A12B0` | 16 | on-foot movement |
| 10 | `0x1499A13A0` | 27 | flying movement |
| 11 | `0x1499A13C8` | 24 | riding movement (exists only while riding) |
| 12 | `0x1499A13E8` | | swimming movement |
| 66 | `0x1499A16B0` | 3 | gender |
| 67 | `0x1499A1708` | 1 | facial values |
| 68 | `0x1499A2118` | 1 | vanity overrides (map) |
| 69 | `0x1499A21E0` | 1 | gear overrides (map) |
| 57 | `0x1499A18C8` | 1 | a list of element type 150; empty on our player even while riding. Its writer/reader are virtualized (`0x14F4C5B00`, `0x152E67090`) |

## Written by the owner's client, not by us for remote characters [observed]

Watched 15 s, our own server agent (fed by our client) against a replayed rider's character (fed by
our code), both riding a direhorse (`watch_ride.json`):

| Index | Fields | Ours | Remote character |
|---|---|---|---|
| 11 | 24 | 23 fields, 1022 changes | 18 fields, 1862 changes (we feed it) |
| **14** | 2 | 2 fields, 339 changes | 1 field, 8 changes |
| **112** | 1 (8 bytes) | 118 changes | the block does not exist |
| **91** | 12 | 2 fields, 17 changes | none |
| **82** | 2 | 1 field, 7 changes | none |

Block 14's second field (0x78 bytes) holds a world position (where the player is) and more: an aim,
look or camera target. Block 112 holds one 8-byte value changing about 8 times a second.

## Next

Decode 14, 112, 91, 82 by correlation (aim, camera, gait, mount-up) on our own player, then feed
them for remote characters the way the movement blocks are fed (the owner's values into the
character's own block, dirty-marked), and watch the observer's rider without our animation copy.
