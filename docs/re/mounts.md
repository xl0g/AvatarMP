# Mounts: ikran (banshee) and direhorse (static analysis)

Same build and conventions as `remote_player.md` / `spawn.md` (`afop.exe` SHA-256 `98588da2…`, image
base `0x140000000`). Every pattern in §8 has exactly one hit in the code sections of **both**
`afop.exe` and `afop_dump.exe` (`?` masks rel32 / RIP disp32). **[code]** = read in the decompiled or
disassembled code, **[inferred]** = deduced, not seen. Nothing here was run in game.

## 0. Summary

- **A mount is an ordinary NPC agent** (NPC config, spawn record, NPC anim-variable object 0x2B90),
  spawned on the **server** through `SpawnMgr::SpawnNPC` by the rider's *mounting component* and owned
  by it. Mount type index: **0 = flying (banshee/ikran), 1 = ground (direhorse)** = `*(u32*)(cfg+0x7A8)`
  of the NPC config **[code]**.
- **Every agent has a mounting component `MC = *(agent+0x278)`** (shared base class, vtable
  `0x145F6A050`, 0x1D8 B). For a player it lives inside the player component (`pc+0xB820`, server
  class vtable `0x14590E7A8`, ctor `0x140A29440`); for an NPC inside its NPC component (`+0x5760`).
  Link state, both sides **[code]**:

  | MC off | rider (player) | mount (NPC) |
  |---|---|---|
  | +0x08 | agent | agent |
  | +0x18/+0x20 | **partner GUID** = the mount | partner GUID = the rider |
  | +0x28 | cached partner handle (`+0x28` of it = agent) | same |
  | +0x30 | mount type of the ridden mount (−1 = none) | −1 |
  | +0x34 | **−1** | **its own mount type (0/1)** |

  `IsMounted(mc)` `0x1428F7CD0` = partner set && `+0x34 == −1`; `HasRider(mc)` `0x1428ECE40` = partner
  set && `+0x34 != −1` **[code]**.
- **Mount-up and dismount are server functions that only set this link state on both MCs**
  (`SetMountState` `0x140C06DC0`), which replicates to the clients through the MC's replicated block
  `*(MC+0x228)`; the client copies it into its own MC (`0x143E1C5B0`) **[code]**. A remote rider in
  real co-op is shown from its own replicated pose + anim variables, and the mount from its own
  replicated pose (`Blue.Mounts.Replication`) **[inferred]** — exactly the model AvatarMP already uses
  for the rider.
- **Rider animation is already covered**: the riding variables (`IsMounted`, `MountPitch`,
  `MountedAccelerationInput`, `RidingDismountType`, `MountJumpCharge`, `IsInMountUp`, `IsInDismount`,
  `RiderIsAiming`, `MountIsInAir`, `CanLandBanshee`, …) are records of the player variable object,
  i.e. inside the 504 records the `AnimationState` RPC already copies **[code: names in the binders
  `0x143E21710` (base) / `0x143E2xxxx` (player)]**. The rider sits in the air today because nothing
  shows the mount.
- **The mount's animation** reads its own NPC variable object (0x2B90, vtable `0x14633CB88`) with
  mount-specific records (`MountPhysicalVelocity`, `MountPhysicalAverageVelocity`, `IsMountSprinting`,
  `MountJumpHeight`, `MountLastLandingSpeed`, `RiderLookAtVector`, `RiderHipPosition`,
  `RiderKuruConnectionHPB`, `IsMountInCombat`, `FlyingState`, `MovementSpeed`, …) **[code: NPC binder
  `0x143E25ED0` strings]**. Same recipe as the rider: copy all records from the sender's local mount.
- **Look**: the banshee's pattern/decal/override come from the **owner's customization**, not from the
  mount: client reads `CC = *(owner+0x1F8)`, `CC+0x1E0` pattern GUID, `CC+0x1F0` decal GUID **[code]**;
  the server source is the owner's `S+0x70` map (entries `+0x30` override, `+0x50` pattern, `+0x70`
  decal) **[code]**. No inventory needed for those. Saddle/armor *gear* items are equipped into the
  **mount's own inventory** (`*(mount+0x210)`) by the rider MC's vfunc `+0x60` **[code]** — avoid.

## 1. Server: spawning a mount for an agent

### 1.1 `SpawnMountForAgent(mc, pos, heading, int* type, int* arrivalMountUpType, u8 flag)` `0x140C0B420` [code]

Used by `Script:BlueAgentMountSpawnForCinematicNode` (Execute `0x140E70BB0`) through the thunk
`0x140C0B3E0(mc, pos, heading, int* type, u8 flag)` which passes `arrivalMountUpType = −1`.

```
if (*(int*)(*(mc+8)+0x514) != 2) return;              // only for player agents
realmObj = realm==3 ? *(0x1498ADBC0) : *(0x1498ADBB8);
type 0: cfg = GetPlayerBansheeConfig(mc, realmObj)    // 0x1428DCB60: mc+0x1B8 if mc+0x1C8 (override, see §6.3),
                                                      //   else name from the settings (+0x2910 / DLC +0x5A8) in realmObj+0x98
type 1: cfg = *(*(agent+0x6A8)+0xB8)  or  by name (settings realmObj+0x290) via 0x141D4AFE0(realmObj+0x98, name)
SpawnPlayerMount(mc, cfg, heading, pos, 0, flag, arrivalMountUpType, {0,0,0,0});
```

### 1.2 `SpawnPlayerMount(mc, cfg, float heading, pos, u8, u8, int* arrivalType, float pos2[3]+u8)` `0x140AD5270` [code]

- `t = *(u32*)(cfg+0x7A8)`; slot `S_t = mc + 0x238 + t*0x50`: `+0x10` (= `mc+0x248+t*0x50`) handle of
  the mount's **spawn record** (virtual agent), `+0x30` (`mc+0x268+t*0x50`) running order id, `+0x38`
  GUID, `+0x48` "released" flag.
- If the slot already holds a live record: re-places it (`0x140F51220(*(mc+0x210), rec, pos, heading)`)
  and re-issues the approach order. Otherwise:
  `rec = SpawnNPC(*(mc+0x210) /*spawn manager*/, cfg, pos, heading, &reason 0, mc+0x1E0 /*callback*/,
  &createMode 3, &faction (t==0 ? 1 : 0), null, null, &0, null, &0)` (`0x140E56720`, spawn.md §3a) →
  `AssignOwnedMount(mc, rec)` → issue an AI order (`0x1411A4570(rec, order, 1, 0)`, functors
  `0x140A1B3E0/0x140A1B430/0x140A1B490`) whose completion calls `0x140B93C00` (§2.4), id stored in
  `S_t+0x30`.
- createMode 3 = the agent exists on return (spawn.md).

### 1.3 `AssignOwnedMount(mc, rec)` `0x140A8F810` [code]

`t = *(rec+0xB8)->+0x7A8`; releases the previous mount of that type (`0x140BD5D80(mc,&t)`), moves the
record under the rider's callback (`0x141271C70(mc+0x1E0, &recHandle)`), sets on the **mount's** MC
the owner: replicated `*(mountMC+0x228)+0x40` ← rider GUID (`0x140A4CC70`), `mountMC+0x358` ← rider
handle; stores `S_t+0x10` ← `rec+0x10`, `S_t+0x18..` ← GUID; `0x140C262B0(mc,&t)` (replicates the
owned-mount list, block `*(mc+0x230)`).

Record ↔ agent: `rec = AgentToRecord(agent)` `0x140D7A400` = `*(*(agent+0xAC0)+0x28)`;
`agent = *(*(rec+0x08)+0x28)`; `rec+0xB8` = NPC config **[code]**.

### 1.4 Other spawn entry points (for reference) [code]

- `TriggerBansheeCall(mc, pos, pos2opt)` `0x140C11830` (node `Script:BlueAgentMountTriggerBansheeCall`,
  Execute `0x140E71510`): the real "call your ikran" — computes a heading, `SpawnPlayerMount(mc, cfg,
  heading, pos, 1, 0, &-1, &pos2)`; the banshee flies in, and the catch/mount itself goes through the
  server MC update (`0x140B3D340`, not decompiled in detail) and `0x140B93C00`.
- `AssignGroundMount(mc, &agentHandle)` `0x140A983F0` (Execute `0x140E6F900`): needs
  `*(agent+0xB8)+0x7A8 == 1`, then `AssignOwnedMount`.
- `Release(ownerMC, mountAgent)` `0x140B93B90` (node ReleaseMountVirtualAgent, Execute `0x140E707A0`)
  → `0x140BD5D80(mc, &type)` (release slot) **[what release does to the NPC: not traced]**.
- Cancel the slot's order: `0x1411CE3C0(rec, orderId)`; `0x140B93C00` does
  `if (*(u32*)(mc+0x268+t*0x50)) { 0x1411CE3C0(rec, id); *(u32*)(mc+0x268+t*0x50) = 0; }` before
  mounting **[code]**.

## 2. Server: mount-up / dismount (the rider link)

### 2.1 `SetMountState(mc, const u64 guid[2], int* typeOrMinus1, int* mountUpType)` `0x140C06DC0` [code]

`mc+0x18/+0x20 = guid`; `mc+0x28` = null handle; `SetMountType(mc, type)` `0x14295DC80` (writes
`mc+0x30`, notifies); then replicated block `B = *(mc+0x228)` with the replicated-value pattern
(value V, dirty V−8, listener V−0x10, `0x14090A9B0`): `B+0x30/+0x38` guid, `B+0x90` type, `B+0xA8`
mountUpType.

### 2.2 `MountUp(riderAgent, mountAgent, int* mountUpType)` `0x140B7C270` [code]

```
riderMC = *(rider+0x278); mountMC = *(mount+0x278);
SetMountState(riderMC, mountGUID /* *(mount+0x28)+0x18 */, &mountMC->+0x34, mountUpType);
SetMountState(mountMC, riderGUID, &-1, mountUpType);
type 1 (ground): copies the mount's world matrix (mount+0x40..+0x7C) into *(*(rider+0x1A8)+0x50)+0x90..;
                 bookkeeping with AgentToRecord(mount) and riderMC+0x2F0; 0x1409AA170(*(rider+0x6F0), &5)
type 0 (flying): same matrix into *(*(rider+0x1A8)+0x48)+0x90..; riderMC+0x328 = 0;
                 if (*mountUpType == 0) 0x1409AA170(*(rider+0x6F0), &7)
0x14093D530(*(*(mount+0x690)+0x2890));                 // mount NPC side
if ground: riderMC+0x260+t*0x50 = *(mount+0x488); mount->vfunc[0x250](mount, *(rider+0x488))
0x141F705C0(*(mount+0x6C8), 0x24);
notifications: 0x14097AA10(world->+0xB0 thing, rider, &type, 1), 0x14098ACB0(…, 1)   // "mounted" events
```

`mountUpType` values seen: 0 (instant / teleport onto, used by `MountUpOnAgent`), 6 (remount by slot,
`0x140B7C210`), 1..5 (ikran catch variants from the order callback) **[code]**; names not recovered.

### 2.3 `MountUpOnAgent(riderMC, mountAgent)` `0x140B90850` [code]

What the client's "mount this agent" request ends in (message handlers `0x1412DB230`, `0x14133CFE0`:
`msg+0` rider, `msg+0x10` mount GUID): `AssignOwnedMount(riderMC, AgentToRecord(mount))`, then writes
`B+0xE0` mount position, `B+0x120`/`B+0x138` two floats from `0x142103A30(rider, mount, …)`, then
`MountUp(rider, mount, &0)`. **This is the one-call "assign + mount instantly" for an existing mount.**

### 2.4 Order completion `0x140B93C00(mc, &recHandle, int* type, u8, u8, int* arrivalType, float* pos)` [code]

Cancels the order, then for arrival types 1/2/4 writes `B+0xE0/+0x100` and `MountUp(…, arrivalType)`,
3/5/6 `MountUp` directly; −1 with the flag set plays a sequence instead (cinematic spawn).

### 2.5 Dismount [code]

- `Dismount(mc)` `0x140AD50B0` — works from either side's MC: finds rider and mount, ground: restores
  `riderMC+0x260+t*0x50`, `mount->vfunc[0x250]`; `ClearMount(rider, mount)` `0x140AD4F00` (both
  `SetMountState(…, null, −1, −1)`, pushes the mount position to its client side `0x14295D560`,
  heading `0x14295C460`, "dismounted" notifications); stores the mount position in `mountMC+0x330`.
  Called from the server MC vtable slots 8/9/10.
- `0x140B95060(rider)`: only clears the rider's state.

## 3. Client: what the link does there

- `MC_OnReplicated(clientMC, ?, B)` `0x143E1C5B0` [code]: if `B+0x28` dirty: `mc+0x18/+0x20 =
  B+0x30/+0x38`, `0x143E73C80` (only UI messages for the local player, `agent+0xCE9`), `SetMountType(mc,
  B+0x90)`; `B+0x48` dirty → `mc+0x2E8/+0x2F0` = owner GUID; `B+0x148` → `mc+0x100`; `B+0x68` → mount
  look refresh through the owner (`0x14292A5F0`, `0x143B181C0`); `B+0x228` → `mc+0x1D0`.
- Client getters: `*(agent+0x278)` (`0x143788670`), `IsMounted` / `HasRider` / `GetMountPartner(mc,
  &handle)` `0x1428DCCA0` (shared code: resolves `mc+0x18` through `agent->vfunc[0x108]` (world) and
  `0x1409FCAE0`, caches it at `mc+0x28`; returns a ref-counted handle, release with `0x143261190`).
  Node `BClient:MountingNode:IsPlayerMountedOnAgent` (`0x143A6E230`) compares `*(lp+0x278)+0x18`
  with the agent GUID **[code]**.
- No client function was found that moves a *remote* rider onto the saddle; the remote rider is placed
  by its replicated pose **[inferred: the remote-player extension has no riding controller, see
  remote_player.md §3]**. The rider's IK to the mount bones (`myBanshee*IKBone`, `AttachmentRider…`)
  presumably needs the client MC partner, i.e. the server link (§2) **[inferred]**.

## 4. Sender: reading the local player's mount (client thread)

```cpp
uintptr_t lp  = LocalPlayerAgent();                 // 0x1435A16B0()
uintptr_t mc  = *(uintptr_t*)(lp + 0x278);
bool mounted  = IsMounted(mc);                      // or: guid(mc+0x18) != 0 && *(int*)(mc+0x34) == -1
int  type     = *(int*)(mc + 0x30);                 // 0 banshee, 1 direhorse
uintptr_t h   = *(uintptr_t*)(mc + 0x28);           // cached partner handle (may be null until resolved)
uintptr_t mnt = h ? *(uintptr_t*)(h + 0x28) : 0;    // else: GetMountPartner(mc, &h) 0x1428DCCA0, then release h
// pose (entity): pos  mnt+0x94/+0x98/+0x9C, euler mnt+0xA0 (yaw) / +0xA4 / +0xA8 (radians, player.md)
// anim: in the per-agent anim hook 0x1437D1930, when *(self+0x18) == mnt:
//   vars = *(*(self+0x590)+0x08), check *(void**)vars == base+0x633CB88 (NPC var object, 0x2B90 B)
//   find its records like FindRecords() (same layout: +0x08 name, +0x18 handle, +0x1C value)
// look: CC = *(lp+0x1F8): pattern GUID CC+0x1E0/+0x1E8, decal GUID CC+0x1F0/+0x1F8 (§6)
```

Fields to replicate (one `MountState` message, 20 Hz like the pose; vars as changed records):
`mounted u8`, `type i32`, `pos float[3]`, `euler float[3]`, NPC var records (index, size, bytes),
`pattern guid[2]`, `decal guid[2]` (send the look on change only). The rider keeps sending its own
pose + 504 records as today; apply both with the same 100 ms delay so rider and mount stay together.

## 5. Receiver: showing a remote player's mount

### 5.1 Server thread (inside the `WorldOwner::Tick` hook), per clone

```cpp
uintptr_t mc = *(uintptr_t*)(clone + 0x278);        // server player MC, vtable base+0x590E7A8 (check)
// 0) checks: *(uintptr_t*)(mc+8) == clone; *(uintptr_t*)(mc+0x210) != 0 (spawn manager; compare with
//    the real player's MC; if null, the clone's MC was never bound -> set it to *(world+0x328)? untested)
// 1) spawn (no auto-mount on arrival):
int type = remoteType;                              // 0 or 1
SpawnMountForAgentThunk(mc, pos, heading, &type, 0);  // 0x140C0B3E0 -> 0x140C0B420(…, &-1, 0)
uintptr_t slot = mc + 0x238 + type * 0x50;
uintptr_t rh   = *(uintptr_t*)(slot + 0x10);         // record handle
uintptr_t rec  = rh ? *(uintptr_t*)(rh + 0x28) : 0;
uintptr_t mnt  = rec ? *(uintptr_t*)(*(uintptr_t*)(rec + 0x08) + 0x28) : 0;
uint32_t  ord  = *(uint32_t*)(slot + 0x30);
if (rec && ord) { CancelOrder(rec, ord); *(uint32_t*)(slot + 0x30) = 0; }   // 0x1411CE3C0
// 2a) full game mount-up (side effects: stats 0x1409AA170, mount events/quest listeners):
int up = 0; MountUp(clone, mnt, &up);               // 0x140B7C270
// 2b) or the bare link only (replicated state, nothing else):
//     SetMountState(mc, guidOf(mnt), (int*)(*(uintptr_t*)(mnt+0x278)+0x34), &up);
//     SetMountState(*(uintptr_t*)(mnt+0x278), guidOf(clone), &minus1, &up);   // 0x140C06DC0
// 3) every tick while mounted: move the MOUNT with its movement component like the puppets
//     (*(mnt+0x388) vfunc +0xC8, pos, yaw); consider not teleporting the rider (MountUp already
//     snaps the rider to the mount matrix; test which one fights)
// 4) dismount: Dismount(mc) 0x140AD50B0; keep the mount parked for reuse (SpawnMountForAgent again
//     re-places an existing live mount, §1.2) or release: 0x140BD5D80(mc, &type) (not traced).
```

A direhorse is the same with `type = 1` (config from `*(*(clone+0x6A8)+0xB8)` or the settings name).

**Puppet alternative (no link, Stage 1):** spawn the config with plain `SpawnNPC` (as the NPC puppets,
`createMode 3`) — config pointer from `GetPlayerBansheeConfig(mc, realmObj)` `0x1428DCB60` or by name
(`wildlife_banshee_mount`, `wildlife_banshee_friendly_mounted`, `wildlife_direhorse_friendly_mounted`
in `npc_configs.txt`; log `cfg+0x378` of what `0x1428DCB60` returns to get the real one). No owner →
no player look, wild AI may run (teleport/placement every frame anyway).

### 5.2 Client thread (per-agent anim hook `0x1437D1930`, pre)

- Identify the mount replica: GUID of the server mount (`*(mnt+0x28)+0x18`, server↔client GUIDs
  match as for the clones), or, once linked, the clone replica's client MC partner
  (`*(replica+0x278)+0x18/+0x20`).
- Place it: `Entity::SetPosition` (`0x142E02530`), and the full rotation with `Entity::SetRotation(ent,
  euler[3])` `0x142E023D0` (pitch/roll matter for the ikran), then the anim matrix sync as
  `CallPlaceEntity` does.
- Animate it: copy the received NPC var records into `*(*(self+0x590)+0x08)` (vtable `0x14633CB88`).
  `ClientNPCController::Update` (`0x143AEA670`) writes `MovementSpeed/Direction/…` every frame before
  the anim update, our pre-hook writes after it **[inferred order, as for the rider]**.
- Rider replica: unchanged (pose + 504 records). If the game attaches it to the saddle after the link,
  stop placing it while mounted.

## 6. Look without inventory

### 6.1 Where the banshee look comes from (client) [code]

`BClient::MountingNode:GetUserBansheeVisualSettings` (Execute `0x143A6DCC0`): `owner =
GetMountOwner(mountMC)` (`0x1428E1440`: vfunc `+0x80`, 0 for kind 2), `CC = *(owner+0x1F8)`
(`0x141D1C4D0`); pattern = `0x1441E2570(owner)` (override object, `+0x88/+0x90` GUID) else
`0x14378F5D0(CC)` (= item-type DB lookup of `CC+0x1E0/+0x1E8`) else `0x14377C1C0(CC)`
(`*(CC+0x250)+0x50`, default); decal = `0x1441E2540` / `0x14378F560(CC)` (`CC+0x1F0/+0x1F8`) /
`0x14377C0C0`. The item-type DB is `*(realmObj+0x218)` (hash map `+0x48` entries 0x18 B, `+0x50`
count, `+0x54` buckets), the same DB as `item_catalog.md`.

So the mount takes the pattern/decal of its **owner** — the clone after `AssignOwnedMount`.

### 6.2 Server source: owner `S = *(agent+0x1F8)`, block `*(S+0x70)` [code]

Map `M = *(S+0x70)+0x20`: `M+0x10` array of `{u32 key; …; entry* +0x08}` (stride 0x10), `M+0x18`
count. Find-or-insert `0x140D022F0(M, &key, 1)` (call at `0x140D0B1F2` inside `0x140D0B120`).
Entry: **`+0x30` BansheeOverride GUID** (dirty `+0x28`, listener `+0x20`), **`+0x50` BansheePattern**
(dirty `+0x48`), **`+0x70` BansheeDecal** (dirty `+0x68`). Request handlers (do not call: they check the
unlock lists `*(S+0xF8)+0x1D0/+0x1F0/+0x210` and write the profile `0x141145440(P, &kind 3/1/2,
&key, guid)`): override `0x140D0B5A0`, pattern `0x140D0B120`, decal `0x140D0A7D0`. Key = request
`+0x50` byte (meaning not recovered: banshee part MountsHead/Body/Tail or slot, read the real player's
map in game). `0x140D161B0` (load from profile) resets entries whose GUID is not unlocked.

### 6.3 Recipes (in order of preference)

1. **Server, clone's S+0x70** (replicates to every client, no profile write): for each key, `e =
   0x140D022F0(M, &key, 1)`; then for pattern `if (e+0x50 != g) { e+0x50 = g; *(u8*)(e+0x48) = 1;
   if (*(e+0x40)) 0x14090A9B0(); }`, same for `+0x70` (decal) and `+0x30` (override). No unlock check
   on this path **[code]**; whether the client accepts a pattern the local profile does not own is
   **not verified** (the client code above only does a DB lookup).
2. **Client only**: write the clone replica's `CC = *(replica+0x1F8)`: `+0x1E0/+0x1E8` pattern,
   `+0x1F0/+0x1F8` decal, before the mount replica is created / then force a refresh **[inferred:
   who copies S+0x70 into CC+0x1E0 was not traced; may be overwritten on the next replication]**.
3. `Script:BlueOverridePlayerMountBanshee` (Execute `0x140E70360` → `0x140BFD450(mc, struct)`) fills
   `mc+0x108..` (10 engine strings: body/head/tail graph objects…) and the `mc+0x1B8/+0x1C8` config
   override used by `0x1428DCB60` — a quest feature to force a specific banshee; a fallback for a
   per-player *species/config*, not for paint.

Saddle/armor gear: equipping a kind-4 / pouch-10 item on a player calls server MC vfunc `+0x60`
`0x140B7C140(mc, item, equip)`, which equips it into the **mount's** inventory `*(mount+0x210)`
(`0x1428AB9C0`, `0x140B8DF50`, `0x140A89EF0`) **[code]**. That is the mount NPC's own inventory, not
the shared character data, but it needs item entries — leave for later; the default gear comes with
the clone's (shared) loadout anyway.

## 7. Staged plan

1. **Read-only probe (sender side).** In the client anim hook, log once a second for the local
   player: `mc = *(lp+0x278)`, `mc+0x18/+0x20`, `+0x30`, `+0x34`, `IsMounted`, the mount agent, its
   pos/euler, and `*(*(self+0x590)+0x08)` vtable for the mount agent (expect `base+0x633CB88`). Ride
   an ikran, then a direhorse: expect type 0 / 1. Also log `CC+0x1E0/+0x1F0` and the server-side
   real player's `S+0x70` map (keys, three GUIDs each) and `*(realMC+0x210)`.
2. **Puppet mount (no link).** Server: on F-key, `SpawnMountForAgentThunk(cloneMC, clonePos+3m,
   heading, &0, 0)`, cancel the order, log `rec`, `mnt`, `*(mnt+0x514)` (expect 1),
   `*(cfg+0x378)` name, `*(*(mnt+0x278)+0x34)` (expect 0), owner `*(*(mnt+0x278)+0x358)`. Look at it in
   game: a banshee with the local player's paint should stand there (owner = clone, which shares the
   save). Then teleport it every tick and place it every frame from the network pose.
3. **Animate the mount**: send/apply the NPC var records (§4/§5.2).
4. **Link**: `MountUp(clone, mnt, &0)` (or the bare `SetMountState` pair). Check on the client: clone
   replica `*(replica+0x278)+0x18` = mount GUID, rider IK on the saddle, and whether the rider replica
   still needs our placement.
5. **Look**: write the remote player's pattern/decal into the clone's `S+0x70` (§6.3-1).
6. **Direhorse**: same with type 1; then dismount (`Dismount(mc)`) and mount reuse.

## 8. Addresses and patterns (unique in both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `SpawnMountForAgent(mc, pos, heading, int* type, int* arrival, u8)` | `0x140C0B420` | `48 89 5C 24 18 48 89 6C 24 20 56 48 83 EC 60 48 8B 41` |
| thunk, arrival = −1 `(mc, pos, heading, int* type, u8)` | `0x140C0B3E0` | `48 83 EC 48 41 8B 01 4C 8D 4C` |
| `SpawnPlayerMount(mc, cfg, heading, pos, u8, u8, int*, float*)` | `0x140AD5270` | `48 8B C4 48 89 58 08 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 48 8D 68 88` |
| `AssignOwnedMount(mc, rec)` | `0x140A8F810` | `40 53 55 41 56 48 83 EC 40 4C 8B F2` |
| `MountUp(rider, mount, int* upType)` | `0x140B7C270` | `40 53 55 56 57 41 56 41 57 48 83 EC 58 41` |
| `MountUpOnAgent(riderMC, mount)` | `0x140B90850` | `48 89 5C 24 08 57 48 83 EC 50 48 8B F9 48 8B DA 48 8B CA E8 ? ? ? ? 48` |
| order-completion mount-up | `0x140B93C00` | `40 53 55 57 41 54 41 57 48 83 EC 40` |
| `Dismount(mc)` | `0x140AD50B0` | `48 89 5C 24 18 48 89 74 24 20 41 56 48 83 EC 30 48 8B` |
| `ClearMount(rider, mount)` | `0x140AD4F00` | `48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 30 33 FF` |
| `SetMountState(mc, guid*, int*, int*)` | `0x140C06DC0` | `48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B 02 48 8B` |
| release slot `(mc, int* type)` | `0x140BD5D80` | `40 56 57 41 56 48 83 EC 30 48 8B F9 4C` |
| ReleaseMountVirtualAgent Execute (calls `0x140B93B90`, which is not unique) | `0x140E707A0` | `48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 20 48 8B F2 48 8B E9 48 8B CE 33 D2 E8 ? ? ? ? 48` |
| `TriggerBansheeCall(mc, pos, pos2)` | `0x140C11830` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 50 48 8B EA 49` |
| `GetPlayerBansheeConfig(mc, realmObj)` | `0x1428DCB60` | `40 53 48 83 EC 20 80 B9 C8 01 00 00 00 48 8B DA` |
| `IsMounted(mc)` | `0x1428F7CD0` | `48 8B 41 18 48 39 05 ? ? ? ? 75 0D 48 8B 41 20 48 39 05 ? ? ? ? 74 09 83 79 34 FF 75` |
| `HasRider(mc)` | `0x1428ECE40` | same, ending `… 83 79 34 FF 74` |
| `GetMountPartner(mc, &handle)` (protection stub) | `0x1428DCCA0` | `E9 ? ? ? ? 23 B9 05 57 BB` |
| `AgentToRecord(agent)` (`*(*(a+0xAC0)+0x28)`) | `0x140D7A400` | `48 8B 81 C0 0A 00 00 48 85 C0 74 09 48 8B 40 28 48 85 C0 75 02 33 C0 C3` |
| `CancelOrder(rec, id)` | `0x1411CE3C0` | `85 D2 74 28 4C 8B 41 20 4D 85` |
| server player MC ctor `(mc, agent)` | `0x140A29440` | `40 53 55 57 41 56 48 83 EC 38 48 8B FA` |
| shared MC base ctor (stub) | `0x142855380` | `E9 ? ? ? ? FD 19 DE 2A 69` |
| client `MC_OnReplicated(mc, ?, block)` | `0x143E1C5B0` | `40 55 41 56 48 83 EC 38 41 80` |
| banshee decal request handler | `0x140D0A7D0` | `40 53 55 57 48 83 EC 30 48 8B 42` |
| banshee pattern request handler (holds the `0x140D022F0` call at `+0xD2`) | `0x140D0B120` | `48 89 5C 24 20 55 56 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B F2 44 8B 05 ? ? ? ? 48 8B E9 4A 8B 1C C0 B8 EC 0E 00 00 80 3C 18 00 75 05 E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8D 56 30 B8 E0 03 00 00 80 3C 18 03 48 0F 44 0D ? ? ? ? 48 8B 89 18 02 00 00 E8 ? ? ? ? 48 85 C0 0F 84 ? ? ? ? 48 8B 85 F8 00 00 00 0F B6 5E 50 4C 89 74 24 40 45 33 F6 89 5C 24 48 41 8B D6 44 8B 80 F8` (the short form also matches the override handler `0x140D0B5A0`) |
| `Entity::SetRotation(ent, euler[3])` (stub) | `0x142E023D0` | `E9 ? ? ? ? 7D 4D A7 FD 46` |

Data: shared MC vtable `0x145F6A050`; server player MC vtable `0x14590E7A8`; NPC var object vtable
`0x14633CB88`; player var object `0x14633D270`. Simple accessors (no pattern needed):
`*(agent+0x1A8)` = `0x140CEF630`, `*(agent+0x210)` inventory = `0x140CEF6E0`, `*(agent+0x488)` =
`0x141D1B310`, client `*(agent+0x278)` = `0x143788670`, `*(agent+0x1F8)` = `0x141D1C4D0`.

Script nodes (Execute, slot 12): SpawnForCinematic `0x140E70BB0`, AssignGroundMount `0x140E6F900`,
TriggerBansheeCall `0x140E71510`, ReleaseMountVirtualAgent `0x140E707A0`, OverridePlayerMountBanshee
`0x140E70360`, ResetPlayerMountBanshee `0x140E70850`, FlyAndTalkCompanionMountUp `0x140E80220`
(NPC rider: `0x1412BB130(npc, virtualAgent, seat, 1, 0, nullGuid)`), MountStatusListener `0x140E8D9B0`;
shared GetMountPartner `0x142230070`, GetMountOwner `0x14222FF60`, GetCurrentMountType `0x14222FEA0`,
GetMountCustomizationState `0x1422307E0`; BT HasRider `0x1413D8A00`, GetMountOwner `0x1413D4B00`;
client IsPlayerMountedOnAgent `0x143A6E230`, GetColorPattern `0x143A6D600`,
GetUserBansheeVisualSettings `0x143A6DCC0`.

## 9. Risks

1. **Side effects of `MountUp` on a player agent**: `0x1409AA170(*(rider+0x6F0), …)` (stat/progress
   counters, not traced — could reach the shared save through the clone) and the mounted
   notifications (`0x14097AA10`, `0x14098ACB0`) that quest scripts / `PlayerOnFlyingMount` conditions
   listen to. Use the bare `SetMountState` pair if anything odd happens.
2. **The clone's MC may not be fully initialised** (`mc+0x210` spawn manager, `mc+0x1E0` callback):
   check against the real player's before spawning.
3. **Mount AI**: the spawned NPC runs a wildlife behaviour (and the approach order until cancelled);
   per-tick server teleport + per-frame client placement should dominate, as for the puppets.
4. **Teleporting a mounted rider** through the player movement component may fight the mounted
   state (teleport kinds 1/4 "re-attach the mount", world.md). Prefer moving the mount.
5. **One mount per type per clone** (slot index = type); spawning again re-places the existing one.
6. **Look**: the pattern/decal on another client are only a DB lookup there, but the unlock lists and
   profile are not involved on our path; unverified that the visual refreshes after the first build.
