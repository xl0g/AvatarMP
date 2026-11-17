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

## 7. Arrows vs clones, in game

In-game evidence (2026-11-17): arrow → animal: `SetHit(…, a3 = 0)` → OnHit → ApplyProjectileDamage.
Arrow → clone: `SetHit(…, a3 = -1)` → OnHit, **no** ApplyProjectileDamage, and our server
`IsFriendly` hook (`0x140D130A0`) is **never called**. So no candidate reached `0x1428BE6EB`.
Static only; nothing below was run.

### 7.1 What the candidate loop in `0x1428BE480` works on [code]

Call: `Sweep 0x1429600A0` → `0x1428BE480(a1, proj, from, to, results /*5th*/, …, int* outIdx /*7th*/, …, u8* flags /*10th*/)`.

- Filter: query definition = static 0x60-byte record `0x148E07C10` (or `0x148E071F0` if
  `*(proj+0x230)+0x4DF`), copied and expanded by `0x141D56870`, instigator ignores added by
  `0x141D85450`. These two records are **not** in the named debug list `0x142CC6FC0` (BALLISTIC,
  BALLISTIC_NOLOCALPLAYER, … are their neighbours); their content (layer mask) is written at run time
  by protected code — read it in game (`*(u32*)(base+0x8E07C10) …+0x1C`).
- Cast: `0x141E4A310(*(*(a1+8)+0xD0)+0x18, from, to, filter, results)` = `this->[+8]->vf+0x10` (Havok
  cast) then `0x141C78D80` resolves an **entity per hit** through `this->vf+0x08(this, &tmp, body->vf+0x28())`.
- `results` layout: `+0x00` u8 "has closest hit", `+0x08` closest-hit record (0x38 B,
  `0x143407FE0` = `lea rax,[rcx+8]`), `+0x40` hit records (stride 0x38: `+0x00` pos, `+0x0C` normal,
  `+0x18` body ref), `+0x48` count, `+0x138` closest entity, `+0x140` entity array (one per hit).
- `rbx+0x18` = **physics body wrapper** (refcounted). Classes (vtables): `0x145FBDDF8` and derived
  `0x1460DCEA0` (layer mask dword at `+0x50`), `0x145FBDEB8` and derived `0x1460DCF60` (mask at
  `+0x2C`). Slots: `+0x18` copy world matrix (`0x14340EB90`/`0x14340EBB0`), `+0x28` user data
  (`lea rax,[rcx+0x70]`), **`+0x40` = `GetLayerMask(&out)`** (`0x1434074A0` / `0x1434074B0`).
- **Bits 11 and 15 are collision-layer bits** of that mask (1 << layer). Mask helpers: `0x1433D4670`
  (`1 << layer`, layer 9 → `0x240`), `0x1433D46A0` (`base | 1<<layer`), `0x1433D4660` (raw mask).
  - Bit 15: set by the server agent hitbox body builder `0x140C9EAE0` for every hitbox shape of
    **type 1** (shape entry `+0x24 == 1`): `mask = ctrl+0x50; if (type == 1) 0x143430E80(&mask, 0xF)`
    [code for the call; the stub's "set bit" meaning inferred from its neighbours `0x143430BA0` (`or`)
    and `0x14342B300` (`and ~`)].
  - Bit 11: the client sweep `0x143E1AD30` sends bit-11 hits on **NPC** agents (`+0x514 == 1`) to
    `0x143E150C0` (posts a "projectile passed my detection volume" event, needs `spec+0x198`) and drops
    bit-15 hits [code] → bit 11 = detection-hitbox layer, bit 15 = a second non-damage hitbox layer
    (suppression/near-miss) [inferred; debug types "Detection Hitbox", "Suppression Hitbox (Server)"
    exist]. Damage hitboxes carry neither.
- Per candidate: `0x142C60090(rec,1)` is a **water-surface** test (user data type `0x148DF6740`,
  `+9/+0xA` flags, `|dy| < eps`); when true the candidate is **selected** (`0x1428BE7B0`), so it can
  never produce `-1`. Not the rejecter [code].
- `-1` path: SetHit `0x14291B4F0` with `a3 == -1` uses `results+0x138` (closest entity) and the
  closest record → for a world hit the entity is null → OnHit sees no agent [code].

So for the clone one of these holds: (a) none of its bodies is in the hit list, (b) its bodies are
there but resolve to another/no entity, (c) they are there with layer 15/11.

### 7.2 Player hitboxes on the server [code unless marked]

| Step | Where | What |
|---|---|---|
| create controller | agent vf `+0xC0` = `0x140D14CC0` (server player agent vtable `0x145975C38`; called by `CreatePlayerAgent`) | `res = 0x141D15840(mgr, {agent+0x5B8, agent+0x5C0})` (hitbox model asset); `ctrl = new 0x108`, base ctor `0x141AB8770(ctrl, agent, *(world+0xD0)+0x18, &mask, res)` with **mask = `1<<2`** (`0x140D14D72 mov edx,2`); vtable `0x14597B6E8`; `ctrl+0x88 = res+0xA8` ("no bodies" flag); stored at **`agent+0x380`** |
| create bodies | agent vf `+0xA0` = `0x140D25920` (added to world) → `ctrl->vf+0x18` = `0x140CA11F0(ctrl, functor{agent})` | builds `sub = *(ctrl+0x70)` (vtable `0x14597BE50`, base ctor `0x141AB8FC0`); unless `ctrl+0x88`, one body per shape of `*(sub+0x20)+0x48` (stride 0x48; skipped if any size < eps) via `0x140C9EAE0`; bodies in `*(sub+0x68)`, count `*(u32*)(sub+0x70)`; `sub+0xA0 = 1` |
| body | `0x140C9EAE0` → `0x142C267A0` (body factory) | layer mask `sub+0x50` (= `1<<2`) `+ bit 15` for type-1 shapes; user data = the `{agent}` functor + entity id `agent+0xF4` |
| move bodies | `ctrl->vf+0x20` = `0x140D83E00` | once per frame (time stamp `ctrl+0x90`): for each body `0x140D83760` → world = shape local (`entry+0x0C` pos, `+0x18` euler) × **agent matrix `agent+0x40..+0x7F`** (`0x140C920E0`), `body->vf+0x20(m)`. **No caller found statically** (not a plain `[agent+0x380]` load; likely in protected code) |
| collect (ignore lists) | `ctrl->vf+0x28` = `0x140CF0ED0`, reached from the entity-resolver slot `0x141D1A090` (`agent+0x380` for type-1 entities) | copies the body list |
| destroy | `ctrl->vf+0x10` = `0x140D27420`, from `0x141E0D960` (agent removed) | |

Client side for comparison: the replica's hitboxes use `agent+0xC38` = `1<<2` for a remote player
(`0x143709668`) and `1<<7` for the local player (`0x14372E585`); same controller base `0x141AB8770`
(`0x1437A71E6`).

**Fake-client path:** nothing on it reads the client/connection to build hitboxes. `0x140D14CC0`,
`0x140CA11F0`, `0x140C9EAE0`, `0x140D83760` read only the agent (`+0x5B8/+0x5C0` asset GUID,
`+0x514`, `+0xF4`, `+0x40..+0x7F`, `+0x690`) and the physics world. `CreateClientAgent` →
`CreatePlayerAgent` → vf `+0xC0`, and `AddClientAgentToWorld` → world vf `+0x08` → agent vf `+0xA0`
are the same calls the real player gets. So the clone has **the same hitbox controller as the real
player's server agent**, layer 2 (+15 on type-1 shapes), resolving to the clone. No "local player
only" or input-driven flag was found on this path [code, for the functions listed].

### 7.3 Answer to "which check rejects the clone"

- Not `0x142C60090` (it selects, never rejects) [code].
- Not bit 11 (detection layer; player hitboxes are never given layer 11 by `0x140C9EAE0`) [code + inferred].
- Bit 15 only rejects the **type-1** shapes; the others are layer 2 only, which the loop accepts and
  which would have reached `IsFriendly` [code]. Unless every shape of the player hitbox asset is
  type 1 (asset data, not readable statically), bit 15 is not it.
- Remaining and most likely: **the clone's hitbox bodies are not on the arrow's path** — either
  they were never built (`ctrl+0x88`, `sub+0xA0 == 0`, count 0) or **their transforms do not follow
  the clone** (they are moved only by `ctrl->vf+0x20`, from the agent matrix `+0x40..+0x7F`, by an
  unknown caller; we move the clone with `MoveComp::SetTransform`). The arrow then flies through and
  hits the ground/world behind it (`-1`, OnHit with no agent) [inferred]. Whether layer 2 is in the
  projectile query mask at all is unknown statically; the instigator-ignore code (`0x141D1A090`
  collects `agent+0x380` bodies) suggests player hitboxes are expected in projectile casts [inferred].

### 7.4 Shotgun vs bow

Hitscan never casts on the server: the shooter's **client** casts against the **replica** (client
hitboxes, layer 2, `agent+0xC38`), and sends the hit target handle in the shot message; the server's
`0x1409A5E60` takes the target from `shot+0x50` and only checks relation/state (weapons.md §6.1)
[code]. Arrows are cast on the server against the **server** clone's hitbox bodies (`agent+0x380`).
So hitscan working says nothing about the server clone's bodies — which is consistent with them
being missing or stale.

### 7.5 One-run diagnostic (do this first)

MinHook `0x1428BE480` (`48 8B C4 4C 89 40 18 48 89 48 08 55 57 48 8D A8 C8 FC FF FF`) with 10
pointer args; after the original, when `proj` belongs to the local player (instigator as in §2.4):

```cpp
auto R = a5;                                      // results
int n = *(int*)(R + 0x48); auto hits = *(uintptr_t*)(R + 0x40), ents = *(uintptr_t*)(R + 0x140);
for (int i = 0; i < n; ++i) {
    uintptr_t rec = hits + i * 0x38, body = *(uintptr_t*)(rec + 0x18), ent = ((uintptr_t*)ents)[i];
    uint32_t mask = 0; if (body) (*(void(**)(uintptr_t, uint32_t*))(*(uintptr_t*)body + 0x40))(body, &mask);
    log(i, ent, ent == clone, ent ? *(int*)(ent + 0x514) : -1, body ? *(uintptr_t*)body - base : 0, mask, (float*)rec);
}
log(*(uint8_t*)R, *(uintptr_t*)(R + 0x138), *(int*)a7 /*outIdx*/, from, to);
// clone hitboxes
uintptr_t ctrl = *(uintptr_t*)(clone + 0x380), sub = ctrl ? *(uintptr_t*)(ctrl + 0x70) : 0;
log(ctrl, ctrl ? *(uintptr_t*)ctrl - base : 0 /*0x597B6E8*/, ctrl ? *(uint8_t*)(ctrl + 0x88) : 0,
    sub, sub ? *(uint32_t*)(sub + 0x70) : 0, sub ? *(uint8_t*)(sub + 0xA0) : 0);
for each body b in *(uintptr_t**)(sub + 0x68): float m[16]; vf+0x18(b, m) → log(m[12..14], mask)
log(clone + 0x94 /*pos*/, (float*)(clone + 0x70) /*matrix row 3*/);
// the same for the real player's server agent, for comparison
```

Also dump `0x148E07C10` (first 0x20 bytes: query layer mask) once.

### 7.6 Fixes (pick by the diagnostic)

1. **Bodies exist but are stale** (body translations ≠ clone position): after our per-tick
   `SetTransform` of the clone (server thread), refresh them natively:
   ```cpp
   uintptr_t ctrl = *(uintptr_t*)(clone + 0x380);
   if (ctrl) (*(void(**)(uintptr_t))(*(uintptr_t*)ctrl + 0x20))(ctrl);   // 0x140D83E00, 1x per frame
   ```
   If `agent+0x40..+0x7F` itself is not updated by our SetTransform, the bodies still go to the old
   place: then also write the matrix translation (`+0x70..+0x78`) from `+0x94..+0x9C`.
   Only the clone is touched; NPCs and the real player keep the engine's path.
2. **Bodies present with mask bit 15** (all shapes type 1): clear it on the clone only, once after
   `AddClientAgentToWorld`: for each body `b` in `*(sub+0x68)`: vtable `0x145FBDEB8`/`0x1460DCF60` →
   `*(u32*)(b+0x2C) &= ~0x8000`, vtable `0x145FBDDF8`/`0x1460DCEA0` → `*(u32*)(b+0x50) &= ~0x8000`.
   This dword is only the wrapper's cached mask read by `vf+0x40` (the Havok body's own filter was
   set at creation) [inferred], so it changes the projectile/sweep filters' view, not collisions.
3. **No bodies / not in the query at all** (count 0, or bodies present at the right place but never
   in the hit list): root-cause-independent injection in the same hook: if `*outIdx == -1`, the
   instigator is the local player, and the segment `from → closest-hit pos (rec at R+8)` (or
   `from → to`) passes within ~0.45 m of the clone's capsule (`clone+0x94`, 0..1.9 m up), set
   `*(uintptr_t*)(R + 0x138) = clone` before returning. SetHit (`a3 == -1`) then takes the clone as the
   hit entity (it reads `R+0x138` and the closest record) and OnHit calls ApplyProjectileDamage for
   it (still needs the §2.4 faction hook). Requires `*(u8*)R != 0` (a world hit exists); if the arrow
   hit nothing, the projectile keeps flying and a later sweep catches the ground. NPC behaviour is
   unchanged (pair-only condition).

### 7.7 Addresses (patterns unique in `afop.exe` code section `.xpdata`)

| Function | VA | Pattern |
|---|---|---|
| projectile cast/agent filter | `0x1428BE480` | `48 8B C4 4C 89 40 18 48 89 48 08 55 57 48 8D A8 C8 FC FF FF` |
| SetHit | `0x14291B4F0` | `48 89 4C 24 08 55 53 56 57 41 56 48 8D AC 24 70 FF FF FF` |
| resolve hit entities (7 callers, not projectile-only) | `0x141C78D80` | `48 89 5C 24 20 89 54 24 10 57 41 54` |
| agent vf+0xC0: create hitbox controller | `0x140D14CC0` | `48 89 5C 24 18 48 89 6C 24 20 56 57 41 57 48 83 EC 40 48 8B F9` |
| agent vf+0xA0: added to world (→ ctrl vf+0x18) | `0x140D25920` | `48 89 5C 24 18 48 89 74 24 20 55 57 41 54 41 56 41 57 48 8D AC 24 10 FF FF FF` |
| ctrl vf+0x18: build bodies | `0x140CA11F0` | `48 89 74 24 18 57 48 83 EC 30 48 83 79 70 00` |
| ctrl vf+0x20: move bodies | `0x140D83E00` | `40 56 48 83 EC 20 48 83 79 70 00` |
| one hitbox body | `0x140C9EAE0` | `48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8D 6C 24 F0 48 81 EC 10 01 00 00 8B 41 50` |
| body world matrix from agent matrix | `0x140C920E0` | `48 8B C4 48 89 58 18 57 48 81 EC C0 00 00 00 0F 28 05 ? ? ? ?` |

Data: player hitbox controller vtable `0x14597B6E8` (base `0x145977058`), its body-set vtable
`0x14597BE50`; body wrapper vtables `0x145FBDDF8`, `0x145FBDEB8`, `0x1460DCEA0`, `0x1460DCF60`;
water user-data type `0x148DF6740`; query definitions `0x148E07C10` / `0x148E071F0`.
