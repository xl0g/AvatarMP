# PvP: projectile damage and hit FX on clones (static analysis)

Same build and conventions as `weapons.md` / `arrows.md` (`afop.exe`, image base `0x140000000`).
**[code]** = read in decompiled/disassembled code, **[inferred]** = deduced. Nothing here was run in game.
Patterns were checked unique in the executable sections of `afop.exe` only (no `afop_dump.exe` on
this machine); `E9 …` stub patterns belong to the protector and hold for this build only.

Context: we hook the server agent relation checks `IsFriendly` `0x140D130A0` (server agent vtable
`0x145975C38` slot `+0x260`) → false and `IsHostile` `0x140D13100` (slot **`+0x268`**) → true for the
pair (local player agent, clone agent). Hitscan damages the clone; arrows don't; no impact/blood FX.

## 0. Answers (read first)

1. **Arrows (all server projectiles) are blocked by a raw faction-relation check that does not go
   through the agent vtable**: `ApplyProjectileDamage(mgr, proj, hitAgent)` `0x140A94330` does
   `if (inst && FactionRelation(inst+0x488, hitAgent+0x488) == 0) return 0;` (`0x140A943EB..0x140A94419`).
   The players' common faction gives 0, so no damage event is ever allocated. Every *other* check
   on the projectile path (sweep filter, ignore list, "friendly hit" flag, damage pool) uses
   `vf+0x260` / `vf+0x268` and is already covered by our hooks. `agent+0x4D9` is **not** consulted
   for projectiles. Fix: §2.4 (hook `0x140A94330` + the relation stub `0x141D2D670`, pair only).
2. **Hit FX are purely client-side** and are decided on the *shooter's client* with the **client**
   agent relation `IsFriendly` = `0x141DABA10` (client agent vtable `0x146193A80` slot `+0x260`,
   faction only), which we do not hook. Friendly → no wound/blood (`0x1436F99A0`) and no impact
   particles unless the hit agent's data byte `+0x13AD` ("ShouldSpawnHitImpactEffectsFromFriendlyHits")
   is set. Hit reaction/scream come from the server damage event (replicated state), which is why
   they play. No message is missing. Fix: §3.4 (hook `0x141DABA10` / `0x141DABA90` for the client pair).

## 1. Relation functions (who asks what) [code]

| Function | VA | Logic |
|---|---|---|
| base/client `IsFriendly(a, b)` | `0x141DABA10` | `a == b` → 1; both `+0x488` (faction) set → `r = map(fa+0x30)[fb]` (`0x141D359C0`, key = 16-byte GUID at faction `+0`); `r ∈ {0,1}` or not found → **1**, `r == 2` → 0, `r ≥ 3` → 0 |
| base/client `IsHostile(a, b)` | `0x141DABA90` | same lookup; true only for `r ≥ 3` |
| server `IsFriendly` (slot `+0x260`) | `0x140D130A0` | `0x141DABA10(a,b) \|\| same party *(*(a+0x690)+0x27B0)` |
| server `IsHostile` (slot `+0x268`) | `0x140D13100` | `0x141DABA90(a,b) && different party` |
| `FactionRelation(&out, fa, fb)` (protector stub → body `0x14D8CD070`) | `0x141D2D670` | `out = (fa && fb) ? (map(fa+0x30)[fb] ?: 0) : 0` — raw value, 0 when unknown |

Vtables: server agent `0x145975C38` (`+0x258` `0x140D13160`, `+0x260` `0x140D130A0`, `+0x268`
`0x140D13100`, `+0x270` `0x140D13040`); base agent `0x145C48200` and **client agent `0x146193A80`**
(ctor `0x1436A3D70`, which also sets `+0xCE9` local flag and reads `+0x514`) both use
`+0x260 = 0x141DABA10`, `+0x268 = 0x141DABA90` **[code]**. Only five callers of `0x141D2D670`
(`0x140A94411`, `0x140CD7EB5`, `0x1426D6844`, `0x1441BA262`, `0x15202AAFC`).

## 2. Server projectile hit → damage

### 2.1 Pipeline [code]

```
mgr = *(world+0x1A0)  (server vtable 0x145914BD0)
Update(mgr, list, isClient=0)                0x142969660   (base; per projectile state +0x2E4: 1 flying, 2 hit, 4 …)
 └ state 1: Sweep(mgr, p, …)                 0x1429600A0
     └ Raycast/agent filter                   0x1428BE480   → hit entity
     └ HandleSweepHit                         0x142927300 → SetHit 0x14291B4F0 → 0x142956B90 (hit GUID p+0x238, state 2)
 └ state 2: mgr vf+0x58 = OnHit               0x140B95150
     ├ weapon stats / 0x14287CBC0(mgr+0x10,p)  (impact record for the client broadcast)
     ├ 0x14098FE20(world, &instigatorHandle, &hitEntity, ammo)   "hit by" event
     └ hit entity is an agent → ApplyProjectileDamage(mgr, p, agent)   0x140A94330
          └ AllocDamageEvent 0x1409146F0 (kind 2, ev+0xE5 = 1 "projectile") → damage pool
Pool tick 0x1409EA900 → resist 0x140977660, apply 0x1408FF7F0           (shared with hitscan)
```

Javelins/throwables go through the same manager/OnHit **[code: same AddProjectile/vtable]**;
explosive projectiles (`spec+0xE8 ∈ 5..7`) also spawn an explosion object in AddProjectile whose
damage path was **not traced**.

### 2.2 Every check on the way, for a player instigator `I` hitting a clone `C`

Instigator = `*(*(p+0x28)+0x28)` if valid, else `*(*(p+0x20)+0x28)` (handles).

| # | Where | Condition (skip / pass-through) | Covered by our hooks? |
|---|---|---|---|
| a | sweep filter build, `0x141D85450` (stub → `0x14D8ECF80`) called from `0x1428BE480` | ignores `I`'s own physics and each entity in `I`'s linked list (`agent+0x788` list of GUIDs) **unless `I->vf[+0x268](I, e)`** (hostile) | yes (IsHostile → true) |
| b | `0x1428BE480` per agent hit | skip if body flags bit 15 or bit 11, or **`I+0x514 == 2 && I->vf[+0x260](I, C)`** | yes (IsFriendly → false) |
| c | `0x14291B4F0` SetHit | `I->vf[+0x260](I, C)` → `p+0x294 = 1` (friendly hit; with `spec+0x4F8` the projectile is finished/passes, `0x14295FF40`) | yes |
| d | `0x140A94330` | `C`'s handle GUID == `p+0x20` GUID → skip (self hit) | n/a |
| e | **`0x140A94330`** | **`FactionRelation(I+0x488, C+0x488) == 0` → return 0 (no event)** | **NO — this is the blocker** |
| f | `0x140A94330` | `p+0x1A1` set → damage 0 | n/a |
| g | `0x1408FEB30` (modifiers) | both players (`+0x514 == 2`): damage × `pool+0xA4/A8/AC/B0` for damage types 1/3/4/5 **if `pool+0xA0`** (built-in PvP scaling; else ×1) | n/a |
| h | `0x140977660` (resist) | stat 0x71 self / 0x72 friendly (`vf+0x260`) / 0x74 hostile (`vf+0x268`) / 0x73 if `I+0x690` (player comp) / 0x75 none | yes |
| i | `0x1408FF7F0` (apply) | `I` player, GUIDs differ, `I->vf[+0x260](I, C)` → return | yes |
| j | `0x1408FF7F0` | target player: `0x140CEF750(C)` → `+0x60` set or `0x140B66CE0()` → return (invulnerable/state) | same as hitscan (works) |

Not on this path: `agent+0x4D9` (only hitscan `0x1409A5E60`), `+0x514 == 2` "attacker is player"
gate of hitscan, party id (only inside server IsFriendly/IsHostile).
`agent+0x4D8` on the attacker skips resistances (`0x140977660`) and NPC shot hits (`0x1409A2550`).

### 2.3 The blocker in bytes [code]

```
0x140A943EB  test r15, r15                 ; r15 = instigator agent, r13 = hit agent
0x140A943F0  mov rcx, r13 ; call 0x141D1B310   ; = *(agent+0x488)
0x140A943F8  mov rcx, r15 ; mov rdi, rax ; call 0x141D1B310
0x140A94403  mov r8, rdi                    ; target faction
0x140A94406  lea rcx, [rsp+0xF8]
0x140A9440E  mov rdx, rax                   ; instigator faction
0x140A94411  call 0x141D2D670               ; FactionRelation
0x140A94416  cmp dword ptr [rax], 0
0x140A94419  je 0x140A94975                 ; → return 0
```

Call-site pattern (unique): `4C 8B C7 48 8D 8C 24 F8 00 00 00 48 8B D0 E8 ? ? ? ? 83 38 00 0F 84` @ `0x140A94403`.

### 2.4 Recommended hook (pair only)

```cpp
// ApplyProjectileDamage(mgr, proj, hitAgent)  0x140A94330  "48 8B C4 48 89 48 08 53 48 81 EC D0"
// FactionRelation(int* out, fa, fb)           0x141D2D670  "E9 ? ? ? ? 51 34 1D" (stub; MinHook relocates the jmp)
thread_local bool tPvpProjectile = false;
uint64_t __fastcall ProjectileDamage(uintptr_t mgr, uintptr_t p, uintptr_t target) {
    uintptr_t h = *(uintptr_t*)(p + 0x28);
    if (!h || !*(uintptr_t*)(h + 0x28)) h = *(uintptr_t*)(p + 0x20);
    const uintptr_t inst = h ? *(uintptr_t*)(h + 0x28) : 0;
    tPvpProjectile = IsPvpPair(inst, target);           // existing helper (local server agent, clone)
    const uint64_t r = ProjectileDamage_original(mgr, p, target);
    tPvpProjectile = false;
    return r;
}
int* __fastcall FactionRelation(int* out, uintptr_t fa, uintptr_t fb) {
    if (tPvpProjectile && (uintptr_t)_ReturnAddress() == gBase + 0xA94416) { *out = 3; return out; } // 3 = hostile
    return FactionRelation_original(out, fa, fb);
}
```

Any non-zero value passes; 3 is what `IsHostile` reads as hostile. The return-address test keeps
the other four callers and anything nested untouched. Alternatives considered: NOP-ing the `je` at
`0x140A94419` is global (NPC arrows would hurt same-faction NPCs); clearing the instigator removes
the attacker from the damage event and the player damage curve (`0x14288DD60` needs `I+0x514 == 2`).

## 3. Hit FX (impact particles, blood/wound) — client side

### 3.1 Where they are made [code]

- **Hitscan, own shots** (local client weapon comp, `0x1437C0460`: for each predicted shot that hit an
  agent, `+0x189 && *(*(shot+0x50)+0x28)` type 1) → `ShotImpactFx(fx = *(W+0x3E50)+0x1F8, shooter,
  …, shot, …)` **`0x144006860`**. Remote shot replays go through `0x143B1EA40` (`RW+0x1F28`) into the
  same function; `0x144007870` is a thin wrapper.
- Inside `0x144006860`, when the shot's hit entity is an agent `H` (shooter `S`):
  ```
  friendly  = H->vf[+0x260](H, S);          // client agent → 0x141DABA10 (faction only)
  fxFriend  = 0x14381C450(H);               // *(H+0x540) ? *(*(H+0x540)+0x13AD) : 0
  if (!friendly) { … WoundFx(H, pos, dir, …)  0x1436F99A0 }   // *(*(H+0x9E0)+8)+0x268 → vf+0x20 (blood/wound)
  0x143FD2FA0(fx, S, H, …)                  // always (hit sound etc. [inferred])
  if (!friendly || fxFriend) ImpactFx 0x14381D130(…)            // particles/decal by material
  ```
- **Projectiles on the client** (the local player's predicted arrow, others' simulated arrows):
  client sweep `0x143E1AD30` (client projectile manager) skips an agent hit entirely when
  `I->vf[+0x260](I, H)` (same client IsFriendly) — the arrow visually passes through the replica; else
  agent hit `0x143E150C0` (body flag bit 11) or impact FX `0x143DC0E70` → `0x14381D130`.
  The client sweep's pre-check `0x14295FAE0` uses the same `vf+0x260`.

`*(agent+0x540)` = character gameplay data; neighbours of `+0x13AD`: `+0x13A8`
AlwaysDieFromProjectileHit (read by `0x140A94330`), `+0x13A9` ExplodeTrapOnHit, `+0x13AA`
ShouldTriggerGrenadeBounce, `+0x13AB` ShouldSkipTrapDrop, `+0x13AC` ShouldApplyGameplayEffectFromDirectHit
(registration `0x141DB90C0..0x141DB9147`) **[code]**.

### 3.2 Why the clone shows the reaction but no FX

- The scream/hit reaction come from the **server** damage event on the clone (pool → health/hit
  reaction state replicated to the replica). Our server hooks make that happen.
- The FX are decided on the **shooter's client** against the replica (`H` = replica client agent,
  `S` = local client agent). Client agents use `0x141DABA10`, which only compares factions; all
  players share one → friendly → wound FX never, impact FX only if `+0x13AD`. Our hooks are on the
  server functions (`0x140D130A0` / `0x140D13100`), never called for client agents.
- There is no replicated "hit FX" message to send; the shooter's client draws its own hits.

### 3.3 Per-agent flags

- `*(*(H+0x540)+0x13AD)` (spawn impact FX from friendly hits): restores only the particle impact,
  not the wound/blood (`0x1436F99A0` needs `!friendly`). `+0x540` is character data, probably shared
  by every agent of the same character type **[inferred]** — writing it is global.
- Wound FX need `*(*(H+0x9E0)+8)` with a non-null `+0x268` object whose `vf+0x10() == 0` on the
  replica **[code]**; whether replicas have it was not checked (check in game).

### 3.4 Recommended minimal change

Hook the **client/base** relation pair, pair-specific, like the server ones:

```cpp
// 0x141DABA10 IsFriendly (client agent vtable 0x146193A80 +0x260; also called by server 0x140D130A0)
//   pattern "48 83 EC 28 48 3B CA 75 07 B0"
// 0x141DABA90 IsHostile  (+0x268)
//   pattern "48 83 EC 28 48 3B CA 75 07 32 C0 48 83 C4 28 C3 48 8B 89 88 04 00 00 48 8B 92 88 04 00 00 48 85 C9 74 42"
bool __fastcall BaseIsFriendly(uintptr_t a, uintptr_t b) { return IsClientPvpPair(a, b) ? false : orig(a, b); }
bool __fastcall BaseIsHostile (uintptr_t a, uintptr_t b) { return IsClientPvpPair(a, b) ? true  : orig(a, b); }
```

`IsClientPvpPair` = {local player's client agent, a remote replica} in either order (client thread;
the pointers are the replica and local client agent the code already tracks). This restores, on the
shooter's screen: wound/blood + impact particles for hitscan (`0x144006860`), and the local predicted
arrow hitting/sticking in the replica (`0x143E1AD30`, `0x14295FAE0`), plus anything else on the
client that colours or filters by relation (aim/crosshair, ignore lists) **[inferred]**.
If only particles are wanted without a hook: set `*(*(replica+0x540)+0x13AD) = 1` (global, see 3.3).

## 4. Addresses and patterns (unique in `afop.exe` executable sections)

| Function | VA | Pattern |
|---|---|---|
| **ApplyProjectileDamage(mgr, p, agent)** | `0x140A94330` | `48 8B C4 48 89 48 08 53 48 81 EC D0` |
| relation call site (ret addr `0x140A94416`) | `0x140A94403` | `4C 8B C7 48 8D 8C 24 F8 00 00 00 48 8B D0 E8 ? ? ? ? 83 38 00 0F 84` |
| **FactionRelation(&out, fa, fb)** (stub) | `0x141D2D670` | `E9 ? ? ? ? 51 34 1D` |
| **base/client IsFriendly** | `0x141DABA10` | `48 83 EC 28 48 3B CA 75 07 B0` |
| **base/client IsHostile** | `0x141DABA90` | `48 83 EC 28 48 3B CA 75 07 32 C0 48 83 C4 28 C3 48 8B 89 88 04 00 00 48 8B 92 88 04 00 00 48 85 C9 74 42` |
| projectile OnHit (server mgr vf+0x58) | `0x140B95150` | `48 8B C4 48 83 EC 68 48 89 58 18 48 89 68 20` |
| projectile manager update (base) | `0x142969660` | `40 53 55 57 41 54 41 55 41 56 41 57 48 83 EC 70` |
| projectile raycast/agent filter | `0x1428BE480` | `48 8B C4 4C 89 40 18 48 89 48 08 55 57 48 8D A8 C8` |
| projectile SetHit | `0x14291B4F0` | `48 89 4C 24 08 55 53 56 57 41 56 48 8D AC 24 70` |
| client ShotImpactFx | `0x144006860` | `48 8B C4 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 28` |
| client projectile sweep FX | `0x143E1AD30` | `4C 8B DC 55 41 55 41 56 41 57 49 8D AB 48` |
| SpawnFxFromFriendlyHits(agent) | `0x14381C450` | `48 8B 81 40 05 00 00 48 85 C0 74 08` |
| WoundFx(agent, …) (stub) | `0x1436F99A0` | `E9 ? ? ? ? 5C 5D 60` |

Other VAs: server projectile vtable `0x145F6D778` (ctor `0x1428568C0`); server manager vtable
`0x145914BD0` (`+0x58` OnHit, `+0x40`/`+0x38` empty on server, `+0x30` `0x14295FF40` finished?);
client agent ctor `0x1436A3D70`; client impact FX `0x143DC0E70`, `0x14381D130`; damage pool tick
`0x1409EA900`, resist `0x140977660`, apply `0x1408FF7F0`, modifiers `0x1408FEB30`, `0x140A957C0`,
projectile damage curve `0x14288DD60`.

## 5. In-game checks

1. Arrow at the clone with only the §2.4 hooks, trace inside the `0x140A94330` detour: `inst`,
   `target`, pair flag, return value (1 = event made); then the clone's health drop (existing pvp
   trace). If the detour is never reached, the hit is filtered earlier: log `0x140B95150` entries.
2. Before §3.4, log `*(uintptr_t*)replica - base` (expect `0x6193A80`) and the local client agent's
   vtable; log `*(*(replica+0x9E0)+8)` and its `+0x268` (wound FX object present?).
3. After §3.4: shotgun at the clone → blood + impact; bow → arrow sticks in the replica on the
   shooter's screen.

## 6. Risks / open points

- The value 3 = hostile is read from `0x141DABA90` (≥3 → hostile); the enum string list is
  "Neutral, Friendly, Hostile" — the stored values are mapped, not traced to the asset.
- Explosion damage (grenade/explosive arrows) path not traced; may have its own relation check.
- `0x141DABA10` is also called by the server `IsFriendly`; keep the client pair check pointer-exact.
- `0x143E54670` (client shot processing of another weapon-like object, `+0x788` shot list) drops
  agent hits unless (friendly && `+0x13AD`) — not understood; not on the player-shot path.
