# Remote players as co-op guests: native look and inventory requests

Static analysis of `afop_dump.exe` (image base `0x140000000`), same build and names as `coop.md`,
`coop_live_gear.md`, `remote_appearance.md`, `clone_character.md`. **[code]** = read in decompiled or
disassembled code. **[inferred]** = deduced, not read. Nothing here has been run in game.

```
A    server agent (real player or clone)     S   = *(A+0x1F8)  customization component (vt 0x14597B770)
inv  = *(A+0x210)  server inventory (vt 0x14590B070)       rep = *(A+0x7A8)  the agent's replicator
L    = *(conn+0x210) login/character data, C = *(L+0x3E0), P = Field(C+0x430) profile
U    = *(S+0xF8)  unlock lists (state meta 0x1499A1DA8)
iid  = item instance GUID = *(u128*)(*(item+0x10)+0x18)    tid = item type GUID = *(u128*)(type+0xC8)
```

## 0. Summary

- **Every look/inventory change of a player is a request message that the owning client queues on
  its own agent's replicator, addressed to that agent** (`0x142A7BD90` create, fill replicated
  fields, `0x142A7C5D0(rep, &rep+0x2F8, msg)` queue) **[code]**. On the server the same message
  type has exactly one handler per replicator, registered in a map at **`rep+0xA0`** keyed by the
  meta id `*(u16*)(meta+0xD4)` (`0x142A7BB40`) **[code]**. The customization component `S`
  registers 28 handlers (§1.1), the server inventory 8 (§1.2).
- **Inbound path:** a client's replication data is unpacked per target agent by `0x142A74850`
  (called only from VMProtect code `0x14F5A9640`), which builds a 0x50-byte **receive context**
  (`0x142A48320`, §2.2) and calls the dispatcher **`0x142A73B80`**. For each event message it
  checks "from remote" (`ctx+0x44`), runs an optional validator from `rep+0xE0`
  (`0x142A604E0`), then calls `handler->vt[0](handler, &ctx, msg)` and finally deletes the
  message (`msg->vt[0](msg,1)`) **[code]**. The sending client is only identified by
  `ctx` (source GUID = its agent GUID); handlers find "their" client through the agent, not the
  connection.
- **Injection is therefore simple and native:** on the server thread, create the message with the
  game's factory `0x142A7BD90(rep, meta)`, write the fields, build the context, call
  `0x142A604E0`, look up `rep+0xA0` and invoke the handler, delete the message (§3). No transport,
  no fake packets, no queue on the fake `RServer_Client`. Cost: one allocation per request.
- **Validation is inside the handlers** (§4): items are looked up by **instance GUID** and must
  sit in one of the guest's own pouches; vanity overrides, outfits and transmogs must be in the
  guest's unlock lists `U`. Two handlers **crash on bad input** (feature `0x140D0A010` and gear
  equip with an unknown iid), so pre-check.
- **Profile writes go to the agent's own `L`** (`A+0xB48 → +0x38 → +0x08 → +0x210`). With
  `gOwnCharacters` (private `L'` per clone, `clone_character.md` §6) every handler is safe to
  call. **Never inject for a clone that fell back to the real `L`** (`LinkToReal` `*shared`).
- **Items for a guest:** in co-op the server is authoritative. The guest's save is read once
  (login → `L` → `InventoryLoad`); every later item or unlock is created *on the server* by game
  code (`AddItem` with a reason, `GrantItemOrUnlock 0x14114DC20`, `GrantOutfit 0x140D08BD0`,
  `GrantVanity 0x140D08D80`). The host never "learns" items from a guest. So our server grants the
  remote player's items/unlocks to the clone with those native functions, then injects the
  wear request (§5).
- **Body/gender:** the native gender request `0x140D0A280` is our `SetIsMale` plus pronoun
  (`S+0x58 +0x48`, `A+0x208`) and `0x140D23E20` (character-data sync job, agent vt+0x318). Observers
  rebuild through the same state callback either way, so the request is *not* safer for a shown
  agent. The game itself only sends it from VMProtect'ed code (creator). Keep body changes on the
  re-stream path (§6).
- **Recommended API (§7), most confident first:** R1 outfit / vanity override / transmog requests
  (state only), R2 feature request for selectable feature slots, R3 gear equip request
  `0x140B3CED0`, R4 facial request, R5 gender (re-stream only). §8 gives one in-game test.

## 1. Request catalog

All metas are globals holding the meta pointer; `meta+0xD4` = u16 id, `meta+0xB8` = 1,
`meta+0xBC` = audience mask (4 for the requests read: owner direction). Names are ours (the meta
name strings are "Unknown" in this build). Message objects: `+0x00` vtable, `+0x18` meta, fields
from `+0x20` in the replicated-field form `{+V-0x10 parent*, +V-8 u8 dirty, +V value}` **[code]**.
"Builder" = client function that creates and queues the request.

### 1.1 Customization component `S` (registered in `S` ctor `0x140C55970`, handler `(S, msg)` unless noted)

| request | meta global | server handler | client builder | fields | what the handler does |
|---|---|---|---|---|---|
| **gender** | `0x1499A1668` | `0x140D0A280` | VMP only (`0x14F514FE0`, `0x1515FD200`) | `+0x30` u8 isMale, `+0x48` int pronoun | only if differs from `A+0x204/+0x208`: `S+0x58` `+0x60`/`+0x48` (dirty, MarkDirty), `A+0x204/+0x208`, `0x140D23E20(S)`, profile `0x14103E670(P,isMale,&pronoun)` |
| **feature** (mirror: hair, tattoos, warpaint…) | `0x1499A1688` | `0x140D0A010` | `0x143738650(cc,&slot,u8)` (msg factory `0x143688540`, queue `0x143697BB0`) | `+0x30` u8 useDefaults, `+0x48` int slot (0x10..0x1F, 0x20 = all), `+0x60/+0x68` iid | if `+0x60` low qword ≠ 0: `item = 0x1428D9960(inv,&iid)`; **`inv->vt+0x58(inv,item,1)` with no null check**; then slot 0x20 → randomize gender + all slots + facial presets, else `0x141D59D70(S,&slot,useDefaults,0)` and equip its pick; `0x140D23E20(S)`; profile gender write |
| **facial value** | `0x1499A0D30` | `0x140D0CFB0` `(S, ctx, msg)` | `0x143807FE0(cc,&type,v)` (node SetFacialCustomizationValue), batch `0x143738290` | `+0x30` int type (0..0x11), `+0x48` float | `SetFacialValue 0x140D710C0` (state `S+0x50`, profile `0x1410E1410`); reply ack meta `0x1499A0CC8` to the sender (`0x142A0AA90`) |
| **vanity override** (outfit piece) | `0x1499A2310` | `0x140D0AED0` | `0x1438061D0(cc,type)`, also from `0x143806470` | `+0x30/+0x38` tid | §4.2; `S+0x60[key] = tid`; profile `0x1411451B0` |
| clear override key | `0x1499A23B0` | `0x140D0C600` | `0x143807B90(cc,&key)`, `0x143806470` | `+0x30` u8 key | `S+0x60[key] = null`; profile `0x1411451B0` |
| **transmog** | `0x1499A2270` | `0x140D0B2B0` | `0x143806470(cc,type,&tint,&int)` | `+0x30` tid, `+0x50` GUID material/tint, `+0x70` int | §4.3; `S+0x68[type+0xE8] = {tid, tint, int}`; hair/head fix `0x140D83610` for slots 1/0x12/0x20; profile `0x141145250/0x1411452D0/0x141145350` |
| clear transmog | `0x1499A23E0` | `0x140D0C6F0` | `0x143807CB0`, `0x143806470` | `+0x30` tid | `S+0x68[type+0xE8] = null` if it holds tid; profile `0x141145250` |
| **outfit** | `0x1499A1028` | `0x140D0A970` | `0x143806080(cc,outfit)` (OutfitApply) | `+0x30/+0x38` outfit GUID (`outfit+0x90`) | §4.4 |
| banshee override / pattern / decal | `0x1499A22B8` / `0x1499A22E8` / `0x1499A2290` | `0x140D0B5A0` / `0x140D0B120` / `0x140D0A7D0` | `0x143806B90` / – / – | `+0x30` tid, `+0x50` u8 | `S+0x70` (see `mounts.md`) |
| banshee slot clear | `0x1499A2398` | `0x140D0C890` | `0x143807E30` | `+0x30` u8 key, `+0x48` u8 part 1..3 | `S+0x70[key]` part = null |
| vanity kinds 5 / 6 / 7 | `0x1499A2330` / `0x1499A2340` / `0x1499A2350` | `0x140D0A4F0` / `0x140D0A660` / `0x140D0A380` | `0x143805CA0` / `0x143805DE0` / `0x143805B60` | `+0x30` tid | must be in `U+0xF0` / `+0x130` / `+0x170`; writes `S+0x78` `+0x30` / `+0x50` / `+0x70`; profile `0x141145030` / `0x1411450B0` / `0x141144FB0` |
| vanity kind 6 (other) | `0x1499A2370` | `0x140D0B730` | `0x143806D10` | `+0x30` tid | `0x140D08D80` + `S+0x78+0x50` |
| clear `S+0x78` `+0x30` / `+0x50` / `+0x70` | `0x1499A2410` / `0x1499A0C70` / `0x1499A0C90` | `0x140D0B920` / `0x140D0B9E0` / `0x140D0B860` | `0x1438070D0` / `0x1438071B0` / `0x143806FF0` | none | |
| "seen" flags on unlocks | `0x1499A0E40`, `0x1499A0DF8`, `0x1499A0F58`, `0x1499A0E88`, `0x1499A0ED8`, `0x1499A0F10`, `0x1499A1078` | `0x140D0C0E0`, `0x140D0C300`, `0x140D0C490`, `0x140D0BC60`, `0x140D0BDD0`, `0x140D0BAA0`, `0x140D0BF90` | `0x143807720` … `0x1438075F0` | GUID (and int) | clear `+0x50` "new" in `U` lists, account writes `Field(L+0x3D0)→+0xC0` |
| misc | `0x1499A1058` / `0x1499A0DC0` | `0x140D0C5F0` / `0x140D09D90` | `0x143807AB0` / – | none | not read in detail |

### 1.2 Server inventory (registered in `0x140A27CD0`, handler `(inv, ctx, msg)`)

| request | meta | handler | fields | what it does | reply |
|---|---|---|---|---|---|
| **equip / unequip** | `0x1499A2220` | **`0x140B3CED0`** | `+0x30` iid, `+0x50` u8 equip | `item = 0x1412F80A0(itemMgr,&iid)` (global by id); `want = !IsEquipped(inv,item)` (`0x1428F68F0`); if `msg+0x50 == want`: equip `0x140AD7E80(inv,item,send=0)` or unequip `0x140C13B70(inv,item,0)` | **equip-state `0x1499A2248`** (`+0x30` description or `+0x150` iid if unknown, `+0x170` = want, `+0x188` = success), queued with `0x142A7C5D0` = cell broadcast |
| discard | `0x1499A20B0` | `0x140B3CA40` | `+0x30` iid | `RemoveItem 0x140ACE640(inv,item,reason 0x30)` | `0x1499A2070` to sender |
| use/consume (reason 0x37) | `0x1499A2348` | `0x140B3F7C0` | `+0x30` iid | `0x1428E1350` find, `0x140C113B0(inv,item,ctx 0x37)` | `0x1499A2338` |
| move (reason 0xD/0xE) | `0x1499A22C8` | `0x140B42520` | `+0x30` iid, `+0x50` u8 | stash-like move | `0x1499A2288` |
| reason 0x3A action | `0x1499A2170` | `0x140B3C380` | `+0x30` iid | `0x140AAB840` / `0x140BD43C0` | `0x1499A2148` |
| `0x142967D70(inv,item,0)` | `0x1499A23B8` | `0x140B40D20` | `+0x30` iid | | `0x1499A2388` |
| mark seen | `0x1499A2258` | `0x140B3CDF0` | list of iids at `+0x20` | `0x140AD7EF0` | – |
| int request | `0x1499A0C98` | `0x140B40F10` | `+0x30` int | `0x1429392A0(inv,&int)` | `0x1499A2418` |

The gear equip request's client builder is only in VMProtect code (`0x1522CCBD0`) **[code]**.

## 2. Dispatch and the inbound path

### 2.1 Registration [code]

`0x142A7BB40(rep, u16* metaId, handlerObj, rep+0xA0, rep+0xB0)`: replaces any previous handler for
that id in the map `rep+0xA0` (entries `{u16 key; void* handler}`, 0x10 B; count `+0x08`, capacity
`+0x0C`; lookup `0x142A6AAB0(map, u16*)` → index or -1) and records it by type in `rep+0xB0`.
Handler objects are 0x60-byte functors: `vt[0]` = invoke `(h, ctx*, msg)` → `*(h+0x50)(*(h+0x58)
/*owner, e.g. S*/, h+0x10 /*{fn, this-adjust}*/, &args)` → `fn(owner, msg)` or `fn(owner, ctx, msg)`
(thunks `0x140C4D510` 2-arg, `0x140C4D490` 3-arg). One handler per meta per replicator.

### 2.2 Inbound path (real client)

```
client (owner): request builder → 0x142A7BD90(rep, meta) → fields → 0x142A7C5D0(rep, &rep+0x2F8, msg)
                → entry {+0x18 target GUID, +0x28 source GUID = rep+0x2F8, +0x40 msg, +0x48 seq} on rep+0x60
                (and the in-process link rep+0x2D0 → 0x142A86510 for registered types, coop_live_gear §3)
... transport ... server: OfflineClientManager::Update 0x1409E8F80: CreateNetEvent(id) → 0x141E37610
                deserialize → client+0x718 (double buffer, lock +0x708, parity +0x710)   [coop.md]
... event processing: in VMProtect code (consumer of +0x718 not found in clear code)
0x14F5A9640 (VMP) → 0x142A74850(netsys, block /*0x68 B per target agent*/, …)
   rep = 0x142A6EA40(*(netsys+0x58), &block+0x30 /*target GUID*/, 0)   (or *(…+0x90) if block+0x58)
   0x142A48320(netsys, &ctx, block, now, fromRemote)                    build the context
   0x142A73B80(netsys, rep, &ctx, block, 0)                             dispatch
      list block+0x20 (state deltas) → rep+0x100 state map, vt+8
      list block+0x10 (events), per 0x50-B entry {+0x18 target, +0x28 source, +0x40 msg, +0x48 seq}:
         ctx.source = entry+0x28, ctx.target = entry+0x18, ctx.seq = entry+0x48
         skip unless (source != target) or (ctx+0x44 != 0 && meta+0xB8 == 1)   // requests need ctx+0x44 = 1
         rep+0x320 = ctx[4] (if changed and rep+0x308 == 1: 0x1404267C0(rep)); rep+0x328 = ctx[7]
         i = 0x142A6AAB0(rep+0xA0, &meta+0xD4)
         if (i != -1 && 0x142A604E0(rep, &ctx, msg)) h->vt[0](h, &ctx, msg)
   then every event message is deleted (msg->vt[0](msg,1)) unless it is a reliable state-like type
   (meta+0xB8 == 1 && (meta+0xBC & 0xE3)) — requests have 0xBC = 4, so they are deleted
```

`0x142A604E0(rep, ctx, msg)`: if `rep+0x308 != 1` and (`ctx+0x44 != 0` or `rep+0x308 != 0`), look
up a validator in `rep+0xE0` and return its `vt+0x18(v, ctx, msg)`; otherwise true **[code]**. No
registration into `rep+0xE0` was found for these metas (search limited; **[inferred]** none).

**Receive context** (0x50 B, built by `0x142A48320`) **[code]**:

| off | meaning |
|---|---|
| +0x00 | source GUID (sender's agent GUID) |
| +0x10 | target GUID (replicator the block is for) |
| +0x20 | send time (`block+0x48`), copied to `rep+0x320` |
| +0x28 / +0x30 | local time delta / latency |
| +0x38 | `block+0x50`, copied to `rep+0x328` |
| +0x40 | u16 sequence |
| +0x44 | u32 **from remote** (1 for client traffic, 1 in the in-process link) |
| +0x48 | u8 `block+0x5D` |

Handlers that answer the sender (facial ack, inventory results) copy `ctx+0x00` and `ctx+0x40` into
a reply entry and queue it with `0x142A0AA90(rep, entry)` (rep+0x60, lock `rep+0x338`).

### 2.3 Thread and realm

Handlers pick their realm from the thread: `tls[tls_index]+0x3E0 == 3` → server realm
`0x1498ADBC0`, else client `0x1498ADBB8` (item DBs `+0x218`, feature config `+0x448`, outfit DB)
**[code]**. They must run on the server thread. Our `WorldOwner::Tick` hook is on that thread and
is where the native dispatch also runs (server net update) **[inferred]**.

## 3. Injection: "as if received from the clone's client"

Our fake `RServer_Client` has no transport, so nothing reaches `+0x718` or `0x142A74850` for it.
Do what `0x142A73B80` does for one message (server thread, clone agent `A` with private `L'`):

```cpp
struct ReceiveContext { uint64_t source[2], target[2]; int64_t sendTime, localDelta, latency, extra;
                        uint16_t seq; uint16_t pad; uint32_t fromRemote; uint8_t flag; uint8_t pad2[7]; }; // 0x50
static_assert(sizeof(ReceiveContext) == 0x50);
using MsgCreate_t = uint8_t *(__fastcall *)(uintptr_t rep, uintptr_t meta);            // 0x142A7BD90 (E9 stub in the dump)
using MapFind_t   = int(__fastcall *)(uintptr_t map, const uint16_t *id);              // 0x142A6AAB0
using Validate_t  = bool(__fastcall *)(uintptr_t rep, ReceiveContext *, uint8_t *msg); // 0x142A604E0

template <class Fill> bool InjectRequest(uintptr_t A, uintptr_t metaGlobal, Fill fill) {
    const uintptr_t rep = *(uintptr_t *)(A + 0x7A8), meta = *(uintptr_t *)metaGlobal;
    if (!rep || !meta) return false;                              // meta not created yet: game never used it
    uint8_t *msg = MsgCreate(rep, meta);
    if (!msg) return false;
    fill(msg);                                                    // values only; dirty flags are irrelevant here
    ReceiveContext ctx {};
    memcpy(ctx.source, (void *)(rep + 0x2F8), 16);                // the agent sends to itself
    memcpy(ctx.target, (void *)(rep + 0x2F8), 16);
    ctx.sendTime = *(int64_t *)(rep + 0x320);                     // leave rep's bookkeeping unchanged
    ctx.extra    = *(int64_t *)(rep + 0x328);
    ctx.fromRemote = 1;
    bool done = false;
    if (Validate(rep, &ctx, msg)) {
        const int i = MapFind(rep + 0xA0, (const uint16_t *)(meta + 0xD4));
        if (i != -1) {
            void **h = *(void ***)(*(uintptr_t *)(rep + 0xA0) + 8 + i * 0x10);
            using Invoke_t = void(__fastcall *)(void *, ReceiveContext *, uint8_t *);
            ((Invoke_t)(*(void ***)h)[0])(h, &ctx, msg);
            done = true;
        }
    }
    using Delete_t = void(__fastcall *)(uint8_t *, int);
    ((Delete_t)(*(void ***)msg)[0])(msg, 1);                      // as 0x142A74850 does
    return done;
}
```

Wrap the call in `__try` like the rest of `player_clone.cpp`. A crash inside is a crash of the
server thread state, so do the pre-checks of §4 instead of relying on SEH.

Fill examples (field offsets from §1):

```cpp
// gear or any pouch item: equip request (inventory handler)
InjectRequest(A, base+0x99A2220, [&](uint8_t *m){ memcpy(m+0x30, iid, 16); m[0x50] = 1; });
// feature (selectable slot): native mirror request
InjectRequest(A, base+0x99A1688, [&](uint8_t *m){ m[0x30] = 0; *(int*)(m+0x48) = slot; memcpy(m+0x60, iid, 16); });
// vanity override / outfit / transmog
InjectRequest(A, base+0x99A2310, [&](uint8_t *m){ memcpy(m+0x30, tid, 16); });
InjectRequest(A, base+0x99A1028, [&](uint8_t *m){ memcpy(m+0x30, outfitGuid, 16); });
InjectRequest(A, base+0x99A2270, [&](uint8_t *m){ memcpy(m+0x30, tid, 16); memcpy(m+0x50, tint, 16); *(int*)(m+0x70) = n; });
// facial / gender
InjectRequest(A, base+0x99A0D30, [&](uint8_t *m){ *(int*)(m+0x30) = type; *(float*)(m+0x48) = v; });
InjectRequest(A, base+0x99A1668, [&](uint8_t *m){ m[0x30] = isMale; *(int*)(m+0x48) = pronoun; });
```

Fallback (equivalent, less general): call the handler function directly (`0x140D0AED0(S, msg)`,
`0x140B3CED0(inv, &ctx, msg)`, …). The map route is preferred: it checks that this replicator
really registered that handler and runs the game's validator hook if one exists.

Replies (facial ack, inventory results) are owner-only and land in the fake client's packet list;
drain it as in `fake_client_v2.md` §1.4. 18 facial requests = 18 acks.

## 4. What each handler validates (and where it crashes)

### 4.1 Item-based requests [code]

- **Feature `0x140D0A010`**: `0x1428D9960(inv, &iid)` = registry lookup by iid
  (`0x1423BF100(*(agent->vt+0x108)+0xD0 …)`), then the item's pouch `type+0x12C` must be `< 0x10`
  and the item must be in **that pouch of this inventory** (`0x1423BEE80`). **If it returns 0 the
  handler still calls `inv->vt+0x58(inv, 0, 1)`** → `0x1428AB9C0(inv, 0)` → null dereference. Inject
  only an iid that is in pouch 9 of the clone. Then `0x141D59D70(S,&slot,useDefaults,0)`: returns 0
  when the slot **is** in the realm's selectable list `*(realm+0x448)+0x68` (count `+0x70`) — the
  only slots the client UI sends (`0x143738650` uses the same call with last arg 1). For a slot
  not in that list it equips a **random** owned item of that slot after ours. So: feature request
  only for selectable slots; any other slot through the equip request.
- **Equip `0x140B3CED0`**: lookup by iid in the global item manager; null → no equip, but a reply
  with only the iid is still broadcast. The equip core `0x1428AB9C0` refuses an item that is not in
  one of this inventory's 16 pouches (`0x1428C37D0` → 0x10) or whose slot checks fail
  (`0x142892040`, `0x142890BB0`). On refusal the reply still says `equipped = 1` (`+0x170` is the
  *requested* state, success is only in `+0x188`), and the observer handler `0x143E17120` reads
  `+0x170` → it would dress an item the server did not equip **[code for the fields; observer
  reading +0x188 not seen]**. Pre-check: item in a pouch, slot type matches.
- Neither checks item kind: the equip request equips features, gear or tools alike.

### 4.2 Vanity override `0x140D0AED0` [code]

Type from the item DB (`*(realm+0x218)`, `0x1423C0630`). Accepted if vanity kind (`*(type+0x238)+0x08`)
is 4 or item kind (`type+0x128`) is 4 (banshee). For vanity kind 4: **key = `*(u32*)(*(type+0x238)+0x10)`**,
which must be in the unlock map `U+0x70` (data `+0x80`, count `+0x88`); for kind-4 items the key is
`0x14239EC10(type+0x130)` (slot 8→0x17, 9→0x16, 10→0x18). `S+0x60[key] = tid`. Note: our
`SetOverride` uses the catalog's `overrideKey` (`type+0x134`); check in game that it equals
`vanity+0x10` for the same type (trace T6).

### 4.3 Transmog `0x140D0B2B0` [code]

Type from the parts DB (`0x1409403C0(realm)`, `0x1412F88E0`); needs `type+0x2F0` and
`0x14210C5E0(type)` (platform/entitlement list), tint from `0x14239D1D0`; then accepted if the slot
is 0xB..0xD (`0x14244B580`), or item kind 4, or **`0x140D139C0(S,type)`**: the part id
`type+0xE8` is in `U+0x30` and its list contains tid (or a null entry). Writes `S+0x68[type+0xE8]`.

### 4.4 Outfit `0x140D0A970` [code]

Outfit definition by GUID (`0x1423F14D0`), must be in **`U+0x1B0`** (count `+0x1B8`, entry GUID
`+0x30/+0x38`). Then: every part `{type*, tint, int}` (`outfit+0x130`, count `+0x138`, 0x20 B) →
`S+0x68[type+0xE8]`; `0x140D83610` for head/hair parts; `S+0x60` keys 1..5 → null; for slots 0x17
(or 0x1F for kind-3 outfits), 0x16, 0x18, 0x19 `0x140C67320` **creates (source 0xD), adds (reason
0x45) and equips (`vt+0x58`, send 1)** the outfit's body item for the agent's gender
(`outfit+0x140..+0x170`, male/female by `A+0x204`) or unequips the slot; profile writes
`0x141145130`, `0x141148060…260`; `S+0x80 = outfit GUID`. So a full outfit change on a shown agent
**does** create and equip items natively (same as a real partner at the wardrobe).

### 4.5 Body [code]

Gender: no validation besides "differs". Facial: type `0x12` ignored inside `0x140D710C0`, values
clamped.

### 4.6 Profile and save writes

Every handler ends with a write into `P` (or the account block `Field(L+0x3D0)`) of the agent's
own client (`A+0xB48 → +0x38 → +0x08 → +0x210`). For a clone with `L'` these land in the private
copy. `0x140D23E20(S)` (gender, feature) queues a character-data job (type 0x4B) for the agent
(`0x14098A460`, worker `+0x1CB8`) and calls agent `vt+0x318` (empty in the base agent vtable
`0x145975C38`; a player override was not checked). With persistence parked (0xC) and saves blocked
this should only touch `L'` **[inferred; trace T5]**.

## 5. Items and unlocks for a guest

- **Real co-op:** the server hosting the agent owns its inventory. At login the save becomes `L`;
  `CreateClientAgent` → `0x1410DF4A0` / `InventoryLoad 0x140B72530` builds the items
  (`clone_character.md` §3). Afterwards every new item is made by server code with a reason
  (loot, crafting `0x3D`, rewards `0x39`, outfit `0x45`, loadout `0x0B`…); the client only hears
  of it through owner-only "item added" messages (mask 4, `coop_live_gear.md` §1.2). The client
  never sends an item to the server. So "the host learns the guest's new items" has no
  counterpart: the host *creates* them.
- **For clones:** the clone's server-side inventory must hold every item it will wear, made by our
  server code. Native grant functions (server thread):

| what | function | effect |
|---|---|---|
| any item / vanity / outfit by GUID | **`GrantItemOrUnlock 0x14114DC20(A, u128* guid, u8* wasOutfit)`** | item type with vanity kind 0 → create (source 4) + AddItem reason **0x39** (`0x140A8A7F0`, or `0x140A8BA70` for some kinds); vanity kind ≠ 0 → `GrantVanity`; else outfit → `GrantOutfit`. Returns 1 on success |
| vanity unlock | `GrantVanity 0x140D08D80(S, type)` | adds to the `U` list of its vanity kind (1 → `+0x1E0`, 2 → `+0x200`, 3 → `+0x1C0`, 4 → map `+0x70` keyed by `vanity+0x10`), profile or account by `type+0x1EA` |
| outfit unlock | `GrantOutfit 0x140D08BD0(S, outfitDef)` | appends `{guid, new=1}` to `U+0x1A0` (list `+0x1B0`), account write `0x1410E2BD0` |
| plain item | our `Wear`/`Give` (`MakeItemInfo` + `CreateItemForAgent` + `AddItem`, `appearance.cpp`) | reason 0x0B or 0x17 |
| gear piece | our `WearGearBase` builder (assembled item from base, `gear_assembly.md`) | 0x0B add, or ReplaceItem 0x3D over the worn one |

- Ownership model that makes requests valid: **grant first (server), then inject the wear request**.
  Each grant sends at most owner-only messages (to the fake client; drain them). Keep granted
  items; reuse an owned item when the same type comes back (look it up in the pouch with
  `0x1428D5740`) instead of creating another, and discard old unworn ones with the native
  discard request `0x1499A20B0` (RemoveItem reason 0x30) or our `TakeBack`.
- Gear pouch capacity: our `WearGearBase` saw `AddItem` refused for a second piece of a slot
  (gear pouch). Then use the ReplaceItem `0x3D` sequence (crafting modify) on the worn piece, as
  today, and skip the equip request for that change.

## 6. Body, gender and face (Q4)

- Native client paths: facial values from the creator/mirror node (`0x143807FE0`, batch
  `0x143738290`); gender only from VMProtect code (`0x14F514FE0`, `0x1515FD200`), probably the
  character creator node set `Blue:Customization:*` (`CharacterTypeSetter`, registered in
  `0x141499040`) **[inferred]**. No clear-code path changes gender of an agent that others watch.
- Server difference to our `SetBody`: the request also writes pronoun (`S+0x58 +0x48`, `A+0x208`)
  and runs `0x140D23E20`. It does **not** touch items: gender-specific outfit body items (§4.4) and
  default features stay as they were.
- Observers: state `S+0x58` → `0x143798AC0` (copies to `R+0x204/+0x874/+0x208`, rebuilds the body
  `0x14381B510`, `0x1438316A0`) whether the change came from the request or from `SetIsMale`. The
  request is not safer for a shown agent.
- Recommendation: facial values may use the request (R4) on a shown clone (same state path as
  today, profile write lands in `L'`, no hook needed). Gender: change only while the clone has no
  replica (before `AddToWorld`, or during the re-stream of `remote_gear_v2.md` §3.2), then also
  re-equip the gender-dependent items (outfit request again).

## 7. Injection API proposal (ranked)

All on the server thread (`WorldOwner::Tick` hook, after the original), only for clones in
`gOwnData` (private `L'`), at most one item request per slot per tick, never in the same tick as a
gender change. Messages per change are what observers receive.

| rank | change | sequence | messages to observers | cost |
|---|---|---|---|---|
| **R1** (high) | vanity override (outfit piece) | if `U+0x70` lacks `vanity+0x10`: `GrantVanity(S,type)`; inject `0x1499A2310 {tid}` | `S+0x60` delta → `0x143799CB0` | 1 msg alloc |
| R1 | full outfit | if not in `U+0x1B0`: `GrantOutfit(S,def)`; inject `0x1499A1028 {guid}` | `S+0x68`, `S+0x60`, `S+0x80` deltas + up to 4 equip pairs (slots 0x16..0x19) | 1 alloc + up to 4 items |
| R1 | transmog | ensure transmog unlock (`U+0x30`, granting not traced) ; inject `0x1499A2270 {tid,tint,n}` | `S+0x68` → `0x143797A30` | 1 alloc |
| **R2** (medium-high) | hair / tattoo / warpaint (selectable slot) | find type in pouch 9 (`0x1428D5740(inv,&9,type)`) else `GrantItemOrUnlock(A,&tid)` (reason 0x39) ; check `IsEquipped` ; inject `0x1499A1688 {0, slot, iid}` | unequip(old) + equip(new) (`0x143E17120`), `+0x448` hair link on observers as in real co-op | 1 alloc (+ item) |
| **R3** (medium) | gear piece / non-selectable feature | grant/assemble the item (0x0B) ; check it is in a pouch and not equipped ; inject `0x1499A2220 {iid, 1}` | unequip(old) (send 1 in core) + equip-state reply (broadcast) | 1 alloc (+ item) |
| R4 (medium) | facial sliders | per changed type inject `0x1499A0D30 {type, v}` | `S+0x50` deltas → `0x143798E00` | 1 alloc + 1 owner ack each |
| R5 (low on shown agent) | gender / pronoun | only without replica: inject `0x1499A1668 {isMale, pronoun}`, then re-apply outfit (R1) | `S+0x58` → body rebuild | 1 alloc |

What not to do: unequip-only requests (`0x1499A2220 {iid,0}`) on a shown agent (observer deletes
without undress, `coop_live_gear.md` §1.3); feature requests with an iid that is not in pouch 9
(crash); feature requests for non-selectable slots (random extra equip); requests for a clone
that shares the real `L`.

## 8. One in-game test

Clone shown on the observer, items on, body off. Order, ~5 s apart: R1 override (torso),
R2 hair (selectable slot), R3 one gear piece, R4 one facial value.

| # | where | hook / read | expect |
|---|---|---|---|
| T1 | server | log in `InjectRequest`: meta id `*(u16*)(meta+0xD4)`, map index, handler pointer `*(h+0x50)` / owner `*(h+0x58)` | index ≠ -1; owner = clone `S` or `inv` |
| T2 | server | hook `0x140B8DF50` (equip-state builder) and `0x140B3CED0` reply path | R2: unequip(old) + equip(new); R3: unequip(old) + reply with `+0x170 = 1`, `+0x188 = 1` |
| T3 | server | log `Validate` result (`0x142A604E0`) and `*(int*)(rep+0x308)` for the clone | true; tells whether validators run at all |
| T4 | client | `0x143E17120` entry, rinv `vt+0x58/+0x60` returns (`coop_live_gear.md` T4) | every unequip followed by a successful equip of the same slot |
| T5 | server | `0x14098A460` with agent = clone; save indicator / store queue `0x1416B5BD0` | job queued, no store |
| T6 | server | before R1: `*(u32*)(*(type+0x238)+0x10)` vs catalog `overrideKey`; after: `S+0x60` entry | equal keys; entry = tid |
| T7 | server | `*(u32*)(fakeClient+0x670)` before/after R4 | +1 per facial request (ack), drained by the fake-client drain |
| T8 | local | real save after quitting | unchanged (all writes went to `L'`) |

## 9. Addresses

| what | VA | pattern / note |
|---|---|---|
| message create `(rep, meta)` | `0x142A7BD90` | `E9` VMP stub in the dump: call by address |
| message queue (client side / replies) `(rep, guid*, msg)` | `0x142A7C5D0` | |
| reply to sender `(rep, entry*)` | `0x142A0AA90` | |
| handler registration `(rep, u16*, h, rep+0xA0, rep+0xB0)` | `0x142A7BB40` | |
| handler map find `(map, u16*)` → idx | `0x142A6AAB0` | `48 89 5C 24 08 57 48 83 EC 20 83 79 08 00 48 8B FA 48 8B D9 74 71 45 33 C0 48 8B CF 41 8D 50 02 E8` |
| validator `(rep, ctx*, msg)` | `0x142A604E0` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 81 08` |
| dispatcher `(netsys, rep, ctx*, block, 0)` | `0x142A73B80` | `48 89 5C 24 10 48 89 6C 24 18 56 57 41 55 41 56 41 57 48 83 EC 30 4C 8B` |
| per-target receive `(netsys, block, …)` | `0x142A74850` | called from VMP `0x14F5A9640` only |
| receive context builder | `0x142A48320` | |
| `S` handlers | §1.1 | registered in `0x140C55970` and helpers `0x140C4A490…0x140C4C790` |
| inventory handlers | §1.2 | registered in `0x140A27CD0` |
| feature request handler | `0x140D0A010` | `40 56 41 56 48 83 EC 38 48 89` |
| facial request handler | `0x140D0CFB0` | `4C 8B DC 49 89 5B 10 49 89 73 20 57 48 83` |
| transmog request handler | `0x140D0B2B0` | `48 89 5C 24 08 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 30 65` |
| equip request handler | `0x140B3CED0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8B E9 49 8B D8` |
| find pouch item by iid `(inv, u128*)` | `0x1428D9960` | pattern ends in a rel32 byte: build-fragile |
| item by iid (global) | `0x1412F80A0` | |
| feature pick `(S, int* slot, u8 useDefaults, u8 selectable)` | `0x141D59D70` | |
| client feature request builder | `0x143738650` | |
| GrantItemOrUnlock `(A, u128*, u8*)` | `0x14114DC20` | `48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57 48 8D AC 24 60 FE` |
| GrantOutfit `(S, def)` | `0x140D08BD0` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 41 56 48 83 EC 20 48 8B 41 08` |
| GrantVanity `(S, type)` | `0x140D08D80` | `48 89 5C 24 20 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F0 48 81 EC 10 01 00 00 4C 8B EA` |
| revoke (inverse of grant) | `0x141150060` | |
| outfit body item helper | `0x140C67320` | |
| head/hair fix-up | `0x140D83610` | |
| character-data job / refresh | `0x14098A460` / `0x140D23E20` | |
| transmog unlocked `(S, type)` | `0x140D139C0` | |
| item kind 4 / slot 0xB..0xD tests | `0x14244B6C0` / `0x14244B580` | |
| vanity kind `(type, int*)` | `0x14241FCE0` | |

## 10. Open points

- The consumer of `client+0x718` and the wrapper `0x14F5A9640` are virtualized; the exact event
  that carries replication data was not identified (not needed for injection).
- `rep+0xE0` validators: none found; T3 shows whether any run.
- Whether `0x143E17120` honours `+0x188` (success) of the equip reply was not read; pre-check
  equips so success is always 1.
- Gender-dependent default features after a gender change are not re-picked by any handler read.
- Transmog unlock grant (`U+0x30`) was not traced; grant only matters for parts the local
  player's copied unlocks lack.
