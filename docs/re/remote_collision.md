# Remote player collision (static analysis, in progress)

Same build and conventions as `remote_player.md` (`afop.exe` SHA-256 `98588da2…`, image base
`0x140000000`). **[code]** = read in decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game.

## 1. The game's character controller: a Havok `hknpCharacterProxy` wrapper

- Physics is Havok Physics 2 (`hknp*`). Character movement uses `hknpCharacterProxy`
  (ctor `0x143450a40`, vtable `0x1460ddbf0`; integrate timer string `LtCharacterProxyIntegrate`
  in `0x143451ea0`) **[code]**.
- The engine wraps it in a 0x370-byte "physics character" object built by
  `PhysChar::ctor(obj, cinfo)` `0x1433d7850` (vtable `0x1460dbb48`) **[code]**. Layout seen:
  `+0x2B0` physics world (`cinfo+0x18`), `+0x2B8` the `hknpCharacterProxy` (0x160 B),
  `+0x2C8` 0xD0 state block (position at `+0x90`, rotation `+0xA0`), `+0x308` 0x28 object
  registered in the world with `0x143415FA0(world, obj, 1)`, `+0x310` 0x88 object
  (`0x1433D5080(…, this)`), the wrapper itself registered with `0x143426C50(*(world+0x30), this)`,
  two shapes (stand/crouch) built by `0x1433E98F0(this+0x90, idx, …)`.
- Wrapper API (all **[code]**, callers hold the world lock `0x14329EFB0(world'+0x530,1)` …
  `0x1432F5740(world'+0x530,1)` where `world' = 0x141D1AFA0(…)`):
  | Function | VA |
  |---|---|
  | `PhysChar::SetPosition(pc, const float pos[3], bool keepVertical, bool syncBody)` — writes proxy `+0x80`, with `syncBody` copies to `+0x2C8`, re-integrates (`0x143451470`) and moves the body (`0x144ADE010`) | `0x1434362A0` |
  | `PhysChar::SetVelocity(pc, const float v[4], int)` | `0x143438B00` |
  | `PhysChar::Step(pc, float dt)` | `0x143441510` |
  | `PhysChar::GetPosition` = vtable `+0x18` | — |
  | enable / disable (used on lists of physics objects) | `0x143430820` / `0x143430790` |
  | `0x143430710(pc, 0)` (disable?, used right after creation in `0x1440EA970`) | `0x143430710` |
  | `0x1433FF1C0(pc, 1)`, `0x143438940(pc, owner)` (set owner/listener) | |

## 2. Who creates a physics character (all four callers of `0x1433d7850`) [code]

| Creator | Context |
|---|---|
| `0x143C947B0` | slot 4 of a local-player controller class (vtable `0x146300BB0`, ctor `0x143BCC410`, base ctor `0x144166820`, constructed from `0x1440F5E60`, local-player code); stores the wrapper at `*(this+0x28)+0xA8`, then `0x143DC1560(*(this+0x28), 1)` (`+0xCC = 1`) |
| `0x1441FB680` | slot 4 of two more local-player controller classes (vtables `0x1462A04F0`, `0x146488348`); same store `*(this+0x28)+0xA8` |
| `0x1440EA970` | called from `0x143E47C30` (slot 5 of vtable `0x14633F9C8`, a player character class); stores at `this+0x618`, then disables it |
| `0x143AD1A50` | from `0x143BA2440`, which starts from the **local player** (`GetControlledEntity(lp)`) |

`Step` (`0x143441510`) is only called from local-player controllers (`0x144271680`,
`0x1441454A0`, `0x143BA2440`) and two debug/free-camera functions (`0x14191F2C0`, `0x14382FEC0`).

**Working conclusion [inferred, strong]:** a character controller (and the body other characters
collide with) exists only for the local player, created by the controllers of the 0x103C0 local
extension. The remote-player extension (0x8BD0, ctor in `0x143708460` at `0x14370899F`) only
registers the shared components (`+0x1BC8`, `+0x1FB0`, `+0x30F0`) plus combat (`+0x33D8`
`0x143D3E640`), weapon (`+0x3640` `0x143BCAFB0`) and `+0x85B0` (`0x143BCAD60`) — none of them
creates a physics character. So a remote player replica has no capsule on the client, and in
native co-op players most likely walk through each other.

### 2.1 Where the physics character hangs off the agent [code]

- The base player extension ctor `0x1436B3260` (shared by the local 0x103C0 and the remote 0x8BD0
  extension) builds a component at `ext+0x1BC8` (ctor `0x143D3D4D0`, vtable `0x146340708`, slot 3
  register `0x143DA4A50`, slot 4 unregister `0x143DC0120`) and stores its address in
  **`agent+0x230`**. Both the local and the remote `Register` (`0x143701E50` / `0x143702050`) call its
  slot 3, so **remote replicas have this component too**.
- The controllers above write the new physics character into `*(ctl+0x28)+0xA8` and set
  `+0xCC = 1` (`0x143DC1560`, `mov [rcx+0xCC],dl; ret`) **[code]**. That `*(ctl+0x28)` is this
  component (`agent+0x230`) is **[inferred]**: `0x143DC1560` sits between the component's own
  methods `0x143DC0120` (slot 4) and `0x143DC15E0` (slot 6); the controller base ctor
  `0x144166820` is a protection stub, so the field was not read. Check in game (§6.1). `0x143DC1430(comp, bool)` enables/disables the
  physics objects listed in the component's maps at `+0x80`/`+0x90`.
- Hence **local player**: `pc = *(*(agent+0x230)+0xA8)` is non-null; **remote replica**: it stays
  null because no controller runs for it **[inferred from the creator list; check in game]**.
- Up axis: `SetPosition` adds the proxy's shape offset to `pos[1]` → **Y is up** **[code]**.

## 3. Answers

1. **How the game moves a remote replica.** The client has no controller, proxy or interpolation
   object of its own for a remote player: the replica's entity transform comes from replication
   (virtualized dispatcher, not readable), and nothing in the remote extension steps a physics
   character **[inferred, strong]**. So there is no "game path" that would move a collision body for
   the replica; `Game::PlaceEntity` (`Entity::SetPosition` + `SetHeading` + `CharState::SetTransform`)
   is already the right way to place it.
2. **Collision body.** The only character capsule is the local player's `hknpCharacterProxy`
   (`*(*(agent+0x230)+0xA8)`), created and stepped by local-player controllers **[code]**. Remote
   replicas get none **[inferred]**, so in native co-op players most likely pass through each other
   (consistent with The Division, same Rogue layer) **[inferred]**. Debug/props strings
   (`disablePlayerCollision`, `disableCollision`) are prefab/mesh settings read by
   `0x14096C2C0` / `0x1435D525F`, not agent options **[code]**.
3. **Server agent.** The player agent's movement component (0x220 B, ctor `0x140A26AA0`) has vtable
   `0x14590DEC8`, whose slot 25 (`+0xC8`) **is `MoveComp::SetTransform` `0x141F67EB0` itself**
   **[code: vtable read]** — not the NPC `Teleport` `0x141339370` (no cancel, no SetMode, no
   `+0x528`). So the vfunc we call on the clone is already the plain transform setter; keep it.
   The path that applies a real client's movement messages on the server was not found (its
   message handlers sit behind the virtualized replication code); the server keeps no capsule for
   players, so it plays no part in player-vs-player collision **[inferred]**.

## 4. Recipe

### Server thread, per tick (unchanged)

```cpp
mc = *(void**)(agent + 0x388);                       // vtable base+0x590DEC8 for the player MC (check)
((void(*)(void*, const float*, float))(*(void***)mc)[0xC8/8])(mc, pos, heading);   // = 0x141F67EB0
```
Or `Entity::SetPosition` `0x142E02530` + `Entity::SetHeading` `0x1409D7A40` (same result, no MC).

### Client, per frame: keep placing the replica, add a push-out on the local player

The replica has no body to move, so make it solid by pushing the **local player's own capsule** out
of the clone, through the game's character-proxy setter. Do it in the pre-hook of the per-agent anim
update `0x1437D1930` when `*(this+0x18)` is the local player (after `UpdateLocalAgentController`
has stepped the proxy this frame, coop.md frame order):

```cpp
uint8_t* lp   = GetLocalPlayerEntity();                       // 0x1435A16B0
uint8_t* comp = *(uint8_t**)(lp + 0x230);
uint8_t* pc   = comp ? *(uint8_t**)(comp + 0xA8) : nullptr;   // PhysChar (0x370 B), vtable base+0x60DBB48
if (!pc || *(void**)pc != base + 0x60DBB48) return;
float* me = (float*)(lp + 0x94);  float* it = (float*)(clone + 0x94);    // Y up
float dx = me[0]-it[0], dz = me[2]-it[2], d2 = dx*dx + dz*dz;
const float R = 0.8f;                                         // sum of radii, tune in game
if (d2 < R*R && fabsf(me[1]-it[1]) < 1.8f) {
    float d = sqrtf(d2); if (d < 1e-3f) { dx = 1; dz = 0; d = 1; }
    float out[3] = { it[0] + dx/d*R, me[1], it[2] + dz/d*R };
    PhysChar_SetPosition(pc, out, false, true);               // 0x1434362A0 (pos, keepVertical=0, syncBody=1)
}
```

The game calls `PhysChar_SetPosition` with the physics-world lock held
(`0x14329EFB0(L,1)` … `0x1432F5740(L,1)`, `L = *(*(owner+0x40)+0x08) + 0x530`; `owner+0x40` is a
controller field we have not mapped) **[code for the calls, owner unknown]**. Our hook runs on the
main thread between physics steps, so call it without the lock first; if it races with the physics
job, find `L` from the local player's controller.

Why not a real capsule for the replica: creating a `PhysChar` (`0x1433D7850(new 0x370, cinfo)`)
needs the ~0x150-byte cinfo the controllers build from globals (`0x148E073D0…`, shapes, layer
filter) and someone to step it, and it is unknown whether the local proxy collides with another
proxy's body at all. Not recommended before the push-out has been tried.

## 5. Patterns (unique in the executable sections of both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `PhysChar::SetPosition(pc, pos, keepVertical, syncBody)` | `0x1434362A0` | `48 89 6C 24 18 56 48 83 EC 50 8B 81 98 01 00 00 41 0F B6 E8` |
| `PhysChar::Step(pc, dt)` | `0x143441510` | `48 89 5C 24 18 56 48 83 EC 60 4C 89 74 24 78 48 8B D9 0F 29 74 24 50` |
| world lock acquire `(L, 1)` | `0x14329EFB0` | `40 53 48 83 EC 20 48 8B D9 45 33 C0 48 8B 09 33 D2 FF 15` |
| world lock release `(L, 1)` | `0x1432F5740` | `48 8B 09 45 33 C0 48 FF 25 ? ? ? ? CC CC CC 40 53 48 83 EC 20` |
| `PlayerComp::SetHasProxy(comp, u8)` (`+0xCC`) | `0x143DC1560` | `88 91 CC 00 00 00 C3` |
| `PhysChar::ctor` (not needed) | `0x1433D7850` | not checked |

Data: PhysChar vtable `0x1460DBB48`, `hknpCharacterProxy` vtable `0x1460DDBF0`, player component
(`agent+0x230`) vtable `0x146340708`, player movement-component vtable `0x14590DEC8`.

## 6. In-game checks

1. Log `*(*(agent+0x230)+0xA8)` for the local player (expect non-null, vtable `base+0x60DBB48`) and
   for the clone replica (expect null). If the replica's is non-null, call `SetPosition` on it each
   frame after `PlaceEntity` instead of the push-out.
2. With the push-out: walk into the clone; the local player should stop at ~R and slide around.
   If it jitters, apply it only along the approach direction (remove the inward component of the
   local velocity, `PhysChar::SetVelocity` `0x143438B00`, protected stub — call by address).
