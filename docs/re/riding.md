# Riding: what makes a remote player ride on a client (static analysis)

Same build and conventions as `mounts.md` / `remote_player.md` (`afop.exe` SHA-256 `98588da2…`, image
base `0x140000000`). Every pattern in §7 has exactly one hit in the code sections of **both**
`afop.exe` and `afop_dump.exe` (`?` masks rel32). **[code]** = read in decompiled/disassembled code,
**[inferred]** = deduced, not seen. Nothing here was run in game.

## 0. Summary (diagnosis)

- The riding animation, the rider being snapped onto the saddle **and the mount replica being moved**
  are all done on a viewing client by a **controller context** of the remote player's client
  controller, the *remote riding context* (`Blue.Controller.RidingContextRemote`) **[code]**. The 504
  player animation variables are not what is missing: nothing on the remote side overwrites
  `IsMounted` (+0x1E4) or `MountedStateMode` (+0x1154) (§2), but no context switch happens, so the
  rider stays in the on-foot context and plays idle.
- The remote riding context is entered when, on the client, **both** hold **[code: transition
  `0x1440EA570`]**:
  1. the rider's client mounting component says *mounted on a ground mount*:
     `IsMounted(*(R+0x278))` (partner GUID +0x18/+0x20 set, +0x34 == −1) and `+0x30 == 1`
     (flying: `+0x30 == 0`);
  2. the rider's character-state sub-state is active: `*(u8*)(*(cs+0x50)+4) != 0` (ground) /
     `*(u8*)(*(cs+0x48)+4) != 0` (flying), `cs = *(R+0x1A8)`.
- Condition 2 is driven **every frame** by the remote pose interpolator (`RemotePose::Update`
  `0x143CB5190`) from the replicated movement snapshots: snapshot mode 1 (on foot) →
  `0x143CF7A80` writes `+4 = 0` on both sub-states; mode 2 (ground riding) → `0x143CFA790`
  interpolates the riding data into `*(cs+0x50)` (mount matrix at +0x90, …) and writes `+4 = 1`
  **[code]**. Our clone is on foot on the server, so its snapshots are always mode 1 and the flag is
  cleared every frame — **the remote riding context can never enter, whatever we copy into the vars or
  link on the server**.
- Once entered, the context (Update `0x1440E2760`) every frame: resolves the partner mount through the
  client MC, **sets the mount replica's transform to `*(cs+0x50)+0x90` (a 4×4 matrix)** with
  `CharState::SetTransform` + `Entity::SetTransform` `0x142E07500`, and **snaps the rider's
  CharState transform onto a mount bone** (`AttachRiderToMount` `0x143CFDF00`) **[code]**.
- Q2 (bare link made the mount vanish): the link puts the mount under the control of its rider's
  context, which moves it to `rs+0x90`; that matrix was never written for the clone (the bare
  `SetMountState` pair does not write it; only `MountUp` copies the mount matrix there once), i.e. a
  zero matrix **[inferred: which side moved it in that test was not observed; the riding-context
  path is the one in code that writes the mount transform from that matrix]**. With a player rider
  the NPC mount replica's own client controller also switches to the "ridden" path
  (`0x143AEABF0`, taken when `HasRider`) **[code]**, so it stops behaving as a free puppet.
- Q3 (clone's own `SpawnMountForAgent` mount at 0,0,0, GUID 0): see §5. Short version: the agent
  read right after the call is not in the world yet (entity GUID 0); and the clone's MC uses its own
  spawn manager `*(mc+0x210)`, which may not be the one that streams agents in. Don't use it.
- **Recommended**: keep the NPC puppet mount (it works), do **no server link**, and on each viewing
  client set the two client-side conditions plus `rs+0x90` for the clone replica every frame right
  after `RemotePose::Update` (§6). The game's own remote riding context then animates/attaches the
  rider and moves the mount.

## 1. The remote player's client controller and its contexts [code]

- `*(agent+0x388)` on the client is the character controller. Remote players get class **A**
  (0x5A8 B, vtable `0x1463401A0`, ctor `0x143D3D400`, built by `0x14372F8E0` from the remote-player
  create `0x143708460`); the local player gets class **B** (vtable `0x146340500`, ctor `0x143D3D480`,
  from `0x14372DF40`). `this+0x18` = agent, `this+0x590` = anim variable set (`+0x10` player vars).
- Active context: `*(ctrl+0x1C0)`; its vfunc `+0x10` returns the context type: **2** default (on
  foot), **7** flying mount, **8** ground riding (`0x14239B360` and the transitions below test these
  values).
- Contexts are created by class A vtable slot 13 `0x143E35B40` (remote): `ctrl+0x80` = remote
  riding (0x190 B, ctor `0x144033140`, vtable `0x146438CA8`), `ctrl+0x78` = remote flying (0x4A8 B,
  ctor `0x144031740`, vtable `0x146437A58`), plus others; and **transition objects** appended to the
  list at `ctrl+0x30` (`0x1439E0F00`). Local (class B slot 13 `0x143E36110`): local riding ctor
  `0x144032BA0` (vtable `0x146438B90`).
- Transition object vtable: slot 1 = target context type, slot 3 = "allowed from type", slot 4 =
  condition (returns the target type or `0x31` = no change):

| Transition vtable | Target | Condition (slot 4) | Allowed from (slot 3) |
|---|---|---|---|
| `0x1463404D0` (remote) | 8 riding | `0x1440EA570`: `GetCurrentMountType(R)==1 && *(*(cs+0x50)+4)` | 7 or 2 (`0x1440723D0`) |
| `0x1463403E0` (remote) | 7 flying | `0x1440E9F80`: `GetCurrentMountType(R)==0 && *(*(cs+0x48)+4)` | 8 or 2 (`0x144072190`) |
| `0x14633FF60` (local) | 8 riding | `0x1440EA5B0` (local MC + state checks) | – |

  `GetCurrentMountType(&out, agent)` = `0x142405600` (stub → `0x14E82CCB0`): `IsMounted(mc) ?
  mc+0x30 : −1`. Who iterates the transition list each frame was not traced **[inferred: the
  controller's per-frame update]**.

### Remote riding context (vtable `0x146438CA8`) [code]

Layout: `+0x10`/`+0x40` agent, `+0x48` controller, `+0x50` rider char-state object, `+0x70` =
`*(*(agent+0x1A8)+0x50)` (= `rs`, set in the ctor), `+0x178` cached partner handle.

- Enter, slot 11 `0x1440F7340`: loads settings (`ctrl` vfunc +0x68/+0x78, `rs+0x140`), resolves
  the partner mount through the client MC and copies **the mount's world matrix** (`mount+0x40..+0x7F`)
  into `rs+0x90..+0xCF` (the rider's if no mount).
- Update, slot 16 `0x1440E2760`: `GetMountPartner(*(R+0x278))`; if not mounted / no partner →
  dismount handling, returns 1 (leave). Else, if the mount is in the world and alive:
  `CharState::SetTransform(*(*(mount+0x1A8)+0x28)…, rs+0x90)` and `Entity::SetTransform(mount,
  rs+0x90)` `0x142E07500` (**the mount replica follows `rs+0x90`**), then rider placement helpers
  `0x144137230(ctx, mount+0x94)`, `0x144140200(ctx, mount)`, `0x144146F50(ctx, mount)`; finally,
  unless a blend is running, `AttachRiderToMount(R, boneIdx)` `0x143CFDF00` with `boneIdx =
  0x143C72C60(mount)` cached at `ctx+0x38`: sets the **rider's** CharState transform to that mount
  bone's matrix (mount world matrix if idx < 0).
- Exit, slot 20 `0x1440EE280`: clears player vars `IsInMountUp` (+0xEBC) and `IsInDismount` (+0xE9C).
- Remote flying context update `0x1440DE710` does the same kind of mount `SetTransform` from its
  state (`cs+0x48`).

## 2. Who writes the riding variables of the player var object [code]

Player var object = `*(*(ctrl+0x590)+0x10)` (vtable `0x14633D270`). Value offsets (record +0x1C;
for names registered with `0x143299560` the record starts 8 bytes before the name):

| Var | Value | | Var | Value |
|---|---|---|---|---|
| MotionTypeMode | +0x4C | | ControllerContextIndex | +0x15C |
| FlyingStateMode | +0x74 | | IsMounted | +0x1E4 |
| MountedStateMode | +0x1154 | | MountedAccelerationInput / MountPitch | +0xA14 / +0xA94 |
| IsInDismount / IsInMountUp | +0xE9C / +0xEBC | | RiderIsAiming | +0xEDC |
| MountIsInAir | +0x2F04 | | MountIKValuesAreValid | +0x2E6C |
| RidingMountUpType | +0x472C | | RidingDismountType | +0xAF4 |

- **Local player**: per-frame writer `0x14427D160` (local extension) writes `MountedStateMode =
  0x14239B360(agent)`: 0 unless `IsMounted(mc)`; type 1 and active context type 8 → 2; type 0 and
  context type 7 (plus anim-state checks) → 1. So even the local value depends on the controller
  context.
- `IsMounted` +0x1E4: no per-frame writer for player vars (the direct writers at `0x1440ECFA4`,
  `0x1440ED1B6`, `0x1440F5B4B` write the **NPC** var object `*(A+0x18)`, NPC riders). Otherwise only
  the setter callback `0x143D20F20` (generic SetVariable) and the copy functions `0x143D37E35`,
  `0x143DA584F`.
- **Remote player (class A)**: per-frame writers `0x143E8FBB0` (slot 15 tail; +0x1104, +0x216C,
  +0x218C/+0x2190, +0x21B4/+0x21B8, +0x137C, +0x1A4, +0x3B3C, +0x279C, +0x27BC, +0x10C..+0x114) and
  `0x143E772B0` (slot 51: **`MotionTypeMode` +0x4C = (ctrl+0x4B4 ≥ const)**). None touches IsMounted /
  MountedStateMode. Watch +0x4C: our copied value is overwritten each frame (meaning of the value not
  recovered).

So: copying the vars is fine and stays; the missing state is the controller context (§1), the client
MC link and the char-state sub-state flag.

## 3. Remote pose interpolation (why the flag is always 0 for our clone) [code]

`RemotePose` object = `*(ctrl+0x5A0)` (0x20 B, ctor `0x143BCA490`, `*(obj)` = agent), updated by
class A slot 10 `0x143E56930` → `RemotePose::Update` `0x143CB5190`: takes the two replicated
snapshots around the render time (`*(obj+8)` → prev `[0]`, next `[1]`, t at `+0x10`); if both have
the same mode (`*(int*)snap`), data at `snap+0x20`:

| Mode | Apply | Effect on `cs+0x48/+0x50` |
|---|---|---|
| 1 | `0x143CF7A80` on foot | `*(cs+0x48)+4 = 0`, `*(cs+0x50)+4 = 0` |
| 2 | `0x143CFA790` ground riding | interpolates mount matrix etc. into `*(cs+0x50)` (+0x80.., +0x90..), `+4 = 1`, `rs+0x140` |
| 3 | `0x143CF9A30` | (flying, not read) |
| 4 | `0x143CF5990` | (not read) |

then always `0x143CF77F0`, `0x143CFBE20`. The snapshots come from the server's player movement
state; the clone's server agent is on foot, so mode is always 1.

## 4. Server side (for reference)

`MountUp` `0x140B7C270` **[code]**: `SetMountState` on both MCs, copies the mount world matrix into
the rider's `*(cs+0x50)+0x90..` (ground) / `*(cs+0x48)+0x90..` (flying) on the **server**, stat
counter `0x1409AA170(*(rider+0x6F0), &5 / &7)` (only stats: `+0x7C + id*0x10`), mount events. It
does **not** put the server movement into riding mode, so the snapshots stay on-foot and nothing of
§1 happens on clients. Making the real path work would need the server player movement of the
clone in riding mode (not traced, not recommended now).

## 5. Q3: the clone's own `SpawnMountForAgent` mount

`SpawnPlayerMount` `0x140AD5270` **[code]**:
- position check `0x142A7E330(pos)` first (returns without spawning if it fails);
- slot `S = mc+0x238+t*0x50`: if `S+0x10` holds a handle whose record GUID (`h+0x18`) is still known
  to `*(mc+0x210)` (`0x140EBE9B0`), the **existing** record is re-placed (`0x140F51220`) and given a
  new approach order instead of spawning; with the clone sharing the save, check what the slot holds
  before the call;
- else `SpawnNPC(*(mc+0x210), cfg, pos, heading, &reason 0, mc+0x1E0, &createMode 3, &faction (t==0 ? 1
  : 0), …)` then `AssignOwnedMount`.
- createMode 3 builds the agent at once (`record+0x08`), but its entity id (`*(agent+0x28)+0x18`) and
  world insertion come later from the spawn manager **[inferred from GUID 0 / 0,0,0]**. Reading the
  agent and calling `MountUp` in the same tick links GUID 0 (= not mounted: the ikran with the local
  player flew off with its AI order). For the clone it never materialised and teleports through
  `*(mount+0x388)` had no effect → the agent is not in a ticking world: the clone's `mc+0x210` is not
  the world's spawn manager the puppets use **[inferred: compare `*(cloneMC+0x210)` with
  `CurrentSpawnManager()` and with `*(realPlayerMC+0x210)` in game]**.
- Correct read: `h = *(S+0x10)`, `rec = *(h+0x28)`, `agent = *(*(rec+0x08)+0x28)`; wait until
  `*(*(agent+0x28)+0x18) != 0` (several ticks) before linking. Not needed for the recommended recipe.

## 6. Recommended recipe (client-side, no server link)

Server: unchanged — clone on foot (pose + 504 vars), NPC puppet mount spawned with the world's spawn
manager (`SpawnNpcAt`, `wildlife_direhorse_friendly_mounted` / banshee config), **no `SetMountState`,
no `MountUp`** (the server link replicates an MC state we set ourselves on the client anyway and
switches the mount replica to "ridden"). Keep teleporting the server puppet from afar as now.

Client (game thread). `R` = clone replica, `M` = its mount replica (found by GUID as today), `t` = 1
ground / 0 flying, `cs = *(R+0x1A8)`, `rs = *(cs + (t ? 0x50 : 0x48))`, `mcR = *(R+0x278)`.

**Mount event** (once, when the remote player mounts and `M` exists):
```cpp
// mimic MC_OnReplicated 0x143E1C5B0 on the rider's client MC
*(u64*)(mcR+0x18) = mountGuid[0]; *(u64*)(mcR+0x20) = mountGuid[1];   // *(*(M+0x28)+0x18/+0x20)
// mcR+0x28 = cached partner handle: leave it if it equals the global null handle *(0x14981EA78);
//   otherwise do what the game does: inc ref of the new (null) handle, store, release old (0x143261190)
int type = t; SetMountType(mcR, &type);                                // 0x14295DC80, writes +0x30
// +0x34 stays -1 (player). Do NOT touch M's MC (HasRider switches its NPC controller, §0).
```
**Every frame**: post-hook `ctrl` slot 10 `0x143E56930` (or `RemotePose::Update` `0x143CB5190`,
`*(this)` = agent) for clone replicas that are mounted — i.e. *after* the on-foot apply cleared the
flag:
```cpp
*(u8*)(rs+4) = 1;
memcpy((void*)(rs+0x90), mountMatrix, 0x40);   // sender's mount entity matrix (mount+0x40..+0x7F),
                                               // 3 rotation rows (w=0) + translation row (w=1)
```
- Keep placing `M` as now (the context writes the same matrix); keep copying `M`'s NPC vars.
- Rider: keep copying the 504 vars; **stop the CharState/anim-matrix sync of `CallPlaceEntity` for `R`
  while mounted** (the context snaps the rider's CharState transform to the saddle bone every frame);
  keep `Entity::SetPosition/SetHeading` at the network position (or skip, test both).
- Send the mount matrix (64 B) instead of pos+euler, or build it from them.

**Dismount event**: stop writing `rs`; `*(u64*)(mcR+0x18)=*(u64*)(mcR+0x20)=0; int none=-1;
SetMountType(mcR,&none);` — the context's Update returns 1 (leave), the on-foot apply clears `rs+4`.

Ikran: the same with `t = 0`, `rs = *(cs+0x48)`, remote flying context (`0x146437A58`, update
`0x1440DE710`).

Risks: (1) the order of the transition evaluation vs. slot 10 inside the frame was not traced (the
flag we set survives until the next slot-10 call either way); (2) `0x143CFA790` also writes mount
velocities/`rs+0x140` that we skip — the context may want them (check the local `rs` while riding,
§8); (3) how the context switches the graph (ControllerContextIndex +0x15C? anim command on enter?)
was not traced; our var copy carries the sender's ControllerContextIndex anyway; (4) `MotionTypeMode`
+0x4C is overwritten per frame on remote players (§2).

## 7. Addresses and patterns (unique in both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| remote ctrl slot 10 (calls RemotePose::Update; post-hook here) | `0x143E56930` | `48 89 5C 24 08 57 48 83 EC 20 48 8B F9 E8 ? ? ? ? 48 8B 9F 78` |
| `RemotePose::Update(obj)` | `0x143CB5190` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 48 8B 49 08 E8 ? ? ? ? 45 33` |
| on-foot snapshot apply (clears `+4`) | `0x143CF7A80` | `48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 E8 ? ? ? ? 81 EC D8 01 00 00 0F 29 70 A8 48` |
| riding snapshot apply (sets `+4`) | `0x143CFA790` | `48 8B C4 F3 0F 11 58 20 4C 89 40 18 48 89 50 10 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8` + 0x80 more bytes (see scratch; a twin exists) |
| RemotePose ctor | `0x143BCA490` | `48 8B C4 55 57 48 8D 68 B8 48 81 EC 38 01 00 00 48 89 58 08 48 8B` |
| remote ctrl ctor (class A) | `0x143D3D400` | `48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 48 8D 05 84 2D` |
| remote ctrl slot 13 (creates contexts) | `0x143E35B40` | `48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B FA 48 8B` |
| remote ctrl slot 15 (per frame, → `0x143E8FBB0`) | `0x143E417C0` | `40 53 57 41 56 48 83 EC 20 48 8B 01 4C 8B` |
| remote player var writer | `0x143E8FBB0` | `48 8B C4 48 89 58 18 48 89 70 20 55 57 41 56 48 8D 68 98 48` |
| remote MotionTypeMode writer (slot 51) | `0x143E772B0` | `40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 48 8B 83 90 05 00` |
| remote riding transition condition | `0x1440EA570` | `40 53 48 83 EC 20 48 8B 51 10 48 8B D9 48 8D 4C 24 30 E8 ? ? ? ? 83 38 01` |
| remote flying transition condition | `0x1440E9F80` | `40 53 48 83 EC 20 48 8B 51 10 48 8B D9 48 8D 4C 24 30 E8 ? ? ? ? 83 38 00` |
| remote riding ctx ctor | `0x144033140` | `48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 48 8D 4F 40 48 8B D3 E8 ? ? ? ? 48 8D 05` |
| remote riding ctx Enter (slot 11) | `0x1440F7340` | `48 89 5C 24 10 57 48 83 EC 20 48 8B F9 48 8B 49 48 48` |
| remote riding ctx Update (slot 16) | `0x1440E2760` | `48 8B C4 53 48 83 EC 60 48 89 70 18 48 89` |
| remote riding ctx Exit (slot 20) | `0x1440EE280` | `40 53 48 83 EC 20 48 8B D9 48 83 C1 78 E8 ? ? ? ? 0F B6` |
| remote flying ctx ctor / Update | `0x144031740` / `0x1440DE710` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 48 8D 8F 80` / `48 8B C4 55 53 48 8D A8 B8 FE FF FF 48 81 EC 38 02 00 00 48 89 70 E8 ? ? ? ? 8B` |
| `AttachRiderToMount(rider, boneIdx)` | `0x143CFDF00` | 0xB0-byte pattern (twin exists), call by address after a short check |
| `Entity::SetTransform(ent, float m[16])` | `0x142E07500` | `48 89 5C 24 08 48 89 7C 24 18 55 48 8B EC 48 81 EC 80 00 00 00 48 8B DA` |
| `SetMountType(mc, const int*)` | `0x14295DC80` | `40 55 48 83 EC 30 8B 02 48 8B` |
| `GetCurrentMountType(&out, agent)` stub / body | `0x142405600` / `0x14E82CCB0` | `E9 ? ? ? ? 0A 0B 0F 8B 62` / `48 89 5C 24 08 57 48 83 EC 20 48 8B BA 78 02 00 00 48 89 CB 48 89 F9 E8 ? ? ? ? 84 C0 74 13` |
| `GetMountedStateMode(&out, agent)` | `0x14239B360` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B B2 78 02` |
| local per-frame player var writer | `0x14427D160` | `48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 F8 FC FF FF 48 81 EC C8 03 00 00 0F 29 70 A8 48` |

Data: remote ctrl vtable `0x1463401A0`, local `0x146340500`; context vtables: remote riding
`0x146438CA8`, local riding `0x146438B90`, shared riding base `0x145F7BBD0`, remote flying
`0x146437A58`, local flying `0x1464375B0`; transitions remote riding `0x1463404D0`, remote flying
`0x1463403E0`, local riding `0x14633FF60`; MC null handle global `0x14981EA78`; MC_OnReplicated
`0x143E1C5B0`.

## 8. First in-game test (log only, then one write)

1. **Sender (local player), 1 Hz while riding a direhorse, then an ikran**: `ctrl = *(lp+0x388)`
   (vtable `base+0x6340500`), `ctx = *(ctrl+0x1C0)`, `ctx` vtable and `ctx->vfunc[0x10]()` (expect
   `base+0x6438B90` / 8, ikran 7), `cs = *(lp+0x1A8)`: `*(u8*)(*(cs+0x50)+4)`, `*(u8*)(*(cs+0x48)+4)`,
   `*(cs+0x50)+0x90..+0xCF` vs. the mount's `+0x40..+0x7F` (expect equal), vars +0x4C, +0x15C,
   +0x1E4, +0x1154.
2. **Receiver, clone replica `R`**, same log with `ctrl` vtable `base+0x63401A0`, plus `mcR`
   +0x18/+0x20/+0x30/+0x34 and the snapshot mode `*(int*)**(u64**)(*(ctrl+0x5A0)+8)` (expect 1).
   Expect today: ctx type 2, flags 0.
3. Then apply §6 for the direhorse only (MC link once + per-frame `rs+4`/`rs+0x90` in a post-hook of
   `0x143E56930`). Expect in the log: `*(ctrl+0x1C0)` vtable becomes `base+0x6438CA8`, type 8; on
   screen the clone sits on the saddle and plays riding animations, and the puppet direhorse follows
   `rs+0x90`. If the context enters but the rider still idles, compare var +0x4C / +0x15C between
   sender and receiver (§6 risk 3/4).
