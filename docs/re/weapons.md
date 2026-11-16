# Weapons, shots and damage between players (static analysis)

Same build and conventions as `remote_player.md` / `player_state.md` (`afop.exe` SHA-256 `98588da2…`,
image base `0x140000000`). Every pattern in §8 has exactly one hit in the code section of **both**
`afop.exe` and `afop_dump.exe` (`?` masks rel32 / RIP disp32; same VA in both). **[code]** = read in
decompiled/disassembled code, **[inferred]** = deduced, not seen. Nothing here was run in game.

Pointers used below:

```
W   = *(serverAgent + 0x250)    server player weapon component   (vtable 0x1459E0B88, = playerComp+0x76E8)
LW  = *(localClientAgent + 0x250)  local player's client weapon comp (vtable 0x146504170, ctor 0x144392DA0)
RW  = *(replica + 0x250)        remote replica's weapon comp      (vtable 0x146300510, = remoteExt+0x3640, ctor 0x143BCAFB0)
```

## 0. Summary (read first)

- **One weapon-component class on all three sides** (shared base: server `0x142730C50`, client
  `0x1439A4480`), always at `agent+0x250` **[code]**. Same field offsets everywhere: `+0x08` agent,
  `+0x10/+0x18` pending-shot array (0x1F0-byte entries) / count, `+0x3E40` **weapon in hands** (item
  handle), `+0x3E48` ammo handle, `+0x3E50/+0x3E58` weapon data (needed to fire), `+0x3E88` loadout
  object (current/target weapon `+0x10`, ammo `+0x18`, flags `+0x20..+0x22`), `+0x3F60` is-shooting,
  `+0x3F64` weapon-in-hand flag, `+0x3F66` reload flag.
- **A remote player's weapon is shown from one replicated state block** (meta `0x1499A1190`) that
  carries a full **item description** (type GUID, instance GUID, parts, …) — not an inventory item.
  The replica's handler `0x143C92620` **creates the item locally from that description**
  (`0x1444270E0`: find-by-instance-GUID or `new` 0x1C8 client item) and puts it in its loadout
  **[code]**. ⇒ The weapon can be shown on the replica **without touching any inventory**, by calling that
  handler on `RW` with a block we build (§3). Draw / holster / aim / charge / fire / reload *poses* are
  player anim variables (`ToolIsHolstering`, `ToolIsUnHolstering`, `ToolHolsteringProgress`,
  `ToolIsCharging`, `ToolChargeProgress`, `IsFiring`, `IsReloading`, `WeaponArchetype`,
  `TargetWeaponArchetype`, `ToolIsZooming`, `ZoomFactor`, `ProjectileLaunchAngle`, …) that are among the
  504 records already copied **[code: names from the binder `0x143E25ED0`]**.
- **Shots are messages, not entities, for guns**: the owning client sends "shots" (meta `0x1499A0D08`,
  server handler `0x140EC5B90`), the server queues them in `W+0x10` and broadcasts meta `0x1499A0D50`
  (`0x140F1B790` → builder `0x142A60440`), and every other client's replica plays muzzle flash/tracers
  from it (`0x143C928E0` → queue `RW+0x1F28` → `0x143CFDB00`) **[code]**. Calling `0x143C928E0` ourselves
  on `RW` replays a shot visually, client only (§4).
- **Arrows/javelins are server projectiles**: the client sends "launch projectiles" (meta
  `0x1499A1080`, handler `0x140EC09F0`), the server hands each one to the world projectile manager
  `*(world+0x1A0)` vfunc `+0x20` **[code]**; the projectile then replicates as a "Ballistic Projectile"
  entity **[inferred from type names]**. Replaying that needs a server-side weapon on the clone (§5).
- **Hitscan damage is server-authoritative** on the shooter's own in-process server:
  `0x1409A5E60(dmgPool, attacker, W, shot, …)` allocates a damage event (`0x140914700`, kind 2) for the
  shot's target. It is **skipped when attacker and target are friendly** (`agent vfunc +0x260`
  = `0x140D130A0`: faction relation + same party id `*(*(a+0x690)+0x27B0)`) **unless
  `*(u8*)(attacker+0x4D9)` is set** **[code]**. Two players are friendly, so PvP needs that byte (§6).
- **Recommended PvP model:** shooter-side hit detection (the native one, against the clone on the
  shooter's machine) → read the clone's health drop → send `{victim, damage, attacker}` → victim applies
  a native damage event to its own player agent (hit reaction, downed, death and ragdoll follow from the
  game) (§6).

## 1. The weapon component

### 1.1 Where it is [code]

| Side | Object | Evidence |
|---|---|---|
| Server player agent | `agent+0x250 = playerComp+0x76E8` (playerComp = `agent+0x688`, ctor `0x140C59DF0`) | `0x140C5A8D6: lea rax,[rdx+0x76E8]; mov [rcx+0x250],rax`; ctor `0x140DBB410` called at `0x140C5A20B` |
| Client local player | `agent+0x250`, vtable `0x146504170` | ctor `0x144392DA0` (base `0x1439A4480`) |
| Client remote replica | `agent+0x250 = ext+0x3640`, vtable `0x146300510` | `0x143708B57: lea rax,[rdx+0x3640]; mov [rcx+0x250],rax`; ctor call `0x143708A67` |

The remote extension also puts its client **inventory replica** at `agent+0x210 = ext+0x33D8`
(ctor `0x143D3E640`, handles "item added" `0x1499A2018` etc.) **[code]**.

### 1.2 Fields (shared) [code unless marked]

| Off | Meaning |
|---|---|
| `+0x08` | agent |
| `+0x10` / `+0x18` | pending shots: array of 0x1F0-byte shot records / int count (server: filled by the shots handler, flushed by `0x140F1B790`) |
| `+0x1F28` / `+0x1F30` | remote only: shot visuals queue (0x1F0 records) / count, drained by `0x143CFDB00` |
| `+0x3E40` | handle of the weapon **in hands** (handle: refcounted, `+0x18/+0x20` instance GUID, `+0x28` item) |
| `+0x3E48` | ammo handle (`vfunc +0x140` = SetAmmo) |
| `+0x3E50`, `+0x3E58` | weapon runtime data (`+0x3E58`: `+0x3A4` fire mode, `+1000` (0x3E8) projectiles/shot cap, vfuncs `+0x20` start fire fx, `+0x58` per-shot fx, `+0x30` stop) |
| `+0x3E74` | ammo slot index |
| `+0x3E88` | **loadout** object (0xD0 B, server ctor `0x142038F80`): `+0x10` weapon handle, `+0x18` ammo handle, `+0x20` byte (replicated as state `+0x230`), `+0x21/+0x22` set by `0x1426A6E10`, `+0x98` holster state (1/2 = in transition), vfunc `+0x08` update |
| `+0x3F60` | is shooting (`Agent:IsShooting`) |
| `+0x3F64` | weapon-in-hand flag (`Agent:PlayerWeaponArchetype` gate; replicated as state `+0x248`) |
| `+0x3F65` / `+0x3F66` | ammo-changed / reload sub-flag |
| `+0x3FA0`, `+0x3FA8` | server: reload end times |
| server `+0x3FE0` / `+0x3FE8` / `+0x3FF0` | replicated blocks `0x1499A1190` (weapon state) / `0x1499A1350` (reload) / `0x1499A1328` (ammo counts) |
| client `+0x4E50` / `+0x4E88` | the same blocks `0x1499A1190` / `0x1499A1328` as received |
| remote `+0x4F38` | block `0x1499A1350` (reload) |

Vtable slots that matter (index ×8): 6 = per-frame update (server `0x140F593C0`, remote `0x143CEC810`,
local `0x144465100`); 8 = local "send shots" `0x144444C80` / remote `0x143CB3240`; 24 (`+0xC0`) =
fire/can-fire (server `0x140F4CA10`); 40 (`+0x140`) = SetAmmo (remote `0x143B14870`); remote
`+0x1C0` = start reload anim, `+0x1C8(this, bool)` = end/cancel reload.

### 1.3 Replicated state blocks and messages [code]

Server → client **states** (block on `*(agent+0x7A8)`, created with `0x14094D4E0(repl, *(u16*)(meta+0xD4))`;
setter pattern `if (blk+V != new) { blk+V = new; blk+(V-8) = 1; if (blk+(V-0x10)) 0x14090A9B0(); }`):

| Meta | Server field | Contents | Remote handler |
|---|---|---|---|
| `0x1499A1190` | `W+0x3FE0` | **`+0x30` weapon description (0xF0, §2), `+0x130` ammo description, `+0x230` byte (loadout `+0x20`), `+0x248` in-hand byte (`W+0x3F64`)**; written each tick by `0x140F606E0` | `0x143C92620` (also slot 3 `0x143C16610` on creation) |
| `0x1499A1350` | `W+0x3FE8` | `+0x30` reload state (0 done, 1 reloading, 2 cancelled), `+0x48` byte | `0x143C91720` |
| `0x1499A1328` | `W+0x3FF0` | ammo item GUID `+0x30`, ints `+0x50/+0x68/+0x80/+0x98` (clip / reserve), written by `0x142837350` | – |
| `0x1499A1C90` | – | 4 fields → `+0x2A0..+0x2AD` of the third remote sub-object (`0x143BCAD60`, handler `0x143C8F340`) | |

Messages:

| Meta | Direction | Server / client handler | Meaning |
|---|---|---|---|
| `0x1499A10F0` | client→server | `0x140EC4E40` | equip/switch weapon: `+0x30` weapon instance GUID, `+0x50` ammo GUID, `+0x70` switch type, `+0x88`, `+0xA0`, `+0xB8` → `SetCurrentWeapon 0x1428303F0` |
| `0x1499A12F8` | client→server | `0x140EC4680` | reload start/finish/cancel (`+0x50` 1/0/2, `+0x98` byte) |
| `0x1499A0D08` | client→server | `0x140EC5B90` | **shots** (hitscan; layout as `0x1499A0D50`, weapon *type* GUID at `+0x68/+0x70` must match the weapon in hands) |
| `0x1499A1080` | client→server | `0x140EC09F0` | **launch projectiles** (bow/spear/throwable): `+0x30` array of entry pointers, `+0x38` count (≤ weaponData `+0x3E8`); entry `+0x30` launch data, `+0x58` target GUID, `+0x68` weapon type GUID, `+0x78` ammo type GUID (kind 3, ammo data `+0x28 == 1`), `+0xD8`, `+0xE8` has-target, `+0xFC` id |
| `0x1499A0D50` | server→clients | built `0x142A60440`, sent `0x140F1B790`; remote handler **`0x143C928E0`** | **shots broadcast** |
| `0x1499A1AB8` / `0x1499A1AD8` | server→clients | `0x143C91940` / `0x143C917D0` | aim/lock target set (entity GUID `+0x30`) / clear (writes `*(X)->0x143DEDD20()+0x110..+0x1B0`) |
| `0x1499A10A0`, `0x1499A14C8`, `0x1499A11D0` | client→server | `0x140EC5440`, `0x140EC4670` (clear loadout), `0x140EC12A0` | release/stop fire, unequip all, set item part |

## 2. Item description (0xF0 B, vtable `0x1458DCEC0`) [code]

Built from an item by `BuildItemDesc(desc, item)` `0x142030B00` (server and client), consumed by
`FindOrCreateItem(registry, desc)` `0x1444270E0` (client) and `0x14445B690` (apply).

| Off | Field (source in the item) |
|---|---|
| `+0x00` | vtable `0x1458DCEC0` |
| `+0x08/+0x18/+0x28` | 3 GUIDs (skin/camo refs, item `+0x108/+0x110/+0x118`), only if `+0xC8` |
| `+0x38` / `+0x40` / `+0x44` | **parts**: array of 0xF0 descriptions / u32 count / u32 cap (bit 31 = inline storage, not freed) |
| `+0x48` / `+0x50` | array of 16-byte item-type GUIDs / count (added to the item by `0x1420EE2B0`) |
| `+0x58` / `+0x60` | array of 0x40-byte stat modifiers (vtable `0x14590A4A0`) / count |
| `+0x68` | sub-object vtable `0x1458DCEA8`; `+0x70/+0x78` array of 16-byte entries (item `+0x128`) |
| `+0x80` | **instance GUID** (item `+0x10` → `+0x18`); registry key |
| `+0x90` | **item-type GUID** (type `+0xC8`); looked up in `*(realm+0x218)` (`0x1423C0630`) |
| `+0xA0` | 16 B (item `+0x138`) |
| `+0xB0` / `+0xB4` / `+0xB8` / `+0xBC` | item `+0x28` (int), `+0x20` (level; ≤0 → computed), `+0x1C`, `+0x158` |
| `+0xC0` / `+0xC4` | 0 / item `+0x15C` |
| `+0xC8` / `+0xC9` / `+0xCA` | type `+0x1E0` / item `+0x150` / 0 |
| `+0xD0` | sub-object vtable `0x1458DCE90`; `+0xD8/+0xE0` u32 array (clip ammo per slot) |
| `+0xE8` / `+0xE9` / `+0xEA` | ammo bytes (item `+0x148` → `+0x3C/+0x3D`) / 1 when no ammo block |

The handlers only read the description, so a description in our own memory with arrays pointing into
our own buffers (cap bit 31 set) is enough. Every array may be empty except **parts**, which an
assembled weapon (kind 8 WeaponBase) needs to look right **[inferred]**.

## 3. Recipe A — show the remote's weapon on the replica (client only, no inventory)

**Sender** (own game). Server thread, real player's server agent `A = *(R+0xA0)` (remote_player.md
§5), `W = *(A+0x250)` (check vtable `base+0x59E0B88`), `B = *(W+0x3FE0)`:
`B+0x30` = weapon description, `B+0x130` = ammo description, `u8 B+0x230`, `u8 B+0x248`. Serialize
when `B+0x80+0x30` (instance GUID) or the in-hand byte changes: each description's fields of §2 except
the pointers, recursively for parts (`+0x38`), plus the `+0x48`, `+0x70`, `+0xD8` arrays (modifiers
`+0x58` can be dropped). (Client-thread alternative: `*(LW+0x4E50)` holds the same block.)

**Receiver** (client thread, e.g. in the `0x1437D1930` pre-hook where the replica is already known):

```cpp
uintptr_t RW = *(uintptr_t*)(replica + 0x250);               // vtable base+0x6300510, else stop
alignas(16) static uint8_t blk[0x260];                        // one per remote player, keep alive
memset(blk, 0, sizeof blk);
BuildDesc(blk + 0x30,  weaponDescFromNet);  // vtables +0x00=base+0x58DCEC0, +0x68=base+0x58DCEA8, +0xD0=base+0x58DCE90
BuildDesc(blk + 0x130, ammoDescFromNet);    // or leave zero (no ammo): handler checks *(blk+0x1B0) != 0
blk[0x230] = net.loadoutByte;
// instance GUIDs: XOR with the remote player id so they never collide with local items
OnWeaponState(RW, blk);                                       // 0x143C92620 (rcx = RW, rdx = blk)
```

What it does **[code]**: `FindOrCreateItem(registry, blk+0x30)` → client item (registered by instance
GUID; a second call with the same GUID reuses it), `0x1436F5360(0x141D1C4C0(agent), item)` and `0x143CD0FF0`
(visual/registration), ammo list, then `Loadout::Set(*(RW+0x3E88), &weapon, &ammo, blk[0x230], 0, 0)`
(`0x1426A6E10`). Call it only when the sent state changes; the server's own (empty) state for the
clone reaches the handler only when *it* changes, so re-check each frame that
`*(*(RW+0x3E88)+0x10)` still holds our GUID and re-inject if not.

Animation: keep copying the 504 records; the weapon-related ones listed in §0 then drive
draw/holster/aim/charge/release/reload on the replica. Whether the replica moves the weapon from back to
hand by itself (sets `RW+0x3E40`) once the loadout holds it and the anim vars say "unholstered" was not
proven **[inferred]**; check `RW+0x3E40` in game (§9).

Server-side variant (if the clone's own state keeps overwriting ours): MinHook `0x140F606E0(W)` and,
when `*(W+8)` is a clone, write our description into `*(W+0x3FE0)+0x30` with the game's copy
(`0x140A4DC20(blk+0x30, &desc)`), set `+0x28 = 1` and call `0x14090A9B0()` when `+0x20` is set, and
**do not** call the original for clones (it rewrites the block from the empty loadout every tick).
The native replication then carries it to the replica. No item, no inventory.

## 4. Recipe B — replay a shot visually on the replica (client only)

**Sender**: MinHook the server handler `0x140EC5B90(W, ctx, msg)` (pre) and, when `W` is the real
player's, serialize `msg+0x40` entries of `msg+0x38` (0x120 B each) — or post-hook the builder
`0x142A60440(msg+0x30, agent, W)` to read the broadcast form. Entry fields used by the remote handler
`0x143C928E0` **[code]**:

| Entry off | Meaning |
|---|---|
| `+0x08..+0x10` | origin **relative to the shooter's position** (`agent+0x94`) |
| `+0x14..+0x1C` | end point relative to the hit entity (used if `+0x55`) |
| `+0x20..+0x28` | end point (world) |
| `+0x50` | float |
| `+0x54..+0x58` | flags (`+0x55` end relative to target, `+0x57` skip) |
| `+0x60..+0x78` | hit-entity reference (byte `+0x78 == 0` → none) |
| `+0xC0..+0xD8` | 32 bytes (two GUIDs: ammo / effect) |
| `+0xF0` | engine string (empty = zeros) |
| `+0x108` | int |

Drop the hit-entity reference (`+0x60..+0x78 = 0`) and the string; keep the rest.

**Receiver**:

```cpp
uintptr_t RW = *(uintptr_t*)(replica + 0x250);
uintptr_t inHands = *(uintptr_t*)(RW + 0x3E40);              // handler returns unless weapon in hands
if (!inHands || !*(uintptr_t*)(inHands + 0x28) || !*(uintptr_t*)(RW+0x3E50) || !*(uintptr_t*)(RW+0x3E58)) return;
alignas(16) uint8_t msg[0x80] = {};
*(void**)(msg + 0x38)    = entries;                           // n × 0x120, zero-filled + net fields
*(uint32_t*)(msg + 0x40) = n;
memcpy(msg + 0x58, (void*)(inHands + 0x18), 16);              // must equal the weapon in hands
OnShots(RW, 0, msg);                                          // 0x143C928E0 (rcx RW, rdx unused, r8 msg)
```

It copies each entry into a 0x1F0 record at `RW+0x1F28` (`0x142A08730`); the remote update
`0x143CFDB00` then runs the weapon's fire effects (`*(RW+0x3E58)` vfuncs `+0x20`, `+0x58` per shot,
`+0x30`) and sets `RW+0x3F60` **[code]**. Visual only: nothing is hit.

## 5. Arrows / thrown weapons (server projectile) — needs a server weapon on the clone

`0x140EC09F0(W, msg)` per entry: checks `W+0x3E40` valid, `*(W+0x3E58)` set, `W vfunc +0xC0(W,0)`
(can fire), count ≤ `*(*(W+0x3E58)+0x3E8)`, weapon type compatible (`0x14244AFF0`), ammo type kind 3;
builds a projectile `0x142856F30(&p, W+0x3E40, weaponItem, ammoData, agent, &id, v)` +
`0x142903380(&p, entry+0x30, &target, 1)`, then `mgr = *(world+0x1A0)` (`0x14105FA80`), `mgr->vf[+0x20](mgr, &p)`
**[code]**. Replaying the sender's message on the **clone's** `W` (`0x140EC09F0(cloneW, msg)`) would make
the receiver's own server fire a real arrow from the clone (visible, with native damage and the clone
as instigator) — but only if the clone's `W` has a weapon in hands server-side:

- `SetCurrentWeapon` `0x1428303F0` (protection stub) refuses an item that is not in the agent's
  inventory pouch (`0x1428EC920(*(agent+0x210), item)`); `Loadout::Set` `0x1426A6E10(*(W+0x3E88),
  &weaponHandle, &ammoHandle, b, 0, 0)` has no such check **[code]**.
- An item can be created without adding it anywhere: `0x1412976E0` + `0x1414B1610(agent, info)`
  (item_catalog.md §4.1; the reported freeze is on add/equip, not on creation — **unverified**).
- How `W+0x3E40` gets filled from the loadout (draw completion) was not traced; the loadout update
  (`*(W+0x3E88)` vfunc `+0x08`) and slot-6 update `0x140F593C0` are the candidates.

This is the expensive path; do it after Recipes A/B and §6 work.

## 6. Damage between players

### 6.1 Native pieces [code]

- Hitscan hit → damage: `0x1409A5E60(pool, attacker, W, shot, u8, u8)`: attacker must be a player
  (`+0x514 == 2`), shot `+0x189` (hit) set, target = shot `+0x50` handle; target dead/downed checks
  (`0x141D2FEF0`); **friendly check**: `if (attacker->vf[+0x260](attacker, target) && !attacker[0x4D9]) return;`
  then `ev = 0x140914700(pool)` (damage-event alloc body; the `E9` stub `0x1409146F0` jumps here), kind
  2, positions, direction, weapon type, attacker handle `ev+0x10`, target handle `ev+0x18`, amount
  from `0x140909700`/`0x140909650` into `ev+0x64`.
- `IsFriendly` = server agent vtable `0x145975C38` slot `+0x260` = `0x140D130A0`: faction relation
  (`0x141DABA10`, both `agent+0x488`) or same party id `*(*(agent+0x690)+0x27B0)`. Players → friendly.
- `agent+0x4D9` is only written by a script/BT node (`0x140D7D460` sets 1, `0x140CB9842` sets 0) —
  an "allow friendly damage" override **[inferred from the check]**.
- Generic damage/heal event (what `Blue:AgentHealthModifierNode` `0x140A7DA60` does):
  ```cpp
  void* ev = AllocDamageEvent(*(void**)(world + 0x358));                // 0x1409146F0 (stub) / 0x140914700
  int kind = 1;        // node uses 1 (health modifier); damage = negative amount (node negates when "is damage")
  DamageEventInit(ev, &kind, &targetHandle, &sourceHandle, -damage, &damageType, &emptyName, 0,
                  targetPos /*agent+0x94*/, &emptyHandle /*copy of *(0x14981EA78)*/, &emptyName2,
                  *(float*)0x1457C41D8, 0,0,0,0,0, &nullGuid /*0x149A832E8*/, 0,0, &int0, 0, &u64_0,
                  0, 0, (void*)0x14981ED08, 0, 1);                       // 0x14095C370, 28 args
  ```
  Handles are the agents' refcounted handle objects `*(agent+0x28)` (`+0x18/+0x20` GUID, `+0x28` agent);
  `world` is the agent's world (`(*(agent))->vf[+0x108](agent)`; node uses `*(src+0x190)+0x358`).
  `player_state.md` §2.3 has the field layout. Medium confidence on the kind/sign.

### 6.2 Recipe C — shooter-authoritative PvP

1. **Shooter's machine** (server thread): set `*(u8*)(A+0x4D9) = 1` on the real player's server
   agent `A` so the native hitscan path damages the clones (projectile damage may use a different
   friendly check — verify). Each tick, per clone: `h = *(int*)(hc+0x78) + *(float*)(hc+0x130)`
   (`hc = *(clone+0x6F0)`); if it dropped since last tick, send `{victimId, delta}` and restore it with
   `Health::SetHealth(hc, last, true)` (`0x1409D7A80`, hc vtable `+0x38`) so the clone mirrors the
   victim's reported health instead.
2. **Victim's machine** (server thread): on `{attackerId, delta}` → Recipe 6.1 damage event with
   target = own server agent `A`, source = the attacker's clone. Hit reaction, downed state, death,
   ragdoll and respawn UI then come from the game. Report `GetHealthState(A)` (`0x141D2FEF0`) and health
   back; others call `SetHealth`/`Agent::Kill` (`0x140D13CB0`) on that player's clone (player_state.md §2.2).
3. Fallback if the damage event misbehaves: `Health::SetHealth(*(A+0x6F0), cur - delta, false)`
   (no hit reaction) and `Agent::Kill(A)` at 0.

## 7. Staged plan

1. **Log only.** Sender: hook (log, call original) `0x140EC4E40`, `0x140EC4680`, `0x140EC5B90`,
   `0x140EC09F0` for the real player's `W`; print message ids/counts, `*(W+0x3E40)`, `*(W+0x3F64)`, and
   the description at `*(W+0x3FE0)+0x30` (instance/type GUID, part count, part type GUIDs). Shoot a
   gun, then a bow: which handlers fire? On the receiver, for each replica print `RW` vtable,
   `*(RW+0x3E40)`, `*(*(RW+0x3E88)+0x10)`, `*(RW+0x4E50)+0xB0` (instance GUID the clone's server sent —
   does the clone already carry the local player's weapon?).
2. **Weapon display** (Recipe A) with the sender's description; then watch draw/holster with the anim copy.
3. **Shot visuals** for guns (Recipe B).
4. **PvP damage** (Recipe C).
5. **Arrows** (§5), only if B's tracers are not enough.

## 8. Addresses and patterns (unique in both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| remote weapon comp ctor | `0x143BCAFB0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57 48 8D AC 24 E0 F9` |
| **remote OnWeaponState** `(RW, block)` | `0x143C92620` | `48 89 5C 24 20 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 4C` |
| **remote OnShots** `(RW, _, msg)` | `0x143C928E0` | `40 55 53 41 55 41 57 48 8D AC 24 B8 FE FF FF 48 81 EC 48 02 00 00 4C` |
| remote OnReloadState | `0x143C91720` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 7A 30` |
| remote aim target set / clear | `0x143C91940` / `0x143C917D0` | `40 53 48 83 EC 20 48 89 74 24 38 49` / `40 53 48 83 EC 50 48 8B 49 08` |
| FindOrCreateItem(registry, desc) | `0x1444270E0` | `40 57 48 83 EC 50 48 8B 41 50` |
| BuildItemDesc(desc, item) | `0x142030B00` | `48 89 5C 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F0 48 81 EC 10 01 00 00 48` |
| local weapon comp ctor | `0x144392DA0` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D AC 24 10 FC` |
| local send shots (slot 8) | `0x144444C80` | `40 55 56 41 56 48 83 EC 30 83 79 18` |
| server weapon comp ctor | `0x140DBB410` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D AC 24 70 F6` |
| server equip request | `0x140EC4E40` | `48 8B C4 55 48 8D 68 A1 48 81 EC A0 00 00 00 C7` |
| server reload request | `0x140EC4680` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 41 56 48 83 EC 40 48 8B F1` |
| **server launch-projectiles request** | `0x140EC09F0` | `48 89 54 24 10 48 89 4C 24 08 55 53 56 41 57 48 8D AC 24 F8` |
| **server shots request** | `0x140EC5B90` | `4C 89 44 24 18 48 89 4C 24 08 55 53 56 57 41 56 48` |
| server flush/broadcast shots | `0x140F1B790` | `40 53 48 83 EC 30 83 79 18 00 48 8B D9 0F 8E ? ? ? ? 48` |
| build shots message | `0x142A60440` | `41 80 B8 64 3F 00 00 00` |
| server weapon-state replication | `0x140F606E0` | `48 8B C4 55 48 8D A8 E8 FE FF FF 48 81 EC 10 02 00 00 48 8B` |
| server comp update (slot 6) | `0x140F593C0` | `48 89 7C 24 18 4C 89 74 24 20 41 57 48 83 EC 20 48 8B F9 48 89` |
| SetCurrentWeapon (stub, fragile) | `0x1428303F0` | `E9 ? ? ? ? E9 ? ? ? ? 03 CC 6E` |
| Loadout::Set | `0x1426A6E10` | `48 89 5C 24 20 55 41 54 41 57 48 83 EC 20 4C 8B 12` |
| ApplyShotHit (server hitscan damage) | `0x1409A5E60` | `4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 48` |
| AllocDamageEvent body | `0x140914700` | `48 89 5C 24 08 57 48 83 EC 20 83 79 18 00` |
| DamageEvent::Init | `0x14095C370` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 8B 02 48 8B D9 89 01 49` |
| server agent IsFriendly (vf `+0x260`) | `0x140D130A0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 75 35` |
| faction friendly | `0x141DABA10` | `48 83 EC 28 48 3B CA 75 07 B0` |
| Health::SetHealth | `0x1409D7A80` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 4C 8B 51` |
| Agent::Kill | `0x140D13CB0` | `40 53 48 83 EC 20 48 8B D9 45 33 C0 48 8B 89` |
| push shot visual (array push, no unique pattern; call by address after checking `0x143C928E0`) | `0x142A08730` | – |

Data: remote weapon vtable `0x146300510`, local `0x146504170`, server `0x1459E0B88`; description
vtables `0x1458DCEC0` / `0x1458DCEA8` / `0x1458DCE90`; null GUID `0x149A832E8`; empty handle
`*(0x14981EA78)`, `*(0x14981ED70)`; server agent vtable `0x145975C38`.

## 9. Risks / open points

1. **Back vs hand**: whether the replica puts the weapon in its hands (`RW+0x3E40`) by itself after
   Recipe A + anim vars is not proven. If it stays on the back: find who fills `+0x3E40` on the remote
   (candidates: loadout update vfunc `+0x08`, remote slots 15/47 `0x143B06A80`/`0x143B06AD0` →
   `0x1427EB530`).
2. The description's `+0x58`/`+0x68`/`+0x70` sub-objects are copied by value in `0x14445B690`
   (`0x14445ABF0`, `0x14269E420`); zero counts are assumed safe **[inferred]**.
3. Client items created from our descriptions are never freed (one per remote weapon instance; reuse
   the instance GUID to avoid growth).
4. `agent+0x4D9` may also enable other friendly interactions (melee, explosions, AI).
5. Recipe B is visual only and needs the weapon in hands on the replica.
6. Clone health is driven by the victim; the local restore in Recipe C step 1 races with the native
   downed/death logic on the clone — restore before it reaches 0, or make the clone immortal
   (`Script:VirtualAgentSetImmortalityStatus` → `0x14116F3D0`, not followed).

**First in-game test** = stage 1 (§7): log only, no behaviour change.
