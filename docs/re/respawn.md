# Player death, respawn, downed and removal (static analysis)

Dump `_external/re/afop_dump.exe` (image base `0x140000000`), same conventions as `player_state.md` /
`world.md`. **[code]** = read in the disassembly, **[inferred]** = deduced, not seen. Patterns: `?`
masks rel32 / RIP disp32; every pattern below has exactly one hit in the dump's code section
(`.xpdata`), checked with a capstone-masked longest-unique-prefix search. Not checked against the packed
`afop.exe`. Nothing here was run in game.

Pointers: `agent` = server player agent (vtable `0x145975C38`), `hc = *(agent+0x6F0)`,
`tp = *(agent+0x6A8)` (player teleport controller, vtable `0x14597B820`, `world.md` §2b),
`pd = *(agent+0x708)` (player character/save component), `mc = *(agent+0x388)`.

---

## 1. Why SetHealth / SetDownedHealth cannot bring a dead player back [code]

`Health::SetHealth` (`0x1409D7A80`) and `SetDownedHealth` (`0x1409D76C0`) end in
`HealthStateChanged(hc, &new, &old)` `0x14090AA90` (`40 53 48 83 EC 20 44 8B 0A 48`):

```cpp
if (new == old) return;
if (new == 2 /*dead*/)   agent->vf[0x210](agent);          // OnDeath
if (new == 1 /*downed*/) { if (SkipDowned(agent) /*0x141F6E410*/) SetDownedHealth(hc, 0);   // straight to dead
                           else { agent->vf[0x218](agent); hc+0x1D8 = now; } }               // OnDowned
// new == 0 (alive): NOTHING. No "revived"/"respawned" hook, no event.
```

`PlayerAgent::OnDeath` (vf `+0x210`, `0x140D24360`) and the base `Agent::OnDeath` (`0x141E0AC80`)
shut down a list of components that only the respawn path turns back on:

| OnDeath (base `0x141E0AC80`) | turned back on by |
|---|---|
| `mc->vf[+0x48]` (movement off) | tp state 2: `mc+0x1C0` mode `vf+0x10`, `mc->vf[+0x10](mc,0)`; state 3 `mc->vf[+0xC8]` teleport |
| `*(agent+0x278)->vf[+0x40]` (death pose / ragdoll comp, candidate) | base OnRespawned: `*(agent+0x278)->vf[+0x28]` |
| `*(agent+0x250)->vf[+0xA8]` | `vf[+0xB0]` (respawn begin), `vf[+0xB8]` (OnRespawned) |
| `*(agent+0x340)->vf[+0x28]` | `vf[+0x30]` (OnRespawned) |
| `0x141AEB540(agent+0x170, …)` | `0x141AEB4C0(agent+0x168, agent)` (OnRespawned) |
| `+0x690 vf+0xE8`, `+0x288 vf+0x28`, `+0x718 vf+0x38`, `+0x780 vf+0x30`, `+0x2A8`, `+0x728`, `+0x258 vf+0x40` | not seen re-enabled (reset elsewhere or by the client) |

Player-specific OnDeath also: `0x140D246A0(agent,1)` = death report once (`agent+0x9E0` flag): world
death event `0x14098A550(eventMgr, …)`, death listeners at `agent+0xAC0`, spawn-manager death delegates
`0x140EFE990(*(world+0x328), agent, 1)`; `*(agent+0xBB0)` `0x140B89110`; `*(agent+0xC28)` `0x140B894C0`;
`*(world+0x260)` `0x14150F2A0(x, agent)` (clears references to the agent's GUID); `*(agent+0xCD0)`
`0x141512830`.

The **"alive again" broadcast** is world event **type 4** posted by base `Agent::OnRespawned`
`0x141E13C60` into `*(world+0xC0)` (the same per-world event queue that carries `0x2A` "agent added",
`remote_player.md` §1.1). Nothing else posts type 4 **[code: only poster found by scanning all
event allocations]**. That the client replica re-shows its body on that event is **[inferred]**.
Teleport-finish also posts type 5 (`0x14D9593F0`).

---

## 2. How the game respawns a player [code unless noted]

### 2.1 Chain

```
Script:AgentRespawnNode Execute 0x140934520 (and client respawn request → server, [inferred])
 └ RequestRespawn(agent) 0x140D68490                       pd = *(agent+0x708); 0x1410DC520(pd, &reason=3)
    └ 0x1410DC520(pd, int* reason) → 0x1410DC610(pd, &req{reason, …})
       ├ 0x14105FB00(pd, &spawn, req)     picks the spawn point (pos +0, heading +0xC, style +0x10, valid +0x15)
       └ switch(reason)  (table 0x1410DCA80)
          0,1,2 (enter world): mc teleport + 0x14295D560 + SetRespawnPoint(…,7)
          3 Respawn:           RespawnAt(agent, &pos, heading, &style)  0x140D68360
          4,5,6 (teleports):   tp->vf[+0x28] Request(kind 1 or 7)
RespawnAt 0x140D68360(agent, const float pos[3], float heading /*xmm2*/, const int* style /*r9*/) → bool
 ├ TeleportRequest req = {pos, 0,0, delay 0, kind (+0x28) = 6, style (+0x2C) = *style, heading (+0x30),
 │                        +0x3C override = 1, start time (+0x48) = now}
 ├ tp->vf[+0x28](tp, &req)  = Request 0x140D646B0  (false → return false)
 ├ if (*(agent+0x7E8)) 0x140EE8E90(mount, pos, heading);  if (*(agent+0xC78)) 0x140B96A30(…)
 ├ 0x140D66350(agent)   clears pending-respawn state (agent+0x978..0x98A, +0x998/+0x9A8/+0x9AC)
 └ agent+0x9E1 = 0; return true
tp Update 0x140D7BA90 (tp vf+0x30), ticked every server tick by PlayerAgent::Update 0x140D7B440:
 state 1  wait delay → 2
 state 2  wait world loads (0x1413071C0); tp->vf[+0x38] BEGIN (0x14D97D090):
            if kind==6: agent->vf[+0x178](agent,&pos)  = 0x140D29EE0 (Respawn: *(agent+0x250)->vf[+0xB0];
                                                         group respawn 0x1413158F0(*(world+0x380), agent, pos))
            *(u8*)(*(agent+0x1A0)+1) = 1;  agent->vf[+0x190](agent,&pos,heading,&style) (place: +0x278 vf+0x50, +0x2A8)
            0x1408D9630(tp+0x10, agent) (teleport listeners)
          if tp+0xD5: tp->vf[+0x40] FINISH, state 6 (no move, no ack)        ← "instant" flag, writer not found
          else: 0x14114A0E0(agent+0xBC8, pos, heading, 4); movement reset; state 3; tp+0xD0 = 3
 state 3  mc->vf[+0xC8](mc,pos,heading); 0x14295D560(*(*(agent+0x1A8)+0x28), pos); state 5; mount fix-ups
 state 5  **waits *(u8*)(tp+0xD4)** → clears it, state 4
 state 4  state 6, tp+0xD0 = 6, tp->vf[+0x40] FINISH (0x14D9593F0):
            if kind==6: agent->vf[+0x180](agent)  = PlayerAgent::OnRespawned 0x140D29DD0
            if kind==7: agent->vf[+0x188];   agent->vf[+0x198] (0x140D2A050);  0x141AEB4C0(tp+0x18, agent); event 5
 state 6  waits *(int*)(tp+0xD0) == 0 → state 0, then runs the queued request (tp+0x20.., flag tp+0x70)
 (every state) link dirty: 0x1409D7FB0(*(agent+0xB48), 1)  (= link+0x40 |= 1)
```

`PlayerAgent::OnRespawned` (vf `+0x180`, `0x140D29DD0`):
`0x1432B84F0(agent+0x8B0)`, `0x1432B84F0(agent+0x8D8)`; **`SetHealth(hc, (float)*(int*)(hc+0x7C) /*max*/, 0)`**;
`0x1409CA090(hc)` (applies the config's on-respawn health/resource modifiers, list at `cfg+0x348`, 12-byte
entries, via `0x1409C9F40`); `0x140B965F0(*(agent+0x210), stat 0x3E)` (inventory refill, candidate);
**base `Agent::OnRespawned` `0x141E13C60`** (agent+0x520 = now; **posts world event 4**;
`+0x278 vf+0x28`; `+0x250 vf+0xB8`; `+0x340 vf+0x30`; `0x141AEB4C0(agent+0x168)`); for kind 2 the
on-respawn gameplay-effect group (`0x1420F12C0(*(world+0x2B8), cfg+0x3E0, agent, …)`); `*(agent+0x6A0)`
`vf+0x30(0)`, `vf+0x38(0)` (damage/attacker tracker reset). It does **not** restore downed health
(`hc+0x118`).

### 2.2 The client acknowledgement our fake clients never send [code]

`tp+0xD4` is written only by `0x140C93EA0` (`mov byte [rcx+0xD4],1; ret`), called only from
`0x140953B60(msg, conn, agent)` (`mov rcx,[r8+0x6A8]`), a network message handler registered in
`0x14095DD60` (client → server "teleport done"). Our clones' clients are fake, so a respawn (or any
teleport through `tp`) of a clone **stops at state 5 forever** and `OnRespawned` never runs. The busy
check `0x141DACB80` (state 2..6) then makes every later `Request` with `+0x3C == 0` fail and ones with
`+0x3C == 1` (RespawnAt) only queue.

`tp+0xD0` (3/6/7) looks like a phase that the replication/owner clears; who writes 0 was **not found**.
If it stays 6, the tp sits in state 6 (busy) forever: clear it ourselves (below).

### 2.3 Server-thread recipe for one of our clone agents

```cpp
// once per clone at death time (or any time before the respawn):
auto tp = *(uintptr_t*)(agent + 0x6A8);
int style = 0;                               // transition style (+0x2C); 0 as the spawn-point code passes by default
float pos[3] = {...}; float heading = ...;
bool ok = RespawnAt(agent, pos, heading, &style);    // 0x140D68360

// every server tick afterwards (after the game's own tick), until done:
int st = *(int*)(tp + 0xC8);
if (st == 5) *(uint8_t*)(tp + 0xD4) = 1;      // = 0x140C93EA0(tp): the client's "teleport done"
if (st == 6 && *(int*)(tp + 0xD0) == 6) *(int*)(tp + 0xD0) = 0;   // let it go idle ([inferred] the owner clears it)
done = (st == 0) && ok;
```

Expected: about 3–4 ticks later `GetHealthState == 0`, `hc+0x78 == hc+0x7C`, event 4 posted,
movement back on, body visible on other clients **[inferred]**. Alternatives:

- Instant variant: right after `RespawnAt`, set `*(u8*)(tp+0xD5) = 1` → state 2 runs BEGIN and FINISH
  in the same tick, skips the move and both waits; then position the clone yourself
  (`mc->vf[+0xC8]`). **[code for the branch, inferred that the flag is otherwise unused]**.
- Manual, without tp (if the state machine misbehaves): `agent->vf[0x178](agent,pos)`;
  `*(u8*)(*(agent+0x1A0)+1)=1; agent->vf[0x190](agent,pos,heading,&style)`; `mc->vf[0xC8](mc,pos,heading)`;
  `0x14295D560(*(*(agent+0x1A8)+0x28), pos)`; `agent->vf[0x180](agent)`; `agent->vf[0x198](agent)`.
- The game's own entry `RequestRespawn(agent)` `0x140D68490` picks the spawn point from the save data
  (`0x14105FB00`): use `RespawnAt` to choose the point.

Before each life also re-arm downed health if §3 is used: `SetDownedHealth(hc, D)` while alive only
writes `hc+0x118/+0x13C` and replicates (`rec+0x108`), no state change **[code]**.

---

## 3. Downed ("second wind") instead of death

### 3.1 When an agent goes downed instead of dead [code]

`GetHealthState`: health > 0 → alive; else downed health (`hc+0x118 + hc+0x13C`) > 0 → downed; else dead.
On the alive→downed transition `SkipDowned(agent)` `0x141F6E410` decides; it returns **false (downed
allowed)** when:

- the debug global byte `*(u8*)0x1498ADBB1 != 0` (read at `0x141F6E43C`; next to the server debug
  command name list `0x145975410…`: `CapMinHealth, DamageTypeInvulnerability, HideAgentGlobally,
  AllowDownedStateAlways, …` → this is very likely `AllowDownedStateAlways` **[inferred]**), for
  kind ≠ 1 agents; or
- player (kind 2), `*(*(agent+0x1A8)+0x10)+0xB4 == 0`, `!0x14244BA10(agent)`, and either
  `*(agent+0x6F8)` (second-wind component) `0x14276D8C0` says a self-revive is available, or the
  agent's group (`*(agent+0x6E0)` vf `+0x28` true, members via `0x141D55D60`) has a member that is
  alive or can second-wind.

NPCs (kind 1) always skip. A clone (alone in no group, no second-wind stat) therefore dies straight
away unless the flag is set or `SkipDowned` is hooked to return 0 for our clones (recommended: hook
`0x141F6E410`, pattern below, return 0 when `agent` is a clone or our own player).

`PlayerAgent::OnDowned` (vf `+0x218`, `0x140D24AD0`) = base `0x141E0B110` (records the attacker,
`*(agent+0x278)->vf[+0x48]`, world event `0xB`) + world event `0x4C` (`0x140989A30`). No component is
shut down besides `+0x278` (compare OnDeath) **[code]**, so the body should stay.

### 3.2 Reviving from downed [code]

`PlayerAgent::Revive` = vf **`+0x238`** `0x140D68ED0(agent, const ReviveInfo* info)`:

| info | meaning |
|---|---|
| `+0x00` | reviver handle object (`*(x+0x28)` = agent) or null (null is handled) |
| `+0x08` int | 1 = second-wind self revive (requires `0x14276D8C0`), else 0 |
| `+0x11` u8 | credit the reviver (stats) |
| `+0x12` u8 | 1 → on-respawn modifiers `0x1409CA090`, 0 → on-revive modifiers `0x1409CA100` (`cfg+0x358`) |

It runs `0x140D66350`, `agent+0x9E1 = 1`, the health modifiers, base `Agent::OnRevived`
`0x141F2DA40` (agent+0x520 = now, clears attacker handles `+0x438/+0x440/+0x458/+0x460`, revive
listeners at `agent+0x150`, `*(agent+0x278)->vf[+0x30]` = leave downed pose), `0x140D813B0(agent)`,
`*(agent+0x780)` `0x140B96A50`, and posts world event **`0x4D`** (revived) via `0x14098FF60`.

Recipe (server thread): `uint8_t info[0x20] = {}; agent->vf[0x238](agent, info);` then, if the
modifiers did not give the wanted health, `SetHealth(hc, h, true)`. Movement leaves the downed mode by
itself (`SelectMode` checks the state, `player_state.md` §0.2). The revive interaction
(`blue:ReviveInteractionReaction`, client `BClient_AgentNodeRequestSecondWindRevive`) ends in this
vfunc **[inferred]**.

---

## 4. Retiring / parking clones and the pool crash

### 4.1 The crash [code for the allocator]

`0x1433172C0` (`4C 8B DC 57 48 83 EC 50 8B`) is the small-block allocator's "take a block" (bins:
≤0x20 step 8, ≤0x400 step 16, else step 64; per-heap stride `0x1CC0`; 64 KiB slabs with the trailer
at `slab+0xFFD8..0xFFFE`: `+0xFFF0` free-list head, `+0xFFFC` free count, `+0xFFFE` block size). At
`0x14331762F` it reads `next = *head` where `head = *(slab+0xFFF0)`; the head was set by the previous
allocation from `*(block+0)` of the block it handed out. **head = -2 means a freed block's first qword
was overwritten with `0xFFFFFFFFFFFFFFFE` while on the free list** (use-after-free write; a block that
was last in the list has `next == 0`, and a 64-bit counter decremented twice gives exactly -2). The
writer is whoever still holds a pointer to a freed small object; the crash is only where it surfaces.

### 4.2 What in the dead/parked clone path can do that [inferred unless marked]

- Each dead clone stays a full player agent that the server ticks (`0x140D7B440`): tp update, death
  listeners, spawn-manager death delegates (`0x140EFE990` on `*(world+0x328)` — the same factory that
  `CreatePlayerAgent` used), the world death registry (`0x14150F2A0`), and the death report
  `0x140D246A0` (attacker handles, kill credit through the killer's `+0xBF0`) **[code for the calls]**.
  Any of those that frees per-agent data and is later touched again by the still-ticking agent fits.
- Parking a **dead** agent with `mc->vf[+0xC8]` re-enters the default movement mode on a movement
  component OnDeath switched off (Teleport = Cancel + SetMode, `player_state.md` §0.1) **[code for
  Teleport]**, and y = -2000 is far outside the world (spatial grid / streaming cell update in
  `Entity::SetPosition`).
- Every clone adds a character copy with re-keyed item instances; the crash came right after the third
  creation, so the creation path (character copy, inventory) is as likely as the dead clones.
- Thread: the allocator is per-heap (`*(rcx+0x1868) + idx*0x1CC0`); freeing a game object on another
  thread than the one that owns its heap would also corrupt lists — keep every clone operation on the
  server thread.

The cleanest fix is not to retire clones at all: respawn the same clone in place (§2.3).

### 4.3 Removing a clone the game's way [code]

The client closing state (enter 13) `0x14092AE20(client)` is the game's removal:

```
rs = *(*(client+0x88)+0x48); X = *(rs+0xE0)
if agent downed: SetDownedHealth(hc, 0)                 (kills it, with TLS[+0x18] = world)
if client+0x613: 0x140977CF0(X, client+0x650, client+0x90, -1, …); client+0x613 = 0
if !client+0x615 && client+0x654 != -2: 0x1409BF1D0(X, &client+0x654, client+0x90, …)   (phase leave)
flag from client+0x4A into the character data
if conn && 0x140967430(conn) /*conn state*/ && agent+0x780:
    0x140BF38D0(agent+0x780, *(conn+0x210)+0x3E0)        ← progress write-back into the login data
if 0x141DAB8A0(tp): agent->vf[0x180](agent)             (finishes a pending respawn)
0x140B97680(mc) or GUID copy (client+0x4A)
0x140985440(X, agent, client+0x4A)                      remove from phase/agent lists (X+0x3F0, …)
0x1409BD0E0(client, agent)                              owner list, event 0x2C, world remove 0x14104B170(world, agent, 0)
client+0xA0 = 0; release(agent)                         (0x143261190)
```

For a clone, on the server thread: (1) make sure `*(conn+0x210)` is the clone's **own** character copy
(otherwise the write-back lands in the real player's data; `player_clone.cpp` falls back to sharing);
(2) call `0x14092AE20(fakeClient)`; (3) do not delete the `RServer_Client` or its connection (no
`RemoveConnection` counterpart of `0x140E163E0` was looked for); leave them leaked and never tick them.
Do this while the agent is alive or freshly respawned, not on a dead agent kept for minutes.

---

## 5. Addresses and patterns (unique in the dump)

| Function | VA | Pattern |
|---|---|---|
| `RequestRespawn(agent)` (reason 3) | `0x140D68490` | `48 83 EC 28 48 8B 89 08 07` |
| `PlayerData::Respawn(pd, int* reason)` | `0x1410DC520` | `48 89 5C 24 08 57 48 83 EC 60 48 8B DA 48 8B F9 48 8D` |
| `PlayerData::DoRespawn(pd, req)` | `0x1410DC610` | `48 89 5C 24 20 55 56 57 41 54 41 57 48 8D AC 24 90` |
| spawn point pick | `0x14105FB00` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC 50 4C 8B 61` |
| **`RespawnAt(agent, pos, heading, int* style)`** | `0x140D68360` | `4C 8B DC 49 89 5B 08 49 89 73 10 57 48 81 EC 80 00 00 00 F3` |
| clear pending respawn | `0x140D66350` | `48 89 5C 24 08 57 48 83 EC 20 33 FF 48 8B D9 40 38 B9 90` |
| tp busy (state 2..6) | `0x141DACB80` | `8B 81 C8 00 00 00 83 C0 FE 83 F8 04 0F` |
| tp ack setter (`tp+0xD4 = 1`) | `0x140C93EA0` | `C6 81 D4 00 00 00 01 C3 CC CC CC CC CC CC CC CC 48` |
| tp ack message handler | `0x140953B60` | `48 83 EC 28 49 8B 88 A8 06` |
| PlayerAgent::Update (ticks tp) | `0x140D7B440` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 E8 ? ? ? ? 48 8B 8B` |
| agent vf+0x178 Respawn begin | `0x140D29EE0` | `48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 48 8B 07 48 8B CF` |
| **agent vf+0x180 OnRespawned** | `0x140D29DD0` | `48 89 5C 24 10 57 48 81 EC 90 00 00 00 48 8B F9 48 81` |
| agent vf+0x198 | `0x140D2A050` | `40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 48 8B 8B B0 0B 00 00 48 85 C9 74 05` |
| base Agent::OnRespawned (event 4) | `0x141E13C60` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 4C` |
| HealthStateChanged | `0x14090AA90` | `40 53 48 83 EC 20 44 8B 0A 48` |
| PlayerAgent::OnDeath (vf+0x210) | `0x140D24360` | `40 53 48 83 EC 20 B2 01 48 8B D9 E8 ? ? ? ? 48 8B CB` |
| base Agent::OnDeath | `0x141E0AC80` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B B9 A0` |
| PlayerAgent::OnDowned (vf+0x218) | `0x140D24AD0` | `40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 83 BB 14 05 00 00 02 75` |
| base Agent::OnDowned | `0x141E0B110` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 48 8B 99 A0` |
| **SkipDowned(agent)** (hook → 0 for clones) | `0x141F6E410` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 48 8B EC 48 83 EC 60 83` |
| **PlayerAgent::Revive (vf+0x238)** | `0x140D68ED0` | `40 55 56 57 48 83 EC 70 83` |
| base Agent::OnRevived | `0x141F2DA40` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 65 48 8B 04 25 58 00 00 00 48 8B F2` |
| client close (enter 13) | `0x14092AE20` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B 81` |
| remove agent from phase lists | `0x140985440` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8D AC 24 80 FC` |
| remove client agent | `0x1409BD0E0` | `40 56 57 48 81 EC 28 04` |
| small-block alloc (crash site) | `0x1433172C0` | `4C 8B DC 57 48 83 EC 50 8B` |

Stubs (body moved to `.sbss`, call the stub address): tp `vf+0x38` BEGIN `0x141E13EF0` → `0x14D97D090`,
tp `vf+0x40` FINISH `0x141E095E0` → `0x14D9593F0`, agent `vf+0x190` `0x141E14010` → `0x14D97D510`.
Data: debug "downed always" byte `0x1498ADBB1` [inferred name].

---

## 6. First experiment

Server thread, one clone, F-key:

1. `Kill(clone)` as now. Wait 2 s. Log `GetHealthState`, `*(int*)(tp+0xC8)`, `+0xD0`, `*(u8*)(tp+0xD4)`.
2. `RespawnAt(clone, pos, heading, &style /*0*/)` (`0x140D68360`); log the bool.
3. Each tick for 3 s log tp `+0xC8/+0xD0/+0xD4` and health; when state is 5 write `tp+0xD4 = 1`; when
   state is 6 and `+0xD0 == 6`, write `+0xD0 = 0`.
4. Expect state 2 → 3 → 5 → 4 → 6 → 0, health = max, and on another client the body standing at
   `pos`. Repeat Kill/RespawnAt 5 times on the same clone (no new clones, no parking) to confirm the
   pool crash is gone.

If the body still does not come back: try the instant variant (`tp+0xD5 = 1` right after `RespawnAt`),
then the manual vfunc sequence of §2.3. For PvP without deaths: hook `SkipDowned` `0x141F6E410` to
return 0 for clones, keep `SetDownedHealth(hc, D)` armed, and revive with vf `+0x238`.
