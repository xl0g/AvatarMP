# Crash after a look change on a remote player's replica (2026-11-21 00:54:41)

Static analysis on `afop_dump.exe` (same build as `animation.md`, image base `0x140000000`).
Nothing was run in game. Verdict: **our animation copy causes it.** `CopyBlock` overwrites engine
string headers inside the replica's player variable object with the sender's heap pointers. The
look change only triggers the engine's normal re-bind, and the re-bind writes through one of those
pointers.

## 1. The crash, frame by frame

| Frame | Function | What it is |
|---|---|---|
| `+53422d1` | `0x1453421A0` | `memcpy` (rcx = dest `0x17ce64cc8`, rdx = src `0x146378DB8`, r8 = 16) |
| `+32a4aab` | `0x1432A4A30` | `EngineString::Assign(str, cstr)`: strlen, grow if `cap <= len`, `memcpy(min(len, cap-1))` into `*(char**)str` when the heap flag `str+0x0F` is set |
| `+3299581` | `0x143299560` | `EngineString::operator=(str, cstr)`, skips when the buffer already is `cstr` |
| `+3e7b104` | `0x143E7B0E0` | `TransformVar::Bind(rec, graph, name)`: `rec+0x10 = name`, `rec+0x20 = graph handle of name` (`0x141859670`), `0xFFFFFFFF` on a type mismatch |
| `+3e2cff6` | `0x143E2B610` | `PlayerVars::Bind(vars, graph)` (player counterpart of `NPCVars::Bind` `0x143E25ED0`): calls `BaseVars::Bind` `0x143E21710`, then re-assigns the name and looks up the handle of **every** record (1095 calls) |
| `+1141d369`, `+115dc2a9` | `0x15141D2A0`, `0x1515DC130` | virtualized code (VMProtect section) |
| `+37cc1af` | return into `0x1437CC190` after `call 0x14381FF70` | `Agent::Update`: `if (agent+0xCEA) ApplyPendingModel(agent)` |
| `+3917029` | `0x143916E90` | per-agent job, calls agent vtable `+0x130` (= `0x1437CC190`) |
| `+3306691` … `+5376a52` | `0x143306670`, `0x14014A630`, … | job system / thread entry |

`0x14381FF70` (`ApplyPendingModel`) clears `agent+0xCEA`, swaps in the pending model
(`agent+0x9D8` → `agent+0x9D0`, model holder `agent+0x9E0`), rebuilds the parts (`agent+0x390`
list, vtable `+0x140` on each) and the graph, and re-binds the variable object to the new graph,
which runs `PlayerVars::Bind`. Equips and unequips of visible gear set `agent+0xCEA`, so this runs
on the next agent update after the look change. On a replica that is normal engine behavior.

The memcpy source `0x146378DB8` is the `.rdata` literal `"MountRightHandIK"` (16 characters). The
call site is `0x143E2CFDB`: `TransformVar::Bind(vars+0x2AD0, graph, "MountRightHandIK")`. Its
`rdi` = vars = `0x1F849E0E0`. The vars object is alive at this point (Bind is running on it), so
the bad pointer is the string's own buffer pointer at `vars+0x2AE0`.

## 2. The record type `FindRecords` does not see

`PlayerVars::Bind` uses several record kinds. Most put the name at `rec+0x08` and the handle at
`rec+0x18`, the layout `FindRecords` assumes. **14 transform/IK records are laid out differently**
(ctor `0x143D4E080`, e.g. `0x143D504D9..`; vtable `0x14633C948`, stride 0x70):

```
+0x00 vtable 0x14633C948
+0x08 (not written by the ctor)
+0x10 name: engine string, 16 B: inline chars, or heap ptr at +0x10 and u32 capacity at +0x18; flag at +0x1F (0 inline, 1 heap)
+0x20 graph handle
+0x30..+0x70 value (4 x float4, a transform; initialised to the identity from .rdata)
```

| vars offset | name | length | stored |
|---|---|---|---|
| 0x2A60 | MountLeftHandIK | 15 | inline |
| **0x2AD0** | **MountRightHandIK** | **16** | **heap** (crash) |
| 0x2B40 | MountLeftFootIK | 15 | inline |
| 0x2BB0 | MountRightFootIK | 16 | heap |
| 0x2C20 | MountKuruConnectionIK | 21 | heap |
| 0x2C90 | MountKuruConnectionBIK | 22 | heap |
| 0x2D00 | MountSaddleConnectionIK | 23 | heap |
| 0x2D70 | MountRiderTailConnectionIK | 26 | heap |
| 0x2DE0 | MountAntennaHandleIK | 20 | heap |
| 0x2F10 | LeftHandTransformThirdPerson | 28 | heap |
| 0x3160 | MimeticPointTransformAgentSpace | 31 | heap |
| 0x3340 | MimeticHandIKTransform | 22 | heap |
| 0x33B0 | MimeticHandIKTransformWorldSpace | 32 | heap |
| 0x4870 | ThirdPersonCameraTransformOnFinisherStar | 40 | heap |

`FindRecords` (`code/client/src/game/player_clone.cpp`) tests every 8 bytes: a qword in the vtable
range, then a name at `+0x08`. It misses these records:
- At the record start the vtable is in range, but `+0x08` is not a name. For a heap name, the flag
  it reads at `+0x17` is the zero top byte of the heap pointer, so it reads `+0x08` as inline text
  and fails.
- The qwords that follow are the name's heap pointer, its inline text or floats, so none of them
  looks like a vtable.

So each missed record falls inside the span of the record found before it. That span runs from
`value = start+0x1C` to the next record it found. `CopyBlock` then copies, raw, from the sender's
block:

- each IK record's vtable (harmless, the same everywhere);
- **its name string header: the sender's heap pointer, capacity and flag**;
- its handle and transform value.

The block comes from the sender's game, relayed by the server (`server.cpp`, the `AnimationState`
relay). The heap pointers in it therefore belong to **another process**. After the first full
`CopyBlock`, the replica's string at `vars+0x2AE0` holds the sender's pointer. The capacity next to
it was copied too and is above 16, so `Assign` does not grow the string and `memcpy`s straight into
the foreign address. That is the access violation. The replica's own string buffers are leaked at
the same time.

Why only this time:
- **Timing is not the cause.** Any re-bind of a replica that has had a full `CopyBlock` writes
  through these pointers. A re-bind happens on every visible equip or unequip (`agent+0xCEA`) and
  possibly when the graph is created.
- **Bots**: the bot replays the **anchor's** animation. If the observer was the anchor, the
  pointers were the observer's own local-player strings, which are valid memory. The write then
  succeeds silently (same text into a live buffer), and there is no crash.
- **Other ways it can blow up**: when such a replica is destroyed, the engine frees the foreign or
  shared pointers. That is heap corruption or a double free with the local player's strings, so a
  despawn, respawn or disconnect can crash even without equips. The 2026-11-18 crash, 70 ms after
  a respawn's replica was given its animation, may be the same bug (unproven).

Ruled out for this stack:
- The stance write (`cs+0xF8`) and the weapon state are not on this path.
- The vars object being reallocated under us: `rdi` is the live object being bound, and the bad
  address is a value inside it.
- A record size that differs on this replica: the layout is fixed by the ctor, the same on every
  client.

## 3. Fix

1. **Never copy across a record boundary.** In `FindRecords`, after the spans are computed, walk
   each span 8 bytes at a time from `value` (aligned up) and **end the span at the first qword in
   the vtable range** (`gBase+0x5000000 .. gBase+0x7000000`, the same test as the record scan).
   Every record starts with its vtable, so this cuts the span at each missed record, whatever its
   layout. In a span, values are floats, ints and bytes, so none of them falls in that range. The
   IK records are then not synced at all. That is fine: they are mount and mimetic IK transforms
   the graph computes itself.
   - Optional: sync their transforms properly as a second record kind (vtable `0x14633C948`,
     value `+0x30..+0x70`, never `+0x00..+0x2F`).
2. **Run the same check when applying.** In `CopyBlock(..., read=false)`, skip any record whose
   destination span contains an in-range qword. This is cheap with 504 records, and it protects
   against a sender with an old record table. `Decode` already drops records whose size differs, so
   mixed versions just lose those records.
3. **Repair replicas that already have foreign pointers.** Not needed in practice: replicas are
   rebuilt on reconnect. A game that has already applied an old-version block should be restarted.

No change is needed for the equip timing, the 2 s settle window, the stance or the weapon writes.
Pausing the copy around equips would not help: the bad pointers are already in place after the
first full copy, and the next re-bind or destruction uses them.

## 4. Verifying with one trace

Before the fix, in `ShowReplica`, trace once per replica the qwords at `vars+0x2AE0` (name ptr)
and `vars+0x2AE8` (capacity), and the flag byte at `vars+0x2AEF`:
- just before the first `CopyBlock` (`FirstStep(agent, 2, ...)`);
- once more a frame later.

Expected: the first trace shows the replica's own heap pointer and flag 1. The second trace shows
a different pointer: the sender's value, identical to that sender's `*(vars+0x2AE0)` (trace the
same qword in `ReadLocal` on the sending game).

After the fix, also log in `FindRecords` the number of spans it cut and the cut offsets. They
should include ends at `0x2A60`, `0x2F10`, `0x3160`, `0x3340`, `0x4870` and the like. Then:
- the `vars+0x2AE0` trace no longer changes across `CopyBlock`;
- a full look change 3 s after a replica appears (the failing scenario) no longer crashes.

## 5. Addresses

| Item | VA |
|---|---|
| `memcpy` | `0x1453421A0` |
| `EngineString::Assign(str, cstr)` | `0x1432A4A30` |
| `EngineString::operator=` | `0x143299560` |
| `TransformVar::Bind(rec, graph, name)` (name `+0x10`, handle `+0x20`) | `0x143E7B0E0` |
| `PlayerVars::Bind(vars, graph)` | `0x143E2B610` |
| crashing call (`MountRightHandIK`, `vars+0x2AD0`) | `0x143E2CFDB` |
| `PlayerVars::PlayerVars` (record ctors) | `0x143D4E080` |
| transform record vtable | `0x14633C948` |
| `Agent::Update` (`+0xCEA` → `ApplyPendingModel`) | `0x1437CC190` |
| `ApplyPendingModel(agent)` | `0x14381FF70` |
| per-agent job | `0x143916E90` |
