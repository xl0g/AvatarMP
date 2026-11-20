# Who ticks a player agent's movement context on the server, and why our clone stands still

Same build and conventions as `guest_requests_mounts.md` (image base `0x140000000`, read in
`afop_dump.exe`). **[code]** = read in decompiled/disassembled code, **[inferred]** = deduced.
Static analysis of 2026-11-19, built on that day's in-game measurements (clone `+0x510 = 1`,
`+0x514 = 2`, context vtable `0x145B75E70`, on-foot receiver called every tick).

## 0. Answer

1. **The two halves of the problem have different causes.**
   - **Replication (observer replica never moves): the slot-32 block writer never runs on the server,
     for any player agent, ours or a real guest's [code].** Context slot 32 (`+0x100`) has exactly one
     caller, `0x14382EE20`. That function is slot `+0xD8` of the *client* movement components only.
     In the server player movement component (vtable `0x14590DEC8`) and its base (`0x145976030`),
     slot `+0xD8` is `0x140C22EA0` = `ret`. On the server the on-foot block is written only by the
     owning client's packets, plus the teleport branch of the default Update (§2). Nothing on our
     server writes the clone's block, so observers get nothing. `guest_requests_mounts.md` §1.3, §2.3
     and §5.1 are wrong on this point: the `+0x510 != 2 && +0x514 == 2` gate is the client-side gate
     of the local player's writer.
   - **Server movement (entity never follows `cs`): the context Update runs from the world's
     per-tick agent pass. There is no input, ack or clock gate in that chain [code].** The chain is
     §1. Only two things in it can skip a player agent: the agent is missing from the world's
     agent registry (`0x142A4BFF0(world, 1, …)`), or its teleport controller is busy. A busy
     controller pins the entity to the teleport target and also makes the receiver return at once
     (§3). Static analysis cannot tell which one hits the clone. The test in §5 can, in one run.
2. **Minimal native fix (§4), all on the server thread in our `WorldOwner::Tick` hook:**
   - **Do what the network layer does for a real guest.** Write the sender's values into the
     clone's **own** server on-foot block `V = GetBlock(*(clone+0x7A8), id)`, marking each changed
     field dirty the way the writers do. Then call `OnFootRecv(recv, hdr, V)`. The loopback dispatcher
     `0x142A86510` hands receivers the container's own block in the same way. The dirty marks
     replicate the block to observers **[inferred: the server's send path was not read; the server's
     own teleport-branch write in `0x14150B260` relies on the same mechanism]**.
   - **Entity:** if the clone is not in the pass, call `comp->vf[+0xA8](comp)` (`0x140B9B020`, which is
     `SelectContext(comp, 1)`, which runs the context Update) once per tick after the receiver, with
     `comp = *(clone+0x388)`. If the teleport controller is stuck, finish it as the client's
     "teleport done" message does (`tp+0xD4 = 1`, see §3.2). Then remove `PlaceEntity` and `Teleport`
     for clones that are on foot.

## 1. The per-tick chain on the server [code]

```
WorldOwner tick            0x1409EF0A0  (calls at 0x1409EF632 / 0x1409EF707)
 └ World::Tick             0x14115A310(world)
    ├ if *(*clock+0x18) == 0 (not paused):   clock = *0x1499A1590 on the server thread
    │  └ World::Update     0x141158220(world)
    │     └ AgentPass      0x141152040(world)            (call at 0x1411583E4)
    │        list = 0x142A4BFF0(world, mask 1, &list)    = registry world+0xF8 and *(world+0xD0)+0x80,
    │                                                      type bit 0 = agents (agent ctor 0x141ABD1A0(this,1,…),
    │                                                      entity type mask at entity+0x100, vf+0x98)
    │        for each agent:
    │          brain = *(agent+0x690)   (0 for players: only CreateNpcAgent sets it, 0x141F57F60)
    │          brain == 0                         → update
    │          brain && !0x140D754B0(brain)       → update (two LOD lists)
    │          brain &&  0x140D754B0(brain)       → skipped (NPC LOD sleep)
    │          update = agent->vf[+0x130](); agent->vf[+0x148](); agent->vf[+0x150]();
    └ else (paused): same three calls for the world's player list 0x142A665B0(world) only

player agent vtable 0x145975C38:
  vf+0x148 = PlayerAgent::Update 0x140D7B440   (teleport controller *(agent+0x6A8)->vf[+0x30], …)
  vf+0x150 = 0x140D2B960 → 0x141E1BE80 UpdateComponents(agent)
              └ comp = *(agent+0x388); comp->vf[+0xA8]()

server player movement component (ctor 0x140A26AA0, vtable 0x14590DEC8):
  vf+0xA8 = 0x140B9B020: mov dl,1; jmp SelectContext
  SelectContext(comp, force) 0x140C1E9C0:
     idx = life state 0x141D2FEF0(agent) != 0 → 0
           else life==1 → 1 / (+0x514==2 && agent+0x200==2) → 9 / mount type 0x142405600 → 7 (flying), 8 (riding)
           else cs+0x108 (default 2)
     ctx = comp+0x40+idx*8 (null → comp+0x50, the default); switch with 0x141F63A10 when it changed
     if ctx && (force || changed): if ctx->vf[+0x80]() != 0 → set null      ← Update
  default ctx (vtable 0x145B75E70): vf+0x80 = Update 0x14150B260, vf+0x100 = WriteOnFootBlock 0x141F87C00
```

Layout used: `comp+0x18` agent, `comp+0x40+i*8` context table, `comp+0x1C0` current context,
`comp+0x1C8` previous one, `comp+0x218` (`+0x109` = selected index). Context `+0x10` and `+0x38` =
agent. The movement-comp ctor also registers `0x140B40990` (`SelectContext(comp, 0)`) as a listener
on the agent's replication container. That is how a context can appear without a tick.

**What is not in the chain [code]:** the client's receive queue (`World::Tick` pushes an entry into
`client+0x718` for each player agent, before the pass, and the pass never reads it), any input-frame or ack counter, any
"controlled agent" or "is local" flag (`+0x510` is read only by the client-side writer), the
receiver's time (`hdr+0x20`), and the history ring `recv+0x18`. The ring is written by
`0x140BC0C90`; no reader of it was found on this path. None of the candidates in the brief gates
the context Update.

On the client the same context base code runs from another chain. The local player's update
`0x143960F20` calls `0x143829540`, which calls `0x141F2F160` (state selection), then `comp->vf[+0x70]`
(`0x141F871C0` → `ctx->vf[+0x80]`) **[code]**. The client movement component's `vf+0xD8 =
0x14382EE20` calls `ctx->vf[+0x100]` (the writer), called from `0x143E53DE0`, `0x143E53E70`,
`0x143E53F20` and `0x143E542D0` **[code]**.

## 2. The block writer and replication on the server [code]

- Callers of a context's `vf+0x100`: the only one that loads `[reg+0x1C0]` first is `0x14382EE20(comp,
  flag)` (`ctx->vf[+0x100](); if (flag) ctx->vf[+0x108]()`). `0x14382EE20` is referenced only from
  client movement vtables (`0x146194EA0`, `0x146195010`, `0x1461966B0`, `0x146295390`, `0x14633F0B0`,
  `0x14633FAA0`, `0x14633FCD8`, `0x146340068`, `0x146340278`, `0x1463405D8`). The same slot in
  `0x14590DEC8` (server player) and `0x145976030` (agent movement base) is `0x140C22EA0` = `ret`.
  `0x141F87C00` has no direct call. The riding writer `0x142968B90` has one, from client code
  (`0x1440EE1DA`).
- So the server **never** produces a player's on-foot, riding or flying block from its own state.
  Guests' blocks reach observers because the guest's game wrote them and the server relays the
  container state **[inferred]**. The one server-side write is in the default Update's
  teleport branch (`0x14150B260`): while `tp` is busy it writes `tp+0x78` into block `+0x48` and
  `tp+0xA8` into `+0x190`, with dirty marks. That fits "the replica moves only on teleports".
- Dirty marking, as every writer does it (checked in `0x141F87C00`'s machine code): for a value at
  `V+off`, `*(u8*)(V+off-8) = 1; if (p = *(u64*)(V+off-0x10)) 0x14090A9B0(p)`. `0x14090A9B0(node)`
  sets `node+8 = 1` up the parent chain `*node`. `GetBlock` `0x14094D4E0` sets the block's parent
  `*(V+8) = C+0x2E0`, so the container itself is marked.
- Loopback dispatch `0x142A86510`: for each state block, `V = GetBlock(C, id)`. If `V+0x10` (dirty)
  and `*(int*)(C+0x308) != 0`, it calls the listener from list `C+0xC0` as `listener(&hdr, V)`. The
  receivers expect to get the container's own block.
- On-foot block fields the writer sets that `guest_movement.cpp` does not send. These are value
  offsets from `0x141F87C00`:

  | Off | Type | Source |
  |---|---|---|
  | `+0x298` | f | `0x1428CCB70(look)` |
  | `+0x2B0` | f | `0x1428CEFF0(s28)` |
  | `+0x2C8` | f | `0x1428DB0B0(look)` |
  | `+0x2E0` | **f2** | `0x1428EA810(look)`, which the receiver reads (`0x14295F450(look, blk+0x2E0)`) |
  | `+0x2F8` | f | `s28+0x154` |
  | `+0x310` | f | `(float)0x1428E5130(s28)` |
  | `+0x328` | f | `s28+8` |
  | `+0x30` | u8 | time since `0x1428DCB50(s28)` > `*(desc+0xC0)`, then `0x142957580(s28, &t)` |

  `+0x2E0` is 8 bytes, not a 0xB0 sub-state. `CopyLookState` copies 0xB0 bytes of the clone's own,
  stale, block over `+0x2E0..+0x38F`, so the receiver gets the clone's old look pair, not the
  sender's.

## 3. Why the clone's entity does not follow `cs`

Default Update `0x14150B260` [code]: `pos = *(cs+0x28)+0x50` (with `0x1414F8830` moving-platform
correction, inactive when `plat+0x24 == 0`), yaw from `look+0x34`. **If `tp = *(agent+0x6A8)` and
`0x141DACB80(tp)` (`tp+0xC8` in 2..6): `pos = tp+0x78`, yaw `tp+0xA8`**, plus the block write.
Then `Entity::SetPosition` `0x142E02530` and `SetRotation` `0x142E023D0`. Nothing else on the server
writes `s28` per tick: `CharState_SetTransform` `0x14295D5D0` is called only by the four receivers,
the ridden-mount contexts, the NPC brain (`0x14130E190`) and the flying context **[code]**.

So if the receiver really writes `s28` and the pass reaches the clone, the entity follows. It
doesn't, so one of these holds:

### 3.1 G2: the clone is not in the agent pass [inferred, test §5]

Its `vf+0x130/+0x148/+0x150` never run. The registry insert behind `AddClientAgentToWorld`
(`world->vf[+0x08]`) was not read. Evidence either way:
- Against: 190 ms after `RespawnAt` on a clone (trace of 00:39:22) the server thread crashed at
  `0x140E05983`, which looks like the teleport controller moving on in a later tick. That needs
  `vf+0x148`, and so the pass. The crash function `0x140E05820` ← `0x140DBDFA0` ←
  `0x140EA912D`/`0x140ED5895` was not tied to the `tp` path, so this is weak.
- For: in the creation tick the context was still null (trace 23:09:19, `context 0`). That is
  expected either way, because the pass ran before `AddToWorld`.

### 3.2 G1: the clone's teleport controller is busy [inferred, test §5]

- While `tp+0xC8` is in 2..6, `OnFootRecv` returns on its first line, so `cs` is **not** written, and
  Update pins the entity to `tp+0x78`. This matches "stayed at its creation point" and "replica moves
  only on teleports". It contradicts the in-game report that `cs` is updated, unless that report rests
  on our own data (the name tag uses our network pose).
- State 5 waits for `tp+0xD4`. It is written only by `0x140C93EA0(tp)`, called only from the request
  handler `0x140953B60(msg, conn, agent)` ("teleport done", id global `0x148DCB144`), which our fake
  client never sends. State 6 waits for `tp+0xD0 == 0`. `respawn.md` §2 has the details.
- No `tp` request was found on the creation path (`CreateClientAgent`, `InitClientAgent`,
  `AddClientAgentToWorld`, `PlacePlayerAgent` `0x140D73620` → `0x141153DF0`, which queues a world
  placement record and does not use `tp`). The `tp` requesters are `0x140934EA0` (script respawn),
  `RespawnAt` `0x140D68360`, `0x140D80490` (pending respawn, each tick), `0x140F580E0` (group
  teleport, from `0x1410E5270`/`0x141345CB0`), `0x141080A70`, `0x14114CBA0` (spawn point),
  `0x14114CE70` (fast travel) and `0x141495AB0`. So G1 needs one of these to have fired for the
  clone (respawn, fast travel, group teleport).

## 4. Native fix (server thread, `WorldOwner::Tick` hook)

```cpp
// once per clone per tick, not mounted, block fresh (< 500 ms)
uintptr_t C    = *(uintptr_t*)(clone + 0x7A8);
uint16_t  id   = *(uint16_t*)(*(uintptr_t*)(gBase + 0x99A12B0) + 0xD4);
uintptr_t V    = GetBlock(C, id);                       // 0x14094D4E0, takes C+0x368 lock
uintptr_t recv = *(uintptr_t*)(clone + 0xBC8);          // *(recv+8) == clone
uintptr_t comp = *(uintptr_t*)(clone + 0x388);
uintptr_t tp   = *(uintptr_t*)(clone + 0x6A8);

// (G1) a teleport nobody acknowledges: answer as the client would
if (tp) { int st = *(int*)(tp + 0xC8);
          if (st == 5) *(uint8_t*)(tp + 0xD4) = 1;                       // = 0x140C93EA0(tp)
          if (st == 6 && *(int*)(tp + 0xD0) == 6) *(int*)(tp + 0xD0) = 0; }

// 1. the guest's packet: values into the clone's own block, dirty like the writers
auto put = [&](uint32_t off, const void* src, size_t n) {
    if (memcmp((void*)(V + off), src, n) == 0) return;
    memcpy((void*)(V + off), src, n);
    *(uint8_t*)(V + off - 8) = 1;
    if (uintptr_t p = *(uintptr_t*)(V + off - 0x10)) MarkDirty(p);       // 0x14090A9B0(p)
};
for (auto [off, n] : kOnFoot) put(off, sender + off, n);   // §2 table added: +0x298 +0x2B0 +0x2C8
                                                            // +0x2E0(8) +0x2F8 +0x310 +0x328 +0x30
// platform: keep +0x3A8/+0x3B0 GUID zero, +0x3C8 zero, +0x3E8 zero (as now)

// 2. the listener call the network layer makes
alignas(16) uint8_t hdr[0x50] = {};
*(int64_t*)(hdr + 0x20) = *(int64_t*)(hdr + 0x28) = **(int64_t**)(gBase + 0x99A1590);
hdr[0x44] = 1;
OnFootRecv(recv, hdr, (void*)V);                            // 0x141082D00

// 3. (G2 only) the context Update the pass would run
((void(__fastcall*)(uintptr_t))(*(uintptr_t**)comp)[0xA8 / 8])(comp); // = 0x140B9B020 = SelectContext(comp,1)
```

- Calling 3 when the clone is in the pass after all is harmless: Update only copies `cs` into the
  entity (and writes the block while teleporting). Keep it only if the §5 test shows G2.
- Remove `PlaceEntity(clone)` for clones on foot and the 5 Hz `Teleport`. Keep `Teleport` or
  `PlacePlayerAgent` only for jumps of more than 20 m. Those do not write `cs`, so after one the
  next received block is still the truth.
- Order: our hook runs after the original tick, so the block leaves with the next tick's
  replication flush (one tick of latency). Running steps 1–3 in a pre-hook removes that tick.
- Riding and flying: the same reasoning applies. Write the clone's riding or flying block `V` and
  call `RidingRecv`/`FlyingRecv` with it. The server riding context then moves rider and mount; the
  block carries the movement to observers.

## 5. One in-game test (server thread, 1 Hz log per clone, plus the real player's agent for reference)

Log-only MinHooks (count per agent, then call the original):

| Hook | Key | Expect (in pass) | G2 |
|---|---|---|---|
| `0x141152040` AgentPass | — | 1/tick | 1/tick |
| `0x140D2B960` agent vf+0x150 | `rcx == clone` | 1/tick | 0 |
| `0x140D7B440` PlayerAgent::Update | `rcx == clone` | 1/tick | 0 |
| `0x14150B260` default Update | `*(rcx+0x10) == clone` | 1/tick | 0 |
| `0x141F87C00` WriteOnFootBlock | thread | 0 on the server thread (local player's only, on the client thread) | same |

Reads per clone each second:
1. `*(int*)(tp+0xC8)`, `tp+0xD0`, `tp+0xD4` (G1 if 2..6).
2. `*(u64*)(clone+0x100)` (entity type mask, expect 1 like the real player's).
3. Received block `+0x48` vs `*(*(cs+0x28)+0x50)` (cs written?) vs `clone+0x94` (entity).
   With the fix and no `PlaceEntity`, all three should be equal within one tick.
4. After `put`: `V+0x48`, `V+0x40` (field dirty), `V+0x10` (block dirty), `*(u8*)(C+0x2E8)`.
   Next tick: is `V+0x40` cleared (the sender ran) or still 1 (nobody sends the clone's container)?
5. Observer client: with the replica's `PlaceEntity` in `ShowReplica` off, the replica position should
   follow at tick rate. The remote-player pose ring (`*(*(ctrl+0x5A0)+8)`, mode 1, remote_player.md)
   should take new snapshots.

Reading the results:

| Result | Meaning | Action |
|---|---|---|
| G1 (tp busy) | — | the `tp` acknowledgement is the fix |
| G2 (counters 0) | — | step 3 is the fix; then look for the registry insert (`world->vf[+0x08]`) |
| Counters 1/tick, `tp` idle, `cs` written, entity still static | breaks the reading of §1 | hook `0x142E02530` for `clone` callers |
| Replica still static with dirty marks set and clearing | the server does not relay a server-owned player's block | the owner mapping `0x140E3E210(net, &guid, conn)` is the next lead: the fake connection may be the only target |

## 6. Addresses

| What | VA |
|---|---|
| WorldOwner tick caller / World::Tick / World::Update | `0x1409EF0A0` / `0x14115A310` / `0x141158220` |
| agent pass / registry query `(world, mask, &list)` / registry scan | `0x141152040` / `0x142A4BFF0` / `0x142D661D0` |
| NPC LOD skip test `(brain)` / brain setter | `0x140D754B0` / `0x141F57F60` |
| player agent vf+0x148 Update / vf+0x150 / UpdateComponents | `0x140D7B440` / `0x140D2B960` / `0x141E1BE80` |
| server player movement comp ctor / vtable | `0x140A26AA0` / `0x14590DEC8` (base `0x145976030`, root `0x145C4E4C0`) |
| comp vf+0xA8 `SelectContext(comp,1)` / listener `SelectContext(comp,0)` | `0x140B9B020` / `0x140B40990` |
| SelectContext / SetContext (comp vf+0x10) | `0x140C1E9C0` / `0x141F63A10` |
| default ctx vtable / Update / WriteOnFootBlock (slot 32) | `0x145B75E70` / `0x14150B260` / `0x141F87C00` |
| server comp vf+0xD8 (empty) / client comp vf+0xD8 (calls slot 32) | `0x140C22EA0` / `0x14382EE20` |
| client chain: local update / agent move / state select / comp vf+0x70 | `0x143960F20` / `0x143829540` / `0x141F2F160` / `0x141F871C0` |
| teleport busy test / "teleport done" handler / setter | `0x141DACB80` / `0x140953B60` / `0x140C93EA0` |
| GetBlock / MarkDirty / loopback dispatch | `0x14094D4E0` / `0x14090A9B0` / `0x142A86510` |
| Entity::SetPosition / SetRotation / CharState_SetTransform | `0x142E02530` / `0x142E023D0` / `0x14295D5D0` |
| on-foot receiver | `0x141082D00` |
