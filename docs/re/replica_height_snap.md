# Client NPC replica: who replaces its height (static analysis, 2026-12-10)

Current build = `_external/re/new/afop_dump.exe` (addresses first); the old build (Ghidra project) in
parentheses where it differs. **[code]** = read in disassembly/decompile, **[inferred]** = deduced.
Nothing was run. Context: the human's client replica is placed on the Na'vi with `CallPlaceEntity`
(`Entity::SetPosition` + `SetHeading` + `CharState::SetTransform(cso, agent+0x40)`) before and after
`AnimUpdate` `0x1437D1910`; its height is replaced in ~7% of frames.

## 1. The object at `agent+0x388` on a client NPC: vtable `0x1462952B8`

- RTTI names are obfuscated (the COL at `0x1482C4A80` gives unreadable type names) [code]. Class shape:
  6 levels, shares its two last bases with the server movement component `0x145AE1430` [code].
- It is the client NPC's **character controller** (`P`, 0xA60 bytes; ctor `0x151591080` (protected),
  base ctor stub `0x1436A54A0`, sub-object `L = P+0x5A0` built by `0x143999140`) [code]. Layout used here:
  `P+0x18` agent, `P+0x1C0` movement-mode object, `P+0x570` anim object (`agent+0x1A8`),
  `P+0x580` CharState `cso`, **`P+0xA38` reference height (float)**, `P+0x8D0` network transform
  applier `N` (vtable `0x1462951A0`, `= L+0x330`) [code].

| Slot | Address | What |
|---|---|---|
| 15 `+0x78` | `0x143AEA650` (`0x143AEA670`) | Update: anim variables only (animation.md); tail-jumps base `0x1437AD820` |
| 16 `+0x80` | `0x143AE9EC0` (`0x143AE9EE0`) | **anim step**: calls our hooked `AnimUpdate 0x1437D1910` at `0x143AEA074`, then root motion and **ground stick** (below) |
| 18 `+0x90` | `0x143B19590` (`0x143B195B0`) | post-anim **TransformSync**: base `0x1437C7690` (`0x1437C76B0`) copies the CharState transform into the entity (`+0x40..`, `+0x94..`) |
| 25 `+0xC8` | `0x143B80EE0` (stub; old `0x143B80F00`) | Teleport: CharState ← entity, **`P+0xA38 = agent+0x98`** |
| 45 `+0x168` | **`0x143B83D70`** (`0x143B83D90`) | **ground stick** (the writer) |
| N slot 19 `+0x98` | `0x143B82650` (`0x143B82670`) | network transform apply: CharState translation (unless `cso+0x3B8`) and rotation (unless `cso+0x3B9`) from the received matrix via `CharState::SetTransform 0x14295D5F0`, then **`P+0xA38 = received y`** (`+0x34`) |

## 2. The writer: ground stick, slot 45 `0x143B83D70` [code]

Called from slot 16 **after our AnimUpdate hook returns**: `0x143AEA1A9 movss xmm6,[rbx+0xA38]`, then
`call [rax+0x168]` at `0x143AEA1E6` / `0x143AEA3C9` with `rcx = P`, `xmm1 = P+0xA38`, `xmm2 = dt`,
`r9b = 1`. (For a living replica without physics character and with `cso+0x3B8/0x3B9 == 0`, `xmm1`
is `P+0xA38`; otherwise the CharState y.) Skipped entirely if `*(*(agent+0xE10)+0x50) != 0`
(external driver functor, used by riding) — slot 16 then calls that functor instead.

```
exit if  byte 0x149B219C5 && !0x1438F9190(...)            // global
exit if  *(physComp+0xA8) != 0      physComp = 0x143DEDD90(*(P+0x570))   (replicas: null)
exit if  P+0x1C0 == 0 || !mode->vf[0x28]()
exit if  *(u8*)(*(agent+0x690)+0x1B0) != 0
pos   = CharState position (0x1428E8040(cso), cso = 0x143DEDD70(*(P+0x570)))
probe = { pos.x, refY + mode->vf[0x20]() + cfg+0x7A0, pos.z }   refY = xmm1 = P+0xA38, cfg = *(*(agent+0x690)+0x20)
if 0x14366A8E0(agent, &probe, &hit):                         // ground probe, 0x143B83F36
    P+0x4A8..0x4B0 = hit normal; y = hit.y
    if cfg+0xE27 == 0:                                        // default
        (spring 0x1435C8790 on y if |agent.y - y| > thr && !mode->vf[0x30]())
        h = mode->vf[0x20]();  y = clamp(y, refY - h, refY + h)
        if y > pos.y || !mode->vf[0x30]():  CharState::SetPosition(cso, {pos.x, y, pos.z})   // 0x14295D580 at 0x143B8429A
    else: smoothed y written every call (0x143B8401C / 0x143B84118)
```

Then slot 18 copies the CharState into the entity, so `agent+0x98` and the drawn pose take that y
[code for both writes; that slot 18 runs later in the same frame: inferred].

Why it matches the measurement [inferred]: `P+0xA38` is the **server agent's height** (set by every
network apply `N`+0x98 and by Teleport); the server human walks on the navmesh, so while we climb the
probe starts just above the server's ground and the clamp keeps `y` within ±h of it → up to 8 m low;
on uneven ground, small steps; higher when the server stands higher. Horizontal stays ours: the probe
keeps the CharState x/z (ours). The ~7%: the write only happens when `y > pos.y` or `mode->vf[0x30]()`
is false, and when the probe returns a hit.

## 3. Other per-frame position writers of a client NPC replica

- `N` slot 19 `0x143B82650`: full CharState transform from the network (x, y, z) at snapshot rate.
  Its x/z never showed up in the measurement, so it runs before our pre-update placement [inferred].
- Slot 16 root motion: `CharState` transform from the graph (`0x142F8CA00` → `0x14295D670` at
  `0x143AEA38A`) only when dead/downed or `cso+0x3B8/0x3B9` is set [code]. Not our case.
- Slot 18 TransformSync: entity ← CharState [code]. It is not a source of its own.
- `Entity::SetPosition 0x142E02550` callers in client code: attachments (`0x1437C7F30`), the item/prop
  settle manager (`0x14296A000`: y-only smoothstep, records of 0x110 B, not agents), root-motion apply
  for local controllers (`0x143A43ED0` → `0x143B808C0`, also physics-character `SetPosition`), riding.
  None is on the NPC replica's path [code].
- No physics character: `*(physComp+0xA8) == 0` for replicas (remote_collision.md), so nothing steps a
  proxy [code].

## 4. Stopping it for one replica

**Recommended: filter slot 45 by agent (hook).** `0x143B83D70`, pattern
`48 8B C4 55 53 56 48 8D A8 88` (unique; full prologue
`48 8B C4 55 53 56 48 8D A8 88 FE FF FF 48 81 EC 60 02 00 00 80 3D ? ? ? ? 00`).
`void(P* rcx, float refY xmm1, float dt xmm2, bool r9b)`. Agent = `*(P+0x18)`
(= the agent whose `+0x388` is `P`). If it is the human replica: return; else call the original.
The first 5 bytes are three whole instructions with no RIP-relative operand (MinHook-safe). It is
referenced only by P's vtable entry `0x146295420`, so swapping that one pointer to the same filter
is the hook-free equivalent [code]. Lost for that replica: ground normal `P+0x4A8` (slope alignment)
[code]. Confidence: high that this is the only y-only writer after our placement; medium that it
explains all of the 7% (slot 18 ordering and probe behaviour are inferred).

Data-only alternatives (weaker):
- Write `*(float*)(P+0xA38) = our y` in `RetargetAfterUpdate` right after `PlaceEntity`: slot 16 reads it
  after our hook returns [code], so the probe and the clamp move to our height. The error is then
  bounded by ±`mode->vf[0x20]()` instead of up to 8 m; it is not removed.
- `*(u8*)(*(agent+0x690)+0x1B0) = 1` also exits slot 45, but it is a game state flag kept by
  `0x140F02F10` and read by `0x140E394B0`, `0x141C76330`, `0x143D06540` (relay/collect) — do not use.
- `physComp+0xA8` / `P+0x1C0` / `cfg+0xE27`: pointers others dereference or shared config — do not use.

## 5. Hidden Na'vi shown while climbing

The render-component switch `0x142D23890(rc, visible)` (`rc = *(*(agent+0x9E0)+8)`) has ~76 direct
callers. 16 of them are in local-player controller code (`0x1440102B0`, `0x1440121B0`, `0x144018000`,
`0x14401D400`, `0x144121DA0`, `0x144251C70`, `0x14426C5D0`, `0x144278D00`, `0x144350AE0`, `0x14436A370`,
`0x14437EAF0`, …). They bypass both `SetAgentVisible 0x143819830` and the hidden check `0x144264050`
we hook [code]. Which one climbing uses was not identified (no strings) [inferred]. Lever [code]:
`0x142D23890` returns at once when `rc+0x84 & 0x10` ("locked", the bit `HideBodyOnly` already honours).
So after hiding, set that bit on the Na'vi's `rc` (clear it before showing again), or hook `0x142D23890`
filtered on that `rc`. Who else sets bit 0x10 is unknown, so the bit is a lower-confidence option than
the filtered hook.
