# The fake RServer_Client, v2: its packet leak, and why clones never leave relevance

Static analysis of `afop_dump.exe` (image base `0x140000000`). Patterns in §5 were checked unique in
the first executable section of **both** `afop.exe` and `afop_dump.exe` at the same VA. **[code]** =
read in decompiled or disassembled code. **[inferred]** = deduced, not read. Nothing here was run in
game. Names as in `coop_live_gear.md` / `remote_gear_v2.md`: `fc` our fake `RServer_Client`, `R` the
real one (`mgr+0x10`), `ca = *(client+0xA0)` a client's own agent, `W` the world-replication object
passed to `0x1409EFD70` / `0x140929510` (its `*W` is the world, phase key `*(u32*)(*W+0xD8)`).

## 0. Summary

- **Leak [code].** Every server tick the world pushes the per-client streams it built (cell
  broadcasts, owner-only buckets, create messages) into `client+0x668` with `0x1409D2810`. The only
  function that empties that list is `0x1409D2250`, and its only caller is the offline manager's
  flush `0x1409549C0` (vtable `0x1458E2468` slot 3), which drains **`mgr+0x10` only** and hands the
  result to the in-process pipe `mgr+0x45D8`. Our `fc` is in the world's client list (so it gets
  packets) but is not `mgr+0x10` (so nothing drains it).
- **Packets are refcounted pooled blocks [code]**: 0x400 bytes, vtable `0x1460919B8`, `+0x08`
  refcount, `+0x0C` used bytes (≤ 1000), `+0x10` data, `+0x3F8` next block (refcounted). The list
  `client+0x668` is `{Block** data; u32 count (+0x670); u32 cap|inlineFlag (+0x674)}` and holds one
  reference per entry. Release = `if (InterlockedDecrement(&b->ref) == 0) b->vt[0](b, 1)`; the dtor
  `0x143090E00` walks `+0x3F8` and returns each block to the pool `0x14981EE30` (`0x143093D00`).
- **Safe drain (recommended):** each tick, on the server thread (our `WorldOwner::Tick` hook, after
  the original), call the game's own flush for `fc` and drop the result:
  `Block* head = 0; 0x1409D2250(fc, &head); release(head);`. This is exactly what `0x1409549C0` does
  for `R`, minus the hand-off to the pipe. It also drains the two other per-flush queues of the
  client (`+0x910`, `+0x920`, §1.3). Lighter alternative: `0x1409B75F0(fc+0x668)` (release all, count
  = 0), but it leaves `+0x910` / `+0x920` growing.
- **Relevance [code]: player agents are always relevant to every client.** The agent ctor
  `0x140C54FC0` sets `*(u8*)(agent+0xAB8) = 1` when `*(int*)(agent+0x514) == 2` (player). The per-tick
  replication pass `0x140905C80` then files such an agent in the **global cell** `0x7FFFFFFF`
  (`0x14094E060`) instead of the 50 m grid cell of its position, and both cell queries used by the
  relevance pass (radius `0x140950720`, group `0x140950370`) **always append cell `0x7FFFFFFF`**. So a
  player agent is never in a client's "left" list, whatever the distance. That is why the 738 m
  teleport (`AwayFrom`: radius × 1.5 + 100) removed nothing. The group path `0x1408FE0A0` is not the
  cause.
- **Recommended native re-stream (§3, R1):** clear `clone+0xAB8` (server thread), teleport the clone
  ≥ 500 m away on X, wait for the replica to go, re-dress, teleport back, set `+0xAB8 = 1` again. With
  the flag clear the clone is filed by position like any NPC, and the normal left → destroy message →
  entered → create message (fresh snapshot) path runs. Alternative without a teleport (R2): queue the
  clone's GUID on `R`'s left list with `0x140968630`, then **one tick later** erase it from `R`'s
  known set with `0x1404AD8E0`.

## 1. Problem 1: the packet list of a server client

### 1.1 Producers [code]

| function | what it pushes into `client+0x668` | called from |
|---|---|---|
| `0x1409D2810(client, BitStream*)` | one packet made from a stream (`0x1409C0390` compresses it with the client's GUID dictionary `client+0x630`, `0x143094650` takes the block chain `bs+0x20`) | world tick `0x1409EFD70` (for every entry of `world+0x8B30`: `+0x10` stream and the `+0x18` list), manager flush `0x1409549C0` (for `R` only), `0x1409A4FE0` |
| `0x1409D6620(client, NetEvent*)` | one packet with one serialized event | `0x1409D2600` (from AddClientAgentToWorld `0x1408FB510`), `0x14092B2A0`, `0x140914780`, `0x1409833B0`, `0x140983F50`, … |
| `0x1409D2250(client, Block** out)` | one closing packet (event id `*(u16*)0x148DCB084`) before it drains | `0x1409549C0` only |

`world+0x8B30` (0x70-byte entries, `+0` client, `+0x10` stream, `+0x18/+0x20` stream list) is filled
by the relevance pass (`0x1408FD510(W, client, cell+0x38)` for every cell the client sees, plus the
per-agent streams of filtered agents) and by the owner-only sender `0x14101A030` (`0x1408FD4C0`).
`0x14090E570` removes entries of clients that left `W+0x8B40`. The client list `W+0x8B40` (count
`+0x8B48`) is rebuilt every tick by `0x1409EA420` from the phase member list
(`*(rs+0x118)` entry `+0xD0`, resolved with `0x141060610(rs, guid)`). Our `fc` is in it, so the world
builds a full replication stream for the clone's own view and pushes it into `fc+0x668` every tick
(create messages for every agent near the clone included). That explains a growth rate that depends
on what is around the clone (5 → 247 → 335 in 20 s).

Locking: producers take the benaphore `{HANDLE sem at client+0x620, int count at +0x628}` (enter =
`lock xadd +0x628`, wait `0x14329EFB0` if it was non-zero; leave = `lock xadd -1`, `ReleaseSemaphore`
`0x1432F5740` if it was not 1). The drain `0x1409D2250` does **not** take it; the game calls it on the
same thread as the world tick.

### 1.2 The drain `0x1409D2250(client, Block** out)` [code]

```
if (client+0x610) { if (!client+0x739) { +0x739 = 1; set reason string +0x740; +0x4A = 0 } return 0; }  // closing: nothing drained
0x1409A4FE0(client);                          // §1.3: destroy list -> one more packet
bs = BitStream(); bs.Begin(*(u16*)0x148DCB084); push packet(bs) into +0x668
head = first packet; chain every packet behind the previous one through block+0x3F8 (refcounted)
*out = head (+1 ref)
if (client+0x8E8) { write client+0x7D0 to the connection log (global 0x14981FB90); +0x7D8 = 0 }   // "log_connections" config
0x1409B75F0(client+0x668);                    // release every list ref, count = 0
return 1;
```

The manager flush `0x1409549C0(mgr)` then does `mgr+0x45D8->vt[0](pipe, &head(+1 ref))` and releases
its own `head` ref. With no pipe, releasing `head` frees the whole chain (dtor `0x143090E00` walks
`+0x3F8`).

`0x1409B75F0(list)`: for i = count-1..0: release `data[i]`; `count = 0`. Capacity is kept.

### 1.3 Other per-client queues

| field | filled by | drained by | grows on `fc`? |
|---|---|---|---|
| `+0x668/+0x670` packets | §1.1 | `0x1409D2250` | **yes, every tick** (the measured leak) |
| `+0x910` set of 16-byte GUIDs "created this flush" | end of `0x1409D1C80` (create message), under benaphore `+0x8F0` | `0x1409A4FE0` (frees it) | yes, one entry per agent entering the clone's view |
| `+0x920/+0x928` set of GUIDs "left" | `0x140968630(client, list)` (benaphore `+0x900`), from the left diff `0x1409A6E70` | `0x1409A4FE0`: every GUID not in `+0x910` goes into one destroy event (id `*(u16*)0x148DCB094`) pushed with `0x1409D2810`; both sets freed | yes, one entry per agent leaving the clone's view |
| `+0x7D0/+0x7D8` connection log | `0x1409D2810` / `0x1409D6620` when `+0x8E8` | `0x1409D2250` | only with the `log_connections` config (`+0x8E8` copied in the ctor) |
| `+0x630` GUID dictionary of the packet compressor | `0x1409C0390` | client dtor only | bounded by the distinct GUIDs ever sent (same for `R`) **[inferred]** |
| `+0x708/+0x718` double-buffered incoming events | manager Update `0x1409E8F80` (events received from the pipe, `mgr+0x10` only) | client state machine | no (nothing is ever received for `fc`) |

All of these are released by the client dtor body `0x1408C2950` (it calls `0x1409C8A10(+0x668)`).
Not checked: per-connection queues of the net manager for the connection we registered with
`0x140E163E0` (the manager's `0x140F5D9A0(net, conn)` is called for `R` only, in `0x1409E8F80`).
Log the drained count for a few minutes to be sure nothing else rises (§4, T1).

### 1.4 Recipe (server thread, our `WorldOwner::Tick` hook, after the original)

```cpp
using Drain_t = bool(__fastcall *)(uintptr_t client, void **out);   // 0x1409D2250, pattern §5
for (auto &clone : gClones) {
    if (!clone.client) continue;
    if (*(uint8_t *)(clone.client + 0x610)) continue;              // closing: the game would not drain either
    void *head = nullptr;
    gDrain(clone.client, &head);                                    // count before/after for the trace
    if (head && _InterlockedDecrement((volatile long *)((char *)head + 8)) == 0)
        (*(void (__fastcall **)(void *, int))*(void **)head)(head, 1);   // 0x143090E00, frees the chain
}
```

- Thread: the server thread (TLS realm 3), the same one that runs `0x1409EFD70` and `0x1409549C0`.
  `0x1409A4FE0` creates a net event through the realm table (`0x1498B0510` on realm 3), so do not
  call it from the render thread.
- The original `WorldOwner::Tick` (`0x141153B20`) runs the server objects' update (`*(owner+0x40)`
  vt `+0x08/+0x10/+0x18`), which contains the world tick and the manager update/flush, so a call after
  it sits between two ticks **[inferred: the call path from `0x141153B20` to `0x1409549C0` was not
  traced]**.
- Wrap in `__try` like the other calls. If the pattern is not found, fall back to
  `0x1409B75F0(fc+0x668)` (pattern §5).

## 2. Problem 2: why the replica stays

### 2.1 Relevance pass `0x140929510(W)` [code]

For every client `cl` in `W+0x8B40` with `ca = *(cl+0xA0)`:

1. `K = 0x1408CC8D0(ca+0x868, &phase)` (known set for this phase: hash set of 16-byte GUIDs
   `{data, u32 count +8, u32 cap +0xC}`), `S = 0x1408CC8D0(ca+0x878, …)` (seen this pass), `E` = entered
   list (`ca+0x888` map, 0xE0 entries).
2. `cells = 0x140950720(W[2] grid, ca+0x94, *(int*)(ca+0x8A8), &cells)`: grid cells within
   `rings = (radius − 25) / 50` of the agent's cell (50 m cells, floats `0x145C3BA1C` = 50.0,
   `0x1457C4038` = 0.5), i.e. ±8 cells = ±425 m (a square), **plus cell `0x7FFFFFFF` always**.
   `0x1408FE0A0(W, ca, &cells)` adds the cells of `ca+0x748`'s group (`0x140950370`, which **also
   appends `0x7FFFFFFF`**).
3. For every cell: subscribe `cl` to the cell stream (`0x1408FD510`), and to the per-agent streams of
   the cell's filtered agents that pass `link+0x40` (0, or bit 0 and `link+8 == ca`). Then
   `0x1409A5A60` puts every agent of the cell's two lists (`cell+0x8` players, `cell+0x18` others),
   except `ca`, into `S`, and those not in `K` into `E`.
4. `0x1409A6E70(W, cl, K, S, E)`: if `|E| + |K| != |S|`, every GUID of `K` not in `S` is removed from
   `K` (`0x1404AD8E0`) and collected; `0x140968630(cl, left)` puts them into `cl+0x920`. Also, if
   `phase == *(ca+0xF0)` and `*(int*)(ca+0x8A0) > 0`, the list `ca+0x898` is queued the same way and
   emptied (only written in the agent ctor/dtor in the clear code).
5. For every agent of `E`: insert its GUID into `K`, then `0x1409D1C80(W, agent, cl)` (create).

The destroy reaches the client at the next flush: `0x1409A4FE0` turns `cl+0x920` minus `cl+0x910` into
one destroy event (§1.3). A GUID that was created in the same flush period is not destroyed.

### 2.2 How an agent is filed in a cell: `0x140905C80` (per tick, from `0x1409EFD70`) [code]

The grid is emptied every tick (`0x1409C9D40(W[2])`: every cell reset with `0x1411058F0` and recycled).
Then, per agent:

```
noFilter = !*(agent+0xB48) || *(u8*)(*(agent+0xB48)+0x40) == 0;
cell = *(u8*)(agent+0xAB8) ? 0x14094E060(grid)                 // global cell 0x7FFFFFFF
                           : 0x1409520E0(grid, agent+0x94);     // 50 m cell of the position
noFilter ? 0x141012B40(cell, agent)    // list cell+0x8 if kind 2, else cell+0x18
         : 0x1410146B0(cell, agent);   // filtered list cell+0x45C0 (+ own stream cell+0x45E0[i])
… 0x142A91FD0 / 0x142A0BDA0 / 0x142A0BDC0: the agent's messages go to that cell's streams
```

`agent+0xAB8` is set in the agent ctor `0x140C54FC0` (at `0x140C554C9`: `cmp dword [rdi+0x514], 2;
jne; mov byte [rdi+0xAB8], 1`) and zeroed earlier in the same ctor. In the server code the only reader
found is `0x140905C80` (scan of `[reg+0xAB8]` in `0x140000000..0x142000000`; the other hits belong
to other classes) **[code for the scan; "no other reader" inferred]**.

So: **every kind-2 agent (every player and every clone) sits in the global cell, which every client
queries, so it is always in `S` and never leaves.** Real co-op needs this (partners see each other
anywhere in the world). NPCs (kind ≠ 2) are filed by position and leave beyond the radius.

### 2.3 Consequences

- The re-stream of `remote_gear_v2.md` §3.2 cannot work as written for a kind-2 clone.
- The clone keeps receiving the global cell's stream, so its replica keeps getting updates while it
  is "away" (it really is 738 m away, and our client moves it back onto the pose every frame).
- For each fake client, the relevance pass also runs for the clone's own view (`fc` is in
  `W+0x8B40`). That is what fills `fc+0x668`, `+0x910` and `+0x920`.

## 3. Making our client's replica be destroyed and re-created (ranked, safest first)

### R1. NPC-style relevance for the re-stream (native path, recommended)

Server thread, our hook, after the original. `ca = *(R+0xA0)`.

```
tick 0:  *(u8*)(clone+0xAB8) = 0;                   // filed by position from the next tick on
         Teleport(clone, pos + (600 m or more on X));   // > 425 + 50 on one horizontal axis
         gReplicaOfPlayer.erase(id); stop placing / hiding that replica on the client (as today)
tick 1:  0x140905C80 files it in its far grid cell; 0x140929510 for R: not in S -> left -> R+0x920
         flush: 0x1409A4FE0 sends the destroy event; the client destroys the replica (as for any NPC that leaves)
tick 2+: wait until the replica is gone (no ShowReplica call for that replica for ~500 ms, or T3)
         re-dress the clone (no observer now)
then:    Teleport(clone, pose); next pass: entered -> 0x1409D1C80 -> create with the new snapshot
         *(u8*)(clone+0xAB8) = 1 again (any time after it is back in range; next tick it returns to the global cell,
         stays in S, nothing is sent)
```

- Why it is the safest: the agent is handled exactly like an NPC that walks out of range and back.
  Every message is native and in native order (destroy in one flush, create in a later one).
- Keep `+0xAB8 = 0` permanently instead, if clones should be culled beyond ~425 m like NPCs: then our
  client also stops paying for far players. Remote players would then pop in at the radius, as NPCs
  do.
- X is horizontal in either axis convention. The grid's cell id is `cy * stride + cx` from
  `0x141B62A10(pos)`, a square: one axis beyond 475 m is enough.
- Do not clear `+0xAB8` on the local player's agent or on `R`'s agent.
- Our client's replica bookkeeping must forget the replica **before** tick 1 (it is freed by the
  client after the destroy event); today's code already erases `gReplicaOfPlayer` and calls
  `ForgetReplicaOf` before the teleport.

### R2. Destroy + re-create in place, through the game's own sets (no teleport)

Server thread, our hook (between ticks). `guid = {kGuidTag, index}` (`*(agent+0x28)+0x18`).

```
step A (after tick N):   struct { void* data; u32 count; u32 cap; } left = { &guid, 1, 1 };
                         0x140968630(R, &left);            // R+0x920 += guid (takes benaphore R+0x900)
tick N+1:                pass: clone still in K and S -> nothing; flush: guid in +0x920, not in +0x910 -> destroy event
step B (after tick N+1): K = 0x1408CC8D0(ca+0x868, (u32*)(*W+0xD8));    // check *(int*)(*W+0xD8) == *(int*)(ca+0xF0)
                         0x1404AD8E0(K, &guid);            // returns 1 if it was there
tick N+2:                pass: clone in S, not in K -> E -> K insert + create (fresh snapshot); flush sends it
```

- Never do A and B in the same tick: the GUID would then be in `+0x910` and the destroy suppressed
  (only a second create would reach the client, see R3).
- Between N+1 and N+2 the server still sends the clone's global-cell updates to the client, which no
  longer has the replica **[inferred: client handling of updates for an unknown GUID not read; it is
  also what happens to updates in flight for any NPC that leaves]**. Re-dress the clone at step B,
  before tick N+2, so the create carries the new items.
- `left.cap` with the inline flag clear and `data` pointing to our own GUID is fine:
  `0x140968630` only reads `data` and `count` **[code]**.
- `0x1404AD8E0` and `0x1408CC8D0` have no unique pattern; resolve them from their call sites (§5).
- `W` / the world: `0x140929510` uses `*W + 0xD8`; `CreatePlayerAgent` got `world + 0xD8` from the
  world we pass to `AddToWorld` (`0x141D76260(rs, client+0x650)`). Use that world, and check the phase
  against `ca+0xF0` before calling: `0x1408CC8D0` **adds** a map entry for an unknown phase.

### R3. Erase from the known set only (create without destroy) — not recommended untested

`0x1404AD8E0(K, &guid)` alone: the next pass sends a second create for a GUID the client already has
(`|E| + |K| == |S|`, so no left list). Whether the client's dispatcher (VMProtect'ed) replaces the old
replica, ignores the create, or builds a duplicate was not read. The `+0x910` rule in `0x1409A4FE0`
(no destroy for a GUID created in the same flush) suggests the client tolerates a create for a known
GUID **[inferred, weak]**. Test only after R1 / R2.

### R4. Visibility filter `link+0x40` (no teleport) — riskier

`link = *(clone+0xB48)` (player link, ctor `0x1408B49E0`: `+0x08` owner agent, `+0x38` client, `+0x40`
u16 flags, zeroed). With `*(u8*)(link+0x40) = 1` the clone moves to the cell's filtered list
(`0x1410146B0`) and is in no client's `S` (bit 0 + `link+8 == ca` is only true for its own fake
client), so it leaves → destroy; back to 0 → entered → create. Same native messages as R1, but other
readers of `link+0x40` (the ~70 player functions that follow `agent+0xB48`) were not checked, and
`0x1409D1C80` also skips its create while the flag is set.

### Not recommended

- Closing the clone's client (`0x14092AE20`, enter 13): it writes the agent's progress back into the
  character data and removes the agent for good (remote_player.md §1.3).
- `ca+0x898` as a "forced left" list: only the agent ctor/dtor write it in clear code, so its array
  semantics (inline storage at `ca+0x8B3`) are not known well enough to append to it. R2 reaches the
  same function (`0x140968630`) directly.

## 4. One in-game test

Run R1 once on one clone, with the drain (§1.4) on.

| # | thread | where | log | expect |
|---|---|---|---|---|
| T1 | server | our hook, around `0x1409D2250(fc)` | `*(u32*)(fc+0x670)` before (every 10 s: also max), `*(u32*)(fc+0x928)`, return value, `head != 0` | before: a few per tick (not growing); after: 0; no crash |
| T2 | server | our hook, right before step "tick 0" | `*(u8*)(clone+0xAB8)`, `*(int*)(ca+0x8A8)`, clone and `ca` positions | `+0xAB8 == 1`, radius 425 |
| T3 | server | MinHook `0x140968630(client, list*)` (pattern §5) | `client == R`?, `*(u32*)(list+8)`, each GUID | one call with `client == R` and the clone's GUID `{kGuidTag, index}` one tick after the teleport |
| T4 | server | MinHook `0x1409D1C80(W, agent, client)` | `agent == clone && client == R`, time | one call after the teleport back (fresh create), none while away |
| T5 | client | existing `ShowReplica` trace / `PlayerOfReplica` | replica pointer per player, last time seen | old replica stops being seen within ~0.5 s after T3; a **new** pointer appears after T4, wearing the new items |
| T6 | client | `0x143708460` entry (replica creation, coop.md §3) | `msg+0x268` kind, `*(u32*)(msg+0x2B0)` item entries | one call with kind 2 after T4, entries = the new look |

Reading it: no T3 → `+0xAB8` did not take effect (check T2, and that the clone moved in the server's
view: `clone+0x94`). T3 but the replica stays → the client did not apply the destroy for a kind-2
replica (then try R4 or look at the client's destroy handler). T4 but no new replica / duplicate →
note it for R3.

## 5. Addresses and patterns

| what | VA | pattern / how to resolve |
|---|---|---|
| client drain `(client, Block** out)` → bool | `0x1409D2250` | `41 55 41 57 B8 D8 45 00` |
| list release-all `(TArray*)` | `0x1409B75F0` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 8B 41 08 48` |
| push stream as packet `(client, BitStream*)` | `0x1409D2810` | `40 53 55 B8 C8 45 00 00` |
| push event as packet `(client, NetEvent*)` | `0x1409D6620` | (read only) |
| destroy-list flush `(client)` | `0x1409A4FE0` | `40 57 41 54 B8 98 46 00` |
| queue left GUIDs `(client, {GUID* data; u32 count}*)` | `0x140968630` | `40 53 48 83 EC 40 48 89 6C 24 58 48 8D 99 00` |
| GUID set remove `(set*, GUID*)` → bool | `0x1404AD8E0` | no unique pattern: rel32 of the `E8` at `0x1409A7046` = left diff `0x1409A6E70` + `0x1D6` |
| known-set map find-or-add `(map*, u32* phase)` → set* | `0x1408CC8D0` | no unique pattern: rel32 of the `E8` at `0x1409295A0` = relevance pass + `0x90` |
| left diff `(W, client, K, S, E)` | `0x1409A6E70` | `4C 8B DC 4D 89 4B 20 4D 89 43 18 49 89 53 10 49 89 4B 08 55 56 49` |
| relevance pass `(W)` | `0x140929510` | `4C 8B DC 49 89 4B 08 55 57 41 54 41 55 49 8D AB` |
| per-tick agent filing / replication `(W)` | `0x140905C80` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC 40 48 8B D9` |
| global cell get-or-create `(grid)` | `0x14094E060` | `48 89 5C 24 18 56 48 83 EC 20 48 8B D9 C7` |
| grid cell by position `(grid, pos*)` / grid reset `(grid)` | `0x1409520E0` / `0x1409C9D40` | (read only) |
| cell queries `(grid, pos*, int radius, list*)` / `(grid, group, list*)` | `0x140950720` / `0x140950370` | (read only) |
| offline manager flush (vtable `0x1458E2468` slot 3) | `0x1409549C0` | `48 8B C4 53 48 83 EC 50 48 89 68 18` |
| world server tick `(W)` | `0x1409EFD70` | called from `0x14115A310` |
| world client list rebuild `(W)` | `0x1409EA420` | (read only) |
| client dtor body | `0x1408C2950` | (read only) |
| packet block vtable / dtor / pool | `0x1460919B8` / `0x143090E00` / `0x14981EE30` | |
| `WorldOwner::Tick` | `0x141153B20` | `48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8D 4C` (as in `server_world.cpp`) |

Offsets: client `+0x610` closing, `+0x620/+0x628` packet benaphore, `+0x630` GUID dictionary,
`+0x668/+0x670` packets, `+0x7D0/+0x7D8` log, `+0x8E8` log_connections, `+0x8F0` / `+0x900`
benaphores, `+0x910` created set, `+0x920/+0x928` left set. Agent `+0xAB8` always-relevant (kind 2),
`+0x868` known sets by phase, `+0x878` seen set, `+0x888` entered, `+0x898/+0x8A0` extra left list,
`+0x8A8` radius, `+0xF0` phase, `+0xB48` player link (`+0x40` visibility flags, `+0x08` owner agent).
