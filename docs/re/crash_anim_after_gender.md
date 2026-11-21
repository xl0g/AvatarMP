# Crash in the animation evaluation after a gender change on a real player's replica (2026-11-21 01:03:29)

Static analysis on `afop_dump.exe` (same build as `animation.md`, image base `0x140000000`).
Nothing was run in game. Follows `crash_animvars_after_equip.md` (the span fix is in).

Verdict: **the bad value does not come from a record we copy.** The crash reads a bone index list
that the animation instance builds from the character's rig for its **gender**. The list holds
garbage because the replica's body/rig was rebuilt while it was still on screen and animating. Our
per-frame copy cannot write that list, and no player variable indexes into it. The copy is at most a
contributing factor: it gives the replica another gender's graph state during the swap. The fix is to
**stop animating the replica through the gender swap** (hold the copy from the request until the
swap is done, and while the genders differ). If the crash still happens with that hold, change the
gender only while the replica is out of the world (`guest_requests_looks.md` §6).

## 1. The faulting instruction

`0x14179BBD6` in `0x14179B530` (the per-clip pose sampler, a virtual call `+0x50` on the clip
sampler):

```
0x14179bbc0 movsx ecx, word ptr [r9]          ; bone = next int16 of the list
0x14179bbc4 mov   rax, [rbx+0x250]            ; pose bone mask (bitset)
0x14179bbcb mov   edx, ecx ; sar edx, 5       ; word index
0x14179bbd0 mov   r10d, ecx ; and ecx, 0x1f
0x14179bbd6 mov   r8d, [rax+rdx*4]            ; <- AV
```

With `rcx = 0xd` and `rdx = 0xFFFFFE91`, the int16 read was **`0xD22D` = -11731**:
`-11731 >> 5 = -367 = 0xFFFFFE91`, `-11731 & 31 = 13`. `mov edx, ecx` zero-extends, so the address is
`0x2141B9500 + 0xFFFFFE91*4 = 0x6141B8F44`, the reported READ address. The mask (`rax`) is valid.
**The bone index is garbage.** A skeleton has a few hundred bones, so this is not an index from the
other gender's rig either.

The list being walked (path taken: `*(param_2+0x58) == 0`, the plain copy loop):

```
rbx  = pose buffer (5th arg)
r13  = *(pose + 0x278)            ; bone-channel lists of the evaluation context
r9   = *(r13 + 0x00), count *(u32*)(r13 + 0x08)   ; int16 bones whose rotation the clip writes
       (+0x28/+0x30 and +0x48/+0x50 are the scale and translation lists)
```

## 2. Where that list comes from

| Step | Code | What |
|---|---|---|
| anim job | `0x142F81070` / `0x142F89A80` | per-character animation update (on a worker), calls `0x1418CDB90(A, …)` once per frame id `A+0x2A40` |
| `0x1418CDB90(A)` | takes the lock `A+0x29A0` | `0x1418B23C0(A)` sets up the context `ctx = A+0x320`, then `0x1418CDDA0(G = *(A+0x60), ctx, out pose A+0x11F0)` |
| `0x1418B23C0` | | **deep-copies** `A+0x2898 → A+0x450` (= `ctx+0x130`), also `A+0x28C0 → A+0x478` and `A+0x28E0 → A+0x498` (int16 arrays, `0x140811D00`) |
| `0x1418CDDA0`, `0x1418CF3A0` | | `*(pose+0x278) = ctx + 0x130` for every pose buffer it evaluates into, then the graph nodes run |
| `0x1418CEFD0(A)` | **rebuilds `A+0x2898/+0x28C0/+0x28E0`** | from the rig: `e = G+0x78 [ (int16) A+0x70 [ G+0x200 ] ]` (0x140-byte entries), lists `e+0x48/+0x70/+0x90`, merged with each rig dimension's entry (`G+0x1F0`, stride 0x20), and the sub-rigs `A+0x50` and `A+0x58` |
| `0x14188F450` (graph load) | `G+0x200 =` index of the rig dimension named **"Gender"** (string `0x145BF8F80`, its only code reference, `0x14188F777`) | |

So the list is **the set of animated bones of the rig variant this character's gender selects**.
`A+0x70[G+0x200]` is the instance's gender value and `G+0x78` holds the per-variant bone sets. Every
time the character's rig or sub-rigs change, it is rebuilt by `0x1418CEFD0`. That runs from the layer
play functions `0x141772850`, `0x141772AB0` and `0x141773060` (29 gameplay callers, **without** the
`A+0x29A0` lock) and from the sub-rig detach `0x141884670` (with the lock). The evaluation copies it
once per frame, at its start.

A bone of -11731 in `ctx+0x130` therefore means one of these: the variant entry that `0x1418CEFD0`
read was not valid (the rig variant table or the gender value changing under it), or the source
buffer `A+0x2898` was freed or regrown while `0x1418B23C0` copied it. Both happen only while the
character's rig is replaced. A gender change is the one look change that replaces the rig variant.
Outfit changes only re-bind (and now pass). The crash came 0.5 s after the gender request, when
the new body's resources were ready and the swap ran.

The rest of the stack is the graph walk that reached the clip: `0x1417A2600` (×4) is a **transition
node** (from `+0x30`, to `+0x38`, weight `+0x40`, temp poses from the pool at `ctx+0x1D0`), so four
nested transitions were running. `0x14179D600` and `0x1417A66A0` are node dispatchers. `0x14179C5A0`
is the clip node: its two parameters come from expression nodes (`0x1416F98B0`, `0x1416F9DB0`, which
return floats), not from indices. `0x1417B9E90` evaluates the clip and calls the sampler.

## 3. Can one of our copied records hold this index? No

- The data lives in the animation instance `A` (`+0x2898`, `+0x450`, `+0x70`) and in the graph
  resource `G`. The player variable object (0x4950 bytes, `*(set+0x08)`) is a different object. No
  span of `CopyBlock` overlaps them.
- **No player variable selects the rig variant.** "Gender" is the name of a rig dimension, read
  once at graph load. There is no "Gender", "IsFemale" or "BodyType" record (`IsMale` is referenced
  only from `0x1436F73E0`, `0x1439F0EFF` and `0x1442919F8`, not from `PlayerVars::Bind`
  `0x143E2B610` or `BaseVars::Bind` `0x143E21710`).
- The graph reads variables as values through the getter callbacks. A variable can choose a
  **state**, a transition or a blend weight. It cannot choose the bone list, which belongs to the rig.
- Record types in the object (ctor `0x143D4E080`, by vtable): plain value records `0x146195510`
  (138), `0x146195528` (106), `0x1461954F8` (47), vec3 `0x14633C670` (20), `0x14633C568` (14),
  transform/IK `0x14633C948` (13, no longer copied), and about 60 single **mode** records
  (`0x14633CBF8`-style: `+0x18` handle, `+0x1C` int value, `+0x20` int initialised to -1, which vtable
  slot 1 `0x143E3E9F0` reads as "set" (`+0x20 >= 0`)). `CopyBlock` copies the mode records' `+0x1C`
  and `+0x20`. They are enum values and a set flag, not table indices into rig data. The graph
  handle `+0x18` is not copied. None of them reaches section 2.

Why the bot never crashed, and what the copy changes:

- **Proven:** with a bot, the values come from the observer's own fixed-gender character. With this
  player, they come from his **new-gender** graph. That started at his editor "Random", **before**
  our gender request, and continues through the replica's swap. The replica therefore ran
  other-gender values (gender-specific states and transitions) on its old rig, then through the swap.
- **Inferred, not proven:** that keeps the replica's state machine changing (the four nested
  transitions in the stack) right when the rig is swapped. More evaluations and more layer plays
  (`0x141772850` and its siblings call the unlocked `0x1418CEFD0`) then land in the window where the
  variant data is inconsistent. This widens a race; it does not create the bad index.
- It may also simply be the race that `guest_requests_looks.md` §6 warned about: *"Gender: change
  only while the clone has no replica"*. The current `ChangeLook` (`genderFirst`) changes it on a
  shown replica. How many gender changes the bot test did, and whether its clone took the same
  `RequestGender` path (`ownData`), decides how much weight the "bots never crashed" argument has.

## 4. Fix (in order)

1. **Hold the replica's animation through a gender change** (cheap, do it first). In `ShowReplica`,
   skip `CopyBlock` and `CopyStance` for the replica while any of these holds:
   - less than **3 s** since our server sent this character a gender request (record
     `GetTickCount64()` per player id in `ChangeLook` when `genderFirst` returns "gender
     requested");
   - the replica's agent has a model swap pending: `*(u8*)(agent+0xCEA) != 0` or
     `*(void**)(agent+0x9D8) != nullptr` (`crash_animvars_after_equip.md` §1; the writers are
     virtualized, so treat these as hints and keep the timer as the main gate);
   - **the genders differ**: the replica's `*(u8*)(agent+0x204)` (isMale, `coop_live_gear.md`
     gender row; confirm on a replica) is not equal to the sender's current gender. Send the gender
     bit in `AnimationState` (one byte beside the stance), or use the latest `PlayerLook.isMale`
     the client already has. This also covers the gap between the sender's "Random" and our
     request.
   While the copy is held, the replica idles on its own graph, which is what the game does for a
   freshly built character. Resume with a **full** block (every `known[i]`), not a delta.
2. **If the crash persists with 1 in place**, the race is the engine's own, on a shown agent. Do
   gender changes the re-stream way: take the replica out of the world (or retire and replace the
   character, as for deaths), change the gender, then put it back and apply items and outfit
   (`guest_requests_looks.md` §6, `remote_gear_v2.md` §3.2).
3. Not recommended: filtering records by type to fix this. None of them carries the bad index. The
   mode records' `+0x20` "set" flag is harmless to copy.

## 5. One trace to verify

Per replica, in `ShowReplica`, from our gender request until 5 s after it, at most 20 lines a
second. Log `t - tRequest`, `*(u8*)(agent+0xCEA)`, `*(u64*)(agent+0x9D0)`, `*(u64*)(agent+0x9D8)`,
`*(u8*)(agent+0x204)`, the sender's gender from the last block, and whether `CopyBlock` ran this
frame.

Expected:
- `+0x9D0` changes (the swap) about 0.3 to 0.6 s after the request, and `+0x204` flips at or before it.
- **Before the fix:** `CopyBlock` ran on every frame around the swap, with the sender's gender
  ≠ `+0x204` for a stretch before the request. The crash (if it recurs) comes within a few frames of
  the `+0x9D0` change.
- **With fix 1:** no `CopyBlock` between the request and swap + 3 s, and none while the genders
  differ. Ten gender flips on the real player give no crash. If it still crashes with the copy held
  in the trace, the copy is ruled out: go to fix 2.

## 6. Addresses

| Item | VA |
|---|---|
| faulting read (bone mask lookup) | `0x14179BBD6` in `0x14179B530` (clip sampler, sampler vtable `+0x50`) |
| clip evaluation | `0x1417B9E90` (call at `0x1417BA434`) |
| clip node eval | `0x14179C5A0` |
| evaluate a node into a fresh pose (`pose+0x278 = ctx+0x130`) | `0x1418CF3A0` |
| node dispatch | `0x14179D600`, `0x1417A66A0`, `0x14179E1B0`, `0x1417A1CA0`, `0x1417A1D90` |
| transition node (recursive) | `0x1417A2600` |
| graph root eval (`pose+0x278 = ctx+0x130`) | `0x1418CDDA0` (`0x1417A2F80` below it) |
| per-frame instance eval (lock `A+0x29A0`) | `0x1418CDB90` |
| anim update jobs | `0x142F81070`, `0x142F89A80` |
| context setup (copies `A+0x2898 → A+0x450`) | `0x1418B23C0` |
| bone-list rebuild from the rig variant | `0x1418CEFD0` |
| layer play (unlocked rebuild) | `0x141772850`, `0x141772AB0`, `0x141773060` |
| sub-rig detach (locked rebuild) | `0x141884670` |
| graph load, `G+0x200` = "Gender" dimension | `0x14188F450` (`0x14188F777`, string `0x145BF8F80`) |
| int16 array assign | `0x140811D00` |
| mode record "set" (`+0x20 >= 0`) | `0x143E3E9F0` |
| `ApplyPendingModel` (VMProtect stub) | `0x14381FF70` → `0x1515DC130` |
