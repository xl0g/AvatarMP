# The teleport controller (tp = *(agent+0x6A8))

Static analysis of `afop_dump.exe` (Ghidra project `avatar`, 2026-11-25), decompiled function by
function without auto-analysis. Not yet checked live. Completes `clone_context_tick.md` §3.2 and
`respawn.md` §2.

## 1. Where it lives

- Built inside the agent's owner object by `0x140C59DF0` (owner ctor): `tp = owner + 0x1470`
  (`param_1 + 0x28e` qwords), `tp+8 = agent`, then `*(agent+0x6A8) = tp`. Base vtable
  `0x145975B00` first, then the derived one **`0x14597B820`**.
- Derived vtable:

| Slot | Function | Role |
|---|---|---|
| +0x00 | `0x140C80650` | destructor |
| +0x28 | `0x140D646B0` | **request** (called by `RespawnAt` `0x140D68360` with a 0x50-byte request) |
| +0x30 | `0x140D7BA90` | **update**: the state machine below, once per tick |
| +0x38 | `0x141E13EF0` | apply: places the agent at the target (`agent vf+0x190` with tp+0x78, yaw tp+0xA8) |
| +0x40 | `0x141E095E0` | finish |

- Fields: `+0x78` target position, `+0xA0..+0xB0` target rotation/params, `+0xC8` **state**,
  `+0xD0` **wait** (the state a client must clear), `+0xD4` client "teleport done" (byte),
  `+0xD5` skip the client round trip (byte), `+0xD8..+0xE0` the agent's position when requested.
- Busy (`0x141DACB80`): state in 2..6. While busy `OnFootRecv` returns at once (no movement block
  is taken) and the default update pins the entity to tp+0x78 (`clone_context_tick.md` §3).
- Request (`vf+0x28`): when not busy, state = 1 if the request has a delay (`req+0x20 > 0`), else 2;
  copies the target. When busy, a different target is only queued (tp+0x20.., flag tp+0x70).

## 2. The state machine (`vf+0x30`, `0x140D7BA90`)

| State | Does | Leaves when |
|---|---|---|
| 1 | waits for `tp[0x18] + tp[0x13]` on the global clock (`*0x1499A1588`, or `*0x1499A1590` on the server thread type 3) | the time is reached → 2 |
| **2** | **returns while `0x1413071C0(area)` is true**, area = `*(agent->vf[0x108]() + 0x1F8)`, true while `area+0xD8 != 0 \|\| area+0xE8 != 0`; then `vf+0x38` (apply). If `tp+0xD5 == 0`: state 3, wait 3, and tells the agent's client through its receiver `0x14114A0E0(*(agent+0xBC8), target, ..., 4)`; else `vf+0x40`, state 6 | the area's two counts are zero |
| 3 | movement context set to the target (`*(agent+0x388)` vf+0xC8), `CharState` transform (`0x14295D560`), state 5 | at once |
| 5 | waits for the client's "teleport done": `tp+0xD4` (set by `0x140C93EA0`, from the request handler `0x140953B60`) | tp+0xD4 → 4 |
| 4 | state 6, wait 6, `vf+0x40` (finish) | at once |
| 6 | waits for `tp+0xD0 == 0`, then state 0 and replays a queued request | wait cleared |
| 7 | wait 7, state 0 | at once |

## 3. What this means for our characters

- `AcknowledgeTeleport` (guest_movement.cpp) answers states 5 and 6 as a client would. That is
  right, and it is all a client does.
- **State 2 is not ours to answer**: it waits on the world (`area+0xD8`/`+0xE8`, likely pending
  streaming or placement work for the area; the same area object is searched by position in
  state 3, `0x14235B0D0`). If those counts never reach zero on our game server (the area of a
  remote player far from us is never streamed in, as our server only streams around our player),
  the character stays busy for good: no movement block is taken, its entity is pinned to the
  target, and its replica slides idle. That matches the stuck characters after a teleport.
- To confirm live: the stranded-character trace now prints `TeleportDebug` (state, wait, done,
  skip, target, area pending). State 2 with non-zero pending counts confirms it.
- Then, rather than replacing the character: request the teleport with `tp+0xD5 = 1` (skip the
  client round trip) is not enough (state 2 comes first). Options to test, in order:
  1. Before our own teleport of a character, give its controller a target near our player
     (streamed) and move it from there with movement blocks.
  2. Leave state 2 by hand once the counts have stayed non-zero for a while: call `vf+0x38` then
     `vf+0x40` and set state 0, as the `tp+0xD5` path does (state 2 → 6 → 0).
